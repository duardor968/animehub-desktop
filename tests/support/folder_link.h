#ifndef ANIMEHUB_TESTS_FOLDER_LINK_H
#define ANIMEHUB_TESTS_FOLDER_LINK_H

#include <QDir>
#include <QFile>
#include <QProcess>

namespace animehub::testing {

// Makes `link` another way into the folder `real`: a junction on Windows, which unlike a link asks
// for no permission.
inline bool linkFolder(const QString& real, const QString& link) {
#ifdef Q_OS_WIN
    return QProcess::execute(QStringLiteral("cmd.exe"),
                             {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                              QDir::toNativeSeparators(link), QDir::toNativeSeparators(real)}) == 0;
#else
    return QFile::link(real, link);
#endif
}

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_FOLDER_LINK_H
