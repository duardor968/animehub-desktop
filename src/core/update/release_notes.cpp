#include "release_notes.h"

#include <QDate>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace animehub::update {
namespace {

constexpr QLatin1StringView kQmlModuleFallbackReleaseNotesPath{":/qt/qml/AnimeHub/releases.json"};

QString normalizeLineEndings(QString text) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return text;
}

std::optional<SemVer> parseValidSemVer(const QString& text) {
    const auto parsed = SemVer::parse(text);
    if (!parsed || !parsed->isValid()) {
        return std::nullopt;
    }
    return parsed;
}

bool isValidIsoDate(const QString& text) {
    if (text.size() != 10 || text[4] != QLatin1Char('-') || text[7] != QLatin1Char('-')) {
        return false;
    }
    return QDate::fromString(text, Qt::ISODate).isValid();
}

QString escapeHtml(QStringView text) {
    QString out;
    out.reserve(text.size() + 16);
    for (const QChar ch : text) {
        switch (ch.unicode()) {
        case '&':
            out.append(QLatin1StringView("&amp;"));
            break;
        case '<':
            out.append(QLatin1StringView("&lt;"));
            break;
        case '>':
            out.append(QLatin1StringView("&gt;"));
            break;
        case '"':
            out.append(QLatin1StringView("&quot;"));
            break;
        default:
            out.append(ch);
            break;
        }
    }
    return out;
}

bool hasClosingBold(QStringView text, qsizetype start) {
    for (qsizetype i = start; i + 1 < text.size(); ++i) {
        if (text[i] == QLatin1Char('*') && text[i + 1] == QLatin1Char('*') && i > start &&
            !text[i - 1].isSpace()) {
            return true;
        }
    }
    return false;
}

bool hasClosingItalic(QStringView text, qsizetype start) {
    for (qsizetype i = start; i < text.size(); ++i) {
        if (text[i] == QLatin1Char('*') && i > start && !text[i - 1].isSpace()) {
            return true;
        }
    }
    return false;
}

QString formatEmphasisSegment(QStringView text) {
    QString out;
    out.reserve(text.size() + 16);
    bool in_bold = false;
    bool in_italic = false;

    for (qsizetype i = 0; i < text.size();) {
        if (text[i] == QLatin1Char('*')) {
            // When inside italic (including bold+italic like **... *Horario***), close italic
            // before bold so the remaining `**` cleanly closes the outer bold span.
            if (in_italic && i > 0 && !text[i - 1].isSpace()) {
                out.append(QLatin1StringView("</i>"));
                in_italic = false;
                ++i;
                continue;
            }
            if (in_bold && i + 1 < text.size() && text[i + 1] == QLatin1Char('*') && i > 0 &&
                !text[i - 1].isSpace()) {
                out.append(QLatin1StringView("</b>"));
                in_bold = false;
                i += 2;
                continue;
            }
            if (!in_bold && i + 1 < text.size() && text[i + 1] == QLatin1Char('*') &&
                i + 2 < text.size() && !text[i + 2].isSpace() && hasClosingBold(text, i + 2)) {
                out.append(QLatin1StringView("<b>"));
                in_bold = true;
                i += 2;
                continue;
            }
            if (!in_italic && i + 1 < text.size() && !text[i + 1].isSpace() &&
                hasClosingItalic(text, i + 1)) {
                out.append(QLatin1StringView("<i>"));
                in_italic = true;
                ++i;
                continue;
            }
        }
        out.append(escapeHtml(text.sliced(i, 1)));
        ++i;
    }

    if (in_italic) {
        out.append(QLatin1StringView("</i>"));
    }
    if (in_bold) {
        out.append(QLatin1StringView("</b>"));
    }
    return out;
}

QString formatInlineMarkdown(QStringView line) {
    QString out;
    out.reserve(line.size() + 16);
    qsizetype cursor = 0;
    while (cursor < line.size()) {
        const qsizetype tick = line.indexOf(QLatin1Char('`'), cursor);
        if (tick < 0) {
            out.append(formatEmphasisSegment(line.sliced(cursor)));
            break;
        }
        const qsizetype close_tick = line.indexOf(QLatin1Char('`'), tick + 1);
        if (close_tick < 0) {
            out.append(formatEmphasisSegment(line.sliced(cursor)));
            break;
        }
        if (tick > cursor) {
            out.append(formatEmphasisSegment(line.sliced(cursor, tick - cursor)));
        }
        out.append(QLatin1StringView("<code>"));
        out.append(escapeHtml(line.sliced(tick + 1, close_tick - tick - 1)));
        out.append(QLatin1StringView("</code>"));
        cursor = close_tick + 1;
    }
    return out;
}

struct ParsedBullet {
    int level = 0;
    QStringView content;
};

std::optional<ParsedBullet> parseBulletLine(QStringView line) {
    qsizetype indent = 0;
    while (indent < line.size() &&
           (line[indent] == QLatin1Char(' ') || line[indent] == QLatin1Char('\t'))) {
        ++indent;
    }
    if (indent + 1 >= line.size()) {
        return std::nullopt;
    }
    const QChar marker = line[indent];
    const bool is_bullet =
        marker == QLatin1Char('-') || marker == QLatin1Char('*') || marker == QChar(0x2022);
    if (!is_bullet || line[indent + 1] != QLatin1Char(' ')) {
        return std::nullopt;
    }
    const int level = indent >= 2 ? 1 : 0;
    return ParsedBullet{.level = level, .content = line.sliced(indent + 2).trimmed()};
}

std::optional<QStringView> parseHeadingLine(QStringView trimmed) {
    qsizetype hashes = 0;
    while (hashes < trimmed.size() && hashes < 6 && trimmed[hashes] == QLatin1Char('#')) {
        ++hashes;
    }
    if (hashes == 0 || hashes >= trimmed.size() || trimmed[hashes] != QLatin1Char(' ')) {
        return std::nullopt;
    }
    const QStringView text = trimmed.sliced(hashes + 1).trimmed();
    if (text.isEmpty()) {
        return std::nullopt;
    }
    return text;
}

} // namespace

QList<ReleaseNoteEntry> parseReleaseNotesJson(const QByteArray& json) {
    if (json.trimmed().isEmpty()) {
        return {};
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return {};
    }
    const QJsonValue releases_val = doc.object().value(QStringLiteral("releases"));
    if (!releases_val.isArray()) {
        return {};
    }

    struct RankedEntry {
        SemVer semver;
        ReleaseNoteEntry entry;
    };

    QList<RankedEntry> ranked;
    QSet<QString> seen_versions;

    for (const QJsonValue& item : releases_val.toArray()) {
        if (!item.isObject()) {
            continue;
        }
        const QJsonObject obj = item.toObject();
        const QJsonValue notes_val = obj.value(QStringLiteral("notes"));
        if (!notes_val.isString()) {
            continue;
        }

        const QString raw_version = obj.value(QStringLiteral("version")).toString().trimmed();
        const QString raw_tag = obj.value(QStringLiteral("tag")).toString().trimmed();
        const QString version_source = !raw_version.isEmpty() ? raw_version : raw_tag;
        const auto parsed = parseValidSemVer(version_source);
        if (!parsed) {
            continue;
        }

        const QString canonical = parsed->toString();
        if (seen_versions.contains(canonical)) {
            continue;
        }
        seen_versions.insert(canonical);

        const QString raw_date = obj.value(QStringLiteral("date")).toString().trimmed();
        ReleaseNoteEntry entry;
        entry.version = canonical;
        entry.tag = raw_tag.isEmpty() ? (QLatin1Char('v') + canonical) : raw_tag;
        entry.date = isValidIsoDate(raw_date) ? raw_date : QString();
        entry.notes = normalizeLineEndings(notes_val.toString()).trimmed();

        ranked.append(RankedEntry{.semver = *parsed, .entry = std::move(entry)});
    }

    std::sort(ranked.begin(), ranked.end(),
              [](const RankedEntry& a, const RankedEntry& b) { return a.semver > b.semver; });

    QList<ReleaseNoteEntry> out;
    out.reserve(ranked.size());
    for (auto& item : ranked) {
        out.append(std::move(item.entry));
    }
    return out;
}

QList<ReleaseNoteEntry> loadBundledReleaseNotes(const QString& resource_path) {
    QString effective_path =
        resource_path.isEmpty() ? QString(kDefaultReleaseNotesResourcePath) : resource_path;
    if (effective_path == kDefaultReleaseNotesResourcePath && !QFile::exists(effective_path) &&
        QFile::exists(QString(kQmlModuleFallbackReleaseNotesPath))) {
        effective_path = QString(kQmlModuleFallbackReleaseNotesPath);
    }
    QFile file(effective_path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return parseReleaseNotesJson(file.readAll());
}

bool isReleaseUnread(const QString& version, const QString& last_seen_version,
                     const QString& current_version) {
    const auto ver = parseValidSemVer(version);
    const auto last_seen = parseValidSemVer(last_seen_version);
    const auto current = parseValidSemVer(current_version);
    if (!ver || !last_seen || !current) {
        return false;
    }
    return *last_seen < *ver && *ver <= *current;
}

int countUnreadReleases(const QList<ReleaseNoteEntry>& entries, const QString& last_seen_version,
                        const QString& current_version) {
    const auto last_seen = parseValidSemVer(last_seen_version);
    const auto current = parseValidSemVer(current_version);
    if (!last_seen || !current || *last_seen >= *current) {
        return 0;
    }
    int count = 0;
    for (const ReleaseNoteEntry& entry : entries) {
        const auto ver = parseValidSemVer(entry.version);
        if (ver && *last_seen < *ver && *ver <= *current) {
            ++count;
        }
    }
    return count;
}

QString previousReleaseVersion(const QList<ReleaseNoteEntry>& entries,
                               const QString& current_version) {
    const auto current = parseValidSemVer(current_version);
    if (!current) {
        return {};
    }
    std::optional<SemVer> best;
    for (const ReleaseNoteEntry& entry : entries) {
        const auto ver = parseValidSemVer(entry.version);
        if (ver && *ver < *current && (!best || *ver > *best)) {
            best = *ver;
        }
    }
    return best ? best->toString() : QString();
}

QString normalizeInitialLastSeen(const QString& stored_last_seen, const QString& current_version,
                                 bool existing_profile, const QList<ReleaseNoteEntry>& entries) {
    if (const auto stored = parseValidSemVer(stored_last_seen); stored) {
        return stored->toString();
    }
    const auto current = parseValidSemVer(current_version);
    if (!current) {
        return {};
    }
    if (!existing_profile) {
        return current->toString();
    }
    const QString prev = previousReleaseVersion(entries, current->toString());
    return prev.isEmpty() ? current->toString() : prev;
}

QString withoutVersionLead(const QString& notes) {
    static const QRegularExpression kLead(
        QStringLiteral(R"(^\s*\*{0,2}AnimeHub v?\d+\.\d+\.\d+\*{0,2}:\s*)"));
    QString text = notes;
    text.remove(kLead);
    if (text.size() != notes.size() && !text.isEmpty())
        text[0] = text[0].toUpper();
    return text;
}

QString withoutChangesLine(const QString& notes) {
    static const QRegularExpression kLine(
        QStringLiteral(R"(\n*^\*\*Todos los cambios\*\*:[^\n]*\s*\z)"),
        QRegularExpression::MultilineOption);
    QString text = notes;
    return text.remove(kLine);
}

QUrl changesUrl(const QString& homepage, const QString& previous_tag, const QString& tag) {
    return QUrl(homepage + (previous_tag.isEmpty() ? QStringLiteral("/releases/tag/") + tag
                                                   : QStringLiteral("/compare/") + previous_tag +
                                                         QStringLiteral("...") + tag));
}

QString formatReleaseNotesRichText(const QString& markdown) {
    const QString normalized = normalizeLineEndings(markdown).trimmed();
    if (normalized.isEmpty()) {
        return {};
    }

    const QStringList lines = normalized.split(QLatin1Char('\n'));
    QString html;
    html.reserve(normalized.size() + 128);

    bool has_block = false;
    bool in_list = false;
    bool in_nested_list = false;
    bool open_outer_li = false;
    QStringList paragraph_lines;

    auto flushParagraph = [&] {
        if (paragraph_lines.isEmpty()) {
            return;
        }
        const QString joined = paragraph_lines.join(QLatin1Char(' '));
        html.append(has_block ? QLatin1StringView("<p style=\"margin-top:6px;margin-bottom:0;\">")
                              : QLatin1StringView("<p style=\"margin-top:0;margin-bottom:0;\">"));
        html.append(formatInlineMarkdown(joined));
        html.append(QLatin1StringView("</p>"));
        paragraph_lines.clear();
        has_block = true;
    };

    auto closeLists = [&] {
        if (in_nested_list) {
            html.append(QLatin1StringView("</ul>"));
            in_nested_list = false;
        }
        if (open_outer_li) {
            html.append(QLatin1StringView("</li>"));
            open_outer_li = false;
        }
        if (in_list) {
            html.append(QLatin1StringView("</ul>"));
            in_list = false;
        }
    };

    for (const QString& raw_line : lines) {
        const QStringView trimmed = QStringView(raw_line).trimmed();
        if (trimmed.isEmpty()) {
            flushParagraph();
            closeLists();
            continue;
        }

        if (const auto heading = parseHeadingLine(trimmed); heading) {
            flushParagraph();
            closeLists();
            html.append(has_block
                            ? QLatin1StringView("<p style=\"margin-top:14px;margin-bottom:0;\"><b>")
                            : QLatin1StringView("<p style=\"margin-top:0;margin-bottom:0;\"><b>"));
            html.append(formatInlineMarkdown(*heading));
            html.append(QLatin1StringView("</b></p>"));
            has_block = true;
            continue;
        }

        if (const auto bullet = parseBulletLine(raw_line); bullet) {
            flushParagraph();
            // Qt insets each list 40 px and has no way to say less but a margin that gives it back.
            if (!in_list) {
                html.append(
                    has_block
                        ? QLatin1StringView(
                              "<ul style=\"margin-left:-20px;margin-top:4px;margin-bottom:0;\">")
                        : QLatin1StringView(
                              "<ul style=\"margin-left:-20px;margin-top:0;margin-bottom:0;\">"));
                in_list = true;
                has_block = true;
            }
            if (bullet->level > 0 && open_outer_li) {
                if (!in_nested_list) {
                    html.append(QLatin1StringView(
                        "<ul style=\"margin-left:-20px;margin-top:2px;margin-bottom:2px;\">"));
                    in_nested_list = true;
                }
                html.append(QLatin1StringView("<li>"));
                html.append(formatInlineMarkdown(bullet->content));
                html.append(QLatin1StringView("</li>"));
            } else {
                if (in_nested_list) {
                    html.append(QLatin1StringView("</ul>"));
                    in_nested_list = false;
                }
                if (open_outer_li) {
                    html.append(QLatin1StringView("</li>"));
                }
                html.append(QLatin1StringView("<li>"));
                html.append(formatInlineMarkdown(bullet->content));
                open_outer_li = true;
            }
            continue;
        }

        closeLists();
        paragraph_lines.append(trimmed.toString());
    }

    flushParagraph();
    closeLists();
    return html;
}

} // namespace animehub::update
