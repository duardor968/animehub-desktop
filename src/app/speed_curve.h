#ifndef ANIMEHUB_APP_SPEED_CURVE_H
#define ANIMEHUB_APP_SPEED_CURVE_H

#include "speed_history.h"

#include <QBasicTimer>
#include <QColor>
#include <QQuickItem>
#include <QtQmlIntegration>

#include <functional>
#include <optional>

class QImage;

namespace animehub::app {

// What the history says of one instant.
class SpeedMoment {
    Q_GADGET
    QML_VALUE_TYPE(speedMoment)
    Q_PROPERTY(bool valid MEMBER valid FINAL)
    Q_PROPERTY(QString totalText MEMBER totalText FINAL)
    Q_PROPERTY(QString nativeText MEMBER nativeText FINAL)
    Q_PROPERTY(QString jdText MEMBER jdText FINAL)
    Q_PROPERTY(QString agoText MEMBER agoText FINAL)

public:
    bool valid = false;
    QString totalText;
    QString nativeText;
    QString jdText;
    QString agoText;

    bool operator==(const SpeedMoment&) const = default;
};

// The speed of the last minutes as a line that slides on by itself: AnimeHub's own under
// JDownloader's, with their light, and the limit. The stretches go to the graphics card once per
// reading and a shader draws them; a frame only says where the line is by now. Off the screen it
// neither moves nor asks for frames.
class SpeedCurve : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(animehub::app::SpeedHistory history READ history WRITE setHistory NOTIFY
                   historyChanged FINAL)
    // In bytes per second; 0, none.
    Q_PROPERTY(qreal limit MEMBER limit_ NOTIFY styleChanged FINAL)
    // Where it starts to appear, and how long it takes: 0, at once.
    Q_PROPERTY(qreal clear MEMBER clear_ NOTIFY clearChanged FINAL)
    Q_PROPERTY(qreal fade MEMBER fade_ NOTIFY styleChanged FINAL)
    Q_PROPERTY(qreal topRoom MEMBER top_room_ NOTIFY styleChanged FINAL)
    Q_PROPERTY(qreal stroke MEMBER stroke_ NOTIFY styleChanged FINAL)
    // How dense the body is, and how much light the line sheds; both 0, only lines.
    Q_PROPERTY(qreal body MEMBER body_ NOTIFY styleChanged FINAL)
    Q_PROPERTY(qreal glow MEMBER glow_ NOTIFY styleChanged FINAL)
    Q_PROPERTY(QColor tone MEMBER tone_ NOTIFY styleChanged FINAL)
    Q_PROPERTY(QColor second MEMBER second_ NOTIFY styleChanged FINAL)
    Q_PROPERTY(QColor limitTone MEMBER limit_tone_ NOTIFY styleChanged FINAL)
    // Without it, it goes on a second at a time.
    Q_PROPERTY(bool sliding MEMBER sliding_ NOTIFY styleChanged FINAL)

    // The x asked about, under the pointer; less than 0, none.
    Q_PROPERTY(qreal pointed READ pointed WRITE setPointed NOTIFY pointedChanged FINAL)
    Q_PROPERTY(animehub::app::SpeedMoment moment READ moment NOTIFY momentChanged FINAL)
    Q_PROPERTY(QPointF mark READ mark NOTIFY markChanged FINAL)
    // JDownloader has a part in what is on view.
    Q_PROPERTY(bool shared READ shared NOTIFY sharedChanged FINAL)

public:
    explicit SpeedCurve(QQuickItem* parent = nullptr);

    [[nodiscard]] const SpeedHistory& history() const {
        return history_;
    }
    void setHistory(const SpeedHistory& history);
    [[nodiscard]] qreal pointed() const {
        return pointed_;
    }
    void setPointed(qreal x);
    [[nodiscard]] const SpeedMoment& moment() const {
        return moment_;
    }
    [[nodiscard]] QPointF mark() const {
        return mark_;
    }
    [[nodiscard]] bool shared() const {
        return shared_;
    }

    // The keyboard: `readings` further on, or back when negative, from the one it was on or from
    // now. False once back at now.
    Q_INVOKABLE bool walk(int readings);
    Q_INVOKABLE void leave();

    // Where an instant is, by the present's clock, and a speed.
    [[nodiscard]] qreal xAt(qint64 at) const;
    [[nodiscard]] qreal yOf(qreal speed) const;
    // Tests bring their own; ms since the epoch.
    void setClock(std::function<qint64()> clock);
    [[nodiscard]] bool moving() const {
        return motion_.isActive();
    }
    // Everything of one frame: where the line is by now, its scale and what is said of it.
    void advance();

signals:
    void historyChanged();
    void clearChanged();
    void styleChanged();
    void pointedChanged();
    void momentChanged();
    void markChanged();
    void sharedChanged();

protected:
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData* data) override;
    void geometryChange(const QRectF& now, const QRectF& before) override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;
    void timerEvent(QTimerEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    [[nodiscard]] bool onScreen() const;
    [[nodiscard]] double perSecond() const; // px
    [[nodiscard]] qreal foot() const;
    [[nodiscard]] double timeAt(qreal x) const;
    [[nodiscard]] qreal xOf(double time) const;
    void lookAgain();
    void follow(double wanted, double seconds);
    void tell();
    void pace();
    [[nodiscard]] QImage painted(qreal ratio) const;

    SpeedHistory history_;
    SpeedLine line_;
    double line_until_ = 0; // how far line_ goes with nothing new
    bool line_changed_ = false;
    std::function<qint64()> clock_;
    qint64 now_ = 0;
    double end_ = 0;   // the time at the right edge, in line_'s seconds
    double scale_ = 0; // the logarithm of the speed at the top
    double scale_speed_ = 0;
    double scale_wanted_ = 0;

    qreal limit_ = 0;
    qreal clear_ = 0;
    qreal fade_ = 0;
    qreal top_room_ = 10;
    qreal stroke_ = 2;
    qreal body_ = 0;
    qreal glow_ = 0;
    QColor tone_;
    QColor second_;
    QColor limit_tone_;
    bool sliding_ = true;

    qreal pointed_ = -1;
    std::optional<qint64> walked_; // the reading the keyboard is on
    SpeedMoment moment_;
    QPointF mark_;
    bool shared_ = false;
    QBasicTimer motion_;
    int beat_ = 0;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_SPEED_CURVE_H
