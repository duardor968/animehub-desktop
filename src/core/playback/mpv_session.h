#ifndef ANIMEHUB_CORE_PLAYBACK_MPV_SESSION_H
#define ANIMEHUB_CORE_PLAYBACK_MPV_SESSION_H

#include "playback_session.h"

#include <QByteArray>
#include <QJsonObject>
#include <QLocalSocket>

namespace animehub::playback {

// Follows mpv, or a player built on it that opens mpv's IPC server (Celluloid): it reports the
// file it plays, its position and its end.
class MpvSession final : public PlaybackSession {
    Q_OBJECT

public:
    // `server`: what QLocalSocket takes for the IPC server the player was told to open.
    // `appends`: loadfile commands for its playlist, sent once it answers.
    // `celluloid`: it was given the start position for every file, so it is taken back once the
    // first one plays; and with a window already open it hands the files over to it and leaves.
    MpvSession(library::LibraryRepository& library, const PlayRequest& request,
               QList<PlaylistItem> items, QString server, QList<QJsonObject> appends,
               bool celluloid, QObject* parent = nullptr);
    ~MpvSession() override;

    // Starts knocking on the server, which opens a moment after the player does.
    void connectToPlayer();

protected:
    void seek(qint64 ms) override;
    void stopFollowing() override;
    void closePlayer() override;
    void playerExited() override;

private:
    void read();
    void handleMessage(const QByteArray& line);
    void send(const QJsonValue& command);

    QString server_;
    QList<QJsonObject> appends_;
    bool celluloid_;
    bool start_taken_back_ = false;
    QLocalSocket socket_;
    QByteArray buffer_;
    bool connected_ = false;
    bool closing_ = false;
    int attempts_ = 0;
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_MPV_SESSION_H
