#include <unknwn.h>

#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.Notifications.h>

#include "platform/notifier_win.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <atomic>
#include <memory>
#include <string>
#include <thread>

#include <NotificationActivationCallback.h>

using namespace animehub;
using platform::Notice;
namespace toast = platform::toast;
namespace dom = winrt::Windows::Data::Xml::Dom;

namespace {

// A registry of the test's own, in a file: nothing is written to the user's.
struct PrivateRegistry {
    QTemporaryDir folder;
    HKEY root = nullptr;

    PrivateRegistry() {
        const auto file = folder.filePath(QStringLiteral("classes.dat")).toStdWString();
        RegLoadAppKeyW(file.c_str(), &root, KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0);
    }
    ~PrivateRegistry() {
        if (root) {
            RegCloseKey(root);
        }
    }

    [[nodiscard]] QString value(const QString& key, const wchar_t* name) const {
        wchar_t text[1024]{};
        DWORD bytes = sizeof(text);
        return RegGetValueW(root, key.toStdWString().c_str(), name, RRF_RT_REG_SZ, nullptr, text,
                            &bytes) == ERROR_SUCCESS
                   ? QString::fromWCharArray(text)
                   : QStringLiteral("(none)");
    }
};

const auto kAppKey = QStringLiteral(R"(AppUserModelId\)") + QString::fromWCharArray(toast::kAppId);
const auto kActivatorText = QStringLiteral("{88A5F9B7-87F6-4A36-A79C-7C3AA886F64E}");
const auto kServerKey = QStringLiteral(R"(CLSID\%1\LocalServer32)").arg(kActivatorText);

QString text(const winrt::hstring& value) {
    return QString::fromWCharArray(value.c_str());
}

QString attribute(const dom::XmlDocument& document, const wchar_t* path) {
    const auto node = document.SelectSingleNode(path);
    return node ? text(node.InnerText()) : QStringLiteral("(none)");
}

} // namespace

class NotifierWinTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
    }

    void identityHasWhatWindowsAsksForAndFollowsTheCopyThatRuns() {
        // Apart from the checks: MSVC reads a raw string inside a macro as a plain one.
        const auto icon = QStringLiteral(R"(C:\Users\Ana\AppData\icon.png)");
        const auto installed =
            QStringLiteral(R"("C:\Program Files\AnimeHub\AnimeHub.exe" --notification)");
        const auto portable = QStringLiteral(R"("D:\Apps\AnimeHub.exe" --notification)");
        PrivateRegistry registry;
        QVERIFY(registry.root);
        QVERIFY(toast::writeIdentity(
            registry.root,
            {.icon = QStringLiteral("C:/Users/Ana/AppData/icon.png"),
             .executable = QStringLiteral("C:/Program Files/AnimeHub/AnimeHub.exe")}));
        QCOMPARE(registry.value(kAppKey, L"DisplayName"), QStringLiteral("AnimeHub"));
        QCOMPARE(registry.value(kAppKey, L"IconUri"), icon);
        QCOMPARE(registry.value(kAppKey, L"CustomActivator"), kActivatorText);
        QCOMPARE(registry.value(kServerKey, nullptr), installed);

        // A portable copy moved elsewhere: the notices of before start this one.
        QVERIFY(toast::writeIdentity(registry.root,
                                     {.icon = QStringLiteral("C:/Users/Ana/AppData/icon.png"),
                                      .executable = QStringLiteral("D:/Apps/AnimeHub.exe")}));
        QCOMPARE(registry.value(kServerKey, nullptr), portable);
    }

    // Turning notices off takes away what this copy wrote, never what another one did.
    void theIdentityGoesWithTheCopyThatWroteIt() {
        PrivateRegistry registry;
        const auto portable = QStringLiteral("D:/Apps/AnimeHub.exe");
        const auto installed = QStringLiteral("C:/Program Files/AnimeHub/AnimeHub.exe");
        QVERIFY(!toast::ownsIdentity(registry.root, portable));
        QVERIFY(toast::writeIdentity(
            registry.root, {.icon = QStringLiteral("C:/icon.png"), .executable = portable}));
        QVERIFY(!toast::ownsIdentity(registry.root, installed));
        QVERIFY(toast::ownsIdentity(registry.root, portable));

        toast::removeIdentity(registry.root);
        QVERIFY(!toast::ownsIdentity(registry.root, portable));
        for (const auto& key : {kAppKey, QStringLiteral("CLSID\\") + kActivatorText}) {
            HKEY left = nullptr;
            QCOMPARE(RegOpenKeyExW(registry.root, key.toStdWString().c_str(), 0, KEY_READ, &left),
                     ERROR_FILE_NOT_FOUND);
        }
    }

    // A portable copy on a PC with AnimeHub installed: neither its start nor its end touch it.
    void aPortableCopySignsUpApart() {
        PrivateRegistry registry;
        const auto installed = QStringLiteral("C:/Program Files/AnimeHub/AnimeHub.exe");
        const auto portable = QStringLiteral("E:/AnimeHub/AnimeHub.exe");
        QVERIFY(toast::writeIdentity(
            registry.root, {.icon = QStringLiteral("C:/icon.png"), .executable = installed}));
        QVERIFY(toast::writeIdentity(
            registry.root, {.icon = QStringLiteral("E:/icon.png"), .executable = portable},
            toast::kPortable));
        const auto unchanged = [&] {
            return toast::ownsIdentity(registry.root, installed) &&
                   registry.value(kAppKey, L"IconUri") == QStringLiteral(R"(C:\icon.png)") &&
                   registry.value(kAppKey, L"CustomActivator") == kActivatorText;
        };
        QVERIFY(unchanged());
        QVERIFY(toast::ownsIdentity(registry.root, portable, toast::kPortable));
        const auto portable_key =
            QStringLiteral(R"(AppUserModelId\)") + QString::fromWCharArray(toast::kPortable.app);
        QCOMPARE(registry.value(portable_key, L"DisplayName"), QStringLiteral("AnimeHub portable"));
        QVERIFY(registry.value(portable_key, L"CustomActivator") != kActivatorText);
        toast::removeIdentity(registry.root, toast::kPortable);
        QVERIFY(!toast::ownsIdentity(registry.root, portable, toast::kPortable));
        QVERIFY(unchanged());
    }

    void identityThatCannotBeWrittenIsReported() {
        PrivateRegistry registry;
        HKEY classes = nullptr;
        QCOMPARE(RegCreateKeyW(registry.root, L"classes", &classes), ERROR_SUCCESS);
        QCOMPARE(RegDeleteKeyW(registry.root, L"classes"), ERROR_SUCCESS);
        const bool written =
            toast::writeIdentity(classes, {.icon = QStringLiteral("C:/i.png"),
                                           .executable = QStringLiteral("C:/a.exe")});
        RegCloseKey(classes);
        QVERIFY(!written);
    }

    void theInstallerWritesAndRemovesTheSameIdentity() {
        QFile file(QStringLiteral(ANIMEHUB_INSTALLER_SCRIPT));
        QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
        const auto script = QString::fromUtf8(file.readAll());
        QVERIFY(script.contains(QStringLiteral("#define NotificationAppId \"%1\"")
                                    .arg(QString::fromWCharArray(toast::kAppId))));
        QVERIFY(script.contains(QStringLiteral("#define NotificationActivator \"%1\"")
                                    .arg(kActivatorText.sliced(1, 36))));
        for (const auto* value : {"DisplayName", "IconUri", "CustomActivator"}) {
            QVERIFY2(script.contains(QStringLiteral("ValueName: \"%1\"").arg(QLatin1String(value))),
                     value);
        }
        const auto command = QStringLiteral(R"("""{app}\AnimeHub.exe"" --notification")");
        QVERIFY(script.contains(command));
        for (const auto* key : {"NotificationClassKey", "NotificationAppKey"}) {
            QVERIFY2(script.contains(QStringLiteral("RegDeleteKeyIncludingSubkeys(HKCU, %1)")
                                         .arg(QLatin1String(key))),
                     key);
        }
    }

    // Windows' own parser and toast object take it; nothing is shown.
    void xmlSaysTheNoticeAndWhereEachPartGoes() {
        const Notice notice{.tag = QStringLiteral("anime/re-zero"),
                            .title = QStringLiteral("Re:Zero <3 & \"más\"\x01"),
                            .text = QStringLiteral("Episodio 12 disponible"),
                            .image =
                                QStringLiteral("C:/Users/Ana Peña/AppData/Local/AnimeHub/a#b.png"),
                            .target = QStringLiteral("open=anime&anime=re-zero"),
                            .actions = {{QStringLiteral("Ver ep. 12"),
                                         QStringLiteral("open=play&anime=re-zero&ep=12")},
                                        {QStringLiteral("Abrir la carpeta"),
                                         QStringLiteral("open=reveal&anime=re-zero&ep=12")}}};
        dom::XmlDocument document;
        document.LoadXml(winrt::hstring(toast::xml(notice).toStdWString()));
        const winrt::Windows::UI::Notifications::ToastNotification toast(document);
        QVERIFY(toast.Content() == document);

        QCOMPARE(attribute(document, L"/toast/@launch"), notice.target);
        QCOMPARE(attribute(document, L"/toast/visual/binding/@template"),
                 QStringLiteral("ToastGeneric"));
        QCOMPARE(attribute(document, L"//text[1]"), QStringLiteral("Re:Zero <3 & \"más\""));
        QCOMPARE(attribute(document, L"//text[2]"), notice.text);
        QCOMPARE(attribute(document, L"//image/@placement"), QStringLiteral("appLogoOverride"));
        const QUrl image(attribute(document, L"//image/@src"));
        QCOMPARE(image.scheme(), QStringLiteral("file"));
        QCOMPARE(image.toLocalFile(), notice.image);
        QCOMPARE(attribute(document, L"//action[1]/@content"), QStringLiteral("Ver ep. 12"));
        QCOMPARE(attribute(document, L"//action[1]/@arguments"), notice.actions.at(0).target);
        QCOMPARE(attribute(document, L"//action[2]/@arguments"), notice.actions.at(1).target);
    }

    void xmlOfABareNoticeHasNoEmptyParts() {
        dom::XmlDocument document;
        document.LoadXml(winrt::hstring(
            toast::xml({.title = QStringLiteral("AnimeHub sigue en la bandeja")}).toStdWString()));
        QVERIFY(!document.SelectSingleNode(L"//image"));
        QVERIFY(!document.SelectSingleNode(L"//actions"));
        QCOMPARE(document.SelectNodes(L"//text").Size(), 1U);
    }

    // The way of a click: Windows asks COM for the activator, from outside its thread, and COM
    // finds this process while it runs. The class is only known to the running process.
    void aClickReachesTheRunningProcess() {
        GUID activator{};
        QCOMPARE(CoCreateGuid(&activator), S_OK);
        QStringList clicked;
        const auto click = [&activator](const wchar_t* arguments) {
            // Shared, so that a call COM never answers fails the test instead of holding it.
            struct Call {
                GUID activator;
                std::wstring arguments;
                std::atomic<bool> done = false;
                HRESULT result = E_FAIL;
            };
            const auto call = std::make_shared<Call>(activator, arguments);
            std::thread([call] {
                winrt::init_apartment();
                {
                    winrt::com_ptr<INotificationActivationCallback> callback;
                    call->result = CoCreateInstance(call->activator, nullptr, CLSCTX_LOCAL_SERVER,
                                                    IID_PPV_ARGS(callback.put()));
                    if (SUCCEEDED(call->result)) {
                        call->result =
                            callback->Activate(toast::kAppId, call->arguments.c_str(), nullptr, 0);
                    }
                }
                winrt::uninit_apartment();
                call->done = true;
            }).detach();
            // This thread answers COM's calls from its message loop, as the window's does.
            return QTest::qWaitFor([&call] { return call->done.load(); }, 30'000) ? call->result
                                                                                  : RPC_E_TIMEOUT;
        };
        {
            const toast::ActivationServer server(
                activator, [&clicked](const QString& target) { clicked.append(target); });
            QVERIFY(server.running());
            QCOMPARE(click(L"open=play&anime=re-zero&ep=12"), S_OK);
            QCOMPARE(click(L""), S_OK);
            QCOMPARE(clicked,
                     (QStringList{QStringLiteral("open=play&anime=re-zero&ep=12"), QString()}));
        }
        // Once it closes, COM looks for what the registry says, which here is nothing.
        QCOMPARE(click(L"open=window"), REGDB_E_CLASSNOTREG);
        QCOMPARE(clicked.size(), 2);
    }

    // This program runs from a build folder: it takes nothing of the user's Windows.
    void aBuildFolderOrATestProfileKeepsTheTrayBalloon() {
        QVERIFY(!platform::systemNotifier({.icon = QStringLiteral("C:/icon.png")}));
        QVERIFY(
            !platform::systemNotifier({.icon = QStringLiteral("C:/icon.png"), .isolated = true}));
    }
};

QTEST_GUILESS_MAIN(NotifierWinTest)
#include "notifier_win_test.moc"
