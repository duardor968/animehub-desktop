#include "autostart.h"
#include "link_scheme.h"

#include <QDir>

#include <optional>
#include <string>

#include <windows.h>

namespace animehub::platform {
namespace {

constexpr auto kArgument = " \"--sign-in=%1\"";

// "HKEY_CURRENT_USER\Software\Classes" and what hangs from it, for the functions below.
std::wstring subkey(const QString& location, const QString& below = {}) {
    return (location.section(u'\\', 1) + QStringLiteral(R"(\animehub)") + below).toStdWString();
}

const auto kCommandKey = QStringLiteral(R"(\shell\open\command)");

QString commandOf(const QString& program) {
    return QStringLiteral("\"%1\"").arg(QDir::toNativeSeparators(program)) +
           QLatin1StringView(kArgument);
}

// Nothing when there is no such key; empty when it has no command.
std::optional<QString> claimed(const QString& location) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey(location).c_str(), 0, KEY_QUERY_VALUE, &key) !=
        ERROR_SUCCESS) {
        return std::nullopt;
    }
    RegCloseKey(key);
    std::wstring text(4096, L'\0');
    auto bytes = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, subkey(location, kCommandKey).c_str(), nullptr,
                     RRF_RT_REG_SZ, nullptr, text.data(), &bytes) != ERROR_SUCCESS) {
        return QString();
    }
    return QString::fromWCharArray(text.c_str());
}

bool setText(const std::wstring& key, const wchar_t* name, const QString& text) {
    const auto value = text.toStdWString();
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, value.c_str(),
                           static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) ==
           ERROR_SUCCESS;
}

} // namespace

QString linkSchemeLocation() {
    return QStringLiteral(R"(HKEY_CURRENT_USER\Software\Classes)");
}

bool claimLinkScheme(const QString& program, const QString& location) {
    if (isDevOrTempPath(program)) {
        return false; // a build never signs itself up in the user's Windows
    }
    if (const auto other = claimed(location);
        other && !other->isEmpty() && !other->endsWith(QLatin1StringView(kArgument))) {
        return false;
    }
    if (setText(subkey(location), nullptr, QStringLiteral("URL:AnimeHub")) &&
        setText(subkey(location), L"URL Protocol", QString()) &&
        setText(subkey(location, kCommandKey), nullptr, commandOf(program))) {
        return true;
    }
    releaseLinkScheme(program, location);
    return false;
}

void releaseLinkScheme(const QString& program, const QString& location) {
    // Without a command, a claim that was cut halfway.
    if (const auto owner = claimed(location);
        owner && (owner->isEmpty() || *owner == commandOf(program))) {
        RegDeleteTreeW(HKEY_CURRENT_USER, subkey(location).c_str());
    }
}

} // namespace animehub::platform
