#include "platform/installed_apps.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_WIN
#include <QSettings>

#include <windows.h>
#endif

using namespace animehub::platform;

// The players of a made-up computer: on Linux, its folders and an xdg-mime of its own; on Windows,
// a registry that only this process sees.
class InstalledAppsTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> root_;

    // An empty file, executable, and its path.
    QString addFile(const QString& name, const QByteArray& content = {}) const {
        const auto path = root_->filePath(name);
        QFile file(path);
        if (!QDir().mkpath(QFileInfo(path).absolutePath()) || !file.open(QIODevice::WriteOnly)) {
            qFatal("cannot write a file");
        }
        file.write(content);
        file.setPermissions(file.permissions() | QFile::ExeOwner);
        return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    }

#ifdef Q_OS_WIN
    HKEY user_ = nullptr;
    HKEY machine_ = nullptr;

    static void write(const QString& key, const QString& name, const QString& value) {
        QSettings(key, QSettings::NativeFormat).setValue(name, value);
    }
#else
    QByteArray path_;

    void addEntry(const QString& folder, const QString& id, const QString& exec,
                  const QByteArray& more = {}) const {
        addFile(folder + u'/' + id + QStringLiteral(".desktop"),
                "[Desktop Entry]\nType=Application\nName=Player\nExec=" + exec.toUtf8() + '\n' +
                    more + "\n[Desktop Action new-window]\nExec=other --new-window\n");
    }
    // `video/<type>` opens with `entry`.
    void setDefaults(const QByteArray& cases) const {
        addFile(QStringLiteral("bin/xdg-mime"),
                "#!/bin/sh\n[ \"$1 $2\" = 'query default' ] || exit 1\ncase $3 in\n" + cases +
                    "esac\n");
    }
#endif

private slots:
    void init() {
        root_ = std::make_unique<QTemporaryDir>();
#ifdef Q_OS_WIN
        QCOMPARE(RegLoadAppKeyW(root_->filePath(QStringLiteral("user.dat")).toStdWString().c_str(),
                                &user_, KEY_ALL_ACCESS, 0, 0),
                 ERROR_SUCCESS);
        QCOMPARE(
            RegLoadAppKeyW(root_->filePath(QStringLiteral("machine.dat")).toStdWString().c_str(),
                           &machine_, KEY_ALL_ACCESS, 0, 0),
            ERROR_SUCCESS);
        QCOMPARE(RegOverridePredefKey(HKEY_CURRENT_USER, user_), ERROR_SUCCESS);
        QCOMPARE(RegOverridePredefKey(HKEY_LOCAL_MACHINE, machine_), ERROR_SUCCESS);
#else
        path_ = qgetenv("PATH");
        qputenv("PATH", root_->filePath(QStringLiteral("bin")).toUtf8() + ":/usr/bin:/bin");
        qputenv("XDG_DATA_HOME", root_->filePath(QStringLiteral("home")).toUtf8());
        qputenv("XDG_DATA_DIRS", root_->filePath(QStringLiteral("share")).toUtf8() +
                                     ":/usr/share/animehub-test-none");
        setDefaults("");
#endif
    }

    void cleanup() {
#ifdef Q_OS_WIN
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        RegOverridePredefKey(HKEY_LOCAL_MACHINE, nullptr);
        RegCloseKey(user_);
        RegCloseKey(machine_);
#else
        qputenv("PATH", path_);
        qunsetenv("XDG_DATA_HOME");
        qunsetenv("XDG_DATA_DIRS");
#endif
        root_.reset();
    }

    void namesEachPlayerOnce() {
        QStringList keys;
        for (const auto id : {PlayerId::Mpv, PlayerId::PotPlayer, PlayerId::Vlc, PlayerId::MpcHc,
                              PlayerId::MpcBe, PlayerId::Celluloid, PlayerId::Haruna,
                              PlayerId::SmPlayer, PlayerId::Clapper, PlayerId::Showtime}) {
            QVERIFY(!playerName(id).isEmpty());
            const auto key = playerKey(id);
            QCOMPARE(playerFromKey(key), std::optional(id));
            keys.append(key);
        }
        QCOMPARE(keys.removeDuplicates(), 0);
        QVERIFY(!keys.contains(QStringLiteral("system")));
        QVERIFY(!keys.contains(QString()));
        QVERIFY(!playerFromKey(QString()));
        QVERIFY(!playerFromKey(QStringLiteral("system")));
        QVERIFY(!playerFromKey(QStringLiteral("unknown")));
#ifdef Q_OS_WIN
        QCOMPARE(supportedPlayers(), (QList<PlayerId>{PlayerId::PotPlayer, PlayerId::Vlc,
                                                      PlayerId::MpcHc, PlayerId::MpcBe}));
#else
        QCOMPARE(supportedPlayers(),
                 (QList<PlayerId>{PlayerId::Vlc, PlayerId::Celluloid, PlayerId::Haruna,
                                  PlayerId::SmPlayer, PlayerId::Clapper, PlayerId::Showtime}));
#endif
    }

#ifdef Q_OS_WIN
    void findsThePlayersTheirInstallersRecord() {
        const auto user = QStringLiteral("HKEY_CURRENT_USER\\Software\\");
        const auto machine = QStringLiteral("HKEY_LOCAL_MACHINE\\Software\\");
        const auto vlc = addFile(QStringLiteral("VideoLAN/VLC/vlc.exe"));
        const auto potplayer = addFile(QStringLiteral("PotPlayer/PotPlayerMini64.exe"));
        const auto home_cinema = addFile(QStringLiteral("K-Lite/mpc-hc64.exe"));
        const auto black_edition = addFile(QStringLiteral("MPC-BE/mpc-be64.exe"));
        write(machine + QStringLiteral("VideoLAN\\VLC"), QStringLiteral("."),
              QDir::toNativeSeparators(vlc));
        write(user + QStringLiteral("DAUM\\PotPlayer64"), QStringLiteral("ProgramPath"), potplayer);
        write(user + QStringLiteral("MPC-HC\\MPC-HC"), QStringLiteral("ExePath"), home_cinema);
        write(machine + QStringLiteral("Microsoft\\Windows\\CurrentVersion\\App "
                                       "Paths\\mpc-be64.exe"),
              QStringLiteral("."), u'"' + black_edition + u'"');
        const auto of = [](PlayerId id) -> QString {
            for (const auto& player : installedPlayers()) {
                if (player.id == id) {
                    return player.program;
                }
            }
            return {};
        };
        QCOMPARE(of(PlayerId::Vlc), vlc);
        QCOMPARE(of(PlayerId::PotPlayer), potplayer);
        QCOMPARE(of(PlayerId::MpcHc), home_cinema);
        QCOMPARE(of(PlayerId::MpcBe), black_edition);

        // Uninstalled, its entry left behind; and one that points at something else.
        QVERIFY(QFile::remove(home_cinema));
        write(user + QStringLiteral("DAUM\\PotPlayer64"), QStringLiteral("ProgramPath"), vlc);
        QVERIFY(of(PlayerId::MpcHc) != home_cinema);
        QVERIFY(of(PlayerId::PotPlayer) != vlc);
    }

    void identifiesManualExecutables() {
        const auto vlc = addFile(QStringLiteral("portable/vlc.exe"));
        const auto pot = addFile(QStringLiteral("portable/PotPlayerMini64.exe"));
        const auto hc = addFile(QStringLiteral("portable/mpc-hc64.exe"));
        const auto hc_nvo = addFile(QStringLiteral("portable/mpc-hc64_nvo.exe"));
        const auto be = addFile(QStringLiteral("portable/mpc-be64.exe"));
        const auto mpv = addFile(QStringLiteral("portable/mpv.exe"));
        const auto pot_setup = addFile(QStringLiteral("portable/PotPlayerSetup64.exe"));
        const auto vlc_setup = addFile(QStringLiteral("portable/vlc-setup.exe"));
        const auto hc_installer = addFile(QStringLiteral("portable/mpc-hc-installer.exe"));
        const auto hc_versioned = addFile(QStringLiteral("portable/MPC-HC.2.3.6.x64.exe"));
        const auto be_uninst = addFile(QStringLiteral("portable/mpc-be-uninst.exe"));
        const auto unins = addFile(QStringLiteral("portable/unins000.exe"));
        const auto other = addFile(QStringLiteral("portable/notepad.exe"));
        const auto txt = addFile(QStringLiteral("portable/vlc.txt"));
        QVERIFY(QDir().mkpath(root_->filePath(QStringLiteral("portable/dir/vlc.exe"))));

        QCOMPARE(identifyPlayerExecutable(vlc), std::optional(PlayerId::Vlc));
        QCOMPARE(identifyPlayerExecutable(pot), std::optional(PlayerId::PotPlayer));
        QCOMPARE(identifyPlayerExecutable(hc), std::optional(PlayerId::MpcHc));
        QCOMPARE(identifyPlayerExecutable(hc_nvo), std::optional(PlayerId::MpcHc));
        QCOMPARE(identifyPlayerExecutable(be), std::optional(PlayerId::MpcBe));
        QCOMPARE(identifyPlayerExecutable(mpv), std::optional(PlayerId::Mpv));
        QVERIFY(!identifyPlayerExecutable(pot_setup));
        QVERIFY(!identifyPlayerExecutable(vlc_setup));
        QVERIFY(!identifyPlayerExecutable(hc_installer));
        QVERIFY(!identifyPlayerExecutable(hc_versioned));
        QVERIFY(!identifyPlayerExecutable(be_uninst));
        QVERIFY(!identifyPlayerExecutable(unins));
        QVERIFY(!identifyPlayerExecutable(other));
        QVERIFY(!identifyPlayerExecutable(txt));
        QVERIFY(!identifyPlayerExecutable(root_->filePath(QStringLiteral("portable/missing.exe"))));
        QVERIFY(!identifyPlayerExecutable(root_->filePath(QStringLiteral("portable/dir/vlc.exe"))));
        QVERIFY(!identifyPlayerExecutable(QString()));
    }
#else
    void findsThePlayersOfTheirDesktopEntries() {
        const auto vlc = addFile(QStringLiteral("bin/vlc"));
        const auto flatpak = addFile(QStringLiteral("bin/flatpak"));
        const auto smplayer = addFile(QStringLiteral("snap/bin/smplayer"));
        const auto celluloid = addFile(QStringLiteral("bin/celluloid"));
        addEntry(QStringLiteral("share/applications"), QStringLiteral("vlc"),
                 QStringLiteral("vlc --started-from-file %U"));
        addEntry(QStringLiteral("home/flatpak/exports/share/applications"),
                 QStringLiteral("org.kde.haruna"),
                 flatpak + QStringLiteral(" run --branch=stable --command=haruna "
                                          "--file-forwarding org.kde.haruna @@u %U @@"),
                 "X-Flatpak=org.kde.haruna");
        addEntry(QStringLiteral("share/applications"), QStringLiteral("smplayer"),
                 QStringLiteral("env BAMF_DESKTOP_FILE_HINT=/a.desktop \"%1\" %U").arg(smplayer));
        // Removed, its entry left behind.
        addEntry(QStringLiteral("share/applications"), QStringLiteral("org.gnome.Showtime"),
                 root_->filePath(QStringLiteral("gone/showtime")) + QStringLiteral(" %U"));

        QCOMPARE(installedPlayers(),
                 (QList<PlayerApp>{
                     {.id = PlayerId::Vlc, .program = vlc, .flatpakId = {}},
                     // Without a desktop entry.
                     {.id = PlayerId::Celluloid, .program = celluloid, .flatpakId = {}},
                     {.id = PlayerId::Haruna,
                      .program = flatpak,
                      .flatpakId = QStringLiteral("org.kde.haruna")},
                     {.id = PlayerId::SmPlayer, .program = smplayer, .flatpakId = {}},
                 }));
    }

    void findsTheDefaultPlayerOfEachFileType() {
        const auto vlc = addFile(QStringLiteral("bin/vlc"));
        const auto flatpak = addFile(QStringLiteral("bin/flatpak"));
        const auto mpv = addFile(QStringLiteral("bin/mpv"));
        addFile(QStringLiteral("bin/totem"));
        addEntry(QStringLiteral("share/applications"), QStringLiteral("vlc"),
                 QStringLiteral("/usr/bin/other"));
        addEntry(QStringLiteral("home/applications"), QStringLiteral("vlc"), // the user's own
                 QStringLiteral("vlc %U"));
        addEntry(QStringLiteral("home/flatpak/exports/share/applications"),
                 QStringLiteral("io.github.celluloid_player.Celluloid"),
                 flatpak + QStringLiteral(" run io.github.celluloid_player.Celluloid @@u %U @@"),
                 "X-Flatpak=io.github.celluloid_player.Celluloid");
        addEntry(QStringLiteral("share/applications"), QStringLiteral("mpv"),
                 QStringLiteral("mpv --player-operation-mode=pseudo-gui -- %U"));
        addEntry(QStringLiteral("share/applications"), QStringLiteral("org.gnome.Totem"),
                 QStringLiteral("totem %U"));

        setDefaults("video/mp4) echo vlc.desktop;;\n"
                    "video/x-matroska|video/matroska) echo "
                    "io.github.celluloid_player.Celluloid.desktop;;\n"
                    "video/webm) echo mpv.desktop;;\n"
                    "video/vnd.avi|video/x-msvideo) echo org.gnome.Totem.desktop;;\n"
                    "video/quicktime) echo removed.desktop;;\n");
        QCOMPARE(defaultPlayer(QStringLiteral("mp4")),
                 (PlayerApp{.id = PlayerId::Vlc, .program = vlc, .flatpakId = {}}));
        QCOMPARE(defaultPlayer(QStringLiteral("mkv")),
                 (PlayerApp{.id = PlayerId::Celluloid,
                            .program = flatpak,
                            .flatpakId = QStringLiteral("io.github.celluloid_player.Celluloid")}));
        QCOMPARE(defaultPlayer(QStringLiteral("webm")),
                 (PlayerApp{.id = PlayerId::Mpv, .program = mpv, .flatpakId = {}}));
        QVERIFY(!defaultPlayer(QStringLiteral("avi"))); // one it cannot follow
        QVERIFY(!defaultPlayer(QStringLiteral("mov"))); // no longer there

        // No xdg-mime at all.
        QVERIFY(QFile::remove(root_->filePath(QStringLiteral("bin/xdg-mime"))));
        qputenv("PATH", root_->filePath(QStringLiteral("bin")).toUtf8());
        QVERIFY(!defaultPlayer(QStringLiteral("mp4")));
    }

    void identifiesManualExecutables() {
        const auto vlc = addFile(QStringLiteral("opt/vlc"));
        const auto celluloid = addFile(QStringLiteral("opt/celluloid"));
        const auto haruna = addFile(QStringLiteral("opt/Haruna-1.1.0.AppImage"));
        const auto flatpak_export = addFile(QStringLiteral("opt/org.videolan.VLC"));
        const auto other = addFile(QStringLiteral("opt/notepad"));
        const auto non_exec = root_->filePath(QStringLiteral("opt/nonexec/vlc"));
        QVERIFY(QDir().mkpath(QFileInfo(non_exec).absolutePath()));
        {
            QFile file(non_exec);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("#!/bin/sh\n");
            file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        }
        const auto link = root_->filePath(QStringLiteral("opt/custom-player"));
        QVERIFY(QFile::link(vlc, link));

        QCOMPARE(identifyPlayerExecutable(vlc), std::optional(PlayerId::Vlc));
        QCOMPARE(identifyPlayerExecutable(celluloid), std::optional(PlayerId::Celluloid));
        QCOMPARE(identifyPlayerExecutable(haruna), std::optional(PlayerId::Haruna));
        QCOMPARE(identifyPlayerExecutable(flatpak_export), std::optional(PlayerId::Vlc));
        QCOMPARE(identifyPlayerExecutable(link), std::optional(PlayerId::Vlc));
        QVERIFY(!identifyPlayerExecutable(other));
        QVERIFY(!identifyPlayerExecutable(non_exec));
        QVERIFY(!identifyPlayerExecutable(root_->filePath(QStringLiteral("opt/missing/vlc"))));
        QVERIFY(!identifyPlayerExecutable(root_->filePath(QStringLiteral("opt"))));
        QVERIFY(!identifyPlayerExecutable(QString()));
    }
#endif
};

QTEST_GUILESS_MAIN(InstalledAppsTest)
#include "installed_apps_test.moc"
