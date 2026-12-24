#ifndef ANIMEHUB_APP_NOTICE_POSTERS_H
#define ANIMEHUB_APP_NOTICE_POSTERS_H

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>

namespace animehub::app {

// Posters as files a notice can show: the system reads them from disk, in the square it leaves
// beside the text. They come from the cache the window's images fill, or from the network when
// they are not there. Reading, decoding and writing happen off the window's thread.
class NoticePosters final : public QObject {
public:
    using Done = std::function<void(const QString& file)>;

    NoticePosters(QNetworkAccessManager& network, QString image_cache, QString folder,
                  QObject* parent = nullptr);

    // `done` runs on this object's thread, with an empty name when there is no poster to show.
    void fetch(const QUrl& url, Done done);

private:
    void download(const QUrl& url, const QString& file, Done done);

    QNetworkAccessManager& network_;
    QString image_cache_;
    QString folder_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_NOTICE_POSTERS_H
