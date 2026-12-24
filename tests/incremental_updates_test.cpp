// The library list and the open anime page update only what changed. Whatever happens to the
// library, in any order, they must end showing what the same ones built anew would show: a
// change nobody was told of (a related work updated by another's refresh) is caught here.

#include "app/anime_view.h"
#include "app/library_model.h"
#include "downloads/aria2.h"

#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaProperty>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <optional>

using namespace animehub;
using app::AnimeView;
using app::LibraryModel;

namespace {

// What bindings to an object's properties hold: each is read again only when its own NOTIFY
// signal says so.
class Bindings final : public QObject {
    Q_OBJECT

public:
    Bindings(const QObject& object, const QSet<QByteArray>& skip) : object_(object) {
        const auto slot = metaObject()->method(metaObject()->indexOfSlot("notified()"));
        const auto* meta = object.metaObject();
        for (int index = meta->propertyOffset(); index < meta->propertyCount(); ++index) {
            const auto property = meta->property(index);
            if (!property.hasNotifySignal() || skip.contains(property.name())) {
                continue;
            }
            properties_.append(property);
            values_.append(property.read(&object));
            connect(&object, property.notifySignal(), this, slot, Qt::UniqueConnection);
        }
    }

    // The properties that show something else than the same ones of `other`.
    [[nodiscard]] QStringList differences(const QObject& other) const {
        QStringList names;
        for (qsizetype i = 0; i < properties_.size(); ++i) {
            const auto expected = properties_[i].read(&other);
            if (values_[i] != expected) {
                QString text;
                QDebug(&text) << properties_[i].name() << values_[i] << "is not" << expected;
                names.append(text);
            }
        }
        return names;
    }

private slots:
    void notified() {
        for (qsizetype i = 0; i < properties_.size(); ++i) {
            if (properties_[i].notifySignalIndex() == senderSignalIndex()) {
                values_[i] = properties_[i].read(&object_);
            }
        }
    }

private:
    const QObject& object_;
    QList<QMetaProperty> properties_;
    QVariantList values_;
};

// What a view's delegates hold of a model: rows come, go and move, and a role is read again only
// when dataChanged() names it.
class Delegates final : public QObject {
public:
    explicit Delegates(const QAbstractItemModel& model) : model_(model) {
        const auto reload = [this] { rows_ = read(model_); };
        reload();
        connect(&model, &QAbstractItemModel::modelReset, this, reload);
        connect(&model, &QAbstractItemModel::rowsInserted, this,
                [this](const QModelIndex&, int first, int last) {
                    for (int row = first; row <= last; ++row) {
                        rows_.insert(row, readRow(model_, row));
                    }
                });
        connect(&model, &QAbstractItemModel::rowsRemoved, this,
                [this](const QModelIndex&, int first, int last) {
                    rows_.remove(first, last - first + 1);
                });
        connect(&model, &QAbstractItemModel::rowsMoved, this,
                [this](const QModelIndex&, int first, int last, const QModelIndex&, int target) {
                    const auto moved = rows_.mid(first, last - first + 1);
                    rows_.remove(first, moved.size());
                    const auto at = target > first ? target - moved.size() : target;
                    for (qsizetype i = 0; i < moved.size(); ++i) {
                        rows_.insert(at + i, moved[i]);
                    }
                });
        connect(&model, &QAbstractItemModel::dataChanged, this,
                [this](const QModelIndex& first, const QModelIndex& last, const QList<int>& roles) {
                    for (int row = first.row(); row <= last.row(); ++row) {
                        const auto now = readRow(model_, row);
                        for (const auto role : roles.isEmpty() ? now.keys() : roles) {
                            if (now.contains(role)) {
                                rows_[row][role] = now[role];
                            }
                        }
                    }
                });
    }

    [[nodiscard]] QStringList differences(const QAbstractItemModel& other) const {
        const auto expected = read(other);
        QStringList texts;
        if (rows_.size() != expected.size()) {
            texts.append(QStringLiteral("%1 rows, not %2").arg(rows_.size()).arg(expected.size()));
        }
        for (qsizetype row = 0; row < std::min(rows_.size(), expected.size()); ++row) {
            if (rows_[row] != expected[row]) {
                QString text;
                QDebug(&text) << "row" << row << rows_[row] << "is not" << expected[row];
                texts.append(text);
            }
        }
        return texts;
    }

private:
    using Row = QHash<int, QVariant>;
    static Row readRow(const QAbstractItemModel& model, int row) {
        Row values;
        for (const auto role : model.roleNames().keys()) {
            values.insert(role, model.data(model.index(row, 0), role));
        }
        return values;
    }
    static QList<Row> read(const QAbstractItemModel& model) {
        QList<Row> rows;
        for (int row = 0; row < model.rowCount(); ++row) {
            rows.append(readRow(model, row));
        }
        return rows;
    }

    const QAbstractItemModel& model_;
    QList<Row> rows_;
};

// An answer ready in memory: hundreds of requests to a local server would take most of the test.
class Answer final : public QNetworkReply {
public:
    Answer(const QNetworkRequest& request, const std::optional<QJsonObject>& body, QObject* parent)
        : QNetworkReply(parent),
          body_(body ? QJsonDocument(*body).toJson(QJsonDocument::Compact) : QByteArray()) {
        setRequest(request);
        setUrl(request.url());
        setOperation(QNetworkAccessManager::GetOperation);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, body ? 200 : 404);
        setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        if (!body) {
            setError(ContentNotFoundError, QStringLiteral("not found"));
        }
        open(ReadOnly | Unbuffered);
        QTimer::singleShot(0, this, [this] {
            setFinished(true);
            emit finished();
        });
    }
    void abort() override {}
    [[nodiscard]] qint64 bytesAvailable() const override {
        return body_.size() - at_ + QNetworkReply::bytesAvailable();
    }

protected:
    qint64 readData(char* data, qint64 size) override {
        const auto read = std::min<qint64>(size, body_.size() - at_);
        std::copy_n(body_.constData() + at_, read, data);
        at_ += read;
        return read > 0 ? read : -1;
    }

private:
    QByteArray body_;
    qint64 at_ = 0;
};

// Answers every request of an ApiClient by its path; nothing is a 404.
class Network final : public QNetworkAccessManager {
public:
    std::function<std::optional<QJsonObject>(const QString& path)> answer;

protected:
    QNetworkReply* createRequest(Operation, const QNetworkRequest& request, QIODevice*) override {
        return new Answer(request, answer(request.url().path()), this);
    }
};

// What the API knows of a work now; the library learns it when it, or a related one, refreshes.
struct Work {
    QString slug;
    QString title;
    QString status;
    QString poster;
    int episodes = 6;
    int previous = -1; // the season before and after it
    int next = -1;
};

const QStringList kStatuses{QStringLiteral("AIRING"), QStringLiteral("FINISHED"),
                            QStringLiteral("PAUSED")};

QJsonObject summaryOf(const Work& work) {
    return {{QStringLiteral("id"), work.slug},
            {QStringLiteral("slug"), work.slug},
            {QStringLiteral("title"), work.title},
            {QStringLiteral("synopsis"), QJsonValue::Null},
            {QStringLiteral("posterUrl"), work.poster},
            {QStringLiteral("backdropUrl"), QJsonValue::Null},
            {QStringLiteral("status"), work.status},
            {QStringLiteral("mature"), false}};
}

// QTest::qWaitFor() without its 10 ms naps: everything asked for here answers in memory.
bool soon(const std::function<bool()>& condition) {
    const QDeadlineTimer limit(5000);
    while (!condition()) {
        if (limit.hasExpired()) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents);
    }
    return true;
}

} // namespace

class IncrementalUpdatesTest final : public QObject {
    Q_OBJECT

private slots:
    void anyOrderOfChangesShowsWhatARebuildShows();
};

void IncrementalUpdatesTest::anyOrderOfChangesShowsWhatARebuildShows() {
    // Two chains of seasons, a pair and a lone work; every third one starts outside the library.
    QList<Work> works;
    QList<std::pair<int, int>> chains; // the first one's place and how many
    for (const int length : {4, 4, 2, 1}) {
        chains.append({static_cast<int>(works.size()), length});
        for (int season = 0; season < length; ++season) {
            const int at = static_cast<int>(works.size());
            works.append({.slug = QStringLiteral("work-%1").arg(at),
                          .title = QStringLiteral("Work %1").arg(at),
                          .status = kStatuses.at(at % 3),
                          .poster = QStringLiteral("https://cdn.example/%1.webp").arg(at),
                          .previous = season > 0 ? at - 1 : -1,
                          .next = season + 1 < length ? at + 1 : -1});
        }
    }
    const int count = static_cast<int>(works.size());

    bool answering = true;
    Network network;
    network.answer = [&](const QString& path) -> std::optional<QJsonObject> {
        const auto parts = path.split(u'/', Qt::SkipEmptyParts); // anime/<slug>[/episodes]
        const auto work =
            std::ranges::find(works, parts.value(1), [](const Work& work) { return work.slug; });
        if (work == works.end() || (parts.size() == 2 && !answering)) {
            return std::nullopt;
        }
        if (parts.size() > 2) {
            QJsonArray items;
            for (int number = 1; number <= work->episodes; ++number) {
                items.append(QJsonObject{{QStringLiteral("id"), QString::number(number)},
                                         {QStringLiteral("number"), number},
                                         {QStringLiteral("title"), QJsonValue::Null},
                                         {QStringLiteral("imageUrl"), QJsonValue::Null},
                                         {QStringLiteral("publishedAt"), QJsonValue::Null}});
            }
            return QJsonObject{{QStringLiteral("data"), items},
                               {QStringLiteral("meta"),
                                QJsonObject{{QStringLiteral("page"), 1},
                                            {QStringLiteral("perPage"), 50},
                                            {QStringLiteral("totalPages"), 1},
                                            {QStringLiteral("totalRecords"), work->episodes}}}};
        }
        const auto relation = [&works](int other) {
            return other < 0 ? QJsonArray{}
                             : QJsonArray{
                                   QJsonObject{{QStringLiteral("kind"), QStringLiteral("SEQUEL")},
                                               {QStringLiteral("position"), 0},
                                               {QStringLiteral("anime"), summaryOf(works[other])}}};
        };
        auto data = summaryOf(*work);
        data.insert(QStringLiteral("sourceUrl"),
                    QStringLiteral("https://animeav1.com/media/") + work->slug);
        data.insert(QStringLiteral("genres"), QJsonArray{});
        data.insert(QStringLiteral("relations"), relation(work->next));
        data.insert(QStringLiteral("incomingRelations"), relation(work->previous));
        return QJsonObject{{QStringLiteral("data"), data}};
    };

    QTemporaryDir root;
    auto opened = storage::Database::open(QStringLiteral(":memory:"));
    QVERIFY(opened);
    auto& db = **opened;
    library::LibraryRepository repo(db);
    downloads::DownloadRepository queue(db);
    api::ApiClient api(network, {.baseUrl = QUrl(QStringLiteral("https://api.example/"))});
    library::LibraryService service(repo, api);
    // The only refreshes are the ones asked for below.
    service.setMaintenancePolicy({.franchiseExpansionSpacing = std::chrono::hours(1)});
    downloads::Aria2 aria(network, root.filePath(QStringLiteral("missing/aria2c.exe")),
                          QByteArray("test"));
    downloads::mega::Api mega(network);
    downloads::pixeldrain::Api pixeldrain(network);
    // Downloads wait in line: none starts.
    downloads::DownloadManager manager({api, aria, mega, pixeldrain, queue, repo}, [&root] {
        return downloads::DownloadSettings{.directory = root.filePath(QStringLiteral("Anime")),
                                           .enqueueStartsQueue = false};
    });
    manager.setQueueRunning(false);
    manager.start(true);
    playback::Player player(
        repo, [] { return playback::PlayerSettings{}; }, [](const QString&) { return false; });
    app::AppSettings settings(root.filePath(QStringLiteral("settings.ini")),
                              root.filePath(QStringLiteral("Anime")));
    const auto refresh = [&](const QList<int>& asked) {
        for (const int at : asked) {
            service.refresh(works[at].slug, true);
        }
        return soon([&] {
            return std::ranges::none_of(
                asked, [&](int at) { return service.isRefreshing(works[at].slug); });
        });
    };
    QList<int> all;
    for (int at = 0; at < count; ++at) {
        library::AnimeRecord record;
        record.slug = works[at].slug;
        record.title = works[at].title;
        QVERIFY(repo.saveSnapshot(record, false));
        QVERIFY(at % 3 == 2 || repo.setInLibrary(record.slug, true));
        all.append(at);
    }
    QVERIFY(refresh(all));

    LibraryModel list(service, manager, api);
    // It has no schedule here, and a new one never asks for it.
    const Bindings list_shown(list, {"localTimeText", "nowMinutes", "error", "scheduleFailed",
                                     "scheduleProblem", "scheduleRefreshing"});
    const Delegates list_rows(list);
    const Delegates ready_rows(*list.readyShelf());
    const Delegates missing_rows(*list.downloadShelf());
    const Delegates next_rows(*list.nextShelf());
    AnimeView page({api, service, manager, player, settings, {}, nullptr});
    // What its request brings (the score, the trailer) is not stored: the page opens without it,
    // as offline, and what it says of that request is left out.
    const QSet<QByteArray> kRequest{"refreshing", "problem"};
    const Bindings page_shown(page, kRequest);
    const Bindings episodes_shown(*page.episodes(), {});
    const Delegates episode_rows(*page.episodes());
    int shown = 0;
    const auto open = [&](int at) {
        answering = false;
        shown = at;
        page.open(works[at].slug);
        const bool ended = soon([&] { return !page.refreshing(); });
        answering = true;
        return ended;
    };
    QVERIFY(open(0));

    qint64 franchise = 0;
    const auto differences = [&] {
        LibraryModel fresh_list(service, manager, api);
        fresh_list.setGrouped(list.grouped());
        fresh_list.setArchivedOnly(list.archivedOnly()); // first: the Archivo opens unfiltered
        fresh_list.setFilter(list.filter());
        fresh_list.setOnDiskOnly(list.onDiskOnly());
        fresh_list.setSearch(list.search());
        fresh_list.expandAll();
        fresh_list.openFranchise(franchise);
        // Its own service: what it asks for on opening reaches nobody else.
        api::ApiClient fresh_api(network,
                                 {.baseUrl = QUrl(QStringLiteral("https://api.example/no/"))});
        library::LibraryService fresh_service(repo, fresh_api);
        AnimeView fresh_page({fresh_api, fresh_service, manager, player, settings, {}, nullptr});
        fresh_page.open(works[shown].slug);
        auto texts = list_shown.differences(fresh_list) + list_rows.differences(fresh_list) +
                     ready_rows.differences(*fresh_list.readyShelf()) +
                     missing_rows.differences(*fresh_list.downloadShelf()) +
                     next_rows.differences(*fresh_list.nextShelf());
        // Outside the library a page shows what its own request brought: a related work's
        // refresh tells it nothing.
        if (list.contains(works[shown].slug)) {
            texts += page_shown.differences(fresh_page) +
                     episodes_shown.differences(*fresh_page.episodes()) +
                     episode_rows.differences(*fresh_page.episodes());
        }
        return texts;
    };

    // Always the same few seconds of it; another sequence, or a longer one (200 rounds are some
    // 3,300 changes), by hand.
    const auto setting = [](const char* name, int usual) {
        bool given = false;
        const int value = qEnvironmentVariableIntValue(name, &given);
        return given ? value : usual;
    };
    const int rounds = setting("ANIMEHUB_UPDATES_ROUNDS", 20);
    QRandomGenerator random(static_cast<quint32>(setting("ANIMEHUB_UPDATES_SEED", 20261223)));
    const auto any = [&random](int size) { return static_cast<int>(random.bounded(size)); };
    QStringList log; // of the changes since the last comparison
    int operations = 0;
    int renamed = 0;
    const auto done = [&](const QString& what, int at) {
        log.append(what + u' ' + works[at].slug);
        ++operations;
    };

    // In each chain, the API learns something of a work, and that one or the one beside it is
    // refreshed.
    const auto refresh_chains = [&] {
        QList<int> asked;
        for (const auto& [first, length] : chains) {
            const int at = first + any(length);
            auto& work = works[at];
            switch (any(8)) {
            case 0: // the list is read whole: nothing else shows what it was not told
                work.title = QStringLiteral("Work %1 (%2)").arg(at).arg(++renamed);
                break;
            case 1:
            case 2:
            case 3:
                work.poster =
                    QStringLiteral("https://cdn.example/%1-%2.webp").arg(at).arg(++renamed);
                break;
            case 4:
                work.episodes = std::min(work.episodes + 1, 12);
                break;
            case 5:
                break; // nothing new
            default:
                work.status = kStatuses.at(any(3));
                break;
            }
            const int beside =
                work.previous >= 0 && (work.next < 0 || any(2) == 0) ? work.previous : work.next;
            asked.append(beside >= 0 && any(4) > 0 ? beside : at);
            done(QStringLiteral("refresh after %1:").arg(work.slug), asked.last());
        }
        return refresh(asked);
    };
    // What a person or the player does to a work's episodes and downloads.
    const auto change_one = [&](int at) {
        const auto& slug = works[at].slug;
        const double number = 1 + any(works[at].episodes);
        const auto tasks = manager.tasks();
        switch (any(14)) {
        case 12:
            done(QStringLiteral("later"), at);
            return !repo.anime(slug).value() || !repo.anime(slug).value()->inLibrary ||
                   (any(2) == 0 ? service.saveForLater(**repo.anime(slug)) : service.follow(slug))
                       .has_value();
        case 13:
            done(QStringLiteral("audio"), at);
            return service
                .setAudio(slug, any(2) == 0 ? std::optional(api::Audio::Dub) : std::nullopt)
                .has_value();
        case 0:
            done(QStringLiteral("watched"), at);
            return service.markWatched(slug, number).has_value();
        case 1:
            done(QStringLiteral("unwatched"), at);
            return service.markUnwatched(slug, number).has_value();
        case 2:
            done(QStringLiteral("position"), at);
            return service.markWatching(slug, number, 1000 * any(1000)).has_value();
        case 3:
            done(QStringLiteral("watched through"), at);
            return service.markWatchedThrough(slug, number).has_value();
        case 4:
            done(QStringLiteral("all unwatched"), at);
            return any(3) > 0 || service.markAllUnwatched(slug).has_value();
        case 5:
        case 6: { // a download that ended
            done(QStringLiteral("file"), at);
            const auto path = root.filePath(QStringLiteral("%1-%2.mkv").arg(slug).arg(number));
            const auto stored = repo.setEpisodeFile(slug, number, path, 1'000'000 * (1 + any(9)));
            service.announce(slug);
            return stored.has_value();
        }
        case 7: {
            done(QStringLiteral("no file"), at);
            const auto cleared = repo.clearEpisodeFile(slug, number);
            service.announce(slug);
            return cleared.has_value();
        }
        case 8:
            done(QStringLiteral("queued"), at);
            return manager
                .enqueueMany(slug, {number}, works[at].title, downloads::TaskOrigin::Manual)
                .has_value();
        case 9:
            done(QStringLiteral("a task cancelled, not"), at);
            if (!tasks.isEmpty()) {
                const auto id = tasks.at(any(static_cast<int>(tasks.size()))).id;
                if (any(2) == 0) {
                    manager.removeAll({id});
                } else {
                    manager.cancel(id);
                }
            }
            return true;
        case 10:
            done(QStringLiteral("a task paused or forgotten, not"), at);
            if (!tasks.isEmpty()) {
                const auto& task = tasks.at(any(static_cast<int>(tasks.size())));
                if (task.state == downloads::TaskState::Cancelled) {
                    manager.removeAll({task.id});
                } else {
                    manager.pause(task.id);
                }
            }
            return true;
        default:
            done(QStringLiteral("seen"), at);
            return service.seen(slug).has_value();
        }
    };
    // In the library now; the list learns it a moment later.
    const auto kept = [&](int at) {
        const auto record = repo.anime(works[at].slug);
        return record && *record && (*record)->inLibrary;
    };
    // What moves works in the list, or the way it is looked at.
    const auto reshape = [&] {
        const int at = any(count);
        const auto& slug = works[at].slug;
        const auto groups = repo.franchises();
        switch (any(10)) {
        case 0:
            done(QStringLiteral("archive"), at);
            return !kept(at) || service.archive(slug, any(2) == 0).has_value();
        case 1:
            done(QStringLiteral("remove"), at);
            return service.remove(slug).has_value();
        case 2:
        case 3:
            done(QStringLiteral("favorite"), at); // it joins the library too
            return service.setFlag(slug, library::Flag::Favorite, true).has_value();
        case 4:
            done(QStringLiteral("notify"), at);
            return !kept(at) ||
                   service.setFlag(slug, library::Flag::Notify, any(2) == 0).has_value();
        case 5:
            done(QStringLiteral("franchise member"), at);
            return !groups || groups->isEmpty() || !kept(at) ||
                   list.setFranchiseMember(groups->at(any(static_cast<int>(groups->size()))).id,
                                           slug, any(2) == 0);
        case 6:
            done(QStringLiteral("page"), at);
            return open(at);
        case 7:
            done(QStringLiteral("franchise page, not"), at);
            franchise = groups && !groups->isEmpty()
                            ? groups->at(any(static_cast<int>(groups->size()))).id
                            : 0;
            list.openFranchise(franchise);
            return true;
        case 8:
            done(QStringLiteral("filter, not"), at);
            list.setFilter(static_cast<LibraryModel::Filter>(any(8)));
            return true;
        default:
            done(QStringLiteral("search, view, not"), at);
            list.setSearch(any(3) == 0 ? QStringLiteral("1") : QString());
            list.setGrouped(any(4) > 0);
            list.setArchivedOnly(any(5) == 0);
            return true;
        }
    };

    for (int round = 0; round < rounds; ++round) {
        log.clear();
        bool applied = true;
        if (round % 6 == 0) { // many changes to a few works, the open one among them
            const QList<int> few{shown, any(count), any(count)};
            for (int change = 0; change < 80; ++change) {
                applied &= change_one(few.at(any(3)));
            }
        } else if (round % 6 == 3) { // one alone: nothing else covers for what it does not say
            applied = change_one(any(2) == 0 ? shown : any(count));
        } else if (round % 12 == 1) {
            for (int change = 0; change < 6; ++change) {
                applied &= reshape();
            }
            for (int at = 0; !kept(shown) && at < count; ++at) {
                applied &= !kept(at) || open(at);
            }
        } else { // refreshes alone, for the same reason
            applied = refresh_chains();
        }
        QVERIFY2(applied, qPrintable(log.join(u'\n')));
        // The list waits 40 ms for more changes.
        QStringList different{QString()};
        QTest::qWait(45);
        for (int attempt = 0; attempt < 100 && !different.isEmpty(); ++attempt) {
            if (attempt > 0) {
                QTest::qWait(10);
            }
            list.expandAll();
            different = differences();
        }
        QVERIFY2(different.isEmpty(), qPrintable(QStringLiteral("round %1:\n%2\nafter:\n%3")
                                                     .arg(QString::number(round),
                                                          different.join(u'\n'), log.join(u'\n'))));
    }
    qInfo("%d changes, %d rounds", operations, rounds);
    manager.shutdown([] {});
}

QTEST_GUILESS_MAIN(IncrementalUpdatesTest)
#include "incremental_updates_test.moc"
