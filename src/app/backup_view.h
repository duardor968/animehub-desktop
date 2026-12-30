#ifndef ANIMEHUB_APP_BACKUP_VIEW_H
#define ANIMEHUB_APP_BACKUP_VIEW_H

#include "app_settings.h"
#include "backup/backup_service.h"
#include "backup/restore.h"
#include "library/library_service.h"

#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration>

#include <functional>
#include <memory>
#include <optional>

namespace animehub::app {

// Ajustes › Copia de seguridad: saving and restoring the library, and finding the videos again
// when they are in another folder or on another PC.
class BackupView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(Activity activity READ activity NOTIFY activityChanged FINAL)
    // "Creando la copia…"; empty at rest.
    Q_PROPERTY(QString activityText READ activityText NOTIFY activityChanged FINAL)
    // What went wrong with the last thing asked for, in a full sentence; empty when it went well.
    Q_PROPERTY(QString problem READ problem NOTIFY problemChanged FINAL)

    // The copies in the data folder, newest first: [{path, kind, date, size, content}].
    // Among them, damaged libraries a restore put aside: what can be read of them is restored.
    Q_PROPERTY(QVariantList copies READ copies NOTIFY copiesChanged FINAL)
    // When the last automatic one was made, or that they are made.
    Q_PROPERTY(QString automaticText READ automaticText NOTIFY copiesChanged FINAL)
    // Why today's automatic copy could not be made; empty when there is nothing wrong.
    Q_PROPERTY(QString automaticProblem READ automaticProblem NOTIFY copiesChanged FINAL)
    // What a copy leaves out.
    Q_PROPERTY(QString leftOutText READ leftOutText CONSTANT FINAL)

    // The copy about to be restored, to confirm: {date, content, version, current, note}, `current`
    // being what the library holds now, empty when it cannot be read. Empty when none.
    Q_PROPERTY(QVariantMap restoring READ restoring NOTIFY restoringChanged FINAL)

    // Episodes that had a file and no longer do, and that count worded; empty when none is.
    Q_PROPERTY(int missingEpisodes READ missingEpisodes NOTIFY missingChanged FINAL)
    Q_PROPERTY(QString missingText READ missingText NOTIFY missingChanged FINAL)
    // What the last search linked, to undo it: "3 episodios enlazados y 1 anime añadido desde
    // D:/Anime"; empty when there is nothing to undo.
    Q_PROPERTY(QString linkedText READ linkedText NOTIFY missingChanged FINAL)
    // What a search found, before linking anything: {folder, found, added, missing, unknown,
    // summary} with the counts of episodes found and missing, of works that linking adds to the
    // library and of videos not recognised. Empty when none.
    Q_PROPERTY(QVariantMap search READ search NOTIFY searchChanged FINAL)
    // Its details: [{title, detail}], works also with `poster`; the first ones when there are many.
    Q_PROPERTY(QVariantList foundWorks READ foundWorks NOTIFY searchChanged FINAL)
    Q_PROPERTY(QVariantList missingWorks READ missingWorks NOTIFY searchChanged FINAL)
    Q_PROPERTY(QVariantList unknownVideos READ unknownVideos NOTIFY searchChanged FINAL)

    // Portable mode: where its data is; empty in a normal install.
    Q_PROPERTY(QString portableText READ portableText CONSTANT FINAL)

public:
    enum class Activity { None, Creating, Checking, Restoring, Searching, Linking, Undoing };
    Q_ENUM(Activity)

    // `portable_folder` is empty in a normal install.
    BackupView(backup::BackupService& service, library::LibraryService& library,
               api::ApiClient& api, AppSettings& settings, QString portable_folder = {},
               QObject* parent = nullptr);

    [[nodiscard]] Activity activity() const {
        return activity_;
    }
    [[nodiscard]] QString activityText() const;
    [[nodiscard]] QString problem() const {
        return problem_;
    }
    [[nodiscard]] QVariantList copies() const;
    [[nodiscard]] QString automaticText() const;
    [[nodiscard]] QString automaticProblem() const {
        return automatic_problem_;
    }
    [[nodiscard]] static QString leftOutText();
    [[nodiscard]] QVariantMap restoring() const;
    [[nodiscard]] int missingEpisodes() const {
        return missing_;
    }
    [[nodiscard]] QString missingText() const;
    [[nodiscard]] QString linkedText() const;
    [[nodiscard]] QVariantMap search() const;
    [[nodiscard]] QVariantList foundWorks() const;
    [[nodiscard]] QVariantList missingWorks() const;
    [[nodiscard]] QVariantList unknownVideos() const;
    [[nodiscard]] QString portableText() const;

    // Where a new copy is offered to be saved: "AnimeHub 2026-12-23.ahbackup", in Documents.
    Q_INVOKABLE QUrl suggestedFile() const;
    Q_INVOKABLE void create(const QUrl& file);
    // Reads the copies in the data folder; a page asks for them when it shows.
    Q_INVOKABLE void refreshCopies();

    // Checks the copy and shows it in `restoring`.
    Q_INVOKABLE void openCopy(const QUrl& file);
    Q_INVOKABLE void openCopyAt(const QString& path);
    // Restores the one in `restoring`: AnimeHub closes and opens again with it.
    Q_INVOKABLE void restore();
    Q_INVOKABLE void dismissRestore();

    Q_INVOKABLE void searchIn(const QUrl& folder);
    // Links what `search` found, adding first the works that are not in the library. With
    // `download_there`, new episodes are saved in that folder too.
    Q_INVOKABLE void linkFound(bool download_there);
    Q_INVOKABLE void dismissSearch();
    // Leaves the library as it was before the last search was linked, and the download folder if it
    // changed with it. `linkedText` is empty from the moment it cannot be done (see
    // backup::lastLink).
    Q_INVOKABLE void undoLink();
    Q_INVOKABLE void keepLink();
    // Something may have been done to a work: whether the last search can still be undone.
    void reviewLink();
    // Those missing now are not counted any more.
    Q_INVOKABLE void dismissMissing();
    // Looks again whether the files are there; a page asks for it when it shows.
    Q_INVOKABLE void refreshFiles();
    // Stops what is under way; episodes linked half way are left as they were.
    Q_INVOKABLE void cancel();

    // What a restore done at this start says, once the window can show it.
    void announce(const backup::RestoreOutcome& outcome);

    // "23 dic, 18:40"
    [[nodiscard]] static QString momentText(const backup::BackupManifest& copy);
    // "185 animes · 2310 episodios vistos"
    [[nodiscard]] static QString contentText(const backup::BackupManifest& copy);
    // A copy in one line: "23 dic, 18:40 · Manual · 12 animes · 3 episodios vistos"
    [[nodiscard]] static QString copyText(const backup::BackupCopy& copy);
    // Why something failed, in a full sentence.
    [[nodiscard]] static QString describe(const backup::BackupError& error);
    // What is offered when the library does not open.
    [[nodiscard]] static QString rescueText(const backup::Rescue& rescue, bool copies = false);

signals:
    void activityChanged();
    void problemChanged();
    void copiesChanged();
    void restoringChanged();
    void missingChanged();
    void searchChanged();
    // The copy was saved in `path`.
    void created(const QString& path);
    void linked();
    // A copy is ready: AnimeHub has to start again to restore it.
    void restartNeeded();
    void message(const QString& text, bool problem);

private:
    bool begin(Activity activity);
    void finish(const backup::BackupError* error = nullptr);
    void advance(int progress);
    // Videos named as AnimeHub names those of a work the library does not have: the catalog says
    // of which, a title at a time.
    void nameVideos();
    void askCatalog();
    void takeAnswer(const api::Result<QList<api::AnimeSummary>>& answer);
    // Which of its videos are of an episode of `anime`: a name says a number, the catalog whether
    // there is one.
    void askEpisodes(const library::AnimeRecord& anime, int page);
    // The catalog did not answer about a title. When it only asks to wait, `again` asks the same.
    void unanswered(const api::ApiError& error, const std::function<void()>& again);
    void nextTitle();
    void addWorks();
    // Adds the next of them, and links once all have their episodes.
    void addNext();
    void link();
    // The works found, and not in the library, by their slug.
    [[nodiscard]] QStringList newSlugs() const;
    // Those leave the library again, with what they brought, but for the ones that have videos.
    [[nodiscard]] std::optional<backup::BackupError> takeOutAdded();
    // Why some of them, or of the others found, have no video linked; empty when all have.
    [[nodiscard]] QString unlinkedText(const QStringList& linked) const;
    // Tells the pages of the works whose files changed.
    void changed(const QStringList& works);

    backup::BackupService& service_;
    library::LibraryService& library_;
    api::ApiClient& api_;
    AppSettings& settings_;
    QString portable_folder_;
    Activity activity_ = Activity::None;
    int progress_ = 0; // videos looked at, titles asked for, works added or episodes linked
    QString problem_;
    QString automatic_problem_;
    QList<backup::BackupCopy> copies_;
    QString restoring_path_;
    std::optional<backup::BackupManifest> restoring_;
    QString current_; // what the library holds, beside `restoring_`
    std::optional<backup::SearchResult> search_;
    // A title among the videos not recognised.
    struct Named {
        QString title;
        QString name;            // of the first of its files: "Title - 05"
        double number = 0;       // the episode that one says
        QList<qsizetype> places; // of all of them, in `search_->unknown`
    };
    QList<Named> titles_;
    int failures_ = 0;                // questions the catalog left unanswered, one after another
    std::unique_ptr<QObject> asking_; // while the catalog is asked; gone, nothing answers
    QList<library::AnimeRecord> new_works_;       // recognised, and not in the library
    std::unique_ptr<QObject> adding_;             // while they join; gone, nothing goes on
    std::optional<backup::LibraryBefore> before_; // the library until then
    bool download_there_ = false;
    int missing_ = 0;
    int refreshing_ = 0;            // answers of refreshFiles() on their way
    std::function<void()> on_read_; // once the last of them is here
    backup::LastLink last_link_;
    QTimer review_link_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_BACKUP_VIEW_H
