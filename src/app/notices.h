#ifndef ANIMEHUB_APP_NOTICES_H
#define ANIMEHUB_APP_NOTICES_H

#include "downloads/download_types.h"
#include "library/library_repository.h"
#include "platform/notifier.h"

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <functional>
#include <optional>

namespace animehub::app {

// What a notice opens, or what one of its buttons does. The system keeps it as text, perhaps
// until AnimeHub runs again: it names the anime and its episodes, never a path.
struct NoticeTarget {
    enum class Kind {
        Window,
        Anime,
        Library,
        Downloads,
        About, // Ajustes, on its updates
        Play,
        Download,
        Reveal, // the episode's file in its folder
        Folder, // the download folder
        Retry,
        ApplyUpdate,
        DownloadUpdate,
    };
    struct Episodes {
        QString slug;
        QList<double> numbers;
    };

    Kind kind = Kind::Window;
    QList<Episodes> items;

    [[nodiscard]] QString text() const;
    [[nodiscard]] static std::optional<NoticeTarget> parse(const QString& text);
};

// Turns what happens in AnimeHub into notices: what each one says, offers and opens. What
// happens at once makes one notice, and what the window already shows makes none.
class Notices final : public QObject {
public:
    // What the window shows; `place` is AppController::place.
    struct Screen {
        bool active = false;
        QString place;
    };
    // What the person wants to be told; what fails and what needs them is told all the same.
    struct Wanted {
        bool episodes = true;  // those that come out
        bool downloads = true; // those that end well
    };
    struct Sources {
        library::LibraryRepository& library;
        // Whether more episodes of the series are on their way.
        std::function<bool(const QString& slug)> downloading;
        // Whether "Descargar" leaves what it asks for for later; none, it does not.
        std::function<bool()> later;
        std::function<Screen()> screen;
        // Gives a poster as a file, or nothing when there is none.
        std::function<void(const QUrl& url, std::function<void(const QString& file)> done)> poster;
        std::function<void(const platform::Notice& notice)> show;
        std::function<Wanted()> wanted = [] { return Wanted{}; };
    };
    // How long what happens together is gathered: until nothing new comes for `quiet`, and no
    // longer than `longest`.
    struct Timing {
        std::chrono::milliseconds quiet = std::chrono::seconds(4);
        std::chrono::milliseconds longest = std::chrono::seconds(20);
    };

    explicit Notices(Sources sources, QObject* parent = nullptr);
    void setTiming(Timing timing) {
        timing_ = timing;
    }

    // `automatic`: AnimeHub downloads them by itself.
    void episodesOut(const QString& slug, const QList<double>& numbers, bool automatic);
    void animeAdded(const QStringList& slugs);
    // The first episode of a series that finishes is told, and then all of them once no more are
    // on their way.
    void downloadCompleted(const downloads::Task& task);
    void downloadFailed(const downloads::Task& task);
    void downloadsChanged();
    void updateReady(const QString& version, bool installs_on_quit);
    void updateAvailable(const QString& version, bool by_hand);

    // Whether something waits to be told with what may still come.
    [[nodiscard]] bool gathering() const {
        return timer_.isActive();
    }
    // Forgets what is being gathered.
    void clear();

    // The tags of what a place of the window tells, now that it is in front: they are no longer
    // to be shown, not even one that still waits for its poster.
    [[nodiscard]] QStringList toldBy(const QString& place);

private:
    struct Arrival {
        QString slug;
        QList<double> numbers;
        bool automatic = false;
    };
    struct Finished {
        QString title;
        QList<double> numbers; // of this run of downloads
        bool told = false;     // its first ones were
        bool pending = false;  // some were not
    };
    struct Failure {
        QString slug;
        QString title;
        double number = 0;
        QString reason;
        bool jdownloader = false; // JDownloader could not be reached
        bool retry = false;       // trying again may help
    };

    // A notice given to the system, or on its way there.
    struct Told {
        QString place;    // the page that tells the same
        quint64 turn = 0; // of the last one with its tag
    };

    void gather();
    void flush();
    // Leaves out what came out and, since then, failed or was downloaded, when that is told.
    void dropOvertaken();
    void tellArrivals();
    void tellAdded();
    void tellFinished();
    void tellFailures();
    [[nodiscard]] bool seen(const QString& place) const;
    [[nodiscard]] std::optional<library::LibraryEntry> entry(const QString& slug) const;
    [[nodiscard]] bool onDisk(const QString& slug, double number) const;
    // Whether the person is told that some of `series` finished.
    [[nodiscard]] bool due(const QString& slug, const Finished& series) const;
    // `place`: the page that tells the same, besides the anime's own.
    void send(platform::Notice notice, const QString& place, const QUrl& poster = {});

    Sources sources_;
    Timing timing_;
    QTimer timer_;
    QElapsedTimer since_; // the first thing being gathered
    QList<Arrival> arrivals_;
    QStringList added_;
    QMap<QString, Finished> finished_; // by anime
    QList<Failure> failures_;
    QHash<QString, Told> told_; // by tag
    quint64 turn_ = 0;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_NOTICES_H
