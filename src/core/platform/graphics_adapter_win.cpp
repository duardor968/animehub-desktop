#include "graphics_adapter.h"

#include <qt_windows.h>

#include <dxgi1_6.h>
#include <wrl/client.h>

namespace animehub::platform {

QString fastestGraphicsAdapter() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory6> factory;
    ComPtr<IDXGIAdapter1> fastest;
    DXGI_ADAPTER_DESC1 description{};
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                   IID_PPV_ARGS(&fastest))) ||
        FAILED(fastest->GetDesc1(&description))) {
        return {};
    }
    return QString::fromWCharArray(description.Description);
}

} // namespace animehub::platform
