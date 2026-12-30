#ifndef ANIMEHUB_APP_DOWNLOAD_REQUESTS_H
#define ANIMEHUB_APP_DOWNLOAD_REQUESTS_H

#include "downloads/download_manager.h"
#include "library/library_service.h"

#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <qqmlintegration.h>

#include <functional>

namespace animehub::app {

// Asks for episodes for whoever does it: an anime's page, a card, a menu, the playlist, a notice.
// It puts them in the queue or leaves them for later, as Ajustes › Descargas says, and tells it in
// one way everywhere: what went in, why it waits if it waits and how to go on, always with
// "Deshacer", which leaves the queue and the library as they were. Many at once are asked first.
class DownloadRequests final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

public:
    static constexpr int kConfirmFrom = 25;

    struct Work {
        QString slug;
        QString title;
        QList<double> numbers;
        bool single = false; // one file: its title says it all
        // What asking for it changes in the library, once something of it is in Descargas.
        std::function<library::Stored<void>()> join;
    };
    // What a button that asks for episodes does.
    struct Offer {
        QList<double> numbers;
        bool later = false; // it leaves them for later
    };

    DownloadRequests(downloads::DownloadManager& downloads, library::LibraryService& library,
                     QObject* parent = nullptr);

    // Whether what is asked for is left for later.
    [[nodiscard]] bool later() const {
        return later_;
    }
    // Of the episodes without a video, `fresh` are in no list and `held` were left for later. While
    // asking leaves them for later, those are offered once there is nothing else to add: to start.
    [[nodiscard]] Offer offer(const QList<double>& fresh, const QList<double>& held) const;

    // Asks for them, once confirmed if they are many, unless they were already (`confirmed`);
    // `then` runs when it is done. An episode left for later starts when nothing else is asked for
    // with it.
    void ask(QList<Work> works, std::function<void()> then = {}, bool confirmed = false);
    // What is in the queue leaves it for later, whatever the setting says.
    void moveToLater(const QList<qint64>& ids);
    // What was left for later is out of Descargas.
    void removeFromLater(const QList<qint64>& ids);
    // What becomes of as many left for later at their hour: "Empiezan a las 23:00", or that they
    // only join the queue, when it is paused or not in its hours by then.
    [[nodiscard]] QString hourText(int count, const QDateTime& at) const;
    // The same of an hour being chosen, with its day: "Hoy a las 23:00".
    [[nodiscard]] QString hourText(int count, const QDateTime& at, const QDateTime& now) const;
    // What was left for later goes in line, or ahead of it; `left` says what of it does not.
    void start(const QList<qint64>& ids, bool force = false, const QString& left = {});

    Q_INVOKABLE void confirm();
    // Reverts what was last told with a `change`.
    Q_INVOKABLE void undo();
    // The way out of the last notice: goes on with what it said that waits, or to what there is to
    // clean when it does not fit.
    Q_INVOKABLE void proceed();

signals:
    void confirmationNeeded(const QString& title, const QString& text, const QString& action);
    // `way_out` is empty when nothing waits. `change` says what was done, for whoever takes it back
    // once this is out of sight; empty when nothing was. `again`: it is the one told before, now
    // that the disk has said what does not fit; something else may have been done since.
    void told(const QString& text, const QString& way_out, const QString& change, bool problem,
              bool again = false);
    // It was gone on with, whole, since: there is nothing of it left to take back.
    void undoDeclined();
    void laterChanged();
    void storageAsked(); // Ajustes › Almacenamiento

private:
    // What went into Descargas, or on, of one or several works.
    struct Moved {
        QList<qint64> ids;
        // The rows as they were: of those already there, and the finished ones these replace.
        QList<downloads::Task> before;
        QList<library::WorkChange> joined;
        QStringList works; // as the notice names them
        int episodes = 0;
        int already = 0;
        bool stopped = false; // one of those already there is not going on
        QStringList problems;
        QString left; // what was not taken, and why

        void refuse(const QString& why) {
            if (!problems.contains(why)) {
                problems.append(why);
            }
        }
    };

    [[nodiscard]] bool pressedTwice(const QList<qint64>& ids) const;
    void release(const QList<qint64>& ids, bool force, const QString& left,
                 const QList<Work>& asked = {});
    void add(const QList<Work>& works); // once their disks answer
    void addNow(const QList<Work>& works);
    // Only what is in Descargas joins the library: a refused download leaves it as it was.
    void join(const Work& work, Moved& moved);
    // `missing` is what the disk lacks for the line with it, once that is known.
    void tell(const Moved& moved, bool later, bool force, qint64 missing = 0);
    void askRoom(const Moved& moved, bool later, bool force);
    // Whether there was any of it to take back; the same in `undo_`.
    bool takeBack(const Moved& moved);
    // Whether the queue, as it is now, downloads at that hour.
    [[nodiscard]] bool queueGoesAt(const QDateTime& at) const;

    downloads::DownloadManager& downloads_;
    library::LibraryService& library_;
    bool later_ = false;
    QSet<qint64> just_left_; // for later, at that time
    QElapsedTimer left_at_;
    int turn_ = 0; // one more with each notice and each undo: the disk answers for the last
    std::function<void()> confirmed_; // what the last question is about
    std::function<bool()> undo_;
    std::function<void()> proceed_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_DOWNLOAD_REQUESTS_H
