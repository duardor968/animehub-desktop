#ifndef ANIMEHUB_CORE_PLAYBACK_MPC_SESSION_H
#define ANIMEHUB_CORE_PLAYBACK_MPC_SESSION_H

#include "platform/message_window.h"
#include "playback_session.h"

#include <QElapsedTimer>
#include <QTimer>

namespace animehub::playback {

// Follows MPC-HC or MPC-BE through the API both offer to the program that starts them with
// /slave: it says the file it plays and, asked, the position. Neither closes when AnimeHub does,
// nor when it stops listening: they go on through their list.
class MpcSession final : public PlaybackSession {
    Q_OBJECT

public:
    MpcSession(library::LibraryRepository& library, const PlayRequest& request,
               QList<PlaylistItem> items, QObject* parent = nullptr);

    // How it is started: in a window of its own, telling this session, the first file at the
    // start position and the list in order. What does not fit goes later, through its API.
    [[nodiscard]] QStringList commandLine(const QString& program, const PlayRequest& request);
    // The process started with it.
    void started(qint64 pid);

protected:
    void seek(qint64 ms) override;
    void stopFollowing() override;
    void closePlayer() override;

private:
    void receive(quint32 number, const QString& text);
    void ask();

    platform::MessageWindow window_;
    qsizetype listed_ = 0;
    QTimer timer_;
    QElapsedTimer waiting_;
    bool connected_ = false;
    bool closing_ = false;
    bool file_known_ = false; // the position it tells is of the file it named
    bool stopped_ = false;
};

} // namespace animehub::playback

#endif // ANIMEHUB_CORE_PLAYBACK_MPC_SESSION_H
