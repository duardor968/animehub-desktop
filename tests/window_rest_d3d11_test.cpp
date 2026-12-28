#include "app/window_rest.h"

#include <QGuiApplication>
#include <QQuickGraphicsDevice>
#include <QQuickRenderControl>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <qt_windows.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <string_view>

using animehub::app::WindowRest;
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

namespace {

bool nothingPlays() {
    return false;
}

// Wraps a real D3D11 device so the test can simulate a graphics driver restart while the window
// rested in the tray. When `removed` is true, GetDeviceRemovedReason reports device removal and
// QueryInterface refuses adoption so an unchecked window cannot initialize with it.
class SimulatedRemovedDevice final : public ID3D11Device {
public:
    SimulatedRemovedDevice(ComPtr<ID3D11Device> inner, const std::atomic<bool>& removed)
        : inner_(std::move(inner)), removed_(removed) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            return E_POINTER;
        }
        if (removed_.load()) {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ID3D11Device)) {
            *ppv = static_cast<ID3D11Device*>(this);
            AddRef();
            return S_OK;
        }
        return inner_->QueryInterface(riid, ppv);
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++refs_;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --refs_;
        if (left == 0) {
            delete this;
        }
        return left;
    }

    HRESULT STDMETHODCALLTYPE CreateBuffer(const D3D11_BUFFER_DESC* d,
                                           const D3D11_SUBRESOURCE_DATA* init,
                                           ID3D11Buffer** out) override {
        return inner_->CreateBuffer(d, init, out);
    }
    HRESULT STDMETHODCALLTYPE CreateTexture1D(const D3D11_TEXTURE1D_DESC* d,
                                              const D3D11_SUBRESOURCE_DATA* init,
                                              ID3D11Texture1D** out) override {
        return inner_->CreateTexture1D(d, init, out);
    }
    HRESULT STDMETHODCALLTYPE CreateTexture2D(const D3D11_TEXTURE2D_DESC* d,
                                              const D3D11_SUBRESOURCE_DATA* init,
                                              ID3D11Texture2D** out) override {
        return inner_->CreateTexture2D(d, init, out);
    }
    HRESULT STDMETHODCALLTYPE CreateTexture3D(const D3D11_TEXTURE3D_DESC* d,
                                              const D3D11_SUBRESOURCE_DATA* init,
                                              ID3D11Texture3D** out) override {
        return inner_->CreateTexture3D(d, init, out);
    }
    HRESULT STDMETHODCALLTYPE CreateShaderResourceView(ID3D11Resource* r,
                                                       const D3D11_SHADER_RESOURCE_VIEW_DESC* d,
                                                       ID3D11ShaderResourceView** out) override {
        return inner_->CreateShaderResourceView(r, d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D11Resource* r,
                                                        const D3D11_UNORDERED_ACCESS_VIEW_DESC* d,
                                                        ID3D11UnorderedAccessView** out) override {
        return inner_->CreateUnorderedAccessView(r, d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTargetView(ID3D11Resource* r,
                                                     const D3D11_RENDER_TARGET_VIEW_DESC* d,
                                                     ID3D11RenderTargetView** out) override {
        return inner_->CreateRenderTargetView(r, d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilView(ID3D11Resource* r,
                                                     const D3D11_DEPTH_STENCIL_VIEW_DESC* d,
                                                     ID3D11DepthStencilView** out) override {
        return inner_->CreateDepthStencilView(r, d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC* elems, UINT count,
                                                const void* code, SIZE_T len,
                                                ID3D11InputLayout** out) override {
        return inner_->CreateInputLayout(elems, count, code, len, out);
    }
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const void* code, SIZE_T len,
                                                 ID3D11ClassLinkage* link,
                                                 ID3D11VertexShader** out) override {
        return inner_->CreateVertexShader(code, len, link, out);
    }
    HRESULT STDMETHODCALLTYPE CreateGeometryShader(const void* code, SIZE_T len,
                                                   ID3D11ClassLinkage* link,
                                                   ID3D11GeometryShader** out) override {
        return inner_->CreateGeometryShader(code, len, link, out);
    }
    HRESULT STDMETHODCALLTYPE CreateGeometryShaderWithStreamOutput(
        const void* code, SIZE_T len, const D3D11_SO_DECLARATION_ENTRY* decl, UINT entries,
        const UINT* strides, UINT num_strides, UINT stream, ID3D11ClassLinkage* link,
        ID3D11GeometryShader** out) override {
        return inner_->CreateGeometryShaderWithStreamOutput(code, len, decl, entries, strides,
                                                            num_strides, stream, link, out);
    }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const void* code, SIZE_T len,
                                                ID3D11ClassLinkage* link,
                                                ID3D11PixelShader** out) override {
        return inner_->CreatePixelShader(code, len, link, out);
    }
    HRESULT STDMETHODCALLTYPE CreateHullShader(const void* code, SIZE_T len,
                                               ID3D11ClassLinkage* link,
                                               ID3D11HullShader** out) override {
        return inner_->CreateHullShader(code, len, link, out);
    }
    HRESULT STDMETHODCALLTYPE CreateDomainShader(const void* code, SIZE_T len,
                                                 ID3D11ClassLinkage* link,
                                                 ID3D11DomainShader** out) override {
        return inner_->CreateDomainShader(code, len, link, out);
    }
    HRESULT STDMETHODCALLTYPE CreateComputeShader(const void* code, SIZE_T len,
                                                  ID3D11ClassLinkage* link,
                                                  ID3D11ComputeShader** out) override {
        return inner_->CreateComputeShader(code, len, link, out);
    }
    HRESULT STDMETHODCALLTYPE CreateClassLinkage(ID3D11ClassLinkage** out) override {
        return inner_->CreateClassLinkage(out);
    }
    HRESULT STDMETHODCALLTYPE CreateBlendState(const D3D11_BLEND_DESC* d,
                                               ID3D11BlendState** out) override {
        return inner_->CreateBlendState(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC* d,
                                                      ID3D11DepthStencilState** out) override {
        return inner_->CreateDepthStencilState(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateRasterizerState(const D3D11_RASTERIZER_DESC* d,
                                                    ID3D11RasterizerState** out) override {
        return inner_->CreateRasterizerState(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateSamplerState(const D3D11_SAMPLER_DESC* d,
                                                 ID3D11SamplerState** out) override {
        return inner_->CreateSamplerState(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateQuery(const D3D11_QUERY_DESC* d, ID3D11Query** out) override {
        return inner_->CreateQuery(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreatePredicate(const D3D11_QUERY_DESC* d,
                                              ID3D11Predicate** out) override {
        return inner_->CreatePredicate(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateCounter(const D3D11_COUNTER_DESC* d,
                                            ID3D11Counter** out) override {
        return inner_->CreateCounter(d, out);
    }
    HRESULT STDMETHODCALLTYPE CreateDeferredContext(UINT flags,
                                                    ID3D11DeviceContext** out) override {
        return inner_->CreateDeferredContext(flags, out);
    }
    HRESULT STDMETHODCALLTYPE OpenSharedResource(HANDLE h, REFIID iid, void** out) override {
        return inner_->OpenSharedResource(h, iid, out);
    }
    HRESULT STDMETHODCALLTYPE CheckFormatSupport(DXGI_FORMAT fmt, UINT* out) override {
        return inner_->CheckFormatSupport(fmt, out);
    }
    HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels(DXGI_FORMAT fmt, UINT samples,
                                                            UINT* out) override {
        return inner_->CheckMultisampleQualityLevels(fmt, samples, out);
    }
    void STDMETHODCALLTYPE CheckCounterInfo(D3D11_COUNTER_INFO* out) override {
        inner_->CheckCounterInfo(out);
    }
    HRESULT STDMETHODCALLTYPE CheckCounter(const D3D11_COUNTER_DESC* d, D3D11_COUNTER_TYPE* type,
                                           UINT* active, LPSTR name, UINT* name_len, LPSTR units,
                                           UINT* units_len, LPSTR desc, UINT* desc_len) override {
        return inner_->CheckCounter(d, type, active, name, name_len, units, units_len, desc,
                                    desc_len);
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D11_FEATURE feature, void* data,
                                                  UINT size) override {
        return inner_->CheckFeatureSupport(feature, data, size);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT* size, void* data) override {
        return inner_->GetPrivateData(guid, size, data);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT size, const void* data) override {
        return inner_->SetPrivateData(guid, size, data);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown* data) override {
        return inner_->SetPrivateDataInterface(guid, data);
    }
    D3D_FEATURE_LEVEL STDMETHODCALLTYPE GetFeatureLevel() override {
        return inner_->GetFeatureLevel();
    }
    UINT STDMETHODCALLTYPE GetCreationFlags() override {
        return inner_->GetCreationFlags();
    }
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override {
        return removed_.load() ? DXGI_ERROR_DEVICE_REMOVED : inner_->GetDeviceRemovedReason();
    }
    void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext** out) override {
        inner_->GetImmediateContext(out);
    }
    HRESULT STDMETHODCALLTYPE SetExceptionMode(UINT flags) override {
        return inner_->SetExceptionMode(flags);
    }
    UINT STDMETHODCALLTYPE GetExceptionMode() override {
        return inner_->GetExceptionMode();
    }

private:
    ComPtr<ID3D11Device> inner_;
    const std::atomic<bool>& removed_;
    std::atomic<ULONG> refs_{1};
};

// Intercepts only this test executable's import of D3D11CreateDevice (leaving Qt's own DLLs
// untouched) so WindowRest::Graphics::giveBack receives a device whose removal we control.
struct CreateDeviceHook {
    inline static PFN_D3D11_CREATE_DEVICE original = nullptr;
    inline static std::atomic<bool> wrap{false};
    inline static std::atomic<bool> removed{false};

    static HRESULT WINAPI intercepted(IDXGIAdapter* adapter, D3D_DRIVER_TYPE driver,
                                      HMODULE software, UINT flags, const D3D_FEATURE_LEVEL* levels,
                                      UINT num_levels, UINT sdk, ID3D11Device** device,
                                      D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** context) {
        ComPtr<ID3D11Device> real;
        const HRESULT hr = original(adapter, driver, software, flags, levels, num_levels, sdk,
                                    device ? real.GetAddressOf() : nullptr, level, context);
        if (SUCCEEDED(hr) && device && real) {
            *device =
                wrap.load() ? new SimulatedRemovedDevice(std::move(real), removed) : real.Detach();
        }
        return hr;
    }

    ULONGLONG* slot = nullptr;
    ULONGLONG saved = 0;

    bool install() {
        auto* module = reinterpret_cast<std::byte*>(GetModuleHandleW(nullptr));
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(module + dos->e_lfanew);
        const auto& imports = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        for (auto* entry =
                 reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(module + imports.VirtualAddress);
             entry->Name != 0; ++entry) {
            auto* name = reinterpret_cast<IMAGE_THUNK_DATA*>(module + entry->OriginalFirstThunk);
            auto* thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(module + entry->FirstThunk);
            for (; name->u1.AddressOfData != 0; ++name, ++thunk) {
                if (IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal)) {
                    continue;
                }
                const std::string_view symbol(
                    reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(module + name->u1.AddressOfData)->Name);
                if (symbol != "D3D11CreateDevice") {
                    continue;
                }
                DWORD before = 0;
                if (!VirtualProtect(&thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &before)) {
                    return false;
                }
                slot = &thunk->u1.Function;
                saved = thunk->u1.Function;
                original = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(saved);
                thunk->u1.Function = reinterpret_cast<ULONGLONG>(&intercepted);
                VirtualProtect(&thunk->u1.Function, sizeof(void*), before, &before);
                return true;
            }
        }
        return false;
    }

    ~CreateDeviceHook() {
        if (slot) {
            DWORD before = 0;
            if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &before)) {
                *slot = saved;
                VirtualProtect(slot, sizeof(void*), before, &before);
            }
        }
    }
};

} // namespace

class WindowRestD3D11Test final : public QObject {
    Q_OBJECT

private slots:
    // If the graphics driver restarted while the window rested in the tray, returning discards the
    // dead pre-made device so Qt makes a fresh one and the window can draw again.
    void aRemovedDeviceIsDiscardedOnReturn() {
        CreateDeviceHook hook;
        QVERIFY(hook.install());
        CreateDeviceHook::wrap = true;
        CreateDeviceHook::removed = false;

        QQuickRenderControl control;
        QQuickWindow window(&control);
        window.resize(300, 300);
        window.show();
        QVERIFY(control.initialize());
        QCOMPARE(window.rendererInterface()->graphicsApi(), QSGRendererInterface::Direct3D11);
        const auto cleanup = qScopeGuard([&control] { control.invalidate(); });

        auto* rest = new WindowRest(&window, nothingPlays);
        window.hide();
        QSignalSpy due(&rest->patience(), &QTimer::timeout);
        rest->patience().start(0ms);
        QTRY_COMPARE(due.size(), 1);
        QVERIFY(!window.graphicsDevice().isNull());
        if (window.isSceneGraphInitialized()) {
            control.invalidate();
        }

        // Driver restarted while hidden: showing the window drops the dead device before Qt draws.
        CreateDeviceHook::removed = true;
        window.show();
        QVERIFY(window.graphicsDevice().isNull());
        QVERIFY(control.initialize());
        QVERIFY(window.isSceneGraphInitialized());
    }

    // A healthy pre-made device stays attached on return so Qt adopts it directly.
    void aHealthyDeviceIsKeptOnReturn() {
        CreateDeviceHook hook;
        QVERIFY(hook.install());
        CreateDeviceHook::wrap = false;
        CreateDeviceHook::removed = false;

        QQuickRenderControl control;
        QQuickWindow window(&control);
        window.resize(300, 300);
        window.show();
        QVERIFY(control.initialize());
        QCOMPARE(window.rendererInterface()->graphicsApi(), QSGRendererInterface::Direct3D11);
        const auto cleanup = qScopeGuard([&control] { control.invalidate(); });

        auto* rest = new WindowRest(&window, nothingPlays);
        window.hide();
        QSignalSpy due(&rest->patience(), &QTimer::timeout);
        rest->patience().start(0ms);
        QTRY_COMPARE(due.size(), 1);
        QVERIFY(!window.graphicsDevice().isNull());
        if (window.isSceneGraphInitialized()) {
            control.invalidate();
        }

        window.show();
        QVERIFY(!window.graphicsDevice().isNull());
        QVERIFY(control.initialize());
        QVERIFY(window.isSceneGraphInitialized());
    }
};

int main(int argc, char** argv) {
    qputenv("QT_QUICK_BACKEND", "rhi");
    qputenv("QSG_RHI_BACKEND", "d3d11");
    QGuiApplication app(argc, argv);
    WindowRestD3D11Test test;
    return QTest::qExec(&test, argc, argv);
}
#include "window_rest_d3d11_test.moc"
