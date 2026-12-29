#include "library_turn.h"

#include "backup/restore.h"
#include "platform/file_use.h"
#include "update/ahpack.h"
#include "update/update_service.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QLocalSocket>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <optional>

namespace animehub::app {
namespace {

using update::UpdateService;

// Whom a start waits for.
enum class Wait {
    Earlier, // a version before 1.0, or the one an update replaces: it has no lock, or has to go
    Other,   // the one with the lock
};

class Taking {
public:
    Taking(platform::FileLock& lock, StartRequest& request, const TurnLimits& limits)
        : lock_(lock), request_(request), limits_(limits),
          program_(QFileInfo(QCoreApplication::applicationFilePath()).fileName()) {
        since_.start();
    }

    Turn wait() {
        if (const auto turn = attempt()) {
            return *turn;
        }
        QEventLoop loop;
        std::optional<Turn> turn;
        const auto end = [&](std::optional<Turn> with) {
            turn = with;
            if (turn) {
                loop.quit();
            }
        };
        QTimer again;
        QObject::connect(&again, &QTimer::timeout, &loop, [&] {
            end(attempt());
            if (!turn && isLong()) {
                if (!request_.asks) {
                    end(Turn::Elsewhere);
                } else if (!box_) {
                    ask([&] { end(Turn::Elsewhere); });
                }
            }
        });
        again.start(std::chrono::milliseconds(200));
        loop.exec();
        // Without a turn, the session is closing.
        return turn.value_or(Turn::Elsewhere);
    }

private:
    std::optional<Turn> attempt() {
        const bool earlier = !request_.installFolder.isEmpty() &&
                             UpdateService::isEarlierCopyRunning(request_.installFolder);
        const auto taken = lock_.take();
        if (taken == platform::FileLock::Take::Busy) {
            waitFor(Wait::Other);
#ifdef Q_OS_WIN
            const bool leaves = earlier && (request_.updated || hasLockEarlier());
#else
            const bool leaves = request_.updated; // the version that started this one
#endif
            if (tell(leaves ? kQuitMessage : request_.message) && !leaves) {
                return Turn::Elsewhere;
            }
        }
        // Only now: whoever had the lock may have started an update as it left.
        if (leavesItToTheUpdate(taken == platform::FileLock::Take::Taken)) {
            lock_.release();
            return Turn::Elsewhere;
        }
        if (taken == platform::FileLock::Take::Failed) {
            return Turn::Failed;
        }
        if (taken == platform::FileLock::Take::Busy) {
            return std::nullopt;
        }
        // Whoever listens without the lock is a version before 1.0. After an update it has to
        // leave; opened from another folder, it goes on.
        const bool leaves = request_.updated || earlier;
        const bool listens = tell(leaves ? kQuitMessage : request_.message);
        if (listens && !leaves) {
            lock_.release();
            return Turn::Elsewhere;
        }
        // One that is leaving stops listening long before it closes the library, and one that is
        // starting opens it long before it listens or shows its window. A copy with a window and
        // without the library has another profile, or says why it could not open.
        has_library_ = listens || !holders(Wait::Earlier).isEmpty();
        if (has_library_ ||
            (earlier && UpdateService::isEarlierCopyStarting(request_.installFolder) &&
             !(wait_ == Wait::Earlier && hasWaited(limits_.starting)))) {
            waitFor(Wait::Earlier);
            replaced_ = replaced_ || earlier;
            return std::nullopt;
        }
        // The updater does it when it can: here, only once it has ended for sure.
        if (!earlier && !request_.installFolder.isEmpty() && (replaced_ || !request_.updated)) {
            UpdateService::removeEarlierCopy(request_.installFolder);
        }
        if (const auto version = !earlier && !request_.updated && request_.putUpdate
                                     ? request_.putUpdate()
                                     : std::nullopt) {
            openLater(*version);
            lock_.release();
            return Turn::Elsewhere;
        }
        return Turn::Mine;
    }

    // Whether the one with the lock is a copy that the updater moved aside, and not the new version
    // beside it: opened again, that one has only to show itself.
    [[nodiscard]] bool hasLockEarlier() const {
        return std::ranges::any_of(
            platform::processesUsing(lock_.path(), QStringLiteral("AnimeHub.exe")),
            [this](qint64 process) {
                return UpdateService::isEarlierCopy(request_.installFolder, process);
            });
    }

    // Whether this folder is being updated: then AnimeHub is opened later, from outside, and this
    // start has to end. Were it to wait, the updater could not put back what it has loaded. An
    // update that was cut short goes on now, when nobody else has the library.
    [[nodiscard]] bool leavesItToTheUpdate(bool alone) const {
        if (request_.updated || request_.installFolder.isEmpty()) {
            return false;
        }
        QString version;
        if (const auto update = UpdateService::runningUpdate(request_.installFolder)) {
            version = update->newVersion;
            // This one has run as far as the updater asks of the new version, and the one it
            // started may be slow.
            if (version == QCoreApplication::applicationVersion()) {
                UpdateService::signalHealthy(update->verifyToken);
            }
        } else if (const auto cut_short =
                       alone ? UpdateService::resumeUpdate(request_.installFolder, !request_.asks)
                             : std::nullopt) {
            version = *cut_short;
        } else if (UpdateService::isEarlierCopy(request_.installFolder,
                                                QCoreApplication::applicationPid())) {
            // Moved aside as it started, by an update that has ended since. The version in its
            // place, with the lock, waits for this one to leave: it is opened instead.
            version = replacing();
        } else {
            return false;
        }
        openLater(version);
        return true;
    }

    // The version in the place of this one, which knows what this one was opened with. One that was
    // put back may not: then, this one.
    [[nodiscard]] QString replacing() const {
        const auto mine = QCoreApplication::applicationVersion();
        const auto there = update::loadInstalledManifest(
            QDir(request_.installFolder).filePath(QStringLiteral("installed-manifest.json")));
        return there && update::SemVer::parse(there->version) > update::SemVer::parse(mine)
                   ? there->version
                   : mine;
    }

    // As this start was opened, once the update of its folder to `version` ends.
    void openLater(const QString& version) const {
        auto arguments = backup::restartArguments(QCoreApplication::arguments().sliced(1));
        if (!request_.asks) {
            arguments << QStringLiteral("--tray");
        }
        UpdateService::openOnceUpdated(request_.installFolder, version, arguments, !request_.asks);
    }

    void waitFor(Wait whom) {
        if (wait_ != whom) {
            wait_ = whom;
            since_.start();
            box_.reset();
        }
    }
    [[nodiscard]] bool hasWaited(std::chrono::milliseconds limit) const {
        return since_.durationElapsed() >= limit;
    }
    // Whether the wait has to be told, or given up.
    [[nodiscard]] bool isLong() const {
        if (!request_.asks || wait_ == Wait::Other) {
            return hasWaited(limits_.starting);
        }
        return wait_ == Wait::Earlier && has_library_ && hasWaited(limits_.leaving);
    }

    // The processes of AnimeHub that have what this start waits for.
    [[nodiscard]] QList<qint64> holders(Wait whom) const {
        const auto file = whom == Wait::Other ? lock_.path() : backup::libraryPath(request_.data);
        return platform::isFileInUse(file) ? platform::processesUsing(file, program_)
                                           : QList<qint64>{};
    }

    // Whether an AnimeHub listens. One that has been told keeps the connection until it gets to
    // it, or ends; then the next one, if there is, is told.
    bool tell(const QByteArray& message) {
        if (socket_.state() == QLocalSocket::ConnectedState && said_ == message) {
            return true;
        }
        socket_.abort();
        socket_.connectToServer(instanceName(request_.data));
        if (!socket_.waitForConnected(500)) {
            socket_.abort();
            return false;
        }
        said_ = message;
        if (!message.isEmpty()) {
            socket_.write(message);
            socket_.waitForBytesWritten(500);
        }
        if (request_.message == kQuitMessage) {
            socket_.waitForDisconnected(1000); // `--quit` ends, if it can, once it has quit
        }
        return true;
    }

    template <class GiveUp> void ask(GiveUp give_up) {
        const bool earlier = wait_ == Wait::Earlier;
        const bool here = earlier || !holders(Wait::Other).isEmpty();
        QString text;
        QString detail;
        if (earlier) {
            text = QStringLiteral("La versión anterior de AnimeHub sigue abierta.");
            detail = QStringLiteral("AnimeHub %1 se abrirá en cuanto se cierre. Si no responde, "
                                    "fuerza su cierre: tu biblioteca y tus descargas se conservan.")
                         .arg(QCoreApplication::applicationVersion());
        } else if (here) {
            text = QStringLiteral("AnimeHub ya está abierto, pero no responde.");
            detail = QStringLiteral("Si no se muestra en un momento, fuerza su cierre y se abrirá "
                                    "de nuevo: tu biblioteca y tus descargas se conservan.");
        } else {
            text = QStringLiteral(
                "AnimeHub está abierto con esta biblioteca en otra cuenta o en otro equipo.");
            detail = QStringLiteral("Aquí se abrirá en cuanto se cierre allí.");
        }
        box_ = std::make_unique<QMessageBox>(QMessageBox::Information, QStringLiteral("AnimeHub"),
                                             text);
        box_->setInformativeText(detail);
        const QAbstractButton* force =
            here ? box_->addButton(QStringLiteral("Forzar cierre"), QMessageBox::DestructiveRole)
                 : nullptr;
        box_->setDefaultButton(
            box_->addButton(QStringLiteral("Cancelar"), QMessageBox::RejectRole));
        QObject::connect(box_.get(), &QMessageBox::finished, box_.get(), [this, force, give_up] {
            if (box_->clickedButton() != force || force == nullptr) {
                give_up();
                return;
            }
            for (const auto process : holders(*wait_)) {
                platform::endProcess(process);
            }
            since_.start(); // asked again if it is still there
            box_.release()->deleteLater();
        });
        box_->open();
    }

    platform::FileLock& lock_;
    StartRequest& request_;
    TurnLimits limits_;
    QString program_;
    QElapsedTimer since_; // the wait for wait_
    std::optional<Wait> wait_;
    std::unique_ptr<QMessageBox> box_;
    QLocalSocket socket_;
    QByteArray said_;
    bool has_library_ = false; // the earlier version, for sure
    bool replaced_ = false;    // there was a copy the updater moved aside
};

} // namespace

QString instanceName(const QString& data_directory) {
    const auto key = QDir::cleanPath(QDir(data_directory).absolutePath()).toLower().toUtf8();
    return QStringLiteral("animehub-") +
           QString::fromLatin1(
               QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(16));
}

QString lockPath(const QString& data_directory) {
    return QDir(data_directory).filePath(QStringLiteral("animehub.lock"));
}

Turn takeLibrary(platform::FileLock& lock, StartRequest& request, const TurnLimits& limits) {
    return Taking(lock, request, limits).wait();
}

} // namespace animehub::app
