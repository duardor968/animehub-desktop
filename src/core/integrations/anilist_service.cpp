#include "anilist_service.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>
#include <utility>

namespace animehub::integrations::anilist {
namespace {

constexpr int kChunk = 500; // as many entries as AniList gives at once
constexpr int kBatch = 10;  // works whose entries are read together before writing them
constexpr int kPage = 50;   // as many works as AniList gives at once by their id
constexpr int kSearchResults = 10;
constexpr std::chrono::milliseconds kSweepDelay{1000};
constexpr std::chrono::milliseconds kTellDelay{50};

bool check(const Stored<void>& result) {
    if (!result) {
        qWarning("anilist: %s", qPrintable(result.error().message));
    }
    return result.has_value();
}

template <class T> T valueOr(const Stored<T>& result, T otherwise = {}) {
    if (!result) {
        qWarning("anilist: %s", qPrintable(result.error().message));
        return otherwise;
    }
    return *result;
}

// When the token stops working, from the token itself; 0 when it does not say.
qint64 expiryOf(const QByteArray& token) {
    const auto payload =
        QByteArray::fromBase64(token.split('.').value(1), QByteArray::Base64UrlEncoding);
    return static_cast<qint64>(QJsonDocument::fromJson(payload).object().value(u"exp").toDouble());
}

bool hasExpired(const QByteArray& token) {
    const auto expiry = expiryOf(token);
    return expiry > 0 && expiry <= QDateTime::currentSecsSinceEpoch();
}

Entry readEntry(const QJsonObject& object) {
    return {.status = object.value(u"status").toString(),
            .progress = object.value(u"progress").toInt(),
            .score = static_cast<int>(object.value(u"score").toDouble())};
}

QString entryFields() {
    return QStringLiteral("status progress score(format:POINT_100)");
}

QString searchQuery() {
    static const auto query =
        QStringLiteral("query($text:String,$count:Int){Page(page:1,perPage:$count){media(search:"
                       "$text,type:ANIME){%1}}}")
            .arg(mediaFields());
    return query;
}

QJsonObject searchVariables(const QString& text) {
    return {{QStringLiteral("text"), text}, {QStringLiteral("count"), kSearchResults}};
}

QList<Media> readSearch(const QJsonObject& data) {
    QList<Media> found;
    for (const auto& value : data.value(u"Page").toObject().value(u"media").toArray()) {
        if (const auto media = readMedia(value.toObject())) {
            found.append(*media);
        }
    }
    return found;
}

QList<int> idsOf(const Candidate& parts) {
    QList<int> ids;
    for (const auto& media : parts) {
        ids.append(media.id);
    }
    return ids;
}

} // namespace

Service::Service(library::LibraryService& library, storage::Database& database,
                 QNetworkAccessManager& network, Store store, Options options, QObject* parent)
    : QObject(parent), library_(library), repository_(database), store_(std::move(store)),
      options_(std::move(options)), client_(network, options_.client), sign_in_(options_.signIn),
      retry_after_(options_.retry) {
    if (isAvailable()) {
        account_ = valueOr(repository_.account());
    }
    retry_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, [this] {
        waiting_ = false;
        resume();
        emit changed();
    });
    sweep_.setSingleShot(true);
    sweep_.setInterval(kSweepDelay);
    connect(&sweep_, &QTimer::timeout, this, [this] {
        if (running()) {
            check(repository_.forgetRemoved());
            tellMatches();
            lookFor(valueOr(repository_.unmatched()));
        }
    });
    tell_.setSingleShot(true);
    tell_.setInterval(kTellDelay);
    connect(&tell_, &QTimer::timeout, this, &Service::matchesChanged);
    connect(&client_, &Client::heldChanged, this, &Service::changed);
    connect(&sign_in_, &SignIn::authorized, this, &Service::authorized);
    connect(&sign_in_, &SignIn::denied, this, [this] {
        emit changed();
        emit signInFailed(SignInFailure::Denied);
    });
    connect(&sign_in_, &SignIn::expired, this, [this] {
        emit changed();
        emit signInFailed(SignInFailure::TimedOut);
    });
    connect(&library_, &library::LibraryService::animeChanged, this, &Service::libraryChanged);
    connect(&library_, &library::LibraryService::listChanged, this, [this] {
        if (running()) {
            sweep_.start();
        }
    });
}

Service::State Service::state() const {
    if (checking_ || sign_in_.isActive()) {
        return State::SigningIn;
    }
    if (!account_) {
        return State::SignedOut;
    }
    if (!enabled_) {
        return State::Off;
    }
    if (token_.isEmpty()) {
        return State::Expired;
    }
    if (waiting_) {
        return State::Waiting;
    }
    if (comparing_ && !list_known_) {
        return State::Comparing;
    }
    if (!to_match_.isEmpty()) {
        return State::Matching;
    }
    if (comparing_) {
        return State::Review;
    }
    return sending_ ? State::Sending : State::Synced;
}

int Service::pendingCount() const {
    return account_ ? valueOr(repository_.pendingCount()) : 0;
}

QStringList Service::refused() const {
    return account_ ? valueOr(repository_.refused()) : QStringList();
}

// --- The session

void Service::setEnabled(bool enabled) {
    enabled = enabled && isAvailable();
    if (enabled == enabled_) {
        return;
    }
    enabled_ = enabled;
    if (!account_) {
        emit changed();
        return;
    }
    halt();
    if (enabled) {
        token_ = store_.read();
        if (hasExpired(token_)) {
            expire();
            return;
        }
        begin();
    } else {
        token_.clear();
        // What is watched from now on is not followed: turned on again, it is compared again.
        if (account_->compared) {
            account_->compared = false;
            check(repository_.saveAccount(*account_));
        }
        check(repository_.clearPending());
    }
    emit changed();
}

void Service::begin() {
    if (!running()) {
        return;
    }
    client_.setToken(token_);
    retry_after_ = options_.retry;
    check(repository_.forgetRemoved());
    comparing_ = !account_->compared;
    if (!comparing_) {
        // What changed as AnimeHub closed, if it was cut before being queued.
        const auto matches = valueOr(repository_.matches());
        for (const auto& work : valueOr(repository_.works())) {
            if (const auto match = matches.constFind(work.slug);
                match != matches.cend() && wants(work, *match)) {
                check(repository_.enqueue(
                    {.slug = work.slug, .wanted = reachOf(work, match->parts)}));
            }
        }
        lookFor(valueOr(repository_.unmatched()));
    }
    resume();
}

void Service::resume() {
    if (!running() || waiting_) {
        return;
    }
    if (comparing_ && !list_known_) {
        if (!reading_) {
            readChunk(1, {});
        }
        return;
    }
    lookForNext();
    send();
}

void Service::halt() {
    sign_in_.stop();
    client_.cancel();
    client_.setToken({});
    retry_.stop();
    sweep_.stop();
    checking_ = waiting_ = comparing_ = sending_ = looking_ = list_known_ = false;
    to_match_.clear();
    match_total_ = 0;
    changes_.clear();
    entries_.clear();
    listed_.clear();
    listed_by_base_.clear();
    searched_.clear();
    if (std::exchange(reading_, false)) {
        emit listRead(false);
    }
}

void Service::expire() {
    halt();
    token_.clear();
    store_.remove();
    const bool told = account_->expired;
    account_->expired = true;
    check(repository_.saveAccount(*account_));
    emit changed();
    if (!told) {
        emit sessionExpired();
    }
}

QUrl Service::signIn() {
    if (!isAvailable() || running() || checking_) {
        return {};
    }
    if (!sign_in_.start()) {
        qWarning("anilist: port %d is taken; the sign-in is finished by hand",
                 options_.signIn.port);
    }
    emit changed();
    return sign_in_.page();
}

void Service::cancelSignIn() {
    sign_in_.stop();
    if (std::exchange(checking_, false)) {
        client_.cancel();
        client_.setToken({});
    }
    emit changed();
}

void Service::finishSignIn(const QString& text) {
    if (!sign_in_.isActive()) {
        return;
    }
    const auto token = SignIn::tokenIn(text);
    if (!token) {
        emit signInFailed(SignInFailure::NotAToken);
        return;
    }
    sign_in_.stop();
    authorized(*token);
}

void Service::authorized(const QByteArray& token) {
    halt();
    checking_ = true;
    client_.setToken(token);
    emit changed();
    const auto fail = [this](SignInFailure failure) {
        checking_ = false;
        client_.setToken({});
        emit changed();
        emit signInFailed(failure);
    };
    client_.send(QStringLiteral("query{Viewer{id name}}"), {}, Client::Order::Now,
                 [this, token, fail](const Answer& answer) {
                     if (!answer) {
                         fail(answer.error() == Failure::Unauthorized ? SignInFailure::NotAToken
                                                                      : SignInFailure::Network);
                         return;
                     }
                     const auto viewer = answer->value(u"Viewer").toObject();
                     const auto id = viewer.value(u"id").toInteger();
                     if (id <= 0) {
                         fail(SignInFailure::Network);
                         return;
                     }
                     if (!store_.save(token)) {
                         fail(SignInFailure::NotSaved);
                         return;
                     }
                     // Another person's list: nothing of the previous one applies to it.
                     if (account_ && account_->userId != id) {
                         check(repository_.forgetAccount());
                         account_.reset();
                     }
                     account_ = Account{.userId = id,
                                        .name = viewer.value(u"name").toString(),
                                        .compared = account_ && account_->compared};
                     check(repository_.saveAccount(*account_));
                     checking_ = false;
                     if (enabled_) {
                         token_ = token;
                         begin();
                     }
                     emit changed();
                     emit signedIn();
                 });
}

void Service::signOut() {
    halt();
    token_.clear();
    store_.remove();
    account_.reset();
    brought_.clear();
    check(repository_.forgetAccount());
    emit changed();
}

// --- Failures

void Service::waitAndRetry() {
    waiting_ = true;
    retry_.start(retry_after_);
    retry_after_ = std::min(retry_after_ * 2, options_.retryLimit);
    emit changed();
}

void Service::worked() {
    retry_after_ = options_.retry;
}

bool Service::interrupted(Failure failure) {
    switch (failure) {
    case Failure::Unauthorized:
        expire();
        return true;
    case Failure::Network:
    case Failure::Unavailable:
        waitAndRetry();
        return true;
    case Failure::Rejected:
        return false;
    }
    return false;
}

void Service::retry() {
    if (!running()) {
        return;
    }
    check(repository_.retryRefused());
    retry_.stop();
    waiting_ = false;
    worked();
    resume();
    emit changed();
}

// --- The list and the comparison

void Service::readList() {
    if (running() && !reading_ && !comparing_) {
        readChunk(1, {});
        emit changed();
    }
}

void Service::readChunk(int chunk, List list) {
    static const auto kQuery =
        QStringLiteral("query($user:Int,$chunk:Int,$size:Int){MediaListCollection(userId:$user,"
                       "type:ANIME,chunk:$chunk,perChunk:$size){hasNextChunk lists{entries{%1 "
                       "media{%2}}}}}")
            .arg(entryFields(), mediaFields());
    reading_ = true;
    client_.send(kQuery,
                 {{QStringLiteral("user"), account_->userId},
                  {QStringLiteral("chunk"), chunk},
                  {QStringLiteral("size"), kChunk}},
                 Client::Order::Now,
                 [this, chunk, list = std::move(list)](const Answer& answer) mutable {
                     if (!answer) {
                         reading_ = false;
                         if (answer.error() == Failure::Unauthorized) {
                             expire();
                         } else if (comparing_) {
                             waitAndRetry(); // the rest hangs from it
                         } else {
                             emit changed();
                         }
                         emit listRead(false);
                         return;
                     }
                     worked();
                     const auto collection = answer->value(u"MediaListCollection").toObject();
                     for (const auto& group : collection.value(u"lists").toArray()) {
                         // An entry is also in each of the person's own lists it belongs to.
                         for (const auto& value : group.toObject().value(u"entries").toArray()) {
                             const auto entry = value.toObject();
                             if (const auto media = readMedia(entry.value(u"media").toObject())) {
                                 list.entries.insert(media->id, readEntry(entry));
                                 list.media.insert(media->id, *media);
                             }
                         }
                     }
                     if (collection.value(u"hasNextChunk").toBool()) {
                         readChunk(chunk + 1, std::move(list));
                         return;
                     }
                     listDone(std::move(list));
                 });
}

void Service::listDone(List list) {
    reading_ = false;
    list_known_ = true;
    entries_ = std::move(list.entries);
    listed_ = std::move(list.media);
    listed_by_base_.clear();
    // Works without a sure answer may have one by now, or be on the list.
    auto slugs = valueOr(repository_.unmatched());
    const auto old = QDateTime::currentMSecsSinceEpoch() - options_.recheck.count();
    for (const auto& match : valueOr(repository_.matches())) {
        if (!match.manual && match.state != MatchState::Linked && match.checkedAt < old) {
            slugs.append(match.slug);
        }
    }
    lookFor(slugs);
    emit changed();
    emit listRead(true);
}

void Service::review() {
    changes_.clear();
    const auto matches = repository_.matches();
    const auto works = repository_.works();
    if (!matches || !works) {
        // Without them "nothing changes" would be a guess.
        qWarning("anilist: the library could not be read");
        waitAndRetry();
        return;
    }
    for (const auto& work : *works) {
        const auto match = matches->constFind(work.slug);
        if (match == matches->cend() || match->state != MatchState::Linked) {
            continue;
        }
        if (auto writes = planWrites(work, *match, entries_); !writes.isEmpty()) {
            changes_.append({.work = work, .writes = std::move(writes)});
        }
    }
    if (changes_.isEmpty()) {
        applyChanges(); // both sides agree: there is nothing to ask
    } else {
        emit changed();
    }
}

void Service::applyChanges() {
    if (state() != State::Review) {
        return;
    }
    const auto matches = repository_.matches();
    const auto works = repository_.works();
    bool saved = matches && works;
    if (saved) {
        QSet<QString> changing;
        for (const auto& [work, writes] : std::as_const(changes_)) {
            changing.insert(work.slug);
            saved =
                saved &&
                check(repository_.enqueue(
                    {.slug = work.slug, .wanted = reachOf(work, matches->value(work.slug).parts)}));
        }
        // The rest is level: only what changes from now on goes up.
        QHash<QString, Reach> level;
        for (const auto& work : *works) {
            const auto match = matches->constFind(work.slug);
            if (match != matches->cend() && match->state == MatchState::Linked &&
                !changing.contains(work.slug)) {
                level.insert(work.slug, reachOf(work, match->parts));
            }
        }
        saved = saved && check(repository_.saveSent(level));
    }
    account_->compared = true;
    if (!saved || !check(repository_.saveAccount(*account_))) {
        account_->compared = false; // nothing was sent: it is compared again
        waitAndRetry();
        return;
    }
    comparing_ = false;
    changes_.clear();
    send();
    emit changed();
}

// --- Which work is which

void Service::lookFor(const QStringList& slugs) {
    if (to_match_.isEmpty()) {
        match_total_ = 0;
    }
    for (const auto& slug : slugs) {
        if (!to_match_.contains(slug)) {
            to_match_.append(slug);
            ++match_total_;
        }
    }
    if (!slugs.isEmpty() || comparing_) {
        lookForNext();
    }
}

Decision Service::decideFromList(const LocalWork& work) const {
    QList<Media> alike;
    for (const auto& base : basesOf({work.title.title, work.title.alternativeTitle})) {
        for (const int id : listed_by_base_.value(base)) {
            alike.append(listed_.value(id));
        }
    }
    return decide(work.title, alike);
}

void Service::lookForNext() {
    if (!running() || looking_ || waiting_) {
        return;
    }
    if (!to_match_.isEmpty() && listed_by_base_.isEmpty()) {
        for (const auto& media : std::as_const(listed_)) {
            for (const auto& base : basesOf(media.names)) {
                listed_by_base_[base].append(media.id);
            }
        }
    }
    while (!to_match_.isEmpty()) {
        const auto slug = to_match_.first();
        const auto work = valueOr(repository_.work(slug));
        if (!work) {
            to_match_.removeFirst(); // it left the library meanwhile
            continue;
        }
        if (const auto decision = decideFromList(*work); decision.sure) {
            to_match_.removeFirst();
            answer(*work, decision);
            continue;
        }
        looking_ = true;
        lookForWith(*work, searchesFor(work->title), {});
        return;
    }
    lookingDone();
}

void Service::lookForWith(const LocalWork& work, const QStringList& searches, QList<Media> found) {
    client_.send(searchQuery(), searchVariables(searches.first()), Client::Order::InTurn,
                 [this, work, searches, found = std::move(found)](const Answer& result) mutable {
                     if (!result && interrupted(result.error())) {
                         looking_ = false;
                         return;
                     }
                     if (result) {
                         worked();
                         found += readSearch(*result);
                     }
                     const auto decision = decide(work.title, found);
                     if (!decision.sure && searches.size() > 1) {
                         lookForWith(work, searches.mid(1), std::move(found));
                         return;
                     }
                     looking_ = false;
                     // The person may have answered meanwhile.
                     if (to_match_.removeOne(work.slug)) {
                         answer(work, decision);
                     }
                     lookForNext();
                     emit changed();
                 });
}

void Service::answer(const LocalWork& work, const Decision& decision) {
    const auto old = valueOr(repository_.match(work.slug));
    Match match{.slug = work.slug,
                .state = decision.sure                   ? MatchState::Linked
                         : decision.candidates.isEmpty() ? MatchState::Missing
                                                         : MatchState::Doubtful,
                .candidates = decision.candidates};
    if (decision.sure) {
        match.parts = decision.candidates.first();
    } else if (old && old->state == MatchState::Linked) {
        match = *old; // no better answer than the one it has
    }
    if (old && idsOf(old->parts) == idsOf(match.parts)) {
        match.sent = old->sent;
    }
    match.checkedAt = QDateTime::currentMSecsSinceEpoch();
    if (check(repository_.saveMatch(match))) {
        tellMatches();
        reconcile(work.slug);
    }
}

void Service::lookingDone() {
    match_total_ = 0;
    if (comparing_ && list_known_) {
        review();
        return;
    }
    emit changed();
}

void Service::tellMatches() {
    if (!tell_.isActive()) {
        tell_.start();
    }
}

QList<Service::Found> Service::matches() const {
    QList<Found> found;
    const auto matches = valueOr(repository_.matches());
    for (const auto& work : valueOr(repository_.works())) {
        if (const auto match = matches.constFind(work.slug); match != matches.cend()) {
            found.append({.work = work, .match = *match});
        }
    }
    return found;
}

void Service::search(const QString& text) {
    if (!running() || text.trimmed().isEmpty()) {
        emit searched(text, {}, !running());
        return;
    }
    client_.send(searchQuery(), searchVariables(text.trimmed()), Client::Order::Now,
                 [this, text](const Answer& result) {
                     QList<Media> found;
                     if (result) {
                         found = readSearch(*result);
                         for (const auto& media : std::as_const(found)) {
                             searched_.insert(media.id, media);
                         }
                     } else if (result.error() == Failure::Unauthorized) {
                         expire();
                     }
                     emit searched(text, found, !result);
                 });
}

void Service::link(const QString& slug, const QList<int>& media) {
    const auto old = valueOr(repository_.match(slug)).value_or(Match{.slug = slug});
    auto known = searched_;
    for (const auto& candidate : old.candidates + QList<Candidate>{old.parts}) {
        for (const auto& part : candidate) {
            known.insert(part.id, part);
        }
    }
    Match match{.slug = slug,
                .state = MatchState::Linked,
                .manual = true,
                .candidates = old.candidates,
                .checkedAt = QDateTime::currentMSecsSinceEpoch()};
    for (const int id : media) {
        if (!known.contains(id)) {
            return;
        }
        match.parts.append(known.value(id));
    }
    if (match.parts.isEmpty() || !valueOr(repository_.work(slug))) {
        return;
    }
    if (idsOf(old.parts) == media) {
        match.sent = old.sent;
    }
    to_match_.removeOne(slug);
    if (check(repository_.saveMatch(match))) {
        tellMatches();
        reconcile(slug);
        emit changed();
    }
}

void Service::exclude(const QString& slug) {
    const auto old = valueOr(repository_.match(slug)).value_or(Match{.slug = slug});
    to_match_.removeOne(slug);
    check(repository_.dropPending(slug));
    check(repository_.saveMatch({.slug = slug,
                                 .state = MatchState::Excluded,
                                 .manual = true,
                                 .candidates = old.candidates,
                                 .checkedAt = QDateTime::currentMSecsSinceEpoch()}));
    tellMatches();
    reconcile(slug);
    emit changed();
}

void Service::lookAgain(const QString& slug) {
    if (!running()) {
        return;
    }
    check(repository_.dropPending(slug));
    check(repository_.removeMatch(slug));
    tellMatches();
    lookFor({slug});
    emit changed();
}

// --- What goes up

bool Service::wants(const LocalWork& work, const Match& match) const {
    if (match.state != MatchState::Linked) {
        return false;
    }
    const auto reach = reachOf(work, match.parts);
    const auto sent = match.sent.value_or(Reach{});
    return reach.progress > sent.progress || (reach.score > 0 && reach.score != sent.score);
}

void Service::libraryChanged(const QString& slug) {
    if (enabled_ && account_) {
        reconcile(slug);
    }
}

void Service::reconcile(const QString& slug) {
    const auto match = valueOr(repository_.match(slug));
    const auto work = valueOr(repository_.work(slug));
    if (!work) {
        if (match) {
            check(repository_.forgetRemoved());
            tellMatches();
        }
    } else if (!match) {
        if (running()) {
            lookFor({slug});
        }
        return;
    }
    if (comparing_) {
        if (state() == State::Review) {
            review();
        }
        return;
    }
    if (!work || !account_ || !account_->compared || !enabled_) {
        return;
    }
    const auto old = QDateTime::currentMSecsSinceEpoch() - options_.recheck.count();
    if (running() && match->state == MatchState::Linked && !match->manual &&
        match->checkedAt < old && goesPast(*work, match->parts)) {
        lookFor({slug}); // a second half began there, or it was never this one
    }
    if (wants(*work, *match) &&
        check(repository_.enqueue({.slug = slug, .wanted = reachOf(*work, match->parts)}))) {
        send();
        emit changed();
    }
}

void Service::send() {
    if (!running() || !account_->compared || comparing_ || sending_ || waiting_) {
        return;
    }
    const auto batch = valueOr(repository_.pending(kBatch));
    if (batch.isEmpty()) {
        return;
    }
    sending_ = true;
    QSet<int> asked;
    for (const auto& pending : batch) {
        if (const auto match = valueOr(repository_.match(pending.slug))) {
            const auto ids = idsOf(match->parts);
            if (asked.size() + ids.size() > kPage) {
                break; // with the next ones
            }
            for (const int id : ids) {
                asked.insert(id);
            }
        }
    }
    if (asked.isEmpty()) {
        sendBatch(batch, {}, {});
        return;
    }
    // What is there now, right before writing over it: the person may have been there too.
    static const auto kQuery =
        QStringLiteral("query($ids:[Int]){Page(page:1,perPage:%1){media(id_in:$ids,type:ANIME){id "
                       "episodes mediaListEntry{%2}}}}")
            .arg(QString::number(kPage), entryFields());
    QJsonArray ids;
    for (const int id : std::as_const(asked)) {
        ids.append(id);
    }
    client_.send(kQuery, {{QStringLiteral("ids"), ids}}, Client::Order::InTurn,
                 [this, batch, asked](const Answer& answer) {
                     if (!answer) {
                         sending_ = false;
                         if (!interrupted(answer.error())) {
                             waitAndRetry(); // reading is never refused: something is off there
                         }
                         return;
                     }
                     worked();
                     QHash<int, int> episodes;
                     for (const auto& value :
                          answer->value(u"Page").toObject().value(u"media").toArray()) {
                         const auto media = value.toObject();
                         const int id = media.value(u"id").toInt();
                         episodes.insert(id, media.value(u"episodes").toInt());
                         const auto entry = media.value(u"mediaListEntry");
                         if (entry.isObject()) {
                             entries_.insert(id, readEntry(entry.toObject()));
                         } else {
                             entries_.remove(id);
                         }
                     }
                     QSet<int> gone = asked;
                     for (const auto& [id, count] : episodes.asKeyValueRange()) {
                         gone.remove(id);
                     }
                     // How many episodes it has may be known only now.
                     for (const auto& pending : batch) {
                         auto match = valueOr(repository_.match(pending.slug));
                         if (!match) {
                             continue;
                         }
                         bool grown = false;
                         for (auto& media : match->parts) {
                             const int count = episodes.value(media.id);
                             grown = grown || (count > 0 && count != media.episodes);
                             media.episodes = count > 0 ? count : media.episodes;
                         }
                         if (grown) {
                             check(repository_.saveMatch(*match));
                         }
                     }
                     sendBatch(batch, asked, gone);
                 });
}

void Service::sendBatch(QList<Pending> batch, const QSet<int>& asked, const QSet<int>& gone) {
    while (!batch.isEmpty()) {
        const auto pending = batch.takeFirst();
        const auto work = valueOr(repository_.work(pending.slug));
        auto match = valueOr(repository_.match(pending.slug));
        bool settled = true;
        if (work && match && match->state == MatchState::Linked) {
            const auto ids = idsOf(match->parts);
            if (!std::ranges::all_of(ids, [&](int id) { return asked.contains(id); })) {
                continue; // it was changed for another one meanwhile: read with the next ones
            }
            if (std::ranges::none_of(ids, [&](int id) { return gone.contains(id); })) {
                sendWrites(pending, planWrites(*work, *match, entries_),
                           [this, batch, asked, gone] { sendBatch(batch, asked, gone); });
                return;
            }
            // AniList took it down, or joined it to another: the person says which one it is.
            match->state = MatchState::Doubtful;
            match->manual = false;
            match->parts.clear();
            match->sent.reset();
            settled = check(repository_.saveMatch(*match));
            tellMatches();
        }
        if (!settled || !check(repository_.dequeue(pending))) {
            sending_ = false;
            waitAndRetry();
            return;
        }
    }
    sending_ = false;
    emit changed();
    send();
}

void Service::sendWrites(const Pending& pending, QList<Write> writes, std::function<void()> next) {
    if (writes.isEmpty()) {
        // The queue forgets it last: cut before, it is read again and there is nothing to write.
        if (!check(repository_.saveSent({{pending.slug, pending.wanted}})) ||
            !check(repository_.dequeue(pending))) {
            sending_ = false;
            waitAndRetry();
            return;
        }
        emit changed();
        next();
        return;
    }
    const auto write = writes.takeFirst();
    QStringList declared{QStringLiteral("$media:Int")};
    QStringList given{QStringLiteral("mediaId:$media")};
    QJsonObject variables{{QStringLiteral("media"), write.media.id}};
    const auto add = [&](const char* name, const char* type, const QJsonValue& value) {
        const auto key = QString::fromLatin1(name);
        declared.append(QStringLiteral("$%1:%2").arg(key, QString::fromLatin1(type)));
        given.append(QStringLiteral("%1:$%1").arg(key));
        variables.insert(key, value);
    };
    // Only what changes: the rest of the entry is the person's.
    if (write.progress) {
        add("progress", "Int", *write.progress);
    }
    if (!write.status.isEmpty()) {
        add("status", "MediaListStatus", write.status);
    }
    if (write.score) {
        add("scoreRaw", "Int", *write.score);
    }
    const auto query = QStringLiteral("mutation(%1){SaveMediaListEntry(%2){%3}}")
                           .arg(declared.join(u','), given.join(u','), entryFields());
    client_.send(query, variables, Client::Order::InTurn,
                 [this, pending, writes, write, next = std::move(next)](const Answer& answer) {
                     if (answer) {
                         worked();
                         entries_.insert(
                             write.media.id,
                             readEntry(answer->value(u"SaveMediaListEntry").toObject()));
                         sendWrites(pending, writes, next);
                         return;
                     }
                     if (answer.error() != Failure::Rejected) {
                         sending_ = false;
                         interrupted(answer.error());
                         return;
                     }
                     if (!check(repository_.refuse(pending))) {
                         sending_ = false;
                         waitAndRetry();
                         return;
                     }
                     emit changed();
                     next(); // the others are not to blame
                 });
}

// --- What comes down

QList<Service::Incoming> Service::incoming() const {
    QList<Incoming> list;
    if (!list_known_) {
        return list;
    }
    const auto matches = valueOr(repository_.matches());
    for (const auto& work : valueOr(repository_.works())) {
        const auto match = matches.constFind(work.slug);
        if (match == matches.cend() || match->state != MatchState::Linked) {
            continue;
        }
        if (const auto through = planBring(work, match->parts, entries_)) {
            list.append({.work = work, .through = *through});
        }
    }
    return list;
}

int Service::bringProgress() {
    QHash<QString, int> through;
    for (const auto& [work, number] : incoming()) {
        through.insert(work.slug, number);
    }
    const auto before = repository_.bringProgress(through);
    if (!before) {
        qWarning("anilist: %s", qPrintable(before.error().message));
        return 0;
    }
    if (before->isEmpty()) {
        return 0;
    }
    brought_ = *before;
    // It came from there: there is nothing to tell of it.
    QHash<QString, Reach> level;
    for (const auto& slug : through.keys()) {
        const auto work = valueOr(repository_.work(slug));
        const auto match = valueOr(repository_.match(slug));
        if (work && match && match->sent) {
            const int progress = reachOf(*work, match->parts).progress;
            level.insert(slug, {.progress = std::max(progress, match->sent->progress),
                                .score = match->sent->score});
        }
    }
    check(repository_.saveSent(level));
    for (const auto& slug : through.keys()) {
        library_.announce(slug);
    }
    emit changed();
    return static_cast<int>(before->size());
}

void Service::undoBringProgress() {
    if (!check(repository_.undoProgress(brought_))) {
        return;
    }
    QStringList slugs;
    for (const auto& episode : std::exchange(brought_, {})) {
        if (!slugs.contains(episode.slug)) {
            slugs.append(episode.slug);
        }
    }
    for (const auto& slug : std::as_const(slugs)) {
        library_.announce(slug);
    }
    emit changed();
}

} // namespace animehub::integrations::anilist
