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
    // What cleaning everything would move: "12,1 GB"; empty with nothing.
    Q_PROPERTY(QString recoverableText READ recoverableText NOTIFY changed)
    Q_PROPERTY(int recoverableCount READ recoverableCount NOTIFY changed)
    // The disk of the downloads folder: "120 GB libres de 930 GB", and the shares of it that
    // AnimeHub and everything else take (0 to 1). Empty and 0 until it is read, or if it is gone.
    Q_PROPERTY(QString diskText READ diskText NOTIFY changed)
    Q_PROPERTY(double diskShare READ diskShare NOTIFY changed)
    Q_PROPERTY(double diskOtherShare READ diskOtherShare NOTIFY changed)
    // The rows chosen, and what cleaning them would move.
    Q_PROPERTY(int selectedCount READ selectedCount NOTIFY changed)
    Q_PROPERTY(QString selectedText READ selectedText NOTIFY changed)
    Q_PROPERTY(int selectedRecoverable READ selectedRecoverable NOTIFY changed)
    // Files are being moved: "3 de 12".
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString busyText READ busyText NOTIFY busyChanged)
    // What a cleanup is about to move, to be shown before confirm(): {question, detail, kept,
    // items: [{title, text}]}. `kept`: the watched ones that stay, and why. Empty without one.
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
        RecoverableCountRole, // watched files that can go
        SelectedRole,
    };

    // The free and total bytes of the disk a folder is on; read on a worker.
    struct Disk {
        qint64 free = 0;
        qint64 total = 0;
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
    [[nodiscard]] QString diskText() const;
    [[nodiscard]] double diskShare() const;
    [[nodiscard]] double diskOtherShare() const;
    [[nodiscard]] int selectedCount() const {
        return static_cast<int>(selected_.size());
    }
    [[nodiscard]] QString selectedText() const;
    [[nodiscard]] int selectedRecoverable() const;
    [[nodiscard]] bool busy() const {
        return cleaner_.busy();
    }
    [[nodiscard]] QString busyText() const;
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

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

signals:
    void activeChanged();
    void changed();
    void sortChanged();
    void busyChanged();
    void pendingChanged();
    void undoChanged();
    void message(const QString& text, bool problem);
    // Files went to the bin; undo() brings them back.
    void undoable(const QString& text);

private:
    friend struct RowReconcile;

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
        bool operator==(const Row&) const = default;
    };

    void refresh();
    void readDisk();
    void show(QList<Row> rows);
    void prepare(const std::function<bool(const QString& slug)>& chosen);
    void finished(const library::Cleanup& result);
    void restored(int count, int missing, const QString& error);
    void repaintSelection();
    [[nodiscard]] library::CleanupRules rules() const;
    [[nodiscard]] QString episodesOf(const Row& row) const;

    library::LibraryService& library_;
    const LibraryModel& model_;
    downloads::DownloadManager& downloads_;
    std::function<QString()> directory_;
    ReadDisk read_disk_;
    library::StorageCleaner cleaner_;
    bool active_ = false;
    bool loaded_ = false;
    Sort sort_ = Sort::Size;
    QList<Row> rows_;
    QList<library::StoredFile> files_;
    QSet<QString> selected_;
    qint64 total_ = 0;
    int episodes_ = 0;
    qint64 recoverable_ = 0;
    int recoverable_count_ = 0;
    std::optional<Disk> disk_;
    int done_ = 0;
    int moving_ = 0;
    QVariantMap pending_;
    QStringList pending_paths_;
    struct Cleaned {
        QString text;
        QList<library::CleanedFile> files;
    };
    QList<Cleaned> cleaned_; // for undo(), the last one at the end
    QTimer refresh_timer_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_STORAGE_VIEW_H
