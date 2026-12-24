#ifndef ANIMEHUB_CORE_PLATFORM_LINK_SCHEME_H
#define ANIMEHUB_CORE_PLATFORM_LINK_SCHEME_H

#include <QString>

namespace animehub::platform {

// animehub:// addresses, which the system gives to this AnimeHub as `--sign-in <address>`. Only
// while it waits for the browser to come back from signing in somewhere: outside of that nobody
// opens them, and an installed and a portable copy do not take them from each other.

// The user's classes in Windows' registry, or the desktop entries on Linux.
[[nodiscard]] QString linkSchemeLocation();
// Whether `program` gets them from now on, in place of another copy of AnimeHub. Never in place of
// another application.
bool claimLinkScheme(const QString& program, const QString& location = linkSchemeLocation());
// Leaves the system as it was. Another copy's claim stays.
void releaseLinkScheme(const QString& program, const QString& location = linkSchemeLocation());

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_LINK_SCHEME_H
