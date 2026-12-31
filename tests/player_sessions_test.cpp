#include "http_test_server.h"
#include "playback/player.h"
#include "playback/vlc_session.h"
#include "util/in_pool.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrlQuery>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusObjectPath>
#endif

#include <future>
#include <memory>
#include <utility>

using namespace animehub;
using namespace animehub::playback;
using testing::HttpTestServer;

namespace {

const auto kSlug = QStringLiteral("frieren");
const auto kOther = QStringLiteral("dandadan");
constexpr int kLength = 1'440; // seconds

QString optionOf(const QStringList& arguments, const QString& name) {
    for (const auto& argument : arguments) {
        if (argument.startsWith(name + u'=')) {
            return argument.sliced(name.size() + 1);
        }
    }
    return {};
}

// What a VLC started by AnimeHub answers on its HTTP interface.
class FakeVlc final {
    QStringList arguments_;

public:
    explicit FakeVlc(QStringList arguments) : arguments_(std::move(arguments)) {
        for (const auto& argument : std::as_const(arguments_)) {
            // ":" is a file's option, and to Qt a resource's path.
            if (!argument.startsWith(u':') && QFileInfo(argument).isAbsolute()) {
                files.append(argument);
            }
        }
        const auto answer = [this](const HttpTestServer::Request& request) {
            return serve(request);
        };
        server_.route("GET", "/requests/status.json", answer);
        server_.route("GET", "/requests/playlist.json", answer);
    }
    // VLC takes a moment to open it.
    bool open() {
        return server_.listen(
            static_cast<quint16>(optionOf(arguments_, QStringLiteral("--http-port")).toUShort()));
    }
    void show(qsizetype file, int second, const QString& state = QStringLiteral("playing")) {
        file_ = file;
        second_ = second;
        state_ = state;
    }

    QStringList files; // its playlist
    QStringList names; // of the ones that came by HTTP
    QString password = optionOf(arguments_, QStringLiteral("--http-password"));
    int looks = 0;
    int unready = 0; // the first requests, before it has its pages
    int quits = 0;
    QList<int> seeks;

private:
    HttpTestServer::Response serve(const HttpTestServer::Request& request) {
        if (unready > 0) {
            --unready;
            return {.status = 404, .body = "<html>Not found</html>"};
        }
        if (request.headers.value("authorization") !=
            "Basic " + (u':' + password).toUtf8().toBase64()) {
            return {.status = 401, .body = "<html>Client error</html>"};
        }
        if (request.path.endsWith("playlist.json")) {
            QJsonArray entries;
            for (qsizetype i = 0; i < files.size(); ++i) {
                entries.append(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("leaf")},
                    {QStringLiteral("id"), QString::number(i + 4)},
                    {QStringLiteral("uri"),
                     QString::fromLatin1(QUrl::fromLocalFile(files.at(i)).toEncoded())}});
            }
            const QJsonObject playlist{{QStringLiteral("type"), QStringLiteral("node")},
                                       {QStringLiteral("children"), entries}};
            return {.body = QJsonDocument(
                                QJsonObject{{QStringLiteral("type"), QStringLiteral("node")},
                                            {QStringLiteral("children"), QJsonArray{playlist}}})
                                .toJson()};
        }
        const QUrlQuery query(QString::fromLatin1(request.query));
        const auto command = query.queryItemValue(QStringLiteral("command"));
        if (command == u"in_enqueue") {
            const auto input =
                query.queryItemValue(QStringLiteral("input"), QUrl::FullyDecoded).toLatin1();
            files.append(QDir::toNativeSeparators(QUrl::fromEncoded(input).toLocalFile()));
            names.append(query.queryItemValue(QStringLiteral("name"), QUrl::FullyDecoded));
        } else if (command == u"key") {
            quits += query.queryItemValue(QStringLiteral("val")) == u"quit" ? 1 : 0;
        } else if (command == u"seek") {
            seeks.append(query.queryItemValue(QStringLiteral("val")).toInt());
            second_ = seeks.last();
        } else {
            ++looks;
        }
        const bool stopped = state_ == u"stopped";
        return {.body = QJsonDocument(QJsonObject{{QStringLiteral("state"), state_},
                                                  {QStringLiteral("time"), stopped ? 0 : second_},
                                                  {QStringLiteral("length"), stopped ? 0 : kLength},
                                                  {QStringLiteral("currentplid"),
                                                   stopped ? -1 : static_cast<int>(file_ + 4)}})
                            .toJson()};
    }

    HttpTestServer server_;
    qsizetype file_ = 0;
    int second_ = 0;
    QString state_ = QStringLiteral("stopped");
};

#ifdef Q_OS_WIN
// An MPC started with /slave: a window that tells the one it was given.
class FakeMpc final {
public:
    explicit FakeMpc(const QStringList& arguments) {
        const auto at = arguments.indexOf(QStringLiteral("/slave"));
        master_ = reinterpret_cast<HWND>(arguments.value(at + 1).toULongLong());
        for (const auto& argument : arguments) {
            if (argument.indexOf(u':') == 1) { // "/new" is a path too, to Qt
                files.append(argument);
            }
        }
        WNDCLASSW type{};
        type.lpfnWndProc = &FakeMpc::procedure;
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpszClassName = L"AnimeHubFakeMpc";
        RegisterClassW(&type);
        window_ = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                  type.hInstance, nullptr);
        SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    }
    ~FakeMpc() {
        DestroyWindow(window_);
    }
    FakeMpc(const FakeMpc&) = delete;
    FakeMpc& operator=(const FakeMpc&) = delete;

    void connect() {
        tell(0x50000000, QString::number(reinterpret_cast<quintptr>(window_)));
    }
    // As the real ones: the position asked between two files is told before the file it is of.
    void open(const QString& file) {
        tell(0x50000001, QStringLiteral("3"));
        tell(0x50000001, QStringLiteral("1"));
        tell(0x50000001, QStringLiteral("2"));
        tell(0x50000007, QStringLiteral("0.000"));
        tell(0x50000002, QStringLiteral("0"));
        tell(0x50000003, QStringLiteral("a|b title|||%1|%2.000").arg(file).arg(kLength));
    }
    void tell(quint32 number, const QString& text) const {
        auto words = text.toStdWString();
        COPYDATASTRUCT data{.dwData = number,
                            .cbData = static_cast<DWORD>((words.size() + 1) * sizeof(wchar_t)),
                            .lpData = words.data()};
        SendMessageW(master_, WM_COPYDATA, reinterpret_cast<WPARAM>(window_),
                     reinterpret_cast<LPARAM>(&data));
    }

    QStringList files;
    QString position;
    QStringList seeks;
    int looks = 0;
    bool closed = false;

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<FakeMpc*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self && message == WM_CLOSE) {
            self->closed = true;
            return 0;
        }
        if (!self || message != WM_COPYDATA) {
            return DefWindowProcW(window, message, wparam, lparam);
        }
        const auto& data = *reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        if (data.dwData == 0xA0001000) {
            self->files.append(QString::fromWCharArray(static_cast<const wchar_t*>(data.lpData)));
        } else if (data.dwData == 0xA0002000) {
            self->seeks.append(QString::fromWCharArray(static_cast<const wchar_t*>(data.lpData)));
            self->position = self->seeks.last();
        } else if (data.dwData == 0xA0003004) {
            ++self->looks;
            if (!self->position.isEmpty()) {
                self->tell(0x50000007, self->position);
            }
        }
        return TRUE;
    }

    HWND master_ = nullptr;
    HWND window_ = nullptr;
};
#else
// A player on the session bus, as MPRIS2 has it.
class FakeMpris final : public QObject {
    Q_OBJECT

public:
    explicit FakeMpris(const QString& name)
        : service(QStringLiteral("org.mpris.MediaPlayer2.") + name),
          bus(QDBusConnection::connectToBus(QDBusConnection::SessionBus, service)) {}
    ~FakeMpris() override {
        leave();
        QDBusConnection::disconnectFromBus(service);
    }
    bool open() {
        return bus.registerObject(QStringLiteral("/org/mpris/MediaPlayer2"), this) &&
               bus.registerService(service);
    }
    void leave() {
        bus.unregisterService(service);
    }

    QString service;
    QDBusConnection bus;
    QString url;
    QString status = QStringLiteral("Playing");
    qlonglong position = 0; // ms
    double length = kLength * 1000.0;
    int looks = 0;
    int ignoredJumps = 0; // while it opens the file
    QList<qlonglong> jumps;
    bool canQuit = true;
    bool paused = false;
};

class FakeMprisRoot final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2")

public:
    explicit FakeMprisRoot(FakeMpris* player) : QDBusAbstractAdaptor(player), player_(player) {}

public slots:
    void Quit() {
        player_->leave();
    }

private:
    FakeMpris* player_;
};

class FakeMprisPlayer final : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.mpris.MediaPlayer2.Player")
    Q_PROPERTY(QString PlaybackStatus READ status)
    Q_PROPERTY(QVariantMap Metadata READ metadata)
    Q_PROPERTY(qlonglong Position READ position)

public:
    explicit FakeMprisPlayer(FakeMpris* player) : QDBusAbstractAdaptor(player), player_(player) {}
    [[nodiscard]] QString status() const {
        return player_->status;
    }
    [[nodiscard]] QVariantMap metadata() const {
        ++player_->looks;
        return {{QStringLiteral("xesam:url"), player_->url},
                {QStringLiteral("mpris:length"), player_->length * 1000.0},
                {QStringLiteral("mpris:trackid"),
                 QVariant::fromValue(QDBusObjectPath(QStringLiteral("/track/1")))}};
    }
    [[nodiscard]] qlonglong position() const {
        return player_->position * 1000;
    }

public slots:
    void SetPosition(const QDBusObjectPath&, qlonglong position) {
        player_->jumps.append(position / 1000);
        if (player_->ignoredJumps > 0) {
            --player_->ignoredJumps;
        } else {
            player_->position = position / 1000;
        }
    }
    void Pause() {
        player_->paused = true;
    }

private:
    FakeMpris* player_;
};
#endif

} // namespace

// The players followed by something other than mpv's IPC or PotPlayer's window, each against a
// stand-in that speaks its protocol as the real one was seen to (real_players_test.cpp runs the
// real ones).
class PlayerSessionsTest final : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> root_;
    std::unique_ptr<storage::Database> database_;
    std::unique_ptr<library::LibraryRepository> library_;
    PlayerSettings settings_;
    QList<QStringList> started_;
    std::unique_ptr<Player> player_;
    QStringList problems_;

    [[nodiscard]] QString path(int number) const {
        return QDir::toNativeSeparators(root_->filePath(
            QStringLiteral("Año #1 100% & Co - %1.mp4").arg(number, 2, 10, QLatin1Char('0'))));
    }
    [[nodiscard]] library::EpisodeRecord episode(double number) const {
        return **library_->episode(kSlug, number);
    }
    [[nodiscard]] PlayRequest request(int number, qint64 start = 0) const {
        return {.slug = kSlug,
                .number = static_cast<double>(number),
                .filePath = root_->filePath(QFileInfo(path(number)).fileName()),
                .title = QStringLiteral("Frieren · Episodio %1").arg(number),
                .startMs = start};
    }
    // The person's playlist: episode 1 of this work, the 4 and the 5 of another one, the first of
    // them left at 11:40, and episode 3 of this one.
    [[nodiscard]] PlayRequest acrossWorks() const {
        library::AnimeRecord anime;
        anime.slug = kOther;
        anime.title = QStringLiteral("Dandadan");
        if (!library_->saveSnapshot(anime) || !QDir().mkpath(root_->filePath(kOther))) {
            qFatal("no other work");
        }
        for (const int number : {4, 5}) {
            if (!QFile::copy(path(1), otherPath(number)) ||
                !library_->setEpisodeFile(kOther, number, otherPath(number), 5)) {
                qFatal("no other work");
            }
        }
        if (!library_->setWatchState(kOther, 4, library::WatchState::Watching, 700'000,
                                     kLength * 1000)) {
            qFatal("no other work");
        }
        auto first = request(1);
        first.then = QList<PlaylistItem>{{.slug = kOther,
                                          .number = 4,
                                          .filePath = otherPath(4),
                                          .title = QStringLiteral("Dandadan · Episodio 4"),
                                          .startMs = 700'000},
                                         {.slug = kOther, .number = 5, .filePath = otherPath(5)},
                                         {.slug = kSlug, .number = 3, .filePath = path(3)}};
        return first;
    }
    [[nodiscard]] QString otherPath(int number) const {
        return QDir::toNativeSeparators(
            root_->filePath(kOther + QStringLiteral("/Dandadan - %1.mp4").arg(number)));
    }
    [[nodiscard]] library::EpisodeRecord ofOther(double number) const {
        return **library_->episode(kOther, number);
    }
    // Every episode of both works that is watched: "frieren 1".
    [[nodiscard]] QStringList watched() const {
        QStringList found;
        for (const auto& slug : {kSlug, kOther}) {
            const auto stored = library_->episodes(slug);
            for (const auto& each : *stored) {
                if (each.state == library::WatchState::Watched) {
                    found.append(slug + u' ' + QString::number(each.number));
                }
            }
        }
        return found;
    }
    void use(platform::PlayerId id) {
        settings_ = {.kind = PlayerKind::App,
                     .app = platform::PlayerApp{.id = id, .program = QStringLiteral("player")}};
        settings_.startPlayer = [this](const QString&, const QStringList& arguments) {
            started_.append(arguments);
            // This process: alive, and the one the stand-ins speak from.
            return std::optional<qint64>(QCoreApplication::applicationPid());
        };
        open();
    }
    // AnimeHub, opened.
    void open() {
        player_ = std::make_unique<Player>(
            *library_, [this] { return settings_; }, [](const QString&) { return false; });
        connect(player_.get(), &Player::problem, this,
                [this](const QString& text) { problems_.append(text); });
    }

private slots:
    void init() {
        root_ = std::make_unique<QTemporaryDir>();
        auto opened = storage::Database::open(QStringLiteral(":memory:"));
        QVERIFY(opened);
        database_ = std::move(*opened);
        library_ = std::make_unique<library::LibraryRepository>(*database_);
        library::AnimeRecord anime;
        anime.slug = kSlug;
        anime.title = QStringLiteral("Frieren");
        QVERIFY(library_->saveSnapshot(anime));
        for (const int number : {1, 2, 3}) {
            QFile file(path(number));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("video");
            file.close();
            QVERIFY(library_->setEpisodeFile(kSlug, number, path(number), 5));
        }
        started_.clear();
        problems_.clear();
    }

    void cleanup() {
        player_.reset();
        library_.reset();
        database_.reset();
        root_.reset();
    }

    // A window of its own with its interface only on this computer; the start on the first file
    // alone; a title for each.
    void startsVlcWithTheListAndItsOwnInterface() {
        QVERIFY(library_->setWatchState(kSlug, 2, library::WatchState::Watched));
        const auto first = request(1, 83'400);
        const VlcInterface control{.port = 4321, .password = QStringLiteral("secret")};
        const auto line =
            vlcCommandLine(QStringLiteral("vlc"), playlistFor(*library_, first), control);
        QCOMPARE(line.arguments(),
                 (QStringList{QStringLiteral("--no-one-instance"), QStringLiteral("--no-random"),
                              QStringLiteral("--no-repeat"), QStringLiteral("--extraintf=http"),
                              QStringLiteral("--http-host=127.0.0.1"),
                              QStringLiteral("--http-port=4321"),
                              QStringLiteral("--http-password=secret"), path(1),
                              QStringLiteral(":meta-title=Frieren · Episodio 1"),
                              QStringLiteral(":start-time=83.4"), path(3),
                              QStringLiteral(":meta-title=Frieren · Episodio 3")}));

        // Each window, its own port and password.
        const auto one = VlcInterface::create();
        const auto other = VlcInterface::create();
        QVERIFY(one.port > 0 && other.port > 0);
        QVERIFY(one.password.size() >= 32);
        QVERIFY(one.password != other.password);
    }

    // The list, one episode after another: progress and watched as with mpv, and what is not an
    // episode or not playing changes nothing.
    void followsVlcThroughItsList() {
        use(platform::PlayerId::Vlc);
        QVERIFY(player_->play(request(1, 600'000)));
        FakeVlc vlc(started_.at(0));
        QCOMPARE(vlc.files, (QStringList{path(1), path(2), path(3)}));
        vlc.unready = 2;
        vlc.show(0, 0); // it has not jumped yet: the minute kept is not lost
        QVERIFY(library_->setWatchState(kSlug, 1, library::WatchState::Watching, 600'000,
                                        kLength * 1000));
        QVERIFY(vlc.open());
        QTRY_VERIFY_WITH_TIMEOUT(vlc.looks >= 2, 10'000);
        QCOMPARE(episode(1).positionMs, 600'000);

        vlc.show(0, 605);
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).positionMs, 605'000, 10'000);
        QCOMPARE(episode(1).durationMs, kLength * 1000);
        vlc.show(0, 1'430);
        const int looks = vlc.looks;
        QTRY_VERIFY_WITH_TIMEOUT(vlc.looks >= looks + 2, 10'000);
        vlc.show(1, 127); // it went on by itself
        QTRY_COMPARE_WITH_TIMEOUT(episode(2).state, library::WatchState::Watching, 10'000);
        QCOMPARE(episode(1).state, library::WatchState::Watched);
        QCOMPARE(episode(2).positionMs, 127'000);
        vlc.show(1, 140, QStringLiteral("paused"));
        const int paused = vlc.looks;
        QTRY_VERIFY_WITH_TIMEOUT(vlc.looks >= paused + 2, 10'000);
        vlc.show(0, 0, QStringLiteral("stopped"));
        const int stopped = vlc.looks;
        QTRY_VERIFY_WITH_TIMEOUT(vlc.looks >= stopped + 2, 10'000);
        QVERIFY(player_->isTracking());

        // AnimeHub closes: what was seen last, paused, is kept, and VLC is told nothing.
        player_.reset();
        QCOMPARE(episode(2).positionMs, 140'000);
        QCOMPARE(episode(2).state, library::WatchState::Watching);
        QCOMPARE(episode(3).state, library::WatchState::Unwatched);
        QCOMPARE(vlc.quits, 0);

        // Opened again with that VLC still there, the next playback is another VLC's.
        open();
        QVERIFY(player_->play(request(3)));
        QCOMPARE(vlc.quits, 0);
        QVERIFY(optionOf(started_.at(1), QStringLiteral("--http-password")) != vlc.password);
        QCOMPARE(problems_, QStringList());
    }

    // Marked by the person half way and seen to its end: once told, one viewing, and taking the
    // mark back does not leave what was seen as not seen.
    void whatIsSeenAfterItsMarkOutlivesIt() {
        use(platform::PlayerId::Vlc);
        QVERIFY(player_->play(request(1)));
        FakeVlc vlc(started_.at(0));
        vlc.show(0, 130);
        QVERIFY(vlc.open());
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).state, library::WatchState::Watching, 10'000);
        const auto marked =
            library_->change(kSlug, [this] { return library_->markEpisodes(kSlug, {1}, true); });
        QVERIFY(marked);
        QSignalSpy told(player_.get(), &Player::progressChanged);
        vlc.show(0, 1'439);
        QTRY_COMPARE_WITH_TIMEOUT(told.size(), 1, 10'000);
        const int looks = vlc.looks;
        QTRY_VERIFY_WITH_TIMEOUT(vlc.looks >= looks + 2, 10'000);
        QCOMPARE(told.size(), 1);
        QVERIFY(library_->undo(*marked));
        player_.reset();
        QCOMPARE(episode(1).state, library::WatchState::Watched);
        auto viewings = database_->run(
            QStringLiteral("SELECT COUNT(*), MIN(source), MIN(finished) FROM viewing"));
        QVERIFY(viewings && viewings->next());
        QCOMPARE(viewings->value(0).toInt(), 1);
        QCOMPARE(viewings->value(1).toString(), QStringLiteral("player"));
        QVERIFY(viewings->value(2).toBool());
    }

    // Of several works, each episode has its own title, minute and progress.
    void followsVlcAcrossWorks() {
        const auto request = acrossWorks();
        const auto line = vlcCommandLine(QStringLiteral("vlc"), playlistFor(*library_, request),
                                         {.port = 1, .password = QStringLiteral("x")});
        QCOMPARE(line.arguments().mid(line.arguments().indexOf(otherPath(4)), 3),
                 (QStringList{otherPath(4), QStringLiteral(":meta-title=Dandadan · Episodio 4"),
                              QStringLiteral(":start-time=700.0")}));
        use(platform::PlayerId::Vlc);
        QVERIFY(player_->play(request));
        FakeVlc vlc(started_.at(0));
        QCOMPARE(vlc.files, (QStringList{path(1), otherPath(4), otherPath(5), path(3)}));
        vlc.show(0, 1'439);
        QVERIFY(vlc.open());
        QTRY_COMPARE_WITH_TIMEOUT(watched(), QStringList{QStringLiteral("frieren 1")}, 10'000);
        // One that did not take its minute is asked to go there, and what it had is not lost.
        vlc.show(1, 0);
        QTRY_COMPARE_WITH_TIMEOUT(vlc.seeks, QList<int>{700}, 10'000);
        QCOMPARE(ofOther(4).positionMs, 700'000);
        QCOMPARE(ofOther(4).state, library::WatchState::Watching);
        vlc.show(1, 1'439);
        QTRY_COMPARE_WITH_TIMEOUT(
            watched(), (QStringList{QStringLiteral("frieren 1"), QStringLiteral("dandadan 4")}),
            10'000);
        // Back to it, it is where the person leaves it.
        vlc.show(2, 200);
        QTRY_COMPARE_WITH_TIMEOUT(ofOther(5).positionMs, 200'000, 10'000);
        vlc.show(1, 3);
        const int looks = vlc.looks;
        QTRY_VERIFY_WITH_TIMEOUT(vlc.looks >= looks + 2, 10'000);
        QCOMPARE(vlc.seeks.size(), 1);
        player_.reset();
        QCOMPARE(watched(),
                 (QStringList{QStringLiteral("frieren 1"), QStringLiteral("dandadan 4")}));
        QCOMPARE(ofOther(5).positionMs, 200'000);
        QCOMPARE(episode(3).state, library::WatchState::Unwatched);
    }

    // More episodes than a command line takes: the rest goes by HTTP, in order and titled.
    void givesVlcALongSeriesWhole() {
        const auto folder = root_->filePath(QString(150, u'n'));
        QVERIFY(QDir().mkpath(folder));
        QStringList paths{path(1), path(2), path(3)};
        for (int number = 4; number <= 160; ++number) {
            const auto file =
                QDir::toNativeSeparators(folder + QStringLiteral("/#%1 100% + ñ.mp4").arg(number));
            QVERIFY(QFile::copy(path(1), file));
            QVERIFY(library_->setEpisodeFile(kSlug, number, file, 5));
            paths.append(file);
        }
        use(platform::PlayerId::Vlc);
        QVERIFY(player_->play(request(1)));
        QVERIFY(started_.at(0).join(QStringLiteral("\" \"")).size() < 32'000);
        FakeVlc vlc(started_.at(0));
        QVERIFY(vlc.files.size() < paths.size());
        vlc.show(0, 10);
        QVERIFY(vlc.open());
        QTRY_COMPARE_WITH_TIMEOUT(vlc.files.size(), paths.size(), 30'000);
        QCOMPARE(vlc.files, paths);
        QCOMPARE(vlc.names.last(), QStringLiteral("Frieren · Episodio 160"));
        vlc.show(159, 130);
        QTRY_COMPARE_WITH_TIMEOUT(episode(160).positionMs, 130'000, 10'000);
    }

    // Whatever took the port first is not VLC: nothing it says counts, and the person is told.
    void tellsWhenVlcCannotBeFollowed_data() {
        QTest::addColumn<bool>("otherVlc");
        QTest::newRow("a VLC with another password") << true;
        QTest::newRow("another program") << false;
    }

    void tellsWhenVlcCannotBeFollowed() {
#ifndef Q_OS_WIN
        QSKIP("on Linux it is looked for on the session bus first");
#endif
        QFETCH(bool, otherVlc);
        use(platform::PlayerId::Vlc);
        QVERIFY(player_->play(request(1)));
        FakeVlc vlc(started_.at(0));
        vlc.password = QStringLiteral("other");
        vlc.show(0, 700);
        HttpTestServer other;
        other.json("/requests/status.json", "[]");
        QVERIFY(otherVlc ? vlc.open()
                         : other.listen(
                               optionOf(started_.at(0), QStringLiteral("--http-port")).toUShort()));
        QTRY_VERIFY_WITH_TIMEOUT(!player_->isTracking(), 10'000);
        QCOMPARE(problems_, QStringList{QStringLiteral(
                                "No se puede seguir la reproducción en VLC. Marca el episodio como "
                                "visto al terminarlo.")});
        QCOMPARE(episode(1).state, library::WatchState::Unwatched);
    }

    // Two starts in a row: the first VLC, still opening, closes as soon as it answers, and what it
    // shows does not count.
    void theLastOfTwoStartsStays() {
        use(platform::PlayerId::Vlc);
        QVERIFY(player_->play(request(1)));
        QVERIFY(player_->play(request(2)));
        QCOMPARE(started_.size(), 2);
        FakeVlc first(started_.at(0));
        FakeVlc second(started_.at(1));
        first.show(0, 900);
        second.show(0, 160);
        QVERIFY(second.open());
        QTRY_COMPARE_WITH_TIMEOUT(episode(2).positionMs, 160'000, 10'000);
        QVERIFY(first.open());
        // It loses the key while it opens, so it is asked until it goes.
        QTRY_VERIFY_WITH_TIMEOUT(first.quits >= 3, 10'000);
        QCOMPARE(second.quits, 0);
        QCOMPARE(episode(1).state, library::WatchState::Unwatched);
        QVERIFY(player_->isTracking());
        QCOMPARE(problems_, QStringList());
    }

    // The player closed at once: nothing to say, nothing saved. Not found any more: an error.
    void aPlayerThatClosesOrIsGone() {
        use(platform::PlayerId::Vlc);
        QProcess closed;
        closed.start(QCoreApplication::applicationFilePath(), {QStringLiteral("-functions")});
        QVERIFY(closed.waitForStarted());
        settings_.startPlayer = [&closed](const QString&, const QStringList&) {
            return std::optional<qint64>(closed.processId());
        };
        QVERIFY(player_->play(request(1)));
        QVERIFY(player_->isTracking());
        QTRY_VERIFY_WITH_TIMEOUT(!player_->isTracking(), 10'000);
        QCOMPARE(problems_, QStringList());
        QCOMPARE(episode(1).state, library::WatchState::Unwatched);

        settings_.startPlayer = {};
        settings_.app->program = root_->filePath(QStringLiteral("gone/vlc.exe"));
        const auto result = player_->play(request(1));
        QVERIFY(!result);
        QCOMPARE(result.error(), QStringLiteral("No se pudo abrir VLC."));
        QVERIFY(!player_->isTracking());
    }

    // An external player with no valid executable fails cleanly with guidance instead of falling
    // back to the system player, and a configured manual path is passed directly to the launcher.
    void failsWithoutExecutableAndUsesManualPath() {
        QString launched_program;
        settings_ = {.kind = PlayerKind::App,
                     .app = platform::PlayerApp{.id = platform::PlayerId::Vlc, .program = {}},
                     .startPlayer = [&](const QString& program, const QStringList& arguments) {
                         launched_program = program;
                         started_.append(arguments);
                         return std::optional<qint64>(QCoreApplication::applicationPid());
                     }};
        open();

        const auto missing = player_->play(request(1));
        QVERIFY(!missing);
        QCOMPARE(
            missing.error(),
            QStringLiteral("No se encuentra VLC. Indica su ejecutable en Ajustes › Reproducción."));
        QVERIFY(launched_program.isEmpty());
        QVERIFY(!player_->isTracking());
        QCOMPARE(episode(1).state, library::WatchState::Unwatched);

        settings_.app.reset();
        const auto unset = player_->play(request(1));
        QVERIFY(!unset);
        QVERIFY(unset.error().contains(QStringLiteral("Ajustes › Reproducción")));
        QVERIFY(launched_program.isEmpty());

        const auto manual_vlc = root_->filePath(QStringLiteral("portable/vlc.exe"));
        settings_.app = platform::PlayerApp{.id = platform::PlayerId::Vlc, .program = manual_vlc};
        QVERIFY(player_->play(request(1)));
        QCOMPARE(launched_program, manual_vlc);
        QVERIFY(player_->isTracking());
    }

    // A file deleted after the list was made is skipped by the player, and one deleted before is
    // not in it.
    void goesOnPastADeletedFile() {
        QVERIFY(QFile::remove(path(2)));
        use(platform::PlayerId::Vlc);
        QVERIFY(player_->play(request(1)));
        FakeVlc vlc(started_.at(0));
        QCOMPARE(vlc.files, (QStringList{path(1), path(3)}));
        QVERIFY(QFile::remove(path(1)));
        vlc.show(0, 160); // still open there
        QVERIFY(vlc.open());
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).positionMs, 160'000, 10'000);
        vlc.show(1, 105);
        QTRY_COMPARE_WITH_TIMEOUT(episode(3).positionMs, 105'000, 10'000);
    }

    // The system's player is one of them: followed as if chosen, whatever the file type.
    void followsTheSystemsPlayer() {
        use(platform::PlayerId::Vlc);
        QStringList asked;
        settings_.kind = PlayerKind::System;
        settings_.systemPlayer = [&asked, app = settings_.app](const QString& suffix) {
            asked.append(suffix);
            return app;
        };
        settings_.app.reset();
        QVERIFY(player_->play(request(1)));
        QTRY_COMPARE(started_.size(), 1);
        QCOMPARE(asked, QStringList{QStringLiteral("mp4")});
        QVERIFY(player_->isTracking());
        QCOMPARE(episode(1).state, library::WatchState::Unwatched); // opening it is not watching it

        // The user's own mpv keeps the user's own settings.
        settings_.systemPlayer = [](const QString&) {
            return platform::PlayerApp{.id = platform::PlayerId::Mpv,
                                       .program = QStringLiteral("mpv")};
        };
        QVERIFY(player_->play(request(1, 5'000)));
        QTRY_COMPARE(started_.size(), 2);
        QVERIFY(player_->isTracking());
        QVERIFY(started_.at(1).at(0).startsWith(QStringLiteral("--input-ipc-server=")));
        QCOMPARE(
            started_.at(1).mid(1, 4),
            (QStringList{QStringLiteral("--{"), QStringLiteral("--start=5.0"),
                         QStringLiteral("--force-media-title=Frieren · Episodio 1"), path(1)}));
    }

    // A system slow to say its player holds nothing: the person plays another meanwhile, and only
    // that one opens. Without a player at all, the person is told.
    void theSystemMayTakeItsTimeToAnswer() {
        use(platform::PlayerId::Vlc);
        const auto answer = std::make_shared<std::promise<void>>();
        settings_.kind = PlayerKind::System;
        settings_.systemPlayer = [app = settings_.app,
                                  wait = answer->get_future().share()](const QString& suffix) {
            if (suffix == u"mp4") {
                wait.wait();
            }
            return suffix == u"avi" ? std::nullopt : app;
        };
        settings_.app.reset();
        QVERIFY(player_->play(request(1)));
        QVERIFY(started_.isEmpty());
        auto other = request(2);
        other.filePath = root_->filePath(QStringLiteral("2.mkv"));
        QVERIFY(QFile::copy(path(2), other.filePath));
        QVERIFY(player_->play(other));
        QTRY_COMPARE(started_.size(), 1);
        QVERIFY(started_.at(0).contains(QDir::toNativeSeparators(other.filePath)));
        answer->set_value();
        QVERIFY(util::pool().waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(started_.size(), 1);

        other.filePath = root_->filePath(QStringLiteral("2.avi"));
        QVERIFY(QFile::copy(path(2), other.filePath));
        QVERIFY(player_->play(other));
        QTRY_COMPARE(problems_.size(), 1);
        QVERIFY(problems_.first().contains(
            QStringLiteral("no tiene una aplicación asociada a este tipo de archivo")));
        QCOMPARE(episode(2).state, library::WatchState::Unwatched);
    }

#ifdef Q_OS_WIN
    void followsMpcThroughItsList_data() {
        QTest::addColumn<bool>("wholePath");
        QTest::newRow("MPC-HC") << true;
        QTest::newRow("MPC-BE, which tells only the name") << false;
    }

    void followsMpcThroughItsList() {
        QFETCH(bool, wholePath);
        const auto told = [&](int number) {
            return wholePath ? path(number) : QFileInfo(path(number)).fileName();
        };
        use(wholePath ? platform::PlayerId::MpcHc : platform::PlayerId::MpcBe);
        QVERIFY(player_->play(request(1, 83'400)));
        FakeMpc mpc(started_.at(0));
        QCOMPARE(mpc.files, (QStringList{path(1), path(2), path(3)}));
        QCOMPARE(started_.at(0).at(0), QStringLiteral("/new"));
        QCOMPARE(started_.at(0).mid(3, 2),
                 (QStringList{QStringLiteral("/start"), QStringLiteral("83400")}));
        mpc.connect();
        mpc.open(told(1));
        mpc.position = QStringLiteral("83,5"); // a decimal comma
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).positionMs, 83'500, 10'000);
        QCOMPARE(episode(1).durationMs, kLength * 1000);

        // To the end, and on to the next. The "0" told before the next file's name is not taken
        // for the one it leaves.
        mpc.position = QStringLiteral("1430.250");
        const int looks = mpc.looks;
        QTRY_VERIFY_WITH_TIMEOUT(mpc.looks >= looks + 2, 10'000);
        mpc.position.clear();
        mpc.open(told(2));
        mpc.tell(0x50000007, QStringLiteral("104.000"));
        QTRY_COMPARE_WITH_TIMEOUT(episode(2).positionMs, 104'000, 10'000);
        QCOMPARE(episode(1).state, library::WatchState::Watched);

        // Paused, a jump counts; stopped, it says 0: what was seen last stands.
        mpc.tell(0x50000002, QStringLiteral("1"));
        mpc.tell(0x50000008, QStringLiteral("161.000"));
        mpc.tell(0x50000002, QStringLiteral("2"));
        mpc.tell(0x50000007, QStringLiteral("0.000"));
        QCoreApplication::processEvents(); // told, they are taken from the event loop

        // Another episode closes this one, saved.
        QVERIFY(player_->play(request(3)));
        QTRY_VERIFY_WITH_TIMEOUT(mpc.closed, 10'000);
        QTRY_COMPARE(episode(2).positionMs, 161'000);
        QCOMPARE(episode(2).state, library::WatchState::Watching);

        // AnimeHub closes: the player is left alone, and what it still tells goes nowhere.
        FakeMpc next(started_.at(1));
        next.connect();
        next.open(told(3));
        next.tell(0x50000007, QStringLiteral("130.000"));
        QTRY_COMPARE_WITH_TIMEOUT(episode(3).positionMs, 130'000, 10'000);
        player_.reset();
        next.tell(0x50000007, QStringLiteral("190.000"));
        QCoreApplication::processEvents();
        QVERIFY(!next.closed);
        QCOMPARE(episode(3).positionMs, 130'000);
        QCOMPARE(problems_, QStringList());
    }

    void followsMpcAcrossWorks_data() {
        followsMpcThroughItsList_data();
    }

    void followsMpcAcrossWorks() {
        QFETCH(bool, wholePath);
        const auto told = [&](const QString& file) {
            return wholePath ? file : QFileInfo(file).fileName();
        };
        const auto request = acrossWorks();
        use(wholePath ? platform::PlayerId::MpcHc : platform::PlayerId::MpcBe);
        QVERIFY(player_->play(request));
        FakeMpc mpc(started_.at(0));
        QCOMPARE(mpc.files, (QStringList{path(1), otherPath(4), otherPath(5), path(3)}));
        mpc.connect();
        mpc.open(told(path(1)));
        mpc.tell(0x50000007, QStringLiteral("1439.000"));
        mpc.open(told(otherPath(4)));
        mpc.position = QStringLiteral("0.000"); // from its beginning, until it is told where to go
        QTRY_COMPARE_WITH_TIMEOUT(mpc.seeks, QStringList{QStringLiteral("700")}, 10'000);
        mpc.position = QStringLiteral("900");
        QTRY_COMPARE_WITH_TIMEOUT(ofOther(4).positionMs, 900'000, 10'000);
        mpc.position.clear();
        mpc.open(told(otherPath(5)));
        mpc.tell(0x50000007, QStringLiteral("1439.000"));
        QCoreApplication::processEvents();
        player_.reset();
        QCOMPARE(mpc.seeks.size(), 1);
        QCOMPARE(watched(),
                 (QStringList{QStringLiteral("frieren 1"), QStringLiteral("dandadan 5")}));
        QCOMPARE(ofOther(4).positionMs, 900'000);
        QCOMPARE(episode(3).state, library::WatchState::Unwatched);
    }

    // MPC-BE tells only the name: of two episodes in its list that have it, neither.
    void aNameOfTwoEpisodesIsNeither() {
        QStringList files;
        for (const auto* folder : {"uno", "dos"}) {
            QVERIFY(QDir(root_->path()).mkpath(QString::fromLatin1(folder)));
            const auto file =
                root_->filePath(QString::fromLatin1(folder) + QStringLiteral("/Cap.mp4"));
            QVERIFY(QFile::copy(path(1), file));
            QVERIFY(
                library_->setEpisodeFile(kSlug, 10.0 + static_cast<double>(files.size()), file, 5));
            files.append(file);
        }
        use(platform::PlayerId::MpcBe);
        QVERIFY(player_->play(
            {.slug = kSlug, .number = 3, .filePath = path(3), .title = QStringLiteral("Frieren")}));
        FakeMpc mpc(started_.at(0));
        QCOMPARE(mpc.files.size(), 3);
        mpc.connect();
        mpc.open(QFileInfo(path(3)).fileName());
        mpc.tell(0x50000007, QStringLiteral("130.000"));
        QTRY_COMPARE_WITH_TIMEOUT(episode(3).positionMs, 130'000, 10'000);
        mpc.open(QStringLiteral("Cap.mp4"));
        mpc.tell(0x50000007, QStringLiteral("1439.000"));
        QCoreApplication::processEvents();
        player_.reset();
        QCOMPARE(episode(10).state, library::WatchState::Unwatched);
        QCOMPARE(episode(11).state, library::WatchState::Unwatched);
        QCOMPARE(episode(3).positionMs, 130'000);
        QCOMPARE(episode(3).state, library::WatchState::Watching);
    }

    // Windows of other programs are not heard.
    void anotherProgramIsNotMpc() {
        use(platform::PlayerId::MpcHc);
        settings_.startPlayer = [this](const QString&, const QStringList& arguments) {
            started_.append(arguments);
            return std::optional<qint64>(4); // Windows' own
        };
        QVERIFY(player_->play(request(1)));
        FakeMpc other(started_.at(0));
        other.connect();
        other.open(path(1));
        other.tell(0x50000007, QStringLiteral("700.000"));
        for (int i = 0; i < 5; ++i) {
            QCoreApplication::processEvents();
        }
        QCOMPARE(episode(1).state, library::WatchState::Unwatched);
        QCOMPARE(other.looks, 0);
    }

    void givesMpcALongSeriesWhole() {
        const auto folder = root_->filePath(QString(150, u'n'));
        QVERIFY(QDir().mkpath(folder));
        QStringList paths{path(1), path(2), path(3)};
        for (int number = 4; number <= 160; ++number) {
            const auto file =
                QDir::toNativeSeparators(folder + QStringLiteral("/%1.mp4").arg(number));
            QVERIFY(QFile::copy(path(1), file));
            QVERIFY(library_->setEpisodeFile(kSlug, number, file, 5));
            paths.append(file);
        }
        use(platform::PlayerId::MpcBe);
        QVERIFY(player_->play(request(1)));
        FakeMpc mpc(started_.at(0));
        QVERIFY(mpc.files.size() < paths.size());
        mpc.connect();
        mpc.open(QFileInfo(path(1)).fileName());
        QTRY_COMPARE_WITH_TIMEOUT(mpc.files.size(), paths.size(), 30'000);
        QCOMPARE(mpc.files, paths);
    }
#else
    // A player on the bus: the one that plays the file, and not another window of the person's.
    void followsAPlayerOverMpris() {
        FakeMpris other(QStringLiteral("haruna"));
        new FakeMprisRoot(&other);
        new FakeMprisPlayer(&other);
        other.url = QStringLiteral("file:///home/person/film.mkv");
        other.position = 500'000;
        if (!other.bus.isConnected()) {
            QSKIP("needs a session bus");
        }
        QVERIFY(other.open());
        FakeMpris haruna(QStringLiteral("haruna.instance7"));
        new FakeMprisRoot(&haruna);
        new FakeMprisPlayer(&haruna);
        // As Haruna writes it: "%" encoded, "#" not.
        const auto url = [this](int number) {
            return QStringLiteral("file://") +
                   QString(path(number)).replace(u'%', QStringLiteral("%25"));
        };
        haruna.url = url(1);
        haruna.ignoredJumps = 1;

        use(platform::PlayerId::Haruna);
        QVERIFY(player_->play(request(1, 600'000)));
        QCOMPARE(started_.at(0), (QStringList{path(1), path(2), path(3)}));
        QTRY_VERIFY_WITH_TIMEOUT(other.looks >= 2, 10'000);
        QVERIFY(haruna.open());
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).positionMs, 600'000, 10'000);
        QCOMPARE(haruna.jumps, (QList<qlonglong>{600'000, 600'000}));

        haruna.position = 1'430'000;
        const int looks = haruna.looks;
        QTRY_VERIFY_WITH_TIMEOUT(haruna.looks >= looks + 2, 10'000);
        haruna.url = url(2);
        haruna.position = 109'000;
        QTRY_COMPARE_WITH_TIMEOUT(episode(2).positionMs, 109'000, 10'000);
        QCOMPARE(episode(1).state, library::WatchState::Watched);
        QCOMPARE(haruna.jumps.size(), 2); // only the first file starts later
        // Paused, a jump counts.
        haruna.status = QStringLiteral("Paused");
        haruna.position = 115'000;
        const int paused = haruna.looks;
        QTRY_VERIFY_WITH_TIMEOUT(haruna.looks >= paused + 2, 10'000);

        // Stopped, it says 0: what was seen last stands.
        haruna.status = QStringLiteral("Stopped");
        haruna.position = 0;
        const int stopped = haruna.looks;
        QTRY_VERIFY_WITH_TIMEOUT(haruna.looks >= stopped + 2, 10'000);

        // Another episode saves this one, waits for it to close, and then opens.
        QVERIFY(player_->play(request(3)));
        QCOMPARE(episode(2).positionMs, 115'000);
        QCOMPARE(episode(2).state, library::WatchState::Watching);
        QTRY_COMPARE_WITH_TIMEOUT(started_.size(), 2, 10'000);
        QVERIFY(!haruna.bus.interface()->isServiceRegistered(haruna.service));
        QVERIFY(other.bus.interface()->isServiceRegistered(other.service));
        QVERIFY(other.jumps.isEmpty());
        QCOMPARE(problems_, QStringList());
    }

    void followsAnMprisPlayerAcrossWorks() {
        FakeMpris haruna(QStringLiteral("haruna.instance7"));
        new FakeMprisRoot(&haruna);
        new FakeMprisPlayer(&haruna);
        if (!haruna.bus.isConnected()) {
            QSKIP("needs a session bus");
        }
        const auto url = [](const QString& file) {
            return QString::fromLatin1(QUrl::fromLocalFile(file).toEncoded());
        };
        haruna.url = url(path(1));
        haruna.position = 1'439'000;
        haruna.ignoredJumps = 1;
        const auto request = acrossWorks();
        use(platform::PlayerId::Haruna);
        QVERIFY(haruna.open());
        QVERIFY(player_->play(request));
        QCOMPARE(started_.at(0), (QStringList{path(1), otherPath(4), otherPath(5), path(3)}));
        QTRY_COMPARE_WITH_TIMEOUT(watched(), QStringList{QStringLiteral("frieren 1")}, 10'000);
        haruna.position = 0;
        haruna.url = url(otherPath(4));
        QTRY_COMPARE_WITH_TIMEOUT(haruna.jumps, (QList<qlonglong>{700'000, 700'000}), 10'000);
        QCOMPARE(ofOther(4).positionMs, 700'000);
        haruna.position = 900'000;
        const int looks = haruna.looks;
        QTRY_VERIFY_WITH_TIMEOUT(haruna.looks >= looks + 2, 10'000);
        player_.reset();
        QCOMPARE(ofOther(4).positionMs, 900'000);
        QCOMPARE(watched(), QStringList{QStringLiteral("frieren 1")});
    }

    // Flatpak: the player's command, each file handed over to its sandbox, and the path it knows
    // it by. And a player that has no "Quit" (Clapper): it pauses, and the next opens there.
    void followsAFlatpakPlayer() {
        FakeMpris clapper(QStringLiteral("Clapper.instance0"));
        new FakeMprisPlayer(&clapper);
        if (!clapper.bus.isConnected()) {
            QSKIP("needs a session bus");
        }
        QVERIFY(clapper.open());
        const auto portal = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) +
                            QStringLiteral("/doc/1df4d477/");
        clapper.url = QString::fromLatin1(
            QUrl::fromLocalFile(portal + QFileInfo(path(1)).fileName()).toEncoded());
        clapper.position = 130'000;
        use(platform::PlayerId::Clapper);
        settings_.app->flatpakId = QStringLiteral("com.github.rafostar.Clapper");
        QVERIFY(player_->play(request(1)));
        const auto marker = QStringLiteral("@@");
        QCOMPARE(started_.at(0),
                 (QStringList{QStringLiteral("run"), QStringLiteral("--file-forwarding"),
                              QStringLiteral("com.github.rafostar.Clapper"), marker, path(1),
                              marker, marker, path(2), marker, marker, path(3), marker}));
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).positionMs, 130'000, 10'000);
        QVERIFY(player_->play(request(2)));
        QTRY_COMPARE_WITH_TIMEOUT(started_.size(), 2, 10'000);
        QTRY_VERIFY(clapper.paused);
    }

    // Celluloid with a window already open leaves it the files, without mpv's server: it is
    // followed on the bus.
    void followsCelluloidWithAWindowOpen() {
        FakeMpris celluloid(QStringLiteral("io.github.celluloid_player.Celluloid.instance-2"));
        new FakeMprisRoot(&celluloid);
        new FakeMprisPlayer(&celluloid);
        if (!celluloid.bus.isConnected()) {
            QSKIP("needs a session bus");
        }
        celluloid.url = QString::fromLatin1(QUrl::fromLocalFile(path(1)).toEncoded());
        QVERIFY(celluloid.open());
        use(platform::PlayerId::Celluloid);
        QProcess handed_over;
        handed_over.start(QStringLiteral("true"));
        settings_.startPlayer = [&](const QString&, const QStringList& arguments) {
            started_.append(arguments);
            return std::optional<qint64>(handed_over.processId());
        };
        QVERIFY(player_->play(request(1, 90'000)));
        QVERIFY(started_.at(0).contains(QStringLiteral("--mpv-start=90.0")));
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).positionMs, 90'000, 25'000);
        QCOMPARE(celluloid.jumps, QList<qlonglong>{90'000});
        QCOMPARE(problems_, QStringList());
    }

    // VLC without its HTTP interface (a distribution may leave it out) is followed on the bus;
    // nowhere to be found, the person is told.
    void looksForVlcOnTheBus() {
        FakeMpris vlc(QStringLiteral("vlc"));
        new FakeMprisRoot(&vlc);
        new FakeMprisPlayer(&vlc);
        if (!vlc.bus.isConnected()) {
            QSKIP("needs a session bus");
        }
        vlc.url = QString::fromLatin1(QUrl::fromLocalFile(path(1)).toEncoded());
        vlc.position = 145'000;
        QVERIFY(vlc.open());
        use(platform::PlayerId::Vlc);
        QVERIFY(player_->play(request(1)));
        FakeVlc other(started_.at(0));
        other.password = QStringLiteral("other");
        QVERIFY(other.open());
        QTRY_COMPARE_WITH_TIMEOUT(episode(1).positionMs, 145'000, 10'000);
        QCOMPARE(problems_, QStringList());
    }
#endif
};

QTEST_GUILESS_MAIN(PlayerSessionsTest)
#include "player_sessions_test.moc"
