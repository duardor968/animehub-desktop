// Leaving the library as it was before the videos of a folder were linked: LibraryRepository's
// touchedSince and takeOut.
#include "library_repository.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <array>
#include <ranges>

namespace animehub::library {
namespace {

// For `IN (SELECT value FROM json_each(?))`.
QString listOf(const QStringList& slugs) {
    return QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(slugs)).toJson(QJsonDocument::Compact));
}

} // namespace

Stored<QSet<QString>> LibraryRepository::joinedSince(const WorkChange::Around& before) const {
    auto works = librarySlugs();
    if (works) {
        works->subtract(before.library);
    }
    return works;
}

Stored<QSet<QString>> LibraryRepository::touched(const QSet<QString>& works,
                                                 const WorkChange::Around& before) const {
    const auto all = listOf(works.values());
    QSet<QString> theirs;
    auto rows = database_.run(QStringLiteral("SELECT a.slug FROM anime a WHERE a.slug IN (SELECT "
                                             "value FROM json_each(?)) AND NOT (%1)")
                                  .arg(kUntouched),
                              {all});
    if (!rows) {
        return std::unexpected(rows.error());
    }
    while (rows->next()) {
        theirs.insert(rows->value(0).toString());
    }
    rows->finish();
    // A franchise made since goes with them, but not one where the person has put another work.
    auto members = database_.run(
        QStringLiteral("SELECT m.slug, m.franchise_id FROM franchise_member m WHERE m.slug IN "
                       "(SELECT value FROM json_each(?)) AND EXISTS (SELECT 1 FROM "
                       "franchise_member other WHERE other.franchise_id = m.franchise_id AND "
                       "other.manual = 1 AND other.included = 1)"),
        {all});
    if (!members) {
        return std::unexpected(members.error());
    }
    while (members->next()) {
        if (!before.franchises.contains(members->value(1).toLongLong())) {
            theirs.insert(members->value(0).toString());
        }
    }
    return theirs;
}

Stored<bool> LibraryRepository::touchedSince(const WorkChange::Around& before) const {
    const auto joined = joinedSince(before);
    if (!joined) {
        return std::unexpected(joined.error());
    }
    const auto theirs = touched(*joined, before);
    if (!theirs) {
        return std::unexpected(theirs.error());
    }
    if (!theirs->isEmpty()) {
        return true;
    }
    auto excluded = database_.run(QStringLiteral("SELECT slug FROM personal_exclusion"));
    if (!excluded) {
        return std::unexpected(excluded.error());
    }
    while (excluded->next()) {
        const auto slug = excluded->value(0).toString();
        if (!before.excluded.contains(slug) && !before.library.contains(slug)) {
            return true;
        }
    }
    return false;
}

Stored<QStringList> LibraryRepository::takeOut(const WorkChange::Around& before) {
    QStringList out;
    auto stored = database_.transaction([&]() -> Stored<void> {
        const auto joined = joinedSince(before);
        if (!joined) {
            return std::unexpected(joined.error());
        }
        const auto all = listOf(joined->values());
        auto staying = touched(*joined, before);
        if (!staying) {
            return std::unexpected(staying.error());
        }
        auto files = database_.run(QStringLiteral("SELECT DISTINCT slug FROM episode_file WHERE "
                                                  "slug IN (SELECT value FROM json_each(?))"),
                                   {all});
        if (!files) {
            return std::unexpected(files.error());
        }
        while (files->next()) {
            staying->insert(files->value(0).toString());
        }
        files->finish();
        auto members =
            database_.run(QStringLiteral("SELECT franchise_id, slug FROM franchise_member WHERE "
                                         "included = 1 AND slug IN (SELECT value FROM "
                                         "json_each(?))"),
                          {all});
        if (!members) {
            return std::unexpected(members.error());
        }
        QHash<qint64, QSet<QString>> franchises;
        while (members->next()) {
            franchises[members->value(0).toLongLong()].insert(members->value(1).toString());
        }
        members->finish();
        auto gone = *joined - *staying;
        for (const auto& together : std::as_const(franchises)) {
            // Any one of them that stays brings the rest back.
            if (together.intersects(*staying)) {
                gone.subtract(together);
            }
        }
        if (gone.isEmpty()) {
            return {};
        }
        out = gone.values();
        const auto going = listOf(out);
        const auto excluded = gone & before.excluded;
        for (const auto& [sql, slugs] :
             {std::pair{QStringLiteral("UPDATE anime SET in_library = 0, archived = 0, notify = 1, "
                                       "added_at = NULL WHERE slug IN (SELECT value FROM "
                                       "json_each(?))"),
                        going},
              {QStringLiteral("UPDATE episode SET is_new = 0 WHERE is_new = 1 AND slug IN (SELECT "
                              "value FROM json_each(?))"),
               going},
              {QStringLiteral("INSERT OR IGNORE INTO personal_exclusion(slug) SELECT value FROM "
                              "json_each(?)"),
               listOf(excluded.values())}}) {
            if (auto done = database_.run(sql, {slugs}); !done) {
                return std::unexpected(done.error());
            }
        }
        if (auto ended = change_log_.endJoins(out); !ended) {
            return ended;
        }
        // The library keeps the relations only of what it follows.
        auto relations = database_.run(
            QStringLiteral("SELECT source_slug, target_slug FROM anime_relation WHERE source_slug "
                           "IN (SELECT value FROM json_each(?)) OR target_slug IN (SELECT value "
                           "FROM json_each(?))"),
            {going, going});
        if (!relations) {
            return std::unexpected(relations.error());
        }
        QList<std::pair<QString, QString>> fresh;
        while (relations->next()) {
            std::pair link{relations->value(0).toString(), relations->value(1).toString()};
            if (!before.relations.contains(link)) {
                fresh.append(std::move(link));
            }
        }
        relations->finish();
        for (const auto& [source, target] : std::as_const(fresh)) {
            if (auto done = database_.run(QStringLiteral("DELETE FROM anime_relation WHERE "
                                                         "source_slug = ? AND target_slug = ?"),
                                          {source, target});
                !done) {
                return std::unexpected(done.error());
            }
        }
        QStringList loose;
        for (const auto& [franchise, slugs] : std::as_const(franchises).asKeyValueRange()) {
            if (!slugs.intersects(gone)) {
                continue;
            }
            auto left = leaveFranchise(franchise, gone, before);
            if (!left) {
                return std::unexpected(left.error());
            }
            loose += *left;
        }
        return regroup(loose);
    });
    if (!stored) {
        return std::unexpected(stored.error());
    }
    return out;
}

Stored<QStringList> LibraryRepository::leaveFranchise(qint64 franchise, const QSet<QString>& gone,
                                                      const WorkChange::Around& before) {
    auto members = database_.run(QStringLiteral("SELECT slug, included, manual FROM "
                                                "franchise_member WHERE franchise_id = ?"),
                                 {franchise});
    if (!members) {
        return std::unexpected(members.error());
    }
    QStringList leaving;
    QStringList there;     // before, or put there by hand
    QSet<QString> arrived; // since, by itself
    while (members->next()) {
        const auto slug = members->value(0).toString();
        const bool by_hand = members->value(2).toBool();
        const bool was = before.members.contains({franchise, slug});
        if (!was && !by_hand && gone.contains(slug)) {
            leaving.append(slug);
        } else if (members->value(1).toBool()) {
            if (was || by_hand) {
                there.append(slug);
            } else {
                arrived.insert(slug);
            }
        }
    }
    members->finish();
    const auto title = before.franchises.constFind(franchise);
    if (title == before.franchises.cend()) {
        auto done =
            database_.run(QStringLiteral("DELETE FROM franchise WHERE id = ?"), {franchise});
        return done ? Stored<QStringList>(arrived.values()) : std::unexpected(done.error());
    }
    // One that arrived stays if it follows those that were there, one after another.
    auto relations =
        database_.run(QStringLiteral("SELECT source_slug, target_slug FROM anime_relation WHERE "
                                     "source_slug IN (SELECT value FROM json_each(?)) OR "
                                     "target_slug IN (SELECT value FROM json_each(?))"),
                      {listOf(arrived.values()), listOf(arrived.values())});
    if (!relations) {
        return std::unexpected(relations.error());
    }
    QHash<QString, QStringList> links;
    while (relations->next()) {
        const auto source = relations->value(0).toString();
        const auto target = relations->value(1).toString();
        links[source].append(target);
        links[target].append(source);
    }
    relations->finish();
    const auto were = there.size();
    for (qsizetype next = 0; next < there.size(); ++next) {
        const auto others = links.value(there[next]);
        for (const auto& other : others) {
            if (arrived.remove(other)) {
                there.append(other);
            }
        }
    }
    const auto loose = arrived.values();
    if (auto done = database_.run(QStringLiteral("DELETE FROM franchise_member WHERE franchise_id "
                                                 "= ? AND slug IN (SELECT value FROM "
                                                 "json_each(?))"),
                                  {franchise, listOf(leaving + loose)});
        !done) {
        return std::unexpected(done.error());
    }
    if (there.size() == were) {
        auto done = database_.run(QStringLiteral("UPDATE franchise SET title = ? WHERE id = ?"),
                                  {*title, franchise});
        return done ? Stored<QStringList>(loose) : std::unexpected(done.error());
    }
    const auto named = syncAutoFranchiseTitle(franchise);
    return named ? Stored<QStringList>(loose) : std::unexpected(named.error());
}

Stored<void> LibraryRepository::regroup(const QStringList& works) {
    if (works.size() < 2) {
        return {};
    }
    const auto all = listOf(works);
    auto alone = database_.run(
        QStringLiteral("SELECT slug FROM anime a WHERE slug IN (SELECT value FROM json_each(?)) "
                       "AND NOT EXISTS (SELECT 1 FROM franchise_member m WHERE m.slug = a.slug AND "
                       "(m.included = 1 OR m.manual = 1)) ORDER BY slug"),
        {all});
    if (!alone) {
        return std::unexpected(alone.error());
    }
    QStringList free;
    while (alone->next()) {
        free.append(alone->value(0).toString());
    }
    alone->finish();
    auto relations = database_.run(
        QStringLiteral("SELECT source_slug, target_slug, EXISTS (SELECT 1 FROM franchise_member m "
                       "WHERE m.included = 1 AND m.slug IN (source_slug, target_slug)) FROM "
                       "anime_relation WHERE source_slug IN (SELECT value FROM json_each(?)) OR "
                       "target_slug IN (SELECT value FROM json_each(?))"),
        {all, all});
    if (!relations) {
        return std::unexpected(relations.error());
    }
    QHash<QString, QStringList> links;
    QSet<QString> near_group;
    while (relations->next()) {
        const auto source = relations->value(0).toString();
        const auto target = relations->value(1).toString();
        links[source].append(target);
        links[target].append(source);
        if (relations->value(2).toBool()) {
            near_group.unite({source, target});
        }
    }
    relations->finish();
    while (!free.isEmpty()) {
        QStringList together{free.takeFirst()};
        for (qsizetype next = 0; next < together.size(); ++next) {
            const auto others = links.value(together[next]);
            for (const auto& other : others) {
                if (free.removeOne(other)) {
                    together.append(other);
                }
            }
        }
        // Joining an existing franchise is discovery's call, as in groupLinkedWorks().
        if (together.size() < 2 || std::ranges::any_of(together, [&](const QString& slug) {
                return near_group.contains(slug);
            })) {
            continue;
        }
        const auto id = createFranchise(together.first());
        if (!id) {
            return std::unexpected(id.error());
        }
        for (const auto& slug : std::as_const(together)) {
            if (auto done = database_.run(
                    QStringLiteral("INSERT INTO franchise_member(franchise_id, slug, included, "
                                   "manual) VALUES (?, ?, 1, 0)"),
                    {*id, slug});
                !done) {
                return std::unexpected(done.error());
            }
        }
        if (auto named = syncAutoFranchiseTitle(*id); !named) {
            return named;
        }
    }
    return {};
}

} // namespace animehub::library
