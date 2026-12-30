#include "app/search_view.h"

#include "http_test_server.h"
#include "library_test_support.h"

#include <QAbstractItemModelTester>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPersistentModelIndex>
#include <QSignalSpy>
#include <QTest>
#include <QUrlQuery>

using namespace animehub;
using app::SearchView;
using testing::HttpTestServer;
using testing::LibraryFixture;

namespace {

constexpr auto kSuggestions = "/api/v1/catalog/suggestions";

QByteArray works(const QStringList& titles) {
    QFile file(QStringLiteral(ANIMEHUB_FIXTURES_DIR "/api/suggestions.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("missing fixture suggestions.json");
    }
    auto root = QJsonDocument::fromJson(file.readAll()).object();
    const auto shape = root.value(u"data").toArray().first().toObject();
    QJsonArray data;
    for (const auto& title : titles) {
        auto anime = shape;
        anime.insert(QStringLiteral("title"), title);
        anime.insert(QStringLiteral("slug"), title.toLower().replace(u' ', u'-'));
        data.append(anime);
    }
    root.insert(QStringLiteral("data"), data);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

struct Palette {
    HttpTestServer server;
    QHash<QString, QStringList> answers; // by what is asked
    QStringList asked;
    int delayMs = 0;
    int status = 200;
    std::unique_ptr<LibraryFixture> fixture;
    std::unique_ptr<app::LibraryModel> model;
    std::unique_ptr<SearchView> search;
    QString queueAction = QStringLiteral("Pausar cola");
    bool anilist = true;
    QVariantList genres; // of the catalog

    Palette() {
        if (!server.listen()) {
            qFatal("no server");
        }
        server.route("GET", kSuggestions, [this](const HttpTestServer::Request& request) {
            const auto text = QUrlQuery(QString::fromUtf8(request.query))
                                  .queryItemValue(QStringLiteral("q"), QUrl::FullyDecoded);
            asked.append(text);
            HttpTestServer::Response response{.status = status,
                                              .body = status == 200 ? works(answers.value(text))
                                                                    : QByteArray("{}"),
                                              .headers = {{"Content-Type", "application/json"}},
                                              .delayMs = delayMs};
            if (status == 429) {
                response.headers.emplace_back("Retry-After", "1");
            }
            return response;
        });
        fixture = std::make_unique<LibraryFixture>(server.url(QStringLiteral("/api/v1/")));
    }
    void show() {
        model = std::make_unique<app::LibraryModel>(*fixture->service, *fixture->manager,
                                                    *fixture->api);
        search = std::make_unique<SearchView>(
            *fixture->api, *model, [this] { return queueAction; }, [this] { return anilist; },
            [this] { return genres; });
        new QAbstractItemModelTester(
            search.get(), QAbstractItemModelTester::FailureReportingMode::Fatal, search.get());
        search->open();
    }
    [[nodiscard]] QString at(int row, int role = SearchView::TitleRole) const {
        return search->data(search->index(row), role).toString();
    }
    // "Section: title" of every row.
    [[nodiscard]] QStringList rows() const {
        QStringList rows;
        for (int row = 0; row < search->rowCount(); ++row) {
            rows.append(at(row, SearchView::SectionRole) + QStringLiteral(": ") + at(row));
        }
        return rows;
    }
    [[nodiscard]] QStringList titles(const QString& section) const {
        QStringList titles;
        for (int row = 0; row < search->rowCount(); ++row) {
            if (at(row, SearchView::SectionRole) == section) {
                titles.append(at(row));
            }
        }
        return titles;
    }
};

const auto kLibrary = QStringLiteral("Biblioteca");
const auto kCatalog = QStringLiteral("Catálogo");
const auto kPages = QStringLiteral("Páginas");
const auto kFilters = QStringLiteral("Filtros");
const auto kActions = QStringLiteral("Acciones");
const auto kBest = QStringLiteral("Mejor resultado");

} // namespace

class SearchViewTest : public QObject {
    Q_OBJECT
private slots:
    void findsByAnyOfItsNames_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("title");
        const auto frieren = QStringLiteral("Sousou no Frieren");
        const auto zero = QStringLiteral("Re:Zero kara Hajimeru Isekai Seikatsu");
        const auto souma = QStringLiteral("Shokugeki no Sōma");
        const auto titan = QStringLiteral("Shingeki no Kyojin");
        QTest::newRow("a word of it") << QStringLiteral("frieren") << frieren;
        QTest::newRow("being typed") << QStringLiteral("fri") << frieren;
        QTest::newRow("words in any order") << QStringLiteral("frieren sousou") << frieren;
        QTest::newRow("the other title") << QStringLiteral("beyond journey") << frieren;
        QTest::newRow("no colon") << QStringLiteral("rezero") << zero;
        QTest::newRow("a space for the colon") << QStringLiteral("re zero") << zero;
        QTest::newRow("no accent") << QStringLiteral("soma") << souma;
        QTest::newRow("an accent it lacks") << QStringLiteral("fríeren") << frieren;
        QTest::newRow("capitals") << QStringLiteral("SHINGEKI") << titan;
        QTest::newRow("letters swapped") << QStringLiteral("freiren") << frieren;
        QTest::newRow("a letter missing") << QStringLiteral("shingki") << titan;
        QTest::newRow("a letter more") << QStringLiteral("kyojjin") << titan;
        QTest::newRow("the end of a name without spaces") << QStringLiteral("巨人") << titan;
        QTest::newRow("parts of it") << QStringLiteral("進撃 巨人") << titan;
        QTest::newRow("two typos in a long word") << QStringLiteral("shokugegy") << souma;
    }
    void findsByAnyOfItsNames() {
        QFETCH(QString, text);
        QFETCH(QString, title);
        Palette palette;
        auto& fixture = *palette.fixture;
        const auto done = api::AnimeStatus::Finished;
        QVERIFY(fixture.add(QStringLiteral("frieren"), QStringLiteral("Sousou no Frieren"), 1, 0,
                            done, QStringLiteral("Frieren: Beyond Journey's End")));
        QVERIFY(fixture.add(QStringLiteral("zero"),
                            QStringLiteral("Re:Zero kara Hajimeru Isekai Seikatsu")));
        QVERIFY(fixture.add(QStringLiteral("soma"), QStringLiteral("Shokugeki no Sōma")));
        QVERIFY(fixture.add(QStringLiteral("titan"), QStringLiteral("Shingeki no Kyojin"), 1, 0,
                            done, QStringLiteral("進撃の巨人")));
        QVERIFY(fixture.add(QStringLiteral("bebop"), QStringLiteral("Cowboy Bebop")));
        palette.show();
        palette.search->setQuery(text);
        QCOMPARE(palette.at(0), title);
        QCOMPARE(palette.at(0, SearchView::KindRole), QStringLiteral("work"));
    }

    void shortWordsAskForThemselves() {
        Palette palette;
        QVERIFY(palette.fixture->add(QStringLiteral("k-on"), QStringLiteral("K-On!")));
        QVERIFY(palette.fixture->add(QStringLiteral("bleach"), QStringLiteral("Bleach")));
        palette.show();
        palette.search->setQuery(QStringLiteral("kon"));
        QCOMPARE(palette.titles(kBest), QStringList{QStringLiteral("K-On!")});
        palette.search->setQuery(QStringLiteral("xon")); // three letters forgive nothing
        QCOMPARE(palette.titles(kLibrary), QStringList{});
    }

    // The exact title, the library, the catalog and the actions, one after another; what is in
    // the library is not repeated from the catalog.
    void ordersByWhereItIs() {
        Palette palette;
        QVERIFY(palette.fixture->add(QStringLiteral("colas-2"), QStringLiteral("Cola 2")));
        QVERIFY(palette.fixture->add(QStringLiteral("cola"), QStringLiteral("Cola")));
        palette.answers.insert(QStringLiteral("cola"),
                               {QStringLiteral("Cola"), QStringLiteral("Cola Wars")});
        palette.show();
        palette.search->setQuery(QStringLiteral("cola"));
        QVERIFY(palette.search->searching());
        QTRY_VERIFY(!palette.search->searching());
        QCOMPARE(
            palette.rows(),
            (QStringList{kBest + QStringLiteral(": Cola"), kLibrary + QStringLiteral(": Cola 2"),
                         kCatalog + QStringLiteral(": Cola Wars"),
                         kActions + QStringLiteral(": Pausar cola"),
                         kActions + QStringLiteral(": Buscar «cola» en el catálogo"),
                         kPages + QStringLiteral(": Descargas")}));
        QCOMPARE(palette.search->current(), 0);
    }

    // The queue's row says what its button says now, and is found by any of its names.
    void namesTheQueueAsItsButton() {
        Palette palette;
        palette.show();
        for (const auto& name : {"Pausar cola", "Reanudar cola", "Iniciar ahora"}) {
            palette.queueAction = QString::fromLatin1(name);
            for (const auto& asked : {"pausar", "reanudar", "iniciar", "cola"}) {
                palette.search->setQuery(QString::fromLatin1(asked));
                QVERIFY2(palette.titles(kActions).contains(palette.queueAction), asked);
            }
        }
    }

    // Where what is left for later is, and where it is chosen.
    void findsWhatIsLeftForLater() {
        Palette palette;
        palette.show();
        for (const auto& asked : {"más tarde", "mas tarde", "para más tarde"}) {
            palette.search->setQuery(QString::fromUtf8(asked));
            QVERIFY2(palette.titles(kPages).contains(QStringLiteral("Ajustes de descargas")),
                     asked);
        }
        palette.search->setQuery(QStringLiteral("más tarde"));
        QVERIFY(palette.titles(kPages).contains(QStringLiteral("Descargas")));
    }

    // The queue may start or stop while the list is open: the row says it, and what is chosen
    // carries the name it had.
    void theQueueRowFollowsTheQueue() {
        Palette palette;
        palette.show();
        auto& search = *palette.search;
        search.nameQueue(); // no row of it
        search.setQuery(QStringLiteral("cola"));
        QCOMPARE(palette.at(0), QStringLiteral("Pausar cola"));
        palette.queueAction = QStringLiteral("Reanudar cola");
        QSignalSpy changed(&search, &SearchView::dataChanged);
        search.nameQueue();
        search.nameQueue();
        QCOMPARE(changed.size(), 1);
        QCOMPARE(palette.at(0), QStringLiteral("Reanudar cola"));
        QSignalSpy action(&search, &SearchView::actionRequested);
        // What hears it changes the queue, and with it the row.
        connect(&search, &SearchView::actionRequested, this, [&] {
            palette.queueAction = QStringLiteral("Pausar cola");
            search.nameQueue();
        });
        search.activate(0);
        QCOMPARE(action.takeFirst(),
                 (QVariantList{QStringLiteral("queue.toggle"), QStringLiteral("Reanudar cola")}));
    }

    // Signs are not the name of any page or action.
    void signsAskForNothing() {
        Palette palette;
        QVERIFY(palette.fixture->add(QStringLiteral("k-on"), QStringLiteral("K-On!")));
        palette.show();
        auto& search = *palette.search;
        for (const auto& signs : {"!", "¿", "·"}) {
            search.setQuery(QString::fromUtf8(signs));
            QCOMPARE(search.rowCount(), 0);
        }
        palette.status = 503;
        search.setQuery(QStringLiteral("!!! ..."));
        QTRY_VERIFY(!search.searching());
        QCOMPARE(palette.rows(), QStringList{});
        QCOMPARE(search.emptyText(), QStringLiteral("No hay resultados de «!!! ...»"));
    }

    // One request once typing stops, none for a text already answered, and the one that is no
    // longer wanted is cancelled.
    void asksTheCatalogOnce() {
        Palette palette;
        palette.answers.insert(QStringLiteral("dan"), {QStringLiteral("Dandadan")});
        palette.answers.insert(QStringLiteral("dand"), {QStringLiteral("Dandadan")});
        palette.show();
        for (const auto& text : {"d", "da", "dan"}) {
            palette.search->setQuery(QString::fromLatin1(text));
        }
        QTRY_VERIFY(!palette.search->searching());
        QCOMPARE(palette.asked, QStringList{QStringLiteral("dan")});
        QCOMPARE(palette.titles(kCatalog), QStringList{QStringLiteral("Dandadan")});
        palette.search->setQuery(QStringLiteral("dan ")); // the same
        QVERIFY(!palette.search->searching());
        palette.delayMs = 400;
        palette.search->setQuery(QStringLiteral("dand"));
        // Shown meanwhile: it still has the name.
        QCOMPARE(palette.titles(kCatalog), QStringList{QStringLiteral("Dandadan")});
        QTRY_COMPARE(palette.asked.size(), 2);
        palette.search->setQuery(QStringLiteral("DAN")); // answered before
        QVERIFY(!palette.search->searching());
        QCOMPARE(palette.titles(kCatalog), QStringList{QStringLiteral("Dandadan")});
        QTest::qWait(700); // past the delay and the answer that nobody waits for
        QCOMPARE(palette.asked.size(), 2);
        QCOMPARE(palette.at(palette.search->rowCount() - 1),
                 QStringLiteral("Buscar «DAN» en el catálogo"));
    }

    // The row the user is on is the same one, in the same place, when the catalog answers.
    void nothingMovesUnderTheCursor() {
        Palette palette;
        for (const auto& title : {"Naruto Shippuuden", "Naruto Movie", "Naruto Special"}) {
            const auto name = QString::fromLatin1(title);
            QVERIFY(palette.fixture->add(name.toLower().replace(u' ', u'-'), name));
        }
        palette.answers.insert(QStringLiteral("naruto"),
                               {QStringLiteral("Naruto"), QStringLiteral("Naruto SD")});
        palette.show();
        auto& search = *palette.search;
        search.setQuery(QStringLiteral("naruto"));
        search.moveCurrent(1);
        const auto before = palette.rows();
        const auto held = palette.at(1);
        const QPersistentModelIndex row(search.index(1));
        QTRY_VERIFY(!search.searching());
        QCOMPARE(search.current(), 1);
        QCOMPARE(palette.at(1), held);
        QCOMPARE(row.row(), 1); // the view's own row, not another with its text
        QCOMPARE(palette.rows().first(3), before.first(3));
        QCOMPARE(palette.titles(kCatalog),
                 (QStringList{QStringLiteral("Naruto"), QStringLiteral("Naruto SD")}));

        // Not touched, the one called just so goes first; Intro still opens what it would have.
        search.open();
        search.setQuery(QStringLiteral("naruto"));
        QCOMPARE(palette.at(0), QStringLiteral("Naruto")); // answered: there from the start
        QCOMPARE(search.current(), 0);
    }

    // As a list does: it moves its own current row by what comes above it, and is told the one of
    // the search only when that changes. After each change, letter by letter, both are the same.
    void whatIsHighlightedIsWhatOpens() {
        Palette palette;
        for (const auto& title : {"Zutto Machi", "Hoshi no Zukan", "Azure Zut", "Hibari Station"}) {
            const auto name = QString::fromLatin1(title);
            QVERIFY(palette.fixture->add(name.toLower().replace(u' ', u'-'), name, 2, 1));
        }
        const auto asked = QStringLiteral("zutto tonari");
        for (qsizetype letters = 2; letters <= asked.size(); ++letters) {
            palette.answers.insert(asked.first(letters).trimmed(),
                                   {QStringLiteral("Zutto Tonari"), QStringLiteral("Zut"),
                                    QStringLiteral("Zutto %1").arg(letters)});
        }
        palette.show();
        auto& search = *palette.search;
        int seen = search.current();
        int changes = 0;
        bool whole = true;
        const auto shift = [&](int first, int count) {
            if (seen >= first) {
                seen += count;
            }
        };
        connect(&search, &SearchView::rowsAboutToChange, this, [&] { whole = false; });
        connect(&search, &SearchView::rowsInserted, this,
                [&](const QModelIndex&, int first, int last) { shift(first, last - first + 1); });
        connect(&search, &SearchView::rowsRemoved, this,
                [&](const QModelIndex&, int first, int last) { shift(first, first - last - 1); });
        connect(&search, &SearchView::currentChanged, this, [&] {
            if (whole) {
                seen = search.current();
            }
        });
        bool fresh = false; // the last change was for another text
        connect(&search, &SearchView::rowsChanged, this, [&](bool anew) {
            whole = true;
            fresh = anew;
            ++changes;
            seen = search.current();
        });
        for (const int wait : {0, 350}) { // faster than the catalog, and slower
            search.open();
            for (qsizetype letters = 1; letters <= asked.size(); ++letters) {
                changes = 0;
                search.setQuery(asked.first(letters));
                QVERIFY(whole);
                QCOMPARE(changes, asked[letters - 1] == u' ' ? 0 : 1);
                QVERIFY(changes == 0 || fresh);
                QCOMPARE(seen, search.current());
                QTest::qWait(wait);
                QCOMPARE(seen, search.current());
            }
            QTRY_VERIFY(!search.searching());
            QCOMPARE(fresh, wait > 0); // the second time it was answered before
            QCOMPARE(seen, search.current());
            QCOMPARE(palette.at(seen), QStringLiteral("Zutto Tonari"));
        }
    }

    // Under the pointer too, wherever the current row is: a click opens what was seen there.
    void nothingMovesUnderThePointer() {
        Palette palette;
        for (const auto& title : {"Naruto Shippuuden", "Naruto Movie", "Naruto Special"}) {
            const auto name = QString::fromLatin1(title);
            QVERIFY(palette.fixture->add(name.toLower().replace(u' ', u'-'), name));
        }
        palette.answers.insert(QStringLiteral("naruto"),
                               {QStringLiteral("Naruto"), QStringLiteral("Naruto SD")});
        palette.show();
        auto& search = *palette.search;
        search.setQuery(QStringLiteral("naruto"));
        search.touch(3); // "search the catalog", the last one
        const auto before = palette.rows();
        QCOMPARE(before.size(), 4);
        QTRY_VERIFY(!search.searching());
        QCOMPARE(palette.rows().first(4), before);
        QCOMPARE(search.current(), 0);
        QCOMPARE(palette.titles(kCatalog),
                 (QStringList{QStringLiteral("Naruto"), QStringLiteral("Naruto SD")}));
        // Out of the list, the one called just so goes first again.
        search.open();
        search.setQuery(QStringLiteral("naruto s"));
        search.touch(1);
        search.touch(-1);
        palette.answers.insert(QStringLiteral("naruto s"), {QStringLiteral("Naruto S")});
        QTRY_VERIFY(!search.searching());
        QCOMPARE(palette.at(0), QStringLiteral("Naruto S"));
    }

    // A row that stays as the text begins says it is in another section now.
    void aRowSaysItsNewSection() {
        Palette palette;
        QVERIFY(
            palette.fixture->add(QStringLiteral("bebop"), QStringLiteral("Cowboy Bebop"), 2, 1));
        palette.show();
        auto& search = *palette.search;
        QCOMPARE(palette.at(0, SearchView::SectionRole), QStringLiteral("Recientes"));
        QSignalSpy changed(&search, &SearchView::dataChanged);
        search.setQuery(QStringLiteral("c"));
        QCOMPARE(palette.at(0), QStringLiteral("Cowboy Bebop"));
        QCOMPARE(palette.at(0, SearchView::SectionRole), kLibrary);
        QVERIFY(!changed.isEmpty());
        QVERIFY(changed.first().at(2).value<QList<int>>().contains(SearchView::SectionRole));
    }

    void anExactTitleFoundLateGoesFirst() {
        Palette palette;
        QVERIFY(palette.fixture->add(QStringLiteral("shippuuden"),
                                     QStringLiteral("Naruto Shippuuden")));
        palette.answers.insert(QStringLiteral("naruto"), {QStringLiteral("Naruto")});
        palette.show();
        auto& search = *palette.search;
        search.setQuery(QStringLiteral("naruto"));
        QCOMPARE(palette.at(search.current()), QStringLiteral("Naruto Shippuuden"));
        QTRY_VERIFY(!search.searching());
        QCOMPARE(palette.at(0), QStringLiteral("Naruto"));
        QCOMPARE(palette.at(search.current()), QStringLiteral("Naruto Shippuuden"));
    }

    // On an action, the catalog goes below; on "search the catalog", its answer takes its place.
    void theCatalogGoesBelowAnActionInHand() {
        Palette palette;
        palette.answers.insert(QStringLiteral("horario"), {QStringLiteral("Horario Zero")});
        palette.answers.insert(QStringLiteral("zzgundam"), {QStringLiteral("Gundam ZZ")});
        palette.show();
        auto& search = *palette.search;
        search.setQuery(QStringLiteral("horario"));
        QCOMPARE(palette.at(0), QStringLiteral("Horario"));
        QTRY_VERIFY(!search.searching());
        QCOMPARE(palette.at(0), QStringLiteral("Horario"));
        QCOMPARE(search.current(), 0);
        QCOMPARE(palette.titles(kCatalog), QStringList{QStringLiteral("Horario Zero")});
        search.setQuery(QStringLiteral("zzgundam"));
        QCOMPARE(palette.at(0), QStringLiteral("Buscar «zzgundam» en el catálogo"));
        QTRY_VERIFY(!search.searching());
        QCOMPARE(palette.at(search.current()), QStringLiteral("Gundam ZZ"));
    }

    void saysWhenTheCatalogCannotAnswer() {
        Palette palette;
        QVERIFY(palette.fixture->add(QStringLiteral("bebop"), QStringLiteral("Cowboy Bebop")));
        palette.status = 503;
        palette.show();
        auto& search = *palette.search;
        search.setQuery(QStringLiteral("cowboy"));
        QTRY_VERIFY(!search.searching());
        QCOMPARE(search.problem(),
                 QStringLiteral("El catálogo no responde: solo se busca en tu biblioteca."));
        QCOMPARE(palette.at(0), QStringLiteral("Cowboy Bebop"));
        QVERIFY(palette.titles(kActions).isEmpty()); // no "search the catalog" to a closed door
        palette.status = 200;
        search.setQuery(QStringLiteral("cowboy b"));
        QTRY_VERIFY(!search.searching());
        QCOMPARE(search.problem(), QString());
        search.setQuery(QStringLiteral("qwxyz"));
        QCOMPARE(search.emptyText(), QString()); // it may still be in the catalog
        QTRY_VERIFY(!search.searching());
        QCOMPARE(search.rowCount(), 0);
        QCOMPARE(search.current(), -1);
        QCOMPARE(search.emptyText(), QStringLiteral("No hay resultados de «qwxyz»"));
        search.activate(search.current());

        // Asked again from there, it says the same until the answer, and then what it brings.
        search.retry();
        QVERIFY(!search.searching()); // nothing went wrong
        palette.status = 503;
        search.setQuery(QStringLiteral("dandadan"));
        QTRY_VERIFY(!search.problem().isEmpty());
        QCOMPARE(search.emptyText(), QStringLiteral("No hay resultados de «dandadan»"));
        const auto asked = palette.asked.size();
        search.retry();
        search.retry();
        QVERIFY(search.searching() && !search.problem().isEmpty() && !search.emptyText().isEmpty());
        QTRY_VERIFY(!search.searching());
        QCOMPARE(palette.asked.size(), asked + 1);
        QVERIFY(!search.problem().isEmpty()); // still down
        palette.status = 200;
        palette.answers.insert(QStringLiteral("dandadan"), {QStringLiteral("Dandadan")});
        search.retry();
        QTRY_VERIFY(!search.searching());
        QCOMPARE(search.problem(), QString());
        QCOMPARE(search.emptyText(), QString());
        QCOMPARE(palette.at(search.current()), QStringLiteral("Dandadan"));
        QCOMPARE(palette.at(search.current(), SearchView::SectionRole), kBest);
    }

    // The API asks to wait: it is asked once more after that, and not on every letter.
    void waitsWhenTheApiSaysSo() {
        Palette palette;
        palette.answers.insert(QStringLiteral("dand"), {QStringLiteral("Dandadan")});
        palette.status = 429;
        palette.show();
        palette.search->setQuery(QStringLiteral("dan"));
        QSignalSpy answered(&palette.fixture->network, &QNetworkAccessManager::finished);
        QTRY_COMPARE(answered.size(), 1);
        palette.status = 200;
        QElapsedTimer clock;
        clock.start();
        palette.search->setQuery(QStringLiteral("dand"));
        QTRY_VERIFY(!palette.search->searching());
        QCOMPARE_GE(clock.elapsed(), 700);
        QCOMPARE(palette.asked, (QStringList{QStringLiteral("dan"), QStringLiteral("dand")}));
        QCOMPARE(palette.titles(kCatalog), QStringList{QStringLiteral("Dandadan")});
    }

    void opensWhatIsChosen() {
        Palette palette;
        QVERIFY(
            palette.fixture->add(QStringLiteral("bebop"), QStringLiteral("Cowboy Bebop"), 2, 1));
        palette.answers.insert(QStringLiteral("cowboy"), {QStringLiteral("Cowboy Other")});
        palette.show();
        auto& search = *palette.search;
        // Empty: what was last watched, then where to go.
        QCOMPARE(palette.rows().first(2), (QStringList{QStringLiteral("Recientes: Cowboy Bebop"),
                                                       kPages + QStringLiteral(": Biblioteca")}));
        QSignalSpy work(&search, &SearchView::workRequested);
        QSignalSpy action(&search, &SearchView::actionRequested);
        search.setQuery(QStringLiteral("cowboy"));
        QTRY_VERIFY(!search.searching());
        search.activate(0);
        QCOMPARE(work.takeFirst(), (QVariantList{QStringLiteral("bebop"), true}));
        search.moveCurrent(1);
        search.activate(search.current());
        QCOMPARE(work.takeFirst(), (QVariantList{QStringLiteral("cowboy-other"), false}));
        QCOMPARE(search.hint(QStringLiteral("cowboy-other")).title, QStringLiteral("Cowboy Other"));
        search.moveCurrent(-2); // around the top
        QCOMPARE(palette.at(search.current()), QStringLiteral("Buscar «cowboy» en el catálogo"));
        search.activate(search.current());
        QCOMPARE(action.takeFirst(),
                 (QVariantList{QStringLiteral("catalog.search"), QStringLiteral("cowboy")}));
        search.setQuery(QStringLiteral("proxy")); // a word for Ajustes de red
        QCOMPARE(palette.at(0), QStringLiteral("Ajustes de red"));
        search.activate(0);
        QCOMPARE(action.takeFirst().first().toString(), QStringLiteral("settings.network"));
        search.setQuery(QStringLiteral("reproductor")); // its own category, not General
        search.activate(0);
        QCOMPARE(action.takeFirst().first().toString(), QStringLiteral("settings.playback"));
        for (const auto& [text, id] :
             {std::pair{QStringLiteral("historial"), QStringLiteral("page.history")},
              std::pair{QStringLiteral("estadisticas"), QStringLiteral("page.statistics")},
              std::pair{QStringLiteral("esta semana"), QStringLiteral("page.statistics")},
              std::pair{QStringLiteral("este mes"), QStringLiteral("page.statistics")},
              std::pair{QStringLiteral("resumen"), QStringLiteral("page.year")},
              std::pair{QStringLiteral("miniaturas"), QStringLiteral("settings.downloads")},
              std::pair{QStringLiteral("tema"), QStringLiteral("settings.appearance")},
              std::pair{QStringLiteral("integraciones"), QStringLiteral("settings.anilist")},
              std::pair{QStringLiteral("anilist"), QStringLiteral("settings.anilist")}}) {
            search.setQuery(text);
            search.activate(0);
            QCOMPARE(action.takeFirst().first().toString(), id);
        }
        // Estadísticas on the period it was asked for by, when it is one.
        for (const auto& [text, period] :
             {std::pair{QStringLiteral("esta semana"), QStringLiteral("week")},
              std::pair{QStringLiteral("este mes"), QStringLiteral("month")},
              std::pair{QStringLiteral("este año"), QStringLiteral("year")},
              std::pair{QStringLiteral("este a"), QStringLiteral("year")},
              std::pair{QStringLiteral("este"), QString()},
              std::pair{QStringLiteral("esta"), QString()},
              std::pair{QStringLiteral("racha"), QString()},
              std::pair{QStringLiteral("estadísticas"), QString()}}) {
            search.setQuery(text);
            int row = 0;
            while (row < search.rowCount() && palette.at(row) != QStringLiteral("Estadísticas")) {
                ++row;
            }
            QVERIFY2(row < search.rowCount(), qPrintable(text));
            search.activate(row);
            QCOMPARE(action.takeFirst(), (QVariantList{QStringLiteral("page.statistics"), period}));
        }
        for (const auto& text : {QStringLiteral("animes"), QStringLiteral("mis animes")}) {
            search.setQuery(text);
            QVERIFY(palette.titles(kPages).contains(QStringLiteral("Biblioteca")));
        }
        palette.anilist = false; // Ajustes has no such page
        for (const auto& text : {QStringLiteral("integracion"), QStringLiteral("anilist")}) {
            search.setQuery(text);
            QVERIFY(!palette.titles(kPages).contains(QStringLiteral("AniList")));
        }
    }

    // Every filter of the library's own menu, by its name there or by another word for it.
    void findsTheFilters_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("id");
        const auto row = [](const char* text, const char* title, const char* id) {
            QTest::newRow(text) << QString::fromUtf8(text) << QString::fromUtf8(title)
                                << QStringLiteral("filter.") + QString::fromUtf8(id);
        };
        row("viendo", "Viendo", "watching");
        row("en emision", "En emisión", "airing");
        row("sin empezar", "Sin empezar", "notstarted");
        row("vistos", "Vistos", "watched");
        row("completados", "Vistos", "watched");
        row("favoritos", "Favoritos", "favorites");
        row("para ver", "Para ver", "towatch");
        row("ver mas tarde", "Ver más tarde", "watchlater");
        row("solo en disco", "Solo en disco", "ondisk");
        row("archivo", "Archivo", "archive");
    }
    void findsTheFilters() {
        QFETCH(QString, text);
        QFETCH(QString, title);
        QFETCH(QString, id);
        Palette palette;
        palette.show();
        QSignalSpy action(palette.search.get(), &SearchView::actionRequested);
        palette.search->setQuery(text);
        QCOMPARE(palette.rows().first(), kFilters + QStringLiteral(": ") + title);
        palette.search->activate(0);
        QCOMPARE(action.takeFirst().first().toString(), id);
    }

    // The genres: those of the library's works from the start, and all once the catalog said them.
    void findsTheGenres() {
        Palette palette;
        library::AnimeRecord record;
        record.slug = QStringLiteral("bebop");
        record.title = QStringLiteral("Cowboy Bebop");
        record.genres = QStringLiteral("Drama, Ciencia Ficción");
        QVERIFY(palette.fixture->service->add(record));
        palette.show();
        auto& search = *palette.search;
        QSignalSpy action(&search, &SearchView::actionRequested);
        for (const auto& [text, title, id] :
             {std::tuple{QStringLiteral("drama"), QStringLiteral("Drama"),
                         QStringLiteral("genre.drama")},
              std::tuple{QStringLiteral("ciencia fic"), QStringLiteral("Ciencia Ficción"),
                         QStringLiteral("genre.ciencia-ficcion")}}) {
            search.setQuery(text);
            QCOMPARE(palette.rows().first(), kFilters + QStringLiteral(": ") + title);
            search.activate(0);
            QCOMPARE(action.takeFirst().first().toString(), id);
        }
        search.setQuery(QStringLiteral("dr")); // the start of too many things
        QVERIFY(palette.titles(kFilters).isEmpty());
        search.setQuery(QStringLiteral("isekai"));
        QVERIFY(palette.titles(kFilters).isEmpty());
        palette.genres = {QVariantMap{{QStringLiteral("slug"), QStringLiteral("isekai")},
                                      {QStringLiteral("name"), QStringLiteral("Isekai")}},
                          QVariantMap{{QStringLiteral("slug"), QStringLiteral("drama")},
                                      {QStringLiteral("name"), QStringLiteral("Drama")}}};
        search.setQuery(QStringLiteral("iseka"));
        QCOMPARE(palette.titles(kFilters), QStringList{QStringLiteral("Isekai")});
        search.setQuery(QStringLiteral("drama")); // once, though both have it
        QCOMPARE(palette.titles(kFilters), QStringList{QStringLiteral("Drama")});
    }

    // A franchise is a result of its own, above its works: by its name or by theirs.
    void aFranchiseGoesAboveItsWorks() {
        Palette palette;
        auto& fixture = *palette.fixture;
        const auto first = QStringLiteral("Sousou no Frieren");
        const auto second = QStringLiteral("Sousou no Frieren 2nd Season");
        QVERIFY(fixture.add(QStringLiteral("frieren"), first, 1, 0, api::AnimeStatus::Finished,
                            QStringLiteral("Beyond Journey")));
        QVERIFY(fixture.add(QStringLiteral("frieren-2"), second, 1, 0, api::AnimeStatus::Finished,
                            QStringLiteral("Beyond Journey 2")));
        QVERIFY(fixture.add(QStringLiteral("bebop"), QStringLiteral("Cowboy Bebop")));
        const auto id =
            fixture.repo->createFranchise(QStringLiteral("Frieren"), QStringLiteral("frieren"));
        QVERIFY(id);
        QVERIFY(fixture.repo->setFranchiseMember(*id, QStringLiteral("frieren-2"), true));
        QVERIFY(fixture.repo->createFranchise(QStringLiteral("Bebop"), QStringLiteral("bebop")));
        palette.show();
        auto& search = *palette.search;
        QSignalSpy franchise(&search, &SearchView::franchiseRequested);
        for (const auto& text : {QStringLiteral("frie"), QStringLiteral("sousou"),
                                 QStringLiteral("beyond jour"), QStringLiteral("frieren")}) {
            search.setQuery(text);
            QCOMPARE(palette.at(0), QStringLiteral("Frieren"));
            QCOMPARE(palette.at(0, SearchView::KindRole), QStringLiteral("franchise"));
            QCOMPARE(palette.at(0, SearchView::DetailRole),
                     QStringLiteral("Franquicia · 2 animes"));
            QCOMPARE(palette.at(1), first);
            QCOMPARE(palette.at(2), second);
        }
        QCOMPARE(palette.at(0, SearchView::SectionRole), kBest);
        search.activate(0);
        QCOMPARE(franchise.takeFirst().first().toLongLong(), *id);
        search.setQuery(QStringLiteral("beyond journey")); // the one called just so before all
        QCOMPARE(palette.at(0), first);
        QCOMPARE(palette.at(1, SearchView::KindRole), QStringLiteral("franchise"));
        search.setQuery(QStringLiteral("2nd season")); // one of them alone is that one
        QCOMPARE(palette.at(0), second);
        search.setQuery(QStringLiteral("bebop")); // of one work, it is the work
        QCOMPARE(palette.at(0, SearchView::KindRole), QStringLiteral("work"));
        QVERIFY(fixture.service->archive(QStringLiteral("frieren-2"), true));
        QTRY_VERIFY(palette.model->entryFor(QStringLiteral("frieren-2"))->archived);
        search.setQuery(QStringLiteral("frieren"));
        QCOMPARE(palette.at(0, SearchView::KindRole), QStringLiteral("work"));
    }

    // Each has ids of its own: the franchise 1 is not the anime of the catalog called just «1».
    void aFranchiseAndAnAnimeMayHaveTheSameId() {
        Palette palette;
        auto& fixture = *palette.fixture;
        QVERIFY(fixture.add(QStringLiteral("saga-uno"), QStringLiteral("Saga uno")));
        QVERIFY(fixture.add(QStringLiteral("saga-dos"), QStringLiteral("Saga dos")));
        const auto id =
            fixture.repo->createFranchise(QStringLiteral("Saga"), QStringLiteral("saga-uno"));
        QVERIFY(id);
        QCOMPARE(*id, 1);
        QVERIFY(fixture.repo->setFranchiseMember(*id, QStringLiteral("saga-dos"), true));
        palette.answers.insert(QStringLiteral("saga"), {QStringLiteral("1")});
        palette.show();
        auto& search = *palette.search;
        search.setQuery(QStringLiteral("saga"));
        QTRY_VERIFY(!search.searching());
        QCOMPARE(palette.titles(kBest), QStringList{QStringLiteral("Saga")});
        QCOMPARE(palette.titles(kCatalog), QStringList{QStringLiteral("1")});
        QSignalSpy franchise(&search, &SearchView::franchiseRequested);
        QSignalSpy work(&search, &SearchView::workRequested);
        search.activate(0);
        search.activate(
            static_cast<int>(palette.titles(kBest).size() + palette.titles(kLibrary).size()));
        QCOMPARE(franchise.size(), 1);
        QCOMPARE(work.size(), 1);
        QCOMPARE(work.first().first().toString(), QStringLiteral("1"));
    }

    // The library changes while it is open: a work that left it opens in the catalog.
    void followsTheLibrary() {
        Palette palette;
        QVERIFY(palette.fixture->add(QStringLiteral("bebop"), QStringLiteral("Cowboy Bebop")));
        palette.show();
        auto& search = *palette.search;
        search.setQuery(QStringLiteral("cow"));
        QCOMPARE(palette.at(0), QStringLiteral("Cowboy Bebop"));
        QVERIFY(palette.fixture->add(QStringLiteral("cowgirl"), QStringLiteral("Cowgirl")));
        palette.fixture->service->announce(QStringLiteral("cowgirl"));
        QTRY_VERIFY(palette.model->contains(QStringLiteral("cowgirl")));
        search.setQuery(QStringLiteral("cowg"));
        QCOMPARE(palette.at(0), QStringLiteral("Cowgirl"));
    }

    void aThousandAnime() {
        Palette palette;
        auto& fixture = *palette.fixture;
        const QStringList words{QStringLiteral("shingeki"),   QStringLiteral("kyojin"),
                                QStringLiteral("isekai"),     QStringLiteral("seikatsu"),
                                QStringLiteral("monogatari"), QStringLiteral("academia"),
                                QStringLiteral("hunter"),     QStringLiteral("frieren"),
                                QStringLiteral("densetsu"),   QStringLiteral("no")};
        QVERIFY(fixture.db->run(QStringLiteral("PRAGMA synchronous = OFF")));
        for (int i = 0; i < 1000; ++i) {
            const auto title = QStringLiteral("%1 %2 %3 %4")
                                   .arg(words[i % 10], words[(i / 10) % 10], words[(i / 100) % 10],
                                        QString::number(i));
            QVERIFY(fixture.add(QStringLiteral("a%1").arg(i), title, 1, 0,
                                api::AnimeStatus::Finished, title + QStringLiteral(" the other")));
        }
        palette.show();
        double worst = 0;
        QString slowest;
        for (const auto& text :
             {QStringLiteral("f"), QStringLiteral("fr"), QStringLiteral("frie"),
              QStringLiteral("frieren"), QStringLiteral("freiren monogatri"),
              QStringLiteral("shingeki no kyojin seikatsu"), QStringLiteral("nothing like it here"),
              QStringLiteral("isekai seikatsu 5")}) {
            QElapsedTimer clock;
            clock.start();
            palette.search->setQuery(text);
            if (const double ms = clock.nsecsElapsed() / 1e6; ms > worst) {
                worst = ms;
                slowest = text;
            }
        }
        qInfo("1000 anime: worst query %.1f ms («%s»)", worst, qPrintable(slowest));
    }
};

QTEST_GUILESS_MAIN(SearchViewTest)
#include "search_view_test.moc"
