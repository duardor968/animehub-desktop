#ifndef ANIMEHUB_CORE_LIBRARY_DISK_REQUESTS_H
#define ANIMEHUB_CORE_LIBRARY_DISK_REQUESTS_H

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSemaphore>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>

namespace animehub::library {

// The one place for what needs a disk: one that sleeps takes seconds to answer, another never does,
// and the window waits for neither. One that is awake answers in time for what was asked to be done
// at once; what is left waits here, with what it was asked about.
class DiskRequests final : public QObject {
    Q_OBJECT

public:
    struct Paths {
        QStringList files;
        QStringList folders;

        [[nodiscard]] bool empty() const {
            return files.isEmpty() && folders.isEmpty();
        }
        bool operator==(const Paths&) const = default;
    };
    // Runs what it is given with what a look found, for nobody to ask the disks again; false when
    // what it was looked with is outdated and the pool must look again.
    using Found = std::function<bool(const std::function<void()>& act)>;
    // The look at some disks, on whichever thread it is run.
    using Look = std::function<Found()>;
    // Whether what runs now has found those already: they are not asked for again.
    using Known = std::function<bool(const Paths& paths)>;
    // Waits for `answered` on the window's thread, `at_most` that long: whether it came.
    using Patience = std::function<bool(QSemaphore& answered, std::chrono::nanoseconds at_most)>;

    struct Request {
        // Nothing is done once it is gone.
        QPointer<QObject> who;
        // Of several with the same name from one `who`, only the last is done. Each one counts
        // without a name.
        QString what;
        // Those of one line are done in the order they were asked for.
        QString line;
        Paths paths;
        // Whether there is still something to do when the disks answer; always, when not given.
        std::function<bool()> stands;
        std::function<void()> act;
        // The person waits for it: see awaited().
        bool asked = false;
    };

    // The window gives the disks `kPatience` in each turn, however many are asked in it.
    static constexpr std::chrono::milliseconds kPatience{8};
    // And says that it waits after this: one that is awake never takes that long.
    static constexpr std::chrono::milliseconds kSaid{200};

    DiskRequests(std::function<Look(const Paths& paths)> look_at, Known known, Patience patience,
                 QObject* parent = nullptr);

    // Whether it is done, in this same turn, or there was nothing to do; else, it waits.
    bool ask(Request request);
    [[nodiscard]] bool waits(const QObject* who, const QString& what) const;
    // Whether none of `paths`'s folders already has an unanswered look in flight.
    [[nodiscard]] bool patient(const Paths& paths) const;
    // Drops any waiting request of `who` with name `what`, updating awaited().
    void cancel(const QObject* who, const QString& what);
    // Nothing of what waits is done: AnimeHub closes.
    void drop();

signals:
    // Something the person asked for waits for a disk, or nothing does any more.
    void awaited(bool waits);

private:
    // Some disks being asked, for every request about the same paths.
    struct Round {
        Paths paths;
        QSemaphore answered;
        std::atomic<bool> done{false};
        Found found;
    };
    struct Waiting {
        quint64 id = 0;
        Request request;
        std::shared_ptr<Round> round; // none while another one of its line goes first
        QElapsedTimer since;
    };

    void look(Waiting& waiting);
    void answer(const std::shared_ptr<Round>& round);
    static void run(const Request& request, const Found& found);
    // Once one has left: the next of its line has its turn, and the person is told.
    void settle();
    void tell();

    std::function<Look(const Paths& paths)> look_at_;
    Known known_;
    Patience patience_;
    QList<Waiting> waiting_;             // in the order they were asked for
    QList<std::weak_ptr<Round>> rounds_; // looks still on their way, also of replaced requests
    quint64 last_id_ = 0;
    std::chrono::nanoseconds spent_{0}; // in this turn
    QTimer said_timer_;
    bool said_ = false;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_DISK_REQUESTS_H
