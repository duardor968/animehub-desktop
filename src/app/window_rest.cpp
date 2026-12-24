#include "window_rest.h"

#include "shell.h"

#include <QQuickWindow>
#include <QSGRendererInterface>

#ifdef Q_OS_WIN
#include <qt_windows.h>

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#endif
#ifdef Q_OS_LINUX
#include <malloc.h>
#endif

namespace animehub::app {
namespace {

// What is drawn reaches the screen one or two refreshes after Qt says so.
constexpr int kFramesUntilSeen = 3;
// On a computer with nothing to spare the first frame has taken over three seconds.
constexpr std::chrono::seconds kLongestCover{5};

// The memory the scene left free goes back to the system.
void returnFreeMemory() {
#ifdef Q_OS_WIN
    HEAP_OPTIMIZE_RESOURCES_INFORMATION all{.Version = HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION,
                                            .Flags = 0};
    HeapSetInformation(nullptr, HeapOptimizeResources, &all, sizeof(all));
#elifdef Q_OS_LINUX
    malloc_trim(0);
#endif
}

} // namespace

#ifdef Q_OS_WIN
struct WindowRest::Driver {
    Microsoft::WRL::ComPtr<ID3D11Device> device;

    static std::unique_ptr<Driver> of(QQuickWindow* window) {
        using Microsoft::WRL::ComPtr;
        const auto* renderer = window->rendererInterface();
        if (renderer->graphicsApi() != QSGRendererInterface::Direct3D11) {
            return nullptr;
        }
        auto* used = static_cast<ID3D11Device*>(
            renderer->getResource(window, QSGRendererInterface::DeviceResource));
        ComPtr<IDXGIDevice> graphics;
        ComPtr<IDXGIAdapter> card;
        auto driver = std::make_unique<Driver>();
        if (!used || FAILED(used->QueryInterface(graphics.GetAddressOf())) ||
            FAILED(graphics->GetAdapter(&card)) ||
            FAILED(D3D11CreateDevice(card.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &driver->device, nullptr, nullptr))) {
            return nullptr;
        }
        return driver;
    }
};
#else
// Elsewhere making it again is quick.
struct WindowRest::Driver {
    static std::unique_ptr<Driver> of(QQuickWindow* /*window*/) {
        return nullptr;
    }
};
#endif

WindowRest::WindowRest(QQuickWindow* window, std::chrono::milliseconds patience)
    : QObject(window), window_(window), resting_(!window->isVisible()) {
    patience_.setSingleShot(true);
    patience_.setInterval(patience);
    connect(&patience_, &QTimer::timeout, this, &WindowRest::rest);
    longest_cover_.setSingleShot(true);
    longest_cover_.setInterval(kLongestCover);
    connect(&longest_cover_, &QTimer::timeout, this, &WindowRest::uncover);
    // Said before the system shows the window.
    connect(window, &QWindow::visibleChanged, this, &WindowRest::follow);
}

WindowRest::~WindowRest() = default;

void WindowRest::follow(bool visible) {
    if (!visible) {
        uncover();
        patience_.start();
        return;
    }
    patience_.stop();
    if (std::exchange(resting_, false)) {
        covered_ = true;
        shell::cover(window_, true);
        longest_cover_.start();
        frames_left_ = kFramesUntilSeen;
        frames_ = connect(window_, &QQuickWindow::frameSwapped, this, &WindowRest::frameShown,
                          Qt::QueuedConnection);
    }
}

void WindowRest::rest() {
    if (!QSGRendererInterface::isApiRhiBased(window_->rendererInterface()->graphicsApi())) {
        return; // drawn without a card: there is nothing to give back
    }
    resting_ = true;
    driver_ = Driver::of(window_);
    window_->setPersistentSceneGraph(false);
    window_->setPersistentGraphics(false);
    window_->releaseResources();
    // Qt lets go of it all as soon as a window is hidden unless told to keep it.
    window_->setPersistentSceneGraph(true);
    window_->setPersistentGraphics(true);
    returnFreeMemory();
}

void WindowRest::frameShown() {
    if (--frames_left_ > 0) {
        window_->update();
    } else {
        uncover();
    }
}

void WindowRest::uncover() {
    if (!std::exchange(covered_, false)) {
        return;
    }
    longest_cover_.stop();
    disconnect(frames_);
    shell::cover(window_, false);
    driver_.reset();
}

} // namespace animehub::app
