#include "input_modality.h"

#include <QFocusEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickItem>
#include <QTimer>
#include <QVariant>

namespace animehub::app {
namespace {

bool modifierOnly(int key) {
    switch (key) {
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Meta:
    case Qt::Key_Alt:
    case Qt::Key_AltGr:
    case Qt::Key_CapsLock:
    case Qt::Key_NumLock:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
        return true;
    default:
        return false;
    }
}

// A text field shows where the caret is however it got focus: nothing to settle.
bool takesText(const QQuickItem* item) {
    return item->inherits("QQuickTextInput") || item->inherits("QQuickTextEdit");
}

} // namespace

InputModality::InputModality(QObject* parent) : QObject(parent) {
    if (auto* app = QCoreApplication::instance()) {
        app->installEventFilter(this);
    }
}

bool InputModality::eventFilter(QObject* watched, QEvent* event) {
    // Every event passes through here once per receiver; only those meant for a window count.
    if (!watched->isWindowType()) {
        return false;
    }
    if (auto* quick = qobject_cast<QQuickWindow*>(watched)) {
        last_window_ = quick;
    } else if (auto* focus = qobject_cast<QQuickWindow*>(QGuiApplication::focusWindow())) {
        last_window_ = focus;
    }
    switch (event->type()) {
    case QEvent::KeyPress: {
        const auto* key = static_cast<QKeyEvent*>(event);
        // A shortcut (Ctrl+F) is not moving through the app; Shift+Tab and Ctrl with an arrow are.
        const bool arrow = key->key() >= Qt::Key_Left && key->key() <= Qt::Key_Down;
        const auto shortcut =
            key->modifiers() & (arrow ? Qt::AltModifier | Qt::MetaModifier
                                      : Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
        if (!modifierOnly(key->key()) && !shortcut) {
            set(true, false);
        }
        break;
    }
    case QEvent::MouseMove: {
        constexpr int kTremble = 4;
        const auto at = static_cast<const QMouseEvent*>(event)->globalPosition();
        if (pointing_) {
            rested_ = at;
        } else if ((at - rested_).manhattanLength() >= kTremble) {
            set(keyboard_, true);
        }
        break;
    }
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::TouchBegin:
    case QEvent::TabletPress:
        // Never settle focus mid-press: clearing focus while a button is held triggers
        // QQuickAbstractButton::focusOutEvent() -> handleUngrab() and cancels the click.
        pointer_down_ = true;
        set(false, true);
        break;
    case QEvent::MouseButtonRelease: {
        const auto* mouse = static_cast<const QMouseEvent*>(event);
        pointer_down_ = mouse->buttons() != Qt::NoButton;
        set(false, true);
        if (!pointer_down_) {
            scheduleSettle();
        }
        break;
    }
    case QEvent::TouchEnd:
    case QEvent::TouchCancel:
    case QEvent::TabletRelease:
        pointer_down_ = false;
        set(false, true);
        scheduleSettle();
        break;
    case QEvent::WindowDeactivate:
    case QEvent::UngrabMouse:
        pointer_down_ = false;
        break;
    case QEvent::FocusIn:
        // Re-activating the window in pointer mode must not bring back a keyboard focus frame.
        if (!keyboard_ &&
            static_cast<QFocusEvent*>(event)->reason() == Qt::ActiveWindowFocusReason) {
            scheduleSettle();
        }
        break;
    case QEvent::WindowActivate:
        if (!keyboard_) {
            scheduleSettle();
        }
        break;
    default:
        break;
    }
    return false;
}

void InputModality::set(bool keyboard, bool pointing) {
    if (keyboard_ != keyboard || pointing_ != pointing) {
        keyboard_ = keyboard;
        pointing_ = pointing;
        emit changed();
    }
}

void InputModality::scheduleSettle() {
    // Once the press or activation has done its work: it may have moved focus itself.
    if (!settling_) {
        settling_ = true;
        QTimer::singleShot(0, this, &InputModality::settle);
    }
}

void InputModality::settle() {
    settling_ = false;
    if (keyboard_ || pointer_down_ || QGuiApplication::mouseButtons() != Qt::NoButton) {
        return;
    }
    auto* window = qobject_cast<QQuickWindow*>(QGuiApplication::focusWindow());
    if (!window) {
        window = last_window_.data();
    }
    auto* item = window ? window->activeFocusItem() : nullptr;
    if (!item || takesText(item)) {
        return;
    }
    const bool visual_focus = item->property("visualFocus").toBool();
    const QVariant focus_reason = item->property("focusReason");
    const bool other_focus_reason =
        focus_reason.isValid() && focus_reason.value<Qt::FocusReason>() == Qt::OtherFocusReason;
    if (!visual_focus && !other_focus_reason) {
        return;
    }
    // A control shows its ring on keyboard focus, not on MouseFocusReason: giving the same focus
    // back with the pointer's reason hides the ring while keeping active focus intact.
    item->setFocus(false, Qt::OtherFocusReason);
    item->forceActiveFocus(Qt::MouseFocusReason);
}

} // namespace animehub::app
