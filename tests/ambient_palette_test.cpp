#include "app/ambient_palette.h"
#include "http_test_server.h"

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlNetworkAccessManagerFactory>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

using animehub::app::AmbientPalette;
using animehub::app::WashProvider;
using animehub::testing::HttpTestServer;

namespace {

using Grid = AmbientPalette::Grid;

QRgb cell(const Grid& grid, int column, int row) {
    return grid.at(static_cast<std::size_t>(row * AmbientPalette::kColumns + column));
}

// The wash of a grid, as the image loader asks for it.
QImage paint(AmbientPalette& palette, const QUrl& picture, bool dark) {
    const auto source = palette.wash(picture, dark);
    WashProvider provider;
    return provider.requestImage(source.path().sliced(1), nullptr, {});
}

float circularHueDistance(float a, float b) {
    const float diff = std::fabs(a - b);
    return std::min(diff, 360.0f - diff);
}

QImage makeTwoTonePoster() {
    QImage image(150, 210, QImage::Format_RGBA8888);
    image.fill(QColor(0x1c, 0x7e, 0xc4)); // vivid steel-cyan blue (~205 deg)
    // Top and bottom bright white logo/border strips that should be ignored.
    for (int y = 0; y < 24; ++y) {
        for (int x = 0; x < image.width(); ++x) {
            image.setPixelColor(x, y, QColor(0xf8, 0xf8, 0xf8));
            image.setPixelColor(x, image.height() - 1 - y, QColor(0xf8, 0xf8, 0xf8));
        }
    }
    // Distinct warm crimson-orange accent block on the right third (~11 deg).
    for (int y = 24; y < image.height() - 24; ++y) {
        for (int x = 100; x < image.width(); ++x) {
            image.setPixelColor(x, y, QColor(0xd4, 0x48, 0x28));
        }
    }
    return image;
}

// As main.cpp's ImageCacheFactory: the image loader's network access, off the main thread, gets
// the disk cache and is handed to the ambient colours.
class LoaderFactory final : public QQmlNetworkAccessManagerFactory {
public:
    explicit LoaderFactory(QString directory) : directory_(std::move(directory)) {}

    QNetworkAccessManager* create(QObject* parent) override {
        auto* network = new QNetworkAccessManager(parent);
        if (QThread::currentThread() != qApp->thread()) {
            auto* cache = new QNetworkDiskCache(network);
            cache->setCacheDirectory(directory_);
            network->setCache(cache);
            AmbientPalette::attachImageLoader(network);
        }
        return network;
    }

private:
    QString directory_;
};

} // namespace

class AmbientPaletteTest final : public QObject {
    Q_OBJECT

private slots:
    void cleanup() {
        AmbientPalette::configure(QString());
    }

    // Whatever the picture, white text reads on the dark theme's wash and dark text on the light
    // one's, and its hue is the picture's.
    void textReadsOnTheWash_data() {
        QTest::addColumn<QColor>("source");
        QTest::newRow("red") << QColor(0xff, 0x20, 0x20);
        QTest::newRow("green") << QColor(0x20, 0xe0, 0x30);
        QTest::newRow("blue") << QColor(0x18, 0x70, 0xff);
        QTest::newRow("gold") << QColor(0xf0, 0xc0, 0x20);
        QTest::newRow("purple") << QColor(0x90, 0x30, 0xe0);
        QTest::newRow("grey") << QColor(0x80, 0x80, 0x80);
        QTest::newRow("black") << QColor(0, 0, 0);
        QTest::newRow("white") << QColor(0xff, 0xff, 0xff);
    }

    void textReadsOnTheWash() {
        QFETCH(QColor, source);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage image(640, 90, QImage::Format_RGBA8888);
        image.fill(source);
        const auto path = dir.filePath(QStringLiteral("picture.png"));
        QVERIFY(image.save(path));
        const auto url = QUrl::fromLocalFile(path);
        AmbientPalette palette;
        (void)palette.wash(url, true);
        QTRY_VERIFY_WITH_TIMEOUT(!palette.pending(url), 5000);

        for (const bool dark : {true, false}) {
            const auto wash = paint(palette, url, dark);
            QVERIFY(!wash.isNull());
            for (const auto point : {QPoint(0, 0), QPoint(wash.width() / 2, wash.height() / 2),
                                     QPoint(wash.width() - 1, wash.height() - 1)}) {
                const auto tone = wash.pixelColor(point);
                const float lightness = tone.lightnessF();
                QVERIFY2(dark ? lightness >= 0.14F && lightness <= 0.39F
                              : lightness >= 0.75F && lightness <= 0.89F,
                         qPrintable(QStringLiteral("%1 in the %2 theme")
                                        .arg(tone.name(), dark ? QStringLiteral("dark")
                                                               : QStringLiteral("light"))));
                if (source.hslSaturationF() > 0) {
                    QVERIFY(circularHueDistance(source.hslHueF() * 360.0F,
                                                tone.hslHueF() * 360.0F) <= 8.0F);
                } else {
                    QVERIFY(tone.hslSaturationF() <= 0.02F);
                }
            }
        }
    }

    // The colours stay where the picture has them, and melt into each other without a step.
    void theWashKeepsThePicturesLayout() {
        const auto grid = AmbientPalette::averages(makeTwoTonePoster());
        QVERIFY(circularHueDistance(QColor(cell(grid, 0, 1)).hslHueF() * 360.0F, 205.0F) <= 12.0F);
        QVERIFY(circularHueDistance(QColor(cell(grid, 4, 1)).hslHueF() * 360.0F, 11.0F) <= 12.0F);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("poster.png"));
        QVERIFY(makeTwoTonePoster().save(path));
        const auto url = QUrl::fromLocalFile(path);
        AmbientPalette palette;
        (void)palette.wash(url, true);
        QTRY_VERIFY_WITH_TIMEOUT(!palette.pending(url), 5000);
        const auto wash = paint(palette, url, true);
        const int middle = wash.height() / 2;
        QVERIFY(wash.pixelColor(0, middle).blue() > wash.pixelColor(0, middle).red());
        QVERIFY(wash.pixelColor(wash.width() - 1, middle).red() >
                wash.pixelColor(wash.width() - 1, middle).blue());
        for (int x = 1; x < wash.width(); ++x) {
            const auto a = wash.pixelColor(x - 1, middle);
            const auto b = wash.pixelColor(x, middle);
            QVERIFY(std::max({std::abs(a.red() - b.red()), std::abs(a.green() - b.green()),
                              std::abs(a.blue() - b.blue())}) <= 6);
        }
    }

    void nothingToPaint() {
        AmbientPalette palette;
        for (const QUrl& url : {QUrl(), QUrl(QStringLiteral("not-a-valid-scheme-url")),
                                QUrl(QStringLiteral("ftp://example.com/poster.png"))}) {
            QVERIFY(palette.wash(url, true).isEmpty());
            QVERIFY(!palette.pending(url));
        }
        QCOMPARE(palette.revision(), 0);

        // One that cannot be read: said once, so that whoever waits goes on without it.
        const auto missing = QUrl::fromLocalFile(QStringLiteral("/no/such/poster.png"));
        QVERIFY(palette.wash(missing, true).isEmpty());
        QVERIFY(palette.pending(missing));
        QTRY_VERIFY_WITH_TIMEOUT(!palette.pending(missing), 5000);
        QCOMPARE(palette.revision(), 1);
        QVERIFY(palette.wash(missing, true).isEmpty());
        QVERIFY(!palette.pending(missing));

        WashProvider provider;
        for (const auto& id : {QStringLiteral("dark/"), QStringLiteral("dark/zz"), QString(),
                               QStringLiteral("dark/") + QString(90, u'z')}) {
            QVERIFY(provider.requestImage(id, nullptr, {}).isNull());
        }
    }

    void localFileAsyncExtractionCachesAndReloads() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString poster_path = dir.filePath(QStringLiteral("poster.png"));
        const QString cache_path = dir.filePath(QStringLiteral("cache/ambient-colors.json"));

        const QImage poster = makeTwoTonePoster();
        QVERIFY(poster.save(poster_path, "PNG"));
        const QUrl poster_url = QUrl::fromLocalFile(poster_path);

        // Version 1 kept three tones per picture: they are taken again, not misread.
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("cache")));
        {
            QFile old(cache_path);
            QVERIFY(old.open(QIODevice::WriteOnly));
            old.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                                {QStringLiteral("entries"),
                                                 QJsonArray{QJsonObject{
                                                     {QStringLiteral("url"), poster_url.toString()},
                                                     {QStringLiteral("colors"),
                                                      QJsonArray{QStringLiteral("#273549"),
                                                                 QStringLiteral("#1f293a"),
                                                                 QStringLiteral("#181f2c")}}}}}})
                          .toJson());
        }

        AmbientPalette::configure(cache_path);
        QUrl extracted;
        {
            AmbientPalette first;
            QVERIFY(first.wash(poster_url, true).isEmpty());
            QVERIFY(first.pending(poster_url));

            QTRY_VERIFY_WITH_TIMEOUT(first.revision() > 0, 5000);
            extracted = first.wash(poster_url, true);
            QVERIFY(extracted.toString().startsWith(u"image://wash/dark/"));
            QVERIFY(first.wash(poster_url, false).toString().startsWith(u"image://wash/light/"));
        } // Destructor flushes pending debounced save.

        QVERIFY(QFileInfo::exists(cache_path));
        QFile cache_file(cache_path);
        QVERIFY(cache_file.open(QIODevice::ReadOnly));
        const QJsonDocument doc = QJsonDocument::fromJson(cache_file.readAll());
        QVERIFY(doc.isObject());

        AmbientPalette second;
        QCOMPARE(second.wash(poster_url, true), extracted);
        QVERIFY(!second.pending(poster_url));
    }

    void httpAsyncExtractionAndCorruptCacheResilience() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cache_path = dir.filePath(QStringLiteral("ambient-colors.json"));

        // Pre-seed corrupt JSON to ensure startup ignores it gracefully.
        {
            QFile corrupt(cache_path);
            QVERIFY(corrupt.open(QIODevice::WriteOnly));
            corrupt.write("{corrupt-json!!!");
        }

        const QImage poster = makeTwoTonePoster();
        QByteArray png_bytes;
        {
            QBuffer buffer(&png_bytes);
            QVERIFY(buffer.open(QIODevice::WriteOnly));
            QVERIFY(poster.save(&buffer, "PNG"));
        }

        HttpTestServer server;
        QVERIFY(server.listen());
        server.route("GET", "/poster.png", [png_bytes](const HttpTestServer::Request&) {
            return HttpTestServer::Response{
                .status = 200,
                .body = png_bytes,
                .headers = {{"Content-Type", "image/png"}},
            };
        });

        QNetworkAccessManager network;
        AmbientPalette::attachImageLoader(&network);
        AmbientPalette::configure(cache_path);

        AmbientPalette palette;
        const QUrl url = server.url(QStringLiteral("/poster.png"));
        QVERIFY(palette.wash(url, true).isEmpty());

        QTRY_VERIFY_WITH_TIMEOUT(palette.revision() > 0, 5000);
        QTemporaryDir local;
        QVERIFY(local.isValid());
        const auto copy = local.filePath(QStringLiteral("poster.png"));
        QVERIFY(poster.save(copy, "PNG"));
        const auto copy_url = QUrl::fromLocalFile(copy);
        (void)palette.wash(copy_url, true);
        QTRY_VERIFY_WITH_TIMEOUT(!palette.pending(copy_url), 5000);
        QVERIFY(!palette.wash(url, true).isEmpty());
        QCOMPARE(palette.wash(url, true), palette.wash(copy_url, true));

        // Debounced timer flushes valid JSON over the corrupt file without destroying `palette`.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&cache_path] {
                QFile f(cache_path);
                if (!f.open(QIODevice::ReadOnly)) {
                    return false;
                }
                return QJsonDocument::fromJson(f.readAll()).isObject();
            }(),
            5000);
    }

    // The colours read their posters through the QML image loader's network access, which alone
    // owns the images' disk cache: one download per poster, whoever asks first. The counts also
    // tell where the colours came from: a poster that no cache keeps is served once only if they
    // took the page's own answer, instead of waiting for it in the cache and downloading again.
    void postersComeThroughTheImageLoader() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QByteArray png_bytes;
        {
            QBuffer buffer(&png_bytes);
            QVERIFY(buffer.open(QIODevice::WriteOnly));
            QVERIFY(makeTwoTonePoster().save(&buffer, "PNG"));
        }
        HttpTestServer server;
        QVERIFY(server.listen());
        const auto serve = [&server, &png_bytes](const QByteArray& path,
                                                 const QByteArray& cache_control) {
            server.route("GET", path, [png_bytes, cache_control](const HttpTestServer::Request&) {
                return HttpTestServer::Response{
                    .status = 200,
                    .body = png_bytes,
                    .headers = {{"Content-Type", "image/png"}, {"Cache-Control", cache_control}}};
            });
        };
        constexpr QByteArrayView kImmutable = "public, max-age=31536000, immutable";
        serve("/shown.png", kImmutable.toByteArray());
        serve("/together.png", "no-store");
        serve("/alone.png", kImmutable.toByteArray());
        serve("/target.png", "no-store");
        const auto target = server.url(QStringLiteral("/target.png")).toEncoded();
        server.route("GET", "/moved.png", [target](const HttpTestServer::Request&) {
            return HttpTestServer::Response{.status = 302, .headers = {{"Location", target}}};
        });

        LoaderFactory factory(dir.filePath(QStringLiteral("images")));
        QQmlEngine engine;
        engine.setNetworkAccessManagerFactory(&factory);
        AmbientPalette::configure(dir.filePath(QStringLiteral("ambient-colors.json")));
        AmbientPalette palette;
        std::vector<std::unique_ptr<QObject>> images;
        // As the page shows a poster.
        const auto show = [&engine, &images](const QUrl& url) {
            QQmlComponent component(&engine);
            component.setData("import QtQuick\nImage { asynchronous: true; source: \"" +
                                  url.toEncoded() + "\" }",
                              QUrl());
            images.emplace_back(component.create());
            QVERIFY2(images.back(), qPrintable(component.errorString()));
        };
        const auto loaded = [&images] {
            return images.back()->property("status").toInt() == 1; // Image.Ready
        };
        const auto ready = [&palette](const QUrl& url) {
            return !palette.wash(url, true).isEmpty();
        };

        // Shown first: the colours read the loader's cache, without a second download.
        const QUrl shown = server.url(QStringLiteral("/shown.png"));
        show(shown);
        QTRY_VERIFY_WITH_TIMEOUT(loaded(), 5000);
        QCOMPARE(server.count("/shown.png"), 1);
        QVERIFY(!ready(shown));
        QTRY_VERIFY_WITH_TIMEOUT(ready(shown), 5000);
        QCOMPARE(server.count("/shown.png"), 1);

        // Asked in the same turn the page shows it, not cacheable: the image's answer serves both.
        const QUrl together = server.url(QStringLiteral("/together.png"));
        QVERIFY(!ready(together));
        show(together);
        QTRY_VERIFY_WITH_TIMEOUT(ready(together), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(loaded(), 5000);
        QCOMPARE(server.count("/together.png"), 1);

        // Nothing shows it: downloaded through the loader, whose cache serves an image shown later.
        const QUrl alone = server.url(QStringLiteral("/alone.png"));
        QVERIFY(!ready(alone));
        QTRY_VERIFY_WITH_TIMEOUT(ready(alone), 5000);
        QCOMPARE(server.count("/alone.png"), 1);
        show(alone);
        QTRY_VERIFY_WITH_TIMEOUT(loaded(), 5000);
        QCOMPARE(server.count("/alone.png"), 1);

        // Through a redirect, as the poster URL was asked for.
        const QUrl moved = server.url(QStringLiteral("/moved.png"));
        QVERIFY(!ready(moved));
        show(moved);
        QTRY_VERIFY_WITH_TIMEOUT(ready(moved), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(loaded(), 5000);
        QCOMPARE(server.count("/moved.png"), 1);
        QCOMPARE(server.count("/target.png"), 1);

        // The page leaves before its image arrives: the colours ask for the poster themselves.
        server.route("GET", "/left.png",
                     [&server, png_bytes](const HttpTestServer::Request& request) {
                         const bool first = server.count(request.path) == 1;
                         return HttpTestServer::Response{
                             .status = 200,
                             .body = png_bytes,
                             .headers = {{"Content-Type", "image/png"}},
                             .bytesPerTick = first ? 16 : 0,
                             .stallAfter = first ? 16 : -1}; // the page's never ends
                     });
        const QUrl left = server.url(QStringLiteral("/left.png"));
        QVERIFY(!ready(left));
        show(left);
        QTRY_COMPARE_WITH_TIMEOUT(server.count("/left.png"), 1, 5000);
        images.pop_back();
        QTRY_VERIFY_WITH_TIMEOUT(ready(left), 5000);
        QCOMPARE(server.count("/left.png"), 2);
    }
};

QTEST_MAIN(AmbientPaletteTest)
#include "ambient_palette_test.moc"
