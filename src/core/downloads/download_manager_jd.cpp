#include "download_manager.h"
#include "util/file_names.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QUuid>

#include <algorithm>

namespace animehub::downloads {
using namespace Qt::StringLiterals;

namespace {

using namespace std::chrono_literals;

// A JDownloader that AnimeHub started is looked at every `Services::jdStartPoll` until its API
// opens. It is started up to this many times for one hand-over (`Services::jdLaunchWait` apart):
// one that was updating itself restarts meanwhile, and a start while it runs does nothing, as it
// allows one instance.
constexpr int kJdLaunches = 3;
// Consecutive protocol errors from an online JDownloader before giving up on a silent cancel.
constexpr int kMaxPendingJdProtocolFailures = 3;
// Abandoned pending cancels for uninstalled/permanent-offline JDownloader targets expire after
// 30 days instead of polling indefinitely across months.
constexpr std::chrono::days kPendingJdCancelTtl{30};

bool isJdOfflineFailure(myjd::Failure failure) {
    switch (failure) {
    case myjd::Failure::DeviceOffline:
    case myjd::Failure::WrongCredentials:
    case myjd::Failure::EmailNotConfirmed:
    case myjd::Failure::Network:
        return true;
    case myjd::Failure::Busy:
    case myjd::Failure::Protocol:
        return false;
    }
    return false;
}

qint64 pendingJdBackoffMs(std::chrono::milliseconds poll_interval, int failures) {
    const qint64 base = std::max<qint64>(1, poll_interval.count());
    const qint64 mult = 1LL << std::clamp(failures - 1, 0, 6);
    return std::min(base * mult, base * 60);
}

// The folder JDownloader downloaded into goes once its videos have left it, but only if nothing
// else is in it: whatever stays (an archive, a file AnimeHub does not know) keeps it, untouched.
void removeStaging(const QString& path) {
    if (isLink(path)) {
        return; // the person's
    }
    QStringList folders;
    QStringList left;
    QDirIterator it(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const auto entry = it.nextFileInfo();
        if (entry.isDir() && !entry.isSymLink() && !entry.isJunction()) {
            folders.append(entry.absoluteFilePath());
        } else {
            left.append(entry.absoluteFilePath());
        }
    }
    if (!left.isEmpty()) {
        qWarning("download queue: kept %s, it still holds %s", qPrintable(path),
                 qPrintable(left.join(u", ")));
        return;
    }
    // Inner folders first: a folder's path is longer than its parent's.
    std::ranges::sort(folders, std::ranges::greater{}, &QString::size);
    folders.append(path);
    for (const auto& folder : folders) {
        if (!QDir().rmdir(folder)) {
            qWarning("download queue: could not remove the empty folder %s", qPrintable(folder));
            return;
        }
    }
}

} // namespace

void DownloadManager::jdRequest(qint64 id, const QString& path, const QJsonArray& params,
                                myjd::Client::Callback<QJsonValue> done) {
    if (!transfers_enabled_)
        return;
    if ((path.endsWith(u"/forceDownload") || path.endsWith(u"/removeLinks") ||
         path.endsWith(u"/moveToDownloadlist")) &&
        (params.size() != 2 || params.first().toArray().isEmpty() ||
         !params.last().toArray().isEmpty())) {
        fail(id, TaskIssue::Engine, u"No se pudo identificar esta descarga en JDownloader."_s);
        return;
    }
    const auto task_it = tasks_.constFind(id);
    if (task_it == tasks_.cend())
        return;
    const auto generation = live_[id].generation;
    jd::request(
        jd_network_, services_.myJDownloader, *task_it, path, params, this,
        [this, id, generation, path, params, done](const auto& result) {
            if (stopping_ || !tasks_.contains(id) || !live_.contains(id) ||
                live_[id].generation != generation ||
                (!tasks_[id].active() && !tasks_[id].beingCancelled()))
                return;
            live_[id].jdBusy = false;
            if (tasks_[id].enginePhase == u"cancel_requested" && tasks_[id].engineJobId > 0) {
                if (!result && tasks_[id].again == Again::No &&
                    isJdOfflineFailure(result.error())) {
                    deferTargetJdCancels(targetOf(tasks_[id]));
                    return;
                }
                tasks_[id].enginePhase = u"cancelling"_s;
                store(tasks_[id]);
                pollJd(id);
                return;
            }
            if (!result) {
                const auto failure = result.error();
                if (tasks_[id].beingCancelled() && tasks_[id].engineJobId > 0 &&
                    tasks_[id].again == Again::No && isJdOfflineFailure(failure)) {
                    deferTargetJdCancels(targetOf(tasks_[id]));
                    return;
                }
                // A closed local JDownloader is started, in the tray, for the hand-over.
                if (tasks_[id].engineJobId <= 0 && !tasks_[id].beingCancelled() &&
                    failure == myjd::Failure::DeviceOffline &&
                    tasks_[id].engine == DownloadEngine::JDownloaderLocal &&
                    services_.launchJDownloader && live_[id].jdLaunches == 0) {
                    launchJd(id, path, params, done);
                    return;
                }
                if (tasks_[id].engineJobId <= 0 && (failure == myjd::Failure::DeviceOffline ||
                                                    failure == myjd::Failure::WrongCredentials ||
                                                    failure == myjd::Failure::EmailNotConfirmed)) {
                    unreachedJd(id, failure);
                    return;
                }
                // Never clear submission/job/IDs on disconnect: reconnect reconciles the same job.
                retryLater(
                    id, TaskIssue::Engine,
                    u"JDownloader no está disponible. Se retomará el seguimiento al reconectar."_s);
                return;
            }
            const auto target = targetOf(tasks_[id]);
            done(result);
            if (!stopping_ && !pending_jd_cancels_.isEmpty()) {
                retryPendingJdCancelsFor(target);
            }
        });
}

void DownloadManager::launchJd(qint64 id, const QString& path, const QJsonArray& params,
                               myjd::Client::Callback<QJsonValue> done) {
    auto& live = live_[id];
    ++live.jdLaunches;
    if (!services_.launchJDownloader()) {
        live.jdBusy = false;
        unreachedJd(id, myjd::Failure::DeviceOffline);
        return;
    }
    if (tasks_[id].enginePhase != u"launching") {
        tasks_[id].enginePhase = u"launching"_s;
        store(tasks_[id]);
    }
    live.jdBusy = true;
    awaitJd(id, live.generation, currentUtcTime().addMSecs(services_.jdLaunchWait.count()), path,
            params, std::move(done));
}

void DownloadManager::awaitJd(qint64 id, quint64 generation, QDateTime deadline,
                              const QString& path, const QJsonArray& params,
                              myjd::Client::Callback<QJsonValue> done) {
    const auto current = [this, id, generation] {
        return !stopping_ && tasks_.contains(id) && live_.contains(id) &&
               live_[id].generation == generation && tasks_[id].active();
    };
    const auto poll =
        std::min<std::chrono::milliseconds>(services_.jdStartPoll, services_.jdLaunchWait);
    QTimer::singleShot(poll, this, [=, this] {
        if (!current())
            return;
        if (tasks_[id].enginePhase == u"cancel_requested") {
            live_[id].jdBusy = false;
            unreachedJd(id, myjd::Failure::DeviceOffline); // nothing reached it: cancelled
            return;
        }
        jd::request(jd_network_, services_.myJDownloader, tasks_[id], u"/jd/version"_s, {}, this,
                    [=, this](const auto& answer) {
                        if (!current())
                            return;
                        if (answer) {
                            jdRequest(id, path, params, done);
                            return;
                        }
                        if (currentUtcTime() >= deadline) {
                            if (live_[id].jdLaunches < kJdLaunches) {
                                launchJd(id, path, params, done);
                                return;
                            }
                            live_[id].jdBusy = false;
                            unreachedJd(id, myjd::Failure::DeviceOffline);
                            return;
                        }
                        awaitJd(id, generation, deadline, path, params, done);
                    });
    });
}

void DownloadManager::releaseJd(qint64 id) {
    auto& task = tasks_[id];
    task.engineSubmission.clear();
    task.engineJobId = 0;
    task.engineLinkIds.clear();
    task.enginePhase.clear();
}

void DownloadManager::unreachedJd(qint64 id, myjd::Failure failure) {
    auto& task = tasks_[id];
    const QString destination = task.engineDestination;
    const bool given_up = task.enginePhase == u"cancel_requested";
    releaseJd(id);
    if (given_up) {
        cancelled(id);
        dropStagingIfUnused(destination);
        return;
    }
    // MEGA's quota sent it there: without JDownloader it goes on with AnimeHub's own servers,
    // or waits for MEGA.
    if (task.detour == TaskIssue::Quota) {
        task.engine = DownloadEngine::Native;
        task.engineEndpoint.clear();
        task.engineDevice.clear();
        task.engineDestination.clear();
        task.provider.reset();
        task.jdUnreachable = true;
        task.state = TaskState::Queued;
        dropStagingIfUnused(destination);
        store(task);
        pump();
        return;
    }
    fail(id, TaskIssue::Engine,
         task.engine == DownloadEngine::JDownloaderLocal
             ? u"JDownloader no responde en este equipo. Activa su API local o usa MyJDownloader."_s
         : failure == myjd::Failure::DeviceOffline
             ? u"JDownloader no está conectado a MyJDownloader en ese equipo. Ábrelo allí o "
               u"elige otro equipo en Ajustes."_s
             : u"Conecta tu cuenta de MyJDownloader en Ajustes."_s);
}

void DownloadManager::dropStaging(qint64 id) {
    const auto it = tasks_.constFind(id);
    if (it == tasks_.cend() || it->engineDestination.isEmpty() || stopping_) {
        return;
    }
    const QString destination = it->engineDestination;
    const QString parent =
        QFileInfo(QDir::cleanPath(QDir::fromNativeSeparators(destination))).path();
    if (parent.isEmpty()) {
        return;
    }
    disks_.requests().ask(
        {.who = this, .paths = {.folders = {parent}}, .act = [this, id, destination, parent] {
             disks_.lookAgain();
             if (stopping_ || isAway(disks_.folder(parent)) || stagingInUse(destination, id)) {
                 return;
             }
             if (const auto current = tasks_.constFind(id);
                 current != tasks_.cend() && !current->beingCancelled() &&
                 current->state != TaskState::Cancelled && current->state != TaskState::Failed &&
                 current->state != TaskState::Completed &&
                 QDir::cleanPath(QDir::fromNativeSeparators(current->engineDestination))
                         .compare(QDir::cleanPath(QDir::fromNativeSeparators(destination)),
                                  util::kPathCase) == 0) {
                 return;
             }
             if (QFileInfo(destination).isDir()) {
                 removeStaging(destination);
             }
         }});
}

bool DownloadManager::stagingInUse(const QString& destination, qint64 exclude_id) const {
    if (destination.isEmpty()) {
        return false;
    }
    const auto target = QDir::cleanPath(QDir::fromNativeSeparators(destination));
    const auto matches = [&target](const QString& other) {
        return !other.isEmpty() && QDir::cleanPath(QDir::fromNativeSeparators(other))
                                           .compare(target, util::kPathCase) == 0;
    };
    for (const auto& task : std::as_const(tasks_)) {
        if (task.id != exclude_id && task.state != TaskState::Completed &&
            task.state != TaskState::Cancelled && matches(task.engineDestination)) {
            return true;
        }
    }
    for (const auto& entry : std::as_const(pending_jd_cancels_)) {
        if (matches(entry.item.engineDestination)) {
            return true;
        }
    }
    return false;
}

void DownloadManager::dropStagingIfUnused(const QString& destination) {
    if (destination.isEmpty() || stopping_ || stagingInUse(destination)) {
        return;
    }
    const QString parent =
        QFileInfo(QDir::cleanPath(QDir::fromNativeSeparators(destination))).path();
    if (parent.isEmpty()) {
        return;
    }
    disks_.requests().ask(
        {.who = this, .paths = {.folders = {parent}}, .act = [this, destination, parent] {
             disks_.lookAgain();
             if (stopping_ || stagingInUse(destination) || isAway(disks_.folder(parent))) {
                 return;
             }
             if (QFileInfo(destination).isDir()) {
                 removeStaging(destination);
             }
         }});
}

void DownloadManager::submitJd(qint64 id, const QList<api::ResolvedLink>& links) {
    const auto& destination = tasks_[id].engineDestination;
    onceItsDiskAnswers(
        id, u"hand over"_s, [this, id, links] { handOver(id, links); },
        destination.isEmpty() ? QStringList{} : QStringList{destination});
}

void DownloadManager::handOver(qint64 id, const QList<api::ResolvedLink>& links) {
    auto& task = tasks_[id];
    live_[id].jdLaunches = 0; // each hand-over may start JDownloader again
    if (links.isEmpty()) {
        fail(id, TaskIssue::NoSource);
        return;
    }
    if ((task.engine == DownloadEngine::JDownloaderLocal &&
         !jd::isLocalEndpoint(QUrl(task.engineEndpoint))) ||
        (task.engine == DownloadEngine::JDownloaderCloud && task.engineDevice.isEmpty())) {
        fail(
            id, TaskIssue::Engine,
            u"Configura JDownloader en este equipo o conecta tu cuenta de MyJDownloader en Ajustes."_s);
        return;
    }
    if (leftWithItsDisk(id)) {
        return;
    }
    if (!disks().make(task.engineDestination)) {
        fail(id, TaskIssue::Storage);
        return;
    }
    task.engineSubmission = QUuid::createUuid().toString(QUuid::WithoutBraces);
    task.enginePhase = u"submitting"_s;
    task.provider = links.first().provider;
    QStringList urls;
    for (const auto& link : links)
        urls.append(link.url.toString(QUrl::FullyEncoded));
    // Write-ahead intent: an uncertain addLinks response must never cause a duplicate add. It waits
    // for a lock to end: without it the episode fails.
    if (!write({.changed = {task}}, true)) {
        task.engineSubmission.clear();
        fail(id, TaskIssue::Storage);
        return;
    }
    live_[id].jdBusy = true;
    jdRequest(
        id, u"/linkgrabberv2/addLinks"_s,
        {QJsonObject{{u"links"_s, urls.join(u'\n')},
                     {u"packageName"_s, u"AnimeHub-"_s + task.engineSubmission},
                     {u"destinationFolder"_s, QDir::toNativeSeparators(task.engineDestination)},
                     {u"assignJobID"_s, true},
                     {u"autostart"_s, false},
                     {u"autoExtract"_s, true},
                     {u"overwritePackagizerRules"_s, true}}},
        [this, id](const auto& result) {
            auto& task = tasks_[id];
            task.engineJobId = result->toObject().value(u"id").toInteger();
            if (task.engineJobId <= 0) {
                fail(
                    id, TaskIssue::Engine,
                    u"JDownloader no confirmó la descarga. No se volverá a enviar automáticamente."_s);
                return;
            }
            task.enginePhase =
                task.enginePhase == u"cancel_requested" ? u"cancelling"_s : u"collecting"_s;
            task.state = TaskState::Downloading;
            store(task);
            if (task.beingCancelled()) {
                pollJd(id);
            }
            pump();
        });
}

void DownloadManager::pollJd(qint64 id) {
    auto& task = tasks_[id];
    if (live_[id].jdBusy || stopping_)
        return;
    if (task.engineJobId <= 0) {
        fail(
            id, TaskIssue::Engine,
            u"La descarga en JDownloader quedó sin confirmar. Revísala en JDownloader antes de volver a enviarla."_s);
        return;
    }
    if (task.beingCancelled()) {
        live_[id].jdBusy = true;
        jdRequest(id, u"/linkgrabberv2/abort"_s, {task.engineJobId},
                  [this, id](const auto&) { cancelJd(id); });
        return;
    }
    live_[id].jdBusy = true;
    QJsonObject query{{u"jobUUIDs"_s, QJsonArray{task.engineJobId}},
                      {u"maxResults"_s, -1},
                      {u"bytesLoaded"_s, true},
                      {u"bytesTotal"_s, true},
                      {u"finished"_s, true},
                      {u"running"_s, true},
                      {u"speed"_s, true},
                      {u"extractionStatus"_s, true},
                      {u"status"_s, true}};
    jdRequest(id, u"/downloadsV2/queryLinks"_s, {query}, [this, id](const auto& result) {
        if (!result->isArray()) {
            fail(id, TaskIssue::Engine);
            return;
        }
        const auto links = result->toArray();
        if (links.isEmpty()) {
            collectJd(id);
        } else {
            if (tasks_[id].enginePhase == u"moving" || tasks_[id].enginePhase == u"starting") {
                live_[id].jdBusy = true;
                jdRequest(id, u"/downloadsV2/forceDownload"_s,
                          {jd::ids(tasks_[id].engineLinkIds), QJsonArray{}},
                          [this, id](const auto&) {
                              tasks_[id].enginePhase = u"transferring"_s;
                              store(tasks_[id]);
                          });
                return;
            }
            observeJd(id, links);
        }
    });
}

void DownloadManager::cancelJd(qint64 id, bool collector) {
    live_[id].jdBusy = true;
    const auto prefix = collector ? u"/linkgrabberv2/"_s : u"/downloadsV2/"_s;
    jdRequest(
        id, prefix + u"queryLinks"_s,
        {QJsonObject{{u"jobUUIDs"_s, QJsonArray{tasks_[id].engineJobId}}, {u"maxResults"_s, -1}}},
        [this, id, collector, prefix](const auto& result) {
            if (!result->isArray()) {
                fail(id, TaskIssue::Engine);
                return;
            }
            QList<qint64> owned;
            for (const auto& item : result->toArray()) {
                const auto uuid = item.toObject().value(u"uuid").toInteger();
                if (uuid <= 0) {
                    fail(id, TaskIssue::Engine);
                    return;
                }
                owned.append(uuid);
            }
            const auto finish = [this, id, collector](const auto&) {
                if (!collector) {
                    cancelJd(id, true);
                    return;
                }
                dropStaging(id);
                tasks_[id].enginePhase = u"cancelled"_s;
                cancelled(id);
            };
            if (owned.isEmpty()) {
                finish(QJsonValue());
                return;
            }
            live_[id].jdBusy = true;
            jdRequest(id, prefix + u"removeLinks"_s, {jd::ids(owned), QJsonArray{}}, finish);
        });
}

void DownloadManager::collectJd(qint64 id) {
    live_[id].jdBusy = true;
    jdRequest(id, u"/linkgrabberv2/queryLinkCrawlerJobs"_s,
              {QJsonObject{{u"jobIds"_s, QJsonArray{tasks_[id].engineJobId}},
                           {u"collectorInfo"_s, true}}},
              [this, id](const auto& result) {
                  if (!result->isArray()) {
                      fail(id, TaskIssue::Engine);
                      return;
                  }
                  for (const auto& item : result->toArray()) {
                      const auto job = item.toObject();
                      if (job.value(u"jobId").toInteger() != tasks_[id].engineJobId)
                          continue;
                      if (job.value(u"crawling").toBool() || job.value(u"checking").toBool())
                          return;
                  }
                  live_[id].jdBusy = true;
                  jdRequest(id, u"/linkgrabberv2/queryLinks"_s,
                            {QJsonObject{{u"jobUUIDs"_s, QJsonArray{tasks_[id].engineJobId}},
                                         {u"maxResults"_s, -1},
                                         {u"availability"_s, true},
                                         {u"bytesTotal"_s, true}}},
                            [this, id](const auto& answer) {
                                if (!answer->isArray()) {
                                    fail(id, TaskIssue::Engine);
                                    return;
                                }
                                keepMirrors(id, answer->toArray());
                            });
              });
}

void DownloadManager::keepMirrors(qint64 id, QJsonArray links) {
    QList<QJsonObject> online;
    QList<qint64> drop;
    for (const auto& item : links) {
        const auto link = item.toObject();
        const auto uuid = link.value(u"uuid").toInteger();
        if (uuid <= 0) {
            fail(id, TaskIssue::Engine);
            return;
        }
        if (link.value(u"availability").toString() == u"OFFLINE")
            drop.append(uuid);
        else
            online.append(link);
    }
    if (online.isEmpty()) {
        if (!drop.isEmpty()) {
            fail(id, TaskIssue::SourceRemoved);
            return;
        }
        // Missing IDs are not completion, even if JD purged its history. Nor is there anything
        // left in JDownloader to wait for: the task lets the job go, so a retry hands the
        // episode over again.
        const auto detail = tasks_[id].engineLinkIds.isEmpty()
                                ? u"JDownloader no encontró ningún archivo en el enlace."_s
                                : u"JDownloader ya no tiene los archivos de este episodio."_s;
        releaseJd(id);
        fail(id, TaskIssue::SourceRemoved, detail);
        return;
    }
    // JDownloader takes links of one package with the same name (and size, when known) as
    // mirrors and downloads one. The first server's file names them; a file of another size is
    // another video and leaves.
    const auto name = online.first().value(u"name").toString();
    const auto size = online.first().value(u"bytesTotal").toInteger();
    QList<qint64> keep;
    QList<std::pair<qint64, QString>> renames;
    for (const auto& link : online) {
        const auto uuid = link.value(u"uuid").toInteger();
        const auto bytes = link.value(u"bytesTotal").toInteger();
        if (size > 0 && bytes > 0 && bytes != size) {
            drop.append(uuid);
            continue;
        }
        keep.append(uuid);
        if (!name.isEmpty() && link.value(u"name").toString().compare(name, Qt::CaseInsensitive))
            renames.append({uuid, name});
    }
    auto& task = tasks_[id];
    task.engineLinkIds = keep;
    task.enginePhase = u"moving"_s;
    store(task);
    prepareJd(id, drop, renames);
}

void DownloadManager::prepareJd(qint64 id, QList<qint64> drop,
                                QList<std::pair<qint64, QString>> renames) {
    live_[id].jdBusy = true;
    if (!drop.isEmpty()) {
        jdRequest(id, u"/linkgrabberv2/removeLinks"_s, {jd::ids(drop), QJsonArray{}},
                  [this, id, renames](const auto&) { prepareJd(id, {}, renames); });
        return;
    }
    if (!renames.isEmpty()) {
        const auto [uuid, name] = renames.takeFirst();
        jdRequest(id, u"/linkgrabberv2/renameLink"_s, {uuid, name},
                  [this, id, renames](const auto&) { prepareJd(id, {}, renames); });
        return;
    }
    jdRequest(id, u"/linkgrabberv2/moveToDownloadlist"_s,
              {jd::ids(tasks_[id].engineLinkIds), QJsonArray{}}, [this, id](const auto&) {
                  tasks_[id].enginePhase = u"starting"_s;
                  store(tasks_[id]);
                  live_[id].jdBusy = true;
                  jdRequest(id, u"/downloadsV2/forceDownload"_s,
                            {jd::ids(tasks_[id].engineLinkIds), QJsonArray{}},
                            [this, id](const auto&) {
                                tasks_[id].enginePhase = u"transferring"_s;
                                store(tasks_[id]);
                            });
              });
}

void DownloadManager::observeJd(qint64 id, const QJsonArray& links) {
    auto& task = tasks_[id];
    QList<qint64> received;
    bool finished = true;
    bool extracting = false;
    bool running = false;
    qint64 total = 0, done = 0, speed = 0;
    // Mirrors share a name and only one moves bytes: each file counts once, by its furthest link.
    QHash<QString, std::pair<qint64, qint64>> mirrors;
    for (const auto& item : links) {
        const auto link = item.toObject();
        const auto uuid = link.value(u"uuid").toInteger();
        if (uuid <= 0) {
            fail(id, TaskIssue::Engine);
            return;
        }
        if (!task.engineLinkIds.isEmpty() && !task.engineLinkIds.contains(uuid))
            continue;
        received.append(uuid);
        finished = finished && link.value(u"finished").toBool(false);
        running = running || link.value(u"running").toBool(false);
        const auto extraction = link.value(u"extractionStatus").toString();
        if (extraction.contains(u"ERROR") || extraction.contains(u"FAILED")) {
            fail(id, TaskIssue::Integrity, u"JDownloader no pudo extraer el archivo."_s);
            return;
        }
        extracting = extracting || (!extraction.isEmpty() && extraction != u"SUCCESSFUL");
        auto& file = mirrors[link.value(u"name").toString().toLower()];
        if (const auto loaded = link.value(u"bytesLoaded").toInteger(); loaded >= file.first)
            file = {loaded, link.value(u"bytesTotal").toInteger()};
        speed += link.value(u"speed").toInteger();
    }
    for (const auto& [loaded, size] : std::as_const(mirrors)) {
        done += loaded;
        total += size;
    }
    if (received.isEmpty() ||
        (!task.engineLinkIds.isEmpty() && received.size() != task.engineLinkIds.size())) {
        if (task.enginePhase != u"waiting") {
            task.enginePhase = u"waiting"_s;
            store(task);
        }
        return;
    }
    const bool links_changed = task.engineLinkIds.isEmpty();
    if (links_changed)
        task.engineLinkIds = received;
    const auto next_phase = extracting ? u"extracting"_s
                            : running  ? u"transferring"_s
                                       : u"waiting"_s;
    const bool persisted_changed = links_changed || task.bytesDone != done ||
                                   task.bytesTotal != total || task.enginePhase != next_phase;
    const bool speed_changed = task.bytesPerSecond != speed;
    task.bytesDone = done;
    task.bytesTotal = total;
    task.bytesPerSecond = speed;
    task.enginePhase = next_phase;
    if (persisted_changed) {
        store(task);
    } else if (speed_changed) {
        emit taskChanged(id);
    }
    if (finished && !running && !extracting) {
        onceItsDiskAnswers(id, u"finish"_s, [this, id] { takeFromJd(id); });
    }
}

void DownloadManager::takeFromJd(qint64 id) {
    if (leftWithItsDisk(id)) { // what JDownloader left is on it, or on whatever has its place
        return;
    }
    auto& task = tasks_[id];
    const auto files = jd::verifiedMedia(task.engineDestination);
    if (files.isEmpty()) {
        fail(id, TaskIssue::Storage, u"JDownloader terminó, pero no dejó ningún vídeo."_s);
        return;
    }
    // Move only verified media after JD has closed the transfer and extractor. The
    // receipt and staging bytes survive failures; retry must reconcile the same job.
    const QFileInfo staging(task.engineDestination);
    const auto real = util::realPath(task.engineDestination);
    if (real.isEmpty() ||
        real.compare(util::withSlash(util::realPath(staging.absolutePath())) + staging.fileName(),
                     util::kPathCase) != 0) {
        fail(id, TaskIssue::Storage,
             u"La carpeta de JDownloader lleva fuera de la carpeta de descargas."_s);
        return;
    }
    // The library could not record them now: they stay in place until the next look.
    if (!services_.repository.canWrite()) {
        return;
    }
    struct MovedFile {
        QString source;
        QString destination;
        qint64 size = 0;
    };
    QList<MovedFile> moved;
    moved.reserve(files.size());
    const auto rollbackMoves = [&moved]() {
        bool all_restored = true;
        for (qsizetype i = moved.size() - 1; i >= 0; --i) {
            if (!QFile::rename(moved[i].destination, moved[i].source)) {
                all_restored = false;
            }
        }
        return all_restored;
    };
    for (const auto& path : files) {
        const auto destination =
            util::uniquePath(task.targetPath + u'.' + QFileInfo(path).suffix());
        if (destination.isEmpty() || !QDir().mkpath(QFileInfo(destination).absolutePath()) ||
            !QFile::rename(path, destination)) {
            const bool restored = rollbackMoves();
            fail(id, TaskIssue::Storage,
                 restored ? u"No se pudo mover el vídeo terminado a su carpeta."_s
                          : u"No se pudo mover el vídeo terminado a su carpeta; parte está en "_s +
                                QDir::toNativeSeparators(moved.first().destination));
            return;
        }
        moved.append(
            {.source = path, .destination = destination, .size = QFileInfo(destination).size()});
    }
    QList<QString> registered;
    registered.reserve(moved.size());
    for (const auto& file : moved) {
        if (auto recorded = services_.library.setEpisodeFile(task.slug, task.number,
                                                             file.destination, file.size);
            !recorded) {
            qWarning("library: %s", qPrintable(recorded.error().message));
            for (const auto& dest : registered) {
                (void)services_.library.removeEpisodeFile(task.slug, task.number, dest);
            }
            const bool restored = rollbackMoves();
            fail(id, TaskIssue::Storage,
                 restored ? u"No se pudo guardar el vídeo en la biblioteca."_s
                          : u"No se pudo guardar el vídeo en la biblioteca; está en "_s +
                                QDir::toNativeSeparators(moved.first().destination));
            return;
        }
        registered.append(file.destination);
    }
    removeStaging(task.engineDestination);
    task.enginePhase = u"completed"_s;
    complete(id, moved.first().destination, true);
}

DownloadManager::PendingJdKey DownloadManager::keyOf(const PendingJdCancel& item) {
    return {.engine = item.engine,
            .endpoint = item.engineEndpoint,
            .device = item.engineDevice,
            .jobId = item.engineJobId};
}

DownloadManager::PendingJdTarget DownloadManager::targetOf(const PendingJdCancel& item) {
    return {.engine = item.engine, .endpoint = item.engineEndpoint, .device = item.engineDevice};
}

DownloadManager::PendingJdTarget DownloadManager::targetOf(const Task& task) {
    return {.engine = task.engine, .endpoint = task.engineEndpoint, .device = task.engineDevice};
}

bool DownloadManager::isValidPendingJdTarget(const PendingJdCancel& item) {
    if (item.engineJobId <= 0) {
        return false;
    }
    if (item.engine == DownloadEngine::JDownloaderLocal) {
        return jd::isLocalEndpoint(QUrl(item.engineEndpoint));
    }
    if (item.engine == DownloadEngine::JDownloaderCloud) {
        return !item.engineDevice.isEmpty();
    }
    return false;
}

bool DownloadManager::isExpiredPendingJdCancel(const PendingJdCancel& item, const QDateTime& now) {
    return item.createdAt.isValid() &&
           item.createdAt.msecsTo(now) >=
               std::chrono::duration_cast<std::chrono::milliseconds>(kPendingJdCancelTtl).count();
}

PendingJdCancel DownloadManager::pendingCancelFrom(const Task& task, const QDateTime& now) const {
    return {.engine = task.engine,
            .engineEndpoint = task.engineEndpoint,
            .engineDevice = task.engineDevice,
            .engineJobId = task.engineJobId,
            .engineDestination = task.engineDestination,
            .createdAt = now};
}

int DownloadManager::pendingJdCancelCount() const {
    return static_cast<int>(pending_jd_cancels_.size());
}

void DownloadManager::retryPendingJdCancels() {
    if (!transfers_enabled_ || stopping_ || pending_jd_cancels_.isEmpty()) {
        return;
    }
    bool matched = false;
    for (auto& entry : pending_jd_cancels_) {
        if (entry.protocolFailures == 0) {
            entry.failures = 0;
            entry.nextAttemptAt = {};
            matched = true;
        }
    }
    if (matched) {
        drainPendingJdCancels();
    }
}

void DownloadManager::retryPendingJdCancelsFor(const PendingJdTarget& target) {
    if (!transfers_enabled_ || stopping_ || pending_jd_cancels_.isEmpty()) {
        return;
    }
    bool matched = false;
    for (auto& entry : pending_jd_cancels_) {
        if (targetOf(entry.item) == target && entry.protocolFailures == 0) {
            entry.failures = 0;
            entry.nextAttemptAt = {};
            matched = true;
        }
    }
    if (matched) {
        drainPendingJdCancels();
    }
}

void DownloadManager::deferTargetJdCancels(const PendingJdTarget& target) {
    if (!transfers_enabled_ || stopping_) {
        return;
    }
    const auto now = currentUtcTime();
    const auto backoff = [this](int failures) {
        return pendingJdBackoffMs(services_.jdPollInterval, failures);
    };

    QueueWrite changes;
    QList<Task> restore_after;
    bool notify = false;

    for (auto& entry : pending_jd_cancels_) {
        if (targetOf(entry.item) != target) {
            continue;
        }
        if (std::exchange(entry.notifyIfOffline, false)) {
            notify = true;
        }
        ++entry.failures;
        entry.nextAttemptAt = now.addMSecs(backoff(entry.failures));
    }

    QList<qint64> deferred_ids;
    for (const auto& task : std::as_const(tasks_)) {
        if (task.beingCancelled() && task.engineJobId > 0 && task.again == Again::No &&
            targetOf(task) == target) {
            deferred_ids.append(task.id);
        }
    }
    for (const auto id : std::as_const(deferred_ids)) {
        Task next = tasks_.value(id);
        const auto pending = pendingCancelFrom(next, now);
        changes.addPendingJdCancels.append(pending);
        const bool was_withdrawn = withdrawn_.contains(id);
        const bool was_forgotten = forgotten_.remove(id);
        if (!was_withdrawn) {
            notify = true;
        }
        if (was_withdrawn) {
            restore_after += withdrawn_.take(id);
        }
        if (was_withdrawn || was_forgotten) {
            changes.removed.append(id);
        } else {
            next.engineSubmission.clear();
            next.engineJobId = 0;
            next.engineLinkIds.clear();
            next.enginePhase.clear();
            next.state = TaskState::Cancelled;
            next.held = false;
            next.forced = false;
            next.bytesPerSecond = 0;
            next.issue = TaskIssue::None;
            next.issueDetail.clear();
            next.finishedAt = now;
            changes.changed.append(next);
        }
    }

    if (!changes.changed.isEmpty() || !changes.removed.isEmpty() ||
        !changes.addPendingJdCancels.isEmpty()) {
        keep(changes);
        for (const auto& pending : std::as_const(changes.addPendingJdCancels)) {
            const auto key = keyOf(pending);
            auto& live = pending_jd_cancels_[key];
            live.item = pending;
            live.busy = false;
            live.notifyIfOffline = false;
            live.failures = std::max(1, live.failures + 1);
            live.nextAttemptAt = now.addMSecs(backoff(live.failures));
        }
        for (const auto& task : std::as_const(changes.changed)) {
            tasks_[task.id] = task;
            syncEpisodeIndex(tasks_[task.id]);
            live_.remove(task.id);
        }
        for (const auto& task : std::as_const(changes.changed)) {
            emit taskChanged(task.id);
        }
        dropRows(changes.removed);
        if (!restore_after.isEmpty()) {
            putBack(restore_after);
        }
        syncForcedActiveCount();
        pump();
    }
    schedulePendingJdCancels();
    if (notify) {
        emit jdCancelDeferred();
    }
}

void DownloadManager::drainPendingJdCancels() {
    if (!transfers_enabled_ || stopping_ || pending_jd_cancels_.isEmpty()) {
        jd_cancel_timer_.stop();
        return;
    }
    const auto now = currentUtcTime();
    QList<PendingJdKey> drop_keys;
    QList<PendingJdCancel> drop_items;
    for (auto it = pending_jd_cancels_.cbegin(); it != pending_jd_cancels_.cend(); ++it) {
        if (it->busy) {
            continue;
        }
        if (!isValidPendingJdTarget(it->item) || isExpiredPendingJdCancel(it->item, now)) {
            qWarning("download queue: dropping invalid or expired pending JDownloader cancel "
                     "for job %lld",
                     static_cast<long long>(it->item.engineJobId));
            drop_keys.append(it.key());
            drop_items.append(it->item);
        }
    }
    if (!drop_keys.isEmpty()) {
        for (const auto& key : std::as_const(drop_keys)) {
            pending_jd_cancels_.remove(key);
        }
        keep({.removePendingJdCancels = drop_items});
        if (pending_jd_cancels_.isEmpty()) {
            jd_cancel_timer_.stop();
            return;
        }
    }

    QSet<PendingJdTarget> busy_targets;
    for (const auto& entry : std::as_const(pending_jd_cancels_)) {
        if (entry.busy) {
            busy_targets.insert(targetOf(entry.item));
        }
    }
    QList<PendingJdKey> to_start;
    for (auto it = pending_jd_cancels_.cbegin(); it != pending_jd_cancels_.cend(); ++it) {
        const auto target = targetOf(it->item);
        if (busy_targets.contains(target)) {
            continue;
        }
        if (it->nextAttemptAt.isValid() && it->nextAttemptAt > now) {
            continue;
        }
        busy_targets.insert(target);
        to_start.append(it.key());
    }
    for (const auto& key : std::as_const(to_start)) {
        startPendingJdCancel(key);
    }
    schedulePendingJdCancels();
}

void DownloadManager::startPendingJdCancel(const PendingJdKey& key) {
    const auto it = pending_jd_cancels_.find(key);
    if (it == pending_jd_cancels_.end() || it->busy || stopping_) {
        return;
    }
    const auto item = it->item;
    if (!isValidPendingJdTarget(item) || isExpiredPendingJdCancel(item, currentUtcTime())) {
        qWarning("download queue: dropping invalid or expired pending JDownloader cancel "
                 "for job %lld",
                 static_cast<long long>(item.engineJobId));
        pending_jd_cancels_.erase(it);
        keep({.removePendingJdCancels = {item}});
        drainPendingJdCancels();
        return;
    }
    it->busy = true;
    jd::request(jd_network_, services_.myJDownloader, item.engine, item.engineEndpoint,
                item.engineDevice, u"/linkgrabberv2/abort"_s, {item.engineJobId}, this,
                [this, key](const auto& result) {
                    if (stopping_ || !pending_jd_cancels_.contains(key)) {
                        return;
                    }
                    if (!result) {
                        failPendingJdCancel(key, result.error());
                        return;
                    }
                    removePendingJdLinks(key, false);
                });
}

void DownloadManager::removePendingJdLinks(const PendingJdKey& key, bool collector) {
    const auto it = pending_jd_cancels_.find(key);
    if (it == pending_jd_cancels_.end() || stopping_) {
        return;
    }
    const auto item = it->item;
    const auto prefix = collector ? u"/linkgrabberv2/"_s : u"/downloadsV2/"_s;
    jd::request(jd_network_, services_.myJDownloader, item.engine, item.engineEndpoint,
                item.engineDevice, prefix + u"queryLinks"_s,
                {QJsonObject{{u"jobUUIDs"_s, QJsonArray{item.engineJobId}}, {u"maxResults"_s, -1}}},
                this, [this, key, collector, prefix](const auto& result) {
                    if (stopping_ || !pending_jd_cancels_.contains(key)) {
                        return;
                    }
                    if (!result) {
                        failPendingJdCancel(key, result.error());
                        return;
                    }
                    if (!result->isArray()) {
                        failPendingJdCancel(key, myjd::Failure::Protocol);
                        return;
                    }
                    QList<qint64> owned;
                    for (const auto& entry : result->toArray()) {
                        const auto uuid = entry.toObject().value(u"uuid").toInteger();
                        if (uuid <= 0) {
                            failPendingJdCancel(key, myjd::Failure::Protocol);
                            return;
                        }
                        owned.append(uuid);
                    }
                    const auto next_step = [this, key, collector](const auto& removed) {
                        if (stopping_ || !pending_jd_cancels_.contains(key)) {
                            return;
                        }
                        if (!removed) {
                            failPendingJdCancel(key, removed.error());
                            return;
                        }
                        if (!collector) {
                            removePendingJdLinks(key, true);
                            return;
                        }
                        finishPendingJdCancel(key);
                    };
                    if (owned.isEmpty()) {
                        next_step(std::expected<QJsonValue, myjd::Failure>{QJsonValue()});
                        return;
                    }
                    const auto current = pending_jd_cancels_.value(key).item;
                    jd::request(jd_network_, services_.myJDownloader, current.engine,
                                current.engineEndpoint, current.engineDevice,
                                prefix + u"removeLinks"_s, {jd::ids(owned), QJsonArray{}}, this,
                                next_step);
                });
}

void DownloadManager::finishPendingJdCancel(const PendingJdKey& key) {
    const auto it = pending_jd_cancels_.find(key);
    if (it == pending_jd_cancels_.end()) {
        return;
    }
    const auto item = it->item;
    pending_jd_cancels_.erase(it);
    dropStagingIfUnused(item.engineDestination);
    keep({.removePendingJdCancels = {item}});
    drainPendingJdCancels();
}

void DownloadManager::failPendingJdCancel(const PendingJdKey& key, myjd::Failure failure) {
    const auto it = pending_jd_cancels_.find(key);
    if (it == pending_jd_cancels_.end()) {
        return;
    }
    it->busy = false;
    if (isJdOfflineFailure(failure)) {
        it->protocolFailures = 0;
        deferTargetJdCancels(targetOf(it->item));
        return;
    }
    // JDownloader is reachable (Busy or Protocol error): never emit an offline-reconnect toast.
    it->notifyIfOffline = false;
    if (failure == myjd::Failure::Protocol) {
        ++it->protocolFailures;
        if (it->protocolFailures >= kMaxPendingJdProtocolFailures) {
            const auto item = it->item;
            qWarning("download queue: dropping pending JDownloader cancel for job %lld after %d "
                     "protocol errors",
                     static_cast<long long>(item.engineJobId), it->protocolFailures);
            pending_jd_cancels_.erase(it);
            keep({.removePendingJdCancels = {item}});
            drainPendingJdCancels();
            return;
        }
    } else {
        it->protocolFailures = 0;
    }
    ++it->failures;
    it->nextAttemptAt =
        currentUtcTime().addMSecs(pendingJdBackoffMs(services_.jdPollInterval, it->failures));
    schedulePendingJdCancels();
}

void DownloadManager::schedulePendingJdCancels() {
    if (stopping_ || pending_jd_cancels_.isEmpty()) {
        jd_cancel_timer_.stop();
        return;
    }
    const auto now = currentUtcTime();
    std::optional<qint64> earliest_ms;
    for (const auto& entry : std::as_const(pending_jd_cancels_)) {
        if (entry.busy) {
            continue;
        }
        const qint64 delta = entry.nextAttemptAt.isValid() ? now.msecsTo(entry.nextAttemptAt) : 0;
        const qint64 clamped = std::clamp<qint64>(delta, 10, 5 * 60'000);
        if (!earliest_ms || clamped < *earliest_ms) {
            earliest_ms = clamped;
        }
    }
    if (earliest_ms) {
        jd_cancel_timer_.start(static_cast<int>(*earliest_ms));
    } else {
        jd_cancel_timer_.stop();
    }
}
} // namespace animehub::downloads
