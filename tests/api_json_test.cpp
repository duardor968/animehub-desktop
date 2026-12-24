#include "api/api_json.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace animehub::api;

namespace {

QByteArray fixture(const char* name) {
    QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/") + QLatin1StringView(name));
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("missing fixture %s", name);
    }
    return file.readAll();
}

template <class T> QString why(const json::Decoded<T>& decoded) {
    return decoded ? QString() : decoded.error();
}

// Re-serialises `body` after `edit` mutates its root object.
template <class F> QByteArray edited(const QByteArray& body, F&& edit) {
    auto root = QJsonDocument::fromJson(body).object();
    edit(root);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

} // namespace

class ApiJsonTest final : public QObject {
    Q_OBJECT

private slots:
    void decodesRealResponses() {
        const auto home = json::decodeHome(fixture("home.json"));
        QVERIFY2(home, qPrintable(why(home)));
        QVERIFY(!home->featured.isEmpty());
        QVERIFY(!home->recentEpisodes.isEmpty());
        QVERIFY(!home->recentAnime.isEmpty());

        const auto catalog = json::decodeCatalog(fixture("catalog.json"));
        QVERIFY2(catalog, qPrintable(why(catalog)));
        QCOMPARE(catalog->page, 1);
        QVERIFY(catalog->totalPages > 1);
        QVERIFY(!catalog->genres.isEmpty());
        QVERIFY(!catalog->years.isEmpty());

        const auto suggestions = json::decodeSuggestions(fixture("suggestions.json"));
        QVERIFY2(suggestions, qPrintable(why(suggestions)));

        const auto schedule = json::decodeSchedule(fixture("schedule.json"));
        QVERIFY2(schedule, qPrintable(why(schedule)));
        QVERIFY(!schedule->entries.isEmpty());
        QVERIFY(schedule->entries.first().basisPublishedAt.isValid());
        QVERIFY(!schedule->stale);
    }

    // Every status the API sends reads back as itself; PAUSED is emitted directly and UNKNOWN
    // stays unknown even when a startDate is in the past.
    void statusKeysRoundTrip() {
        for (const auto status : {AnimeStatus::Airing, AnimeStatus::Finished, AnimeStatus::Upcoming,
                                  AnimeStatus::Paused}) {
            QCOMPARE(statusFromKey(statusKey(status)), status);
        }
        QCOMPARE(statusKey(AnimeStatus::Paused), QStringLiteral("PAUSED"));
        QCOMPARE(statusFromKey(u"PAUSED"), AnimeStatus::Paused);
        QCOMPARE(statusFromKey(u"HIATUS"), AnimeStatus::Unknown);
    }

    void decodesPausedAndPreservesUnknownStatus() {
        const auto paused = json::decodeAnime(edited(fixture("anime.json"), [](QJsonObject& root) {
            auto data = root[u"data"].toObject();
            data[u"status"] = QStringLiteral("PAUSED");
            root[u"data"] = data;
        }));
        QVERIFY2(paused, qPrintable(why(paused)));
        QCOMPARE(paused->status, AnimeStatus::Paused);

        const auto unknown = json::decodeAnime(edited(fixture("anime.json"), [](QJsonObject& root) {
            auto data = root[u"data"].toObject();
            data[u"status"] = QStringLiteral("UNKNOWN");
            auto relations = data[u"relations"].toArray();
            if (!relations.isEmpty()) {
                auto first = relations[0].toObject();
                auto rel_anime = first[u"anime"].toObject();
                rel_anime[u"status"] = QStringLiteral("UNKNOWN");
                rel_anime[u"startDate"] = QStringLiteral("2020-04-01T00:00:00.000Z");
                first[u"anime"] = rel_anime;
                relations[0] = first;
                data[u"relations"] = relations;
            }
            root[u"data"] = data;
        }));
        QVERIFY2(unknown, qPrintable(why(unknown)));
        QVERIFY(unknown->startDate.isValid());
        QCOMPARE(unknown->status, AnimeStatus::Unknown);
        QVERIFY(!unknown->relations.isEmpty());
        QCOMPARE(unknown->relations.first().anime.status, AnimeStatus::Unknown);
    }

    void decodesScheduleMetaStale() {
        const auto stale_true =
            json::decodeSchedule(edited(fixture("schedule.json"), [](QJsonObject& root) {
                auto meta = root[u"meta"].toObject();
                meta[u"stale"] = true;
                root[u"meta"] = meta;
            }));
        QVERIFY2(stale_true, qPrintable(why(stale_true)));
        QVERIFY(stale_true->stale);

        const auto stale_false =
            json::decodeSchedule(edited(fixture("schedule.json"), [](QJsonObject& root) {
                auto meta = root[u"meta"].toObject();
                meta[u"stale"] = false;
                root[u"meta"] = meta;
            }));
        QVERIFY2(stale_false, qPrintable(why(stale_false)));
        QVERIFY(!stale_false->stale);

        const auto no_stale_field =
            json::decodeSchedule(edited(fixture("schedule.json"), [](QJsonObject& root) {
                auto meta = root[u"meta"].toObject();
                meta.remove(u"stale");
                root[u"meta"] = meta;
            }));
        QVERIFY2(no_stale_field, qPrintable(why(no_stale_field)));
        QVERIFY(!no_stale_field->stale);

        const auto no_meta = json::decodeSchedule(
            edited(fixture("schedule.json"), [](QJsonObject& root) { root.remove(u"meta"); }));
        QVERIFY2(no_meta, qPrintable(why(no_meta)));
        QVERIFY(!no_meta->stale);

        const auto bad_stale =
            json::decodeSchedule(edited(fixture("schedule.json"), [](QJsonObject& root) {
                auto meta = root[u"meta"].toObject();
                meta[u"stale"] = QStringLiteral("yes");
                root[u"meta"] = meta;
            }));
        QVERIFY(!bad_stale);
        QCOMPARE(bad_stale.error(), QStringLiteral("meta.stale: expected boolean"));

        const auto bad_meta = json::decodeSchedule(
            edited(fixture("schedule.json"), [](QJsonObject& root) { root[u"meta"] = 7; }));
        QVERIFY(!bad_meta);
        QCOMPARE(bad_meta.error(), QStringLiteral("meta: expected object"));
    }

    void decodesAnimeDetail() {
        const auto anime = json::decodeAnime(fixture("anime.json"));
        QVERIFY2(anime, qPrintable(why(anime)));
        QCOMPARE(anime->slug, QStringLiteral("sousou-no-frieren"));
        QCOMPARE(anime->status, AnimeStatus::Finished);
        QCOMPARE(anime->episodeCount, 28);
        QCOMPARE(anime->startDate, QDate(2023, 9, 29));
        QCOMPARE(anime->genres.size(), 4);
        QVERIFY(anime->category.has_value());
        QCOMPARE(anime->backdropCandidates.size(), 3);
        QVERIFY(anime->backdropFor(1000).toString().contains(u"-1280.webp"));
        QVERIFY(anime->backdropFor(5000).toString().contains(u"-1900.webp"));
        QVERIFY(!anime->relations.isEmpty());
        QCOMPARE(anime->relations.first().kind, RelationKind::Sequel);
    }

    void decodesIncomingRelationsWithoutInvertingKinds() {
        const auto body = edited(fixture("anime.json"), [](QJsonObject& root) {
            auto data = root[u"data"].toObject();
            auto incoming = data[u"relations"].toArray();
            auto relation = incoming.first().toObject();
            relation[u"kind"] = QStringLiteral("PREQUEL");
            incoming[0] = relation;
            data[u"incomingRelations"] = incoming;
            root[u"data"] = data;
        });
        const auto decoded = json::decodeAnime(body);
        QVERIFY2(decoded, qPrintable(why(decoded)));
        QVERIFY(!decoded->incomingRelations.isEmpty());
        QCOMPARE(decoded->incomingRelations.first().kind, RelationKind::Prequel);
        QCOMPARE(decoded->relations.first().kind, RelationKind::Sequel);
        const auto invalid = edited(body, [](QJsonObject& root) {
            auto data = root[u"data"].toObject();
            data[u"incomingRelations"] = 7;
            root[u"data"] = data;
        });
        QVERIFY(!json::decodeAnime(invalid));
    }
    void decodesEpisodePage() {
        const auto page = json::decodeEpisodes(fixture("episodes.json"));
        QVERIFY2(page, qPrintable(why(page)));
        QCOMPARE(page->page, 2);
        QCOMPARE(page->perPage, 50);
        QCOMPARE(page->items.size(), 50);
        QCOMPARE(page->items.first().number, 51.0);
        QCOMPARE(page->lastNumber, 1180.0);
    }

    void reportsThePathOfAContractViolation() {
        const auto missing = edited(fixture("anime.json"), [](QJsonObject& root) {
            auto data = root[u"data"].toObject();
            data.remove(u"title");
            root[u"data"] = data;
        });
        const auto anime = json::decodeAnime(missing);
        QVERIFY(!anime);
        QCOMPARE(anime.error(), QStringLiteral("data.title: missing"));

        const auto wrong_type = edited(fixture("episodes.json"), [](QJsonObject& root) {
            auto meta = root[u"meta"].toObject();
            meta[u"page"] = QStringLiteral("2");
            root[u"meta"] = meta;
        });
        const auto page = json::decodeEpisodes(wrong_type);
        QVERIFY(!page);
        QCOMPARE(page.error(), QStringLiteral("meta.page: expected number"));

        QVERIFY(!json::decodeHome("not json"));
        QVERIFY(!json::decodeHome("[]"));
    }

    void rejectsUnsafeSlugsAndUrls() {
        const auto traversal = edited(fixture("anime.json"), [](QJsonObject& root) {
            auto data = root[u"data"].toObject();
            data[u"slug"] = QStringLiteral("../etc");
            root[u"data"] = data;
        });
        QVERIFY(!json::decodeAnime(traversal));

        const auto script_url = edited(fixture("anime.json"), [](QJsonObject& root) {
            auto data = root[u"data"].toObject();
            data[u"posterUrl"] = QStringLiteral("javascript:alert(1)");
            root[u"data"] = data;
        });
        QVERIFY(!json::decodeAnime(script_url));

        QVERIFY(json::isSafeSlug(u"Castlevania"));
        QVERIFY(json::isSafeSlug(u"re-zero-kara-hajimeru-isekai-seikatsu-3rd-season"));
        QVERIFY(!json::isSafeSlug(u".."));
        QVERIFY(!json::isSafeSlug(u"a/b"));
        QVERIFY(!json::isSafeSlug(u""));
    }

    void skipsProvidersThisClientDoesNotKnow() {
        const auto resolution = json::decodeResolution(fixture("resolution.json"));
        QVERIFY2(resolution, qPrintable(why(resolution)));
        QCOMPARE(resolution->episodes.size(), 2);
        QCOMPARE(resolution->episodes[0].links.size(), 1);
        QCOMPARE(resolution->episodes[0].links[0].provider, Provider::Mega);
        QCOMPARE(resolution->episodes[1].episodeNumber, 2.5);
        QCOMPARE(resolution->episodes[1].audio, Audio::Dub);
        QCOMPARE(resolution->episodes[1].errorCode, QStringLiteral("NO_LINKS"));
    }

    void decodesProblemDetails() {
        const auto problem = json::decodeProblem(fixture("notfound.json"));
        QVERIFY(problem);
        QCOMPARE(problem->detail, QStringLiteral("Anime not found."));
        QVERIFY(!json::decodeProblem("{\"data\":1}"));
    }

    // The answers of production of 2026-12-24, and one with works as the contract gives them.
    void decodesChanges() {
        const auto quiet =
            json::decodeChanges(R"({"data":[],"meta":{"since":"2026-12-24T10:30:00.000Z",)"
                                R"("until":"2026-12-24T14:30:00.000Z","complete":true}})");
        QVERIFY2(quiet, qPrintable(why(quiet)));
        QVERIFY(quiet->items.isEmpty());
        QVERIFY(quiet->complete);
        QCOMPARE(quiet->until.text, QStringLiteral("2026-12-24T14:30:00.000Z"));
        QCOMPARE(quiet->until.ms, 1'798'122'600'000);

        const auto partial =
            json::decodeChanges(R"({"data":[],"meta":{"since":"2026-12-23T14:48:58.000Z",)"
                                R"("until":"2026-12-24T14:30:00.000Z","complete":false}})");
        QVERIFY2(partial, qPrintable(why(partial)));
        QVERIFY(!partial->complete);

        const auto some = json::decodeChanges(
            R"({"data":[{"slug":"one-piece","changedAt":"2026-12-24T14:31:07.482Z",)"
            R"("latestEpisodePublishedAt":null,"status":"AIRING"}],)"
            R"("meta":{"since":"2026-12-24T14:00:00.000Z",)"
            R"("until":"2026-12-24T14:30:00.000Z","complete":true}})");
        QVERIFY2(some, qPrintable(why(some)));
        QCOMPARE(some->items.size(), 1);
        QCOMPARE(some->items[0].slug, QStringLiteral("one-piece"));
        QCOMPARE(some->items[0].changedAt.text, QStringLiteral("2026-12-24T14:31:07.482Z"));
        QCOMPARE(some->items[0].changedAt.ms, 1'798'122'667'482);
    }

    // What is missing or cannot be read is never taken for "nothing changed".
    void refusesChangesItCannotTrust_data() {
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("no complete")
            << QByteArray(R"({"data":[],"meta":{"until":"2026-12-24T14:30:00.000Z"}})");
        QTest::newRow("no until") << QByteArray(R"({"data":[],"meta":{"complete":true}})");
        QTest::newRow("until without its zone")
            << QByteArray(R"({"data":[],"meta":{"until":"2026-12-24T14:30:00","complete":true}})");
        QTest::newRow("no list") << QByteArray(
            R"({"meta":{"until":"2026-12-24T14:30:00.000Z","complete":true}})");
        QTest::newRow("a work without its time") << QByteArray(
            R"({"data":[{"slug":"a"}],"meta":{"until":"2026-12-24T14:30:00.000Z","complete":true}})");
        QTest::newRow("cut") << QByteArray("{\"data\":[{\"slug\":\"a\",\"chan");
        QTest::newRow("a page of a network") << QByteArray("<html>Sign in</html>");
    }

    void refusesChangesItCannotTrust() {
        QFETCH(QByteArray, body);
        QVERIFY(!json::decodeChanges(body));
    }

    void encodesResolveRequests() {
        const auto body =
            json::encodeResolveRequest({.episodeNumbers = {1, 2.5},
                                        .audio = Audio::Sub,
                                        .providers = {Provider::Mega, Provider::Pixeldrain}});
        const auto object = QJsonDocument::fromJson(body).object();
        QCOMPARE(object[u"audio"].toString(), QStringLiteral("SUB"));
        QCOMPARE(object[u"episodeNumbers"].toArray().at(1).toDouble(), 2.5);
        QCOMPARE(object[u"providers"].toArray().at(1).toString(), QStringLiteral("PIXELDRAIN"));
        QVERIFY(!object.contains(u"refresh"));
    }

    void parsesSrcSet() {
        const auto candidates =
            json::parseSrcSet(u"https://a.test/640.webp 640w, https://a.test/1280.webp 1280w,"
                              u" bad, http://insecure.test/x.webp 99w");
        QCOMPARE(candidates.size(), 2);
        QCOMPARE(candidates[1].width, 1280);
    }
};

QTEST_GUILESS_MAIN(ApiJsonTest)
#include "api_json_test.moc"
