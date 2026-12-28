#include "rescue.h"

#include "backup/backup_service.h"
#include "backup/library_copy.h"
#include "backup/restore.h"
#include "backup_view.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QVBoxLayout>

namespace animehub::app {
namespace {

QString chooseFile() {
    return QFileDialog::getOpenFileName(
        nullptr, QStringLiteral("Elegir una copia de seguridad"),
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
        QStringLiteral("Copias de AnimeHub (*.ahbackup);;Todos los archivos (*)"));
}

// One of `copies`, or a file from anywhere; nothing when the person goes back.
QString chooseCopy(const QList<backup::BackupCopy>& copies) {
    QDialog dialog;
    dialog.setWindowTitle(QStringLiteral("Elegir otra copia"));
    auto* list = new QListWidget;
    list->setAccessibleName(QStringLiteral("Copias"));
    for (const auto& copy : copies) {
        auto* line = new QListWidgetItem(BackupView::copyText(copy), list);
        line->setData(Qt::UserRole, copy.path);
    }
    list->setCurrentRow(0);
    list->setMinimumSize(520, 220);
    auto* buttons = new QDialogButtonBox;
    auto* restore =
        buttons->addButton(QStringLiteral("Restaurar copia"), QDialogButtonBox::AcceptRole);
    restore->setDefault(true);
    auto* file =
        buttons->addButton(QStringLiteral("Elegir un archivo…"), QDialogButtonBox::ActionRole);
    buttons->addButton(QStringLiteral("Cancelar"), QDialogButtonBox::RejectRole);
    auto* column = new QVBoxLayout(&dialog);
    column->addWidget(list);
    column->addWidget(buttons);

    QString chosen;
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        chosen = list->currentItem()->data(Qt::UserRole).toString();
        dialog.accept();
    });
    QObject::connect(list, &QListWidget::itemActivated, restore, &QPushButton::click);
    QObject::connect(file, &QPushButton::clicked, &dialog, [&] {
        chosen = chooseFile();
        if (!chosen.isEmpty())
            dialog.accept();
    });
    dialog.exec();
    return chosen;
}

} // namespace

bool offerRescue(const QString& data, const QString& problem) {
    const auto name = QStringLiteral("AnimeHub");
    if (!backup::isDamaged(backup::libraryPath(data))) {
        QMessageBox::critical(nullptr, name, problem);
        return false;
    }
    const auto rescue = backup::findRescue(data);
    auto others = backup::copiesIn(data);
    others.removeIf(
        [&rescue](const backup::BackupCopy& copy) { return rescue && copy.path == rescue->path; });
    while (true) {
        QMessageBox box(QMessageBox::Critical, name, problem);
        const QPushButton* restore = nullptr;
        if (rescue) {
            box.setInformativeText(BackupView::rescueText(*rescue));
            restore = box.addButton(rescue->from == backup::Rescue::From::Damaged
                                        ? QStringLiteral("Recuperar biblioteca")
                                        : QStringLiteral("Restaurar copia"),
                                    QMessageBox::AcceptRole);
        }
        const auto* other = box.addButton(others.isEmpty() ? QStringLiteral("Elegir un archivo…")
                                                           : QStringLiteral("Elegir otra copia…"),
                                          QMessageBox::ActionRole);
        box.addButton(QStringLiteral("Cerrar"), QMessageBox::RejectRole);
        box.exec();
        QString chosen;
        if (restore != nullptr && box.clickedButton() == restore)
            chosen = rescue->path;
        else if (box.clickedButton() == other)
            chosen = others.isEmpty() ? chooseFile() : chooseCopy(others);
        else
            return false;
        if (chosen.isEmpty())
            continue;
        const auto staged = backup::stageRestore(data, chosen);
        if (staged)
            return true;
        QMessageBox::critical(nullptr, name, BackupView::describe(staged.error()));
    }
}

} // namespace animehub::app
