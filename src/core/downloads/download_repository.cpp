#include "download_repository.h"
#include "jdownloader.h"
#include "util/file_names.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlQuery>
#include <QTimeZone>
#include <QUuid>

#include <array>

namespace animehub::downloads {

using namespace Qt::StringLiterals;
namespace {

using storage::nowMs;
using storage::StorageError;

constexpr auto kColumns =
    "id, slug, number, anime_title, audio, origin, state, provider, source_id, target_path, "
    "bytes_done, bytes_total, error_code, error_detail, attempts, retry_at, queue_order, "
    "created_at, finished_at, paused_with_all, engine, engine_endpoint, engine_device, "
    "engine_job_id, engine_link_ids, engine_submission, engine_phase, engine_destination, "
    "remote_request_id, forced";

QDateTime timeAt(const QVariant& value) {
    return value.isNull() ? QDateTime()
                          : QDateTime::fromMSecsSinceEpoch(value.toLongLong(), QTimeZone::UTC);
}

QVariant nullableTime(const QDateTime& value) {
    return value.isValid() ? QVariant(value.toMSecsSinceEpoch())
                           : QVariant(QMetaType::fromType<qint64>());
}

QVariant nullableText(const QString& value) {
    return value.isEmpty() ? QVariant(QMetaType::fromType<QString>()) : QVariant(value);
}

QString textOrEmpty(const QString& value) {
    return value.isNull() ? u""_s : value;
}

QString audioKey(api::Audio audio) {
    return audio == api::Audio::Dub ? u"DUB"_s : u"SUB"_s;
}

QString originKey(TaskOrigin origin) {
    return origin == TaskOrigin::Automatic ? u"automatic"_s : u"manual"_s;
}

QString engineKey(DownloadEngine engine) {
    switch (engine) {
    case DownloadEngine::JDownloaderLocal:
        return u"jd_local"_s;
    case DownloadEngine::JDownloaderCloud:
        return u"jd_cloud"_s;
    case DownloadEngine::Native:
        break;
    }
    return u"native"_s;
}

DownloadEngine engineFromKey(QStringView key) {
    return key == u"jd_local"   ? DownloadEngine::JDownloaderLocal
           : key == u"jd_cloud" ? DownloadEngine::JDownloaderCloud
                                : DownloadEngine::Native;
}

QString encodeLinkIds(const QList<qint64>& ids) {
    QJsonArray links;
    for (const auto id : ids) {
        links.append(id);
    }
    return QString::fromUtf8(QJsonDocument(links).toJson(QJsonDocument::Compact));
}

QList<qint64> decodeLinkIds(const QByteArray& json) {
    QList<qint64> ids;
    for (const auto& id : QJsonDocument::fromJson(json).array()) {
        if (id.toInteger() > 0) {
            ids.append(id.toInteger());
        }
    }
    return ids;
}

// What `paused_with_all` says of a paused task: on its own, with the whole queue, or held.
enum PausedAs { kAlone = 0, kWithAll = 1, kHeld = 2 };

int pausedAs(const Task& task) {
    return task.held ? kHeld : task.pausedWithAll ? kWithAll : kAlone;
}

// What follows the phase of a task that was asked for again: "cancelling+later".
QString againKey(Again again) {
    switch (again) {
    case Again::Later:
        return u"+later"_s;
    case Again::InLine:
        return u"+line"_s;
    case Again::First:
        return u"+first"_s;
    case Again::No:
        break;
    }
    return {};
}

// What a task changes in its life, in the order of updateBindings().
constexpr auto kUpdate =
    "UPDATE download SET state = ?, provider = ?, source_id = ?, target_path = ?, bytes_done = ?, "
    "bytes_total = ?, error_code = ?, error_detail = ?, attempts = ?, retry_at = ?, "
    "queue_order = ?, updated_at = ?, finished_at = ?, paused_with_all = ?, engine = ?, "
    "engine_endpoint = ?, engine_device = ?, engine_job_id = ?, engine_link_ids = ?, "
    "engine_submission = ?, engine_phase = ?, engine_destination = ?, forced = ?, origin = ? "
    "WHERE id = ?";
// Moving a series may number the whole queue again: only that, and no index with it.
constexpr auto kMove = "UPDATE download SET queue_order = ?, updated_at = ? WHERE id = ?";
// What kUpdate sets, then what a task never changes.
constexpr auto kRestore =
    "INSERT INTO download (state, provider, source_id, target_path, bytes_done, bytes_total, "
    "error_code, error_detail, attempts, retry_at, queue_order, updated_at, finished_at, "
    "paused_with_all, engine, engine_endpoint, engine_device, engine_job_id, engine_link_ids, "
    "engine_submission, engine_phase, engine_destination, forced, origin, id, slug, number, "
    "anime_title, audio, created_at, remote_request_id) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, "
    "?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";

constexpr auto kPartial = "download.partial/"_L1;

QString nameOf(const AbandonedPartials& left) {
    return kPartial + left.slug + u'/' + left.target;
}

QVariantList updateBindings(const Task& task) {
    QJsonArray links;
    for (const auto id : task.engineLinkIds) {
        links.append(id);
    }
    return {stateKey(task.state),
            nullableText(task.provider ? api::providerKey(*task.provider) : QString()),
            nullableText(task.sourceId),
            task.targetPath,
            task.bytesDone,
            task.bytesTotal,
            nullableText(issueKey(task.issue)),
            nullableText(task.issueDetail),
            task.attempts,
            nullableTime(task.retryAt),
            task.queueOrder,
            nowMs(),
            nullableTime(task.finishedAt),
            pausedAs(task),
            engineKey(task.engine),
            textOrEmpty(task.engineEndpoint),
            textOrEmpty(task.engineDevice),
            task.engineJobId,
            QString::fromUtf8(QJsonDocument(links).toJson(QJsonDocument::Compact)),
            textOrEmpty(task.engineSubmission),
            textOrEmpty(task.enginePhase + againKey(task.again)),
            textOrEmpty(task.engineDestination),
            task.forced ? 1 : 0,
            originKey(task.origin),
            task.id};
}

Task readTask(const QSqlQuery& query) {
    Task task;
    task.id = query.value(0).toLongLong();
    task.slug = query.value(1).toString();
    task.number = query.value(2).toDouble();
    task.animeTitle = query.value(3).toString();
    task.audio = query.value(4).toString() == u"DUB" ? api::Audio::Dub : api::Audio::Sub;
    task.origin =
        query.value(5).toString() == u"automatic" ? TaskOrigin::Automatic : TaskOrigin::Manual;
    task.state = stateFromKey(query.value(6).toString());
    if (!query.value(7).isNull()) {
        task.provider = api::providerFromKey(query.value(7).toString());
    }
    task.sourceId = query.value(8).toString();
    task.targetPath = query.value(9).toString();
    task.bytesDone = query.value(10).toLongLong();
    task.bytesTotal = query.value(11).toLongLong();
    task.issue = issueFromKey(query.value(12).toString());
    task.issueDetail = query.value(13).toString();
    task.attempts = query.value(14).toInt();
    task.retryAt = timeAt(query.value(15));
    task.queueOrder = query.value(16).toLongLong();
    task.createdAt = timeAt(query.value(17));
    task.finishedAt = timeAt(query.value(18));
    task.pausedWithAll = query.value(19).toInt() == kWithAll;
    task.held = query.value(19).toInt() == kHeld;
    const auto engine = query.value(20).toString();
    task.engine = engine == u"jd_local"   ? DownloadEngine::JDownloaderLocal
                  : engine == u"jd_cloud" ? DownloadEngine::JDownloaderCloud
                                          : DownloadEngine::Native;
    task.engineEndpoint = query.value(21).toString();
    task.engineDevice = query.value(22).toString();
    task.engineJobId = query.value(23).toLongLong();
    for (const auto& id : QJsonDocument::fromJson(query.value(24).toByteArray()).array()) {
        if (id.toInteger() > 0)
            task.engineLinkIds.append(id.toInteger());
    }
    task.engineSubmission = query.value(25).toString();
    const auto phase = query.value(26).toString();
    task.enginePhase = phase.section(u'+', 0, 0);
    for (const auto again : {Again::Later, Again::InLine, Again::First}) {
        if (phase.endsWith(againKey(again))) {
            task.again = again;
        }
    }
    task.engineDestination = query.value(27).toString();
    task.remoteRequestId = query.value(28).toString();
    task.forced = query.value(29).toBool();
    return task;
}

} // namespace

QString stateKey(TaskState state) {
    switch (state) {
    case TaskState::Queued:
        return QStringLiteral("queued");
    case TaskState::Resolving:
        return QStringLiteral("resolving");
    case TaskState::Downloading:
        return QStringLiteral("downloading");
    case TaskState::Verifying:
        return QStringLiteral("verifying");
    case TaskState::Paused:
        return QStringLiteral("paused");
    case TaskState::Waiting:
        return QStringLiteral("waiting");
    case TaskState::Completed:
        return QStringLiteral("completed");
    case TaskState::Failed:
        return QStringLiteral("failed");
    case TaskState::Cancelled:
        return QStringLiteral("cancelled");
    }
    return QStringLiteral("queued");
}

TaskState stateFromKey(QStringView key) {
    for (const auto state : {TaskState::Queued, TaskState::Resolving, TaskState::Downloading,
                             TaskState::Verifying, TaskState::Paused, TaskState::Waiting,
                             TaskState::Completed, TaskState::Failed, TaskState::Cancelled}) {
        if (key == stateKey(state)) {
            return state;
        }
    }
    return TaskState::Failed;
}

QString issueKey(TaskIssue issue) {
    switch (issue) {
    case TaskIssue::None:
        return {};
    case TaskIssue::NoSource:
        return QStringLiteral("no_source");
    case TaskIssue::SourceRemoved:
        return QStringLiteral("source_removed");
    case TaskIssue::Quota:
        return QStringLiteral("quota");
    case TaskIssue::RateLimited:
        return QStringLiteral("rate_limited");
    case TaskIssue::Network:
        return QStringLiteral("network");
    case TaskIssue::Connection:
        return QStringLiteral("connection");
    case TaskIssue::NoSpace:
        return QStringLiteral("no_space");
    case TaskIssue::Storage:
        return QStringLiteral("storage");
    case TaskIssue::DiskAway:
        return QStringLiteral("disk_away");
    case TaskIssue::Integrity:
        return QStringLiteral("integrity");
    case TaskIssue::Engine:
        return QStringLiteral("engine");
    }
    return {};
}

TaskIssue issueFromKey(QStringView key) {
    for (const auto issue :
         {TaskIssue::NoSource, TaskIssue::SourceRemoved, TaskIssue::Quota, TaskIssue::RateLimited,
          TaskIssue::Network, TaskIssue::Connection, TaskIssue::NoSpace, TaskIssue::Storage,
          TaskIssue::DiskAway, TaskIssue::Integrity, TaskIssue::Engine}) {
        if (key == issueKey(issue)) {
            return issue;
        }
    }
    return TaskIssue::None;
}

DownloadRepository::DownloadRepository(storage::Database& database) : database_(database) {}

DownloadRepository::WithoutWaiting::WithoutWaiting(DownloadRepository& repository)
    : WithoutWaiting(repository.database_) {}

DownloadRepository::WithoutWaiting::WithoutWaiting(storage::Database& database)
    : database_(database) {
    if (auto current = database_.run(u"PRAGMA busy_timeout"_s); current && current->next()) {
        timeout_ms_ = current->value(0).toInt();
    }
    (void)database_.run(u"PRAGMA busy_timeout = 0"_s);
}

DownloadRepository::WithoutWaiting::~WithoutWaiting() {
    (void)database_.run(u"PRAGMA busy_timeout = %1"_s.arg(timeout_ms_));
}

Stored<Task> DownloadRepository::create(const QString& slug, double number,
                                        const QString& anime_title, api::Audio audio,
                                        TaskOrigin origin, const QString& target_path,
                                        DownloadEngine engine, const QString& endpoint,
                                        const QString& device, bool forced, const QueueWrite& also,
                                        bool held) {
    auto created = createMany(slug, {{number, target_path}}, anime_title, audio, origin, engine,
                              endpoint, device, {}, forced, also, held);
    if (!created) {
        return std::unexpected(created.error());
    }
    return created->first();
}

Stored<QList<Task>> DownloadRepository::createMany(
    const QString& slug, const QList<std::pair<double, QString>>& episodes,
    const QString& anime_title, api::Audio audio, TaskOrigin origin, DownloadEngine engine,
    const QString& endpoint, const QString& device, const QString& sourceRequestId, bool forced,
    const QueueWrite& also, bool held) {
    if (engine == DownloadEngine::JDownloaderLocal && !jd::isLocalEndpoint(QUrl(endpoint))) {
        return std::unexpected(StorageError{
            u"La dirección local de JDownloader debe apuntar a este equipo (127.0.0.1 o [::1]), sin credenciales ni parámetros."_s});
    }
    QList<qint64> ids;
    auto inserted = database_.transaction([&]() -> Stored<void> {
        if (auto written = writeRows(also); !written) {
            return written;
        }
        auto order = database_.run(
            // The held ones of a series have no place in the queue, nor its queued ones theirs.
            QStringLiteral("SELECT COALESCE((SELECT MAX(queue_order) FROM download WHERE slug = ? "
                           "AND state NOT IN ('completed', 'cancelled') "
                           "AND (paused_with_all = 2) = ?), (SELECT "
                           "COALESCE(MAX(queue_order), 0) + 1 FROM download))"),
            {slug, held ? 1 : 0});
        if (!order) {
            return std::unexpected(order.error());
        }
        order->next();
        const auto queue_order = order->value(0).toLongLong();
        order->finish();
        const auto now = nowMs();
        const auto audio_key = audioKey(audio);
        const auto receipt = [&](double number, qint64 task_id) -> Stored<void> {
            if (sourceRequestId.isEmpty())
                return {};
            auto saved = database_.run(
                QStringLiteral("INSERT INTO download_request_receipt "
                               "(remote_request_id,number,audio,slug,task_id) VALUES (?,?,?,?,?)"),
                {sourceRequestId, number, audio_key, slug, task_id});
            if (!saved)
                return std::unexpected(saved.error());
            return {};
        };
        for (const auto& [number, target_path] : episodes) {
            if (!sourceRequestId.isEmpty()) {
                // A remote request identifies the accepted episode, independent of current
                // audio preferences. Keep its receipt even when the queue row was removed.
                auto seen =
                    database_.run(QStringLiteral("SELECT slug FROM download_request_receipt WHERE "
                                                 "remote_request_id=? AND number=?"),
                                  {sourceRequestId, number});
                if (!seen)
                    return std::unexpected(seen.error());
                if (seen->next()) {
                    if (seen->value(0).toString() != slug)
                        return std::unexpected(
                            StorageError{u"La solicitud remota ya pertenece a otro anime."_s});
                    continue;
                }
                seen->finish();
                auto active = activeFor(slug, number, audio);
                if (!active)
                    return std::unexpected(active.error());
                if (*active) {
                    if (auto saved = receipt(number, (**active).id); !saved)
                        return saved;
                    continue;
                }
            }
            auto row = database_.run(
                QStringLiteral(
                    "INSERT INTO download (slug, number, anime_title, audio, origin, "
                    "state, target_path, queue_order, created_at, updated_at, engine, "
                    "engine_endpoint, engine_device, engine_destination, remote_request_id, "
                    "forced, paused_with_all) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"),
                {slug, number, anime_title, audio_key, originKey(origin),
                 stateKey(held ? TaskState::Paused : TaskState::Queued), target_path, queue_order,
                 now, now, engineKey(engine),
                 engine == DownloadEngine::JDownloaderLocal ? endpoint : u""_s, textOrEmpty(device),
                 engine == DownloadEngine::Native
                     ? QFileInfo(target_path).absolutePath()
                     : QFileInfo(target_path).absolutePath() + u"/.jd-"_s +
                           QUuid::createUuid().toString(QUuid::Id128),
                 textOrEmpty(sourceRequestId), forced ? 1 : 0, held ? kHeld : kAlone});
            if (!row) {
                return std::unexpected(row.error());
            }
            ids.append(row->lastInsertId().toLongLong());
            if (auto saved = receipt(number, ids.last()); !saved)
                return saved;
        }
        return {};
    });
    if (!inserted) {
        return std::unexpected(inserted.error());
    }
    QList<Task> tasks;
    for (const auto id : ids) {
        auto created = task(id);
        if (!created) {
            return std::unexpected(created.error());
        }
        if (!*created) {
            return std::unexpected(StorageError{QStringLiteral("download %1 vanished").arg(id)});
        }
        tasks.append(**created);
    }
    return tasks;
}

Stored<QList<qint64>> DownloadRepository::remoteTaskIds(const QString& sourceRequestId) const {
    auto rows = database_.run(QStringLiteral("SELECT task_id FROM download_request_receipt WHERE "
                                             "remote_request_id=? ORDER BY number,audio"),
                              {sourceRequestId});
    if (!rows)
        return std::unexpected(rows.error());
    QList<qint64> ids;
    while (rows->next())
        ids.append(rows->value(0).toLongLong());
    return ids;
}

Stored<void> DownloadRepository::write(const QueueWrite& changes) {
    if (changes.changed.isEmpty() && changes.moved.isEmpty() && changes.removed.isEmpty() &&
        changes.restored.isEmpty() && changes.abandoned.isEmpty() && changes.settled.isEmpty() &&
        changes.addPendingJdCancels.isEmpty() && changes.removePendingJdCancels.isEmpty()) {
        return {};
    }
    return database_.transaction([&] { return writeRows(changes); });
}

Stored<void> DownloadRepository::writeRows(const QueueWrite& changes) {
    // Each statement is prepared once: an action may take a thousand rows.
    const auto each = [this](const QString& sql, const auto& rows,
                             const auto& bindings) -> Stored<void> {
        if (rows.isEmpty()) {
            return {};
        }
        auto statement = database_.prepare(sql);
        if (!statement) {
            return std::unexpected(statement.error());
        }
        for (const auto& row : rows) {
            if (auto written = database_.execute(*statement, bindings(row)); !written) {
                return written;
            }
        }
        return {};
    };
    if (auto saved = each(QLatin1StringView(kUpdate), changes.changed, updateBindings); !saved) {
        return saved;
    }
    if (auto moved =
            each(QLatin1StringView(kMove), changes.moved,
                 [](const Task& task) { return QVariantList{task.queueOrder, nowMs(), task.id}; });
        !moved) {
        return moved;
    }
    if (auto removed = each(QStringLiteral("DELETE FROM download WHERE id = ?"), changes.removed,
                            [](qint64 id) { return QVariantList{id}; });
        !removed) {
        return removed;
    }
    if (auto noted =
            each(QStringLiteral("INSERT OR REPLACE INTO maintenance(name, done_at) VALUES (?, ?)"),
                 changes.abandoned,
                 [](const AbandonedPartials& left) { return QVariantList{nameOf(left), nowMs()}; });
        !noted) {
        return noted;
    }
    if (auto settled =
            each(QStringLiteral("DELETE FROM maintenance WHERE name = ?"), changes.settled,
                 [](const AbandonedPartials& left) { return QVariantList{nameOf(left)}; });
        !settled) {
        return settled;
    }
    if (auto queued_jd = each(
            QStringLiteral("INSERT OR IGNORE INTO jd_pending_cancel "
                           "(engine, engine_endpoint, engine_device, engine_job_id, "
                           "engine_link_ids, engine_destination, created_at) "
                           "VALUES (?, ?, ?, ?, ?, ?, ?)"),
            changes.addPendingJdCancels,
            [](const PendingJdCancel& item) {
                return QVariantList{engineKey(item.engine),
                                    textOrEmpty(item.engineEndpoint),
                                    textOrEmpty(item.engineDevice),
                                    item.engineJobId,
                                    encodeLinkIds(item.engineLinkIds),
                                    textOrEmpty(item.engineDestination),
                                    item.createdAt.isValid() ? item.createdAt.toMSecsSinceEpoch()
                                                             : nowMs()};
            });
        !queued_jd) {
        return queued_jd;
    }
    if (auto done_jd = each(
            QStringLiteral("DELETE FROM jd_pending_cancel WHERE engine = ? AND engine_endpoint = ? "
                           "AND engine_device = ? AND engine_job_id = ?"),
            changes.removePendingJdCancels,
            [](const PendingJdCancel& item) {
                return QVariantList{engineKey(item.engine), textOrEmpty(item.engineEndpoint),
                                    textOrEmpty(item.engineDevice), item.engineJobId};
            });
        !done_jd) {
        return done_jd;
    }
    return each(QLatin1StringView(kRestore), changes.restored, [](const Task& task) {
        return updateBindings(task) + QVariantList{task.slug,
                                                   task.number,
                                                   task.animeTitle,
                                                   audioKey(task.audio),
                                                   task.createdAt.toMSecsSinceEpoch(),
                                                   textOrEmpty(task.remoteRequestId)};
    });
}

bool DownloadRepository::canWrite() {
    const WithoutWaiting quick(*this);
    // A real write that changes nothing: a full disk fails it as a lock does.
    return database_
        .run(QStringLiteral("UPDATE download SET updated_at = updated_at WHERE id = "
                            "(SELECT MAX(id) FROM download)"))
        .has_value();
}

Stored<void> DownloadRepository::save(const Task& task) {
    auto result = database_.run(QLatin1StringView(kUpdate), updateBindings(task));
    if (!result) {
        return std::unexpected(result.error());
    }
    return {};
}

Stored<QList<AbandonedPartials>> DownloadRepository::abandoned() const {
    auto rows = database_.run(
        QStringLiteral("SELECT substr(name, ?) FROM maintenance WHERE substr(name, 1, ?) = ?"),
        {kPartial.size() + 1, kPartial.size(), QString(kPartial)});
    if (!rows) {
        return std::unexpected(rows.error());
    }
    QList<AbandonedPartials> left;
    while (rows->next()) {
        const auto name = rows->value(0).toString();
        const auto slash = name.indexOf(u'/');
        left.append({.slug = name.left(slash), .target = name.sliced(slash + 1)});
    }
    return left;
}

Stored<QList<PendingJdCancel>> DownloadRepository::pendingJdCancels() const {
    auto rows = database_.run(
        QStringLiteral("SELECT engine, engine_endpoint, engine_device, engine_job_id, "
                       "engine_link_ids, engine_destination, created_at FROM jd_pending_cancel "
                       "ORDER BY id"));
    if (!rows) {
        return std::unexpected(rows.error());
    }
    QList<PendingJdCancel> pending;
    while (rows->next()) {
        pending.append({.engine = engineFromKey(rows->value(0).toString()),
                        .engineEndpoint = rows->value(1).toString(),
                        .engineDevice = rows->value(2).toString(),
                        .engineJobId = rows->value(3).toLongLong(),
                        .engineLinkIds = decodeLinkIds(rows->value(4).toByteArray()),
                        .engineDestination = rows->value(5).toString(),
                        .createdAt = timeAt(rows->value(6))});
    }
    return pending;
}

Stored<QList<Task>> DownloadRepository::all() const {
    auto query =
        database_.run(QStringLiteral("SELECT %1 FROM download ORDER BY "
                                     "state IN ('completed', 'failed', 'cancelled'), "
                                     "CASE WHEN state IN ('completed', 'failed', 'cancelled') "
                                     "THEN -COALESCE(finished_at, updated_at) ELSE queue_order END")
                          .arg(QLatin1StringView(kColumns)));
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<Task> tasks;
    while (query->next()) {
        tasks.append(readTask(*query));
    }
    return tasks;
}

Stored<std::optional<Task>> DownloadRepository::task(qint64 id) const {
    auto query = database_.run(
        QStringLiteral("SELECT %1 FROM download WHERE id = ?").arg(QLatin1StringView(kColumns)),
        {id});
    if (!query) {
        return std::unexpected(query.error());
    }
    if (!query->next()) {
        return std::optional<Task>();
    }
    return std::optional<Task>(readTask(*query));
}

Stored<std::optional<Task>> DownloadRepository::activeFor(const QString& slug, double number,
                                                          api::Audio audio) const {
    auto query = database_.run(
        QStringLiteral("SELECT %1 FROM download WHERE slug = ? AND number = ? AND audio = ? AND "
                       "state NOT IN ('completed', 'cancelled')")
            .arg(QLatin1StringView(kColumns)),
        {slug, number, audioKey(audio)});
    if (!query) {
        return std::unexpected(query.error());
    }
    if (!query->next()) {
        return std::optional<Task>();
    }
    return std::optional<Task>(readTask(*query));
}

Stored<QList<KnownWork>> DownloadRepository::works() const {
    auto query = database_.run(QStringLiteral("SELECT slug, title, start_year FROM anime"));
    if (!query) {
        return std::unexpected(query.error());
    }
    QList<KnownWork> works;
    while (query->next()) {
        works.append({.slug = query->value(0).toString(),
                      .title = query->value(1).toString(),
                      .year = query->value(2).isNull() ? std::nullopt
                                                       : std::optional(query->value(2).toInt())});
    }
    return works;
}

Stored<int> DownloadRepository::relocate(const QString& from, const QString& to) {
    const auto source = QDir::cleanPath(QDir::fromNativeSeparators(from));
    const auto target = QDir::cleanPath(QDir::fromNativeSeparators(to));
    const auto moved = [&](const QString& path) {
        const auto clean = QDir::cleanPath(QDir::fromNativeSeparators(path));
        return !path.isEmpty() && util::isInside(clean, source) ? target + clean.mid(source.size())
                                                                : path;
    };
    auto rows =
        database_.run(QStringLiteral("SELECT id, target_path, engine_destination FROM download"));
    if (!rows)
        return std::unexpected(rows.error());
    QList<std::tuple<qint64, QString, QString>> renamed;
    while (rows->next()) {
        const auto path = rows->value(1).toString();
        const auto destination = rows->value(2).toString();
        if (moved(path) != path || moved(destination) != destination)
            renamed.append({rows->value(0).toLongLong(), moved(path), moved(destination)});
    }
    rows->finish();
    for (const auto& [id, path, destination] : renamed) {
        auto updated = database_.run(
            QStringLiteral(
                "UPDATE download SET target_path = ?, engine_destination = ? WHERE id = ?"),
            {path, destination, id});
        if (!updated)
            return std::unexpected(updated.error());
    }
    auto pending_jd =
        database_.run(QStringLiteral("SELECT id, engine_destination FROM jd_pending_cancel"));
    if (!pending_jd)
        return std::unexpected(pending_jd.error());
    QList<std::pair<qint64, QString>> moved_jd;
    while (pending_jd->next()) {
        const auto destination = pending_jd->value(1).toString();
        if (const auto next = moved(destination); next != destination)
            moved_jd.append({pending_jd->value(0).toLongLong(), next});
    }
    pending_jd->finish();
    for (const auto& [id, destination] : moved_jd) {
        auto updated = database_.run(
            QStringLiteral("UPDATE jd_pending_cancel SET engine_destination = ? WHERE id = ?"),
            {destination, id});
        if (!updated)
            return std::unexpected(updated.error());
    }
    // The disks of what was in the new place before (see KnownDisks) say nothing of what is now.
    auto disks = database_.run(QStringLiteral(
        "SELECT name FROM maintenance WHERE name LIKE 'volume/%' OR name LIKE 'mount/%'"));
    if (!disks)
        return std::unexpected(disks.error());
    QStringList stale;
    while (disks->next()) {
        const auto name = disks->value(0).toString();
        const auto folder = name.section(u'/', 2);
        if (util::isInside(folder, target) && !util::isInside(folder, source))
            stale.append(name);
    }
    disks->finish();
    for (const auto& name : std::as_const(stale)) {
        if (auto gone =
                database_.run(QStringLiteral("DELETE FROM maintenance WHERE name = ?"), {name});
            !gone)
            return std::unexpected(gone.error());
    }
    // Notes that end in a path, after the work and, for a file that is away, its episode, or after
    // the disk of a file or a folder; and the watched episodes in the bin, with where each one was.
    auto notes = database_.run(
        QStringLiteral("SELECT name FROM maintenance WHERE name LIKE 'download.partial/%' OR name "
                       "LIKE 'volume/%' OR name LIKE 'mount/%' OR name LIKE 'video/%' OR name LIKE "
                       "'keep\\_ahead.away/%' ESCAPE '\\' OR name LIKE 'keep\\_ahead.binned/%' "
                       "ESCAPE '\\'"));
    if (!notes)
        return std::unexpected(notes.error());
    QList<std::pair<QString, QString>> rewritten;
    while (notes->next()) {
        const auto name = notes->value(0).toString();
        if (const auto binned = u"keep_ahead.binned/"_s; name.startsWith(binned)) {
            auto told = QJsonDocument::fromJson(name.sliced(binned.size()).toUtf8()).object();
            auto files = told.value(u"files").toArray();
            for (auto&& value : files) {
                auto file = value.toObject();
                for (const auto& place : {u"path"_s, u"trash"_s}) {
                    file.insert(place, moved(file.value(place).toString()));
                }
                value = file;
            }
            if (files == told.value(u"files").toArray())
                continue;
            told.insert(u"files"_s, files);
            rewritten.append({name, binned + QString::fromUtf8(QJsonDocument(told).toJson(
                                                 QJsonDocument::Compact))});
            continue;
        }
        const auto start =
            name.section(u'/', 0, name.startsWith(u"keep_ahead.away/") ? 2 : 1).size() + 1;
        const auto path = name.mid(start);
        if (moved(path) != path)
            rewritten.append({name, name.first(start) + moved(path)});
    }
    notes->finish();
    for (const auto& [before, now] : rewritten) {
        auto updated = database_.run(
            QStringLiteral("UPDATE OR REPLACE maintenance SET name = ? WHERE name = ?"),
            {now, before});
        if (!updated)
            return std::unexpected(updated.error());
    }
    return static_cast<int>(renamed.size());
}

} // namespace animehub::downloads
