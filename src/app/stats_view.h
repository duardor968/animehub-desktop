#ifndef ANIMEHUB_APP_STATS_VIEW_H
#define ANIMEHUB_APP_STATS_VIEW_H

#include "history_view.h"
#include "library/library_service.h"

#include <QImage>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration>

#include <functional>
#include <memory>
#include <utility>

namespace animehub::app {

// What was watched in a week, a month, a year or ever: time, episodes, finished anime, when, by
// genre and by anime. Episodes and anime are those the library counts as watched. Time is what
// was really played and, for the episodes nobody timed, what they usually last: then it says "≈".
// By day, month or year, and in a row, only what was really played counts.
class StatsView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    // On view: only then is it worked out, and kept up to date.
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged FINAL)
    // A new period starts at the current one; previous() and next() go through them.
    Q_PROPERTY(Period period READ period WRITE setPeriod NOTIFY periodChanged FINAL)
    // What is on view is not of this period yet: a moment, with years of history.
    Q_PROPERTY(bool loading READ loading NOTIFY changed FINAL)
    // "Esta semana", "14 – 20 dic", "Diciembre", "2026", "Todo".
    Q_PROPERTY(QString periodText READ periodText NOTIFY changed FINAL)
    Q_PROPERTY(bool hasPrevious READ hasPrevious NOTIFY changed FINAL)
    Q_PROPERTY(bool hasNext READ hasNext NOTIFY changed FINAL)
    // Nothing was ever watched; nothing in this period.
    Q_PROPERTY(bool empty READ empty NOTIFY changed FINAL)
    Q_PROPERTY(bool periodEmpty READ periodEmpty NOTIFY changed FINAL)
    // [{key, caption, value, detail}]: time, episodes, finished, streak. `detail` may be empty:
    // "1963 sin fecha", "La más larga, 12 días", "1 h 20 min más que la semana pasada".
    Q_PROPERTY(QVariantList figures READ figures NOTIFY changed FINAL)
    // The period by days, months or, when it is long, years: [{label, name, timeText,
    // episodesText, watchedMs, episodes, timeShare, episodeShare, current, future}]; the shares
    // go from 0 to 1, the highest bar.
    Q_PROPERTY(QVariantList bars READ bars NOTIFY changed FINAL)
    Q_PROPERTY(QString barsCaption READ barsCaption NOTIFY changed FINAL)
    // Every genre, the most watched first: [{name, timeText, episodesText, share}]. An anime
    // counts in all of its own. The share is of time.
    Q_PROPERTY(QVariantList genres READ genres NOTIFY changed FINAL)
    // The ten most watched: [{slug, title, posterUrl, timeText, episodesText}].
    Q_PROPERTY(QVariantList works READ works NOTIFY changed FINAL)

public:
    // New values go last: the choice is saved.
    enum class Period { Week, Month, Year, All };
    Q_ENUM(Period)

    explicit StatsView(library::LibraryService& library, QObject* parent = nullptr,
                       std::function<QDate()> today = QDate::currentDate);

    [[nodiscard]] bool active() const {
        return active_;
    }
    void setActive(bool active);
    [[nodiscard]] DayWatch& day() {
        return day_;
    }
    [[nodiscard]] Period period() const {
        return period_;
    }
    void setPeriod(Period period);
    [[nodiscard]] QString periodText() const;
    [[nodiscard]] bool hasPrevious() const;
    [[nodiscard]] bool hasNext() const;
    [[nodiscard]] bool loading() const {
        return loading_;
    }
    [[nodiscard]] bool empty() const {
        return empty_;
    }
    [[nodiscard]] bool periodEmpty() const {
        return period_empty_;
    }
    [[nodiscard]] QVariantList figures() const {
        return figures_;
    }
    [[nodiscard]] QVariantList bars() const {
        return bars_;
    }
    [[nodiscard]] QString barsCaption() const {
        return bars_caption_;
    }
    [[nodiscard]] QVariantList genres() const {
        return genres_;
    }
    [[nodiscard]] QVariantList works() const {
        return works_;
    }

    // The one of today, whichever was on view.
    Q_INVOKABLE void showCurrent(Period period);
    Q_INVOKABLE void previous();
    Q_INVOKABLE void next();

signals:
    void activeChanged();
    void periodChanged();
    void changed();
    void message(const QString& text, bool problem);

private:
    struct Answer;

    void later();
    void refresh();
    void show(const Answer& answer);
    void step(int by);
    [[nodiscard]] QDate startOf(const QDate& day) const;
    [[nodiscard]] QDate stepped(const QDate& start, int by) const;
    [[nodiscard]] QDate last() const; // of the period shown

    library::LibraryService& library_;
    Period period_ = Period::Week;
    QDate start_;                    // of the period asked for; not used by All
    std::pair<Period, QDate> shown_; // what the figures are of; not valid before the first ones
    std::function<QDate()> now_;
    QDate today_;
    QDate first_day_; // of the history; not valid without one
    bool active_ = false;
    bool loading_ = false;
    bool empty_ = false;
    bool period_empty_ = false;
    int request_ = 0; // the one whose answer counts
    QVariantList figures_;
    QVariantList bars_;
    QString bars_caption_;
    QVariantList genres_;
    QVariantList works_;
    QTimer refresh_timer_;
    DayWatch day_;
};

// A year in review: what is worth telling of it, little or much, and an image of it to save or
// copy, with nothing of the person or the PC in it.
class YearView final : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by the application")

    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged FINAL)
    Q_PROPERTY(int year READ year WRITE setYear NOTIFY changed FINAL)
    // The year to offer before anything is read: this one in December or when it is the only one,
    // else the one that ended. Opening goes back from it to the last one with something.
    Q_PROPERTY(int offered READ offered CONSTANT FINAL)
    // What is on view is not of this year yet.
    Q_PROPERTY(bool loading READ loading NOTIFY changed FINAL)
    // From this one back to the first with something.
    Q_PROPERTY(QList<int> years READ years NOTIFY changed FINAL)
    Q_PROPERTY(bool empty READ empty NOTIFY changed FINAL)
    // What is worth telling, in order: [{key, caption, value, detail, slug, posterUrl}]; the last
    // three may be empty. Only what the year has.
    Q_PROPERTY(QVariantList highlights READ highlights NOTIFY changed FINAL)
    // The five most watched, as in StatsView.
    Q_PROPERTY(QVariantList works READ works NOTIFY changed FINAL)
    // The wide picture of the most watched that has one, to dress the page.
    Q_PROPERTY(QUrl artUrl READ artUrl NOTIFY changed FINAL)
    // Its twelve months, as the bars of StatsView.
    Q_PROPERTY(QVariantList months READ months NOTIFY changed FINAL)

    // The image: prepareImage() draws it, then it can be seen (`imageUrl`), saved and copied. It
    // is drawn again when what it tells changes.
    Q_PROPERTY(bool imageBusy READ imageBusy NOTIFY imageChanged FINAL)
    Q_PROPERTY(bool imageReady READ imageReady NOTIFY imageChanged FINAL)
    Q_PROPERTY(QUrl imageUrl READ imageUrl NOTIFY imageChanged FINAL)
    // "AnimeHub 2026.png", in the user's pictures.
    Q_PROPERTY(QUrl suggestedFile READ suggestedFile NOTIFY changed FINAL)

public:
    // `poster_cache`: the folder of the images' disk cache; only what is already there is used.
    YearView(library::LibraryService& library, QString poster_cache,
             std::function<void(const QImage&)> copy, QObject* parent = nullptr);
    ~YearView() override;

    [[nodiscard]] bool active() const {
        return active_;
    }
    void setActive(bool active);
    [[nodiscard]] DayWatch& day() {
        return day_;
    }
    [[nodiscard]] int year() const {
        return year_;
    }
    void setYear(int year);
    [[nodiscard]] int offered() const;
    [[nodiscard]] bool loading() const {
        return loading_;
    }
    [[nodiscard]] QList<int> years() const {
        return years_;
    }
    // Read, and there is nothing.
    [[nodiscard]] bool empty() const {
        return !loading_ && statistics_.episodes == 0 && statistics_.watchedMs == 0;
    }
    [[nodiscard]] QVariantList highlights() const {
        return highlights_;
    }
    [[nodiscard]] QVariantList works() const {
        return works_;
    }
    [[nodiscard]] QUrl artUrl() const {
        return art_url_;
    }
    [[nodiscard]] QVariantList months() const {
        return months_;
    }
    [[nodiscard]] bool imageBusy() const {
        return image_busy_;
    }
    [[nodiscard]] bool imageReady() const {
        return !image_.isNull();
    }
    [[nodiscard]] QUrl imageUrl() const {
        return image_url_;
    }
    [[nodiscard]] QUrl suggestedFile() const;

    Q_INVOKABLE void prepareImage(bool light);
    Q_INVOKABLE void saveImage(const QUrl& file);
    Q_INVOKABLE void copyImage();

signals:
    void activeChanged();
    void changed();
    void imageChanged();
    void message(const QString& text, bool problem);

private:
    struct Answer;

    void later();
    void refresh();
    void show(Answer answer);
    void dropImage();

    library::LibraryService& library_;
    QString poster_cache_;
    std::function<void(const QImage&)> copy_;
    bool active_ = false;
    bool loading_ = false;
    int request_ = 0; // the one whose answer counts
    int year_ = 0;
    int shown_ = 0; // the one what is on view is of; 0 before the first one
    QDate today_;
    QList<int> years_;
    library::Statistics statistics_;
    QVariantList highlights_;
    QVariantList works_;
    QUrl art_url_;
    QVariantList months_;
    QImage image_;
    QUrl image_url_;
    bool image_busy_ = false;
    bool image_light_ = false;
    int image_request_ = 0; // the one whose answer counts
    // What a worker comes back to, if the view still exists.
    std::shared_ptr<YearView*> alive_;
    QTimer refresh_timer_;
    DayWatch day_;
};

// What the image of a year tells.
struct YearCard {
    struct Work {
        QString title;
        QString detail;
        QUrl posterUrl;
        QImage poster; // null: its place carries the title
    };
    int year = 0;
    QList<std::pair<QString, QString>> figures; // caption and value, up to three
    QList<Work> works;                          // up to four
    QList<std::pair<QString, QString>> facts;   // caption and value, up to three
    QUrl artUrl;                                // of the most watched
    QImage art;                                 // null: nothing behind the figures
};

// Draws it, 1080 pixels wide, on any thread.
[[nodiscard]] QImage drawYearCard(const YearCard& card, const QString& font_family, bool light);

} // namespace animehub::app

#endif // ANIMEHUB_APP_STATS_VIEW_H
