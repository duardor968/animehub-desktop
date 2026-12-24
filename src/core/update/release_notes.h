#ifndef ANIMEHUB_CORE_RELEASE_NOTES_H
#define ANIMEHUB_CORE_RELEASE_NOTES_H

#include "update_types.h"

#include <QByteArray>
#include <QLatin1StringView>
#include <QList>
#include <QString>
#include <QUrl>

namespace animehub::update {

inline constexpr QLatin1StringView kDefaultReleaseNotesResourcePath{":/AnimeHub/releases.json"};

// Parses bundled `releases.json`, validates entries with `SemVer::parse`, deduplicates by
// canonical version, ignores malformed records, and returns entries sorted strictly descending
// by SemVer.
[[nodiscard]] QList<ReleaseNoteEntry> parseReleaseNotesJson(const QByteArray& json);

// Loads and parses the bundled release notes JSON from Qt resources (default:
// `:/AnimeHub/releases.json`) or a caller-provided resource/file path.
[[nodiscard]] QList<ReleaseNoteEntry>
loadBundledReleaseNotes(const QString& resource_path = QString(kDefaultReleaseNotesResourcePath));

// Returns true iff all three versions are valid SemVer and `last_seen < version <= current`.
[[nodiscard]] bool isReleaseUnread(const QString& version, const QString& last_seen_version,
                                   const QString& current_version);

// Counts entries in `entries` satisfying `isReleaseUnread(entry.version, last_seen, current)`.
[[nodiscard]] int countUnreadReleases(const QList<ReleaseNoteEntry>& entries,
                                      const QString& last_seen_version,
                                      const QString& current_version);

// Returns the highest canonical SemVer in `entries` strictly lower than `current_version`,
// or empty string if none exists.
[[nodiscard]] QString previousReleaseVersion(const QList<ReleaseNoteEntry>& entries,
                                             const QString& current_version);

// Normalizes the initial `lastSeenReleaseVersion`:
// - Preserves a valid `stored_last_seen` (canonicalized).
// - On a brand-new install (`!existing_profile`), returns `current_version` (0 unread).
// - On an upgrade from a pre-changelog install (`existing_profile` with missing/invalid
//   `stored_last_seen`), returns `previousReleaseVersion(entries, current_version)` when available
//   (marking only `current_version` as unread once without flagging older tags), else
//   `current_version`.
[[nodiscard]] QString normalizeInitialLastSeen(const QString& stored_last_seen,
                                               const QString& current_version,
                                               bool existing_profile,
                                               const QList<ReleaseNoteEntry>& entries = {});

// The notes without the "**AnimeHub 0.7.1**: " they open with, for where the version is already
// the heading.
[[nodiscard]] QString withoutVersionLead(const QString& notes);

// The notes without the "**Todos los cambios**: https://…" that ends the message of a tag: the app
// has a link of its own there.
[[nodiscard]] QString withoutChangesLine(const QString& notes);

// Where GitHub shows all that changed from `previous_tag` to `tag`, under the project's `homepage`;
// the version itself when there is none before it.
[[nodiscard]] QUrl changesUrl(const QString& homepage, const QString& previous_tag,
                              const QString& tag);

// Converts release-notes Markdown (`**bold**`, `*italic*`, `` `code` ``, `# ` headings, `- ` /
// nested `  - ` lists, paragraphs) into HTML-escaped rich text safe for Qt Quick `Text.RichText`.
[[nodiscard]] QString formatReleaseNotesRichText(const QString& markdown);

} // namespace animehub::update

#endif // ANIMEHUB_CORE_RELEASE_NOTES_H
