#ifndef ANIMEHUB_APP_AMBIENT_PALETTE_H
#define ANIMEHUB_APP_AMBIENT_PALETTE_H

#include <QColor>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <QtQmlIntegration>

#include <deque>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;

namespace animehub::app {

// Extracts dark-safe dominant ambient colours from a poster once off the UI thread, caches them
// in memory and on disk, and notifies QML bindings through `revision` when new colours arrive.
// A remote poster is read through the QML image loader's network access, the only owner of the
// images' disk cache: from that cache, from the answer to the page's own image, or from a single
// download that the cache then keeps for that image.
class AmbientPalette : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)

public:
    struct Palette {
        QColor primary;
        QColor secondary;
        QColor tertiary;

        bool operator==(const Palette&) const = default;
    };

    explicit AmbientPalette(QObject* parent = nullptr);
    ~AmbientPalette() override;

    [[nodiscard]] int revision() const {
        return revision_;
    }

    Q_INVOKABLE QVariantMap colorsFor(const QUrl& posterUrl);

    [[nodiscard]] static Palette extractFromImage(const QImage& image);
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
                           const Palette& palette, bool ok);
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
    void finishExtraction(const QString& key, const Palette& palette, bool ok);
    void insertCached(const QString& key, const Palette& palette, bool mark_dirty);
    bool loadCache();
    void saveCache();

    std::shared_ptr<DispatchState> state_;
    QString cache_file_;
    QHash<QString, Palette> cache_;
    std::deque<QString> order_;
    QSet<QString> pending_;
    QSet<QString> failed_;
    QTimer save_timer_;
    int revision_ = 0;
    bool dirty_ = false;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_AMBIENT_PALETTE_H
