#ifndef ANIMEHUB_APP_LATER_VIEW_H
#define ANIMEHUB_APP_LATER_VIEW_H

#include "app_settings.h"
#include "download_requests.h"
#include "download_series_model.h"
#include "downloads/held_sizes.h"

#include <QTimer>
#include <QtQmlIntegration>

#include <functional>
#include <optional>

namespace animehub::app {

// "Más tarde" in Descargas: what was added without starting, by series, until the person starts it
// or its hour comes. The queue does not know of it.
class LaterView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(animehub::app::DownloadSeriesModel* series READ series CONSTANT FINAL)
    // How many episodes, and how many of them some server has as far as it is known: the ones
    // start() takes.
    Q_PROPERTY(int count READ count NOTIFY changed FINAL)
    Q_PROPERTY(int ready READ ready NOTIFY changed FINAL)
    // "17 episodios · 3,0 GB", and "1 sin servidores disponibles" or nothing.
    Q_PROPERTY(QString summary READ summary NOTIFY changed FINAL)
    Q_PROPERTY(QString problem READ problem NOTIFY changed FINAL)
    // When all of it starts by itself: the minute of the day, or -1, and what it does with it as
    // the queue is: "Empiezan a las 23:00", "Pasan a la cola a las 23:00".
    Q_PROPERTY(int startMinute READ startMinute NOTIFY startChanged FINAL)
    Q_PROPERTY(QString startText READ startText NOTIFY startChanged FINAL)
    Q_PROPERTY(animehub::app::DownloadRequests* requests READ requests CONSTANT FINAL)
    // On view: how much it takes is looked for.
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged FINAL)

public:
    using Clock = std::function<QDateTime()>;

    LaterView(
        downloads::DownloadManager& downloads, library::LibraryService& library,
        AppSettings& settings, downloads::HeldSizes& sizes, QObject* parent = nullptr,
        Clock now = [] { return QDateTime::currentDateTime(); });

    [[nodiscard]] DownloadSeriesModel* series() {
        return &series_;
    }
    [[nodiscard]] int count() const {
        return count_;
    }
    [[nodiscard]] int ready() const {
        return ready_;
    }
    [[nodiscard]] QString summary() const {
        return summary_;
    }
    [[nodiscard]] QString problem() const {
        return problem_;
    }
    [[nodiscard]] int startMinute() const;
    [[nodiscard]] QString startText() const;
    [[nodiscard]] DownloadRequests* requests() {
        return &requests_;
    }
    [[nodiscard]] bool active() const {
        return active_;
    }
    void setActive(bool active);

    // Goes to the queue, or is forced: a series, or all of it without a slug. What no server has
    // stays while there is something else to start.
    Q_INVOKABLE void start(const QString& slug = {}, bool force = false);
    Q_INVOKABLE void startEpisode(qint64 id, bool force = false);
    // Its servers are looked for again.
    Q_INVOKABLE void lookAgain(const QString& slug);
    // Out of Descargas, with its undo.
    Q_INVOKABLE void remove(const QString& slug = {});
    // The same of several series, for what is chosen (DownloadsSelection): one change and one
    // notice.
    void start(const QStringList& slugs);
    void lookAgain(const QStringList& slugs);
    void remove(const QStringList& slugs);
    Q_INVOKABLE void removeEpisode(qint64 id);
    // What has just changed is in its rows at once, and not a moment later with what follows it.
    Q_INVOKABLE void catchUp();
    // What that hour would do, set at `now` (ms since the epoch): "Hoy a las 23:00", "Pasan a la
    // cola mañana a las 02:00".
    [[nodiscard]] Q_INVOKABLE QString chosenText(int minute, qint64 now) const;
    // The next time it is that minute of the day; -1, no hour.
    Q_INVOKABLE void setStart(int minute);

signals:
    void changed();
    void startChanged();
    void activeChanged();

private:
    // Of these series, or all of it.
    [[nodiscard]] QList<downloads::Task>
    tasks(const std::optional<QStringList>& slugs = std::nullopt) const;
    [[nodiscard]] DownloadSeriesRow rowOf(const QList<downloads::Task>& tasks);
    // What is known of how much they take: "376 MB", "unos 3,1 GB", "Buscando enlaces…".
    [[nodiscard]] QString sizeText(const QList<downloads::Task>& tasks) const;
    [[nodiscard]] QList<downloads::Task> missingOf(const QList<downloads::Task>& tasks) const;
    // What the library knows of a series, read once until it changes.
    struct Work {
        struct Episode {
            QString title;
            QUrl image;
        };
        QUrl poster;
        QHash<double, Episode> episodes;
    };
    [[nodiscard]] const Work& workOf(const QString& slug);
    void rebuild();
    // `why` goes in its notice, when something else than the person started it.
    void startThese(const QList<downloads::Task>& tasks, bool force, const QString& why = {});
    // Starts it all once its hour is here, or was while AnimeHub was closed: the notice says so.
    void watchClock();

    downloads::DownloadManager& downloads_;
    library::LibraryService& library_;
    AppSettings& settings_;
    downloads::HeldSizes& sizes_;
    Clock now_;
    DownloadRequests requests_;
    DownloadSeriesModel series_;
    int count_ = 0;
    int ready_ = 0;
    QString summary_;
    QString problem_;
    bool active_ = false;
    QTimer rebuild_timer_;
    QTimer clock_;
    QHash<QString, Work> works_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_LATER_VIEW_H
