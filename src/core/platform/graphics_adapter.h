#ifndef ANIMEHUB_CORE_PLATFORM_GRAPHICS_ADAPTER_H
#define ANIMEHUB_CORE_PLATFORM_GRAPHICS_ADAPTER_H

#include <QString>

namespace animehub::platform {

// The fastest graphics card of this computer, as mpv's --d3d11-adapter takes it: a laptop with two
// gives programs the one that saves power. Empty when Windows does not say, and on Linux, where
// mpv has no such option.
[[nodiscard]] QString fastestGraphicsAdapter();

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_GRAPHICS_ADAPTER_H
