#ifndef ANIMEHUB_TESTS_LIBRARY_TEST_SUPPORT_H
#define ANIMEHUB_TESTS_LIBRARY_TEST_SUPPORT_H

#include "downloads/aria2.h"
#include "downloads/download_manager.h"
#include "library/library_service.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QNetworkAccessManager>
#include <QSet>
#include <QTemporaryDir>

#include <atomic>
#include <expected>
#include <memory>
#include <optional>

namespace animehub::testing {

// A library with its queue, nothing of which reaches the network (the API is a closed port unless
// `url` says otherwise) or the user's bin: `bin` stands for it, in the same folder.
struct LibraryFixture {
    QTemporaryDir root;
    QString downloads = root.filePath(QStringLiteral("Anime"));
    QString bin = root.filePath(QStringLiteral("bin"));
    bool starts = true; // whether what is added goes in line at once
    QDateTime heldStart;
    downloads::DownloadSchedule schedule;
    // Free on the disk; whoever reads it from a worker may outlive this.
    std::shared_ptr<std::atomic<qint64>> room = std::make_shared<std::atomic<qint64>>(1LL << 40);
    QMutex lock; // the cleanup asks from a worker
    QSet<QString> open_files;
    // What the bin answers instead of taking a file.
    std::optional<std::expected<QString, platform::TrashProblem>> bin_answer;
    std::unique_ptr<storage::Database> db;
    std::unique_ptr<library::LibraryRepository> repo;
    std::unique_ptr<downloads::DownloadRepository> queue;
    QNetworkAccessManager network;
    std::unique_ptr<api::ApiClient> api;
    std::unique_ptr<library::LibraryService> service;
    std::unique_ptr<downloads::Aria2> aria;
    std::unique_ptr<downloads::mega::Api> mega;
    std::unique_ptr<downloads::pixeldrain::Api> pixeldrain;
    std::unique_ptr<downloads::DownloadManager> manager;

    explicit LibraryFixture(const QUrl& url = QUrl(QStringLiteral("http://127.0.0.1:1/"))) {
        QDir().mkpath(downloads);
        QDir().mkpath(bin);
        auto opened = storage::Database::open(root.filePath(QStringLiteral("library.sqlite3")));
        if (!opened) {
            qFatal("no library");
        }
        db = std::move(*opened);
        repo = std::make_unique<library::LibraryRepository>(*db);
        queue = std::make_unique<downloads::DownloadRepository>(*db);
        api = std::make_unique<api::ApiClient>(
            network, api::ApiClient::Options{.baseUrl = url, .cacheDirectory = root.path()});
        service = std::make_unique<library::LibraryService>(
            *repo, *api, nullptr,
            [this](const QString& path,
                   qint64 /*beside*/) -> std::expected<QString, platform::TrashProblem> {
                const QMutexLocker locked(&lock);
                if (bin_answer) {
                    return *bin_answer;
                }
                const auto kept = QDir(bin).filePath(QString::number(++moved_) + u'-' +
                                                     QFileInfo(path).fileName());
                if (!QFile::rename(path, kept)) {
                    return std::unexpected(platform::TrashProblem::Refused);
                }
                return kept;
            },
            [this](const QString& from, const QString& to) {
                const QMutexLocker locked(&lock);
                return QFile::rename(from, to);
            },
            [this](const QString& path) {
                const QMutexLocker locked(&lock);
                return open_files.contains(path);
            });
        service->setDownloadDirectory([this] { return downloads; });
        aria = std::make_unique<downloads::Aria2>(
            network, root.filePath(QStringLiteral("missing/aria2c.exe")), QByteArray("test"));
        mega = std::make_unique<downloads::mega::Api>(network);
        pixeldrain = std::make_unique<downloads::pixeldrain::Api>(network);
        manager = std::make_unique<downloads::DownloadManager>(
            downloads::DownloadManager::Services{
                .api = *api,
                .transfer = *aria,
                .mega = *mega,
                .pixeldrain = *pixeldrain,
                .repository = *queue,
                .library = *repo,
                .freeSpace = [room = room](const QString&) { return room->load(); }},
            [this] {
                return downloads::DownloadSettings{.directory = downloads,
                                                   .enqueueStartsQueue = starts,
                                                   .heldStart = heldStart,
                                                   .schedule = schedule};
            });
    }

    ~LibraryFixture() {
        manager->shutdown([] {});
    }

    // A library anime with `count` episodes, the first `watched` of them seen.
    bool add(const QString& slug, const QString& title, int count = 1, int watched = 0,
             api::AnimeStatus status = api::AnimeStatus::Finished,
             const QString& alternative = {}) const {
        library::AnimeRecord record;
        record.slug = slug;
        record.title = title;
        record.alternativeTitle = alternative;
        record.status = status;
        record.episodeCount = count;
        QList<api::Episode> episodes;
        for (int number = 1; number <= count; ++number) {
            api::Episode episode;
            episode.id = slug + QString::number(number);
            episode.number = number;
            episodes.append(episode);
        }
        bool stored = repo->saveSnapshot(record) && repo->setInLibrary(slug, true) &&
                      repo->syncEpisodes(slug, episodes, false);
        for (int number = 1; stored && number <= watched; ++number) {
            stored = repo->setWatchState(slug, number, library::WatchState::Watched).has_value();
        }
        return stored;
    }

    // The video of an episode, on disk and in the library; empty when it could not be.
    QString keep(const QString& slug, double number, const QString& folder = {},
                 qint64 size = 1000) const {
        const QDir directory(folder.isEmpty() ? QDir(downloads).filePath(slug) : folder);
        QDir().mkpath(directory.path());
        const auto path =
            directory.filePath(slug + u'-' + library::formatEpisodeNumber(number) + u".mp4");
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray(size, 'x')) != size) {
            return {};
        }
        file.close();
        return repo->setEpisodeFile(slug, number, path, size) ? path : QString();
    }

private:
    int moved_ = 0;
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_LIBRARY_TEST_SUPPORT_H
