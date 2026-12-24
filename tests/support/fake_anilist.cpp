#include "fake_anilist.h"

#include <QJsonArray>
#include <QJsonDocument>

namespace animehub::testing {
namespace {

using namespace Qt::StringLiterals;

HttpTestServer::Response body(const QJsonObject& object, int status = 200) {
    return {.status = status,
            .body = QJsonDocument(object).toJson(QJsonDocument::Compact),
            .headers = {{"Content-Type", "application/json"},
                        {"X-RateLimit-Limit", "6000"},
                        {"X-RateLimit-Remaining", "59"}}};
}

} // namespace

FakeAniList::FakeAniList() {
    server.route("POST", "/",
                 [this](const HttpTestServer::Request& request) { return answer(request); });
}

HttpTestServer::Response FakeAniList::error(int status, const QString& message, int http) {
    return body(
        {{u"data"_s, QJsonValue::Null},
         {u"errors"_s, QJsonArray{QJsonObject{{u"message"_s, message}, {u"status"_s, status}}}}},
        http > 0 ? http : status);
}

QJsonObject FakeAniList::json(const Work& work) {
    return {{u"id"_s, work.id},
            {u"title"_s, QJsonObject{{u"romaji"_s, work.title},
                                     {u"english"_s, QJsonValue::Null},
                                     {u"native"_s, QJsonValue::Null}}},
            {u"synonyms"_s, QJsonArray::fromStringList(work.synonyms)},
            {u"format"_s, work.format},
            {u"status"_s, work.status},
            {u"episodes"_s, work.episodes > 0 ? QJsonValue(work.episodes) : QJsonValue()},
            {u"startDate"_s, QJsonObject{{u"year"_s, work.year}}},
            {u"siteUrl"_s, u"https://anilist.co/anime/%1"_s.arg(work.id)},
            {u"coverImage"_s,
             QJsonObject{{u"medium"_s, u"https://s4.anilist.co/small/%1.jpg"_s.arg(work.id)}}}};
}

QJsonObject FakeAniList::json(const Entry& entry) {
    return {
        {u"status"_s, entry.status}, {u"progress"_s, entry.progress}, {u"score"_s, entry.score}};
}

HttpTestServer::Response FakeAniList::answer(const HttpTestServer::Request& request) {
    const auto sent = QJsonDocument::fromJson(request.body).object();
    const auto query = sent.value(u"query").toString();
    const auto variables = sent.value(u"variables").toObject();
    const auto kind = query.contains(u"SaveMediaListEntry")    ? u"save"_s
                      : query.contains(u"MediaListCollection") ? u"list"_s
                      : query.contains(u"Viewer")              ? u"viewer"_s
                      : query.contains(u"id_in")               ? u"read"_s
                                                               : u"search"_s;
    kinds.append(kind);
    userAgents.append(request.headers.value("user-agent"));
    if (instead) {
        if (const auto other = instead(kind, variables)) {
            return *other;
        }
    }
    const auto authorization = request.headers.value("authorization");
    if (!authorization.isEmpty() && authorization != "Bearer " + token) {
        return error(400, u"Invalid token"_s);
    }
    if (authorization.isEmpty() && kind != u"search") {
        return error(401, u"Unauthorized."_s);
    }
    if (kind == u"viewer") {
        return body({{u"data"_s, QJsonObject{{u"Viewer"_s, QJsonObject{{u"id"_s, userId},
                                                                       {u"name"_s, userName}}}}}});
    }
    if (kind == u"search") {
        const auto text = variables.value(u"text").toString();
        QJsonArray media;
        for (const auto& work : std::as_const(works)) {
            if (work.title.contains(text, Qt::CaseInsensitive)) {
                media.append(json(work));
            }
        }
        return body({{u"data"_s, QJsonObject{{u"Page"_s, QJsonObject{{u"media"_s, media}}}}}});
    }
    if (kind == u"read") {
        QJsonArray media;
        for (const auto& id : variables.value(u"ids").toArray()) {
            if (const auto work = works.constFind(id.toInt()); work != works.cend()) {
                auto object = json(*work);
                const auto entry = list.constFind(work->id);
                object.insert(u"mediaListEntry"_s,
                              entry == list.cend() ? QJsonValue() : QJsonValue(json(*entry)));
                media.append(object);
            }
        }
        return body({{u"data"_s, QJsonObject{{u"Page"_s, QJsonObject{{u"media"_s, media}}}}}});
    }
    if (kind == u"list") {
        const int first = (variables.value(u"chunk").toInt() - 1) * chunk;
        QJsonArray entries;
        int index = 0;
        for (const auto& [id, entry] : list.asKeyValueRange()) {
            if (index >= first && index < first + chunk) {
                auto object = json(entry);
                object.insert(u"media"_s, json(works.value(id)));
                entries.append(object);
            }
            ++index;
        }
        // Each entry again, as in one of the person's own lists.
        const QJsonArray lists{QJsonObject{{u"entries"_s, entries}},
                               QJsonObject{{u"entries"_s, entries}}};
        return body(
            {{u"data"_s, QJsonObject{{u"MediaListCollection"_s,
                                      QJsonObject{{u"hasNextChunk"_s, list.size() > first + chunk},
                                                  {u"lists"_s, lists}}}}}});
    }
    const int id = variables.value(u"media").toInt();
    if (!works.contains(id)) {
        return error(404, u"Not Found."_s);
    }
    saves.append(variables);
    auto& entry = list[id];
    if (variables.contains(u"progress")) {
        entry.progress = variables.value(u"progress").toInt();
    }
    if (variables.contains(u"status")) {
        entry.status = variables.value(u"status").toString();
    } else if (entry.status.isEmpty()) {
        entry.status = u"CURRENT"_s;
    }
    if (variables.contains(u"scoreRaw")) {
        entry.score = variables.value(u"scoreRaw").toInt();
    }
    return body({{u"data"_s, QJsonObject{{u"SaveMediaListEntry"_s, json(entry)}}}});
}

} // namespace animehub::testing
