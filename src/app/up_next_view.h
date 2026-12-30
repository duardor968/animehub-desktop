#ifndef ANIMEHUB_APP_UP_NEXT_VIEW_H
#define ANIMEHUB_APP_UP_NEXT_VIEW_H

#include "download_requests.h"
#include "downloads/download_manager.h"
#include "library/library_service.h"
#include "playback/player.h"

#include <QAbstractListModel>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QtQmlIntegration>

#include <functional>
#include <optional>

namespace animehub::app {

struct RowReconcile;

// The playlist, "Lista de reproducción": the episodes the person put in order, of any work, for
// its shelf and its page. Playing one gives the player the rest of the list after it. One without
// its file stays, says why and what to do, and is skipped until it has it.
class UpNextView final : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(int count READ rowCount NOTIFY countChanged FINAL)
    // What is left of all of it: "Quedan 4 h 35 min"; "Quedan ≈ 5 h" when nobody timed some.
    // Empty with nothing in it.
    Q_PROPERTY(QString totalText READ totalText NOTIFY summaryChanged FINAL)
    // Some episode has its file. Without any, `blocked` says why nothing plays.
    Q_PROPERTY(bool playable READ playable NOTIFY summaryChanged FINAL)
    Q_PROPERTY(QString blocked READ blocked NOTIFY summaryChanged FINAL)
    // How many downloadMissing() would ask for.
    Q_PROPERTY(int missingCount READ missingCount NOTIFY summaryChanged FINAL)
    // Of what it goes on with: the first with its file, or the first.
    Q_PROPERTY(QUrl posterUrl READ posterUrl NOTIFY summaryChanged FINAL)
    Q_PROPERTY(animehub::app::DownloadRequests* requests READ requests CONSTANT FINAL)
    // On view: what is on disk is looked at again.
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged FINAL)

public:
    enum Role {
        SlugRole = Qt::UserRole + 1,
        NumberRole,
        TitleRole, // the work's
        LabelRole, // "Episodio 4"; empty for a film
        // Where it stands: "Quedan 12 min", "24 min", "Descargando · 45 %", "Sin descargar".
        DetailRole,
        CaptionRole,  // "Ep. 4 · quedan 12 min", for a card
        StillRole,    // the episode's picture, or the work's
        ProgressRole, // watched, or downloaded while it is; < 0 hides the bar
        ProblemRole,  // the detail says something went wrong
        // What it calls for, by PlayDisc's names: "play", "download", "start", "retry", "resume",
        // "pause", or nothing. And by its label: "Volver a descargar".
        ActionRole,
        ActionTextRole,
    };

    UpNextView(library::LibraryService& library, downloads::DownloadManager& downloads,
               playback::Player& player, QObject* parent = nullptr);

    [[nodiscard]] QString totalText() const {
        return summary_.total;
    }
    [[nodiscard]] bool playable() const {
        return summary_.playable;
    }
    [[nodiscard]] QString blocked() const {
        return summary_.blocked;
    }
    [[nodiscard]] int missingCount() const {
        return summary_.missing;
    }
    [[nodiscard]] QUrl posterUrl() const {
        return summary_.poster;
    }
    [[nodiscard]] bool active() const {
        return active_;
    }
    void setActive(bool active);

    [[nodiscard]] DownloadRequests* requests() {
        return &requests_;
    }

    // -1 when it is not in it.
    Q_INVOKABLE int rowOf(const QString& slug, double number) const;
    // "Reproducir a continuación": first of the list. "Añadir a la lista de reproducción": last.
    // One that is in it moves.
    // Several go in the order given, with one undo.
    Q_INVOKABLE void playNext(const QString& slug, const QList<double>& numbers);
    Q_INVOKABLE void append(const QString& slug, const QList<double>& numbers);
    Q_INVOKABLE void removeEpisode(const QString& slug, double number);

    // From the first one with its file, or from a row's.
    Q_INVOKABLE void play();
    Q_INVOKABLE void playFrom(int row);
    // What the row's action says.
    Q_INVOKABLE void act(int row);
    Q_INVOKABLE void downloadMissing();
    // `to`: its place once moved.
    Q_INVOKABLE void move(int from, int to);
    Q_INVOKABLE void remove(int row);
    Q_INVOKABLE void clear();
    // Reverts what was last announced with `undoable` or `quietlyUndoable`.
    Q_INVOKABLE void undo();

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override;
    [[nodiscard]] QHash<int, QByteArray> roleNames() const override;

signals:
    void countChanged();
    void summaryChanged();
    void activeChanged();
    void message(const QString& text, bool problem);
    void undoable(const QString& text);
    // The same of what the list shows by itself: one that changed place.
    void quietlyUndoable(const QString& text);
    // Nothing was left of it to take back.
    void undoDeclined();

private:
    friend struct RowReconcile;

    struct Row {
        library::UpNextEpisode episode;
        std::optional<downloads::Task> task;
        // What is read of both.
        QString label;
        QString detail;
        QString caption;
        double progress = -1;
        bool problem = false;
        QString action;
        QString actionText;
    };
    struct Summary {
        QString total;
        bool playable = false;
        QString blocked;
        int missing = 0;
        QUrl poster;

        bool operator==(const Summary&) const = default;
    };

    void reload();
    // Reads again the rows of the works that changed; the whole list when others are in it.
    void applyChanges();
    void taskChanged(qint64 id);
    // The row at `row` as `episode` and its download say it now.
    void show(int row, library::UpNextEpisode episode);
    [[nodiscard]] Row rowOf(library::UpNextEpisode episode) const;
    static QList<int> changedRoles(const Row& before, const Row& now);
    void summarize();
    [[nodiscard]] int find(const library::EpisodeKey& key) const;
    // Its file, as last seen; empty without one.
    [[nodiscard]] QString fileOf(const library::UpNextEpisode& episode) const;
    // Looks at the files off this thread: all of them, or those not seen there yet.
    void lookAtFiles(bool all);
    [[nodiscard]] QString named(const library::EpisodeKey& key, const QString& alone,
                                const QString& after) const;
    void put(const QString& slug, const QList<double>& numbers, library::UpNext::Place place);
    void moveRow(int from, int to);
    // Those that changed place go back to theirs, but for the ones that have left the list since.
    // Whether there was any; nothing if it could not be written, which is said.
    std::optional<bool> moveBack(library::UpNextBackup backup);
    void taken(const storage::Stored<library::UpNextBackup>& backup, const QString& text);
    void playRows(int first, bool skipping);
    void playNow(int first, bool skipping);
    [[nodiscard]] DownloadRequests::Work askedOf(const library::UpNextEpisode& episode,
                                                 const QList<double>& numbers);
    bool report(const storage::Stored<void>& result);

    library::LibraryService& library_;
    downloads::DownloadManager& downloads_;
    playback::Player& player_;
    DownloadRequests requests_;
    QList<Row> rows_;
    Summary summary_;
    QHash<QString, bool> on_disk_; // by path, as last seen; one not seen yet counts as there
    bool looking_ = false;
    bool look_again_ = false;
    bool active_ = false;
    QSet<QString> changed_;
    QTimer change_timer_;
    std::function<void()> undo_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_UP_NEXT_VIEW_H
