#include "app/backup_view.h"
#include "app/rescue.h"
#include "backup/backup_service.h"
#include "backup/library_copy.h"
#include "backup/restore.h"
#include "library/library_repository.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <functional>

using namespace animehub;
using namespace animehub::app;
using namespace Qt::StringLiterals;

namespace {

// A dialog on view and what is done in it, one after another as each opens.
using Step = std::function<void(QWidget& dialog)>;

QString words(const QWidget& dialog) {
    const auto* box = qobject_cast<const QMessageBox*>(&dialog);
    return box ? box->text() + u'\n' + box->informativeText() : dialog.windowTitle();
}

QStringList buttons(const QWidget& dialog) {
    QStringList names;
    for (const auto* button : dialog.findChildren<QAbstractButton*>())
        names << button->text();
    names.sort();
    return names;
}

// A button is about to be pressed: until it is, the dialog on view is that of the step before.
bool pressing = false;

Step press(const QString& name) {
    return [name](QWidget& dialog) {
        for (auto* button : dialog.findChildren<QAbstractButton*>()) {
            if (button->text() == name) {
                // Out of here: what it opens runs until it is closed, and its steps come after.
                pressing = true;
                QTimer::singleShot(0, button, [button] {
                    pressing = false;
                    button->click();
                });
                return;
            }
        }
        QFAIL(qPrintable(u"no «%1» in %2"_s.arg(name, buttons(dialog).join(u", "))));
    };
}

} // namespace

// What a person can do when the library does not open.
class RescueTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> temp_;
    QString data_;

    static void fill(const QString& data, int works) {
        QVERIFY(QDir().mkpath(data));
        const auto database = storage::Database::open(backup::libraryPath(data));
        QVERIFY(database);
        library::LibraryRepository library(**database);
        for (int number = 1; number <= works; ++number) {
            library::AnimeRecord anime;
            anime.slug = u"work-%1"_s.arg(number);
            anime.title = u"Work %1"_s.arg(number);
            QVERIFY(library.saveSnapshot(anime));
            QVERIFY(library.setInLibrary(anime.slug, true));
        }
    }
    // A copy of a library with that many works, `days` ago, made by a version `ahead` of this one.
    QString copy(const QString& name, int works, int days, int ahead = 0) {
        const auto source = temp_->filePath(u"from-"_s + name);
        fill(source, works);
        const auto file = backup::copiesFolder(data_) + u'/' + name + u".ahbackup"_s;
        const auto library = temp_->filePath(name + u".sqlite3"_s);
        if (!QDir().mkpath(backup::copiesFolder(data_)) ||
            !backup::createCopy(source, file, backup::BackupKind::Manual))
            return {};
        auto manifest = backup::readArchive(file, library);
        if (!manifest)
            return {};
        manifest->createdAt = manifest->createdAt.addDays(-days);
        if (ahead > 0) {
            manifest->schema += ahead;
            const auto database = storage::Database::open(library);
            if (!database || !(*database)->run(u"PRAGMA user_version = %1"_s.arg(manifest->schema)))
                return {};
        }
        return backup::writeArchive(file, *manifest, library) ? file : QString();
    }
    static void wreck(const QString& file) {
        QFile out(file);
        QVERIFY(out.open(QIODevice::WriteOnly));
        QCOMPARE(out.write(QByteArray(20000, 'x')), 20000);
    }
    // Offers it with these steps ahead; every one has to come.
    bool offer(QList<Step> steps) {
        QTimer pace;
        connect(&pace, &QTimer::timeout, this, [&] {
            auto* dialog = QApplication::activeModalWidget();
            if (dialog == nullptr || pressing)
                return;
            if (steps.isEmpty()) {
                const auto came = words(*dialog);
                dialog->close();
                QFAIL(qPrintable(u"another dialog came: "_s + came));
            }
            steps.takeFirst()(*dialog);
        });
        pace.start(20);
        const bool again = offerRescue(data_, u"No se pudo abrir la biblioteca."_s);
        [&] { QCOMPARE(steps.size(), 0); }();
        return again;
    }

private slots:
    void init() {
        temp_ = std::make_unique<QTemporaryDir>();
        QVERIFY(temp_->isValid());
        data_ = temp_->filePath(u"data"_s);
        fill(data_, 1);
        pressing = false;
    }

    // Nothing is wrong with the file: only the reason, whatever copies there are.
    void aWholeLibraryIsNotReplaced() {
        QVERIFY(!copy(u"copy"_s, 2, 1).isEmpty());
        QVERIFY(!offer({[](QWidget& box) {
            QCOMPARE(words(box), u"No se pudo abrir la biblioteca.\n"_s);
            QCOMPARE(buttons(box).size(), 1);
            box.close();
        }}));
    }

    void theNewestCopyIsTheOneOffered() {
        QVERIFY(!copy(u"old"_s, 3, 2).isEmpty());
        QVERIFY(!copy(u"new"_s, 2, 1).isEmpty());
        wreck(backup::libraryPath(data_));
        QVERIFY(offer({[](QWidget& box) {
            QVERIFY(words(box).contains(u"2 animes"));
            QCOMPARE(buttons(box),
                     (QStringList{u"Cerrar"_s, u"Elegir otra copia…"_s, u"Restaurar copia"_s}));
            press(u"Restaurar copia"_s)(box);
        }}));
        QCOMPARE(backup::applyPendingRestore(data_).state, backup::RestoreOutcome::State::Restored);
        QCOMPARE(backup::copiesIn(data_).size(), 3); // and the one put aside
    }

    // The newest is the bad one: another of them, one that turns out to be damaged (which says so
    // and goes back) and going back without any.
    void anotherCopyCanBeChosen() {
        const auto good = copy(u"good"_s, 5, 3);
        const auto bad = copy(u"bad"_s, 4, 2);
        QVERIFY(!good.isEmpty() && !bad.isEmpty() && !copy(u"new"_s, 1, 1).isEmpty());
        // Its first page says what it holds; the rest of it is not what it was.
        QFile cut(bad);
        QVERIFY(cut.open(QIODevice::ReadWrite));
        QVERIFY(cut.seek(cut.size() - 200));
        QCOMPARE(cut.write(QByteArray(50, 'x')), 50);
        cut.close();
        wreck(backup::libraryPath(data_));

        const auto choose = [](int row) {
            return [row](QWidget& dialog) {
                auto* list = dialog.findChild<QListWidget*>();
                QVERIFY(list);
                QCOMPARE(list->count(), 2); // without the one already offered
                QVERIFY(list->item(0)->text().contains(u"Manual · 4 animes"));
                QVERIFY(list->item(1)->text().contains(u"Manual · 5 animes"));
                list->setCurrentRow(row);
                press(u"Restaurar copia"_s)(dialog);
            };
        };
        QVERIFY(offer({press(u"Elegir otra copia…"_s), press(u"Cancelar"_s),
                       press(u"Elegir otra copia…"_s), choose(0),
                       [](QWidget& box) {
                           QVERIFY(words(box).startsWith(u"La copia está dañada"));
                           box.close();
                       },
                       press(u"Elegir otra copia…"_s), choose(1)}));
        QCOMPARE(backup::applyPendingRestore(data_).state, backup::RestoreOutcome::State::Restored);
        const auto database = storage::Database::open(backup::libraryPath(data_));
        QVERIFY(database);
        QCOMPARE(library::LibraryRepository(**database).entries()->size(), 5);
    }

    // Two of the same day are told apart by their hour, the later one first.
    void copiesOfOneDayAreToldApart() {
        QVERIFY(!copy(u"new"_s, 1, 1).isEmpty());
        const auto noon = QDateTime(QDate(2026, 3, 4), QTime(12, 0));
        for (const auto& [name, at] : {std::pair(u"morning"_s, noon.addSecs(-3600)),
                                       std::pair(u"evening"_s, noon.addSecs(3600))}) {
            const auto file = copy(name, 2, 0);
            const auto library = temp_->filePath(name + u".sqlite3"_s);
            auto manifest = backup::readManifest(file);
            QVERIFY(manifest);
            manifest->createdAt = at.toUTC();
            QVERIFY(backup::writeArchive(file, *manifest, library));
        }
        wreck(backup::libraryPath(data_));
        QVERIFY(!offer({press(u"Elegir otra copia…"_s),
                        [](QWidget& dialog) {
                            const auto* list = dialog.findChild<QListWidget*>();
                            QVERIFY(list);
                            QCOMPARE(list->count(), 2);
                            QVERIFY(list->item(0)->text().contains(u"13:00"));
                            QVERIFY(list->item(1)->text().contains(u"11:00"));
                            press(u"Cancelar"_s)(dialog);
                        },
                        press(u"Cerrar"_s)}));
    }

    // The only copy is of a version ahead: none is offered, so there is no other one to choose; it
    // says why it does not do, and going back from the file dialog asks again.
    void aCopyOfAVersionAheadIsNotOffered() {
        QVERIFY(!copy(u"ahead"_s, 2, 1, 1).isEmpty());
        wreck(backup::libraryPath(data_));
        QVERIFY(!offer({[](QWidget& box) {
                            QCOMPARE(words(box), u"No se pudo abrir la biblioteca.\n"_s);
                            QCOMPARE(buttons(box),
                                     (QStringList{u"Cerrar"_s, u"Elegir una copia…"_s}));
                            press(u"Elegir una copia…"_s)(box);
                        },
                        press(u"Restaurar copia"_s),
                        [](QWidget& box) {
                            QVERIFY(words(box).contains(u"una versión más reciente"));
                            box.close();
                        },
                        press(u"Elegir una copia…"_s), press(u"Elegir un archivo…"_s),
                        [](QWidget& files) {
                            QVERIFY(qobject_cast<QFileDialog*>(&files));
                            files.close();
                        },
                        press(u"Cancelar"_s), press(u"Cerrar"_s)}));
        QCOMPARE(backup::applyPendingRestore(data_).state, backup::RestoreOutcome::State::None);
    }

    // What can still be read of the library, with copies that do not do: it does not say that there
    // are none.
    void whatCanBeReadIsOfferedBesideCopies() {
        QVERIFY(!copy(u"ahead"_s, 2, 1, 1).isEmpty());
        QVERIFY(QFile::rename(backup::libraryPath(data_),
                              backup::libraryPath(data_) + u".schema-3.bak"_s));
        wreck(backup::libraryPath(data_));
        QVERIFY(offer({[](QWidget& box) {
            QVERIFY(words(box).contains(u"Se puede restaurar la biblioteca que se guardó"));
            QVERIFY(!words(box).contains(u"No hay copias"));
            QCOMPARE(buttons(box),
                     (QStringList{u"Cerrar"_s, u"Elegir una copia…"_s, u"Restaurar copia"_s}));
            press(u"Restaurar copia"_s)(box);
        }}));
        QCOMPARE(backup::applyPendingRestore(data_).state, backup::RestoreOutcome::State::Restored);
    }

    // A damaged library from another place is a copy, whatever its name.
    void aDamagedLibraryFromAnywhereIsACopy() {
        const auto file = temp_->filePath(u"usb/library.sqlite3"_s);
        QVERIFY(QDir().mkpath(temp_->filePath(u"usb"_s)));
        wreck(file);
        wreck(backup::libraryPath(data_));
        QVERIFY(!offer({press(u"Elegir un archivo…"_s),
                        [&file](QWidget& dialog) {
                            auto* files = qobject_cast<QFileDialog*>(&dialog);
                            QVERIFY(files);
                            files->findChild<QLineEdit*>()->setText(file);
                            QMetaObject::invokeMethod(files, "accept");
                        },
                        [](QWidget& box) {
                            QVERIFY(words(box).startsWith(u"La copia está dañada"));
                            box.close();
                        },
                        press(u"Cerrar"_s)}));
    }

    // Closed, nothing is done.
    void closingLeavesItAll() {
        QVERIFY(!copy(u"new"_s, 1, 1).isEmpty());
        QVERIFY(!copy(u"old"_s, 1, 2).isEmpty());
        wreck(backup::libraryPath(data_));
        QVERIFY(!offer({press(u"Cerrar"_s)}));
        QCOMPARE(backup::applyPendingRestore(data_).state, backup::RestoreOutcome::State::None);
    }

    // Nothing here to replace it with: a copy kept anywhere else still does.
    void aFileFromAnywhereDoes() {
        const auto file = temp_->filePath(u"disk.ahbackup"_s);
        const auto here = copy(u"new"_s, 2, 1);
        QVERIFY(QFile::rename(here, file));
        wreck(backup::libraryPath(data_));
        QVERIFY(offer({press(u"Elegir un archivo…"_s), [&file](QWidget& dialog) {
                           auto* files = qobject_cast<QFileDialog*>(&dialog);
                           QVERIFY(files);
                           auto* name = files->findChild<QLineEdit*>();
                           QVERIFY(name);
                           name->setText(file); // as written
                           QMetaObject::invokeMethod(files, "accept");
                       }}));
        QCOMPARE(backup::applyPendingRestore(data_).state, backup::RestoreOutcome::State::Restored);
    }
};

int main(int argc, char* argv[]) {
    // None of the system's: the test works them.
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    RescueTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "rescue_test.moc"
