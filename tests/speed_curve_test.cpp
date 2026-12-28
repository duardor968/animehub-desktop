#include "app/speed_curve.h"

#include <QImage>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>

#include <algorithm>
#include <cmath>

using animehub::app::SpeedCurve;
using animehub::app::SpeedHistory;
using animehub::app::SpeedLine;
using animehub::app::SpeedReading;

namespace {

constexpr qint64 kNow = 1'800'000'000'000;
constexpr double kMega = 1e6;

// Speeds as a download goes: bursts, falls and a stop, with timers a little early or late.
SpeedReading reading(int index) {
    const double wave = std::sin(index * 0.7) + std::sin(index * 1.9) * 0.6;
    const bool stopped = index % 23 > 19;
    const auto native = stopped ? 0 : static_cast<qint64>((5 + 2.5 * wave) * kMega);
    const auto jd = index % 40 > 25 ? static_cast<qint64>((2 + wave) * kMega) : 0;
    return {.at = kNow + index * 2000LL + (index * 37 % 11 - 5) * 18,
            .total = std::max<qint64>(0, native + std::max<qint64>(0, jd)),
            .native = std::max<qint64>(0, native)};
}

SpeedHistory historyOf(const QList<SpeedReading>& readings) {
    SpeedHistory history;
    for (const auto& each : readings) {
        history.record(each);
    }
    return history;
}

} // namespace

class SpeedCurveTest final : public QObject {
    Q_OBJECT

private slots:
    void theHistoryKeepsItsSpanAndNoMore() {
        SpeedHistory history;
        for (int i = 0; i < 400; ++i) {
            history.record(reading(i));
        }
        const auto& kept = history.readings();
        QVERIFY2(kept.size() <= 94, qPrintable(QString::number(kept.size())));
        // Something to come from at the oldest edge on view.
        QVERIFY(kept.first().at <=
                kept.last().at - SpeedHistory::kSpan.count() - SpeedHistory::kInterval.count());
        // A clock set back an hour starts over; the same instant is said once.
        history.record({.at = kept.last().at - 3'600'000, .total = 7});
        QCOMPARE(history.readings().size(), 1);
        history.record({.at = history.readings().last().at, .total = 9});
        QCOMPARE(history.readings().size(), 1);
        QCOMPARE(history.readings().last().total, 9);
    }

    // Through every reading, and between two of them never past either.
    void theLineGoesThroughTheReadings() {
        QList<SpeedReading> readings;
        for (int i = 0; i < 90; ++i) {
            readings.append(reading(i));
        }
        const auto origin = readings.last().at;
        const auto seconds = [origin](const SpeedReading& each) {
            return static_cast<double>(each.at - origin) / 1000.0;
        };
        for (const double end : {-2.2, -1.4, -0.7, -0.1}) {
            const SpeedLine line(readings, end - 180, 30);
            for (qsizetype i = 1; i < readings.size(); ++i) {
                const auto& a = readings.at(i - 1);
                const auto& b = readings.at(i);
                const auto there = line.at(seconds(b), end);
                QVERIFY(there);
                QVERIFY(std::abs(there->total - static_cast<double>(b.total)) < 1);
                QVERIFY(std::abs(there->native - static_cast<double>(b.native)) < 1);
                const auto low = static_cast<double>(std::min(a.total, b.total)) - 1;
                const auto high = static_cast<double>(std::max(a.total, b.total)) + 1;
                for (int part = 1; part < 20; ++part) {
                    const double time = std::lerp(seconds(a), seconds(b), part / 20.0);
                    const auto point = line.at(time, end);
                    QVERIFY(point);
                    QVERIFY(point->total >= low && point->total <= high);
                    QVERIFY(point->native <= point->total);
                }
            }
        }
    }

    // A minute at 16 ms a frame, with its readings coming in: no point already drawn moves more
    // than it could be seen to, nor does the end.
    void nothingDrawnJumps() {
        QList<SpeedReading> readings;
        int next = 0;
        while (next < 60) {
            readings.append(reading(next++));
        }
        std::vector<double> before(170, -1);
        double end_before = -1;
        double most = 0;
        double most_at_end = 0;
        double highest = 0;
        for (qint64 now = readings.last().at; now < kNow + 180'000; now += 16) {
            if (reading(next).at <= now) {
                readings.append(reading(next++));
            }
            const auto origin = readings.last().at;
            const double end = static_cast<double>(now - origin) / 1000.0 - SpeedLine::kLag;
            const SpeedLine line(readings, end - 180, 30);
            for (std::size_t i = 0; i < before.size(); ++i) {
                const auto at = kNow + static_cast<qint64>(i) * 1000;
                const double time = static_cast<double>(at - origin) / 1000.0;
                if (time > end) {
                    break;
                }
                const auto point = line.at(time, end);
                QVERIFY(point);
                highest = std::max(highest, point->total);
                if (before[i] >= 0) {
                    most = std::max(most, std::abs(point->total - before[i]));
                }
                before[i] = point->total;
            }
            const auto last = line.at(end, end);
            QVERIFY(last);
            if (end_before >= 0) {
                most_at_end = std::max(most_at_end, std::abs(last->total - end_before));
            }
            end_before = last->total;
        }
        // Of a curve 100 px high, less than a pixel a frame at its end and half of one elsewhere.
        QVERIFY2(most / highest < 0.005, qPrintable(QString::number(most / highest)));
        QVERIFY2(most_at_end / highest < 0.015, qPrintable(QString::number(most_at_end / highest)));
    }

    // A minute asleep is a hole; one with nothing downloading is a line at nothing.
    void aHoleIsNotJoined() {
        const auto fast = 5'000'000;
        const auto at = [](qint64 seconds, qint64 total) {
            return SpeedReading{.at = kNow + seconds * 1000, .total = total, .native = total};
        };
        const QList<SpeedReading> asleep{at(-70, fast), at(-68, fast), at(-66, fast),
                                         at(-4, fast),  at(-2, fast),  at(0, fast)};
        const SpeedLine hole(asleep, -180, 30);
        QCOMPARE(hole.at(-68, -0.1)->presence, 1.0);
        QVERIFY(hole.at(-66.5, -0.1)->presence < 1); // it goes out before the hole
        for (const double time : {-65.9, -40.0, -4.1}) {
            QVERIFY(!hole.at(time, -0.1));
        }
        QVERIFY(hole.at(-2, -0.1));
        QVERIFY(!hole.at(-75, -0.1)); // nothing before the first one
        QVERIFY(!hole.at(7, 8));      // nor long after the last

        const QList<SpeedReading> idle{at(-70, fast), at(-68, 0), at(-4, 0), at(-2, fast),
                                       at(0, 0)};
        const SpeedLine joined(idle, -180, 30);
        QVERIFY(joined.at(-40, -0.1));
        QCOMPARE(joined.at(-40, -0.1)->total, 0.0);
        QVERIFY(joined.at(25, 26)); // still nothing
    }

    // What a person sees: a reading goes to the left at one pace, whatever comes in, and the scale
    // goes to a new highest without a jump. Out of sight, nothing runs.
    void itSlidesAtOnePace() {
        QQuickWindow window;
        window.resize(1200, 200);
        auto* curve = new SpeedCurve(window.contentItem());
        qint64 now = kNow + 60 * 2000 + 500;
        curve->setClock([&now] { return now; });
        curve->setSize({1080, 108});
        QList<SpeedReading> readings;
        for (int i = 0; i <= 60; ++i) {
            readings.append(reading(i));
        }
        curve->setHistory(historyOf(readings));
        QVERIFY(!curve->moving());
        window.show();
        QTRY_VERIFY(curve->moving());

        const auto followed = readings.at(40).at;
        const qreal pace = 1080.0 / 180 * 0.016;
        qreal x = curve->xAt(followed);
        qreal y = curve->yOf(5 * kMega);
        qreal highest = y;
        for (int frame = 1, next = 61; frame <= 5000 / 16; ++frame) {
            now += 16;
            if (reading(next).at <= now) {
                auto one = reading(next++);
                if (next > 62) {
                    one.total = 40'000'000; // four times the highest
                }
                readings.append(one);
                curve->setHistory(historyOf(readings));
            }
            curve->advance();
            const qreal moved = x - curve->xAt(followed);
            QVERIFY2(std::abs(moved - pace) < 0.01, qPrintable(QString::number(moved)));
            const qreal rose = std::abs(curve->yOf(5 * kMega) - y);
            QVERIFY2(rose < 5, qPrintable(QString::number(rose)));
            x = curve->xAt(followed);
            y = curve->yOf(5 * kMega);
            highest = std::max(highest, y);
        }
        QVERIFY(highest > 90); // the scale did change: 5 MB/s of 40 are close to the foot

        // The last reading reaches the edge at the speed the figures say.
        now = readings.last().at + 2200;
        curve->advance();
        curve->setPointed(1080);
        QVERIFY(curve->moment().valid);
        QCOMPARE(curve->moment().totalText, QStringLiteral("40,0 MB/s"));
        QCOMPARE(curve->moment().agoText, QStringLiteral("hace 2 s"));

        window.hide();
        QTRY_VERIFY(!curve->moving());
        window.show();
        QTRY_VERIFY(curve->moving());
        curve->setVisible(false);
        QVERIFY(!curve->moving());
        curve->setHistory(historyOf({reading(500)}));
        QVERIFY(!curve->moving());

        // Nor on show, with nothing from edge to edge: it would slide and nobody would know.
        QList<SpeedReading> nothing;
        for (int i = 0; i <= 95; ++i) {
            nothing.append({.at = now - (95 - i) * 2000LL});
        }
        curve->setHistory(historyOf(nothing));
        curve->setVisible(true);
        QVERIFY(!curve->moving());
    }

    // Without movement it goes on a second at a time.
    void withoutMovementItSteps() {
        QQuickWindow window;
        auto* curve = new SpeedCurve(window.contentItem());
        qint64 now = kNow + 100;
        curve->setClock([&now] { return now; });
        curve->setSize({1800, 100});
        curve->setProperty("sliding", false);
        curve->setHistory(historyOf({{.at = kNow - 2000, .total = 5}, {.at = kNow, .total = 9}}));
        const qreal x = curve->xAt(kNow);
        now += 800;
        curve->advance();
        QCOMPARE(curve->xAt(kNow), x);
        now += 200;
        curve->advance();
        QCOMPARE(curve->xAt(kNow), x - 10);
    }

    // The keyboard goes from reading to reading, stays with the one it is on while it moves away,
    // and comes back to now by the end or with Esc.
    void theKeyboardWalksTheReadings() {
        SpeedCurve curve;
        qint64 now = kNow + 1000;
        curve.setClock([&now] { return now; });
        curve.setSize({1800, 100});
        const auto at = [](qint64 seconds, qint64 total, qint64 native) {
            return SpeedReading{.at = kNow + seconds * 1000, .total = total, .native = native};
        };
        curve.setHistory(historyOf({at(-6, 4'000'000, 3'000'000), at(-4, 8'500'000, 8'500'000),
                                    at(-2, 2'000'000, 2'000'000), at(0, 3'000'000, 3'000'000)}));
        QVERIFY(!curve.moment().valid);
        QVERIFY(curve.walk(-1));
        QCOMPARE(curve.moment().totalText, QStringLiteral("2,0 MB/s")); // the last is still to come
        QCOMPARE(curve.moment().agoText, QStringLiteral("hace 3 s"));
        QVERIFY(curve.walk(-1));
        QCOMPARE(curve.moment().totalText, QStringLiteral("8,5 MB/s"));
        now += 1000;
        curve.advance();
        QCOMPARE(curve.moment().totalText, QStringLiteral("8,5 MB/s"));
        QCOMPARE(curve.moment().agoText, QStringLiteral("hace 6 s"));
        QCOMPARE(curve.mark().x(), curve.xAt(kNow - 4000));
        QVERIFY(curve.walk(-1000));
        QCOMPARE(curve.moment().nativeText, QStringLiteral("3,0 MB/s"));
        QCOMPARE(curve.moment().jdText, QStringLiteral("1,0 MB/s"));
        QVERIFY(!curve.walk(1000));
        QVERIFY(!curve.moment().valid);
        QVERIFY(curve.walk(-1));
        now += 200'000; // out of the three minutes
        curve.advance();
        QVERIFY(!curve.moment().valid);
        curve.setHistory({});
        QVERIFY(!curve.walk(-1));
    }

    // Drawn without a graphics card too, and nothing left of where the words end.
    void itAppearsAfterTheWords() {
        QQuickWindow window;
        window.setColor(Qt::black);
        window.resize(900, 108);
        auto* curve = new SpeedCurve(window.contentItem());
        qint64 now = kNow + 90 * 2000;
        curve->setClock([&now] { return now; });
        curve->setSize({900, 108});
        curve->setProperty("tone", QColor(0x2f, 0x81, 0xf7));
        curve->setProperty("second", QColor(0xa3, 0xa3, 0xa9));
        curve->setProperty("limitTone", QColor(0xf2, 0x84, 0x8a));
        curve->setProperty("limit", 6e6);
        curve->setProperty("body", 0.6);
        curve->setProperty("clear", 200);
        curve->setProperty("fade", 200);
        QList<SpeedReading> readings;
        for (int i = 0; i <= 90; ++i) {
            readings.append(reading(i));
        }
        curve->setHistory(historyOf(readings));
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto image = window.grabWindow();
        const auto lit = [&image](int from, int to) {
            int count = 0;
            for (int x = from; x < to; ++x) {
                for (int y = 0; y < image.height(); ++y) {
                    count += image.pixelColor(x, y).lightness() > 8 ? 1 : 0;
                }
            }
            return count;
        };
        QCOMPARE(lit(0, 200), 0);
        QVERIFY(lit(500, 900) > 4000);
        QVERIFY(curve->shared());

        // The body rests on the foot: from the line down, nothing is left dark.
        curve->setProperty("limit", 0);
        const auto still = window.grabWindow();
        for (int x = 420; x < 900; ++x) {
            int y = 0;
            while (y < still.height() && still.pixelColor(x, y).lightness() <= 8) {
                ++y;
            }
            QVERIFY2(y < still.height(), qPrintable(QString::number(x)));
            for (; y < still.height(); ++y) {
                QVERIFY2(still.pixelColor(x, y).lightness() > 8,
                         qPrintable(QStringLiteral("%1, %2").arg(x).arg(y)));
            }
        }
    }
};

QTEST_MAIN(SpeedCurveTest)
#include "speed_curve_test.moc"
