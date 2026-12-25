#ifndef ANIMEHUB_APP_INPUT_MODALITY_H
#define ANIMEHUB_APP_INPUT_MODALITY_H

#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QQuickWindow>
#include <QtQmlIntegration>

namespace animehub::app {

// Whether the user is moving through the app with the keyboard, as a browser's :focus-visible
// decides it: a key press (not a shortcut) says yes, a press of the pointer says no. The focus
// ring (`FocusRing`) shows only while it is yes; Qt's `visualFocus` stays on the control that last
// had keyboard focus until another one takes it, so after a press that leaves that control focused
// it keeps its focus but no longer as keyboard focus.
// One per QML engine, like Theme: no global state.
// Must NOT be `final`: QML_ELEMENT / QML_SINGLETON instantiates QQmlElement<InputModality> which
// inherits from this class (MSVC C3246).
class InputModality : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool keyboard READ keyboard NOTIFY changed)
    // Of the pointer and the keyboard, the last that moved is the pointer: a hand on the table that
    // only makes it tremble does not count. What opens under either follows this one.
    Q_PROPERTY(bool pointing READ pointing NOTIFY changed)
    // The focus reason for a move the app makes itself (a page opening on its title, a popup
    // focusing its first control): Tab while the keyboard is in use, so the frame follows; Mouse
    // after the pointer, so the ring stays hidden.
    Q_PROPERTY(int reason READ reason NOTIFY changed)

public:
    explicit InputModality(QObject* parent = nullptr);

    [[nodiscard]] bool keyboard() const {
        return keyboard_;
    }
    [[nodiscard]] bool pointing() const {
        return pointing_;
    }
    [[nodiscard]] int reason() const {
        return keyboard_ ? Qt::TabFocusReason : Qt::MouseFocusReason;
    }

signals:
    void changed();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void set(bool keyboard, bool pointing);
    void scheduleSettle();
    // After a press: the focused control, if it still shows keyboard focus, keeps its focus
    // without the frame.
    void settle();

    QPointer<QQuickWindow> last_window_;
    // Where the pointer was when the keyboard took over.
    QPointF rested_;
    bool keyboard_ = false;
    bool pointing_ = true;
    bool settling_ = false;
    bool pointer_down_ = false;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_INPUT_MODALITY_H
