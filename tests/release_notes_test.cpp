#include "update/release_notes.h"
#include "update/update_service.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace animehub::update;

namespace {

void writeFileBytes(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(data), data.size());
    f.close();
}

QByteArray readFileBytes(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return f.readAll();
}

QByteArray makeSampleReleasesJson() {
    const QJsonObject root{
        {QStringLiteral("releases"),
         QJsonArray{
             QJsonObject{
                 {QStringLiteral("version"), QStringLiteral("0.6.1")},
                 {QStringLiteral("tag"), QStringLiteral("v0.6.1")},
                 {QStringLiteral("date"), QStringLiteral("2026-11-28")},
                 {QStringLiteral("notes"),
                  QStringLiteral("**AnimeHub 0.6.1**: mejoras en Horario.\n\n"
                                 "- **Navegación unificada en *Horario***: un clic.")},
             },
             QJsonObject{
                 {QStringLiteral("version"), QStringLiteral("0.7.0")},
                 {QStringLiteral("tag"), QStringLiteral("v0.7.0")},
                 {QStringLiteral("date"), QStringLiteral("2026-12-21")},
                 {QStringLiteral("notes"),
                  QStringLiteral("**AnimeHub 0.7.0**: historial de novedades y proxy.")},
             },
             QJsonObject{
                 {QStringLiteral("version"), QStringLiteral("0.6.0")},
                 {QStringLiteral("tag"), QStringLiteral("v0.6.0")},
                 {QStringLiteral("date"), QStringLiteral("2026-11-28")},
                 {QStringLiteral("notes"), QStringLiteral("Base técnica Qt 6.12.1 LTS.")},
             },
             QJsonObject{
                 {QStringLiteral("version"), QStringLiteral("0.6.2")},
                 {QStringLiteral("tag"), QStringLiteral("v0.6.2")},
                 {QStringLiteral("date"), QStringLiteral("2026-11-29")},
                 {QStringLiteral("notes"), QStringLiteral("Autorreparación de portadas.")},
             },
             QJsonObject{
                 {QStringLiteral("version"), QStringLiteral("0.2.0")},
                 {QStringLiteral("tag"), QStringLiteral("v0.2.0")},
                 {QStringLiteral("date"), QStringLiteral("2026-10-15")},
                 {QStringLiteral("notes"), QStringLiteral("Primera versión publicada.")},
             },
         }},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

} // namespace

class ReleaseNotesTest final : public QObject {
    Q_OBJECT

private slots:
    void parseSortsDescendingBySemVerAndIgnoresMalformedEntries() {
        const QByteArray payload = R"({
            "releases": [
                "not-an-object",
                {"version": "0.6.1", "tag": "v0.6.1", "date": "2026-11-28", "notes": "Patch 1\r\n"},
                {"version": "0.10.0", "tag": "v0.10.0", "date": "2027-01-05", "notes": "  Minor 10  "},
                {"version": "0.0.0", "tag": "v0.0.0", "date": "2026-01-01", "notes": "Zero invalid"},
                {"version": "1.2", "tag": "v1.2", "date": "2026-01-01", "notes": "Two parts invalid"},
                {"version": "01.2.3", "tag": "v01.2.3", "date": "2026-01-01", "notes": "Leading zero"},
                {"version": "0.6.2", "notes": 42},
                {"version": "v0.6.2", "date": "not-a-date", "notes": "First 0.6.2"},
                {"version": "0.6.2", "tag": "v0.6.2", "date": "2026-11-29", "notes": "Duplicate ignored"},
                {"tag": "v1.0.0", "date": "2027-02-01", "notes": "Major 1"},
                {"version": "0.2.0", "tag": "v0.2.0", "date": "2026-10-15", "notes": "First release"}
            ]
        })";

        const QList<ReleaseNoteEntry> entries = parseReleaseNotesJson(payload);
        QCOMPARE(entries.size(), 5);
        // Strictly descending numeric SemVer (0.10.0 > 0.6.2, not lexicographical).
        QCOMPARE(entries[0].version, QStringLiteral("1.0.0"));
        QCOMPARE(entries[0].tag, QStringLiteral("v1.0.0"));
        QCOMPARE(entries[0].date, QStringLiteral("2027-02-01"));

        QCOMPARE(entries[1].version, QStringLiteral("0.10.0"));
        QCOMPARE(entries[1].notes, QStringLiteral("Minor 10"));

        QCOMPARE(entries[2].version, QStringLiteral("0.6.2"));
        QCOMPARE(entries[2].tag, QStringLiteral("v0.6.2"));
        QCOMPARE(entries[2].date, QString()); // Invalid ISO date cleared cleanly
        QCOMPARE(entries[2].notes, QStringLiteral("First 0.6.2"));

        QCOMPARE(entries[3].version, QStringLiteral("0.6.1"));
        QCOMPARE(entries[3].notes, QStringLiteral("Patch 1"));

        QCOMPARE(entries[4].version, QStringLiteral("0.2.0"));

        // Malformed top-level JSON inputs never crash and return empty lists.
        QVERIFY(parseReleaseNotesJson(QByteArray()).isEmpty());
        QVERIFY(parseReleaseNotesJson(QByteArray("{broken json")).isEmpty());
        QVERIFY(parseReleaseNotesJson(QByteArray("[]")).isEmpty());
        QVERIFY(parseReleaseNotesJson(QByteArray(R"({"releases":"oops"})")).isEmpty());
        QVERIFY(parseReleaseNotesJson(QByteArray(R"({"other":[]})")).isEmpty());

        // loadBundledReleaseNotes reads explicit file paths and fails cleanly when missing.
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString json_path = temp.filePath(QStringLiteral("releases.json"));
        writeFileBytes(json_path, makeSampleReleasesJson());
        const QList<ReleaseNoteEntry> loaded = loadBundledReleaseNotes(json_path);
        QCOMPARE(loaded.size(), 5);
        QCOMPARE(loaded.first().version, QStringLiteral("0.7.0"));
        QVERIFY(loadBundledReleaseNotes(temp.filePath(QStringLiteral("missing.json"))).isEmpty());
    }

    void multiVersionSkipCountsOnlyVersionsBetweenLastSeenAndCurrent() {
        QList<ReleaseNoteEntry> entries = parseReleaseNotesJson(makeSampleReleasesJson());
        entries.prepend(ReleaseNoteEntry{
            .version = QStringLiteral("0.8.0"),
            .tag = QStringLiteral("v0.8.0"),
            .date = QStringLiteral("2027-01-10"),
            .notes = QStringLiteral("Future version"),
        });

        // Jumping 0.6.0 -> 0.7.0 flags 0.7.0, 0.6.2, 0.6.1 as unread (= 3);
        // 0.6.0 and older are read, and future 0.8.0 (> current) is NOT unread.
        QVERIFY(!isReleaseUnread(QStringLiteral("0.8.0"), QStringLiteral("0.6.0"),
                                 QStringLiteral("0.7.0")));
        QVERIFY(isReleaseUnread(QStringLiteral("0.7.0"), QStringLiteral("0.6.0"),
                                QStringLiteral("0.7.0")));
        QVERIFY(isReleaseUnread(QStringLiteral("0.6.2"), QStringLiteral("0.6.0"),
                                QStringLiteral("0.7.0")));
        QVERIFY(isReleaseUnread(QStringLiteral("0.6.1"), QStringLiteral("0.6.0"),
                                QStringLiteral("0.7.0")));
        QVERIFY(!isReleaseUnread(QStringLiteral("0.6.0"), QStringLiteral("0.6.0"),
                                 QStringLiteral("0.7.0")));
        QVERIFY(!isReleaseUnread(QStringLiteral("0.2.0"), QStringLiteral("0.6.0"),
                                 QStringLiteral("0.7.0")));
        QCOMPARE(countUnreadReleases(entries, QStringLiteral("0.6.0"), QStringLiteral("0.7.0")), 3);

        // Once caught up to 0.7.0, unread count is 0.
        QCOMPARE(countUnreadReleases(entries, QStringLiteral("0.7.0"), QStringLiteral("0.7.0")), 0);

        // Empty or invalid last_seen never marks releases unread.
        QVERIFY(!isReleaseUnread(QStringLiteral("0.7.0"), QString(), QStringLiteral("0.7.0")));
        QVERIFY(!isReleaseUnread(QStringLiteral("0.7.0"), QStringLiteral("bad"),
                                 QStringLiteral("0.7.0")));
        QCOMPARE(countUnreadReleases(entries, QString(), QStringLiteral("0.7.0")), 0);
        QCOMPARE(countUnreadReleases(entries, QStringLiteral("bad"), QStringLiteral("0.7.0")), 0);
    }

    void freshInstallHasZeroUnreadWhilePreFeatureUpgradeFlagsCurrentOnce() {
        const QList<ReleaseNoteEntry> entries = parseReleaseNotesJson(makeSampleReleasesJson());

        // Pure helper: brand-new install -> initialized to current version -> 0 unread.
        const QString fresh_last_seen =
            normalizeInitialLastSeen(QString(), QStringLiteral("0.7.0"), false, entries);
        QCOMPARE(fresh_last_seen, QStringLiteral("0.7.0"));
        QCOMPARE(countUnreadReleases(entries, fresh_last_seen, QStringLiteral("0.7.0")), 0);

        // Pure helper: upgrade from pre-changelog install -> initialized to previous release
        // (0.6.2) so ONLY 0.7.0 is marked unread once (not older historical tags).
        const QString upgraded_last_seen =
            normalizeInitialLastSeen(QString(), QStringLiteral("0.7.0"), true, entries);
        QCOMPARE(upgraded_last_seen, QStringLiteral("0.6.2"));
        QCOMPARE(countUnreadReleases(entries, upgraded_last_seen, QStringLiteral("0.7.0")), 1);
        QVERIFY(
            isReleaseUnread(QStringLiteral("0.7.0"), upgraded_last_seen, QStringLiteral("0.7.0")));
        QVERIFY(
            !isReleaseUnread(QStringLiteral("0.6.2"), upgraded_last_seen, QStringLiteral("0.7.0")));
        QVERIFY(
            !isReleaseUnread(QStringLiteral("0.6.1"), upgraded_last_seen, QStringLiteral("0.7.0")));

        // Existing valid stored version is always preserved (canonicalized).
        QCOMPARE(normalizeInitialLastSeen(QStringLiteral("v0.6.0"), QStringLiteral("0.7.0"), true,
                                          entries),
                 QStringLiteral("0.6.0"));

        // UpdateService end-to-end: fresh install vs pre-feature upgrade on disk.
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString json_path = temp.filePath(QStringLiteral("releases.json"));
        writeFileBytes(json_path, makeSampleReleasesJson());

        QNetworkAccessManager network;
        {
            InstallContext fresh_ctx;
            fresh_ctx.installDir = temp.filePath(QStringLiteral("fresh-install"));
            fresh_ctx.dataDir = temp.filePath(QStringLiteral("fresh-data"));
            fresh_ctx.currentVersion = SemVer{0, 7, 0};
            fresh_ctx.installMode = InstallMode::WindowsPortable;
            fresh_ctx.existingProfile = false;
            fresh_ctx.releaseNotesResourcePath = json_path;

            UpdateService fresh_svc(network, fresh_ctx);
            QCOMPARE(fresh_svc.lastSeenReleaseVersion(), QStringLiteral("0.7.0"));
            QCOMPARE(countUnreadReleases(entries, fresh_svc.lastSeenReleaseVersion(),
                                         fresh_svc.currentVersion()),
                     0);
        }

        {
            const QString pre_data = temp.filePath(QStringLiteral("pre-feature-data"));
            // Simulate a v0.6.2 profile whose update-state.json predates lastSeenReleaseVersion.
            writeFileBytes(pre_data + QStringLiteral("/update-state.json"),
                           R"({"schemaVersion":1,"installedReleaseSeq":6002,"lastCheckedAtMs":1})");

            InstallContext upg_ctx;
            upg_ctx.installDir = temp.filePath(QStringLiteral("upg-install"));
            upg_ctx.dataDir = pre_data;
            upg_ctx.currentVersion = SemVer{0, 7, 0};
            upg_ctx.installMode = InstallMode::WindowsPortable;
            upg_ctx.releaseNotesResourcePath = json_path;

            UpdateService upg_svc(network, upg_ctx);
            QCOMPARE(upg_svc.lastSeenReleaseVersion(), QStringLiteral("0.6.2"));
            QCOMPARE(countUnreadReleases(entries, upg_svc.lastSeenReleaseVersion(),
                                         upg_svc.currentVersion()),
                     1);
        }
    }

    void updateServicePersistsLastSeenAcrossRestartsAndClearsOnlyOnMarkSeen() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString json_path = temp.filePath(QStringLiteral("releases.json"));
        writeFileBytes(json_path, makeSampleReleasesJson());
        const QList<ReleaseNoteEntry> entries = loadBundledReleaseNotes(json_path);

        const QString install_dir = temp.filePath(QStringLiteral("install"));
        const QString data_dir = temp.filePath(QStringLiteral("data"));
        QNetworkAccessManager network;

        // 1. Clean install at 0.6.0 persists lastSeenReleaseVersion = "0.6.0".
        {
            InstallContext ctx;
            ctx.installDir = install_dir;
            ctx.dataDir = data_dir;
            ctx.currentVersion = SemVer{0, 6, 0};
            ctx.installMode = InstallMode::WindowsPortable;
            ctx.releaseNotesResourcePath = json_path;

            UpdateService svc(network, ctx);
            QCOMPARE(svc.lastSeenReleaseVersion(), QStringLiteral("0.6.0"));
            QCOMPARE(
                countUnreadReleases(entries, svc.lastSeenReleaseVersion(), svc.currentVersion()),
                0);
        }

        // 2. Multi-version upgrade 0.6.0 -> 0.7.0 preserves lastSeen == "0.6.0" even after
        // confirmPostUpdateHealthy() and acknowledgeLastAppliedVersion().
        {
            InstallContext ctx;
            ctx.installDir = install_dir;
            ctx.dataDir = data_dir;
            ctx.currentVersion = SemVer{0, 7, 0};
            ctx.installMode = InstallMode::WindowsPortable;
            ctx.releaseNotesResourcePath = json_path;
            ctx.hooks.signalHealthyEvent = [](const QString&) { return true; };

            UpdateService svc(network, ctx);
            QCOMPARE(svc.lastSeenReleaseVersion(), QStringLiteral("0.6.0"));
            QCOMPARE(
                countUnreadReleases(entries, svc.lastSeenReleaseVersion(), svc.currentVersion()),
                3);

            QVERIFY(svc.confirmPostUpdateHealthy(QStringLiteral("tok")));
            QCOMPARE(svc.lastAppliedVersion(), QStringLiteral("0.7.0"));
            QCOMPARE(svc.lastSeenReleaseVersion(), QStringLiteral("0.6.0"));

            svc.acknowledgeLastAppliedVersion();
            QCOMPARE(svc.lastAppliedVersion(), QString());
            QCOMPARE(svc.lastSeenReleaseVersion(), QStringLiteral("0.6.0"));
        }

        // 3. Restarting without closing the changelog viewer STILL keeps unread = 3;
        // calling markReleaseNotesSeen() clears unread, persists, and emits signal once.
        {
            InstallContext ctx;
            ctx.installDir = install_dir;
            ctx.dataDir = data_dir;
            ctx.currentVersion = SemVer{0, 7, 0};
            ctx.installMode = InstallMode::WindowsPortable;
            ctx.releaseNotesResourcePath = json_path;

            UpdateService svc(network, ctx);
            QCOMPARE(svc.lastSeenReleaseVersion(), QStringLiteral("0.6.0"));
            QCOMPARE(
                countUnreadReleases(entries, svc.lastSeenReleaseVersion(), svc.currentVersion()),
                3);

            QSignalSpy release_spy(&svc, &UpdateService::releaseNotesStateChanged);
            QSignalSpy changed_spy(&svc, &UpdateService::changed);

            svc.markReleaseNotesSeen();
            QCOMPARE(svc.lastSeenReleaseVersion(), QStringLiteral("0.7.0"));
            QCOMPARE(release_spy.size(), 1);
            QCOMPARE(changed_spy.size(), 1);
            QCOMPARE(
                countUnreadReleases(entries, svc.lastSeenReleaseVersion(), svc.currentVersion()),
                0);

            // Idempotent & monotonic: repeating, downgrading, or invalid version are no-ops.
            svc.markReleaseNotesSeen();
            svc.markReleaseNotesSeen(QStringLiteral("0.6.2"));
            svc.markReleaseNotesSeen(QStringLiteral("not-valid"));
            QCOMPARE(svc.lastSeenReleaseVersion(), QStringLiteral("0.7.0"));
            QCOMPARE(release_spy.size(), 1);
            QCOMPARE(changed_spy.size(), 1);

            const QJsonObject persisted =
                QJsonDocument::fromJson(
                    readFileBytes(data_dir + QStringLiteral("/update-state.json")))
                    .object();
            QCOMPARE(persisted.value(QStringLiteral("lastSeenReleaseVersion")).toString(),
                     QStringLiteral("0.7.0"));
        }

        // 4. Subsequent restart stays at 0 unread.
        {
            InstallContext ctx;
            ctx.installDir = install_dir;
            ctx.dataDir = data_dir;
            ctx.currentVersion = SemVer{0, 7, 0};
            ctx.installMode = InstallMode::WindowsPortable;
            ctx.releaseNotesResourcePath = json_path;

            UpdateService svc(network, ctx);
            QCOMPARE(svc.lastSeenReleaseVersion(), QStringLiteral("0.7.0"));
            QCOMPARE(
                countUnreadReleases(entries, svc.lastSeenReleaseVersion(), svc.currentVersion()),
                0);
        }
    }

    void versionLeadGoesWhereTheVersionIsTheHeading() {
        QCOMPARE(withoutVersionLead(QStringLiteral("**AnimeHub 0.7.1**: agrupación.\n\n- Uno")),
                 QStringLiteral("Agrupación.\n\n- Uno"));
        QCOMPARE(withoutVersionLead(QStringLiteral("AnimeHub 0.7.1: *Horario*.")),
                 QStringLiteral("*Horario*."));
        for (const auto& other : {QStringLiteral("mejoras en AnimeHub 0.7.1: nada."),
                                  QStringLiteral("- Uno"), QString()})
            QCOMPARE(withoutVersionLead(other), other);
    }

    // A tag's message ends with the link the app has at the foot of the version.
    void changesLineGoesOnlyFromTheEnd() {
        const QString notes = QStringLiteral("- **Todos los cambios**: en su sitio.\n- Otra.");
        const QString line = QStringLiteral(
            "**Todos los cambios**: https://github.com/duardor968/animehub-desktop/compare/a...b");
        QCOMPARE(withoutChangesLine(notes + QStringLiteral("\n\n") + line + u'\n'), notes);
        QCOMPARE(withoutChangesLine(notes), notes);
        QCOMPARE(withoutChangesLine(line + QStringLiteral("\n\n") + notes),
                 line + QStringLiteral("\n\n") + notes);
        QCOMPARE(withoutChangesLine(QString()), QString());

        const QString home = QStringLiteral("https://github.com/x/y");
        QCOMPARE(changesUrl(home, QStringLiteral("v0.7.0"), QStringLiteral("v0.7.1")).toString(),
                 QStringLiteral("https://github.com/x/y/compare/v0.7.0...v0.7.1"));
        QCOMPARE(changesUrl(home, QString(), QStringLiteral("v0.2.0")).toString(),
                 QStringLiteral("https://github.com/x/y/releases/tag/v0.2.0"));
    }

    void richTextFormatterHandlesRealMarkdownAndEscapesHtml() {
        QCOMPARE(formatReleaseNotesRichText(QStringLiteral("   \r\n\t  ")), QString());

        const QString sample =
            QStringLiteral("**AnimeHub 0.6.1**: mejoras & <seguridad>.\n"
                           "\n"
                           "## Biblioteca\n"
                           "- **Navegación unificada en *Horario***: *Toda la semana* en 1 clic.\n"
                           "- El inicio va por tareas:\n"
                           "  - *Para ver*: listo con `mpv_0.42*win64`.\n"
                           "  - *Para descargar*: 2 * 3 episodios.\n"
                           "\n"
                           "Nota con <script>alert(\"x\")</script>.");

        const QString html = formatReleaseNotesRichText(sample);
        QVERIFY(html.contains(
            QStringLiteral("<b>AnimeHub 0.6.1</b>: mejoras &amp; &lt;seguridad&gt;.")));
        QVERIFY(html.contains(QStringLiteral("<b>Biblioteca</b>")));
        QVERIFY(html.contains(QStringLiteral("<li><b>Navegación unificada en <i>Horario</i></b>: "
                                             "<i>Toda la semana</i> en 1 clic.</li>")));
        QVERIFY(html.contains(QStringLiteral("<li>El inicio va por tareas:<ul")));
        QVERIFY(html.contains(
            QStringLiteral("<li><i>Para ver</i>: listo con <code>mpv_0.42*win64</code>.</li>")));
        QVERIFY(html.contains(QStringLiteral("<li><i>Para descargar</i>: 2 * 3 episodios.</li>")));
        QVERIFY(html.contains(QStringLiteral("</ul></li></ul>")));
        QVERIFY(html.contains(QStringLiteral("&lt;script&gt;alert(&quot;x&quot;)&lt;/script&gt;")));
        QVERIFY(!html.contains(QStringLiteral("<script>")));
    }
};

QTEST_GUILESS_MAIN(ReleaseNotesTest)
#include "release_notes_test.moc"
