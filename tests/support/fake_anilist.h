#ifndef ANIMEHUB_TESTS_FAKE_ANILIST_H
#define ANIMEHUB_TESTS_FAKE_ANILIST_H

#include "http_test_server.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QUrl>

#include <functional>
#include <optional>

namespace animehub::testing {

// AniList's GraphQL API as docs.anilist.co and its schema describe it on 2026-12-23, over plain
// HTTP on this computer: a person with a list, works to search, and its ways of saying no.
class FakeAniList final {
public:
    struct Work {
        int id = 0;
        QString title;
        int year = 0;
        int episodes = 0; // 0: null, not known
        QString format = QStringLiteral("TV");
        QString status = QStringLiteral("FINISHED");
        QStringList synonyms;
    };
    struct Entry {
        QString status;
        int progress = 0;
        int score = 0;
        bool operator==(const Entry&) const = default;
    };
    using Response = HttpTestServer::Response;

    FakeAniList();

    [[nodiscard]] bool listen() {
        return server.listen();
    }
    [[nodiscard]] QUrl url() const {
        return server.url();
    }
    void add(const Work& work) {
        works.insert(work.id, work);
    }

    // How many requests of each kind it answered: "viewer", "list", "search", "read", "save".
    [[nodiscard]] int count(const QString& kind) const {
        return static_cast<int>(kinds.count(kind));
    }

    // {"errors":[{"message":…,"status":…}]}
    [[nodiscard]] static Response error(int status, const QString& message, int http = 0);

    HttpTestServer server;
    QMap<int, Work> works;
    QMap<int, Entry> list;
    qint64 userId = 77;
    QString userName = QStringLiteral("Persona");
    QByteArray token = "head.eyJzdWIiOiI3NyJ9.signature";
    int chunk = 500; // entries a chunk holds, whatever is asked for
    QStringList kinds;
    QList<QJsonObject> saves; // the variables of each mutation taken
    QList<QByteArray> userAgents;
    // Answers in place of the normal one; it sees the kind of the request.
    std::function<std::optional<Response>(const QString& kind, const QJsonObject& variables)>
        instead;

private:
    [[nodiscard]] Response answer(const HttpTestServer::Request& request);
    [[nodiscard]] static QJsonObject json(const Work& work);
    [[nodiscard]] static QJsonObject json(const Entry& entry);
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_FAKE_ANILIST_H
