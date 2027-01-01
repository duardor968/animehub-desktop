#include "disk_requests.h"

#include "util/in_pool.h"

#include <QFileInfo>
#include <QSet>

#include <algorithm>
#include <utility>

namespace animehub::library {

namespace {

QSet<QString> foldersOf(const DiskRequests::Paths& paths) {
    QSet<QString> folders(paths.folders.cbegin(), paths.folders.cend());
    for (const auto& file : paths.files) {
        folders.insert(QFileInfo(file).path());
    }
    return folders;
}

} // namespace

DiskRequests::DiskRequests(std::function<Look(const Paths& paths)> look_at, Known known,
                           Patience patience, QObject* parent)
    : QObject(parent), look_at_(std::move(look_at)), known_(std::move(known)),
      patience_(std::move(patience)) {
    said_timer_.setSingleShot(true);
    connect(&said_timer_, &QTimer::timeout, this, &DiskRequests::tell);
}

bool DiskRequests::ask(Request request) {
    if (!request.who) {
        return true;
    }
    if (!request.what.isEmpty()) {
        waiting_.removeIf([&request](const Waiting& other) {
            return other.request.who == request.who && other.request.what == request.what;
        });
    }
    const bool in_line =
        !request.line.isEmpty() &&
        std::ranges::contains(waiting_, request.line, [](const auto& w) { return w.request.line; });
    connect(request.who, &QObject::destroyed, this, &DiskRequests::settle, Qt::UniqueConnection);
    Waiting waiting{.id = ++last_id_, .request = std::move(request)};
    waiting.since.start();
    if (!in_line && (waiting.request.paths.empty() || known_(waiting.request.paths))) {
        settle(); // it may have taken the place of one that waited
        run(waiting.request, [](const auto& act) {
            if (act) {
                act();
            }
            return true;
        });
        return true;
    }
    if (!in_line) {
        const bool patient = this->patient(waiting.request.paths);
        look(waiting);
        const auto left = kPatience - spent_;
        if (patient && left > std::chrono::nanoseconds::zero()) {
            if (spent_ == std::chrono::nanoseconds::zero()) {
                QTimer::singleShot(0, this, [this] { spent_ = {}; });
            }
            QElapsedTimer waited;
            waited.start();
            const bool answered = patience_(waiting.round->answered, left);
            spent_ += std::max(std::chrono::nanoseconds(1), waited.durationElapsed());
            if (answered) {
                if (waiting.round->found({})) {
                    settle(); // as above
                    run(waiting.request, waiting.round->found);
                    return true;
                }
                waiting.round.reset();
                look(waiting);
            }
        }
    }
    waiting_.append(std::move(waiting));
    settle();
    return false;
}

bool DiskRequests::waits(const QObject* who, const QString& what) const {
    return std::ranges::any_of(waiting_, [&](const Waiting& waiting) {
        return waiting.request.who == who && waiting.request.what == what;
    });
}

void DiskRequests::cancel(const QObject* who, const QString& what) {
    if (waiting_.removeIf([&](const Waiting& waiting) {
            return waiting.request.who == who && waiting.request.what == what;
        }) > 0) {
        settle();
    }
}

void DiskRequests::drop() {
    waiting_.clear();
    tell();
}

// One that has not answered yet is not waited for twice.
bool DiskRequests::patient(const Paths& paths) const {
    const auto folders = foldersOf(paths);
    return std::ranges::none_of(rounds_, [&folders](const std::weak_ptr<Round>& weak) {
        const auto round = weak.lock();
        return round && !round->done.load(std::memory_order_acquire) &&
               foldersOf(round->paths).intersects(folders);
    });
}

void DiskRequests::look(Waiting& waiting) {
    rounds_.removeIf([](const std::weak_ptr<Round>& weak) {
        const auto round = weak.lock();
        return !round || round->done.load(std::memory_order_acquire);
    });
    if (!waiting.request.paths.empty()) {
        for (const auto& weak : std::as_const(rounds_)) {
            if (const auto round = weak.lock(); round && round->paths == waiting.request.paths &&
                                                !round->done.load(std::memory_order_acquire)) {
                waiting.round = round;
                return;
            }
        }
    }
    waiting.round = std::make_shared<Round>();
    waiting.round->paths = waiting.request.paths;
    if (!waiting.request.paths.empty()) {
        rounds_.append(waiting.round);
    }
    util::inPool(
        this,
        [round = waiting.round, look = look_at_(waiting.request.paths)] {
            round->found = look();
            round->done.store(true, std::memory_order_release);
            round->answered.release();
            return round;
        },
        [this](const std::shared_ptr<Round>& round) { answer(round); });
}

void DiskRequests::answer(const std::shared_ptr<Round>& round) {
    rounds_.removeIf([&round](const std::weak_ptr<Round>& weak) {
        const auto live = weak.lock();
        return !live || live == round || live->done.load(std::memory_order_acquire);
    });
    QList<quint64> ready;
    for (const auto& waiting : std::as_const(waiting_)) {
        if (waiting.round == round) {
            ready.append(waiting.id);
        }
    }
    for (const auto id : std::as_const(ready)) {
        const auto waiting = std::ranges::find(waiting_, id, &Waiting::id);
        if (waiting == waiting_.end()) {
            continue; // the one before asked for something in its place
        }
        if (!waiting->request.who) {
            waiting_.erase(waiting);
            settle();
            continue;
        }
        if (!round->found({})) {
            waiting->round.reset();
            look(*waiting); // looked with outdated disk knowledge: ask again off-thread
            continue;
        }
        const auto request = std::move(waiting->request);
        waiting_.erase(waiting);
        run(request, round->found);
        settle();
    }
}

void DiskRequests::run(const Request& request, const Found& found) {
    found([&request] {
        if (!request.stands || request.stands()) {
            request.act();
        }
    });
}

void DiskRequests::settle() {
    waiting_.removeIf([](const Waiting& waiting) { return !waiting.request.who; });
    QSet<QString> lines;
    for (auto& waiting : waiting_) {
        const auto& line = waiting.request.line;
        if (line.isEmpty() || lines.contains(line)) {
            continue;
        }
        lines.insert(line);
        if (!waiting.round) {
            look(waiting); // now: what it finds is not of when it was asked for
        }
    }
    tell();
}

void DiskRequests::tell() {
    const auto first = std::ranges::find_if(waiting_, [](const Waiting& waiting) {
        return waiting.request.asked && (!waiting.request.stands || waiting.request.stands());
    });
    if (first == waiting_.end()) {
        said_timer_.stop();
        if (std::exchange(said_, false)) {
            emit awaited(false);
        }
        return;
    }
    if (said_) {
        return;
    }
    if (const auto left = kSaid - first->since.durationElapsed();
        left > std::chrono::nanoseconds::zero()) {
        said_timer_.start(std::chrono::ceil<std::chrono::milliseconds>(left));
        return;
    }
    said_ = true;
    emit awaited(true);
}

} // namespace animehub::library
