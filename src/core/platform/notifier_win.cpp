// First, so that C++/WinRT also implements classic COM interfaces.
#include <unknwn.h>

#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Notifications.h>

#include "autostart.h"
#include "notifier_win.h"

#include <QCryptographicHash>
#include <QDir>
#include <QPointer>
#include <QThreadPool>
#include <QUrl>
#include <QXmlStreamWriter>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <NotificationActivationCallback.h>

namespace animehub::platform {
namespace {

namespace notifications = winrt::Windows::UI::Notifications;

constexpr auto kGroup = L"AnimeHub";

winrt::hstring hstring(const QString& text) {
    return winrt::hstring(text.toStdWString());
}

// Windows takes 64 characters at most; an anime's slug can be longer.
winrt::hstring toastTag(const QString& tag) {
    return hstring(QString::fromLatin1(
        QCryptographicHash::hash(tag.toUtf8(), QCryptographicHash::Sha1).toHex()));
}

QString guidText(const GUID& guid) {
    wchar_t text[39]{};
    StringFromGUID2(guid, text, 39);
    return QString::fromWCharArray(text);
}

bool holds(HKEY root, const std::wstring& subkey, const wchar_t* name, const std::wstring& value) {
    DWORD bytes = 0;
    if (RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) !=
        ERROR_SUCCESS) {
        return false;
    }
    std::vector<wchar_t> stored(bytes / sizeof(wchar_t) + 1);
    return RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_SZ, nullptr, stored.data(),
                        &bytes) == ERROR_SUCCESS &&
           value == stored.data();
}

bool setText(HKEY root, const std::wstring& subkey, const wchar_t* name, const QString& text) {
    const auto value = text.toStdWString();
    return holds(root, subkey, name, value) ||
           RegSetKeyValueW(root, subkey.c_str(), name, REG_SZ, value.c_str(),
                           static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) ==
               ERROR_SUCCESS;
}

using Activated = std::function<void(const QString&)>;

struct Callback : winrt::implements<Callback, INotificationActivationCallback> {
    explicit Callback(std::shared_ptr<Activated> activated) : activated_(std::move(activated)) {}

    HRESULT __stdcall Activate(LPCWSTR /*app*/, LPCWSTR arguments,
                               const NOTIFICATION_USER_INPUT_DATA* /*data*/,
                               ULONG /*count*/) noexcept final {
        try {
            (*activated_)(arguments ? QString::fromWCharArray(arguments) : QString());
            return S_OK;
        } catch (...) {
            return winrt::to_hresult();
        }
    }

private:
    std::shared_ptr<Activated> activated_;
};

struct CallbackFactory : winrt::implements<CallbackFactory, IClassFactory> {
    explicit CallbackFactory(Activated activated)
        : activated_(std::make_shared<Activated>(std::move(activated))) {}

    HRESULT __stdcall CreateInstance(IUnknown* outer, const GUID& iid,
                                     void** result) noexcept final {
        *result = nullptr;
        if (outer) {
            return CLASS_E_NOAGGREGATION;
        }
        try {
            return winrt::make<Callback>(activated_)->QueryInterface(iid, result);
        } catch (...) {
            return winrt::to_hresult();
        }
    }

    HRESULT __stdcall LockServer(BOOL /*lock*/) noexcept final {
        return S_OK;
    }

private:
    std::shared_ptr<Activated> activated_;
};

class ToastNotifier final : public Notifier {
public:
    explicit ToastNotifier(const toast::Signature& who)
        : who_(who),
          server_(who.activator, [notifier = QPointer<ToastNotifier>(this)](const QString& target) {
              // Windows waits for the answer: what the click asks for runs after it.
              if (notifier) {
                  QMetaObject::invokeMethod(
                      notifier, [notifier, target] { emit notifier->activated(target); },
                      Qt::QueuedConnection);
              }
          }) {
        // The pool's threads can then use COM without setting it up, for as long as AnimeHub runs.
        CO_MTA_USAGE_COOKIE cookie = nullptr;
        CoIncrementMTAUsage(&cookie);
    }

    [[nodiscard]] bool running() const {
        return server_.running();
    }

    bool show(const Notice& notice) override {
        try {
            if (!toasts_) {
                toasts_ = notifications::ToastNotificationManager::CreateToastNotifier(
                    winrt::hstring(who_.app));
            }
            winrt::Windows::Data::Xml::Dom::XmlDocument content;
            content.LoadXml(hstring(toast::xml(notice)));
            notifications::ToastNotification notification(content);
            notification.Tag(toastTag(notice.tag));
            notification.Group(kGroup);
            // "No molestar" and what the person turned off for AnimeHub are Windows' to apply.
            toasts_.Show(notification);
            return true;
        } catch (const winrt::hresult_error& error) {
            qWarning("toast: 0x%08x %s", static_cast<unsigned>(error.code()),
                     qPrintable(QString::fromWCharArray(error.message().c_str())));
            toasts_ = nullptr;
            return false;
        }
    }

    void withdraw(const QString& tag) override {
        // Another process answers, so not on the window's thread.
        QThreadPool::globalInstance()->start([tag = toastTag(tag), app = who_.app] {
            try {
                notifications::ToastNotificationManager::History().Remove(tag, kGroup, app);
            } catch (const winrt::hresult_error&) {
                // Nothing was shown yet: nothing to take away.
            }
        });
    }

private:
    const toast::Signature& who_;
    toast::ActivationServer server_;
    notifications::ToastNotifier toasts_{nullptr};
};

} // namespace

namespace toast {
namespace {

std::wstring appKey(const Signature& who) {
    return std::wstring(LR"(AppUserModelId\)") + who.app;
}

std::wstring classKey(const Signature& who) {
    return QStringLiteral(R"(CLSID\%1)").arg(guidText(who.activator)).toStdWString();
}

std::wstring serverKey(const Signature& who) {
    return classKey(who) + LR"(\LocalServer32)";
}

QString command(const QString& executable) {
    return QStringLiteral("\"%1\" --notification").arg(QDir::toNativeSeparators(executable));
}

} // namespace

bool writeIdentity(HKEY classes, const Identity& identity, const Signature& who) {
    const auto app = appKey(who);
    return setText(classes, serverKey(who), nullptr, command(identity.executable)) &&
           setText(classes, app, L"DisplayName", QString::fromLatin1(who.name)) &&
           setText(classes, app, L"IconUri", QDir::toNativeSeparators(identity.icon)) &&
           setText(classes, app, L"CustomActivator", guidText(who.activator));
}

bool ownsIdentity(HKEY classes, const QString& executable, const Signature& who) {
    return holds(classes, serverKey(who), nullptr, command(executable).toStdWString());
}

void removeIdentity(HKEY classes, const Signature& who) {
    RegDeleteTreeW(classes, classKey(who).c_str());
    RegDeleteTreeW(classes, appKey(who).c_str());
}

QString xml(const Notice& notice) {
    // XML has no place for the control characters a title could carry.
    const auto clean = [](QString text) {
        text.removeIf([](QChar c) { return c < u' ' && c != u'\n' && c != u'\t'; });
        return text;
    };
    QString text;
    QXmlStreamWriter writer(&text);
    writer.writeStartElement(QStringLiteral("toast"));
    writer.writeAttribute(QStringLiteral("launch"), clean(notice.target));
    writer.writeStartElement(QStringLiteral("visual"));
    writer.writeStartElement(QStringLiteral("binding"));
    writer.writeAttribute(QStringLiteral("template"), QStringLiteral("ToastGeneric"));
    writer.writeTextElement(QStringLiteral("text"), clean(notice.title));
    if (!notice.text.isEmpty()) {
        writer.writeTextElement(QStringLiteral("text"), clean(notice.text));
    }
    if (!notice.image.isEmpty()) {
        writer.writeEmptyElement(QStringLiteral("image"));
        writer.writeAttribute(QStringLiteral("placement"), QStringLiteral("appLogoOverride"));
        writer.writeAttribute(QStringLiteral("src"),
                              QUrl::fromLocalFile(notice.image).toString(QUrl::FullyEncoded));
    }
    writer.writeEndElement(); // binding
    writer.writeEndElement(); // visual
    if (!notice.actions.isEmpty()) {
        writer.writeStartElement(QStringLiteral("actions"));
        for (const auto& action : notice.actions) {
            writer.writeEmptyElement(QStringLiteral("action"));
            writer.writeAttribute(QStringLiteral("content"), clean(action.label));
            writer.writeAttribute(QStringLiteral("arguments"), clean(action.target));
        }
        writer.writeEndElement();
    }
    writer.writeEndElement(); // toast
    return text;
}

ActivationServer::ActivationServer(const GUID& activator, Activated activated) {
    try {
        const auto factory = winrt::make<CallbackFactory>(std::move(activated));
        if (const auto result = CoRegisterClassObject(activator, factory.get(), CLSCTX_LOCAL_SERVER,
                                                      REGCLS_MULTIPLEUSE, &cookie_);
            FAILED(result)) {
            qWarning("toast activator: 0x%08lx", static_cast<unsigned long>(result));
            cookie_ = 0;
        }
    } catch (const winrt::hresult_error& error) {
        qWarning("toast activator: 0x%08x", static_cast<unsigned>(error.code()));
    }
}

ActivationServer::~ActivationServer() {
    if (cookie_ != 0) {
        CoRevokeClassObject(cookie_);
    }
}

} // namespace toast

namespace {

const toast::Signature& signatureOf(const NotifierSetup& setup) {
    return setup.portable ? toast::kPortable : toast::kInstalled;
}

// The person's classes, for a copy of AnimeHub that may sign itself up there; null for a test's
// profile or a build.
HKEY openClasses(const NotifierSetup& setup, const QString& executable) {
    HKEY classes = nullptr;
    if (setup.isolated || isDevOrTempPath(executable) ||
        RegOpenKeyExW(HKEY_CURRENT_USER, LR"(Software\Classes)", 0, KEY_READ | KEY_WRITE | DELETE,
                      &classes) != ERROR_SUCCESS) {
        return nullptr;
    }
    return classes;
}

} // namespace

void forgetSystemNotifier(const NotifierSetup& setup) {
    const auto executable = launcherPath();
    const auto& who = signatureOf(setup);
    const auto classes = openClasses(setup, executable);
    if (!classes) {
        return;
    }
    if (toast::ownsIdentity(classes, executable, who)) {
        try {
            // The ones still in the action centre could not start anything any more.
            notifications::ToastNotificationManager::History().Clear(who.app);
        } catch (const winrt::hresult_error&) {
            // None was shown.
        }
        toast::removeIdentity(classes, who);
    }
    RegCloseKey(classes);
}

std::unique_ptr<Notifier> systemNotifier(const NotifierSetup& setup) {
    const auto executable = launcherPath();
    const auto& who = signatureOf(setup);
    const auto classes = openClasses(setup, executable);
    if (!classes) {
        return nullptr;
    }
    const bool written =
        toast::writeIdentity(classes, {.icon = setup.icon, .executable = executable}, who);
    RegCloseKey(classes);
    if (!written) {
        return nullptr;
    }
    auto notifier = std::make_unique<ToastNotifier>(who);
    if (!notifier->running()) {
        return nullptr; // its clicks would open nothing
    }
    return notifier;
}

} // namespace animehub::platform
