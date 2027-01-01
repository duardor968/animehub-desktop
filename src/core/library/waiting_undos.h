#ifndef ANIMEHUB_CORE_LIBRARY_WAITING_UNDOS_H
#define ANIMEHUB_CORE_LIBRARY_WAITING_UNDOS_H

#include "whereabouts.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace animehub::library {

class LibraryService;

// What the person takes back that has files in the bin. It is done at once when their disks are
// there; while one is not, it waits here for it, apart from what is done afterwards, until the disk
// is back or the person gives it up.
class WaitingUndos final : public QObject {
    Q_OBJECT

public:
    struct Undo {
        QPointer<QObject> who; // nothing is done once it is gone
        QString text;          // what it takes back, as it was told
        QStringList files;     // where they go back to
        // Whether it went well and nobody has said so yet.
        std::function<bool()> back;
    };
    struct Waiting {
        QString text;
        FileState why = FileState::Away;
        int count = 1;

        bool operator==(const Waiting&) const = default;
    };

    explicit WaitingUndos(LibraryService& library);

    void bringBack(Undo undo);
    // Looks for the disks of all that wait: one of them came back.
    void lookAgain();
    // The last one that waits for a disk that is not there.
    [[nodiscard]] std::optional<Waiting> last() const;
    // The person asks for that one again, or leaves it as it is.
    void tryLast();
    void giveUpLast();

signals:
    // What was just asked for is not done in this turn.
    void delayed();
    void lastChanged();
    // One of those went well.
    void undone(const QString& text);

private:
    struct Entry {
        quint64 id = 0;
        Undo undo;
        std::optional<FileState> why; // its disk is not there; none until it has answered
        bool late = false;
    };
    using Entries = QList<Entry>;

    void look(quint64 id, bool asked);
    void answered(quint64 id);
    [[nodiscard]] Entries::const_iterator lastAway() const;
    void tell();

    LibraryService& library_;
    Entries entries_; // in the order they were asked for
    quint64 last_id_ = 0;
    std::optional<Waiting> told_;
};

} // namespace animehub::library

#endif // ANIMEHUB_CORE_LIBRARY_WAITING_UNDOS_H
