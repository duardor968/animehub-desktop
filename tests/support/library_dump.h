#ifndef ANIMEHUB_TESTS_LIBRARY_DUMP_H
#define ANIMEHUB_TESTS_LIBRARY_DUMP_H

#include "storage/database.h"

#include <QSqlQuery>
#include <QSqlRecord>
#include <QStringList>
#include <QTest>

#include <algorithm>
#include <iterator>

namespace animehub::testing {

// The columns that only say when something was fetched.
inline const QStringList kFetched{QStringLiteral("refreshed_at"),
                                  QStringLiteral("episodes_synced_at")};

// Every table of a library, row by row, without the columns `but`.
inline QStringList everythingIn(const storage::Database& db, const QStringList& but = {}) {
    QStringList rows;
    auto tables = db.run(QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table' AND "
                                        "name NOT LIKE 'sqlite_%' ORDER BY name"));
    while (tables && tables->next()) {
        const auto table = tables->value(0).toString();
        auto query = db.run(QStringLiteral("SELECT * FROM ") + table);
        if (!query) {
            qFatal("%s cannot be read", qPrintable(table));
        }
        QStringList found;
        while (query->next()) {
            const auto record = query->record();
            QStringList values;
            for (int column = 0; column < record.count(); ++column) {
                if (!but.contains(record.fieldName(column))) {
                    values.append(record.fieldName(column) + u'=' +
                                  (record.isNull(column) ? QStringLiteral("null")
                                                         : record.value(column).toString()));
                }
            }
            found.append(table + u' ' + values.join(u' '));
        }
        found.sort();
        rows += found;
    }
    return rows;
}

// What of one list the other does not have, for a failure to say it.
inline QString missingFrom(const QStringList& rows, const QStringList& others) {
    QStringList gone;
    std::ranges::copy_if(rows, std::back_inserter(gone),
                         [&others](const QString& row) { return !others.contains(row); });
    return gone.join(u'\n');
}

// Times are kept in milliseconds: what is written after this has a later one.
inline void aMomentLater() {
    const auto now = storage::nowMs();
    QVERIFY(QTest::qWaitFor([now] { return storage::nowMs() > now; }));
}

} // namespace animehub::testing

#define COMPARE_LIBRARY(actual, expected)                                                          \
    QVERIFY2((actual) == (expected),                                                               \
             qPrintable(QStringLiteral("now:\n%1\nbefore:\n%2")                                    \
                            .arg(animehub::testing::missingFrom(actual, expected),                 \
                                 animehub::testing::missingFrom(expected, actual))))

#endif // ANIMEHUB_TESTS_LIBRARY_DUMP_H
