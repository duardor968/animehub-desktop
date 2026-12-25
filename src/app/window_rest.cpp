#include "window_rest.h"

#include "shell.h"

#include <QQuickGraphicsDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRawFont>
#include <QSGRendererInterface>

#include <private/qfontengine_p.h>
#include <private/qquickitem_p.h>
#include <private/qquickwindow_p.h>
#include <private/qrawfont_p.h>
#include <private/qsgadaptationlayer_p.h>
#include <private/qsgdistancefieldglyphnode_p_p.h>

#include <algorithm>
#include <typeinfo>

#ifdef Q_OS_WIN
#include <qt_windows.h>

#include <d3d11.h>
#include <dxgi.h>
#include <optional>
#include <private/qdxgivsyncservice_p.h>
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

// The pieces of text of an item, in their order.
void collectGlyphs(QSGNode* node, std::vector<QSGGlyphNode*>& glyphs) {
    if (auto* piece = dynamic_cast<QSGGlyphNode*>(node)) {
        glyphs.push_back(piece);
        return;
    }
    for (auto* child = node->firstChild(); child; child = child->nextSibling()) {
        collectGlyphs(child, glyphs);
    }
}

std::vector<QSGGlyphNode*> glyphsOf(QQuickItem* item) {
    std::vector<QSGGlyphNode*> glyphs;
    if (auto* node = QQuickItemPrivate::get(item)->paintNode) {
        collectGlyphs(node, glyphs);
    }
    return glyphs;
}

bool isGrey(const QSGGlyphNode* piece) {
    const auto* material = piece->material();
    return material && typeid(*material) == typeid(QSGDistanceFieldTextMaterial);
}

// The font of these letters, to ask for it again: the one they are drawn from lives and dies with
// the thread that draws.
QFont fontOf(const QSGDistanceFieldGlyphCache* letters) {
    const auto& drawn = QRawFontPrivate::get(letters->referenceFont())->fontEngine->fontDef;
    QFont font(drawn.families);
    font.setPixelSize(qRound(drawn.pixelSize));
    font.setWeight(static_cast<QFont::Weight>(drawn.weight));
    font.setStyle(static_cast<QFont::Style>(drawn.style));
    font.setStretch(static_cast<int>(drawn.stretch));
    return font;
}

} // namespace

#ifdef Q_OS_WIN
struct WindowRest::Graphics {
    // What the window draws with once it has rested: made in advance, empty, as making it is half
    // of the way back. Qt does not own it.
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    // The card whose screen is no longer waited for.
    std::optional<LUID> unwatched;

    static Microsoft::WRL::ComPtr<IDXGIAdapter> cardOf(QQuickWindow* window) {
        const auto* renderer = window->rendererInterface();
        if (!window->isSceneGraphInitialized() ||
            renderer->graphicsApi() != QSGRendererInterface::Direct3D11) {
            return {};
        }
        auto* used = static_cast<ID3D11Device*>(
            renderer->getResource(window, QSGRendererInterface::DeviceResource));
        Microsoft::WRL::ComPtr<IDXGIDevice> graphics;
        Microsoft::WRL::ComPtr<IDXGIAdapter> card;
        if (used && SUCCEEDED(used->QueryInterface(graphics.GetAddressOf()))) {
            graphics->GetAdapter(&card);
        }
        return card;
    }

    // Qt wakes a thread at every refresh for as long as there is a device, seen or not. Its own
    // switch, QT_D3D_NO_VBLANK_THREAD, is for the whole life of the app, and scrolling loses
    // frames with it.
    void watchRefresh(QQuickWindow* window, bool watch) {
        auto* refresh = QDxgiVSyncService::instance();
        if (watch) {
            if (const auto card = std::exchange(unwatched, std::nullopt)) {
                refresh->refAdapter(*card);
                refresh->registerWindow(window);
            }
        } else if (const auto card = unwatched ? nullptr : cardOf(window)) {
            DXGI_ADAPTER_DESC described;
            if (SUCCEEDED(card->GetDesc(&described))) {
                refresh->unregisterWindow(window);
                refresh->derefAdapter(described.AdapterLuid);
                unwatched = described.AdapterLuid;
            }
        }
    }

    void giveBack(QQuickWindow* window, const std::function<void()>& release) {
        Microsoft::WRL::ComPtr<ID3D11Device> next;
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> next_context;
        if (const auto card = cardOf(window)) {
            D3D11CreateDevice(card.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                              D3D11_SDK_VERSION, &next, nullptr, &next_context);
        }
        release();
        device = std::move(next);
        context = std::move(next_context);
        // The next device starts to watch the screen by itself.
        unwatched.reset();
        window->setGraphicsDevice(
            device ? QQuickGraphicsDevice::fromDeviceAndContext(device.Get(), context.Get())
                   : QQuickGraphicsDevice());
    }

    // A driver updated or restarted meanwhile leaves it useless.
    void check(QQuickWindow* window) const {
        if (device && device->GetDeviceRemovedReason() != S_OK) {
            window->setGraphicsDevice({});
        }
    }
};
#else
// Elsewhere there is no such thread, and making the device again is quick.
struct WindowRest::Graphics {
    void watchRefresh(QQuickWindow* /*window*/, bool /*watch*/) {}
    void giveBack(QQuickWindow* /*window*/, const std::function<void()>& release) {
        release();
    }
    void check(QQuickWindow* /*window*/) const {}
};
#endif

WindowRest::WindowRest(QQuickWindow* window, std::function<bool()> playing)
    : QObject(window), window_(window), playing_(std::move(playing)), patience_(this),
      resting_(!window->isVisible()), graphics_(std::make_unique<Graphics>()) {
    patience_.setSingleShot(true);
    patience_.setInterval(kPatience);
    connect(&patience_, &QTimer::timeout, this, &WindowRest::rest);
    longest_cover_.setSingleShot(true);
    longest_cover_.setInterval(kLongestCover);
    connect(&longest_cover_, &QTimer::timeout, this, &WindowRest::uncover);
    // Said before the system shows the window.
    connect(window, &QWindow::visibleChanged, this, &WindowRest::follow);
    connect(window, &QWindow::windowStateChanged, this, &WindowRest::followRefresh);
    // A window closed for good says it too, when it can no longer be asked anything.
    connect(window->contentItem(), &QObject::destroyed, this,
            [this] { disconnect(window_, nullptr, this, nullptr); });
}

WindowRest::~WindowRest() = default;

void WindowRest::follow(bool visible) {
    followRefresh();
    if (!visible) {
        patience_.start(kPatience);
        longest_cover_.stop();
        disconnect(frames_);
        // Hidden before it was seen: the next time it may still have everything to draw.
        resting_ = covered_;
        return;
    }
    patience_.stop();
    if (std::exchange(resting_, false)) {
        graphics_->check(window_);
        covered_ = true;
        shell::cover(window_, true);
        longest_cover_.start();
        frames_left_ = kFramesUntilSeen;
        frames_ = connect(window_, &QQuickWindow::frameSwapped, this, &WindowRest::frameShown,
                          Qt::QueuedConnection);
    }
}

void WindowRest::followRefresh() {
    graphics_->watchRefresh(window_, window_->isVisible() &&
                                         !window_->windowStates().testFlag(Qt::WindowMinimized));
}

void WindowRest::rest() {
    if (!QSGRendererInterface::isApiRhiBased(window_->rendererInterface()->graphicsApi())) {
        return; // drawn without a card: there is nothing to give back
    }
    if (playing_()) {
        patience_.start(kPatience);
        return;
    }
    resting_ = true;
    rememberLetters(window_->contentItem());
    graphics_->giveBack(window_, [this] {
        window_->setPersistentSceneGraph(false);
        window_->setPersistentGraphics(false);
        window_->releaseResources();
        // Qt lets go of it all as soon as a window is hidden unless told to keep it.
        window_->setPersistentSceneGraph(true);
        window_->setPersistentGraphics(true);
    });
    // In the thread that draws, with this one held, before the scene is made and once it is.
    constexpr auto kOnceThere = static_cast<Qt::ConnectionType>(
        Qt::DirectConnection | Qt::UniqueConnection | Qt::SingleShotConnection);
    connect(window_, &QQuickWindow::beforeSynchronizing, this,
            &WindowRest::drawLettersFromTheSameFonts, kOnceThere);
    connect(window_, &QQuickWindow::afterSynchronizing, this, &WindowRest::drawGreyTexts,
            kOnceThere);
    returnFreeMemory();
}

// Made again, a text is not always drawn as it was, and who comes back would see its letters
// change. Qt 6.12 draws a text with coloured edges, for the pixels of the screen, until it changes:
// from then on they are grey. And two optical sizes of a font (Segoe UI Variable Text and Display)
// it draws with the letters of whichever came first.
void WindowRest::rememberLetters(QQuickItem* item) {
    std::vector<bool> parts;
    for (const auto* piece : glyphsOf(item)) {
        parts.push_back(isGrey(piece));
        const auto* material = dynamic_cast<const QSGDistanceFieldTextMaterial*>(piece->material());
        if (const auto* letters = material ? material->glyphCache() : nullptr) {
            const DrawnFont drawn{fontOf(letters), letters->renderTypeQuality()};
            if (!std::ranges::contains(drawn_fonts_, drawn)) {
                drawn_fonts_.push_back(drawn);
            }
        }
    }
    if (std::ranges::contains(parts, true)) {
        grey_texts_.push_back({item, std::move(parts)});
    }
    for (auto* child : std::as_const(QQuickItemPrivate::get(item)->childItems)) {
        rememberLetters(child);
    }
}

void WindowRest::drawLettersFromTheSameFonts() {
    auto* context = QQuickWindowPrivate::get(window_)->context;
    for (const auto& [font, quality] : std::exchange(drawn_fonts_, {})) {
        context->distanceFieldGlyphCache(QRawFont::fromFont(font), quality);
    }
}

void WindowRest::drawGreyTexts() {
    for (const auto& [item, parts] : std::exchange(grey_texts_, {})) {
        if (!item) {
            continue;
        }
        const auto pieces = glyphsOf(item);
        for (size_t i = 0; i < std::min(pieces.size(), parts.size()); ++i) {
            if (parts[i]) {
                pieces[i]->setPreferredAntialiasingMode(QSGGlyphNode::GrayAntialiasing);
                pieces[i]->update();
            }
        }
    }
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
    // In use by now. If the card fails later, Qt makes another one.
    window_->setGraphicsDevice({});
}

} // namespace animehub::app
