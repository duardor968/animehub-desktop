#ifndef ANIMEHUB_CORE_DOWNLOADS_HELD_SIZES_H
#define ANIMEHUB_CORE_DOWNLOADS_HELD_SIZES_H

#include "download_manager.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

namespace animehub::downloads {

// How much each episode left for later takes, asked of its servers without downloading it: one
// request to the API for each series and one to a server for each episode, one after another, and
// only while somebody looks. A size stays with its task; the rest is known until AnimeHub closes.
class HeldSizes final : public QObject {
    Q_OBJECT

public:
    enum class Answer {
        Pending, // its size is not known yet
        Sized,   // Task::bytesTotal
        Unsized, // it can be downloaded, but its server does not say how much it is
        Missing, // none of the servers the person uses has it
    };

    HeldSizes(DownloadManager& manager, api::ApiClient& api, mega::Api& mega,
              pixeldrain::Api& pixeldrain, QObject* parent = nullptr);

    void setLooking(bool looking);
    [[nodiscard]] Answer answer(const Task& task) const;
    // The servers do not answer: it is tried again in a while.
    [[nodiscard]] bool offline() const {
        return offline_;
    }
    // Asks again for the ones no server had.
    void lookAgain(const QList<qint64>& ids);
    // The person uses other servers, or in another order: what was known of these does not count.
    void serversChanged();

signals:
    void changed();

private:
    void next();
    // What is being asked for is over; false when its answer counts no more.
    bool answered();
    void ask(const QList<Task>& tasks);
    // The size of the first of `links` whose server has the file, or what is left to say of it.
    void askSize(qint64 id, QList<api::ResolvedLink> links, bool unsized);
    void settle(qint64 id, Answer answer);
    void waitABit(std::chrono::seconds time);

    DownloadManager& manager_;
    api::ApiClient& api_;
    mega::Api& mega_;
    pixeldrain::Api& pixeldrain_;
    QHash<qint64, Answer> answers_;                 // what the size of the task does not say
    QHash<qint64, QList<api::ResolvedLink>> links_; // of the series being asked for; memory only
    QSet<qint64> again_;                            // the API looks again for these
    QTimer retry_;
    bool looking_ = false;
    bool busy_ = false;
    bool offline_ = false;
    bool stale_ = false; // what is being asked for is of the servers there were
};

} // namespace animehub::downloads

#endif // ANIMEHUB_CORE_DOWNLOADS_HELD_SIZES_H
