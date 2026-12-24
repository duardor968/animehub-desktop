#ifndef ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SERVICE_H
#define ANIMEHUB_CORE_INTEGRATIONS_ANILIST_SERVICE_H

#include "anilist_client.h"
#include "anilist_plan.h"
#include "anilist_repository.h"
#include "anilist_sign_in.h"
#include "library/library_service.h"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <chrono>
#include <functional>
#include <optional>

namespace animehub::integrations::anilist {

// The person's AniList list, kept up with what they watch here. It asks only about the works of
// their library, with their session. Nothing is written there before the person has seen what
// would change; from then on, what is watched here goes up by itself, through a queue that
// survives a cut or a closed app. It never lowers nor deletes anything there, and what is there
// comes down only when the person asks.
class Service final : public QObject {
    Q_OBJECT

public:
    enum class State {
        SignedOut,
        SigningIn, // the browser is at AniList's page, or the account is being read
        Expired,   // its session ended: the queue waits for the person to sign in again
        Off,       // connected, and turned off
        Matching,  // looking for the library's works there
        Comparing, // reading the list
        Review,    // changes() wait for the person's yes
        Sending,
        Waiting, // no connection, or AniList is down: it tries again by itself
        Synced,
    };
    enum class SignInFailure { Denied, TimedOut, Network, NotSaved, NotAToken };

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
    [[nodiscard]] const std::optional<Account>& account() const {
        return account_;
    }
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

    // The address where the person signs in, which the caller opens in the browser.
    QUrl signIn();
    void cancelSignIn();
    // With what the person pasted: the address the browser ended at, or the token.
    void finishSignIn(const QString& text);
    // Forgets the session and what waited to go up. The matches stay.
    void signOut();

    // Only while Review.
    [[nodiscard]] const QList<Change>& changes() const {
        return changes_;
    }
    void applyChanges();
    // Tries now what waits for a connection, and what AniList refused.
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
    void resume();
    void halt();
    void expire();
    void authorized(const QByteArray& token);

    // The person's list as it is read, part by part.
    struct List {
        Entries entries;
        QHash<int, Media> media;
    };
    void readChunk(int chunk, List list);
    void listDone(List list);
    // What the person would have to see now; with nothing, it goes on alone.
    void review();

    void lookFor(const QStringList& slugs);
    void lookForNext();
    void lookForWith(const LocalWork& work, const QStringList& searches, QList<Media> found);
    void answer(const LocalWork& work, const Decision& decision);
    void lookingDone();
    void tellMatches();
    // From the works already on the person's list, which spares most searches.
    [[nodiscard]] Decision decideFromList(const LocalWork& work) const;

    void libraryChanged(const QString& slug);
    void reconcile(const QString& slug);
    void send();
    void sendBatch(QList<Pending> batch, const QSet<int>& asked, const QSet<int>& gone);
    void sendWrites(const Pending& pending, QList<Write> writes, std::function<void()> next);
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
    std::optional<Account> account_;
    bool enabled_ = false;
    bool checking_ = false;  // the account of a token just received
    bool comparing_ = false; // the list first, then the works, then the person's yes
    bool reading_ = false;
    bool sending_ = false;
    bool waiting_ = false;
    QTimer retry_;
    std::chrono::milliseconds retry_after_;
    QTimer sweep_; // works that joined the library, all at once
    QTimer tell_;  // several matches, said once

    bool list_known_ = false;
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
