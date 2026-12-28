#ifndef ANIMEHUB_TESTS_SIZED_VIDEOS_H
#define ANIMEHUB_TESTS_SIZED_VIDEOS_H

#include "download_test_support.h"

#include "downloads/held_sizes.h"

namespace animehub::testing {

// Where each episode is, and how much its server says it takes: MEGA, `megabytes`; Pixeldrain, 200
// MB; MP4Upload says nothing. An episode without a place is in no server.
struct SizedVideos {
    enum class Place { Mega, Pixeldrain, Mp4Upload, MegaGone };

    FakeDownloadFixture& f;
    QHash<QString, QHash<int, QList<Place>>> places;
    int megabytes = 300;
    int apiStatus = 200;
    int megaStatus = 200;
    QList<QJsonObject> asked; // what the API was asked for

    explicit SizedVideos(FakeDownloadFixture& fixture) : f(fixture) {}

    void put(const QString& slug, const QList<int>& numbers, const QList<Place>& where) {
        for (const auto number : numbers) {
            places[slug][number] = where;
        }
    }

    [[nodiscard]] static QString url(Place place, int number) {
        const auto handle = QStringLiteral("%1%2")
                                .arg(place == Place::MegaGone ? u"GONE" : u"FILE")
                                .arg(number, 4, 10, QLatin1Char('0'));
        switch (place) {
        case Place::Mega:
        case Place::MegaGone:
            return QStringLiteral("https://mega.nz/file/") + handle + u'#' +
                   megaVectors().value(u"linkKey").toString();
        case Place::Pixeldrain:
            return QStringLiteral("https://pixeldrain.com/u/test1234");
        case Place::Mp4Upload:
            return QStringLiteral("https://www.mp4upload.com/") + handle;
        }
        return {};
    }

    void serve() {
        for (const auto& slug : {kFrieren, kBebop, kDandadan}) {
            f.server->route("POST", "/api/v1/anime/" + slug.toLatin1() + "/downloads/resolve",
                            [this, slug](const HttpTestServer::Request& request) {
                                return HttpTestServer::Response{.status = apiStatus,
                                                                .body = answer(slug, request)};
                            });
        }
        f.server->route("POST", "/cs", [this](const HttpTestServer::Request& request) {
            const auto handle = QJsonDocument::fromJson(request.body)
                                    .array()
                                    .first()
                                    .toObject()
                                    .value(u"p")
                                    .toString();
            if (handle.startsWith(u"GONE")) {
                return HttpTestServer::Response{.body = "[-9]"};
            }
            const QJsonObject file{
                {QStringLiteral("s"), megabytes * 1'000'000LL},
                {QStringLiteral("at"), megaVectors().value(u"attributes")},
                {QStringLiteral("g"), f.server->url(QStringLiteral("/files/episode")).toString()}};
            return HttpTestServer::Response{.status = megaStatus,
                                            .body = QJsonDocument(QJsonArray{file}).toJson()};
        });
        f.server->json("/api/file/test1234/info", R"({"name":"a.mp4","size":200000000})");
    }

    [[nodiscard]] int requests(const QByteArray& path) const {
        return f.server->count(path);
    }

private:
    QByteArray answer(const QString& slug, const HttpTestServer::Request& request) {
        const auto body = QJsonDocument::fromJson(request.body).object();
        asked.append(body);
        QJsonArray episodes;
        for (const auto& value : body.value(u"episodeNumbers").toArray()) {
            QJsonArray links;
            for (const auto place : places.value(slug).value(value.toInt())) {
                links.append(QJsonObject{{QStringLiteral("provider"),
                                          place == Place::Pixeldrain  ? QStringLiteral("PIXELDRAIN")
                                          : place == Place::Mp4Upload ? QStringLiteral("MP4UPLOAD")
                                                                      : QStringLiteral("MEGA")},
                                         {QStringLiteral("url"), url(place, value.toInt())}});
            }
            episodes.append(QJsonObject{{QStringLiteral("episodeNumber"), value},
                                        {QStringLiteral("audio"), QStringLiteral("SUB")},
                                        {QStringLiteral("errorCode"), QJsonValue::Null},
                                        {QStringLiteral("links"), links}});
        }
        return QJsonDocument(
                   QJsonObject{{QStringLiteral("data"),
                                QJsonObject{{QStringLiteral("packageName"), titleOf(slug)},
                                            {QStringLiteral("episodes"), episodes}}}})
            .toJson();
    }
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_SIZED_VIDEOS_H
