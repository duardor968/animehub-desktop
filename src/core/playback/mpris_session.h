#ifndef ANIMEHUB_CORE_PLAYBACK_MPRIS_SESSION_H
#define ANIMEHUB_CORE_PLAYBACK_MPRIS_SESSION_H

#include "playback_session.h"

#include <QDBusConnection>
#include <QDBusServiceWatcher>
#include <QElapsedTimer>
#include <QTimer>
#include <QVariantMap>

namespace animehub::playback {

// Follows any Linux player over MPRIS2, the desktop's media interface: it says the file, the
// position and the length, asked once a second.
//
// What it cannot do: the start position is a jump after opening, as no player takes it on its
// command line (the beginning may be seen for a moment); the end of a file is known by its last
// position, not told; and a player with one interface for several windows (Showtime) only tells
// about the one in use.
class MprisSession final : public PlaybackSession {
    Q_OBJECT

public:
    // `name`: the player's, after "org.mpris.MediaPlayer2." ("haruna"); it may add an instance.
    // Of those on the bus, the one that plays a file of `items` is followed, so a window of the
    // person's with something else is never touched.
    MprisSession(library::LibraryRepository& library, const PlayRequest& request,
                 QList<PlaylistItem> items, const QString& name, QObject* parent = nullptr);

protected:
    void seek(qint64 ms) override;
    void stopFollowing() override;
    void closePlayer() override;
    // It closed, or it left the files to a window already open.
    void playerExited() override;

private:
    void ask();
    void look();
    void askOf(const QString& service);
    void received(const QString& service, const QVariantMap& properties);
    void follow(const QString& service);

    QString prefix_;
    QDBusConnection bus_;
    QDBusServiceWatcher watcher_;
    QTimer timer_;
    QElapsedTimer waiting_;
    QString service_; // the one followed
    int pending_ = 0; // answers on their way
    bool closing_ = false;
    std::optional<qint64> exited_at_ms_; // on waiting_
    QVariant track_;                     // the one on view, as the player names it
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_MPRIS_SESSION_H
