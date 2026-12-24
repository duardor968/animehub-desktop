#pragma once

#include "downloads_view.h"
#include "library_model.h"
#include "smoke_stage.h"

#include <QKeyEvent>
#include <QPointer>

namespace animehub::app {
// Runs only against an explicit smoke profile; events stay inside this Qt process.
inline bool runSmokeFlow(smoke::Stage& stage, LibraryModel* model, const QString& flow,
                         DownloadsView* downloads) {
    auto* window = stage.window();
    const auto settle = [&stage] { stage.settle(); };
    const auto waitFor = [&stage](const std::function<bool()>& ready) {
        return stage.waitFor(ready, std::chrono::seconds(10));
    };
    settle(); // the start, with what it asks for
    const auto check = [](bool ok, const char* message) {
        if (ok)
            qInfo("Flow PASS: %s", message);
        else
            qCritical("Flow FAIL: %s", message);
        return ok;
    };
    const auto named = [window](const char* name) {
        return window->findChild<QObject*>(QString::fromLatin1(name));
    };
    const auto key = [window](int code) {
        QKeyEvent press(QEvent::KeyPress, code, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &press);
        QKeyEvent release(QEvent::KeyRelease, code, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &release);
    };
    // What has the keyboard, for the log: its name or its text.
    const auto focused = [window] {
        auto* item = window->activeFocusItem();
        if (!item)
            return QStringLiteral("(nada)");
        const auto name = item->objectName();
        const auto text = item->property("text").toString();
        return QString::fromLatin1(item->metaObject()->className()) + u' ' +
               (name.isEmpty() ? text.left(40) : name);
    };
    const auto descendants = [&stage] { return stage.objects(); };
    const auto byText = [&descendants](const QString& text) -> QObject* {
        for (auto* object : descendants())
            if (object->property("text").toString() == text && object->property("visible").toBool())
                return object;
        return nullptr;
    };
    // The library list, found by one of its signals.
    const auto listWith = [&descendants](const char* signal) -> QObject* {
        for (auto* object : descendants())
            if (object->metaObject()->indexOfSignal(signal) >= 0)
                return object;
        return nullptr;
    };
    if (flow == u"speed" || flow == u"speed-editor") {
        QMetaObject::invokeMethod(window, "showPage", Q_ARG(QVariant, 3));
        settle();
        auto* button = qobject_cast<QQuickItem*>(named("nativeLimitButton"));
        auto* popup = named("nativeLimitPopup");
        if (!check(downloads && button && button->isVisible() && popup,
                   "speed limit trigger and popup exist"))
            return false;
        // Both engines contribute to the real meter, with known samples in the test profile.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int i = 0; i < 90; ++i) {
            const int native = 1'250'000 + (i % 8) * 90'000;
            downloads->recordSpeed({.at = now - (90 - i) * 2000,
                                    .total = native + 900'000 + (i % 5) * 80'000,
                                    .native = native});
        }
        downloads->recordSpeed({.at = now, .total = 3'200'000, .native = 1'800'000});
        button->forceActiveFocus(Qt::TabFocusReason);
        key(Qt::Key_Space);
        settle();
        if (!check(popup->property("opened").toBool(), "keyboard opens speed limit editor"))
            return false;
        const auto before = button->property("text").toString();
        key(Qt::Key_Space);
        settle();
        if (!check(button->property("text").toString() != before, "toggle updates the meter"))
            return false;
        key(Qt::Key_Space);
        settle();
        if (!check(button->property("text").toString() == before, "toggle restores the same limit"))
            return false;
        key(Qt::Key_Escape);
        settle();
        if (!check(!popup->property("opened").toBool() && button->hasActiveFocus(),
                   "Escape returns focus to speed control"))
            return false;
        if (flow == u"speed-editor") {
            key(Qt::Key_Space);
            settle();
        }
    } else if (flow == u"create") {
        // "Crear franquicia…" from a work's menu in the list.
        model->setFilter(LibraryModel::Filter::All);
        model->setGrouped(false);
        model->setArchivedOnly(false);
        settle();
        const QString slug = model->slugAt(0);
        auto* rowMenu = named("libraryRowMenu");
        QVariant opened;
        if (!check(rowMenu && !slug.isEmpty() &&
                       QMetaObject::invokeMethod(rowMenu, "openForSlug",
                                                 Q_RETURN_ARG(QVariant, opened),
                                                 Q_ARG(QVariant, slug)) &&
                       opened.toBool(),
                   "a row opens the works' menu"))
            return false;
        settle();
        auto* create = rowMenu->findChild<QObject*>(QStringLiteral("createFranchiseEntry"));
        if (!check(create && create->property("wanted").toBool(), "the menu groups a work") ||
            !QMetaObject::invokeMethod(create, "triggered"))
            return false;
        settle();
        const QPointer<QObject> dialog = rowMenu->findChild<QObject*>("createFranchiseDialog");
        auto* title = dialog ? dialog->findChild<QQuickItem*>("createFranchiseTitle") : nullptr;
        auto* confirm = dialog ? dialog->findChild<QObject*>("createFranchiseConfirm") : nullptr;
        if (!check(title && confirm && dialog->property("visible").toBool(),
                   "menu entry opens the dialog"))
            return false;
        if (auto* menu = rowMenu->findChild<QObject*>(QStringLiteral("workMenu")))
            QMetaObject::invokeMethod(menu, "close");
        title->setProperty("text", QStringLiteral("   "));
        if (!check(!confirm->property("enabled").toBool(), "blank franchise cannot submit"))
            return false;
        title->forceActiveFocus();
        key(Qt::Key_Return);
        settle();
        if (!check(dialog->property("visible").toBool(), "Enter on a blank name keeps the dialog"))
            return false;
        auto* focus = window->activeFocusItem();
        key(Qt::Key_Tab);
        if (!check(window->activeFocusItem() && window->activeFocusItem() != focus,
                   "Tab advances dialog focus"))
            return false;
        title->setProperty("text", QStringLiteral("Smoke flow franchise"));
        title->forceActiveFocus();
        key(Qt::Key_Return);
        settle();
        if (!check(model->franchise().value(QStringLiteral("title")).toString() ==
                       u"Smoke flow franchise",
                   "Enter creates the franchise"))
            return false;
        // Closing, not closed: a hidden window may never run the exit transition to its end.
        if (!check(!dialog || !dialog->property("opened").toBool(), "dialog closes once created"))
            return false;
    } else if (flow == u"archive") {
        model->setFilter(LibraryModel::Filter::All);
        model->setGrouped(false);
        model->setArchivedOnly(false);
        settle();
        const QString slug = model->slugAt(0);
        const int count = model->archivedCount();
        auto* rowMenu = named("libraryRowMenu");
        const auto openMenu = [rowMenu, &slug, &settle] {
            QVariant opened;
            const bool asked = rowMenu && QMetaObject::invokeMethod(rowMenu, "openForSlug",
                                                                    Q_RETURN_ARG(QVariant, opened),
                                                                    Q_ARG(QVariant, slug));
            settle();
            return asked && opened.toBool();
        };
        if (!check(!slug.isEmpty() && openMenu(), "a row opens the works' menu"))
            return false;
        auto* remove = rowMenu->findChild<QObject*>(QStringLiteral("removeWorkEntry"));
        if (!check(remove && remove->property("wanted").toBool(), "the menu takes a work out") ||
            !QMetaObject::invokeMethod(remove, "triggered"))
            return false;
        settle();
        auto* archive = byText(QStringLiteral("Archivar"));
        qInfo() << "Flow archive" << slug << count << archive;
        if (!archive || !QMetaObject::invokeMethod(archive, "clicked"))
            return false;
        qInfo() << "Flow archive result" << model->archivedCount() << model->error();
        if (!check(model->archivedCount() == count + 1, "archive dialog archives one record"))
            return false;
        model->setArchivedOnly(true);
        settle();
        if (!check(openMenu(), "archived row opens shared context menu"))
            return false;
        auto* restore = rowMenu->findChild<QObject*>(QStringLiteral("restoreArchivedEntry"));
        if (!check(restore != nullptr && restore->property("wanted").toBool(),
                   "archived row exposes restore action"))
            return false;
        if (!QMetaObject::invokeMethod(restore, "triggered"))
            return false;
        if (auto* menu = rowMenu->findChild<QObject*>(QStringLiteral("workMenu")))
            QMetaObject::invokeMethod(menu, "close");
        if (!check(model->archivedCount() == count, "restore action restores archive count"))
            return false;
        model->setArchivedOnly(false);
        if (!check(model->indexOf(slug) >= 0, "restored work returns to library"))
            return false;
    } else if (flow == u"settings") {
        // Ajustes opens on its categories, Down walks them, and at the tested size (1100x720 is
        // the reference) each page fits without scrolling. Almacenamiento is a list, as long as
        // the library is: what stands over it fits.
        auto* dialog = named("settingsDialog");
        auto* categories = qobject_cast<QQuickItem*>(named("settingsCategories"));
        auto* pages = qobject_cast<QQuickItem*>(named("settingsPages"));
        if (!dialog || !categories || !pages || !QMetaObject::invokeMethod(dialog, "open"))
            return false;
        const auto opened = [dialog, categories] {
            return dialog->property("opened").toBool() && categories->hasActiveFocus();
        };
        if (!check(waitFor(opened), "categories hold the focus on opening"))
            return false;
        const int count = categories->property("count").toInt();
        const auto page = [dialog] {
            return qobject_cast<QQuickItem*>(dialog->property("currentPage").value<QObject*>());
        };
        key(Qt::Key_Tab);
        if (!check(pages->isAncestorOf(window->activeFocusItem()), "Tab goes on to the page"))
            return false;
        categories->forceActiveFocus();
        for (int index = 0; index < count; ++index) {
            settle();
            if (!check(categories->property("currentIndex").toInt() == index && page() &&
                           page()->isVisible(),
                       "the arrow keys open each category"))
                return false;
            const double content = page()->property("contentHeight").toDouble();
            const double room = page()->property("availableHeight").toDouble();
            qInfo("Flow settings page %d: %.0f of %.0f px", index, content, room);
            if (!check(content <= room, "the page fits without scrolling"))
                return false;
            if (auto* list = named("storageList");
                list && page()->isAncestorOf(qobject_cast<QQuickItem*>(list))) {
                const auto* header = list->property("headerItem").value<QQuickItem*>();
                if (!check(header && header->height() + 3 * 64 <= page()->height(),
                           "some animes show under the figures of Almacenamiento"))
                    return false;
            }
            key(Qt::Key_Down);
        }
        // Apariencia: the arrows choose the theme beside, which the whole window wears at once.
        QMetaObject::invokeMethod(dialog, "openAt", Q_ARG(QVariant, QStringLiteral("appearance")));
        settle();
        const auto light = [window] {
            return window->property("color").value<QColor>().lightnessF() > 0.5;
        };
        const auto pick = [&](int code, const char* what, bool expected) {
            key(code);
            settle();
            return check(light() == expected, what);
        };
        key(Qt::Key_Tab);
        // The option chosen, which --smoke-theme does not change.
        const bool wasLight = focused().contains(u"Claro");
        qInfo() << "Flow theme:" << focused();
        if (!pick(wasLight ? Qt::Key_Left : Qt::Key_Right, "the arrow puts the other theme on",
                  !wasLight) ||
            !pick(wasLight ? Qt::Key_Right : Qt::Key_Left, "and the first one back", wasLight))
            return false;
        // Descargas: a provider switch that cannot be used is still a stop for Tab, and says why.
        QMetaObject::invokeMethod(dialog, "openAt", Q_ARG(QVariant, QStringLiteral("downloads")));
        settle();
        key(Qt::Key_Tab);
        QString reason;
        QString provider;
        for (int step = 0; step < 30 && reason.isEmpty(); ++step) {
            if (auto* item = window->activeFocusItem()) {
                const auto choice = item->property("entry").toMap();
                reason = choice.value(QStringLiteral("reason")).toString();
                provider = choice.value(QStringLiteral("name")).toString();
            }
            if (reason.isEmpty())
                key(Qt::Key_Tab);
        }
        qInfo() << "Flow switch reason:" << provider << reason;
        // The capture shows that switch framed, with its reason.
        if (!check(!reason.isEmpty(), "Tab reaches why a provider switch cannot be used"))
            return false;
    } else if (flow == u"navigate") {
        // The library list by keyboard: the arrows open what they reach and keep the keyboard;
        // Enter takes it to the page's title; Esc goes back without
        // losing the way forward, and the keyboard returns to the list.
        model->setFilter(LibraryModel::Filter::All);
        model->setGrouped(false);
        model->setArchivedOnly(false);
        settle();
        auto* page = named("libraryPage");
        auto* list = qobject_cast<QQuickItem*>(listWith("franchiseActivated(QVariant,bool)"));
        QQuickItem* view = nullptr;
        if (list)
            for (auto* object : list->findChildren<QQuickItem*>())
                if (object->property("keyNavigationEnabled").toBool() &&
                    object->property("activeFocusOnTab").toBool()) {
                    view = object;
                    break;
                }
        if (!check(page && view && model->rowCount() > 1, "navigate fixture, list and page"))
            return false;
        if (!check(byText(QStringLiteral("Atrás")) == nullptr &&
                       byText(QStringLiteral("Adelante")) == nullptr,
                   "header has no back/forward buttons"))
            return false;
        view->forceActiveFocus(Qt::TabFocusReason);
        settle();
        qInfo() << "Flow focus after Tab into the list:" << focused();
        const auto first = page->property("selected").toString();
        key(Qt::Key_Down);
        settle();
        const auto second = page->property("selected").toString();
        qInfo() << "Flow arrow opened" << first << "->" << second << "focus" << focused();
        if (!check(!second.isEmpty() && second != first, "Down opens the next anime"))
            return false;
        if (!check(view->hasActiveFocus(), "the arrows leave the keyboard in the list"))
            return false;
        key(Qt::Key_Return);
        settle();
        auto* title = window->activeFocusItem();
        qInfo() << "Flow focus after Enter:" << focused();
        if (!check(title && title->objectName() == u"pageTitle",
                   "Enter puts the keyboard on the title"))
            return false;
        if (!check(byText(QStringLiteral("Biblioteca")) != nullptr,
                   "the page leads back to Biblioteca"))
            return false;
        const int length = window->property("history").toList().size();
        const int index = window->property("historyIndex").toInt();
        // Back to the home, then the page again, so there is a way forward to keep.
        QMetaObject::invokeMethod(page, "select", Q_ARG(QVariant, QString()),
                                  Q_ARG(QVariant, false));
        settle();
        // Alt+← and Alt+→ are shortcuts, which a sent key event does not reach: what they call.
        qInfo() << "Flow history" << window->property("historyIndex").toInt()
                << window->property("history");
        QMetaObject::invokeMethod(window, "travel", Q_ARG(QVariant, -1));
        settle();
        if (!check(page->property("selected").toString() == second, "back returns to the anime"))
            return false;
        const int forward = window->property("history").toList().size();
        key(Qt::Key_Escape);
        settle();
        qInfo() << "Flow after Esc:" << page->property("selected").toString() << "index"
                << window->property("historyIndex").toInt() << "of" << forward << "focus"
                << focused();
        if (!check(window->property("history").toList().size() == forward &&
                       window->property("historyIndex").toInt() < index + 1,
                   "Esc goes back and keeps the way forward"))
            return false;
        if (!check(view->hasActiveFocus(), "the keyboard is back on the list"))
            return false;
        QMetaObject::invokeMethod(window, "travel", Q_ARG(QVariant, 1));
        settle();
        qInfo() << "Flow after forward:" << page->property("selected").toString() << "focus"
                << focused() << "history" << length;
        if (!check(page->property("selected").toString() == second, "forward goes to it again"))
            return false;
        // Tab from the title walks on; nothing in the page is a trap.
        for (int step = 0; step < 6; ++step) {
            key(Qt::Key_Tab);
            qInfo() << "Flow Tab" << step + 1 << focused();
        }
        // The home's first row of posters by keyboard: one stop, → walks it, the capture shows
        // the frame on the second poster.
        QMetaObject::invokeMethod(page, "select", Q_ARG(QVariant, QString()),
                                  Q_ARG(QVariant, false));
        settle();
        QQuickItem* row = nullptr;
        for (auto* object : descendants())
            if (auto* item = qobject_cast<QQuickItem*>(object);
                item && item->isVisible() && item->property("orientation").toInt() == 1 &&
                item->property("activeFocusOnTab").toBool() &&
                item->property("count").toInt() > 1) {
                row = item;
                break;
            }
        if (!check(row != nullptr, "the home has a row of posters"))
            return false;
        row->forceActiveFocus(Qt::TabFocusReason);
        key(Qt::Key_Right);
        settle();
        qInfo() << "Flow poster row:" << focused();
        if (!check(row->property("currentIndex").toInt() == 1 &&
                       row->isAncestorOf(window->activeFocusItem()),
                   "→ walks the row of posters"))
            return false;
        // ← from the first poster reaches the featured card that leads the row; the capture
        // shows its frame.
        const auto featured = model->property("featured").toMap().value(QStringLiteral("title"));
        key(Qt::Key_Left);
        key(Qt::Key_Left);
        settle();
        qInfo() << "Flow lead:" << focused();
        if (!check(featured.toString().isEmpty() ||
                       window->activeFocusItem()->property("text") == featured,
                   "← from the first poster reaches the featured card"))
            return false;
    } else if (flow == u"catalog") {
        // An anime opened from the catalog says where it came from, and leads
        // back there; the capture shows it opened again.
        model->setFilter(LibraryModel::Filter::All);
        model->setGrouped(false);
        model->setArchivedOnly(false);
        settle();
        // The page is there once opened.
        QMetaObject::invokeMethod(window, "showPage", Q_ARG(QVariant, 1));
        settle();
        auto* catalog = qobject_cast<QQuickItem*>(named("catalogPage"));
        const auto slug = model->slugAt(0);
        if (!check(catalog && !slug.isEmpty(), "catalog fixture, page and an anime"))
            return false;
        const auto open = [&] {
            QMetaObject::invokeMethod(catalog, "openAnime", Q_ARG(QVariant, slug),
                                      Q_ARG(QVariant, false));
            waitFor([catalog] { return !catalog->property("busy").toBool(); });
            settle();
        };
        open();
        auto* anime = catalog->property("currentItem").value<QQuickItem*>();
        if (!check(catalog->property("depth").toInt() == 2 && anime, "the catalog opens it"))
            return false;
        // The page's own items, its list's header included.
        QObject* back = nullptr;
        QList<QQuickItem*> items{anime};
        for (qsizetype i = 0; i < items.size(); ++i) {
            items.append(items[i]->childItems());
            if (items[i]->property("text").toString() == QStringLiteral("Catálogo") &&
                items[i]->metaObject()->indexOfSignal("clicked()") >= 0)
                back = items[i];
        }
        if (!check(back && back->property("visible").toBool(), "its way back says Catálogo"))
            return false;
        QMetaObject::invokeMethod(back, "clicked");
        waitFor([catalog] { return !catalog->property("busy").toBool(); });
        settle();
        if (!check(catalog->property("depth").toInt() == 1, "the way back leads to it"))
            return false;
        open();
    } else if (flow == u"offer" || flow == u"setup") {
        // The keyboard through JDownloader's notice and setup: Tab stays in the dialog and shows
        // where it is, Enter takes the main button, Esc closes.
        auto* offer = qobject_cast<QObject*>(named("downloadOffer"));
        auto* setup = qobject_cast<QObject*>(named("jdSetup"));
        if (!offer || !setup || !downloads)
            return false;
        const auto inside = [window](QObject* dialog) {
            auto* item = window->activeFocusItem();
            auto* popup = dialog->property("contentItem").value<QQuickItem*>();
            auto* box = popup ? popup->parentItem() : nullptr;
            return item && box && (box == item || box->isAncestorOf(item));
        };
        // Tab round the dialog: every stop inside it, framed, and back to where it started.
        const auto tabRound = [&](QObject* dialog, const char* what) {
            auto* start = window->activeFocusItem();
            QStringList stops;
            for (int step = 0; step < 12; ++step) {
                key(Qt::Key_Tab);
                // A text field shows the focus by itself; a control frames it (visualFocus).
                const auto framed = window->activeFocusItem()->property("visualFocus");
                if (!inside(dialog) || (framed.isValid() && !framed.toBool())) {
                    qCritical("Flow %s: Tab left it or shows no focus at %s", what,
                              qPrintable(focused()));
                    return false;
                }
                stops.append(focused());
                if (window->activeFocusItem() == start)
                    break;
            }
            qInfo("Flow %s Tab: %s", what, qPrintable(stops.join(QStringLiteral(" → "))));
            return window->activeFocusItem() == start;
        };
        if (flow == u"offer") {
            downloads->previewOffer(DownloadsView::Offer::JDownloader,
                                    QStringLiteral("Tougen Anki: Nikko Kegon no Taki-hen"), 5,
                                    {api::Provider::OneFichier, api::Provider::Mp4Upload});
            if (!check(waitFor([&] { return offer->property("opened").toBool() && inside(offer); }),
                       "the notice opens with the keyboard on it"))
                return false;
            if (!check(focused().endsWith(QStringLiteral("Usar JDownloader")),
                       "its main button has the keyboard"))
                return false;
            if (!check(tabRound(offer, "notice"), "Tab goes round the notice, framed"))
                return false;
            key(Qt::Key_Escape);
            if (!check(waitFor([&] { return !offer->property("visible").toBool(); }) &&
                           downloads->offer().isEmpty(),
                       "Esc closes it"))
                return false;
            downloads->previewOffer(DownloadsView::Offer::JDownloader,
                                    QStringLiteral("Tougen Anki: Nikko Kegon no Taki-hen"), 5,
                                    {api::Provider::Mp4Upload});
            if (!check(waitFor([&] { return offer->property("opened").toBool() && inside(offer); }),
                       "an offer right after another opens too"))
                return false;
            key(Qt::Key_Return);
            if (!check(waitFor([&] { return setup->property("opened").toBool(); }),
                       "Enter takes Usar JDownloader to the setup"))
                return false;
        } else {
            // Connecting through this PC: the profile's local API is a closed port.
            QMetaObject::invokeMethod(setup, "begin", Q_ARG(QVariant, 1), Q_ARG(QVariant, false));
            if (!check(waitFor([&] { return setup->property("opened").toBool() && inside(setup); }),
                       "the setup opens with the keyboard on it"))
                return false;
            if (!check(tabRound(setup, "setup"), "Tab goes round the setup, framed"))
                return false;
            key(Qt::Key_Return);
            if (!check(setup->property("step").toInt() == 2, "Enter goes on to the test"))
                return false;
            const bool retried = waitFor([&] {
                return !setup->property("testing").toBool() && inside(setup) &&
                       focused().endsWith(QStringLiteral("Probar otra vez"));
            });
            qInfo("Flow setup after the test: %s", qPrintable(focused()));
            if (!check(retried, "a failed test leaves the keyboard on Probar otra vez"))
                return false;
            key(Qt::Key_Escape);
            if (!check(waitFor([&] { return !setup->property("visible").toBool(); }),
                       "Esc cancels it"))
                return false;
        }
    } else
        return false;
    settle();
    return check(!window->isVisible(), "native window stayed hidden");
}
} // namespace animehub::app
