// The library as it is before the videos of a folder are linked, and putting it back.
#include "library_repository.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlRecord>

#include <algorithm>
#include <array>
#include <ranges>

namespace animehub::library {
namespace {

// What a person has in the library, in SQL: their works, but for those of `library` who has them
// and how, whatever they are. Titles, episodes that nobody has begun and pictures are the
// catalog's.
constexpr std::array kPersonal = {
    "SELECT 'work', slug, favorite, score, note, audio, watch_later, keep_ahead, last_activity_at "
    "FROM anime WHERE favorite <> 0 OR score IS NOT NULL OR note <> '' OR audio IS NOT NULL OR "
    "watch_later <> 0 OR keep_ahead <> 0 OR last_activity_at IS NOT NULL ORDER BY slug",
    "SELECT 'there', slug, archived, notify, auto_download, added_at FROM anime WHERE in_library "
    "= 1 AND slug IN (SELECT value FROM json_each(:library)) ORDER BY slug",
    "SELECT 'episode', slug, number, state, position_ms, duration_ms, state_at FROM episode WHERE "
    "state <> 0 OR position_ms <> 0 ORDER BY slug, number",
    "SELECT 'viewing', id, slug, number, started_at, ended_at, watched_ms, finished FROM viewing "
    "ORDER BY id",
    "SELECT 'playlist', position, slug, number FROM up_next ORDER BY position",
    "SELECT 'arranged', franchise_id, slug, included FROM franchise_member WHERE manual = 1 OR "
    "included = 0 ORDER BY franchise_id, slug",
    "SELECT 'download', id, slug, number FROM download ORDER BY id",
    // What is theirs by hand, and what KeepAhead was told of each.
    "SELECT 'told', name FROM maintenance WHERE name LIKE 'by_hand/%' OR name LIKE "
    "'keep_ahead.bin/%' OR name LIKE 'keep_ahead.skip/%' OR name LIKE "
    "'keep_ahead.keep/%' ORDER BY name",
    "SELECT 'AniList', slug, state, (SELECT group_concat(media_id) FROM (SELECT media_id FROM "
    "anilist_part p WHERE p.slug = m.slug ORDER BY part)) FROM anilist_match m WHERE manual = 1 "
    "ORDER BY slug"};

} // namespace

Stored<QByteArray> LibraryRepository::personal(const QSet<QString>& library) const {
    const auto list = QString::fromUtf8(
        QJsonDocument(QJsonArray::fromStringList(library.values())).toJson(QJsonDocument::Compact));
    QCryptographicHash digest(QCryptographicHash::Sha256);
    for (const auto* sql : kPersonal) {
        auto text = QString::fromLatin1(sql);
        const bool of_the_library = text.contains(QStringLiteral(":library"));
        auto rows = database_.run(text.replace(QStringLiteral(":library"), QStringLiteral("?")),
                                  of_the_library ? QVariantList{list} : QVariantList{});
        if (!rows) {
            return std::unexpected(rows.error());
        }
        const int columns = rows->record().count();
        while (rows->next()) {
            for (int column = 0; column < columns; ++column) {
                const auto value = rows->value(column);
                digest.addData(value.isNull() ? QByteArrayView("\x01") : QByteArrayView("\x02"));
                digest.addData(value.toString().toUtf8());
            }
            digest.addData(QByteArrayView("\x03"));
        }
    }
    return digest.result().toHex();
}

Stored<LibraryImage> LibraryRepository::image() const {
    LibraryImage image;
    auto around = this->around();
    if (!around) {
        return std::unexpected(around.error());
    }
    image.around = std::move(*around);
    auto outside = this->outside();
    if (!outside) {
        return std::unexpected(outside.error());
    }
    image.outside = std::move(*outside);
    auto personal = this->personal(image.around.library);
    if (!personal) {
        return std::unexpected(personal.error());
    }
    image.personal = std::move(*personal);
    return image;
}

Stored<QHash<QString, LibraryImage::Place>> LibraryRepository::outside() const {
    auto rows = database_.run(
        QStringLiteral("SELECT slug, archived, notify, auto_download FROM anime WHERE in_library = "
                       "0 AND (archived <> 0 OR notify <> 1 OR auto_download <> 0)"));
    if (!rows) {
        return std::unexpected(rows.error());
    }
    QHash<QString, LibraryImage::Place> places;
    while (rows->next()) {
        places.insert(rows->value(0).toString(), {.archived = rows->value(1).toBool(),
                                                  .notify = rows->value(2).toBool(),
                                                  .autoDownload = rows->value(3).toBool()});
    }
    return places;
}

Stored<bool> LibraryRepository::onlyAdded(const LibraryImage& image,
                                          const QStringList& added) const {
    const auto& before = image.around;
    const auto around = this->around();
    if (!around) {
        return std::unexpected(around.error());
    }
    const auto& now = *around;
    const auto joined = now.library - before.library;
    // One that has gone out is seen in personal().
    if (now.excluded + (before.excluded & joined) != before.excluded ||
        !now.members.contains(before.members) || !now.relations.contains(before.relations)) {
        return false;
    }
    // The franchises with one of those, and with one of `added`.
    QSet<qint64> theirs;
    QSet<qint64> of_added;
    for (const auto& [franchise, slug] : now.members) {
        if (joined.contains(slug)) {
            theirs.insert(franchise);
            if (added.contains(slug)) {
                of_added.insert(franchise);
            }
        }
    }
    auto brought = joined - QSet(added.begin(), added.end());
    for (const auto& [franchise, slug] : now.members) {
        if (of_added.contains(franchise)) {
            brought.remove(slug);
        } else if (!theirs.contains(franchise) && !before.members.contains({franchise, slug})) {
            return false;
        }
    }
    if (!brought.isEmpty()) {
        return false;
    }
    for (const auto& [franchise, title] : now.franchises.asKeyValueRange()) {
        if (!theirs.contains(franchise) && before.franchises.value(franchise) != title) {
            return false;
        }
    }
    if (std::ranges::any_of(before.franchises.keys(),
                            [&](qint64 id) { return !now.franchises.contains(id); })) {
        return false;
    }
    // Of one that is not in the library, a relation is only the catalog's.
    const auto counts = [&](const QString& slug) { return before.library.contains(slug); };
    if (std::ranges::any_of(now.relations, [&](const auto& relation) {
            return counts(relation.first) && counts(relation.second) &&
                   !before.relations.contains(relation);
        })) {
        return false;
    }
    auto outside = this->outside();
    if (!outside) {
        return std::unexpected(outside.error());
    }
    for (const auto& [slug, place] : image.outside.asKeyValueRange()) {
        if (joined.contains(slug)) {
            outside->insert(slug, place);
        }
    }
    if (*outside != image.outside) {
        return false;
    }
    const auto personal = this->personal(before.library);
    return personal ? Stored<bool>(*personal == image.personal) : std::unexpected(personal.error());
}

Stored<QStringList> LibraryRepository::putBack(const LibraryImage& image) {
    const auto& before = image.around;
    const auto now = around();
    if (!now) {
        return std::unexpected(now.error());
    }
    const auto out = (now->library - before.library).values();
    if (auto done = putOut(out, before); !done) {
        return std::unexpected(done.error());
    }
    const auto run = [this](const QString& sql, const QVariantList& values) -> Stored<void> {
        auto done = database_.run(sql, values);
        return done ? Stored<void>() : std::unexpected(done.error());
    };
    for (const auto& [slug, place] : image.outside.asKeyValueRange()) {
        if (auto done = run(
                QStringLiteral("UPDATE anime SET archived = ?, notify = ?, "
                               "auto_download = ? WHERE slug = ?"),
                {place.archived ? 1 : 0, place.notify ? 1 : 0, place.autoDownload ? 1 : 0, slug});
            !done) {
            return std::unexpected(done.error());
        }
    }
    for (const auto& [franchise, slug] : now->members) {
        if (!before.members.contains({franchise, slug})) {
            if (auto done = run(QStringLiteral("DELETE FROM franchise_member WHERE franchise_id = "
                                               "? AND slug = ?"),
                                {franchise, slug});
                !done) {
                return std::unexpected(done.error());
            }
        }
    }
    for (const auto& [franchise, title] : now->franchises.asKeyValueRange()) {
        const auto was = before.franchises.constFind(franchise);
        if (was != before.franchises.cend() && *was == title) {
            continue;
        }
        if (auto done = was == before.franchises.cend()
                            ? run(QStringLiteral("DELETE FROM franchise WHERE id = ?"), {franchise})
                            : run(QStringLiteral("UPDATE franchise SET title = ? WHERE id = ?"),
                                  {*was, franchise});
            !done) {
            return std::unexpected(done.error());
        }
    }
    for (const auto& relation : now->relations) {
        if (!before.relations.contains(relation)) {
            if (auto done = run(QStringLiteral("DELETE FROM anime_relation WHERE source_slug = ? "
                                               "AND target_slug = ?"),
                                {relation.first, relation.second});
                !done) {
                return std::unexpected(done.error());
            }
        }
    }
    return out;
}

} // namespace animehub::library
