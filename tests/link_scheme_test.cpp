#include "platform/link_scheme.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_WIN
#include <windows.h>

#include <shellapi.h>
#endif

using namespace animehub;
using namespace Qt::StringLiterals;

namespace {

constexpr auto kAnswerFile = "ANIMEHUB_LINK_ANSWER";
// As long as AniList's: a JWT of a thousand characters.
const auto kAddress =
    u"animehub://anilist#access_token=head.%1.sig-_n&token_type=Bearer&expires_in=31536000"_s.arg(
        QString(1000, u'x'));

QByteArray contents(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class LinkSchemeTest final : public QObject {
    Q_OBJECT

#ifdef Q_OS_WIN
    // Keys of the tests' own: the user's classes stay untouched.
    const QString place_ = uR"(HKEY_CURRENT_USER\Software\AnimeHubTests\Classes)"_s;
    const QString installed_ = u"C:/Program Files/AnimeHub/AnimeHub.exe"_s;
    const QString portable_ = u"D:/Anime Hub/AnimeHub.exe"_s;

    static QString value(const wchar_t* key, const wchar_t* name) {
        wchar_t text[2048]{};
        DWORD bytes = sizeof(text);
        return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ, nullptr, text, &bytes) ==
                       ERROR_SUCCESS
                   ? QString::fromWCharArray(text)
                   : u"(none)"_s;
    }
    static QString command() {
        return value(LR"(Software\AnimeHubTests\Classes\animehub\shell\open\command)", nullptr);
    }

private slots:
    void init() {
        RegDeleteTreeW(HKEY_CURRENT_USER, LR"(Software\AnimeHubTests\Classes)");
    }
    void cleanup() {
        RegDeleteTreeW(HKEY_CURRENT_USER, LR"(Software\AnimeHubTests\Classes)");
    }

    void onlyWhileItLasts() {
        QVERIFY(platform::claimLinkScheme(installed_, place_));
        QCOMPARE(command(), uR"("C:\Program Files\AnimeHub\AnimeHub.exe" "--sign-in=%1")"_s);
        QCOMPARE(value(LR"(Software\AnimeHubTests\Classes\animehub)", L"URL Protocol"), QString());
        // Another copy, at the same time: the last one the person asked for, and only it undoes it.
        QVERIFY(platform::claimLinkScheme(portable_, place_));
        platform::releaseLinkScheme(installed_, place_);
        QCOMPARE(command(), uR"("D:\Anime Hub\AnimeHub.exe" "--sign-in=%1")"_s);
        platform::releaseLinkScheme(portable_, place_);
        HKEY key = nullptr;
        QCOMPARE(RegOpenKeyExW(HKEY_CURRENT_USER, LR"(Software\AnimeHubTests\Classes\animehub)", 0,
                               KEY_READ, &key),
                 ERROR_FILE_NOT_FOUND);
        platform::releaseLinkScheme(portable_, place_); // nothing to undo
    }

    void anotherApplicationKeepsIt() {
        const wchar_t other[] = LR"("C:\Other\other.exe" "%1")";
        QCOMPARE(RegSetKeyValueW(HKEY_CURRENT_USER,
                                 LR"(Software\AnimeHubTests\Classes\animehub\shell\open\command)",
                                 nullptr, REG_SZ, other, sizeof(other)),
                 ERROR_SUCCESS);
        QVERIFY(!platform::claimLinkScheme(installed_, place_));
        platform::releaseLinkScheme(installed_, place_);
        QCOMPARE(command(), QString::fromWCharArray(other));
    }

    void aBuildNeverSignsUp() {
        QVERIFY(!platform::claimLinkScheme(u"D:/animehub/out/build/x/AnimeHub.exe"_s, place_));
        QCOMPARE(command(), u"(none)"_s);
    }

    // Windows itself opening the address, with the user's real classes: only on GitHub's machine.
    void windowsOpensIt() {
        if (!qEnvironmentVariableIsSet("GITHUB_ACTIONS")) {
            QSKIP("it writes to the user's registry");
        }
        const QTemporaryDir folder(QDir::homePath() + u"/animehub link XXXXXX"_s);
        const auto program = folder.filePath(u"handler.exe"_s);
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), program));
        const auto answer = folder.filePath(u"answer.txt"_s);
        qputenv(kAnswerFile, answer.toUtf8());
        QVERIFY(platform::claimLinkScheme(program));
        const auto opened = reinterpret_cast<INT_PTR>(ShellExecuteW(
            nullptr, L"open", kAddress.toStdWString().c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        QVERIFY2(opened > 32, qPrintable(QString::number(opened)));
        // Whole, and with the slash Windows writes after a name.
        QTRY_COMPARE_WITH_TIMEOUT(contents(answer).replace("anilist/#", "anilist#"),
                                  (u"--sign-in="_s + kAddress).toUtf8(), 30'000);
        platform::releaseLinkScheme(program);
        QCOMPARE(value(LR"(Software\Classes\animehub)", nullptr), u"(none)"_s);
    }
#else
    std::unique_ptr<QTemporaryDir> home_;

    [[nodiscard]] QString defaults() const {
        return home_->filePath(u"config/mimeapps.list"_s);
    }
    static QString entry() {
        return QDir(platform::linkSchemeLocation())
            .filePath(QStringLiteral(ANIMEHUB_APP_ID ".SignIn.desktop"));
    }
    void write(const QByteArray& text) const {
        QFile file(defaults());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(text);
    }

private slots:
    void init() {
        home_ = std::make_unique<QTemporaryDir>();
        QVERIFY(QDir(home_->path()).mkpath(u"config"_s));
        qputenv("XDG_CONFIG_HOME", home_->filePath(u"config"_s).toUtf8());
        qputenv("XDG_DATA_HOME", home_->filePath(u"data"_s).toUtf8());
    }

    void onlyWhileItLasts_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("during");
        const QByteArray line = "x-scheme-handler/animehub=" ANIMEHUB_APP_ID ".SignIn.desktop\n";
        QTest::newRow("nothing") << QByteArray() << "[Default Applications]\n" + line;
        QTest::newRow("others") << QByteArray("[Added Associations]\nvideo/mp4=vlc.desktop;\n\n"
                                              "[Default Applications]\nvideo/mp4=vlc.desktop\n")
                                << "[Added Associations]\nvideo/mp4=vlc.desktop;\n\n"
                                   "[Default Applications]\n" +
                                       line + "video/mp4=vlc.desktop\n";
        QTest::newRow("no defaults yet")
            << QByteArray("[Added Associations]\nvideo/mp4=vlc.desktop;\n")
            << "[Added Associations]\nvideo/mp4=vlc.desktop;\n[Default Applications]\n" + line;
    }

    void onlyWhileItLasts() {
        QFETCH(QByteArray, before);
        QFETCH(QByteArray, during);
        if (!before.isEmpty()) {
            write(before);
        }
        const auto installed = u"/opt/animehub/animehub"_s;
        const auto portable = u"/home/x/My 100% \"$apps\"/AnimeHub.AppImage"_s;
        QVERIFY(platform::claimLinkScheme(installed));
        QVERIFY(platform::claimLinkScheme(installed)); // asked for again
        QCOMPARE(contents(defaults()), during);
        QVERIFY(contents(entry()).contains("Exec=/opt/animehub/animehub --sign-in %u\n"));
        QVERIFY(platform::claimLinkScheme(portable));
        QCOMPARE(contents(defaults()), during);
        QVERIFY2(contents(entry()).contains(
                     R"(Exec="/home/x/My 100%% \\"\\$apps\\"/AnimeHub.AppImage" --sign-in %u)"),
                 contents(entry()).constData());
        platform::releaseLinkScheme(installed); // no longer its own
        QCOMPARE(contents(defaults()), during);
        platform::releaseLinkScheme(portable);
        QCOMPARE(contents(defaults()), before);
        QCOMPARE(QFile::exists(defaults()), !before.isEmpty());
        QVERIFY(!QFile::exists(entry()));
    }

    void anotherApplicationKeepsIt() {
        const QByteArray other =
            "[Default Applications]\nx-scheme-handler/animehub=other.desktop\n";
        write(other);
        QVERIFY(!platform::claimLinkScheme(u"/opt/animehub/animehub"_s));
        platform::releaseLinkScheme(u"/opt/animehub/animehub"_s);
        QCOMPARE(contents(defaults()), other);
        QVERIFY(!QFile::exists(entry()));
    }

    // The desktop itself opening the address, as a browser asks it to.
    void desktopOpensIt() {
        const auto gio = QStandardPaths::findExecutable(u"gio"_s);
        if (gio.isEmpty()) {
            QSKIP("without gio");
        }
        const auto answer = home_->filePath(u"answer.txt"_s);
        qputenv(kAnswerFile, answer.toUtf8());
        const auto program = QCoreApplication::applicationFilePath();
        QVERIFY(platform::claimLinkScheme(program));
        QCOMPARE(QProcess::execute(gio, {u"open"_s, kAddress}), 0);
        QTRY_COMPARE_WITH_TIMEOUT(contents(answer), (u"--sign-in "_s + kAddress).toUtf8(), 30'000);
        platform::releaseLinkScheme(program);
        QVERIFY(QProcess::execute(gio, {u"open"_s, kAddress}) != 0);
    }
#endif
};

int main(int argc, char* argv[]) {
    const QCoreApplication app(argc, argv);
    // Started by the system for the address: it says what it was given.
    if (const auto arguments = QCoreApplication::arguments().sliced(1);
        !arguments.isEmpty() && arguments.first().startsWith(u"--sign-in")) {
        QFile answer(qEnvironmentVariable(kAnswerFile));
        return answer.open(QIODevice::WriteOnly) && answer.write(arguments.join(u' ').toUtf8()) > 0
                   ? 0
                   : 1;
    }
    LinkSchemeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "link_scheme_test.moc"
