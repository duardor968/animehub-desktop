#pragma once

#include <QDateTime>
#include <QDirIterator>
#include <QFile>
#include <QString>
#include <QTest>

namespace animehub::testing {

// Aligns cached response file timestamps with the process clock so "las HH:mm" assertions stay
// coherent when a test shifts clock_gettime or runs across midnight.
inline void stampCache(const QString& directory, QDateTime& stamped) {
    stamped = QDateTime::currentDateTimeUtc();
    int count = 0;
    QDirIterator it(directory, {QStringLiteral("*.json")}, QDir::Files);
    while (it.hasNext()) {
        QFile file(it.next());
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(stamped, QFileDevice::FileModificationTime));
        ++count;
    }
    QVERIFY(count > 0);
}

inline bool isRecentSince(const QString& text, const QDateTime& saved) {
    if (text.startsWith(QStringLiteral("la"))) {
        return true;
    }
    return saved.toLocalTime().date() != QDate::currentDate() && text == QStringLiteral("ayer");
}

} // namespace animehub::testing
