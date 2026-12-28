#ifndef ANIMEHUB_TESTS_FAKE_API_H
#define ANIMEHUB_TESTS_FAKE_API_H

#include "http_test_server.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QTimeZone>
#include <QUrlQuery>

#include <algorithm>
#include <functional>
#include <optional>

namespace animehub::testing {

// AnimeHub API as a library sees it: its works, their episodes and what changed in them, with a
// clock of its own that only moves when a test says so. It answers /anime/changes by the published
// contract (openapi.json and anime-changes.integration.spec.ts of animehub-api).
class FakeApi {
public:
    using Request = HttpTestServer::Request;
    using Response = HttpTestServer::Response;

    static constexpr qint64 kStep = 30LL * 60 * 1000;
    static constexpr qint64 kWindow = 30LL * 24 * 3600 * 1000;

    struct Work {
        QString status;
        int episodes = 0;
        QString synopsis;
        qint64 changedAt = 0;
        bool gone = false;
        QMap<int, qint64> publishedAt = {}; // of the episodes a change() brought
        QStringList sequels = {};
    };

    // What a refresh asked for: the detail of `slug`, and the asOf it named.
    struct Refresh {
        QString slug;
        QString asOf;
        QString episodesAsOf;
    };

    // 2026-12-24T14:48:59.000Z: between two half hours.
    qint64 now = 1'798'123'739'000;
    QMap<QString, Work> works;
    QStringList sinces;       // of each question, as it came
    QList<Refresh> refreshes; // of each detail, in order
    int homes = 0;
    // Answers instead of the above, when they return something.
    std::function<std::optional<Response>(const QString& since)> onChanges;
    std::function<std::optional<Response>(const QString& slug, bool episodes)> onWork;
    std::function<std::optional<Response>()> onHome;

    [[nodiscard]] bool listen() {
        const auto json = [](const QJsonObject& body, int status = 200) {
            return Response{.status = status,
                            .body = QJsonDocument(body).toJson(QJsonDocument::Compact),
                            .headers = {{"Content-Type", "application/json"}}};
        };
        server_.route("GET", "/api/v1/home", [this, json](const Request&) {
            ++homes;
            if (auto other = onHome ? onHome() : std::nullopt) {
                return *other;
            }
            const QJsonArray none;
            return json(
                {{QStringLiteral("data"), QJsonObject{{QStringLiteral("featured"), none},
                                                      {QStringLiteral("recentEpisodes"), none},
                                                      {QStringLiteral("recentAnime"), none}}}});
        });
        server_.route("GET", "/api/v1/anime/changes", [this, json](const Request& request) {
            const auto since = valueOf(request, "since");
            sinces.append(since);
            if (auto other = onChanges ? onChanges(since) : std::nullopt) {
                return *other;
            }
            const auto from = QDateTime::fromString(since, Qt::ISODateWithMs).toMSecsSinceEpoch();
            if (from > now) {
                return json({{QStringLiteral("title"), QStringLiteral("Bad Request")}}, 400);
            }
            return json(answer(since, now - from <= kWindow));
        });
        return server_.listen();
    }

    [[nodiscard]] QUrl url() const {
        return server_.url(QStringLiteral("/api/v1/"));
    }

    Work& add(const QString& slug, const QString& status, int episodes) {
        works.insert(slug, {.status = status, .episodes = episodes});
        const auto path = "/api/v1/anime/" + slug.toUtf8();
        server_.route("GET", path, [this, slug](const Request& request) {
            refreshes.append({.slug = slug,
                              .asOf = valueOf(request, "asOf"),
                              .episodesAsOf = early_.take(slug)});
            return work(slug, false, 1);
        });
        server_.route("GET", path + "/episodes", [this, slug](const Request& request) {
            const auto last =
                std::ranges::find(refreshes.rbegin(), refreshes.rend(), slug, &Refresh::slug);
            // Both are asked for at once: either may arrive first.
            (last != refreshes.rend() ? last->episodesAsOf : early_[slug]) =
                valueOf(request, "asOf");
            return work(slug, true, std::max(1, valueOf(request, "page").toInt()));
        });
        return works[slug];
    }

    // A change of the work, now: `episodes` more, or another synopsis.
    void change(const QString& slug, int episodes = 0) {
        auto& work = works[slug];
        ++now;
        for (int added = 0; added < episodes; ++added) {
            work.publishedAt.insert(++work.episodes, now);
        }
        if (episodes == 0) {
            work.synopsis = QStringLiteral("Written at %1").arg(now);
        }
        work.changedAt = ++now;
    }

    [[nodiscard]] QString until() const {
        return text(now / kStep * kStep);
    }
    [[nodiscard]] static QString text(qint64 ms) {
        return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC).toString(Qt::ISODateWithMs);
    }

    [[nodiscard]] int refreshed(const QString& slug) const {
        return static_cast<int>(std::ranges::count(refreshes, slug, &Refresh::slug));
    }
    [[nodiscard]] QStringList refreshedSlugs() const {
        QStringList slugs;
        for (const auto& refresh : refreshes) {
            slugs.append(refresh.slug);
        }
        return slugs;
    }
    [[nodiscard]] qsizetype requests() const {
        return server_.requests().size();
    }
    [[nodiscard]] HttpTestServer& server() {
        return server_;
    }

    [[nodiscard]] QJsonObject answer(const QString& since, bool complete) const {
        const auto from = QDateTime::fromString(since, Qt::ISODateWithMs).toMSecsSinceEpoch();
        QList<std::pair<qint64, QString>> changed;
        for (const auto& [slug, work] : works.asKeyValueRange()) {
            if (complete && work.changedAt > 0 && work.changedAt >= from) {
                changed.append({work.changedAt, slug});
            }
        }
        std::ranges::sort(changed);
        QJsonArray data;
        for (const auto& [at, slug] : std::as_const(changed)) {
            data.append(QJsonObject{{QStringLiteral("slug"), slug},
                                    {QStringLiteral("changedAt"), text(at)},
                                    {QStringLiteral("latestEpisodePublishedAt"), QJsonValue::Null},
                                    {QStringLiteral("status"), works.value(slug).status}});
        }
        return {{QStringLiteral("data"), data},
                {QStringLiteral("meta"), QJsonObject{{QStringLiteral("since"), since},
                                                     {QStringLiteral("until"), until()},
                                                     {QStringLiteral("complete"), complete}}}};
    }

private:
    [[nodiscard]] static QString valueOf(const Request& request, const char* name) {
        return QUrlQuery(QString::fromUtf8(request.query))
            .queryItemValue(QLatin1StringView(name), QUrl::FullyDecoded);
    }

    [[nodiscard]] Response work(const QString& slug, bool episodes, int page) const {
        if (auto other = onWork ? onWork(slug, episodes) : std::nullopt) {
            return *other;
        }
        const auto known = works.value(slug);
        if (known.gone) {
            return {.status = 404,
                    .body = "{\"title\":\"Not Found\",\"detail\":\"Anime not found.\"}"};
        }
        QJsonObject body;
        if (episodes) {
            QJsonArray items;
            for (int number = (page - 1) * 50 + 1; number <= std::min(known.episodes, page * 50);
                 ++number) {
                const auto published = known.publishedAt.constFind(number);
                items.append(QJsonObject{
                    {QStringLiteral("id"), slug + QString::number(number)},
                    {QStringLiteral("number"), number},
                    {QStringLiteral("publishedAt"), published != known.publishedAt.cend()
                                                        ? QJsonValue(text(*published))
                                                        : QJsonValue()}});
            }
            body = {{QStringLiteral("data"), items},
                    {QStringLiteral("meta"),
                     QJsonObject{{QStringLiteral("page"), page},
                                 {QStringLiteral("perPage"), 50},
                                 {QStringLiteral("totalPages"), (known.episodes + 49) / 50},
                                 {QStringLiteral("totalRecords"), known.episodes}}}};
        } else {
            QJsonArray relations;
            for (const auto& sequel : known.sequels) {
                relations.append(
                    QJsonObject{{QStringLiteral("kind"), QStringLiteral("SEQUEL")},
                                {QStringLiteral("position"), relations.size()},
                                {QStringLiteral("anime"),
                                 QJsonObject{{QStringLiteral("id"), sequel},
                                             {QStringLiteral("slug"), sequel},
                                             {QStringLiteral("title"), sequel},
                                             {QStringLiteral("status"), works.value(sequel).status},
                                             {QStringLiteral("mature"), false}}}});
            }
            body = {{QStringLiteral("data"),
                     QJsonObject{{QStringLiteral("id"), slug},
                                 {QStringLiteral("slug"), slug},
                                 {QStringLiteral("title"), slug},
                                 {QStringLiteral("synopsis"), known.synopsis},
                                 {QStringLiteral("status"), known.status},
                                 {QStringLiteral("mature"), false},
                                 {QStringLiteral("sourceUrl"),
                                  QStringLiteral("https://animeav1.com/media/") + slug},
                                 {QStringLiteral("genres"), QJsonArray{}},
                                 {QStringLiteral("relations"), relations},
                                 {QStringLiteral("incomingRelations"), QJsonArray{}}}}};
        }
        return {.body = QJsonDocument(body).toJson(QJsonDocument::Compact),
                .headers = {{"Content-Type", "application/json"}}};
    }

    QHash<QString, QString> early_; // the asOf of episodes that came before their work
    HttpTestServer server_;
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_FAKE_API_H
