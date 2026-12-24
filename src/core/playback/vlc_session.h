#ifndef ANIMEHUB_CORE_PLAYBACK_VLC_SESSION_H
#define ANIMEHUB_CORE_PLAYBACK_VLC_SESSION_H

#include "playback_session.h"

#include <QElapsedTimer>
#include <QHash>
#include <QNetworkAccessManager>
#include <QTimer>

#include <functional>

class QJsonObject;
class QNetworkReply;

namespace animehub::playback {

// The HTTP interface a VLC is started with: on this computer only, with a free port and a
// password of its own, both gone with its window.
struct VlcInterface {
    quint16 port = 0;
    QString password;

    [[nodiscard]] static VlcInterface create();
};

// How VLC is started for `items`: a window of its own, whatever its settings say about reusing
// one, with that interface, the first file at the start position and the list in order. The
// options are this run's: VLC does not save them.
[[nodiscard]] CommandLine vlcCommandLine(const QString& program, const PlayRequest& request,
                                         const QList<PlaylistItem>& items,
                                         const VlcInterface& control);

// Follows a VLC through its HTTP interface, asked once a second.
class VlcSession final : public PlaybackSession {
    Q_OBJECT

public:
    // `listed`: how many of the items its command line took; the rest go by HTTP.
    VlcSession(library::LibraryRepository& library, const PlayRequest& request,
               QList<PlaylistItem> items, qsizetype listed, VlcInterface control,
               QObject* parent = nullptr);

protected:
    void stopFollowing() override;
    void closePlayer() override;

private:
    using Handler = std::function<void(const QJsonObject& answer)>;

    void ask();
    // One request at a time; `handler` gets the answer when it is VLC's.
    void get(const QString& resource, const QString& query, Handler handler);
    void failed(QNetworkReply& reply);
    void answered(const QJsonObject& status);
    void followStatus(const QJsonObject& status);
    void applyStatus(const QJsonObject& status, const QString& file);
    void enqueueRest();

    VlcInterface control_;
    qsizetype listed_;
    QNetworkAccessManager network_;
    QTimer timer_;
    QElapsedTimer waiting_;
    bool busy_ = false;
    bool connected_ = false;
    bool closing_ = false;
    QHash<int, QString> files_; // VLC's playlist: id, path
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_VLC_SESSION_H
