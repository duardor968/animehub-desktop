#ifndef ANIMEHUB_APP_AMBIENT_PALETTE_H
#define ANIMEHUB_APP_AMBIENT_PALETTE_H

#include <QHash>
#include <QImage>
#include <QObject>
#include <QQuickImageProvider>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QtQmlIntegration>

#include <array>
#include <deque>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;

namespace animehub::app {

// The colours of a picture, for the wash a page's art leaves on the canvas (Backdrop.qml): averages
// over a coarse grid, taken once off the UI thread and kept in memory and on disk. QML bindings
// follow new ones through `revision`; WashProvider paints them.
// A remote poster is read through the QML image loader's network access, the only owner of the
// images' disk cache: from that cache, from the answer to the page's own image, or from a single
// download that the cache then keeps for that image.
class AmbientPalette : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)

public:
    static constexpr int kColumns = 5;
    static constexpr int kRows = 3;
    // Row by row from the top left.
    using Grid = std::array<QRgb, static_cast<std::size_t>(kColumns) * kRows>;

    explicit AmbientPalette(QObject* parent = nullptr);
    ~AmbientPalette() override;

    [[nodiscard]] int revision() const {
        return revision_;
    }

    // The wash of a picture's colours as an image source; empty until they are known, and for good
    // when the picture cannot be had.
    Q_INVOKABLE QUrl wash(const QUrl& picture, bool dark);
    // Whether its colours are still on their way.
    Q_INVOKABLE [[nodiscard]] bool pending(const QUrl& picture) const;

    [[nodiscard]] static Grid averages(const QImage& image);
    // Where the extracted colours are kept between runs.
    static void configure(const QString& cache_file);
    // The QML image loader's network access, with its disk cache; called on its thread when it
    // is created (QQmlNetworkAccessManagerFactory::create). Posters asked for before wait for it.
    static void attachImageLoader(QNetworkAccessManager* network);

signals:
    void revisionChanged();

private:
    struct DispatchState;
    struct ImageLoader;

    static void postResult(const std::shared_ptr<DispatchState>& state, const QString& key,
                           const Grid& grid, bool ok);
    static ImageLoader& imageLoader();
    static void postToLoader(QNetworkAccessManager& network, const QUrl& url);
    // On the loader's thread: waits for the page's image, or asks for the poster itself.
    static void loadThroughLoader(QNetworkAccessManager& network, const QUrl& url);
    static void loaderFinished(QNetworkAccessManager& network, QNetworkReply& reply);
    void applyConfiguration(const QString& cache_file);
    void askImageLoader(const QUrl& url);
    // The poster's bytes from the image loader; empty when it could not be had.
    void loaderAnswered(const QString& key, QByteArray bytes);
    void dispatchExtractFile(const QString& key, const QString& file_path);
    void dispatchExtractBytes(const QString& key, QByteArray data);
    void finishExtraction(const QString& key, const Grid& grid, bool ok);
    void insertCached(const QString& key, const Grid& grid, bool mark_dirty);
    bool loadCache();
    void saveCache();

    std::shared_ptr<DispatchState> state_;
    QString cache_file_;
    QHash<QString, Grid> cache_;
    std::deque<QString> order_;
    QSet<QString> pending_;
    QSet<QString> failed_;
    QTimer save_timer_;
    int revision_ = 0;
    bool dirty_ = false;
};

// "image://wash/<dark|light>/<the grid in hex>": a soft field of those colours, toned so the
// theme's text reads on it. Painted on the image loader's thread.
class WashProvider final : public QQuickImageProvider {
public:
    WashProvider()
        : QQuickImageProvider(QQuickImageProvider::Image, ForceAsynchronousImageLoading) {}

    QImage requestImage(const QString& id, QSize* size, const QSize& requested) override;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_AMBIENT_PALETTE_H
