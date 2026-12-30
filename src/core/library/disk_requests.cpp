#include "disk_requests.h"

#include "util/file_names.h"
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
    if (!in_line && known_(waiting.request.paths)) {
        settle(); // it may have taken the place of one that waited
        run(waiting.request, [](const auto& act) { act(); });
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
                settle(); // as above
                run(waiting.request, waiting.round->found);
                return true;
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

void DiskRequests::drop() {
    waiting_.clear();
    tell();
}

// One that has not answered yet is not waited for twice.
bool DiskRequests::patient(const Paths& paths) const {
    const auto folders = foldersOf(paths);
    return std::ranges::none_of(waiting_, [&folders](const Waiting& waiting) {
        return waiting.round && foldersOf(waiting.round->paths).intersects(folders);
    });
}

void DiskRequests::look(Waiting& waiting) {
    const auto same = std::ranges::find_if(waiting_, [&waiting](const Waiting& other) {
        return other.round && other.round->paths == waiting.request.paths &&
               other.round->answered.available() == 0; // else it is given already, or of before
    });
    if (same != waiting_.end()) {
        waiting.round = same->round;
        return;
    }
    waiting.round = std::make_shared<Round>();
    waiting.round->paths = waiting.request.paths;
    util::inPool(
        this,
        [round = waiting.round, look = look_at_(waiting.request.paths)] {
            round->found = look();
            round->answered.release();
            return round;
        },
        [this](const std::shared_ptr<Round>& round) { answer(round); });
}

void DiskRequests::answer(const std::shared_ptr<Round>& round) {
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
    const auto first = std::ranges::find_if(
        waiting_, [](const Waiting& waiting) { return waiting.request.asked; });
    if (first == waiting_.end()) {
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
