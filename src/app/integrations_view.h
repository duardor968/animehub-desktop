#ifndef ANIMEHUB_APP_INTEGRATIONS_VIEW_H
#define ANIMEHUB_APP_INTEGRATIONS_VIEW_H

#include "app_settings.h"
#include "integrations/anilist_service.h"
#include "integrations/discord_presence.h"

#include <QObject>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration>

#include <functional>

namespace animehub::app {

// Ajustes › Discord: the person's profile there says what they are watching.
class DiscordView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    // Built with Discord's public identifier; without it, the section does not exist.
    Q_PROPERTY(bool available READ available CONSTANT FINAL)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed FINAL)
    // Only when something keeps it from showing; empty otherwise.
    Q_PROPERTY(QString problem READ problem NOTIFY changed FINAL)

public:
    // `service` is null in a copy built without the identifier.
    DiscordView(AppSettings& settings, integrations::DiscordPresence* service,
                QObject* parent = nullptr);

    [[nodiscard]] bool available() const {
        return service_ != nullptr;
    }
    [[nodiscard]] bool enabled() const {
        return settings_.discordActivity();
    }
    void setEnabled(bool enabled) {
        settings_.setDiscordActivity(enabled);
    }
    [[nodiscard]] QString problem() const;

signals:
    void changed();

private:
    AppSettings& settings_;
    integrations::DiscordPresence* service_;
};

// Ajustes › AniList: the account, what would change before anything is written, which work of
// AniList each anime is, and bringing progress from there.
class AniListView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    // Built with AniList's public identifier; without it, the section does not exist.
    Q_PROPERTY(bool available READ available CONSTANT FINAL)
    Q_PROPERTY(State state READ state NOTIFY changed FINAL)
    // The name of the connected account; empty when there is none.
    Q_PROPERTY(QString account READ account NOTIFY changed FINAL)
    // The switch; it means something once there is an account.
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed FINAL)
    // Where it is, or what it waits for: "Actualizando AniList · 3 cambios pendientes".
    Q_PROPERTY(QString statusText READ statusText NOTIFY changed FINAL)
    // The status is something the person has to deal with.
    Q_PROPERTY(bool attention READ attention NOTIFY changed FINAL)
    // Why the last sign-in failed; empty otherwise.
    Q_PROPERTY(QString signInProblem READ signInProblem NOTIFY changed FINAL)
    // While signing in: the page, for a browser that did not open.
    Q_PROPERTY(QUrl signInPage READ signInPage NOTIFY changed FINAL)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY changed FINAL)
    // Animes AniList refused, by title; retry() tries them again.
    Q_PROPERTY(QStringList refused READ refused NOTIFY changed FINAL)

    // State.Review: what applying would write, one row per work there:
    // [{slug, title, poster, anilistTitle, detail}], `detail` as "Episodio 5 → 8 · Completado".
    Q_PROPERTY(QVariantList changes READ changes NOTIFY changed FINAL)

    // Every anime of the library already looked for: [{slug, title, poster, state, stateText,
    // anilistTitle, anilistDetail, page, manual}], `state` one of "linked", "doubtful",
    // "missing" or "excluded"; the ones to confirm first.
    Q_PROPERTY(QVariantList matches READ matches NOTIFY matchesChanged FINAL)
    Q_PROPERTY(int doubtfulCount READ doubtfulCount NOTIFY matchesChanged FINAL)
    // search(): [{ids, title, detail, page}].
    Q_PROPERTY(QVariantList searchResults READ searchResults NOTIFY searchChanged FINAL)
    Q_PROPERTY(bool searching READ searching NOTIFY searchChanged FINAL)
    // "Sin resultados" or why it failed; empty otherwise.
    Q_PROPERTY(QString searchText READ searchText NOTIFY searchChanged FINAL)

    // checkIncoming(): what bringing the progress would mark here: [{slug, title, poster,
    // detail}], `detail` as "Episodio 8 → 12".
    Q_PROPERTY(QVariantList incoming READ incoming NOTIFY incomingChanged FINAL)
    Q_PROPERTY(bool checkingIncoming READ checkingIncoming NOTIFY incomingChanged FINAL)
    // "Tu progreso ya está al día" or why it could not be read; empty otherwise.
    Q_PROPERTY(QString incomingText READ incomingText NOTIFY incomingChanged FINAL)
    Q_PROPERTY(bool canUndoIncoming READ canUndoIncoming NOTIFY changed FINAL)

public:
    enum class State {
        SignedOut,
        SigningIn,
        Expired,
        Off,
        Working, // looking for the animes there, comparing or sending
        Review,
        Waiting,
        Synced
    };
    Q_ENUM(State)

    // `service` is null in a copy built without the identifier. `open_url` opens the browser.
    AniListView(AppSettings& settings, integrations::anilist::Service* service,
                std::function<void(const QUrl&)> open_url, QObject* parent = nullptr);

    [[nodiscard]] bool available() const {
        return service_ != nullptr;
    }
    [[nodiscard]] State state() const;
    [[nodiscard]] QString account() const;
    [[nodiscard]] bool enabled() const {
        return settings_.aniListSync();
    }
    void setEnabled(bool enabled) {
        settings_.setAniListSync(enabled);
    }
    [[nodiscard]] QString statusText() const;
    [[nodiscard]] bool attention() const;
    [[nodiscard]] QString signInProblem() const {
        return sign_in_problem_;
    }
    [[nodiscard]] QUrl signInPage() const {
        return sign_in_page_;
    }
    [[nodiscard]] int pendingCount() const;
    [[nodiscard]] QStringList refused() const;
    [[nodiscard]] QVariantList changes() const;
    [[nodiscard]] QVariantList matches() const;
    [[nodiscard]] int doubtfulCount() const;
    [[nodiscard]] QVariantList searchResults() const {
        return search_results_;
    }
    [[nodiscard]] bool searching() const {
        return !searching_.isEmpty();
    }
    [[nodiscard]] QString searchText() const {
        return search_text_;
    }
    [[nodiscard]] QVariantList incoming() const;
    [[nodiscard]] bool checkingIncoming() const {
        return checking_incoming_;
    }
    [[nodiscard]] QString incomingText() const {
        return incoming_text_;
    }
    [[nodiscard]] bool canUndoIncoming() const;

    // Opens AniList in the browser; the account appears by itself once the person agrees there.
    Q_INVOKABLE void signIn();
    Q_INVOKABLE void cancelSignIn();
    // The address the browser ended at, pasted, when it could not come back by itself.
    Q_INVOKABLE void finishSignIn(const QString& text);
    Q_INVOKABLE void signOut();
    Q_INVOKABLE void applyChanges();
    Q_INVOKABLE void retry();

    // The answers proposed for an anime, the most alike first: [{ids, title, detail, page}].
    // `ids` has several when a season is one here and several there.
    Q_INVOKABLE QVariantList candidates(const QString& slug) const;
    Q_INVOKABLE void search(const QString& text);
    Q_INVOKABLE void link(const QString& slug, const QVariantList& ids);
    // It is not on AniList, or the person does not want it there.
    Q_INVOKABLE void exclude(const QString& slug);
    // Back to looking for it alone.
    Q_INVOKABLE void lookAgain(const QString& slug);

    Q_INVOKABLE void checkIncoming();
    // Marks here what is watched there; incomingDone() follows.
    Q_INVOKABLE void bringIncoming();
    Q_INVOKABLE void undoIncoming();

signals:
    void changed();
    void matchesChanged();
    void searchChanged();
    void incomingChanged();
    // The session ended by itself: said once, with where to fix it.
    void sessionExpired(const QString& title, const QString& text);
    // "24 episodios marcados como vistos", which undoIncoming() takes back.
    void incomingDone(const QString& message);

private:
    void setSignInProblem(const QString& problem);
    [[nodiscard]] QString incomingAnswer(bool read) const;

    AppSettings& settings_;
    integrations::anilist::Service* service_;
    std::function<void(const QUrl&)> open_url_;
    QString sign_in_problem_;
    QUrl sign_in_page_;
    QString searching_;
    QVariantList search_results_;
    QString search_text_;
    bool checking_incoming_ = false;
    QString incoming_text_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_INTEGRATIONS_VIEW_H
