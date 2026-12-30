#ifndef ANIMEHUB_APP_DOWNLOADS_SELECTION_H
#define ANIMEHUB_APP_DOWNLOADS_SELECTION_H

#include "downloads_view.h"
#include "later_view.h"

#include <QSet>
#include <QtQmlIntegration>

namespace animehub::app {

// The series chosen in Descargas and what can be done with all of them at once: the bar says it and
// does it from here, so that both are the same. They are of one section and on view in it. Kept by
// their slug, they stay chosen while the queue moves under them; what leaves the section, or is
// folded with it, is chosen no more.
class DownloadsSelection : public QObject {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(
        animehub::app::DownloadsView* downloads READ downloads WRITE setDownloads REQUIRED FINAL)
    Q_PROPERTY(animehub::app::LaterView* later READ later WRITE setLater REQUIRED FINAL)

    Q_PROPERTY(int count READ count NOTIFY chosenChanged FINAL)
    // What follows is of the last ones chosen, also once there are none: the bar says it as it
    // goes.
    Q_PROPERTY(Section section READ section NOTIFY chosenChanged FINAL)
    Q_PROPERTY(QString text READ text NOTIFY factsChanged FINAL) // "3 animes"
    // Nothing else goes with "Seleccionar todo".
    Q_PROPERTY(bool everything READ everything NOTIFY factsChanged FINAL)
    Q_PROPERTY(bool canPause READ canPause NOTIFY factsChanged FINAL)
    Q_PROPERTY(bool canRetryNow READ canRetryNow NOTIFY factsChanged FINAL)
    Q_PROPERTY(bool canForce READ canForce NOTIFY factsChanged FINAL)
    Q_PROPERTY(bool canMoveFirst READ canMoveFirst NOTIFY factsChanged FINAL)
    Q_PROPERTY(bool canMoveLast READ canMoveLast NOTIFY factsChanged FINAL)
    Q_PROPERTY(bool canMoveToLater READ canMoveToLater NOTIFY factsChanged FINAL)
    // The one that makes them go: "Reanudar", "Reintentar fallidos", "Descargar (17)"; empty when
    // nothing does.
    Q_PROPERTY(Main mainAction READ mainAction NOTIFY factsChanged FINAL)
    Q_PROPERTY(QString mainText READ mainText NOTIFY factsChanged FINAL)
    // "Reintentar fallidos", when there is something to resume before it.
    Q_PROPERTY(QString retryText READ retryText NOTIFY factsChanged FINAL)
    // "Cancelar 14 episodios…", "Quitar de Más tarde", "Quitar…": it asks where one series does.
    Q_PROPERTY(QString removeText READ removeText NOTIFY factsChanged FINAL)

public:
    enum class Section {
        None,
        Line, // the one on top, the others transferring and the ones that follow
        Later,
        Completed,
    };
    Q_ENUM(Section)
    enum class Main { Nothing, Resume, Retry, Start, LookAgain };
    Q_ENUM(Main)

    explicit DownloadsSelection(QObject* parent = nullptr);

    [[nodiscard]] DownloadsView* downloads() const {
        return downloads_;
    }
    void setDownloads(DownloadsView* downloads);
    [[nodiscard]] LaterView* later() const {
        return later_;
    }
    void setLater(LaterView* later);

    [[nodiscard]] int count() const {
        return static_cast<int>(chosen_.size());
    }
    [[nodiscard]] Section section() const {
        return section_;
    }
    [[nodiscard]] QString text() const {
        return facts_.text;
    }
    [[nodiscard]] bool everything() const {
        return facts_.everything;
    }
    [[nodiscard]] bool canPause() const {
        return facts_.canPause;
    }
    [[nodiscard]] bool canRetryNow() const {
        return facts_.canRetryNow;
    }
    [[nodiscard]] bool canForce() const {
        return facts_.canForce;
    }
    [[nodiscard]] bool canMoveFirst() const {
        return facts_.canMoveFirst;
    }
    [[nodiscard]] bool canMoveLast() const {
        return facts_.canMoveLast;
    }
    [[nodiscard]] bool canMoveToLater() const {
        return facts_.canMoveToLater;
    }
    [[nodiscard]] Main mainAction() const {
        return facts_.main;
    }
    [[nodiscard]] QString mainText() const {
        return facts_.mainText;
    }
    [[nodiscard]] QString retryText() const {
        return facts_.retryText;
    }
    [[nodiscard]] QString removeText() const {
        return facts_.removeText;
    }

    [[nodiscard]] Q_INVOKABLE bool holds(animehub::app::DownloadsSelection::Section section,
                                         const QString& slug) const;
    // In or out, or with `extend` all between the last one chosen and it. Another section lets go
    // of what was chosen in the one before.
    Q_INVOKABLE void choose(animehub::app::DownloadsSelection::Section section, const QString& slug,
                            bool extend = false);
    // All under the heading of `part`, or of the last one chosen, besides what is chosen of its
    // section. The one on top has no heading: it goes with those that come after it.
    Q_INVOKABLE void chooseAll(animehub::app::DownloadSeriesModel* part = nullptr);
    Q_INVOKABLE void clear();
    // The videos there are of all of them.
    [[nodiscard]] Q_INVOKABLE QList<QUrl> files() const;
    // The rows of `part` are not on view, or are again.
    Q_INVOKABLE void fold(animehub::app::DownloadSeriesModel* part, bool folded);

    Q_INVOKABLE void act(); // the main action
    Q_INVOKABLE void pause();
    Q_INVOKABLE void retry();
    Q_INVOKABLE void retryNow();
    Q_INVOKABLE void force();
    Q_INVOKABLE void moveFirst();
    Q_INVOKABLE void moveLast();
    Q_INVOKABLE void moveToLater();
    // Asks first, once for all of them, when something downloaded is lost or stays on disk:
    // confirmRemoval() goes on with what the question said and is still there, whatever came since.
    Q_INVOKABLE void remove();
    // With `bin`, the videos of the finished ones go to the bin too.
    Q_INVOKABLE void confirmRemoval(bool bin = false);

signals:
    void chosenChanged();
    void factsChanged();
    void removalAsked(const QString& question, const QString& detail, const QString& action);

private:
    struct Facts {
        QString text;
        bool everything = false;
        bool canPause = false;
        bool canRetryNow = false;
        bool canForce = false;
        bool canMoveFirst = false;
        bool canMoveLast = false;
        bool canMoveToLater = false;
        Main main = Main::Nothing;
        QString mainText;
        QString retryText;
        QString removeText;

        bool operator==(const Facts&) const = default;
    };
    // What taking them out comes to.
    struct Removal {
        Section section = Section::None;
        using Episode = std::pair<QString, qint64>; // its series and its task
        QList<Episode> unfinished;
        QList<Episode> finished;
        int running = 0; // of those unfinished
        qint64 lostBytes = 0;
        int lost = 0;     // episodes
        QString lostName; // of the first of those
        int files = 0;
        qint64 fileBytes = 0;
        QString title; // of the only one

        [[nodiscard]] bool asks() const {
            return section == Section::Line ? lost > 0 : files > 0;
        }
    };

    using Rows = QList<const DownloadSeriesRow*>;

    void follow(DownloadSeriesModel* part);
    // In the order they are seen.
    [[nodiscard]] QList<DownloadSeriesModel*> partsOf(Section section) const;
    [[nodiscard]] Rows onView(const QList<DownloadSeriesModel*>& parts) const;
    [[nodiscard]] Rows onView(Section section) const;
    [[nodiscard]] Rows chosenRows() const;
    // Of the chosen ones, all or those that say yes.
    [[nodiscard]] QStringList slugs(bool DownloadSeriesRow::* says = nullptr) const;
    // Where the last one was chosen.
    [[nodiscard]] DownloadSeriesModel* here() const;
    [[nodiscard]] Rows allWith(DownloadSeriesModel* part) const;
    void set(Section section, QSet<QString> chosen);
    void refreshLater();
    void refresh();
    void readFacts();
    [[nodiscard]] Removal removal() const;

    DownloadsView* downloads_ = nullptr;
    LaterView* later_ = nullptr;
    QSet<const DownloadSeriesModel*> folded_;
    Section section_ = Section::None;
    QSet<QString> chosen_;
    QString from_; // where a span starts
    Facts facts_;
    Removal asked_;
    bool refreshing_ = false;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_DOWNLOADS_SELECTION_H
