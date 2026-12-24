#ifndef ANIMEHUB_CORE_PLATFORM_NOTIFIER_WIN_H
#define ANIMEHUB_CORE_PLATFORM_NOTIFIER_WIN_H

#include "notifier.h"

#include <QString>

#include <functional>

#include <windows.h>

// The parts of Windows' toasts that can be checked without showing one or touching the
// person's registry.
namespace animehub::platform::toast {

// AnimeHub's name for Windows' notifications and the COM class that receives their clicks. The
// installer writes and removes the same two (installer/AnimeHub.iss).
inline constexpr auto kAppId = L"io.github.duardor968.AnimeHub";
// {88A5F9B7-87F6-4A36-A79C-7C3AA886F64E}
inline constexpr GUID kActivator{
    0x88a5f9b7, 0x87f6, 0x4a36, {0xa7, 0x9c, 0x7c, 0x3a, 0xa8, 0x86, 0xf6, 0x4e}};

struct Identity {
    QString icon;
    QString executable; // what Windows starts when a notice is clicked with AnimeHub closed
};

// Writes under `classes` (HKEY_CURRENT_USER\Software\Classes) what an app without a package
// needs to show toasts and to answer them. Only what differs is written.
bool writeIdentity(HKEY classes, const Identity& identity);
// Whether what is written there starts this executable, and not another copy.
[[nodiscard]] bool ownsIdentity(HKEY classes, const QString& executable);
void removeIdentity(HKEY classes);

[[nodiscard]] QString xml(const Notice& notice);

// While it lives, Windows brings the clicks to this process instead of starting another one.
class ActivationServer {
public:
    ActivationServer(const GUID& activator, std::function<void(const QString&)> activated);
    ~ActivationServer();
    ActivationServer(const ActivationServer&) = delete;
    ActivationServer& operator=(const ActivationServer&) = delete;

    [[nodiscard]] bool running() const {
        return cookie_ != 0;
    }

private:
    DWORD cookie_ = 0;
};

} // namespace animehub::platform::toast

#endif // ANIMEHUB_CORE_PLATFORM_NOTIFIER_WIN_H
