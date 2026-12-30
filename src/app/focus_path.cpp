#include "focus_path.h"

#include <QKeyEvent>
#include <QMetaMethod>
#include <QMetaProperty>
#include <QQmlContext>
#include <QQmlEngine>

#include <algorithm>
#include <limits>
#include <utility>

namespace animehub::app {
namespace {

constexpr qreal kMargin = 16; // around what is brought into view: its ring, and what follows it

qreal number(const QObject* object, const char* property) {
    return object->property(property).toReal();
}

// A list makes its rows as it scrolls, so its children are in the order they were made, which is
// the one Tab follows: put in the order of the list, between its header and its footer. By their
// index, not by where they are: a row just made has no place until the list lays itself out.
void orderRows(const QQuickItem* view) {
    const auto* content = view->property("contentItem").value<QQuickItem*>();
    if (!content) {
        return;
    }
    // Asked first: the index they would find is the one of a row that holds the whole list.
    const auto* header = view->property("headerItem").value<QQuickItem*>();
    const auto* footer = view->property("footerItem").value<QQuickItem*>();
    const auto place = [header, footer](const QQuickItem* item) {
        if (item == header) {
            return -1;
        }
        if (item == footer) {
            return std::numeric_limits<int>::max();
        }
        auto index = item->property("index"); // as a required property, or in its context
        if (const auto* context = index.isValid() ? nullptr : qmlContext(item)) {
            index = context->contextProperty(QStringLiteral("index"));
        }
        return index.isValid() ? index.toInt() : -1;
    };
    auto rows = content->childItems();
    if (std::ranges::is_sorted(rows, {}, place)) {
        return;
    }
    std::ranges::stable_sort(rows, {}, place);
    for (qsizetype i = 1; i < rows.size(); ++i) {
        rows[i]->stackAfter(rows[i - 1]);
    }
}

void orderEveryList(const QQuickItem* item) {
    if (!item->isVisible()) {
        return;
    }
    if (item->inherits("QQuickItemView")) {
        orderRows(item);
    }
    const auto children = item->childItems();
    for (const auto* child : children) {
        orderEveryList(child);
    }
}

// How much of the view's top the window's tabs cover; a dialog is over them.
qreal underTabs(const QQuickItem* view, qreal tabs_height) {
    for (const auto* outer = view->parentItem(); outer; outer = outer->parentItem()) {
        if (outer->inherits("QQuickOverlay")) {
            return 0;
        }
    }
    return std::max(0.0, tabs_height - view->mapToScene({}).y());
}

void bringIntoView(const QQuickItem* item, QQuickItem* view, qreal tabs_height) {
    const auto top = std::max(underTabs(view, tabs_height), number(view, "pinnedTop")) + kMargin;
    const auto bottom = view->height() - number(view, "pinnedBottom") - kMargin;
    const auto box = item->mapRectToItem(view, item->boundingRect());
    qreal move = 0;
    if (box.top() < top || box.height() > bottom - top) {
        move = box.top() - top;
    } else if (box.bottom() > bottom) {
        move = box.bottom() - bottom;
    }
    const auto first = number(view, "originY") - number(view, "topMargin");
    const auto last = number(view, "originY") + number(view, "contentHeight") +
                      number(view, "bottomMargin") - view->height();
    const auto at = number(view, "contentY");
    const auto to = std::clamp(at + move, first, std::max(first, last));
    // What is taller than the room is not chased while it already fills it.
    const bool fills = box.top() <= top && box.bottom() >= bottom;
    if (move != 0 && !fills && to != at) {
        view->setProperty("contentY", to);
    }
}

} // namespace

FocusPath::FocusPath(QQuickWindow* window, const InputModality* modality, qreal tabs_height)
    : QObject(window), window_(window), modality_(modality), tabs_height_(tabs_height) {
    window->installEventFilter(this);
    // Once what gave it the keyboard is done: a page that opens on it lays itself out first.
    connect(window, &QQuickWindow::activeFocusItemChanged, this, [this] {
        if (!std::exchange(revealing_, true)) {
            QMetaObject::invokeMethod(this, &FocusPath::reveal, Qt::QueuedConnection);
        }
    });
}

bool FocusPath::eventFilter(QObject* /*watched*/, QEvent* event) {
    if (event->type() == QEvent::KeyPress) {
        const auto key = static_cast<const QKeyEvent*>(event)->key();
        if (key == Qt::Key_Tab || key == Qt::Key_Backtab) {
            orderEveryList(window_->contentItem());
        }
    }
    return false;
}

void FocusPath::reveal() {
    revealing_ = false;
    disconnect(settled_);
    const auto* item = window_->activeFocusItem();
    if (!item || !modality_->keyboard()) {
        return;
    }
    for (auto* outer = item->parentItem(); outer; outer = outer->parentItem()) {
        const auto* content = outer->inherits("QQuickFlickable")
                                  ? outer->property("contentItem").value<QQuickItem*>()
                                  : nullptr;
        if (!content || !content->isAncestorOf(item) || outer->height() <= 0) {
            continue;
        }
        if (outer->property("settling").toBool()) {
            const auto* view = outer->metaObject();
            settled_ =
                connect(outer, view->property(view->indexOfProperty("settling")).notifySignal(),
                        this, metaObject()->method(metaObject()->indexOfMethod("reveal()")),
                        Qt::SingleShotConnection);
            return;
        }
        bringIntoView(item, outer, tabs_height_);
    }
}

} // namespace animehub::app
