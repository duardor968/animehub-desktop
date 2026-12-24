#ifndef ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SERVICE_H
#define ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SERVICE_H

#include "anilist_client.h"
#include "anilist_plan.h"
#include "anilist_repository.h"
#include "anilist_sign_in.h"
#include "library/library_service.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <chrono>
#include <functional>
#include <optional>

namespace animehub::integrations::anilist {

// The person's AniList list, kept up with what they watch here. It asks only about the works of
// their library, with their session. Nothing of a work is written there before the person has seen
// what would change, be it on the first day or for one found later; from then on, what they watch
// of it here goes up by itself, through a queue that survives a cut or a closed app. It never
// lowers nor deletes anything there, and what is there comes down only when the person asks.
class Service final : public QObject {
    Q_OBJECT

public:
    enum class State {
        SignedOut,
        SigningIn, // the browser is at AniList's page, or the account is being read
        Expired,   // its session ended, or was lost with its library: the queue waits for the
                   // person to sign in again
        Off,       // connected, and turned off
        Review,    // changes() wait for the person's yes; the works they agreed on go on
        Matching,  // looking for the library's works there
        Comparing, // reading the list
        Sending,
        Waiting, // no connection, or AniList is down: it tries again by itself
        Synced,
    };
    enum class SignInFailure {
        NoWayBack, // the browser could not come back to AnimeHub: it was not opened
        Denied,
        TimedOut,
        Network,
        NotSaved,
        NotAToken, // what was pasted
        Refused,   // AniList does not take the session it gave
    };

    // The system's secret store.
    struct Store {
        std::function<QByteArray()> read; // empty: none
        std::function<bool(const QByteArray& token)> save;
        std::function<void()> remove;
    };

    struct Options {
        SignIn::Options signIn;
        Client::Options client;
        // After a failure, doubling up to the limit.
        std::chrono::milliseconds retry{std::chrono::seconds(30)};
        std::chrono::milliseconds retryLimit{std::chrono::minutes(30)};
        // A work without a sure answer is not looked for again before this.
        std::chrono::milliseconds recheck{std::chrono::hours(24)};
    };

    // A work whose entries there would change.
    struct Change {
        LocalWork work;
        QList<Write> writes;
    };
    // A work watched further there: up to which episode, numbered as here.
    struct Incoming {
        LocalWork work;
        int through = 0;
    };
    struct Found {
        LocalWork work;
        Match match;
    };

    Service(library::LibraryService& library, storage::Database& database,
            QNetworkAccessManager& network, Store store, Options options,
            QObject* parent = nullptr);

    // Built with AniList's public identifier.
    [[nodiscard]] bool isAvailable() const {
        return !options_.signIn.clientId.isEmpty();
    }
    // Off, it neither asks, writes nor listens. Turned on again, it compares again.
    void setEnabled(bool enabled);

    [[nodiscard]] State state() const;
    [[nodiscard]] const std::optional<Account>& account() const;
    // Works waiting to go up, and those AniList refused.
    [[nodiscard]] int pendingCount() const;
    [[nodiscard]] QStringList refused() const;
    // How many of the works being looked for are done, out of how many.
    [[nodiscard]] int matchedCount() const {
        return match_total_ - static_cast<int>(to_match_.size());
    }
    [[nodiscard]] int matchTotal() const {
        return match_total_;
    }
    // AniList asked to wait before the next request.
    [[nodiscard]] bool isHeld() const {
        return client_.isHeld();
    }

    // The address where the person signs in, which the caller opens in the browser; empty when it
    // must not.
    QUrl signIn();
    // The address the browser came back with (SignIn::returned()).
    void returned(const QString& address) {
        sign_in_.returned(address);
    }
    void cancelSignIn();
    // With what the person pasted: the address the browser ended at, or the token.
    void finishSignIn(const QString& text);
    // Forgets the session and what waited to go up. The matches stay.
    void signOut();

    // What the person has not agreed to yet.
    [[nodiscard]] const QList<Change>& changes() const {
        return changes_;
    }
    void applyChanges();
    // Tries now what waits for a connection or for AniList, and what it refused.
    void retry();

    // Every work of the library with its answer, for the person to correct.
    [[nodiscard]] QList<Found> matches() const;
    // For a work whose right answer is not among its candidates: searched() follows.
    void search(const QString& text);
    // The works `slug` is there, in order, from its candidates or the last search.
    void link(const QString& slug, const QList<int>& media);
    // Not there, or not to be there.
    void exclude(const QString& slug);
    // Looks for it again as if the person had said nothing.
    void lookAgain(const QString& slug);

    // Reads the list again: listRead() follows, and incoming() is up to date.
    void readList();
    [[nodiscard]] bool isReadingList() const {
        return reading_;
    }
    [[nodiscard]] bool isListKnown() const {
        return list_known_;
    }
    [[nodiscard]] QList<Incoming> incoming() const;
    // Marks here what is watched there; how many episodes changed.
    int bringProgress();
    [[nodiscard]] bool canUndo() const {
        return !brought_.isEmpty();
    }
    void undoBringProgress();

signals:
    void changed();
    void matchesChanged();
    void signedIn();
    void signInFailed(SignInFailure failure);
    // Once each time a session ends without the person asking.
    void sessionExpired();
    void searched(const QString& text, const QList<Media>& found, bool failed);
    void listRead(bool ok);

private:
    [[nodiscard]] bool running() const {
        return enabled_ && account_ && !token_.isEmpty();
    }
    void begin();
    // Queues what changed here and was not: as AnimeHub closed, or without its database.
    void catchUp();
    void resume();
    void halt();
    void expire();
    // After a library that could not be read was replaced, whose session this one does not know:
    // a token it left belongs to nobody, and is removed.
    void settleSession();
    void authorized(const QByteArray& token);

    // The person's list as it is read, part by part.
    struct List {
        Entries entries;
        QHash<int, Media> media;
    };
    void readChunk(int chunk, List list);
    void listDone(List list);
    // Finds the works whose telling the person has not seen, and what it would change: changes_,
    // reading the list first when what is known of it is old.
    void compare();

    void lookFor(const QStringList& slugs);
    void lookForNext();
    void lookForWith(const LocalWork& work, const QStringList& searches, QList<Media> found);
    void answer(const LocalWork& work, const Decision& decision);
    // Replaces what `work` was there; another one is told nothing before the person sees it.
    bool settle(Match match, const std::optional<Match>& old);
    void tellMatches();
    // From the works already on the person's list, which spares most searches.
    [[nodiscard]] Decision decideFromList(const LocalWork& work) const;

    void libraryChanged(const QString& slug);
    void reconcile(const QString& slug);
    void send();
    // One write at a time, planned from what is there right before it and never sent late:
    // `written`, the works of AniList `pending` already changed.
    void readAndWrite(const Pending& pending, const QSet<int>& written);
    void write(const Pending& pending, const QList<int>& ids, const Write& write, bool last,
               QSet<int> written);
    void told(const Pending& pending, const QList<int>& ids);
    [[nodiscard]] bool wants(const LocalWork& work, const Match& match) const;
    void waitAndRetry();
    void worked();
    // Handles what ends the session or needs waiting; whether it did.
    bool interrupted(Failure failure);

    library::LibraryService& library_;
    Repository repository_;
    Store store_;
    Options options_;
    Client client_;
    SignIn sign_in_;
    QByteArray token_;
    // Read when it is first needed: turned off, only by the first setEnabled().
    mutable std::optional<Account> account_;
    mutable bool account_known_ = false;
    bool enabled_ = false;
    bool checking_ = false;  // the account of a token just received
    bool comparing_ = false; // the list is needed, before anything else is looked for
    bool reading_ = false;
    bool sending_ = false;
    bool waiting_ = false;
    QTimer retry_;
    std::chrono::milliseconds retry_after_;
    QTimer sweep_; // works that joined the library, all at once
    QTimer tell_;  // several matches, said once

    bool list_known_ = false;
    QElapsedTimer list_read_;
    Entries entries_;
    QHash<int, Media> listed_;
    QHash<QString, QList<int>> listed_by_base_;

    QStringList to_match_;
    int match_total_ = 0;
    bool looking_ = false;
    QList<Change> changes_;
    QHash<int, Media> searched_;
    QList<EpisodeBefore> brought_;
};

} // namespace animehub::integrations::anilist

#endif // ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SERVICE_H
