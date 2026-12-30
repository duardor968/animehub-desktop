#ifndef ANIMEHUB_APP_FOCUS_PATH_H
#define ANIMEHUB_APP_FOCUS_PATH_H

#include "input_modality.h"

#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>

namespace animehub::app {

// What every page needs for the keyboard to go through it, done once for the whole window: Tab
// follows the rows of a list as they are seen, and whatever holds them scrolls until the item with
// the keyboard is in view, clear of what lies over its edges.
//
// A view with something pinned over its edges says how much of it that covers: `pinnedTop` and
// `pinnedBottom`. The window's tabs, over the pages that begin under them, count by themselves. One
// whose rows are on their way to another place says so with `settling`: it scrolls once they are
// there.
class FocusPath final : public QObject {
    Q_OBJECT

public:
    FocusPath(QQuickWindow* window, const InputModality* modality, qreal tabs_height);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    Q_INVOKABLE void reveal();

    QPointer<QQuickWindow> window_;
    const InputModality* modality_;
    qreal tabs_height_;
    bool revealing_ = false;
    QMetaObject::Connection settled_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_FOCUS_PATH_H
