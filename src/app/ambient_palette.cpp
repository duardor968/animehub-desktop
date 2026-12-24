#include "ambient_palette.h"

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSaveFile>
#include <QThreadPool>

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace animehub::app {

struct AmbientPalette::DispatchState {
    std::mutex mutex;
    QPointer<AmbientPalette> owner;
};

// The QML image loader's network access, which alone owns the images' disk cache (it lives on
// the loader's thread). Posters are read through it: from that cache, from the answer to the
// page's own image, or from one download it caches for that image.
struct AmbientPalette::ImageLoader {
    std::mutex mutex;
    QNetworkAccessManager* network = nullptr; // posted to, never touched off its thread
    // Posters asked for and not answered yet, with who asked.
    QHash<QUrl, std::vector<std::weak_ptr<DispatchState>>> wanted;
};

AmbientPalette::ImageLoader& AmbientPalette::imageLoader() {
    static ImageLoader loader;
    return loader;
}

namespace {

// Decoded no larger than this: only averages are taken.
constexpr int kDecodeSide = 160;
constexpr int kWashWidth = 160;
constexpr int kWashHeight = 90;
constexpr int kMaxCacheEntries = 500;
constexpr int kSaveDebounceMs = 500;
constexpr int kNetworkTimeoutMs = 15000;
// Marks the requests the colours make through the image loader.
constexpr auto kOwnRequest = QNetworkRequest::User;

struct SharedConfig {
    QString cache_file;
    std::vector<QPointer<AmbientPalette>> instances;
};

SharedConfig& sharedConfig() {
    static SharedConfig config;
    return config;
}

QImage decodeSmall(QImageReader& reader) {
    reader.setAutoTransform(true);
    if (const auto size = reader.size();
        size.isValid() && std::max(size.width(), size.height()) > kDecodeSide) {
        reader.setScaledSize(size.scaled(kDecodeSide, kDecodeSide, Qt::KeepAspectRatio));
    }
    return reader.read();
}

QString toHex(const AmbientPalette::Grid& grid) {
    QString hex;
    hex.reserve(static_cast<qsizetype>(grid.size()) * 6);
    for (const QRgb color : grid) {
        hex += QColor(color).name(QColor::HexRgb).sliced(1);
    }
    return hex;
}

std::optional<AmbientPalette::Grid> fromHex(QStringView hex) {
    AmbientPalette::Grid grid{};
    if (hex.size() != static_cast<qsizetype>(grid.size()) * 6) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < grid.size(); ++i) {
        bool ok = false;
        grid.at(i) = qRgb(0, 0, 0) | hex.sliced(static_cast<qsizetype>(i) * 6, 6).toUInt(&ok, 16);
        if (!ok) {
            return std::nullopt;
        }
    }
    return grid;
}

struct Tone {
    float r = 0;
    float g = 0;
    float b = 0;
};

// Richer than the plain average, which greys out. In the dark theme never too dark to see nor too
// light for white text; in the light one, a pastel that dark text reads on.
Tone toned(QRgb average, bool dark) {
    float h = 0;
    float s = 0;
    float l = 0;
    QColor(average).getHslF(&h, &s, &l);
    const float saturation = dark ? std::min(0.62F, s * 1.45F) : std::min(0.80F, s * 1.5F);
    const float lightness =
        dark ? std::clamp(l * 0.78F, 0.15F, 0.38F) : std::clamp(0.74F + l * 0.18F, 0.76F, 0.88F);
    const auto tone = QColor::fromHslF(std::max(h, 0.0F), saturation, lightness);
    return {.r = tone.redF(), .g = tone.greenF(), .b = tone.blueF()};
}

// Uniform cubic B-spline weights: a smooth field, without the creases of a linear stretch.
std::array<float, 4> weights(float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return {(1 - 3 * t + 3 * t2 - t3) / 6, (4 - 6 * t2 + 3 * t3) / 6,
            (1 + 3 * t + 3 * t2 - 3 * t3) / 6, t3 / 6};
}

} // namespace

void AmbientPalette::postResult(const std::shared_ptr<DispatchState>& state, const QString& key,
                                const Grid& grid, bool ok) {
    std::lock_guard lock(state->mutex);
    if (!state->owner) {
        return;
    }
    QPointer<AmbientPalette> owner = state->owner;
    QMetaObject::invokeMethod(
        owner.data(),
        [owner, key, grid, ok]() {
            if (owner) {
                owner->finishExtraction(key, grid, ok);
            }
        },
        Qt::QueuedConnection);
}

AmbientPalette::AmbientPalette(QObject* parent)
    : QObject(parent), state_(std::make_shared<DispatchState>()) {
    state_->owner = this;
    save_timer_.setSingleShot(true);
    save_timer_.setInterval(kSaveDebounceMs);
    connect(&save_timer_, &QTimer::timeout, this, &AmbientPalette::saveCache);

    auto& config = sharedConfig();
    config.instances.emplace_back(this);
    cache_file_ = config.cache_file;
    if (!cache_file_.isEmpty()) {
        loadCache();
    }
}

AmbientPalette::~AmbientPalette() {
    {
        std::lock_guard lock(state_->mutex);
        state_->owner = nullptr;
    }
    auto& instances = sharedConfig().instances;
    std::erase_if(instances, [this](const QPointer<AmbientPalette>& ptr) {
        return ptr.isNull() || ptr.data() == this;
    });
    if (dirty_) {
        save_timer_.stop();
        saveCache();
    }
}

void AmbientPalette::configure(const QString& cache_file) {
    auto& config = sharedConfig();
    config.cache_file = cache_file;
    std::erase_if(config.instances,
                  [](const QPointer<AmbientPalette>& ptr) { return ptr.isNull(); });
    for (const auto& instance : config.instances) {
        if (instance) {
            instance->applyConfiguration(cache_file);
        }
    }
}

void AmbientPalette::attachImageLoader(QNetworkAccessManager* network) {
    QObject::connect(network, &QNetworkAccessManager::finished, network,
                     [network](QNetworkReply* reply) { loaderFinished(*network, *reply); });
    // At the start of ~QObject, on the loader's thread: nothing is posted to it afterwards.
    QObject::connect(network, &QObject::destroyed, [network] {
        auto& loader = imageLoader();
        const std::lock_guard lock(loader.mutex);
        if (loader.network == network) {
            loader.network = nullptr;
        }
    });
    auto& loader = imageLoader();
    const std::lock_guard lock(loader.mutex);
    loader.network = network;
    // Posters asked for before the loader existed; posted, so after the images it loads now.
    for (auto it = loader.wanted.cbegin(); it != loader.wanted.cend(); ++it) {
        postToLoader(*network, it.key());
    }
}

void AmbientPalette::postToLoader(QNetworkAccessManager& network, const QUrl& url) {
    QMetaObject::invokeMethod(
        &network, [network = &network, url] { loadThroughLoader(*network, url); },
        Qt::QueuedConnection);
}

// On the loader's thread.
void AmbientPalette::loadThroughLoader(QNetworkAccessManager& network, const QUrl& url) {
    {
        auto& loader = imageLoader();
        const std::lock_guard lock(loader.mutex);
        if (!loader.wanted.contains(url)) {
            return; // answered meanwhile
        }
    }
    // The page's image (or an earlier ask) is on its way: its answer comes to loaderFinished().
    for (const auto* reply : network.findChildren<QNetworkReply*>(Qt::FindDirectChildrenOnly)) {
        if (reply->isRunning() && reply->request().url() == url) {
            return;
        }
    }
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(kOwnRequest, true);
    request.setTransferTimeout(kNetworkTimeoutMs);
    network.get(request);
}

// On the loader's thread, before the image loader reads the reply.
void AmbientPalette::loaderFinished(QNetworkAccessManager& network, QNetworkReply& reply) {
    const bool own = reply.request().attribute(kOwnRequest).toBool();
    if (own) {
        reply.deleteLater(); // the loader's replies are the loader's
    }
    const auto url = reply.request().url();
    auto& loader = imageLoader();
    std::unique_lock lock(loader.mutex);
    const auto it = loader.wanted.find(url);
    if (it == loader.wanted.end()) {
        return;
    }
    QByteArray bytes;
    if (reply.error() == QNetworkReply::NoError) {
        // Peeked: the image loader reads the same bytes after this.
        bytes = own ? reply.readAll() : reply.peek(reply.bytesAvailable());
    }
    if (bytes.isEmpty() && !own &&
        (reply.error() == QNetworkReply::NoError ||
         reply.error() == QNetworkReply::OperationCanceledError)) {
        // The page's image was dropped, or its bytes were read already: ask for the poster.
        lock.unlock();
        loadThroughLoader(network, url);
        return;
    }
    const auto askers = std::move(it.value());
    loader.wanted.erase(it);
    lock.unlock();
    const auto key = url.toString();
    for (const auto& weak : askers) {
        if (const auto state = weak.lock()) {
            std::lock_guard owner_lock(state->mutex);
            if (QPointer<AmbientPalette> owner = state->owner) {
                QMetaObject::invokeMethod(
                    owner.data(),
                    [owner, key, bytes] {
                        if (owner) {
                            owner->loaderAnswered(key, bytes);
                        }
                    },
                    Qt::QueuedConnection);
            }
        }
    }
}

void AmbientPalette::loaderAnswered(const QString& key, QByteArray bytes) {
    if (!pending_.contains(key)) {
        return;
    }
    if (bytes.isEmpty()) {
        finishExtraction(key, {}, false);
    } else {
        dispatchExtractBytes(key, std::move(bytes));
    }
}

void AmbientPalette::askImageLoader(const QUrl& url) {
    auto& loader = imageLoader();
    const std::lock_guard lock(loader.mutex);
    auto& askers = loader.wanted[url];
    std::erase_if(askers, [](const std::weak_ptr<DispatchState>& weak) { return weak.expired(); });
    askers.push_back(state_);
    if (askers.size() == 1 && loader.network) {
        postToLoader(*loader.network, url);
    } // otherwise asked already, or once the loader exists (attachImageLoader)
}

void AmbientPalette::applyConfiguration(const QString& cache_file) {
    if (cache_file_ == cache_file) {
        return;
    }
    cache_file_ = cache_file;
    if (!cache_file_.isEmpty() && loadCache()) {
        ++revision_;
        emit revisionChanged();
    }
}

QUrl AmbientPalette::wash(const QUrl& picture, bool dark) {
    if (!picture.isValid() || picture.isEmpty()) {
        return {};
    }
    const QString key = picture.toString();
    if (const auto it = cache_.constFind(key); it != cache_.constEnd()) {
        return QUrl(QStringLiteral("image://wash/%1/%2")
                        .arg(dark ? QStringLiteral("dark") : QStringLiteral("light"), toHex(*it)));
    }

    if (!pending_.contains(key) && !failed_.contains(key)) {
        if (picture.isLocalFile()) {
            const QString file_path = picture.toLocalFile();
            if (!file_path.isEmpty()) {
                pending_.insert(key);
                dispatchExtractFile(key, file_path);
            }
        } else if (picture.scheme() == u"http" || picture.scheme() == u"https") {
            pending_.insert(key);
            // A turn later: the page's image, shown by the same change, has asked first and its
            // answer serves both.
            QTimer::singleShot(0, this, [this, picture] { askImageLoader(picture); });
        }
    }
    return {};
}

bool AmbientPalette::pending(const QUrl& picture) const {
    return pending_.contains(picture.toString());
}

AmbientPalette::Grid AmbientPalette::averages(const QImage& image) {
    Grid grid{};
    grid.fill(qRgb(0, 0, 0));
    if (image.isNull()) {
        return grid;
    }
    const auto small =
        image.convertToFormat(QImage::Format_RGB32)
            .scaled(kColumns, kRows, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    for (int y = 0; y < kRows; ++y) {
        for (int x = 0; x < kColumns; ++x) {
            grid.at(static_cast<std::size_t>(y * kColumns + x)) = small.pixel(x, y);
        }
    }
    return grid;
}

void AmbientPalette::dispatchExtractFile(const QString& key, const QString& file_path) {
    const auto state = state_;
    QThreadPool::globalInstance()->start([state, key, file_path]() {
        QImageReader reader(file_path);
        const QImage image = decodeSmall(reader);
        postResult(state, key, averages(image), !image.isNull());
    });
}

void AmbientPalette::dispatchExtractBytes(const QString& key, QByteArray data) {
    const auto state = state_;
    QThreadPool::globalInstance()->start([state, key, bytes = std::move(data)]() mutable {
        QBuffer buffer(&bytes);
        QImageReader reader(&buffer);
        const QImage image = decodeSmall(reader);
        postResult(state, key, averages(image), !image.isNull());
    });
}

void AmbientPalette::finishExtraction(const QString& key, const Grid& grid, bool ok) {
    pending_.remove(key);
    if (ok) {
        failed_.remove(key);
        insertCached(key, grid, true);
    } else {
        failed_.insert(key);
    }
    ++revision_;
    emit revisionChanged();
}

void AmbientPalette::insertCached(const QString& key, const Grid& grid, bool mark_dirty) {
    const bool already_cached = cache_.contains(key);
    cache_.insert(key, grid);
    if (!already_cached) {
        order_.push_back(key);
        while (cache_.size() > kMaxCacheEntries && !order_.empty()) {
            const QString oldest = std::move(order_.front());
            order_.pop_front();
            cache_.remove(oldest);
        }
    }
    if (mark_dirty && !cache_file_.isEmpty()) {
        dirty_ = true;
        if (!save_timer_.isActive()) {
            save_timer_.start();
        }
    }
}

bool AmbientPalette::loadCache() {
    if (cache_file_.isEmpty()) {
        return false;
    }
    QFile file(cache_file_);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError parse_error;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    const QJsonArray entries = doc.object().value(QStringLiteral("entries")).toArray();
    bool loaded_any = false;
    for (const QJsonValue& value : entries) {
        const QJsonObject obj = value.toObject();
        const QString url = obj.value(QStringLiteral("url")).toString();
        const auto grid = fromHex(obj.value(QStringLiteral("grid")).toString());
        if (url.isEmpty() || !grid) {
            continue; // the three colours of version 1, or damaged
        }
        if (!cache_.contains(url)) {
            loaded_any = true;
        }
        insertCached(url, *grid, false);
    }
    return loaded_any;
}

void AmbientPalette::saveCache() {
    dirty_ = false;
    if (cache_file_.isEmpty()) {
        return;
    }
    const QFileInfo info(cache_file_);
    QDir().mkpath(info.absolutePath());

    QJsonArray entries;
    for (const QString& key : order_) {
        const auto it = cache_.constFind(key);
        if (it == cache_.constEnd()) {
            continue;
        }
        QJsonObject entry;
        entry.insert(QStringLiteral("url"), key);
        entry.insert(QStringLiteral("grid"), toHex(it.value()));
        entries.append(entry);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), 2);
    root.insert(QStringLiteral("entries"), entries);

    QSaveFile file(cache_file_);
    if (!file.open(QIODevice::WriteOnly)) {
        return;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    file.commit();
}

QImage WashProvider::requestImage(const QString& id, QSize* size, const QSize& /*requested*/) {
    const auto grid = fromHex(QStringView(id).sliced(id.indexOf(u'/') + 1));
    if (!grid) {
        return {};
    }
    constexpr int kColumns = AmbientPalette::kColumns;
    constexpr int kRows = AmbientPalette::kRows;
    const bool dark = id.startsWith(u"dark/");
    std::array<Tone, std::tuple_size_v<AmbientPalette::Grid>> tones{};
    std::ranges::transform(*grid, tones.begin(),
                           [dark](QRgb average) { return toned(average, dark); });
    const auto at = [&tones](int x, int y) -> const Tone& {
        return tones.at(static_cast<std::size_t>(std::clamp(y, 0, kRows - 1) * kColumns +
                                                 std::clamp(x, 0, kColumns - 1)));
    };

    QImage wash(kWashWidth, kWashHeight, QImage::Format_RGB32);
    for (int py = 0; py < kWashHeight; ++py) {
        const float gy = static_cast<float>(py) / (kWashHeight - 1) * (kRows - 1);
        const int iy = static_cast<int>(gy);
        const auto wy = weights(gy - static_cast<float>(iy));
        auto* line = reinterpret_cast<QRgb*>(wash.scanLine(py));
        for (int px = 0; px < kWashWidth; ++px) {
            const float gx = static_cast<float>(px) / (kWashWidth - 1) * (kColumns - 1);
            const int ix = static_cast<int>(gx);
            const auto wx = weights(gx - static_cast<float>(ix));
            Tone sum;
            for (int j = 0; j < 4; ++j) {
                for (int i = 0; i < 4; ++i) {
                    const auto& tone = at(ix + i - 1, iy + j - 1);
                    const float w =
                        wx.at(static_cast<std::size_t>(i)) * wy.at(static_cast<std::size_t>(j));
                    sum.r += tone.r * w;
                    sum.g += tone.g * w;
                    sum.b += tone.b * w;
                }
            }
            // The weights add up to one.
            line[px] = QColor::fromRgbF(std::min(sum.r, 1.0F), std::min(sum.g, 1.0F),
                                        std::min(sum.b, 1.0F))
                           .rgb();
        }
    }
    if (size) {
        *size = wash.size();
    }
    return wash;
}

} // namespace animehub::app
