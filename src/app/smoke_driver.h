#pragma once

// Debug builds only: lets scripts/smoke.py walk the interface. The app connects to the script's
// port and answers one JSON object per line: find, click, type, wait, look. The input goes
// straight to the hidden window, never through the desktop.
#ifndef QT_NO_DEBUG

#include "app_settings.h"
#include "downloads_view.h"
#include "smoke_stage.h"
#include "update_view.h"

#include <QAccessible>
#include <QClipboard>
#include <QDir>
#include <QExposeEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMetaEnum>
#include <QNetworkProxy>
#include <QPointer>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QShowEvent>
#include <QStyleHints>
#include <QTcpSocket>
#include <QWheelEvent>
#include <private/qaccessibilityhints_p.h>
#include <private/qquickwindow_p.h>

#include <algorithm>
#include <ranges>

// Qt Test's own way in: unlike an event made by hand, it knows where the button went down, which is
// how a click is told from a drag.
QT_BEGIN_NAMESPACE
Q_GUI_EXPORT void qt_handleMouseEvent(QWindow* window, const QPointF& local, const QPointF& global,
                                      Qt::MouseButtons state, Qt::MouseButton button,
                                      QEvent::Type type, Qt::KeyboardModifiers mods, int timestamp);
QT_END_NAMESPACE

namespace animehub::app::smoke {
// Qt only reads the system's contrast and motion settings, which a walk never touches: an explicit
// instantiation may name the private members that hold them.
template <auto Contrast, auto Motion> struct HintsAccess {
    friend void prefer(QAccessibilityHintsPrivate& hints, Qt::ContrastPreference contrast,
                       Qt::MotionPreference motion) {
        hints.*Contrast = contrast;
        hints.*Motion = motion;
    }
};
template struct HintsAccess<&QAccessibilityHintsPrivate::m_contrastPreference,
                            &QAccessibilityHintsPrivate::m_motionPreference>;
void prefer(QAccessibilityHintsPrivate& hints, Qt::ContrastPreference contrast,
            Qt::MotionPreference motion);

class Driver {
public:
    Driver(QQuickWindow* window, QNetworkAccessManager* network, AppSettings* settings,
           DownloadsView* downloads, UpdateView* updater, quint16 port)
        : stage_(window, network), settings_(settings), downloads_(downloads), updater_(updater) {
        // Qt draws every frame of a hidden window on a graphics device it builds for that frame
        // alone, seconds of work on some PCs. Told for a moment that the window is in view, it
        // builds one that lasts. Only Qt's own notes change: the system never shows the window.
        auto* notes = QWindowPrivate::get(window);
        notes->visible = notes->exposed = true;
        QShowEvent shown;
        QCoreApplication::sendEvent(window, &shown);
        QExposeEvent exposed(QRect(QPoint(), window->size()));
        QCoreApplication::sendEvent(window, &exposed);
        notes->visible = notes->exposed = false;
        // What a window on the screen gets when it comes to the front. The style draws its frame
        // around the control with the keyboard when the application says which one it is.
        QObject::connect(window, &QWindow::focusObjectChanged, qGuiApp,
                         &QGuiApplication::focusObjectChanged);
        window->contentItem()->forceActiveFocus(Qt::ActiveWindowFocusReason);
        QGuiApplication::styleHints()->setCursorFlashTime(0); // a caret that is always there
        // The same walk on every machine: a server, as the one of the CI, has its animations off.
        setHints(Qt::ContrastPreference::NoPreference, Qt::MotionPreference::NoPreference);
        socket_.setProxy(QNetworkProxy::NoProxy);
        QObject::connect(&socket_, &QTcpSocket::readyRead, &socket_, [this] { read(); });
        QObject::connect(&socket_, &QTcpSocket::disconnected, &socket_,
                         [] { QCoreApplication::exit(0); });
        QObject::connect(&socket_, &QTcpSocket::errorOccurred, &socket_, [this] {
            if (socket_.state() != QAbstractSocket::ConnectedState)
                QCoreApplication::exit(9);
        });
        socket_.connectToHost(QHostAddress(QHostAddress::LocalHost), port);
    }
    Q_DISABLE_COPY_MOVE(Driver)
    ~Driver() {
        socket_.disconnect();
    }

private:
    static void setHints(Qt::ContrastPreference contrast, Qt::MotionPreference motion) {
        auto* hints = const_cast<QAccessibilityHints*>(qGuiApp->styleHints()->accessibility());
        prefer(*static_cast<QAccessibilityHintsPrivate*>(QObjectPrivate::get(hints)), contrast,
               motion);
        emit hints->contrastPreferenceChanged(contrast);
        emit hints->motionPreferenceChanged(motion);
    }

    void read() {
        while (socket_.canReadLine()) {
            const auto request = QJsonDocument::fromJson(socket_.readLine()).object();
            QJsonObject answer;
            error_.clear();
            // What the last request left for the next turn of the loop (Qt.callLater) comes before
            // this one: Windows may hand over the line first.
            QCoreApplication::sendPostedEvents();
            const auto value = run(request);
            Stage::discard();
            if (stage_.window()->isVisible())
                error_ = QStringLiteral("the hidden window was shown");
            if (error_.isEmpty())
                answer.insert(QStringLiteral("ok"), value);
            else
                answer.insert(QStringLiteral("error"), error_);
            socket_.write(QJsonDocument(answer).toJson(QJsonDocument::Compact) + '\n');
        }
    }

    QJsonValue fail(const QString& error) {
        error_ = error;
        return {};
    }

    QJsonValue run(const QJsonObject& request) {
        const auto name = request.value(QStringLiteral("do")).toString();
        const auto text = request.value(QStringLiteral("text")).toString();
        const auto selector = request.value(QStringLiteral("on")).toObject();
        if (name == u"settle")
            return settle();
        if (name == u"find") {
            stage_.draw(); // a hidden window lays out what has just arrived only then
            QJsonArray found;
            for (const auto* object : find(selector))
                found.append(describe(object));
            return found;
        }
        if (name == u"focus") {
            const auto* item = stage_.window()->activeFocusItem();
            if (!item)
                return {};
            auto described = describe(item);
            described.insert(QStringLiteral("framed"), framed(item));
            return described;
        }
        if (name == u"clipboard")
            return QGuiApplication::clipboard() ? QGuiApplication::clipboard()->text() : QString();
        if (name == u"click" && request.value(QStringLiteral("quick")).toBool())
            return pressAgain(selector);
        if (name == u"wheel")
            return wheel(selector, request);
        if (name == u"frames")
            return frames(selector, request.value(QStringLiteral("js")).toString(),
                          request.value(QStringLiteral("count")).toInt());
        if (name == u"click" || name == u"hover")
            return point(selector, name == u"click",
                         request.value(QStringLiteral("button")).toString() == u"right"
                             ? Qt::RightButton
                             : Qt::LeftButton,
                         modifiers(request));
        if (name == u"drag")
            return drag(selector, request.value(QStringLiteral("by")).toDouble());
        if (name == u"step") { // the pointer at a place of the window, and a frame so much later
            const auto place = request.value(QStringLiteral("at")).toArray();
            const auto button = request.value(QStringLiteral("button")).toString();
            const auto held = [this] { return pressed_ ? Qt::LeftButton : Qt::NoButton; };
            if (!place.isEmpty())
                pointer(QEvent::MouseMove, pointed_ = {place[0].toDouble(), place[1].toDouble()},
                        Qt::NoButton, held());
            if (!button.isEmpty()) {
                const bool right = button.startsWith(u"right-");
                const bool down = button == u"down" || button == u"right-down";
                const auto kind = right ? Qt::RightButton : Qt::LeftButton;
                if (!right)
                    pressed_ = down;
                pointer(down ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease, pointed_,
                        kind, down ? kind : Qt::NoButton, modifiers(request));
                if (!down && right)
                    for (auto* menu : openPopups())
                        if (const auto* parent = menu->property("parent").value<QQuickItem*>();
                            parent && menu->inherits("QQuickMenu")) {
                            const auto corner = parent->mapFromScene(pointed_);
                            menu->setProperty("x", corner.x());
                            menu->setProperty("y", corner.y());
                        }
            }
            stage_.step(request.value(QStringLiteral("ms")).toInt());
            const auto file = request.value(QStringLiteral("file")).toString();
            const auto picture = stage_.window()->grabWindow();
            if (!file.isEmpty() && !picture.save(file))
                return fail(QStringLiteral("unsaved frame: ") + file);
            return true;
        }
        if (name == u"key")
            return press(text, request.value(QStringLiteral("quick")).toBool());
        if (name == u"type") {
            for (const auto character : text) {
                key(0, Qt::NoModifier, character);
                stage_.draw(); // nobody types two letters in one frame
            }
            return settle();
        }
        if (name == u"eval" || name == u"wait")
            return evaluate(selector, request.value(QStringLiteral("js")).toString(),
                            name == u"wait" ? request.value(QStringLiteral("ms")).toInt(10'000)
                                            : 0);
        if (name == u"away") { // the pointer off everything, and with it any hover or tooltip
            pointer(QEvent::MouseMove, {}, Qt::NoButton, Qt::NoButton);
            return true;
        }
        if (name == u"shot") {
            const auto file = request.value(QStringLiteral("file")).toString();
            const auto settled = settle(true);
            if (!error_.isEmpty())
                return settled;
            QDir().mkpath(QFileInfo(file).absolutePath());
            constexpr int kFastPng = 80; // lossless as any, a little larger
            // Drawn from nothing: how Qt smooths some letters depends on what the scene was
            // before, and two runs would differ in it.
            QQuickWindowPrivate::get(stage_.window())->cleanupNodesOnShutdown();
            const auto picture = stage_.window()->grabWindow();
            if (picture.isNull() || !picture.save(file, "PNG", kFastPng))
                return fail(QStringLiteral("empty or unsaved capture: ") + file);
            notePopups();
            const auto before = request.value(QStringLiteral("before")).toString();
            return !before.isEmpty() && differs(picture, QImage(before));
        }
        if (name == u"popups")
            return popups();
        if (name == u"contrast") { // the system's high contrast and reduced motion, both on
            setHints(Qt::ContrastPreference::HighContrast, Qt::MotionPreference::ReducedMotion);
            return settle();
        }
        // What only a real download, JDownloader or a published update would bring.
        if (name == u"offer") {
            downloads_->previewOffer(text == u"servers" ? DownloadsView::Offer::Servers
                                                        : DownloadsView::Offer::JDownloader,
                                     request.value(QStringLiteral("title")).toString(), 5,
                                     {api::Provider::OneFichier, api::Provider::Mp4Upload});
            return true;
        }
        if (name == u"update") {
            updater_->previewState(text);
            if (text == u"confirm-restart")
                updater_->requestRestartConfirmation();
            return true;
        }
        if (name == u"versions") { // the history of versions of an app that has had many
            QList<update::ReleaseNoteEntry> entries;
            for (const auto& value : request.value(QStringLiteral("rows")).toArray()) {
                const auto row = value.toObject();
                const auto version = row.value(QStringLiteral("version")).toString();
                entries.append({.version = version,
                                .tag = u'v' + version,
                                .date = row.value(QStringLiteral("date")).toString(),
                                .notes = row.value(QStringLiteral("notes")).toString()});
            }
            updater_->setReleaseNotesEntries(entries);
            return true;
        }
        if (name == u"speed") {
            // Each one: how many seconds ago, the total and AnimeHub's own, in bytes per second.
            const auto readings = request.value(QStringLiteral("readings")).toArray();
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            for (const auto& each : readings) {
                const auto reading = each.toArray();
                downloads_->recordSpeed({.at = now - std::llround(reading.at(0).toDouble() * 1000),
                                         .total = reading.at(1).toInteger(),
                                         .native = reading.at(2).toInteger()});
            }
            return true;
        }
        if (name == u"pick-player") {
            const auto path = request.value(QStringLiteral("path")).toString();
            settings_->setPlayerExecutablePicker(
                [path](platform::PlayerId, const QString&) { return path; });
            return true;
        }
        return fail(QStringLiteral("unknown command: ") + name);
    }

    QJsonValue settle(bool capture = false) {
        if (!stage_.settle(capture))
            return fail(QStringLiteral("still loading"));
        return true;
    }

    // Whether two captures look different. The same text drawn twice varies in a few levels (it
    // depends on where its letters fell in the glyph cache), under a thousandth of the pixels: a
    // difference is one pixel past that, or a slighter one, as another grey, over an area.
    static bool differs(const QImage& one, const QImage& other) {
        if (one.size() != other.size())
            return true;
        const auto a = one.convertToFormat(QImage::Format_RGB32);
        const auto b = other.convertToFormat(QImage::Format_RGB32);
        qsizetype slight = 0;
        for (int y = 0; y < a.height(); ++y) {
            const auto* p = reinterpret_cast<const QRgb*>(a.constScanLine(y));
            const auto* q = reinterpret_cast<const QRgb*>(b.constScanLine(y));
            for (int x = 0; x < a.width(); ++x) {
                const int most = std::max({std::abs(qRed(p[x]) - qRed(q[x])),
                                           std::abs(qGreen(p[x]) - qGreen(q[x])),
                                           std::abs(qBlue(p[x]) - qBlue(q[x]))});
                if (most > 12)
                    return true;
                slight += most > 0;
            }
        }
        return slight * 200 > qsizetype{a.width()} * a.height();
    }

    // "File.id" as written in the QML, or the type's own name.
    static QString qmlId(const QObject* object) {
        const auto* context = qmlContext(object);
        if (!context)
            return {};
        const auto id = context->nameForObject(object);
        const auto file = QFileInfo(context->baseUrl().path()).completeBaseName();
        return id.isEmpty() ? QString() : file + u'.' + id;
    }
    static QString typeName(const QObject* object) {
        const auto name = QString::fromLatin1(object->metaObject()->className());
        return name.section(QStringLiteral("_QML"), 0, 0);
    }
    static QStringList labels(const QObject* object) {
        QStringList texts;
        for (const auto* property : {"text", "title", "placeholderText"})
            if (const auto value = object->property(property).toString(); !value.isEmpty())
                texts.append(value);
        for (const auto* child : object->children())
            if (child->inherits("QQuickAccessibleAttached"))
                if (const auto value = child->property("name").toString(); !value.isEmpty())
                    texts.append(value);
        return texts;
    }
    // What it is for whoever does not see it: "Button", "ListItem", "Link", "Heading"…
    static QString role(const QObject* object) {
        const auto* item = QAccessible::queryAccessibleInterface(const_cast<QObject*>(object));
        const auto role = item ? item->role() : QAccessible::NoRole;
        return QString::fromLatin1(QMetaEnum::fromType<QAccessible::Role>().valueToKey(role));
    }
    static bool shown(const QObject* object) {
        if (const auto* item = qobject_cast<const QQuickItem*>(object))
            return item->isVisible() && item->width() > 0 && item->height() > 0;
        return object->property("visible").toBool();
    }
    static bool pressable(const QObject* object) {
        return object->metaObject()->indexOfSignal("clicked()") >= 0;
    }

    // Whether it shows that it has the keyboard: a frame of its own, or the caret of a text.
    bool framed(const QQuickItem* item) const {
        if (item->inherits("QQuickTextInput") || item->inherits("QQuickTextEdit"))
            return true;
        const auto inside = stage_.objects(const_cast<QQuickItem*>(item));
        return std::ranges::any_of(inside, [item](const QObject* object) {
            return typeName(object) == u"FocusRing" && shown(object) &&
                   object->property("target").value<QQuickItem*>() == item;
        });
    }

    QJsonObject describe(const QObject* object) const {
        QJsonObject result{{QStringLiteral("type"), typeName(object)},
                           {QStringLiteral("role"), role(object)},
                           {QStringLiteral("id"), qmlId(object)},
                           {QStringLiteral("name"), object->objectName()},
                           {QStringLiteral("labels"), QJsonArray::fromStringList(labels(object))},
                           {QStringLiteral("shown"), shown(object)}};
        if (const auto* item = qobject_cast<const QQuickItem*>(object)) {
            const auto box = item->mapRectToScene(item->boundingRect());
            result.insert(QStringLiteral("enabled"), item->isEnabled());
            result.insert(QStringLiteral("box"),
                          QJsonArray{box.x(), box.y(), box.width(), box.height()});
        }
        return result;
    }

    // label (exact) or like (a part of it), with its role: what a person finds it by, and what is
    // still there when a page moves it. list: a list or a grid. name (objectName), id, type; in:
    // only inside another;
    // hidden: also what is not shown; nth: one of several, from the end if negative.
    QList<QObject*> find(const QJsonObject& selector) const {
        QObject* root = nullptr;
        if (const auto outer = selector.value(QStringLiteral("in")).toObject(); !outer.isEmpty()) {
            const auto found = find(outer);
            if (found.isEmpty())
                return {};
            root = found.first();
            // A popup is an object; what it shows hangs from its item.
            if (root->inherits("QQuickPopup"))
                if (auto* content = root->property("contentItem").value<QQuickItem*>())
                    root = content->parentItem();
        }
        const auto text = [&selector](const char* key) {
            return selector.value(QLatin1StringView(key)).toString();
        };
        const auto name = text("name");
        const auto id = text("id");
        const auto type = text("type");
        const auto wanted = text("role");
        const auto label = text("label");
        const auto like = text("like");
        const bool list = selector.value(QStringLiteral("list")).toBool();
        const bool hidden = selector.value(QStringLiteral("hidden")).toBool();
        QList<QObject*> result;
        const auto all = stage_.objects(root);
        for (auto* object : all) {
            if ((!name.isEmpty() && object->objectName() != name) ||
                (!type.isEmpty() && typeName(object) != type) ||
                (!id.isEmpty() && qmlId(object) != id) || (!hidden && !shown(object)))
                continue;
            if (!label.isEmpty() || !like.isEmpty()) {
                const auto texts = labels(object);
                if ((!label.isEmpty() && !texts.contains(label)) ||
                    (!like.isEmpty() && std::ranges::none_of(texts, [&like](const auto& t) {
                        return t.contains(like);
                    })))
                    continue;
            }
            if ((!wanted.isEmpty() && role(object) != wanted) ||
                (list && !object->inherits("QQuickItemView")))
                continue;
            result.append(object);
        }
        // The button rather than the label inside it.
        std::ranges::stable_partition(result, pressable);
        const auto nth = selector.value(QStringLiteral("nth"));
        if (nth.isDouble()) {
            const auto index = nth.toInt() < 0 ? result.size() + nth.toInt() : nth.toInt();
            return index >= 0 && index < result.size() ? QList{result[index]} : QList<QObject*>{};
        }
        return result;
    }

    // Scrolls whatever holds the item until it is inside the window, as a wheel would.
    static void reveal(QQuickItem* item) {
        for (auto* outer = item->parentItem(); outer; outer = outer->parentItem()) {
            if (!outer->inherits("QQuickFlickable"))
                continue;
            const auto* content = outer->property("contentItem").value<QQuickItem*>();
            if (!content || !content->isAncestorOf(item))
                continue;
            const auto box = item->mapRectToItem(outer, item->boundingRect());
            for (const auto& [property, start, end, room] :
                 {std::tuple{"contentY", box.top(), box.bottom(), outer->height()},
                  std::tuple{"contentX", box.left(), box.right(), outer->width()}}) {
                const double at = outer->property(property).toDouble();
                if (start < 0)
                    outer->setProperty(property, at + start);
                else if (end > room)
                    outer->setProperty(property, at + std::min(end - room, start));
            }
        }
    }

    // What a press at `at` (of the scene) reaches first: the last drawn that takes the button.
    static QQuickItem* topmost(QQuickItem* item, QPointF at, Qt::MouseButton button) {
        const bool inside = item->contains(item->mapFromScene(at));
        if (!item->isVisible() || (item->clip() && !inside))
            return nullptr;
        auto children = item->childItems();
        std::ranges::stable_sort(children, {}, &QQuickItem::z);
        for (auto* child : std::views::reverse(children))
            if (auto* hit = topmost(child, at, button))
                return hit;
        // A text lets the press through, and so does the layer of the popups around them.
        const bool takes = item->acceptedMouseButtons().testFlag(button) && item->isEnabled();
        return inside && takes && !item->inherits("QQuickOverlay") && !item->inherits("QQuickText")
                   ? item
                   : nullptr;
    }

    // A notice of the window's stands over its dialogs.
    static bool over(const QQuickItem* item, const QQuickItem* box) {
        while (item && item->parentItem() != box->parentItem())
            item = item->parentItem();
        return item && item->z() > box->z();
    }

    const QQuickItem* covering(const QQuickItem* item, QPointF at, Qt::MouseButton button) const {
        const auto* hit = topmost(stage_.window()->contentItem(), at, button);
        return hit && hit != item && !hit->isAncestorOf(item) && !item->isAncestorOf(hit) ? hit
                                                                                          : nullptr;
    }

    // Scrolls the list that holds the item until it is in the middle, or as far as it goes.
    static void center(const QQuickItem* item) {
        for (auto* outer = item->parentItem(); outer; outer = outer->parentItem()) {
            if (!outer->inherits("QQuickFlickable"))
                continue;
            const double top = outer->property("originY").toDouble();
            const double room = outer->property("contentHeight").toDouble() - outer->height();
            const double at = outer->property("contentY").toDouble() +
                              item->mapRectToItem(outer, item->boundingRect()).center().y() -
                              outer->height() / 2;
            outer->setProperty("contentY", std::clamp(at, top, top + std::max(0.0, room)));
            return;
        }
    }

    bool inWindow(const QQuickItem* item) const {
        return QRectF(QPointF(), stage_.window()->size())
            .contains(item->mapToScene(item->boundingRect().center()));
    }

    QJsonValue point(const QJsonObject& selector, bool click, Qt::MouseButton button,
                     Qt::KeyboardModifiers held = Qt::NoModifier) {
        const auto first = [&]() -> QQuickItem* {
            const auto found = find(selector);
            for (auto* object : found)
                if (auto* item = qobject_cast<QQuickItem*>(object))
                    return item;
            return nullptr;
        };
        const auto what = QString::fromUtf8(QJsonDocument(selector).toJson(QJsonDocument::Compact));
        QPointer<QQuickItem> item;
        // On its way: what follows a download comes to the page a little later, or moves to another
        // part of it, as a new item, while the page comes to rest.
        const auto still = [&] {
            item = first();
            if (!item)
                return false;
            if (!click || item->isEnabled())
                reveal(item);
            settle();
            // How long a list is gets known on the way: what was in view may have left it.
            return item && first() == item && (!item->isEnabled() || inWindow(item));
        };
        if (!stage_.waitFor(still, std::chrono::seconds(5)) && (!item || inWindow(item)))
            return fail(QStringLiteral("nothing on screen is ") + what);
        if (click && !item->isEnabled())
            return fail(QStringLiteral("disabled: ") + what);
        auto at = item->mapToScene(item->boundingRect().center());
        if (click && covering(item, at, button)) { // by a bar over the list: a little further
            center(item);
            settle();
            at = item->mapToScene(item->boundingRect().center());
        }
        if (!inWindow(item))
            return fail(QStringLiteral("outside the window: ") + what);
        const auto open = openPopups();
        for (const auto* popup : open)
            if (popup->property("modal").toBool()) {
                const auto* content = popup->property("contentItem").value<QQuickItem*>();
                const auto* box = content ? content->parentItem() : nullptr;
                if (box &&
                    !std::ranges::any_of(open,
                                         [item](const QObject* one) {
                                             const auto* inner =
                                                 one->property("contentItem").value<QQuickItem*>();
                                             return inner && inner->parentItem() &&
                                                    inner->parentItem()->isAncestorOf(item);
                                         }) &&
                    !over(item, box))
                    return fail(QStringLiteral("behind a dialog: ") + what);
            }
        if (click)
            if (const auto* hit = covering(item, at, button))
                return fail(what + QStringLiteral(" is covered by ") + typeName(hit) + u' ' +
                            labels(hit).join(u' '));
        pointer(QEvent::MouseMove, at, Qt::NoButton, Qt::NoButton);
        if (click) {
            pointer(QEvent::MouseButtonPress, at, button, button, held);
            pointer(QEvent::MouseButtonRelease, at, button, Qt::NoButton, held);
        }
        // A right click's menu opens at the desktop's pointer, which is somewhere else.
        if (click && button == Qt::RightButton)
            for (auto* menu : openPopups())
                if (const auto* parent = menu->property("parent").value<QQuickItem*>();
                    parent && menu->inherits("QQuickMenu")) {
                    const auto corner = parent->mapFromScene(at);
                    menu->setProperty("x", corner.x());
                    menu->setProperty("y", corner.y());
                }
        return settle();
    }

    // A press on what is on view, with whatever moves still moving: the second of two in a row.
    QJsonValue pressAgain(const QJsonObject& selector) {
        const auto found = find(selector);
        const auto* item = found.isEmpty() ? nullptr : qobject_cast<QQuickItem*>(found.first());
        if (!item || !item->isEnabled() || !inWindow(item))
            return fail(QStringLiteral("nothing on screen to press"));
        const auto at = item->mapToScene(item->boundingRect().center());
        pointer(QEvent::MouseMove, at, Qt::NoButton, Qt::NoButton);
        pointer(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
        pointer(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
        return true;
    }

    // A turn of the wheel over a thing, as the system tells it: `x` and `y` in eighths of a degree
    // (120 a notch, less from a touchpad), and whether Mayús is held.
    QJsonValue wheel(const QJsonObject& selector, const QJsonObject& request) {
        const auto found = find(selector);
        const auto* item = found.isEmpty() ? nullptr : qobject_cast<QQuickItem*>(found.first());
        if (!item || !inWindow(item))
            return fail(QStringLiteral("nothing on screen under the wheel"));
        const auto at = item->mapToScene(item->boundingRect().center());
        const QPoint turn(request.value(QStringLiteral("x")).toInt(),
                          request.value(QStringLiteral("y")).toInt());
        const bool shift = request.value(QStringLiteral("shift")).toBool();
        QWheelEvent event(at, stage_.window()->mapToGlobal(at), {}, turn, Qt::NoButton,
                          shift ? Qt::ShiftModifier : Qt::NoModifier, Qt::NoScrollPhase, false);
        event.setTimestamp(++clock_);
        QCoreApplication::sendEvent(stage_.window(), &event);
        return true;
    }

    // What the JavaScript is worth in each of the next frames.
    QJsonValue frames(const QJsonObject& selector, const QString& code, int count) {
        QJsonArray values;
        for (int i = 0; i < count && error_.isEmpty(); ++i) {
            stage_.frame();
            values.append(evaluate(selector, code, 0));
        }
        return values;
    }

    // Taken and moved down by so many pixels, up if negative, a little at a time; then let go.
    QJsonValue drag(const QJsonObject& selector, double by) {
        point(selector, false, Qt::LeftButton);
        if (!error_.isEmpty())
            return {};
        const auto* item = qobject_cast<QQuickItem*>(find(selector).first());
        const auto from = item->mapToScene(item->boundingRect().center());
        pointer(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        constexpr int kSteps = 12;
        auto at = from;
        for (int step = 1; step <= kSteps; ++step) {
            at = from + QPointF(0, by * step / kSteps);
            pointer(QEvent::MouseMove, at, Qt::NoButton, Qt::LeftButton);
            stage_.draw();
        }
        pointer(QEvent::MouseButtonRelease, at, Qt::LeftButton, Qt::NoButton);
        return settle();
    }

    static Qt::KeyboardModifiers modifiers(const QJsonObject& request) {
        const auto held = request.value(QStringLiteral("with")).toString();
        return held == u"Ctrl"    ? Qt::ControlModifier
               : held == u"Shift" ? Qt::ShiftModifier
                                  : Qt::NoModifier;
    }

    void pointer(QEvent::Type type, QPointF at, Qt::MouseButton one, Qt::MouseButtons all,
                 Qt::KeyboardModifiers held = Qt::NoModifier) {
        auto* window = stage_.window();
        clock_ += 1000; // never a double click
        qt_handleMouseEvent(window, at, window->mapToGlobal(at), all, one, type, held, clock_);
    }

    void key(int code, Qt::KeyboardModifiers modifiers, const QString& text) {
        QKeyEvent down(QEvent::KeyPress, code, modifiers, text);
        QCoreApplication::sendEvent(stage_.window(), &down);
        QKeyEvent up(QEvent::KeyRelease, code, modifiers, text);
        QCoreApplication::sendEvent(stage_.window(), &up);
    }

    // A shortcut answers to the window with the desktop's focus, which this one never has: the
    // enabled one with these keys is activated, as Qt would before giving them to an item.
    // Quick: one frame later, without waiting for what the key sets in motion.
    QJsonValue press(const QString& keys, bool quick) {
        const auto sequence = QKeySequence::fromString(keys, QKeySequence::PortableText);
        if (sequence.isEmpty())
            return fail(QStringLiteral("no such key: ") + keys);
        const auto done = [this, quick]() -> QJsonValue {
            if (!quick)
                return settle();
            stage_.draw();
            return true;
        };
        const auto combination = sequence[0];
        const auto code = combination.key();
        // What has the keyboard may keep the keys for itself, as a text does Ctrl+A.
        QKeyEvent override(QEvent::ShortcutOverride, code, combination.keyboardModifiers());
        override.ignore();
        if (auto* item = stage_.window()->activeFocusItem())
            QCoreApplication::sendEvent(item, &override);
        const auto all = override.isAccepted() ? QList<QObject*>() : stage_.objects();
        for (auto* object : all) {
            if (!object->inherits("QQuickShortcut") || !object->property("enabled").toBool())
                continue;
            auto wanted = object->property("sequences").toList();
            wanted.append(object->property("sequence"));
            const bool matches = std::ranges::any_of(wanted, [&sequence](const QVariant& value) {
                if (value.typeId() == QMetaType::Int)
                    return QKeySequence::keyBindings(
                               static_cast<QKeySequence::StandardKey>(value.toInt()))
                        .contains(sequence);
                return QKeySequence::fromString(value.toString()) == sequence;
            });
            if (matches) {
                QMetaObject::invokeMethod(object, "activated");
                return done();
            }
        }
        key(code, combination.keyboardModifiers(),
            code == Qt::Key_Space ? QStringLiteral(" ") : QString());
        return done();
    }

    // JavaScript in the scope of an object of the interface (the window by default); a wait
    // repeats it until it holds.
    QJsonValue evaluate(const QJsonObject& selector, const QString& code, int ms) {
        QObject* scope = stage_.window();
        QJsonValue result;
        const auto once = [&] {
            if (!selector.isEmpty()) {
                const auto found = find(selector);
                if (found.isEmpty()) {
                    fail(QStringLiteral("nothing is ") +
                         QString::fromUtf8(QJsonDocument(selector).toJson(QJsonDocument::Compact)));
                    return false;
                }
                scope = found.first();
            }
            // What Qt makes itself, as the Flickable of a ScrollView, has no context.
            auto* context = qmlContext(scope);
            QQmlExpression expression(context ? context : qmlContext(stage_.window()), scope, code);
            bool undefined = false;
            const auto value = expression.evaluate(&undefined);
            if (expression.hasError()) {
                fail(expression.error().toString());
                return false;
            }
            error_.clear();
            result = undefined ? QJsonValue() : QJsonValue::fromVariant(plain(value));
            return value.toBool();
        };
        if (ms <= 0) {
            once();
            return result;
        }
        if (!stage_.waitFor(once, std::chrono::milliseconds(ms)) && error_.isEmpty())
            return fail(QStringLiteral("never held in %1 ms: %2").arg(ms).arg(code));
        return result;
    }
    static QVariant plain(const QVariant& value) {
        return value.typeId() == qMetaTypeId<QJSValue>() ? value.value<QJSValue>().toVariant()
                                                         : value;
    }

    QList<QObject*> openPopups() const {
        auto all = stage_.objects();
        all.removeIf([](const QObject* object) {
            return !object->inherits("QQuickPopup") || !object->property("visible").toBool();
        });
        return all;
    }
    static QString popupKey(const QObject* popup) {
        const auto id = qmlId(popup);
        const auto* context = qmlContext(popup);
        return id.isEmpty() ? (context ? QFileInfo(context->baseUrl().path()).completeBaseName()
                                       : QString()) +
                                  u':' + typeName(popup)
                            : id;
    }
    void notePopups() {
        for (const auto* object : stage_.objects())
            if (object->inherits("QQuickPopup") && !object->inherits("QQuickToolTip") &&
                qmlContext(object) &&
                qmlContext(object)->baseUrl().path().contains(u"/AnimeHub/")) {
                auto& opened = popups_[popupKey(object)];
                opened = opened || object->property("visible").toBool();
            }
    }
    // Every menu, dialog and popup there was in a capture, and whether one shows it open.
    QJsonValue popups() const {
        QJsonObject result;
        for (auto it = popups_.cbegin(); it != popups_.cend(); ++it)
            result.insert(it.key(), it.value());
        return result;
    }

    Stage stage_;
    AppSettings* settings_;
    DownloadsView* downloads_;
    UpdateView* updater_;
    QTcpSocket socket_;
    QString error_;
    QMap<QString, bool> popups_;
    QPointF pointed_; // where a walk frame by frame has the pointer, and whether it is down
    bool pressed_ = false;
    int clock_ = 0;
};
} // namespace animehub::app::smoke

#endif // QT_NO_DEBUG
