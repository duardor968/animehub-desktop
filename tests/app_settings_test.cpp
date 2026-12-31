#include "app/app_settings.h"
#include "backup/settings_copy.h"
#include "platform/autostart.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

using namespace animehub;
using app::AppSettings;
using downloads::DownloadEngine;
using platform::PlayerApp;
using platform::PlayerId;
using playback::PlayerKind;

namespace {

// Every change signal of AppSettings, counted by name.
class SettingsSignals {
public:
    explicit SettingsSignals(const AppSettings& settings,
                             std::initializer_list<const char*> skip = {}) {
        const auto& meta = AppSettings::staticMetaObject;
        for (int index = meta.methodOffset(); index < meta.methodCount(); ++index) {
            const auto method = meta.method(index);
            if (method.methodType() != QMetaMethod::Signal ||
                std::ranges::any_of(skip,
                                    [&](const char* name) { return method.name() == name; })) {
                continue;
            }
            spies_.emplace_back(method.name(), std::make_unique<QSignalSpy>(&settings, method));
        }
    }
    [[nodiscard]] qsizetype size() const {
        qsizetype total = 0;
        for (const auto& [name, spy] : spies_) {
            total += spy->size();
        }
        return total;
    }
    [[nodiscard]] qsizetype count(const char* name) const {
        for (const auto& [signal, spy] : spies_) {
            if (signal == name) {
                return spy->size();
            }
        }
        return -1;
    }

private:
    std::vector<std::pair<QByteArray, std::unique_ptr<QSignalSpy>>> spies_;
};

} // namespace

class AppSettingsTest final : public QObject {
    Q_OBJECT

private slots:
    void nativeSpeedLimitSurvivesDisablingAndRestart() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        // A speed limit says so alone.
        SettingsSignals changed_spy(settings, {"speedLimitChanged"});
        QSignalSpy limit_spy(&settings, &AppSettings::speedLimitChanged);

        QVERIFY(!settings.nativeLimitEnabled());
        QCOMPARE(settings.nativeLimitKBps(), 2000);
        QCOMPARE(settings.speedLimitText(), QStringLiteral("2 MB/s"));

        settings.setNativeLimitKBps(750);
        settings.setNativeLimitEnabled(true);
        QCOMPARE(limit_spy.size(), 2);
        QCOMPARE(changed_spy.size(), 0);

        const AppSettings enabled(path, root.path());
        QCOMPARE(enabled.nativeLimitKBps(), 750);
        QVERIFY(enabled.nativeLimitEnabled());

        settings.setNativeLimitEnabled(false);
        QCOMPARE(limit_spy.size(), 3);
        QCOMPARE(changed_spy.size(), 0);
        const AppSettings disabled(path, root.path());
        QCOMPARE(disabled.nativeLimitKBps(), 750);
        QVERIFY(!disabled.nativeLimitEnabled());

        // Redundant write emits no signal.
        settings.setNativeLimitEnabled(false);
        QCOMPARE(limit_spy.size(), 3);

        // Formatting and clamping.
        settings.setNativeLimitKBps(500);
        QCOMPARE(settings.speedLimitText(), QStringLiteral("500 KB/s"));
        settings.setNativeLimitKBps(2000);
        QCOMPARE(settings.speedLimitText(), QStringLiteral("2 MB/s"));
        settings.setNativeLimitKBps(2500);
        QCOMPARE(settings.speedLimitText(), QStringLiteral("2,5 MB/s"));
        settings.setNativeLimitKBps(0);
        QCOMPARE(settings.nativeLimitKBps(), 1);
        QCOMPARE(settings.speedLimitText(), QStringLiteral("1 KB/s"));
        settings.setNativeLimitKBps(2'000'000);
        QCOMPARE(settings.nativeLimitKBps(), 1'000'000);
        QCOMPARE(settings.speedLimitText(), QStringLiteral("1000 MB/s"));
        QCOMPARE(changed_spy.size(), 0);
    }

    // Whoever had the notices off, or on, with the version of a single switch goes on so; each kind
    // starts on, is kept and says so alone.
    void noticesGoOnAsTheyWereAndEachKindHasItsSwitch() {
        for (const bool before : {false, true}) {
            QTemporaryDir root;
            QVERIFY(root.isValid());
            const auto path = root.filePath(QStringLiteral("settings.ini"));
            {
                QSettings saved(path, QSettings::IniFormat);
                saved.setValue(QStringLiteral("notifications/enabled"), before);
            }
            AppSettings settings(path, root.path());
            QCOMPARE(settings.notifications(), before);
            QVERIFY(settings.notifyEpisodes());
            QVERIFY(settings.notifyDownloads());

            SettingsSignals others(settings, {"notificationKindsChanged"});
            QSignalSpy kinds(&settings, &AppSettings::notificationKindsChanged);
            settings.setNotifyEpisodes(false);
            settings.setNotifyEpisodes(false);
            QCOMPARE(kinds.size(), 1);
            QVERIFY(!settings.notifyEpisodes());
            QVERIFY(settings.notifyDownloads());
            settings.setNotifyEpisodes(true);
            settings.setNotifyDownloads(false);
            QCOMPARE(kinds.size(), 3);
            QCOMPARE(others.size(), 0);
            const AppSettings again(path, root.path());
            QVERIFY(again.notifyEpisodes());
            QVERIFY(!again.notifyDownloads());
            QCOMPARE(again.notifications(), before);
        }
    }

    // settings.ini as the version with "Enviar a JDownloader" left it: what it chose for the
    // servers AnimeHub does not download now downloads them, followed, the same way.
    void earlierSendingBecomesTheJDownloaderForTheOtherServers_data() {
        QTest::addColumn<QByteArray>("saved");
        QTest::addColumn<int>("mode");
        QTest::addColumn<int>("engine");
        QTest::newRow("click-n-load")
            << QByteArray("mode=local\n") << int(AppSettings::JDownloader::Local)
            << int(DownloadEngine::JDownloaderLocal);
        QTest::newRow("myjdownloader")
            << QByteArray("mode=remote\n") << int(AppSettings::JDownloader::Remote)
            << int(DownloadEngine::JDownloaderCloud);
        QTest::newRow("not-sending")
            << QByteArray("mode=off\n") << int(AppSettings::JDownloader::Off)
            << int(DownloadEngine::Native);
        QTest::newRow("never-chosen")
            << QByteArray() << int(AppSettings::JDownloader::Off) << int(DownloadEngine::Native);
    }
    void earlierSendingBecomesTheJDownloaderForTheOtherServers() {
        QFETCH(QByteArray, saved);
        QFETCH(int, mode);
        QFETCH(int, engine);
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[downloads]\njdownloader=false\n\n[jdownloader]\n" + saved + "device=dev1\n");
        file.close();

        const AppSettings settings(path, root.filePath(QStringLiteral("Anime")));
        QCOMPARE(int(settings.jdownloader()), mode);
        const auto downloads = settings.downloads();
        QCOMPARE(downloads.engine, DownloadEngine::Native); // AnimeHub still downloads MEGA
        QCOMPARE(int(downloads.otherServers), engine);
        // The connection is the engine's: the same local API and MyJDownloader device.
        QCOMPARE(downloads.jdEndpoint, QUrl(QStringLiteral("http://127.0.0.1:3128")));
        QCOMPARE(downloads.jdDeviceId, QStringLiteral("dev1"));
        // Every server but 1Fichier, which is off until the user turns it on; MP4Upload only
        // through JDownloader.
        auto providers = QList<api::Provider>{api::Provider::Mega, api::Provider::Pixeldrain,
                                              api::Provider::TransferIt};
        if (engine != int(DownloadEngine::Native))
            providers.append(api::Provider::Mp4Upload);
        QCOMPARE(downloads.providers, providers);
    }

    // "Descargar con JDownloader" as earlier versions saved it, with its own connection: the
    // same JDownloader, reached the same way, downloads AnimeHub's servers too.
    void anEarlierJDownloaderEngineKeepsItsConnection_data() {
        QTest::addColumn<QByteArray>("saved");
        QTest::addColumn<int>("mode");
        QTest::addColumn<int>("engine");
        QTest::newRow("this pc") << QByteArray("cloudEngine=false\nmode=off\n")
                                 << int(AppSettings::JDownloader::Local)
                                 << int(DownloadEngine::JDownloaderLocal);
        QTest::newRow("myjdownloader")
            << QByteArray("cloudEngine=true\n") << int(AppSettings::JDownloader::Remote)
            << int(DownloadEngine::JDownloaderCloud);
    }
    void anEarlierJDownloaderEngineKeepsItsConnection() {
        QFETCH(QByteArray, saved);
        QFETCH(int, mode);
        QFETCH(int, engine);
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[downloads]\njdownloader=true\n\n[jdownloader]\n" + saved);
        file.close();

        AppSettings settings(path, root.filePath(QStringLiteral("Anime")));
        QCOMPARE(int(settings.jdownloader()), mode);
        QVERIFY(settings.preferredJDownloader());
        QCOMPARE(int(settings.downloads().engine), engine);
        QCOMPARE(int(settings.downloads().otherServers), engine);
        // AnimeHub downloads again; JDownloader keeps the other servers, reached the same way.
        settings.setPreferredJDownloader(false);
        QCOMPARE(int(settings.jdownloader()), mode);
        QCOMPARE(settings.downloads().engine, DownloadEngine::Native);
        QCOMPARE(int(settings.downloads().otherServers), engine);
        // Not used, it is no one's engine.
        settings.setJdownloader(AppSettings::JDownloader::Off);
        settings.setPreferredJDownloader(true);
        QVERIFY(!settings.preferredJDownloader());
        QCOMPARE(settings.downloads().otherServers, DownloadEngine::Native);
    }

    // What each provider switch shows with 0, 1 or many servers on, with and without JDownloader.
    void providerSwitchesSayWhatCanBeUsed() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        AppSettings settings(root.filePath(QStringLiteral("settings.ini")),
                             root.filePath(QStringLiteral("Anime")));
        const auto state = [&settings] {
            QStringList states;
            for (const auto& entry : settings.providerSwitches()) {
                const auto map = entry.toMap();
                states.append(
                    map.value(QStringLiteral("name")).toString() +
                    (map.value(QStringLiteral("checked")).toBool() ? QStringLiteral(":on")
                                                                   : QStringLiteral(":off")) +
                    (map.value(QStringLiteral("enabled")).toBool() ? QString()
                                                                   : QStringLiteral("!")) +
                    map.value(QStringLiteral("reason")).toString());
            }
            return states.join(QLatin1Char(' '));
        };
        const auto withoutJd = QStringLiteral(" MP4Upload:off!Necesita JDownloader"
                                              " 1Fichier:off!Necesita JDownloader");
        // Without JDownloader, MP4Upload is not on although the user never turned it off.
        QCOMPARE(state(), QStringLiteral("MEGA:on Pixeldrain:on transfer.it:on") + withoutJd);
        // The last one on stays on, and says why.
        settings.setProviderEnabled(QStringLiteral("PIXELDRAIN"), false);
        settings.setProviderEnabled(QStringLiteral("TRANSFERIT"), false);
        const auto onlyMega =
            QStringLiteral("MEGA:on!Al menos un servidor Pixeldrain:off transfer.it:off");
        QCOMPARE(state(), onlyMega + withoutJd);
        QCOMPARE(settings.nativeDownloadDirectory(),
                 QDir::toNativeSeparators(settings.downloadDirectory()));
        settings.setProviderEnabled(QStringLiteral("MEGA"), false);
        QCOMPARE(settings.providers(), QList<api::Provider>{api::Provider::Mega});
        // With JDownloader, MP4Upload comes back as it was left, and MEGA may go off.
        settings.setJdownloader(AppSettings::JDownloader::Local);
        QCOMPARE(state(), QStringLiteral(
                              "MEGA:on Pixeldrain:off transfer.it:off MP4Upload:on 1Fichier:off"));
        settings.setProviderEnabled(QStringLiteral("MEGA"), false);
        QCOMPARE(settings.providers(), QList<api::Provider>{api::Provider::Mp4Upload});
        // Without JDownloader again nothing would download: the preferred native comes back.
        settings.setJdownloader(AppSettings::JDownloader::Off);
        QCOMPARE(settings.providers(), QList<api::Provider>{api::Provider::Mega});
        QCOMPARE(state(), onlyMega + withoutJd);
    }

    // The servers the user turns off are never asked for; the last one on stays on.
    void turnedOffServersAreLeftOutAndOneStays() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        AppSettings settings(root.filePath(QStringLiteral("settings.ini")),
                             root.filePath(QStringLiteral("Anime")));
        QCOMPARE(settings.disabledProviders(), QStringList{QStringLiteral("ONE_FICHIER")});
        settings.setDisabledProviders({QStringLiteral("MEGA"), QStringLiteral("TRANSFERIT"),
                                       QStringLiteral("MP4UPLOAD"), QStringLiteral("ONE_FICHIER")});
        QCOMPARE(settings.providers(), QList<api::Provider>{api::Provider::Pixeldrain});
        settings.setDisabledProviders({QStringLiteral("MEGA"), QStringLiteral("PIXELDRAIN"),
                                       QStringLiteral("TRANSFERIT"), QStringLiteral("MP4UPLOAD"),
                                       QStringLiteral("ONE_FICHIER")});
        QCOMPARE(settings.providers(), QList<api::Provider>{api::Provider::Pixeldrain});
    }

    void uiPreferencesPersistAndSanitizeInvalidValues() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        SettingsSignals changed_spy(settings);

        // Defaults.
        QCOMPARE(settings.downloadEpisodesStyle(), QStringLiteral("cards"));
        QCOMPARE(settings.scheduleViewMode(), QStringLiteral("day"));
        QVERIFY(!settings.scheduleFollowingOnly());

        // Persist non-default values.
        settings.setDownloadEpisodesStyle(QStringLiteral("compact"));
        settings.setScheduleViewMode(QStringLiteral("week"));
        settings.setScheduleFollowingOnly(true);
        QCOMPARE(changed_spy.size(), 3);
        QCOMPARE(changed_spy.count("downloadEpisodesStyleChanged"), 1);
        QCOMPARE(changed_spy.count("scheduleViewModeChanged"), 1);
        QCOMPARE(changed_spy.count("scheduleFollowingOnlyChanged"), 1);

        // Redundant writes emit no signal.
        settings.setDownloadEpisodesStyle(QStringLiteral("compact"));
        settings.setScheduleViewMode(QStringLiteral("week"));
        settings.setScheduleFollowingOnly(true);
        QCOMPARE(changed_spy.size(), 3);

        const AppSettings reloaded(path, root.path());
        QCOMPARE(reloaded.downloadEpisodesStyle(), QStringLiteral("compact"));
        QCOMPARE(reloaded.scheduleViewMode(), QStringLiteral("week"));
        QVERIFY(reloaded.scheduleFollowingOnly());

        // Invalid values fall back to defaults and persist sanitized values.
        settings.setDownloadEpisodesStyle(QStringLiteral("grid"));
        settings.setScheduleViewMode(QStringLiteral("month"));
        settings.setScheduleFollowingOnly(false);
        QCOMPARE(settings.downloadEpisodesStyle(), QStringLiteral("cards"));
        QCOMPARE(settings.scheduleViewMode(), QStringLiteral("day"));
        QVERIFY(!settings.scheduleFollowingOnly());

        const AppSettings sanitized(path, root.path());
        QCOMPARE(sanitized.downloadEpisodesStyle(), QStringLiteral("cards"));
        QCOMPARE(sanitized.scheduleViewMode(), QStringLiteral("day"));
        QVERIFY(!sanitized.scheduleFollowingOnly());

        // Corrupt values already in settings.ini also fall back safely on read.
        const auto corrupt_path = root.filePath(QStringLiteral("corrupt.ini"));
        QFile file(corrupt_path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[ui]\ndownloadEpisodesStyle=invalid\nscheduleViewMode=year\n"
                   "scheduleFollowingOnly=true\n");
        file.close();

        const AppSettings corrupt(corrupt_path, root.path());
        QCOMPARE(corrupt.downloadEpisodesStyle(), QStringLiteral("cards"));
        QCOMPARE(corrupt.scheduleViewMode(), QStringLiteral("day"));
        QVERIFY(corrupt.scheduleFollowingOnly());
    }

    void updateModePersistsSanitizesAndRespectsIsolation() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        SettingsSignals changed_spy(settings);

        // Default is Auto.
        QCOMPARE(settings.updateMode(), AppSettings::UpdateMode::Auto);

        // Persist NotifyOnly and Manual.
        settings.setUpdateMode(AppSettings::UpdateMode::NotifyOnly);
        QCOMPARE(settings.updateMode(), AppSettings::UpdateMode::NotifyOnly);
        QCOMPARE(changed_spy.size(), 1);
        QCOMPARE(changed_spy.count("updateModeChanged"), 1);
        // Redundant write emits no signal.
        settings.setUpdateMode(AppSettings::UpdateMode::NotifyOnly);
        QCOMPARE(changed_spy.size(), 1);

        {
            const AppSettings reloaded(path, root.path());
            QCOMPARE(reloaded.updateMode(), AppSettings::UpdateMode::NotifyOnly);
        }

        settings.setUpdateMode(AppSettings::UpdateMode::Manual);
        QCOMPARE(settings.updateMode(), AppSettings::UpdateMode::Manual);
        QCOMPARE(changed_spy.size(), 2);

        {
            const AppSettings reloaded(path, root.path());
            QCOMPARE(reloaded.updateMode(), AppSettings::UpdateMode::Manual);
        }

        // Isolated profile always reports Auto and ignores writes.
        settings.setIsolated(true);
        QCOMPARE(settings.updateMode(), AppSettings::UpdateMode::Auto);
        settings.setUpdateMode(AppSettings::UpdateMode::NotifyOnly);
        QCOMPARE(settings.updateMode(), AppSettings::UpdateMode::Auto);
        QCOMPARE(changed_spy.size(), 2);
        settings.setIsolated(false);
        QCOMPARE(settings.updateMode(), AppSettings::UpdateMode::Manual);

        // Corrupt INI value sanitizes to Auto.
        const auto corrupt_path = root.filePath(QStringLiteral("corrupt-updates.ini"));
        QFile file(corrupt_path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[updates]\nmode=nightly-invalid\n");
        file.close();

        const AppSettings corrupt(corrupt_path, root.path());
        QCOMPARE(corrupt.updateMode(), AppSettings::UpdateMode::Auto);
    }

    void theThemeIsDarkUntilChosenAndKept() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        SettingsSignals changed_spy(settings);
        QCOMPARE(settings.theme(), AppSettings::Theme::Dark);
        settings.setTheme(AppSettings::Theme::Light);
        settings.setTheme(AppSettings::Theme::Light); // redundant: says nothing
        QCOMPARE(changed_spy.count("themeChanged"), 1);
        QCOMPARE(AppSettings(path, root.path()).theme(), AppSettings::Theme::Light);
        settings.setTheme(AppSettings::Theme::System);
        QCOMPARE(AppSettings(path, root.path()).theme(), AppSettings::Theme::System);

        // What it does not know, an older or an edited file, is the default.
        const auto edited = root.filePath(QStringLiteral("edited.ini"));
        QFile file(edited);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[ui]\ntheme=sepia\n");
        file.close();
        QCOMPARE(AppSettings(edited, root.path()).theme(), AppSettings::Theme::Dark);
    }

    void jd2QueueConcurrencyAndAutoOpenReleaseNotesPersist() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        SettingsSignals changed_spy(settings);

        // Backwards-compatible defaults.
        QVERIFY(!settings.autoOpenReleaseNotes());
        QVERIFY(settings.queueRunning());
        QVERIFY(settings.enqueueStartsQueue());
        QCOMPARE(settings.maxConcurrent(), 2);
        QVERIFY(settings.downloads().enqueueStartsQueue);
        QCOMPARE(settings.downloads().maxConcurrent, 2);

        // Concurrency clamps cleanly to 1..6.
        settings.setMaxConcurrent(6);
        QCOMPARE(settings.maxConcurrent(), 6);
        settings.setMaxConcurrent(99);
        QCOMPARE(settings.maxConcurrent(), 6);
        settings.setMaxConcurrent(0);
        QCOMPARE(settings.maxConcurrent(), 1);
        settings.setMaxConcurrent(5);
        QCOMPARE(settings.maxConcurrent(), 5);
        QCOMPARE(changed_spy.size(), 3);
        QCOMPARE(changed_spy.count("maxConcurrentChanged"), 3);
        settings.setMaxConcurrent(5);
        QCOMPARE(changed_spy.size(), 3);

        settings.setAutoOpenReleaseNotes(true);
        settings.setQueueRunning(false);
        settings.setEnqueueStartsQueue(false);
        QCOMPARE(changed_spy.size(), 6);
        QCOMPARE(changed_spy.count("autoOpenReleaseNotesChanged"), 1);
        QCOMPARE(changed_spy.count("queueRunningChanged"), 1);
        QCOMPARE(changed_spy.count("enqueueStartsQueueChanged"), 1);

        // Redundant writes emit no signal.
        settings.setAutoOpenReleaseNotes(true);
        settings.setQueueRunning(false);
        settings.setEnqueueStartsQueue(false);
        QCOMPARE(changed_spy.size(), 6);

        const AppSettings reloaded(path, root.path());
        QVERIFY(reloaded.autoOpenReleaseNotes());
        QVERIFY(!reloaded.queueRunning());
        QVERIFY(!reloaded.enqueueStartsQueue());
        QCOMPARE(reloaded.maxConcurrent(), 5);
        QVERIFY(!reloaded.downloads().enqueueStartsQueue);
        QCOMPARE(reloaded.downloads().maxConcurrent, 5);
    }

    // «Encolar e iniciar», as 0.7.1 and the test package left it, is «Al añadir descargas».
    void whatAddingDoesComesFromOlderVersions() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[downloads]\nenqueueStartsQueue=false\nqueueRunning=false\n");
        file.close();
        AppSettings settings(path, root.path());
        QVERIFY(!settings.downloads().enqueueStartsQueue);
        QVERIFY(!settings.queueRunning()); // it paused the queue; paused it stays
        QVERIFY(!settings.downloads().heldStart.isValid());

        // And so is what their copies bring.
        for (const bool starts : {true, false}) {
            const auto restored = root.filePath(QStringLiteral("restored.ini"));
            QVERIFY(backup::writeSettings(
                restored, {{QStringLiteral("downloads/enqueueStartsQueue"),
                            starts ? QStringLiteral("true") : QStringLiteral("false")}}));
            QCOMPARE(AppSettings(restored, root.path()).enqueueStartsQueue(), starts);
        }
    }

    // The hour of what is left for later: kept, one signal for each change, and none left at last.
    void theHourOfWhatIsLeftForLaterPersists() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        const auto at = QDateTime(QDate(2026, 12, 28), QTime(23, 0));
        {
            AppSettings settings(path, root.path());
            SettingsSignals changed_spy(settings);
            QVERIFY(!settings.laterStart().isValid());
            settings.setLaterStart({});
            QCOMPARE(changed_spy.size(), 0);
            settings.setLaterStart(at);
            settings.setLaterStart(at);
            QCOMPARE(changed_spy.size(), 1);
            QCOMPARE(changed_spy.count("laterStartChanged"), 1);
        }
        AppSettings settings(path, root.path());
        QCOMPARE(settings.laterStart(), at);
        QCOMPARE(settings.downloads().heldStart, at);
        settings.setLaterStart({});
        QVERIFY(!settings.laterStart().isValid());
        QVERIFY(!settings.downloads().heldStart.isValid());
    }

    void downloadSchedulePersistsHelpersAndSanitizes() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        SettingsSignals changed_spy(settings);

        // Defaults.
        QCOMPARE(settings.scheduleMode(), 0);
        QCOMPARE(settings.scheduleStartMinute(), 23 * 60);
        QCOMPARE(settings.scheduleEndMinute(), 7 * 60);
        QCOMPARE(settings.scheduleDaysMask(), 0x7F);
        QCOMPARE(settings.scheduleStartAtMs(), qint64{0});
        QCOMPARE(settings.downloadSchedule().mode, downloads::ScheduleMode::Always);
        QCOMPARE(settings.downloads().schedule, settings.downloadSchedule());

        // Window mode + clamping + persistence.
        settings.setScheduleStartMinute(22 * 60 + 30);
        settings.setScheduleEndMinute(6 * 60 + 15);
        settings.setScheduleDaysMask(0x1F);
        settings.setScheduleMode(1);
        QCOMPARE(changed_spy.size(), 4);
        QCOMPARE(changed_spy.count("scheduleChanged"), 4);

        const auto window_sched = settings.downloadSchedule();
        QCOMPARE(window_sched.mode, downloads::ScheduleMode::Window);
        QCOMPARE(window_sched.startMinute, 22 * 60 + 30);
        QCOMPARE(window_sched.endMinute, 6 * 60 + 15);
        QCOMPARE(window_sched.daysMask, quint8{0x1F});
        QCOMPARE(settings.downloads().schedule, window_sched);

        {
            const AppSettings reloaded(path, root.path());
            QCOMPARE(reloaded.downloadSchedule(), window_sched);
        }

        // The last active day stays.
        settings.setScheduleDaysMask(0x01);
        QCOMPARE(settings.scheduleDaysMask(), 0x01);
        settings.setScheduleDaysMask(0);
        QCOMPARE(settings.scheduleDaysMask(), 0x01);

        // The single start is the moment it is given, to the millisecond, told once.
        const qint64 before_ms = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
        const int signals_before_start = changed_spy.size();
        settings.setScheduleStartAt(before_ms + 90LL * 60 * 1000 + 45'678);
        QCOMPARE(changed_spy.size(), signals_before_start + 1);
        QCOMPARE(settings.scheduleStartAtMs(), before_ms + 90LL * 60 * 1000 + 45'678);
        QCOMPARE(settings.scheduleMode(), 2);
        QVERIFY(settings.scheduleStartAtMs() >= before_ms + 89LL * 60 * 1000);
        QCOMPARE(settings.downloadSchedule().mode, downloads::ScheduleMode::StartAt);
        QVERIFY(settings.downloadSchedule().startAtUtc.isValid());

        // clearOneShotSchedule resets StartAt back to Always cleanly.
        const int signals_before_clear = changed_spy.size();
        settings.clearOneShotSchedule();
        QCOMPARE(settings.scheduleMode(), 0);
        QCOMPARE(settings.scheduleStartAtMs(), qint64{0});
        QCOMPARE(settings.downloadSchedule().mode, downloads::ScheduleMode::Always);
        QCOMPARE(changed_spy.size(), signals_before_clear + 1);
        settings.clearOneShotSchedule();
        QCOMPARE(changed_spy.size(), signals_before_clear + 1);

        // Corrupt INI values sanitize cleanly.
        const auto corrupt_path = root.filePath(QStringLiteral("corrupt-schedule.ini"));
        QFile file(corrupt_path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[downloads]\nconcurrent=99\nscheduleMode=42\nscheduleStartMinute=-5\n"
                   "scheduleEndMinute=9999\nscheduleDaysMask=0\nscheduleStartAtMs=-100\n");
        file.close();

        const AppSettings corrupt(corrupt_path, root.path());
        QCOMPARE(corrupt.maxConcurrent(), 6);
        QCOMPARE(corrupt.scheduleMode(), 0);
        QCOMPARE(corrupt.scheduleStartMinute(), 0);
        QCOMPARE(corrupt.scheduleEndMinute(), 24 * 60 - 1);
        QCOMPARE(corrupt.scheduleDaysMask(), 0x7F);
        QCOMPARE(corrupt.scheduleStartAtMs(), qint64{0});
    }

    void relationSwitchesPersistIndependently() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        SettingsSignals changed_spy(settings);

        QVERIFY(!settings.includeSpinOffs());
        QVERIFY(!settings.includeAlternatives());

        settings.setIncludeSpinOffs(true);
        QCOMPARE(changed_spy.size(), 1);
        QCOMPARE(changed_spy.count("relationPolicyChanged"), 1);
        QVERIFY(settings.includeSpinOffs());
        QVERIFY(!settings.includeAlternatives());

        // Redundant write emits nothing.
        settings.setIncludeSpinOffs(true);
        QCOMPARE(changed_spy.size(), 1);

        settings.setIncludeAlternatives(true);
        QCOMPARE(changed_spy.size(), 2);
        QVERIFY(settings.includeSpinOffs());
        QVERIFY(settings.includeAlternatives());

        const AppSettings reloaded(path, root.path());
        QVERIFY(reloaded.includeSpinOffs());
        QVERIFY(reloaded.includeAlternatives());

        settings.setIncludeSpinOffs(false);
        QCOMPARE(changed_spy.size(), 3);
        const AppSettings after_disable(path, root.path());
        QVERIFY(!after_disable.includeSpinOffs());
        QVERIFY(after_disable.includeAlternatives());
    }

    // AnimeHub's mpv profile unless the user keeps their own setup (Linux).
    void userMpvConfigPersists() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        SettingsSignals changed_spy(settings);
        QVERIFY(!settings.userMpvConfig());

        settings.setUserMpvConfig(true);
        settings.setUserMpvConfig(true);
        QCOMPARE(changed_spy.size(), 1);
        QCOMPARE(changed_spy.count("userMpvConfigChanged"), 1);
        QVERIFY(AppSettings(path, root.path()).userMpvConfig());

        settings.setUserMpvConfig(false);
        QCOMPARE(changed_spy.size(), 2);
        QVERIFY(!AppSettings(path, root.path()).userMpvConfig());
    }

    void anime4kPersists() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        SettingsSignals changed_spy(settings);
        QCOMPARE(settings.anime4k(), QStringLiteral("off"));

        for (const auto& preset : {QStringLiteral("fast"), QStringLiteral("quality")}) {
            settings.setAnime4k(preset);
            settings.setAnime4k(preset);
            QCOMPARE(AppSettings(path, root.path()).anime4k(), preset);
        }
        settings.setAnime4k(QStringLiteral("ultra"));
        QCOMPARE(settings.anime4k(), QStringLiteral("quality"));
        QCOMPARE(changed_spy.size(), 2);
        QCOMPARE(changed_spy.count("anime4kChanged"), 2);

        settings.setAnime4k(QStringLiteral("off"));
        QCOMPARE(AppSettings(path, root.path()).anime4k(), QStringLiteral("off"));

        // What a later version left there.
        settings.setAnime4k(QStringLiteral("fast"));
        QSettings(path, QSettings::IniFormat)
            .setValue(QStringLiteral("playback/imageEnhancement"), QStringLiteral("ultra"));
        QCOMPARE(AppSettings(path, root.path()).anime4k(), QStringLiteral("off"));
    }

    // Each setting names itself; a change made of several writes is one sync and one signal each.
    void changesAreAnnouncedByWhatChanged() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        AppSettings settings(path, root.path());
        {
            SettingsSignals spy(settings);
            settings.setDubbed(true);
            QCOMPARE(spy.size(), 1);
            QCOMPARE(spy.count("dubbedChanged"), 1);
        }
        {
            SettingsSignals spy(settings);
            settings.setJdownloader(AppSettings::JDownloader::Local);
            QCOMPARE(spy.count("jdownloaderChanged"), 1);
            QCOMPARE(spy.count("providersChanged"), 1); // MP4Upload and 1Fichier can be used
            QCOMPARE(spy.size(), 2);
            settings.setPreferredJDownloader(true);
            QCOMPARE(spy.count("jdownloaderChanged"), 2);
            QCOMPARE(spy.size(), 3);
        }
        {
            SettingsSignals spy(settings);
            settings.setJdownloaderDevice(QStringLiteral("device-1"));
            QCOMPARE(spy.size(), 1);
            QCOMPARE(spy.count("jdownloaderDeviceChanged"), 1);
        }
        {
            SettingsSignals spy(settings);
            settings.setScheduleWindow(60, 120, 0x03);
            QCOMPARE(spy.size(), 1);
            QCOMPARE(spy.count("scheduleChanged"), 1);
        }
        // A batch is on disk when its signals arrive.
        QObject receiver;
        bool stored = false;
        QObject::connect(&settings, &AppSettings::jdownloaderChanged, &receiver, [&] {
            stored = QSettings(path, QSettings::IniFormat).value("jdownloader/mode").toString() ==
                     u"off";
        });
        settings.setJdownloader(AppSettings::JDownloader::Off);
        QVERIFY(stored);
    }

    // The players found on this computer, between mpv and the system's, followed by undetected
    // platform-supported players under a non-selectable header.
    void offersThePlayersFound() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        QList<PlayerApp> installed;
        AppSettings settings(path, root.path());
        settings.setPlayerSource({.installed = [&installed] { return installed; },
                                  .byDefault = [] { return std::optional<PlayerApp>(); }});
        const auto offered = [&settings] {
            QStringList keys;
            QStringList names;
            for (const auto& option : settings.playerOptions()) {
                keys.append(option.toMap().value(QStringLiteral("key")).toString());
                names.append(option.toMap().value(QStringLiteral("name")).toString());
            }
            return std::pair(keys, names);
        };
        const auto optionOf = [&settings](const QString& key) -> QVariantMap {
            for (const auto& option : settings.playerOptions()) {
                const auto map = option.toMap();
                if (!map.value(QStringLiteral("header")).toBool() &&
                    map.value(QStringLiteral("key")).toString() == key) {
                    return map;
                }
            }
            return {};
        };
        const auto follows =
            QStringLiteral("Guarda el minuto y sigue con los siguientes episodios");
        const auto opens = QStringLiteral("Abrir un episodio lo marca como visto");
        const auto undetected_detail = QStringLiteral("No detectado · indicar ejecutable");
#ifdef Q_OS_WIN
        const auto bundled = QStringLiteral("Incluido (mpv)");
#else
        const auto bundled = QStringLiteral("mpv");
#endif
        QStringList expected_keys{QStringLiteral("mpv"), QStringLiteral("system"), QString()};
        QStringList expected_names{bundled, QStringLiteral("Aplicación predeterminada"),
                                   QStringLiteral("Compatibles (no detectados)")};
        for (const auto id : platform::supportedPlayers()) {
            expected_keys.append(platform::playerKey(id));
            expected_names.append(platform::playerName(id));
        }
        QCOMPARE(offered().first, expected_keys);
        QCOMPARE(offered().second, expected_names);
        QVERIFY(settings.playerOptions().at(2).toMap().value(QStringLiteral("header")).toBool());
        QCOMPARE(optionOf(QStringLiteral("mpv")).value(QStringLiteral("detail")).toString(),
                 follows);
        QCOMPARE(optionOf(QStringLiteral("system")).value(QStringLiteral("detail")).toString(),
                 opens);
        QCOMPARE(optionOf(QStringLiteral("vlc")).value(QStringLiteral("detail")).toString(),
                 undetected_detail);
        QCOMPARE(optionOf(QStringLiteral("vlc")).value(QStringLiteral("rowDetail")).toString(),
                 follows);
        QCOMPARE(optionOf(QStringLiteral("vlc")).value(QStringLiteral("ready")).toBool(), false);

        // Header key and unknown keys are rejected; undetected supported players are selectable
        // and stay selected instead of snapping back to "system".
        settings.setPlayer(QString());
        QCOMPARE(settings.player(), QStringLiteral("mpv"));
        settings.setPlayer(QStringLiteral("unknown-player"));
        QCOMPARE(settings.player(), QStringLiteral("mpv"));
        settings.setPlayer(QStringLiteral("vlc"));
        QCOMPARE(settings.player(), QStringLiteral("vlc"));
        const auto missing_choice = settings.playerChoice();
        QCOMPARE(missing_choice.kind, PlayerKind::App);
        QVERIFY(missing_choice.app.has_value());
        QCOMPARE(missing_choice.app->id, PlayerId::Vlc);
        QVERIFY(missing_choice.app->program.isEmpty());

        // Installed since: ready players move ahead of "system", only the missing ones remain
        // under the undetected header.
        installed = {{.id = PlayerId::PotPlayer, .program = QStringLiteral("p.exe")},
                     {.id = PlayerId::Vlc, .program = QStringLiteral("v.exe")},
                     {.id = PlayerId::Showtime, .program = QStringLiteral("s")}};
        QSignalSpy players(&settings, &AppSettings::playersChanged);
        settings.refreshPlayers();
        QCOMPARE(players.size(), 1);
        const auto keys_after = offered().first;
        const auto sys_index = keys_after.indexOf(QStringLiteral("system"));
        QVERIFY(sys_index > 0);
        QVERIFY(keys_after.indexOf(QStringLiteral("potplayer")) > 0 &&
                keys_after.indexOf(QStringLiteral("potplayer")) < sys_index);
        QVERIFY(keys_after.indexOf(QStringLiteral("vlc")) > 0 &&
                keys_after.indexOf(QStringLiteral("vlc")) < sys_index);
        QVERIFY(keys_after.indexOf(QStringLiteral("showtime")) > 0 &&
                keys_after.indexOf(QStringLiteral("showtime")) < sys_index);
        QCOMPARE(optionOf(QStringLiteral("showtime")).value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Guarda el minuto, con un solo episodio cada vez"));
        QCOMPARE(optionOf(QStringLiteral("vlc")).value(QStringLiteral("ready")).toBool(), true);
        const auto choice = settings.playerChoice();
        QCOMPARE(choice.kind, PlayerKind::App);
        QVERIFY(choice.app && *choice.app == installed.at(1));

        // Uninstalled: selection stays "vlc" with an empty program so playback fails cleanly,
        // and once installed again it resolves back to the detected player.
        const auto all_installed = std::exchange(installed, {});
        const auto gone_choice = settings.playerChoice();
        QCOMPARE(settings.player(), QStringLiteral("vlc"));
        QCOMPARE(gone_choice.kind, PlayerKind::App);
        QVERIFY(gone_choice.app && gone_choice.app->id == PlayerId::Vlc &&
                gone_choice.app->program.isEmpty());
        installed = all_installed;
        const auto back_choice = settings.playerChoice();
        QCOMPARE(back_choice.kind, PlayerKind::App);
        QVERIFY(back_choice.app && *back_choice.app == installed.at(1));

        // When every platform-supported player is ready, the undetected header disappears.
        QList<PlayerApp> every_supported;
        for (const auto id : platform::supportedPlayers()) {
            every_supported.append({.id = id, .program = QStringLiteral("ok")});
        }
        installed = every_supported;
        settings.refreshPlayers();
        QVERIFY(std::ranges::none_of(settings.playerOptions(), [](const QVariant& option) {
            return option.toMap().value(QStringLiteral("header")).toBool();
        }));
        installed = all_installed;
        settings.refreshPlayers();

        // What 0.7.1 stored keeps its meaning.
        QSettings(path, QSettings::IniFormat)
            .setValue(QStringLiteral("playback/player"), QStringLiteral("potplayer"));
        AppSettings updated(path, root.path());
        updated.setPlayerSource({.installed = [&installed] { return installed; },
                                 .byDefault = [] { return std::optional<PlayerApp>(); }});
        QCOMPARE(updated.player(), QStringLiteral("potplayer"));
        QCOMPARE(updated.playerChoice().app->id, PlayerId::PotPlayer);

        // A player from the other OS not present on this machine still falls back to "system".
        const auto other_os_key =
#ifdef Q_OS_WIN
            QStringLiteral("celluloid");
#else
            QStringLiteral("potplayer");
#endif
        QSettings(path, QSettings::IniFormat)
            .setValue(QStringLiteral("playback/player"), other_os_key);
        AppSettings migrated(path, root.path());
        migrated.setPlayerSource({.installed = [] { return QList<PlayerApp>{}; },
                                  .byDefault = [] { return std::optional<PlayerApp>(); }});
        QCOMPARE(migrated.player(), QStringLiteral("system"));
    }

    // Manual executable linking: validation, persistence, missing file recovery, reset, and
    // injectable picker.
    void configuresManualPlayerExecutables() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto make_exec = [&root](const QString& rel, bool executable = true) {
            const auto file_path = root.filePath(rel);
            QFile file(file_path);
            if (!QDir().mkpath(QFileInfo(file_path).absolutePath()) ||
                !file.open(QIODevice::WriteOnly)) {
                qFatal("cannot create test executable");
            }
            file.write("#!/bin/sh\n");
            file.setPermissions(executable
                                    ? (QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)
                                    : (QFile::ReadOwner | QFile::WriteOwner));
            return QDir::cleanPath(QFileInfo(file_path).absoluteFilePath());
        };
#ifdef Q_OS_WIN
        const auto vlc_exe = make_exec(QStringLiteral("portable/vlc/vlc.exe"));
        const auto other_player_exe = make_exec(QStringLiteral("portable/mpc/mpc-hc64.exe"));
        const auto other_player_name = QStringLiteral("MPC-HC");
        const auto unknown_exe = make_exec(QStringLiteral("portable/notepad.exe"));
        const auto auto_vlc_exe = make_exec(QStringLiteral("auto/vlc.exe"));
#else
        const auto vlc_exe = make_exec(QStringLiteral("portable/vlc/vlc"));
        const auto other_player_exe = make_exec(QStringLiteral("portable/haruna/haruna"));
        const auto other_player_name = QStringLiteral("Haruna");
        const auto unknown_exe = make_exec(QStringLiteral("portable/notepad"));
        const auto non_exec_vlc = make_exec(QStringLiteral("portable/noexec/vlc"), false);
        const auto auto_vlc_exe = make_exec(QStringLiteral("auto/vlc"));
#endif
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        QList<PlayerApp> installed;
        QString next_pick;
        platform::PlayerId last_pick_id = PlayerId::Mpv;
        int pick_calls = 0;
        AppSettings settings(path, root.path());
        settings.setPlayerSource({.installed = [&installed] { return installed; },
                                  .byDefault = [] { return std::optional<PlayerApp>(); },
                                  .pickExecutable =
                                      [&](PlayerId id, const QString&) {
                                          ++pick_calls;
                                          last_pick_id = id;
                                          return next_pick;
                                      }});

        // Not shown for mpv or system.
        QVERIFY(settings.playerExecutable().isEmpty());
        settings.setPlayer(QStringLiteral("system"));
        QVERIFY(settings.playerExecutable().isEmpty());

        // Undetected external player shows missing warning once.
        settings.setPlayer(QStringLiteral("vlc"));
        auto exec = settings.playerExecutable();
        QCOMPARE(exec.value(QStringLiteral("key")).toString(), QStringLiteral("vlc"));
        QCOMPARE(exec.value(QStringLiteral("state")).toString(), QStringLiteral("missing"));
        QCOMPARE(exec.value(QStringLiteral("warning")).toBool(), true);
        QCOMPARE(exec.value(QStringLiteral("hasCustomPath")).toBool(), false);
        QCOMPARE(exec.value(QStringLiteral("detail")).toString(),
                 QStringLiteral("No detectado · elige su ejecutable para usarlo"));
        QCOMPARE(exec.value(QStringLiteral("error")).toString(), QString());

        // Non-existent file rejected.
        QVERIFY(!settings.setPlayerExecutable(QStringLiteral("vlc"),
                                              root.filePath(QStringLiteral("missing/vlc.exe"))));
        QCOMPARE(settings.playerExecutable().value(QStringLiteral("error")).toString(),
                 QStringLiteral("No se encuentra el archivo elegido."));
        QVERIFY(settings.playerPath(QStringLiteral("vlc")).isEmpty());

#ifndef Q_OS_WIN
        // Non-executable file rejected on Linux.
        QVERIFY(!settings.setPlayerExecutable(QStringLiteral("vlc"), non_exec_vlc));
        QCOMPARE(settings.playerExecutable().value(QStringLiteral("error")).toString(),
                 QStringLiteral("El archivo elegido no tiene permisos de ejecución."));
#endif

        // Wrong player executable rejected with exact player mismatch message.
        QVERIFY(!settings.setPlayerExecutable(QStringLiteral("vlc"), other_player_exe));
        QCOMPARE(
            settings.playerExecutable().value(QStringLiteral("error")).toString(),
            QStringLiteral("Ese ejecutable corresponde a %1, no a VLC.").arg(other_player_name));
        QVERIFY(settings.playerPath(QStringLiteral("vlc")).isEmpty());
        QVERIFY(settings.playerPath(QStringLiteral("mpc-hc")).isEmpty());
        QVERIFY(settings.playerPath(QStringLiteral("haruna")).isEmpty());

        // Unrecognized file rejected.
        QVERIFY(!settings.setPlayerExecutable(QStringLiteral("vlc"), unknown_exe));
        QCOMPARE(settings.playerExecutable().value(QStringLiteral("error")).toString(),
                 QStringLiteral("Ese archivo no corresponde a VLC."));

        // Injectable picker: cancel changes nothing.
        next_pick.clear();
        QVERIFY(!settings.choosePlayerExecutable(QStringLiteral("vlc")));
        QCOMPARE(pick_calls, 1);
        QCOMPARE(last_pick_id, PlayerId::Vlc);

        // Injectable picker: valid executable accepted, persisted, clears error, and moves VLC
        // into ready options.
        next_pick = vlc_exe;
        QSignalSpy players_spy(&settings, &AppSettings::playersChanged);
        QVERIFY(settings.choosePlayerExecutable(QStringLiteral("vlc")));
        QCOMPARE(pick_calls, 2);
        QCOMPARE(players_spy.size(), 1);
        exec = settings.playerExecutable();
        QCOMPARE(exec.value(QStringLiteral("state")).toString(), QStringLiteral("manual"));
        QCOMPARE(exec.value(QStringLiteral("warning")).toBool(), false);
        QCOMPARE(exec.value(QStringLiteral("hasCustomPath")).toBool(), true);
        QCOMPARE(exec.value(QStringLiteral("error")).toString(), QString());
        QCOMPARE(exec.value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Ruta manual · %1").arg(QDir::toNativeSeparators(vlc_exe)));
        const auto manual_choice = settings.playerChoice();
        QCOMPARE(manual_choice.kind, PlayerKind::App);
        QVERIFY(manual_choice.app && manual_choice.app->id == PlayerId::Vlc &&
                manual_choice.app->program == vlc_exe);
        QCOMPARE(QSettings(path, QSettings::IniFormat)
                     .value(QStringLiteral("playback/playerPaths/vlc"))
                     .toString(),
                 vlc_exe);

        // A later invalid pick reports an error without overwriting the valid saved path.
        QVERIFY(!settings.setPlayerExecutable(QStringLiteral("vlc"), unknown_exe));
        QCOMPARE(settings.playerPath(QStringLiteral("vlc")), vlc_exe);
        QCOMPARE(settings.playerChoice().app->program, vlc_exe);
        QCOMPARE(settings.playerExecutable().value(QStringLiteral("error")).toString(),
                 QStringLiteral("Ese archivo no corresponde a VLC."));

        // Reopening settings preserves the manual selection and path.
        AppSettings reopened(path, root.path());
        reopened.setPlayerSource({.installed = [] { return QList<PlayerApp>{}; },
                                  .byDefault = [] { return std::optional<PlayerApp>(); }});
        QCOMPARE(reopened.player(), QStringLiteral("vlc"));
        QCOMPARE(reopened.playerChoice().app->program, vlc_exe);

        // Missing saved file (e.g. USB unplugged): reports manual-missing and fails closed even
        // when auto-detected VLC is present.
        installed = {{.id = PlayerId::Vlc, .program = auto_vlc_exe}};
        QVERIFY(QFile::remove(vlc_exe));
        settings.refreshPlayers();
        exec = settings.playerExecutable();
        QCOMPARE(exec.value(QStringLiteral("state")).toString(), QStringLiteral("manual-missing"));
        QCOMPARE(exec.value(QStringLiteral("warning")).toBool(), true);
        QCOMPARE(exec.value(QStringLiteral("hasCustomPath")).toBool(), true);
        QCOMPARE(exec.value(QStringLiteral("detail")).toString(),
                 QStringLiteral("No se encuentra el ejecutable guardado · %1")
                     .arg(QDir::toNativeSeparators(vlc_exe)));
        QVERIFY(settings.playerChoice().app->program.isEmpty());

        // Reset clears manual path and restores auto-detection when installed.
        settings.resetPlayerExecutable(QStringLiteral("vlc"));
        QVERIFY(settings.playerPath(QStringLiteral("vlc")).isEmpty());
        QVERIFY(!QSettings(path, QSettings::IniFormat)
                     .contains(QStringLiteral("playback/playerPaths/vlc")));
        exec = settings.playerExecutable();
        QCOMPARE(exec.value(QStringLiteral("state")).toString(), QStringLiteral("auto"));
        QCOMPARE(exec.value(QStringLiteral("warning")).toBool(), false);
        QCOMPARE(exec.value(QStringLiteral("hasCustomPath")).toBool(), false);
        QCOMPARE(exec.value(QStringLiteral("detail")).toString(),
                 QStringLiteral("Detectado automáticamente · %1")
                     .arg(QDir::toNativeSeparators(auto_vlc_exe)));
        QCOMPARE(settings.playerChoice().app->program, auto_vlc_exe);

        // Without auto-detection, reset returns to the undetected state.
        installed.clear();
        settings.refreshPlayers();
        QCOMPARE(settings.playerExecutable().value(QStringLiteral("state")).toString(),
                 QStringLiteral("missing"));
    }

    // The system's player, when it can be followed and is not the one in use: offered once.
    void suggestsTheDefaultPlayer() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath(QStringLiteral("settings.ini"));
        std::optional<PlayerApp> by_default;
        const PlayerApp vlc{.id = PlayerId::Vlc, .program = QStringLiteral("vlc")};
        const PlayerApp showtime{.id = PlayerId::Showtime, .program = QStringLiteral("showtime")};
        const AppSettings::PlayerSource source{
            .installed = [=] { return QList<PlayerApp>{vlc, showtime}; },
            .byDefault = [&by_default] { return by_default; }};
        // Known a moment after it is asked for.
        const auto look = [&source](AppSettings& settings) {
            QSignalSpy known(&settings, &AppSettings::playerSuggestionChanged);
            settings.setPlayerSource(source);
            return known.wait();
        };
        AppSettings settings(path, root.path());
        QVERIFY(look(settings));
        const auto suggested = [&settings](const QString& key) {
            return settings.playerSuggestion().value(key).toString();
        };
        QVERIFY(settings.playerSuggestion().isEmpty()); // one it cannot follow
        settings.acceptPlayerSuggestion();
        QCOMPARE(settings.player(), QStringLiteral("mpv"));

        by_default = vlc;
        QVERIFY(look(settings));
        QCOMPARE(suggested(QStringLiteral("text")),
                 QStringLiteral("VLC es tu reproductor predeterminado"));
        // The system's option is that player: it says what it does there.
        QString system_detail;
        for (const auto& option : settings.playerOptions()) {
            const auto map = option.toMap();
            if (map.value(QStringLiteral("key")).toString() == u"system") {
                system_detail = map.value(QStringLiteral("detail")).toString();
            }
        }
        QCOMPARE(system_detail,
                 QStringLiteral("VLC · Guarda el minuto y sigue con los siguientes episodios"));
        QCOMPARE(suggested(QStringLiteral("action")), QStringLiteral("Usar VLC"));
        QCOMPARE(suggested(QStringLiteral("dismiss")), QStringLiteral("No volver a mostrar"));
        settings.acceptPlayerSuggestion();
        QCOMPARE(settings.player(), QStringLiteral("vlc"));
        QVERIFY(settings.playerSuggestion().isEmpty());

        // The choice, its executable state, and its suggestion are what a view reads again, once
        // each.
        {
            SettingsSignals spy(settings);
            settings.setPlayer(QStringLiteral("system"));
            QCOMPARE(spy.count("playerChanged"), 1);
            QCOMPARE(spy.count("playerSuggestionChanged"), 1);
            QCOMPARE(spy.count("playerExecutableChanged"), 1);
            QCOMPARE(spy.size(), 3);
        }

        // Answered: not again for the same player, not even back in mpv or after a restart; for a
        // new default, yes, unless the default is what plays already.
        settings.setPlayer(QStringLiteral("mpv"));
        QVERIFY(settings.playerSuggestion().isEmpty());
        AppSettings reopened(path, root.path());
        QVERIFY(look(reopened));
        QVERIFY(reopened.playerSuggestion().isEmpty());
        by_default = showtime;
        QVERIFY(look(settings));
        QCOMPARE(suggested(QStringLiteral("text")),
                 QStringLiteral("Showtime es tu reproductor predeterminado, con un solo episodio "
                                "cada vez"));
        settings.setPlayer(QStringLiteral("system"));
        QVERIFY(settings.playerSuggestion().isEmpty());
        QSettings(path, QSettings::IniFormat).remove(QStringLiteral("playback"));
        AppSettings dismissed(path, root.path());
        QVERIFY(look(dismissed));
        QVERIFY(!dismissed.playerSuggestion().isEmpty());
        dismissed.dismissPlayerSuggestion();
        QVERIFY(dismissed.playerSuggestion().isEmpty());
        QCOMPARE(dismissed.player(), QStringLiteral("mpv"));

        // mpv as the default: on Linux it is the one in use; on Windows, the user's own.
        by_default = PlayerApp{.id = PlayerId::Mpv, .program = QStringLiteral("mpv")};
        QVERIFY(look(dismissed));
#ifdef Q_OS_WIN
        QCOMPARE(dismissed.playerSuggestion().value(QStringLiteral("text")).toString(),
                 QStringLiteral("Tu mpv, con tu configuración, es el reproductor predeterminado"));
        dismissed.acceptPlayerSuggestion();
        QCOMPARE(dismissed.player(), QStringLiteral("system"));
#else
        QVERIFY(dismissed.playerSuggestion().isEmpty());
#endif
    }

#ifdef Q_OS_LINUX
    // Started at sign-in with `--data-dir`, a portable AnimeHub would be a test profile.
    void portableStartsWithoutItsFolder() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto before = qgetenv("XDG_CONFIG_HOME");
        qputenv("XDG_CONFIG_HOME", root.path().toUtf8());
        const auto restore = qScopeGuard([&before] {
            before.isNull() ? qunsetenv("XDG_CONFIG_HOME") : qputenv("XDG_CONFIG_HOME", before);
        });
        AppSettings settings(root.filePath(QStringLiteral("settings.ini")), root.path());
        settings.setStartWithWindows(true);
        QVERIFY(platform::autostartCommand().contains(QStringLiteral("--data-dir")));
        const auto installed = platform::autostartCommand();
        settings.setPortable(true);
        QVERIFY(!settings.startWithWindows());
        settings.setStartWithWindows(true);
        QVERIFY(settings.startWithWindows());
        const auto own = platform::autostartLocation(true);
        QVERIFY(platform::autostartCommand(own, true).endsWith(QStringLiteral("\" --tray")));
        // Its folder was somewhere else at the last start.
        platform::setAutostartCommand(QStringLiteral("\"/media/E/AnimeHub\" --tray"), own, true);
        QVERIFY(!settings.startWithWindows());
        settings.followStartEntry();
        QVERIFY(settings.startWithWindows());
        // The installed one's entry is not its to change, nor to take away.
        QCOMPARE(platform::autostartCommand(), installed);
        settings.setStartWithWindows(false);
        QVERIFY(platform::autostartCommand(own, true).isEmpty());
        settings.followStartEntry(); // turned off, it stays off
        QVERIFY(!settings.startWithWindows());
        QCOMPARE(platform::autostartCommand(), installed);
    }
#endif
};

QTEST_GUILESS_MAIN(AppSettingsTest)
#include "app_settings_test.moc"
