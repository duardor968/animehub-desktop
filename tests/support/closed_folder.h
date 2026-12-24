#ifndef ANIMEHUB_TESTS_CLOSED_FOLDER_H
#define ANIMEHUB_TESTS_CLOSED_FOLDER_H

#include <QDir>
#include <QFile>
#include <QProcess>

namespace animehub::testing {

// Nobody can look into `folder` while it lives. The administrator of a Linux can anyway: see
// isClosed().
class ClosedFolder {
public:
    explicit ClosedFolder(QString folder) : folder_(std::move(folder)) {
#ifdef Q_OS_WIN
        icacls({QStringLiteral("/deny"), QStringLiteral("*S-1-1-0:(RX)")});
#else
        QFile::setPermissions(folder_, {});
#endif
    }
    ~ClosedFolder() {
#ifdef Q_OS_WIN
        icacls({QStringLiteral("/remove:d"), QStringLiteral("*S-1-1-0")});
#else
        QFile::setPermissions(folder_, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
#endif
    }
    ClosedFolder(const ClosedFolder&) = delete;
    ClosedFolder& operator=(const ClosedFolder&) = delete;

    // For a folder with something in it.
    [[nodiscard]] bool isClosed() const {
        return QDir(folder_).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty();
    }

private:
#ifdef Q_OS_WIN
    void icacls(const QStringList& change) const {
        QProcess process;
        process.start(QStringLiteral("icacls.exe"),
                      QStringList{QDir::toNativeSeparators(folder_)} + change);
        process.waitForFinished();
    }
#endif

    QString folder_;
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_CLOSED_FOLDER_H
