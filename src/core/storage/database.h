#ifndef ANIMEHUB_CORE_DATABASE_H
#define ANIMEHUB_CORE_DATABASE_H

#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QVariant>

#include <expected>
#include <functional>
#include <memory>

namespace animehub::storage {

struct StorageError {
    QString message;
    int code = 0; // SQLite's extended result code; 0 when the error is not SQLite's

    // What the file holds is wrong (SQLITE_CORRUPT, SQLITE_NOTADB). Any other error may pass: a
    // full disk, a file another program holds.
    [[nodiscard]] bool corrupt() const {
        return (code & 0xff) == 11 || (code & 0xff) == 26;
    }
    // Another connection has it (SQLITE_BUSY, SQLITE_LOCKED).
    [[nodiscard]] bool busy() const {
        return (code & 0xff) == 5 || (code & 0xff) == 6;
    }
};

// What a query or a connection says went wrong.
[[nodiscard]] StorageError failure(const QSqlError& error);

template <class T> using Stored = std::expected<T, StorageError>;

// Owns one SQLite connection (WAL, foreign keys, STRICT tables) and its schema migrations.
// A connection belongs to the thread that opened it.
class Database {
public:
    // `path` ":memory:" opens a private in-memory database.
    [[nodiscard]] static Stored<std::unique_ptr<Database>> open(const QString& path);

    // A new library with the tables of that schema version, to compare and rebuild older ones.
    [[nodiscard]] static Stored<std::unique_ptr<Database>> create(const QString& path, int schema);

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    ~Database();

    [[nodiscard]] QSqlDatabase connection() const;
    [[nodiscard]] int schemaVersion() const;

    // Runs `body` inside a transaction; commits only when it succeeds.
    Stored<void> transaction(const std::function<Stored<void>()>& body);
    // Runs a `body` that only reads: all of it as the library is now, holding up nobody's writes.
    Stored<void> moment(const std::function<Stored<void>()>& body);

    // Prepares and runs `sql` with positional bindings.
    Stored<QSqlQuery> run(const QString& sql, const QVariantList& bindings = {}) const;
    // A statement prepared once for a loop, then run with each set of positional bindings.
    [[nodiscard]] Stored<QSqlQuery> prepare(const QString& sql) const;
    Stored<void> execute(QSqlQuery& query, const QVariantList& bindings) const;

    // Statements run on this connection so far: what a code path costs, for tests and probes.
    [[nodiscard]] quint64 statementCount() const {
        return statements_;
    }
    // And transactions: each one waits for the disk.
    [[nodiscard]] quint64 transactionCount() const {
        return transactions_;
    }

private:
    explicit Database(QString connection_name);
    [[nodiscard]] static Stored<std::unique_ptr<Database>> connect(const QString& path);
    Stored<void> migrate(int target);
    Stored<void> within(const QString& how, const std::function<Stored<void>()>& body);

    QString connection_name_;
    mutable quint64 statements_ = 0;
    quint64 transactions_ = 0;
};

[[nodiscard]] qint64 nowMs();

} // namespace animehub::storage

#endif // ANIMEHUB_CORE_DATABASE_H
