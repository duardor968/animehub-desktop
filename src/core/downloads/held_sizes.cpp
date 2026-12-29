#include "held_sizes.h"

#include <algorithm>
#include <utility>

namespace animehub::downloads {

using namespace std::chrono_literals;

namespace {

constexpr qsizetype kMostNumbers = 50; // what the API takes in one request
constexpr auto kRetry = 60s;

// Of a server that did not give the size: whether the file is not there, or nobody answered.
struct Refusal {
    bool gone = false;
    bool unreachable = false;
};

Refusal refusalOf(const mega::ApiFailure& failure) {
    using Kind = mega::ApiFailure::Kind;
    return {.gone = failure.kind == Kind::NotFound || failure.kind == Kind::Blocked ||
                    failure.kind == Kind::Protocol,
            .unreachable = failure.kind == Kind::Network || failure.kind == Kind::Unavailable};
}

Refusal refusalOf(const pixeldrain::Failure& failure) {
    using Kind = pixeldrain::Failure::Kind;
    return {.gone = failure.kind == Kind::NotFound || failure.kind == Kind::Protocol,
            .unreachable = failure.kind == Kind::Network || failure.kind == Kind::Unavailable};
}

} // namespace

HeldSizes::HeldSizes(DownloadManager& manager, api::ApiClient& api, mega::Api& mega,
                     pixeldrain::Api& pixeldrain, QObject* parent)
    : QObject(parent), manager_(manager), api_(api), mega_(mega), pixeldrain_(pixeldrain) {
    retry_.setSingleShot(true);
    connect(&retry_, &QTimer::timeout, this, &HeldSizes::next);
    connect(&manager_, &DownloadManager::loaded, this, &HeldSizes::next);
    connect(&manager_, &DownloadManager::taskAdded, this, &HeldSizes::next);
    connect(&manager_, &DownloadManager::taskChanged, this, [this](qint64 id) {
        if (const auto task = manager_.task(id); !task || !task->held) {
            answers_.remove(id);
            links_.remove(id);
        } else if (answer(*task) == Answer::Pending) {
            next(); // held since
        }
    });
    connect(&manager_, &DownloadManager::taskRemoved, this, [this](qint64 id) {
        answers_.remove(id);
        links_.remove(id);
    });
}

void HeldSizes::setLooking(bool looking) {
    looking_ = looking;
    next();
}

HeldSizes::Answer HeldSizes::answer(const Task& task) const {
    return answers_.value(task.id, task.bytesTotal > 0 ? Answer::Sized : Answer::Pending);
}

void HeldSizes::lookAgain(const QList<qint64>& ids) {
    for (const auto id : ids) {
        if (const auto known = answers_.find(id); known != answers_.end()) {
            *known = Answer::Pending;
            again_.insert(id);
        }
    }
    retry_.stop();
    emit changed();
    next();
}

void HeldSizes::serversChanged() {
    stale_ = busy_;
    answers_.clear();
    links_.clear();
    // One whose size is known may have been only at a server that is off now.
    for (const auto& task : manager_.tasks()) {
        if (task.held && task.bytesTotal > 0) {
            answers_.insert(task.id, Answer::Pending);
        }
    }
    retry_.stop();
    emit changed();
    next();
}

bool HeldSizes::answered() {
    busy_ = false;
    return !std::exchange(stale_, false);
}

void HeldSizes::next() {
    if (!looking_ || busy_ || retry_.isActive() || !manager_.transfersEnabled()) {
        return;
    }
    QList<Task> pending; // of one series and audio
    for (const auto& task : manager_.tasks()) {
        if (!task.held || answer(task) != Answer::Pending) {
            continue;
        }
        if (const auto links = links_.constFind(task.id); links != links_.cend()) {
            const auto candidates = *links;
            links_.erase(links);
            busy_ = true;
            askSize(task.id, candidates, false);
            return;
        }
        if (pending.isEmpty() ||
            (pending.first().slug == task.slug && pending.first().audio == task.audio &&
             pending.size() < kMostNumbers)) {
            pending.append(task);
        }
    }
    if (!pending.isEmpty()) {
        ask(pending);
    }
}

void HeldSizes::ask(const QList<Task>& tasks) {
    const auto settings = manager_.settings();
    api::ResolveRequest request{.audio = tasks.first().audio, .providers = settings.providers};
    for (const auto& task : tasks) {
        request.episodeNumbers.append(task.number);
        request.refresh = again_.remove(task.id) || request.refresh;
    }
    if (request.providers.isEmpty()) {
        for (const auto& task : tasks) {
            answers_.insert(task.id, Answer::Missing);
        }
        emit changed();
        return;
    }
    busy_ = true;
    api_.resolve(tasks.first().slug, request, this,
                 [this, tasks, request](const api::Result<api::Resolution>& result) {
                     if (!answered()) {
                         next();
                         return;
                     }
                     using Kind = api::ApiError::Kind;
                     if (!result && result.error().kind != Kind::NotFound &&
                         result.error().kind != Kind::Contract) {
                         waitABit(std::max(kRetry, result.error().retryAfter));
                         return;
                     }
                     offline_ = false;
                     for (const auto& task : tasks) {
                         if (!manager_.task(task.id).value_or(Task{}).held) {
                             continue; // started or taken out since
                         }
                         // In the order the person gives the servers.
                         QList<api::ResolvedLink> links;
                         for (const auto provider : request.providers) {
                             if (!result) {
                                 break;
                             }
                             for (const auto& episode : result->value.episodes) {
                                 if (episode.episodeNumber == task.number) {
                                     std::ranges::copy_if(episode.links, std::back_inserter(links),
                                                          [&](const auto& link) {
                                                              return link.provider == provider;
                                                          });
                                 }
                             }
                         }
                         if (links.isEmpty()) {
                             answers_.insert(task.id, Answer::Missing);
                         } else {
                             links_.insert(task.id, links);
                         }
                     }
                     emit changed();
                     next();
                 });
}

void HeldSizes::askSize(qint64 id, QList<api::ResolvedLink> links, bool unsized) {
    if (links.isEmpty()) {
        settle(id, unsized ? Answer::Unsized : Answer::Missing);
        return;
    }
    const auto link = links.takeFirst();
    const auto sized = [this, id](qint64 size) {
        manager_.noteSize(id, size);
        settle(id, Answer::Sized);
    };
    const auto failed = [this, id, link, links, unsized](const Refusal& refusal) {
        if (refusal.unreachable) {
            if (!answered()) {
                next();
                return;
            }
            links_.insert(id, QList{link} + links);
            waitABit(kRetry);
            return;
        }
        askSize(id, links, unsized || !refusal.gone);
    };
    if (link.provider == api::Provider::Mega) {
        if (const auto file = mega::parseFileLink(link.url)) {
            mega_.file(*file, this, [sized, failed](const auto& answer) {
                answer ? sized(answer->size) : failed(refusalOf(answer.error()));
            });
            return;
        }
    } else if (link.provider == api::Provider::Pixeldrain) {
        if (const auto file = pixeldrain::fileId(link.url)) {
            pixeldrain_.info(*file, this, [sized, failed](const auto& answer) {
                answer ? sized(answer->size) : failed(refusalOf(answer.error()));
            });
            return;
        }
    } else if (link.provider == api::Provider::TransferIt) {
        if (const auto transfer = mega::parseTransferLink(link.url)) {
            mega_.transfer(*transfer, this, [sized, failed](const auto& answer) {
                answer ? sized(answer->file.size) : failed(refusalOf(answer.error()));
            });
            return;
        }
    } else {
        // Only JDownloader downloads from it, and it takes the link once it starts.
        askSize(id, links, true);
        return;
    }
    askSize(id, links, unsized);
}

void HeldSizes::settle(qint64 id, Answer answer) {
    const bool counts = answered();
    offline_ = false;
    if (const auto task = manager_.task(id); task && task->held) {
        if (!counts) {
            answers_.insert(id, Answer::Pending); // also with the size it gave
        } else if (task->bytesTotal > 0 && answer != Answer::Missing) {
            answers_.remove(id);
        } else {
            answers_.insert(id, answer);
        }
    }
    emit changed();
    next();
}

void HeldSizes::waitABit(std::chrono::seconds time) {
    offline_ = true;
    retry_.start(time);
    emit changed();
}

} // namespace animehub::downloads
