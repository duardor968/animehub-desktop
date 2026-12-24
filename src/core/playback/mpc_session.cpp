#include "mpc_session.h"

#include <utility>

namespace animehub::playback {
namespace {

using namespace std::chrono_literals;

constexpr auto kAskInterval = 1s;
constexpr qint64 kPatienceMs = 60'000;

// The numbers of MpcApi.h, the same in both players.
enum FromPlayer : quint32 {
    kConnect = 0x50000000,
    kState = 0x50000001,      // of the file: 0 closed, 1 loading, 2 loaded, 3 closing, 4 failed
    kPlayMode = 0x50000002,   // 0 playing, 1 paused, 2 stopped
    kNowPlaying = 0x50000003, // title|author|description|file|seconds
    kCurrentPosition = 0x50000007, // seconds
    kNotifySeek = 0x50000008,      // seconds
    kDisconnect = 0x5000000B
};
enum ToPlayer : quint32 {
    kAddToPlaylist = 0xA0001000,
    kSetPosition = 0xA0002000, // seconds
    kGetCurrentPosition = 0xA0003004
};

// "31.310", with a comma in some languages.
qint64 milliseconds(QString seconds) {
    return static_cast<qint64>(seconds.replace(u',', u'.').toDouble() * 1000.0);
}

} // namespace

MpcSession::MpcSession(library::LibraryRepository& library, const PlayRequest& request,
                       QList<PlaylistItem> items, QObject* parent)
    : PlaybackSession(library, request, std::move(items), parent) {
    connect(&window_, &platform::MessageWindow::received, this, &MpcSession::receive);
    connect(&timer_, &QTimer::timeout, this, &MpcSession::ask);
}

QStringList MpcSession::commandLine(const QString& program, const PlayRequest& request) {
    QStringList options{QStringLiteral("/new"), QStringLiteral("/slave"), window_.id()};
    if (request.startMs > 0) {
        options << QStringLiteral("/start") << QString::number(request.startMs);
    }
    CommandLine line(program, options);
    for (const auto& item : items()) {
        if (!line.addFile({item.filePath})) {
            break;
        }
    }
    listed_ = line.files();
    return line.arguments();
}

void MpcSession::started(qint64 pid) {
    watchProcess(pid);
    window_.listenTo(pid);
    waiting_.start();
    timer_.start(kAskInterval);
}

void MpcSession::seek(qint64 ms) {
    window_.send(kSetPosition, {QString::number(ms / 1000)});
}

void MpcSession::stopFollowing() {
    timer_.stop();
    window_.disconnect(this);
}

void MpcSession::closePlayer() {
    closing_ = true;
    window_.closeOther(); // once it connected
}

void MpcSession::ask() {
    if (!connected_) {
        if (waiting_.hasExpired(kPatienceMs)) {
            timer_.stop();
            emit unreachable();
        }
        return;
    }
    if (!following()) {
        return;
    }
    if (stopped_ || !file_known_) {
        nothingPlaying();
    }
    if (!file_known_) {
        return;
    }
    if (listed_ < items().size()) {
        QStringList rest;
        for (auto i = listed_; i < items().size(); ++i) {
            rest.append(items().at(i).filePath);
        }
        if (window_.send(kAddToPlaylist, rest)) {
            listed_ = items().size();
        }
        return;
    }
    window_.send(kGetCurrentPosition, {QString()});
}

void MpcSession::receive(quint32 number, const QString& text) {
    if (number == kConnect) {
        connected_ = true;
        if (closing_) {
            closePlayer();
        }
    } else if (number == kDisconnect) {
        timer_.stop();
        emit gone();
    } else if (number == kState) {
        file_known_ = file_known_ && text == u"2";
    } else if (number == kPlayMode) {
        stopped_ = text == u"2";
        setPaused(text == u"1");
    } else if (number == kNowPlaying) {
        // From the end: a title may carry a "|", a file name cannot.
        const auto duration = text.lastIndexOf(u'|');
        const auto file = duration > 0 ? text.lastIndexOf(u'|', duration - 1) : -1;
        if (file < 0) {
            return;
        }
        playing(text.sliced(file + 1, duration - file - 1));
        setDuration(milliseconds(text.sliced(duration + 1)));
        file_known_ = true;
    } else if ((number == kCurrentPosition || number == kNotifySeek) && file_known_ && !stopped_) {
        setPosition(milliseconds(text));
    }
}

} // namespace animehub::playback
