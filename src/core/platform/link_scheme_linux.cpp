#include "link_scheme.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>
#include <optional>

namespace animehub::platform {
namespace {

// An entry of its own, apart from the one in the desktop's menu.
const auto kEntry = QStringLiteral(ANIMEHUB_APP_ID ".SignIn.desktop");
const auto kGroup = QStringLiteral("[Default Applications]");
const auto kKey = QStringLiteral("x-scheme-handler/animehub=");

// The user's default applications (freedesktop's mime-apps specification), which is what
// `xdg-mime default` writes; it has no way to take one back.
QString defaultsFile() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath(QStringLiteral("mimeapps.list"));
}

// Nothing when it cannot be read, though it is there.
std::optional<QStringList> readLines(const QString& path) {
    QFile file(path);
    if (!file.exists()) {
        return QStringList();
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    auto lines = QString::fromUtf8(file.readAll()).split(u'\n');
    if (lines.constLast().isEmpty()) {
        lines.removeLast();
    }
    return lines;
}

bool writeText(const QString& path, const QString& text) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    const auto bytes = text.toUtf8();
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

// The line of the scheme among the default applications; -1 without one. `group`: its header's.
qsizetype findDefault(const QStringList& lines, qsizetype& group) {
    group = -1;
    bool inside = false;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const auto line = lines.at(i).trimmed();
        if (line.startsWith(u'[')) {
            inside = line == kGroup;
            group = inside && group < 0 ? i : group;
        } else if (inside && line.startsWith(kKey)) {
            return i;
        }
    }
    return -1;
}

// A desktop entry's Exec, as its specification quotes it: only when it has to, since the plainest
// openers of links do not take the quotes off.
QString execOf(const QString& program) {
    static const auto kReserved = QStringLiteral(" \t\n\"'\\><~|&;$*?#()`");
    QString quoted = program;
    if (std::ranges::any_of(program, [](QChar c) { return kReserved.contains(c); })) {
        for (const auto special : {u'\\', u'"', u'`', u'$'}) {
            quoted.replace(special, QStringLiteral("\\") + special);
        }
        quoted = u'"' + quoted + u'"';
    }
    return quoted.replace(u'\\', QStringLiteral("\\\\")).replace(u'%', QStringLiteral("%%")) +
           QStringLiteral(" --sign-in %u");
}

} // namespace

QString linkSchemeLocation() {
    return QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
}

bool claimLinkScheme(const QString& program, const QString& location) {
    auto lines = readLines(defaultsFile());
    if (!lines) {
        return false;
    }
    qsizetype group = -1;
    const auto line = findDefault(*lines, group);
    if (line >= 0 && lines->at(line).trimmed() != kKey + kEntry) {
        return false; // another application's
    }
    if (!writeText(QDir(location).filePath(kEntry),
                   QStringLiteral("[Desktop Entry]\n"
                                  "Type=Application\n"
                                  "Name=AnimeHub\n"
                                  "Exec=%1\n"
                                  "Icon=" ANIMEHUB_APP_ID "\n"
                                  "Terminal=false\n"
                                  "NoDisplay=true\n"
                                  "MimeType=x-scheme-handler/animehub;\n")
                       .arg(execOf(program)))) {
        return false;
    }
    if (line < 0) {
        if (group < 0) {
            group = lines->size();
            lines->append(kGroup);
        }
        lines->insert(group + 1, kKey + kEntry);
        if (!writeText(defaultsFile(), lines->join(u'\n') + u'\n')) {
            QFile::remove(QDir(location).filePath(kEntry));
            return false;
        }
    }
    return true;
}

void releaseLinkScheme(const QString& program, const QString& location) {
    const auto entry = QDir(location).filePath(kEntry);
    const auto claimed = readLines(entry);
    if (!claimed || !claimed->contains(QStringLiteral("Exec=") + execOf(program))) {
        return;
    }
    if (auto lines = readLines(defaultsFile())) {
        qsizetype group = -1;
        if (const auto line = findDefault(*lines, group);
            line >= 0 && lines->at(line).trimmed() == kKey + kEntry) {
            lines->removeAt(line);
            // Without anything else in it, the group was added here, and maybe the file.
            if (group + 1 == lines->size() || lines->at(group + 1).startsWith(u'[')) {
                lines->removeAt(group);
            }
            if (lines->isEmpty()) {
                QFile::remove(defaultsFile());
            } else {
                writeText(defaultsFile(), lines->join(u'\n') + u'\n');
            }
        }
    }
    QFile::remove(entry);
}

} // namespace animehub::platform
