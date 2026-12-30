#ifndef ANIMEHUB_APP_STORAGE_VIEW_H
#define ANIMEHUB_APP_STORAGE_VIEW_H

#include "downloads/download_manager.h"
#include "library/storage_cleaner.h"
#include "library_model.h"

#include <QAbstractListModel>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <QtQmlIntegration>

#include <functional>
#include <optional>

namespace animehub::app {

// The Almacenamiento page: what each anime takes on disk, how much of it is watched and can go,
// and moving that to the bin. A row is an anime with files.
class StorageView final : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    // The page is on view: only then the files and the disk are read.
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(bool loaded READ loaded NOTIFY changed)
    Q_PROPERTY(Sort sort READ sort WRITE setSort NOTIFY sortChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY changed)
    // All of it, a file counted once: "46,3 GB", "269 episodios en disco".
    Q_PROPERTY(QString totalText READ totalText NOTIFY changed)
    Q_PROPERTY(QString episodesText READ episodesText NOTIFY changed)
    // And what is not among it: "51 episodios (12,1 GB) en un disco que no está conectado".
    Q_PROPERTY(QString awayText READ awayText NOTIFY changed)
    // What cleaning everything would move: "12,1 GB"; empty with nothing.
    Q_PROPERTY(QString recoverableText READ recoverableText NOTIFY changed)
    Q_PROPERTY(int recoverableCount READ recoverableCount NOTIFY changed)
    // The watched ones that stay, and why: "Se quedan en disco: 1 en la cola de descargas."
    Q_PROPERTY(QString keptText READ keptText NOTIFY changed)
    // The disk of the downloads folder: "120 GB libres de 930 GB", what is AnimeHub's on it, what
    // is not and what is free, and the shares of it that the first two take (0 to 1). Empty and 0
    // until it is read, or if it is gone.
    Q_PROPERTY(QString diskText READ diskText NOTIFY changed)
    // Only what it has free, "120 GB libres", told with the view closed too.
    Q_PROPERTY(QString freeText READ freeText NOTIFY freeTextChanged FINAL)
    Q_PROPERTY(QString diskOwnText READ diskOwnText NOTIFY changed)
    Q_PROPERTY(QString diskOtherText READ diskOtherText NOTIFY changed)
    // Of the total, what is on other disks: "3,2 GB en otros discos"; empty with nothing.
    Q_PROPERTY(QString elsewhereText READ elsewhereText NOTIFY changed)
    // It was looked for and neither it nor the folder is there.
    Q_PROPERTY(bool diskGone READ diskGone NOTIFY changed)
    Q_PROPERTY(QString goneText READ goneText NOTIFY changed)
    // Because another one has its place, which useDisk() takes.
    Q_PROPERTY(bool anotherDisk READ anotherDisk NOTIFY changed)
    Q_PROPERTY(double diskShare READ diskShare NOTIFY changed)
    Q_PROPERTY(double diskOtherShare READ diskOtherShare NOTIFY changed)
    // The rows chosen, and what cleaning them would move.
    // Of the animes, those with something to move to the trash: no other can be chosen.
    Q_PROPERTY(int selectableCount READ selectableCount NOTIFY changed FINAL)
    Q_PROPERTY(int selectedCount READ selectedCount NOTIFY changed)
    Q_PROPERTY(QString selectedText READ selectedText NOTIFY changed)
    Q_PROPERTY(int selectedRecoverable READ selectedRecoverable NOTIFY changed)
    // Files are being moved, to the bin or back: "Moviendo a la Papelera…", "3 de 12", and how
    // far it is, 0 to 1.
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString activityText READ activityText NOTIFY busyChanged)
    Q_PROPERTY(QString busyText READ busyText NOTIFY busyChanged)
    Q_PROPERTY(double progress READ progress NOTIFY busyChanged)
    // What a cleanup is about to move, to be shown before confirm(): {question, detail, kept,
    // items: [{title, poster, detail}]}. `kept`: the watched ones that stay, and why. Empty
    // without one.
    Q_PROPERTY(QVariantMap pending READ pending NOTIFY pendingChanged)
    // The cleanup undo() takes back, as it was announced: "3 episodios en la Papelera · 1 GB".
    // The one before it is next; empty without any left.
    Q_PROPERTY(QString undoText READ undoText NOTIFY undoChanged)

public:
    enum class Sort { Size, Recoverable, Title, LastWatched };
    Q_ENUM(Sort)

    enum Role {
        SlugRole = Qt::UserRole + 1,
        TitleRole,
        PosterRole,
        SizeTextRole,         // "2,3 GB"
        ShareRole,            // of the largest one, for a bar
        EpisodesTextRole,     // "12 episodios · 8 vistos"
        RecoverableTextRole,  // "1,5 GB"; empty with nothing to clean
        RecoverableCountRole, // watched episodes that can go
        RecoverableShareRole, // of the largest one, like the size's
        SelectedRole,
    };

    // The disk a folder is on, read on a worker: what it has free and in all, and where it begins,
    // which tells two of them apart also when one hangs from a folder of the other.
    struct Disk {
        qint64 free = 0;
        qint64 total = 0;
        QString root;
    };
    using ReadDisk = std::function<Disk(const QString& directory)>;

    StorageView(library::LibraryService& library, const LibraryModel& model,
                downloads::DownloadManager& downloads, std::function<QString()> directory,
                QObject* parent = nullptr, ReadDisk read_disk = {});

    [[nodiscard]] bool active() const {
        return active_;
    }
    void setActive(bool active);
    [[nodiscard]] bool loaded() const {
        return loaded_;
    }
    [[nodiscard]] Sort sort() const {
        return sort_;
    }
    void setSort(Sort sort);
    [[nodiscard]] QString totalText() const;
    [[nodiscard]] QString episodesText() const;
    [[nodiscard]] QString recoverableText() const;
    [[nodiscard]] int recoverableCount() const {
        return recoverable_count_;
    }
    [[nodiscard]] QString keptText() const;
    [[nodiscard]] QString diskText() const;
    [[nodiscard]] QString freeText() const;
    // What stays in a folder that is no longer the downloads one, since nothing is moved: "23
    // episodios y 4 descargas sin terminar siguen en D:\Anime"; empty with nothing.
    [[nodiscard]] QString leftIn(const QString& folder) const;
    [[nodiscard]] QString diskOwnText() const;
    [[nodiscard]] QString diskOtherText() const;
    [[nodiscard]] QString elsewhereText() const;
    [[nodiscard]] QString awayText() const;
    [[nodiscard]] QString goneText() const;
    [[nodiscard]] bool diskGone() const {
        return disk_ && disk_->total <= 0;
    }
    [[nodiscard]] bool anotherDisk() const {
        return diskGone() && disk_state_ == library::FileState::Replaced;
    }
    [[nodiscard]] double diskShare() const;
    [[nodiscard]] double diskOtherShare() const;
    [[nodiscard]] int selectableCount() const;
    [[nodiscard]] int selectedCount() const {
        return static_cast<int>(selected_.size());
    }
    [[nodiscard]] QString selectedText() const;
    [[nodiscard]] int selectedRecoverable() const;
    [[nodiscard]] bool busy() const {
        return cleaner_.busy();
    }
    [[nodiscard]] QString activityText() const;
    [[nodiscard]] QString busyText() const;
    [[nodiscard]] double progress() const;
    [[nodiscard]] QVariantMap pending() const {
        return pending_;
    }

    [[nodiscard]] QString undoText() const;

    Q_INVOKABLE void select(const QString& slug, bool selected);
    Q_INVOKABLE void selectAll(bool selected);
    // Prepares `pending` with the watched files of these anime, or of all; confirm() moves exactly
    // what it says and no more, dismiss() forgets it.
    Q_INVOKABLE void clean(const QStringList& slugs);
    Q_INVOKABLE void cleanSelected();
    Q_INVOKABLE void cleanAll();
    Q_INVOKABLE void confirm();
    Q_INVOKABLE void dismiss();
    // Brings back what the last cleanup not undone yet moved, as far as the bin still has it.
    Q_INVOKABLE void undo();
    // Stops moving files after the one under way. What went can be undone; what did not come back,
    // too.
    Q_INVOKABLE void stop();
    // Looks for the disk again.
    Q_INVOKABLE void readDisk();
    // The disk that has the place of the one the downloads were on is the one from now on.
    Q_INVOKABLE void useDisk();

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

signals:
    void activeChanged();
    void changed();
    void freeTextChanged();
    void sortChanged();
    void busyChanged();
    void pendingChanged();
    void undoChanged();
    void message(const QString& text, bool problem);
    // Files went to the bin; undo() brings them back.
    void undoable(const QString& text);

private:
    friend struct RowReconcile;

    void readFiles(const QString& directory, library::FileState state);

    struct Row {
        QString slug;
        QString title;
        QUrl posterUrl;
        QDateTime lastWatched;
        qint64 bytes = 0;
        int episodes = 0;
        int watched = 0;
        qint64 recoverable = 0;
        int recoverableCount = 0;
        bool selected = false;
        double share = 0;
        double recoverableShare = 0;
        bool operator==(const Row&) const = default;
    };

    void refresh();
    [[nodiscard]] bool hasDisk() const {
        return disk_ && disk_->total > 0;
    }
    void show(QList<Row> rows);
    void prepare(const std::function<bool(const QString& slug)>& chosen);
    void finished(const library::Cleanup& result);
    void restoreNext();
    void restored(int count, int missing, const QString& error,
                  const QList<library::CleanedFile>& left);
    void keepUndo(QString text, QList<library::CleanedFile> files);
    void repaintSelection();
    [[nodiscard]] library::CleanupRules rules() const;
    [[nodiscard]] QString episodesOf(const Row& row) const;

    library::LibraryService& library_;
    const LibraryModel& model_;
    downloads::DownloadManager& downloads_;
    std::function<QString()> directory_;
    ReadDisk read_disk_;
    quint64 reading_ = 0; // the last one asked for: only its answer counts
    library::StorageCleaner cleaner_;
    bool active_ = false;
    bool loaded_ = false;
    Sort sort_ = Sort::Size;
    QList<Row> rows_;
    QList<library::StoredFile> stored_; // what the library has written down
    QSet<QString> absent_;              // of it, what the last reading of the disk did not find
    QList<library::StoredFile> files_;  // what counts: the rest, on a disk that is there
    QSet<QString> selected_;
    qint64 total_ = 0;
    int episodes_ = 0;
    qint64 away_bytes_ = 0;
    int away_ = 0; // episodes
    qint64 recoverable_ = 0;
    int recoverable_count_ = 0;
    std::map<library::Kept, int> kept_; // the watched ones that stay
    std::optional<Disk> disk_;
    library::FileState disk_state_ = library::FileState::Here;
    qint64 own_ = 0;       // what of it is AnimeHub's
    qint64 elsewhere_ = 0; // on other disks
    int done_ = 0;
    int moving_ = 0;
    bool returning_ = false; // from the bin
    QVariantMap pending_;
    QStringList pending_paths_;
    struct Cleaned {
        QString text;
        QList<library::CleanedFile> files;
    };
    QList<Cleaned> cleaned_;                    // for undo(), the last one at the end
    QList<QList<library::CleanedFile>> undone_; // to come back, one after another
    QTimer refresh_timer_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_STORAGE_VIEW_H
