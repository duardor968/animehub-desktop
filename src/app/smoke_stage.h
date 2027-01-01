#pragma once

#include <QAnimationDriver>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QQmlEngine>
#include <QQmlIncubator>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>

namespace animehub::app::smoke {
// The last sign of life of the main thread, for main()'s watchdog.
inline std::atomic<std::chrono::steady_clock::rep> last_beat{0};
inline void beat() {
    last_beat = std::chrono::steady_clock::now().time_since_epoch().count();
}

// Animations at the pace of the walk, not of the wall clock: a transition always ends, on a
// loaded machine too, and a spinner is always caught at the same angle.
class SteppedAnimations final : public QAnimationDriver {
public:
    SteppedAnimations() {
        install();
    }
    ~SteppedAnimations() override {
        uninstall();
    }
    Q_DISABLE_COPY_MOVE(SteppedAnimations)

    void step(int ms) {
        elapsed_ += ms;
        if (isRunning())
            advanceAnimation();
    }
    [[nodiscard]] qint64 elapsed() const override {
        return elapsed_;
    }

protected:
    void start() override {
        elapsed_ = 0;
        QAnimationDriver::start();
    }

private:
    qint64 elapsed_ = 0;
};

// The hidden window a walk runs on, and the only two ways it waits: for the interface to come to
// rest, or for a condition.
class Stage {
public:
    Stage(QQuickWindow* window, QNetworkAccessManager* network)
        : window_(window), network_(network) {}

    [[nodiscard]] QQuickWindow* window() const {
        return window_;
    }

    // Every object of the interface, items by how they are drawn and the rest by who owns them.
    [[nodiscard]] QList<QObject*> objects(QObject* root = nullptr) const {
        QObject* first = root ? root : window_;
        QList<QObject*> result{first};
        QSet<QObject*> seen{first};
        for (qsizetype i = 0; i < result.size(); ++i) {
            auto children = result[i]->children();
            if (const auto* item = qobject_cast<QQuickItem*>(result[i]))
                for (auto* child : item->childItems())
                    children.append(child);
            for (auto* child : std::as_const(children))
                if (!seen.contains(child)) {
                    seen.insert(child);
                    result.append(child);
                }
        }
        return result;
    }

    // Nothing asked to the API or to a server still on its way, no image or page still loading.
    [[nodiscard]] bool idle() const {
        // The rows a list makes in its spare time have no place until it lays itself out.
        const auto* rows = qmlEngine(window_)->incubationController();
        if (rows && rows->incubatingObjectCount() > 0)
            return false;
        if (network_)
            for (const auto* reply : network_->findChildren<QNetworkReply*>())
                if (reply->isRunning() && !endless(*reply))
                    return false;
        return !loading(window_->contentItem());
    }

    // Until `ready`, with the interface running and drawn meanwhile.
    bool waitFor(const std::function<bool()>& ready, std::chrono::milliseconds limit) {
        const QDeadlineTimer deadline(limit);
        for (int turn = 0; !ready(); ++turn) {
            if (deadline.hasExpired())
                return false;
            pump(10);
            animations_.step(20);
            // A hidden window lays its items out only when it is drawn.
            if (turn % 10 == 9)
                draw();
        }
        return true;
    }

    // Until what was asked for has arrived and nothing moves: no animation is left or, for a
    // capture, two frames 300 ms of animation apart are the same. What never rests (a spinner)
    // is caught at the same point every run.
    bool settle(bool capture = false) {
        const QDeadlineTimer deadline(std::chrono::seconds(60));
        QImage before = frame_; // still true if nothing has moved since
        for (int turn = 0; turn < 3;) {
            if (!loaded(deadline))
                return false;
            advance();
            if (!idle())
                continue;
            if (frame_ == before || (!capture && !animations_.isRunning()))
                return true;
            before = frame_;
            ++turn;
        }
        if (!capture)
            return true;
        do {
            if (!loaded(deadline))
                return false;
            for (auto* object : objects())
                if (object->inherits("QQuickAbstractAnimation") &&
                    object->property("running").toBool() && object->property("loops").toInt() < 0)
                    QMetaObject::invokeMethod(object, "restart");
            advance();
        } while (!idle()); // a poster that failed may have been asked for again meanwhile
        return true;
    }

    // One frame of a screen at 60 Hz: what a motion passes through, one by one.
    void frame() {
        animations_.step(16);
        draw();
    }

    // So much of the animations, without waiting for anything.
    void step(int ms) {
        pump(0);
        animations_.step(ms);
        pump(0);
    }

    void draw() {
        pump(0);
        (void)window_->grabWindow();
    }

    // What has left goes at once. Qt may turn first to the rows a list of it was still making, and
    // complain that it cannot; how often depends on the machine.
    static void discard() {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

private:
    static bool loading(const QQuickItem* item) {
        constexpr int kLoading = 2; // Image.Loading and Loader.Loading
        if ((item->inherits("QQuickImageBase") || item->inherits("QQuickLoader")) &&
            item->property("status").toInt() == kLoading)
            return true;
        const auto children = item->childItems();
        return std::ranges::any_of(children, loading);
    }
    static void collectLoading(const QQuickItem* item, QStringList& out) {
        constexpr int kLoading = 2; // Image.Loading and Loader.Loading
        if ((item->inherits("QQuickImageBase") || item->inherits("QQuickLoader")) &&
            item->property("status").toInt() == kLoading) {
            const auto name = item->objectName();
            const auto source = item->property("source").toString();
            out.append(QStringLiteral("%1(%2, source=%3)")
                           .arg(QString::fromLatin1(item->metaObject()->className()),
                                name.isEmpty() ? QStringLiteral("<unnamed>") : name, source));
        }
        for (const auto* child : item->childItems()) {
            collectLoading(child, out);
        }
    }
    void reportStillLoading() const {
        QStringList blockers;
        if (const auto* ic = qmlEngine(window_)->incubationController();
            ic && ic->incubatingObjectCount() > 0) {
            blockers.append(
                QStringLiteral("incubating=%1").arg(ic->incubatingObjectCount()));
        }
        if (network_) {
            QStringList urls;
            for (const auto* reply : network_->findChildren<QNetworkReply*>()) {
                if (reply->isRunning() && !endless(*reply)) {
                    urls.append(reply->url().toString());
                }
            }
            if (!urls.isEmpty()) {
                blockers.append(QStringLiteral("network=[%1]").arg(urls.join(u", ")));
            }
        }
        QStringList items;
        collectLoading(window_->contentItem(), items);
        if (!items.isEmpty()) {
            blockers.append(QStringLiteral("loading=[%1]").arg(items.join(u", ")));
        }
        qWarning("Smoke: still loading (%s)",
                 qPrintable(blockers.isEmpty() ? QStringLiteral("unknown")
                                               : blockers.join(u"; ")));
    }
    bool loaded(const QDeadlineTimer& deadline) {
        while (!idle()) {
            if (deadline.hasExpired()) {
                reportStillLoading();
                return false;
            }
            if (auto* ic = qmlEngine(window_)->incubationController();
                ic && ic->incubatingObjectCount() > 0) {
                ic->incubateFor(20);
            }
            pump(5);
        }
        return true;
    }
    static bool endless(const QNetworkReply& reply) {
        return reply.url().path().endsWith(u"/devices/me/events");
    }
    // 300 ms of animation, and the frame after them.
    void advance() {
        for (int step = 0; step < 6; ++step) {
            pump(0);
            animations_.step(50);
        }
        frame_ = window_->grabWindow();
        pump(0);
    }
    static void pump(int ms) {
        beat();
        discard();
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        if (ms > 0) {
            QEventLoop loop;
            QTimer::singleShot(ms, &loop, &QEventLoop::quit);
            loop.exec();
        }
    }

    QQuickWindow* window_;
    QNetworkAccessManager* network_;
    SteppedAnimations animations_;
    QImage frame_;
};
} // namespace animehub::app::smoke
