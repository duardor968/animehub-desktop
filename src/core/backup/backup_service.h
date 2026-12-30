#ifndef ANIMEHUB_CORE_BACKUP_SERVICE_H
#define ANIMEHUB_CORE_BACKUP_SERVICE_H

#include "backup_archive.h"
#include "file_search.h"

#include <QObject>
#include <QThreadPool>
#include <QTimer>

#include <array>
#include <chrono>
#include <memory>

namespace animehub::backup {

// A copy in the data folder, or a damaged library a restore put aside there (BackupKind::Damaged):
// what it holds is known when it is checked.
struct BackupCopy {
    QString path;
    qint64 size = 0;
    BackupManifest manifest;
};

// How the files of the library are, compared with what it had.
struct FilesNow {
    QStringList returned; // works with files that are back where they were, linked again
    int missing = 0;      // episodes without their file, those the person dismissed apart
    LastLink lastLink;
};

// How many copies stay in the data folder.
struct Retention {
    int daily = 7;         // the newest automatic ones,
    int weekly = 4;        // then one a week, so a loss noticed late can still be undone
    int beforeRestore = 3; // made before restoring
    // Of the automatic ones; the two newest stay whatever they take up.
    qint64 bytes = 256LL * 1000 * 1000;
};

// When the library and its settings were last written.
using Written = std::array<qint64, 3>;

struct BackupOptions {
    std::chrono::milliseconds automaticDelay{std::chrono::minutes(1)};
    std::chrono::milliseconds automaticInterval{std::chrono::hours(1)};
    Retention retention;
    std::function<QDateTime()> now = [] { return QDateTime::currentDateTime(); };
};

// Backups of one data folder, away from the window's thread and one at a time. Answers arrive on
// the thread the service lives in.
class BackupService final : public QObject {
    Q_OBJECT

public:
    template <class T> using Done = std::function<void(const Backed<T>&)>;

    explicit BackupService(QString data, BackupOptions options = {}, QObject* parent = nullptr);
    // Stops what is under way; what it was writing is discarded. A disk that does not answer gets a
    // moment, not the application.
    ~BackupService() override;

    // A copy of the library as it is now in the file the person chose.
    void create(const QString& path, Done<BackupManifest> done);
    // The copies in the data folder, newest first.
    void list(Done<QList<BackupCopy>> done);
    // Checks a whole copy, and that this AnimeHub can restore it.
    void check(const QString& path, Done<BackupManifest> done);
    // What the library holds now.
    void describe(Done<BackupManifest> done);
    // Leaves the copy ready for the next start to restore it.
    void stage(const QString& path, Done<BackupManifest> done);
    void search(const QString& folder, std::function<void(int)> looked, Done<SearchResult> done);
    // The library now, for LinkOrigin::before.
    void askLibrary(Done<LibraryBefore> done);
    void link(const QList<FoundEpisode>& found, std::function<void(int)> gone_through,
              Done<QStringList> done, const LinkOrigin& origin = {});
    void undoLink(Done<UndoneLink> done);
    // The last links stay for good.
    void forgetLastLink();
    void askLastLink(Done<LastLink> done);
    // Reads the library's files at once, so that what it forgets right after is remembered.
    // `ask` tells which ones have their disk out.
    void watchFiles(library::Whereabouts::Ask ask, Done<FilesNow> done);
    void dismissMissing();
    // Ends what the person started; its answer is BackupIssue::Cancelled.
    void cancel();

    // From now on, a copy a day at most, and only when something changed since the last one.
    void startAutomatic();

signals:
    // Each time an automatic copy is due: whether it made one, or why it could not.
    void automaticFinished(bool made);
    void automaticFailed(const animehub::backup::BackupError& error);

private:
    template <class T>
    void run(std::stop_token stop, std::function<Backed<T>(std::stop_token)> work, Done<T> done);
    [[nodiscard]] std::stop_token personal();
    // `progress`, called from a job, on the thread the service lives in.
    [[nodiscard]] std::function<void(int)> here(std::function<void(int)> progress);
    void makeAutomatic();

    QString data_;
    BackupOptions options_;
    // One thread. As util::pool(), it is left behind while a disk keeps it.
    std::unique_ptr<QThreadPool> pool_ = std::make_unique<QThreadPool>();
    QTimer automatic_timer_;
    std::stop_source closing_;
    std::stop_source personal_;
    Written looked_at_{}; // by the last automatic look
};

// The steps of the service, on the calling thread.
Backed<BackupManifest> createCopy(const QString& data, const QString& path, BackupKind kind,
                                  std::stop_token stop = {});
[[nodiscard]] QList<BackupCopy> copiesIn(const QString& data);
// `in_use`, as in recoverLibrary().
[[nodiscard]] Backed<BackupManifest> checkCopy(const QString& path, std::stop_token stop = {},
                                               std::optional<bool> in_use = std::nullopt);
void pruneCopies(const QString& data, const Retention& retention);

// What a library that is damaged can be replaced with: the newest copy that is whole and, without
// one, whichever still has more of what a person puts in it: what can be read of the damaged one or
// one of those kept before an update, which wins with as much.
struct Rescue {
    enum class From { Copy, Damaged, BeforeUpdate };
    From from = From::Copy;
    QString path;
    BackupManifest manifest;
};
[[nodiscard]] std::optional<Rescue> findRescue(const QString& data);

} // namespace animehub::backup

#endif // ANIMEHUB_CORE_BACKUP_SERVICE_H
