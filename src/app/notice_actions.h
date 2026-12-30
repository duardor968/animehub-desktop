#ifndef ANIMEHUB_APP_NOTICE_ACTIONS_H
#define ANIMEHUB_APP_NOTICE_ACTIONS_H

#include "download_requests.h"
#include "downloads/download_manager.h"
#include "library/library_repository.h"
#include "library/whereabouts.h"
#include "notices.h"

#include <QString>

#include <expected>
#include <functional>
#include <optional>
#include <utility>

namespace animehub::app {

// Does what a clicked notice asks. The notice may be days old and its reason gone, and AnimeHub
// may be in the tray or have just started for it: a click always ends in something the person
// sees, or in work whose end makes another notice.
class NoticeActions {
public:
    struct Host {
        library::LibraryRepository& library;
        downloads::DownloadManager& downloads;
        DownloadRequests& requests;
        // Each of these brings the window to the front.
        std::function<void()> showWindow;
        std::function<void(const QString& slug)> showAnime;
        std::function<void()> showLibrary;
        std::function<void()> showDownloads;
        std::function<void()> showUpdates;
        // A line over the page just shown.
        std::function<void(const QString& text, bool problem)> say;
        std::function<std::expected<void, QString>(const library::LibraryEntry& anime,
                                                   const library::EpisodeRecord& episode)>
            play;
        // A work saved for later starts when it is downloaded; `play` does it by itself.
        std::function<void(const QString& slug)> follow;
        std::function<void(const QString& file)> reveal;
        // Why it could not, or nothing.
        std::function<QString()> openFolder;
        // These two say whether they could.
        std::function<bool()> applyUpdate;
        std::function<bool()> downloadUpdate;
        // Why a file of the library is not there, looked at now.
        std::function<library::FileState(const QString& file)> missed;
    };

    explicit NoticeActions(Host host) : host_(std::move(host)) {}

    // `target` as the notice keeps it (NoticeTarget::text()).
    void run(const QString& target) const;
    // The works whose files it looks at.
    [[nodiscard]] static QStringList worksOf(const QString& target);

private:
    void play(const NoticeTarget::Episodes& item) const;
    void download(const QList<NoticeTarget::Episodes>& items) const;
    void reveal(const NoticeTarget::Episodes& item) const;
    void retry(const QList<NoticeTarget::Episodes>& items) const;
    // What is of the episode's file, looked at now.
    [[nodiscard]] library::FileState
    stateOf(const std::optional<library::EpisodeRecord>& episode) const;
    // Nothing is left to do for them: their page and why.
    void explain(const QList<NoticeTarget::Episodes>& items, const QString& why,
                 bool problem = false) const;

    Host host_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_NOTICE_ACTIONS_H
