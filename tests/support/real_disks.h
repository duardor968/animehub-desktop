#ifndef ANIMEHUB_TESTS_REAL_DISKS_H
#define ANIMEHUB_TESTS_REAL_DISKS_H

#include "platform/volume.h"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTest>

#include <array>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace animehub::testing {
using namespace Qt::StringLiterals;

// Only on a machine for tests: it makes disks and mounts them.
inline bool mayMount() {
#ifdef Q_OS_WIN
    return qEnvironmentVariable("GITHUB_ACTIONS") == u"true";
#else
    return qEnvironmentVariableIsSet("ANIMEHUB_TEST_DISKS"); // and as root
#endif
}

// Two disks of the system itself that take turns at one place.
class RealDisks {
public:
    explicit RealDisks(const QString& root) : root_(root) {
#ifdef Q_OS_WIN
        place_ = u"Y:"_s;
#else
        place_ = root + u"/disk"_s;
        QDir().mkpath(place_);
#endif
    }
    ~RealDisks() {
        take();
#ifdef Q_OS_WIN
        for (auto it = volumes_.cbegin(); it != volumes_.cend(); ++it) {
            diskpart(u"select vdisk file=\"%1\"\r\ndetach vdisk\r\n"_s.arg(image(it.key())));
        }
#endif
    }

    [[nodiscard]] QString place() const {
        return place_ + u'/';
    }

    [[nodiscard]] bool make(const QString& name) {
#ifdef Q_OS_WIN
        // Both stay attached, and only their letter goes from one to the other: what is attached a
        // second time may come up without a volume.
        volumes_.insert(name, {});
        diskpart(u"create vdisk file=\"%1\" maximum=600 type=expandable\r\nselect vdisk "
                 "file=\"%1\"\r\nattach vdisk\r\ncreate partition primary\r\nassign "
                 "letter=Y\r\n"_s.arg(image(name)));
        std::array<wchar_t, 64> volume{};
        if (!run(u"format.com"_s, {u"Y:"_s, u"/FS:NTFS"_s, u"/Q"_s, u"/Y"_s, u"/V:same"_s}) ||
            GetVolumeNameForVolumeMountPointW(L"Y:\\", volume.data(), volume.size()) == 0) {
            return false;
        }
        volumes_.insert(name, QString::fromWCharArray(volume.data()));
        return DeleteVolumeMountPointW(L"Y:\\") != 0;
#else
        QFile file(image(name));
        return file.open(QIODevice::WriteOnly) && file.resize(600LL * 1024 * 1024) &&
               run(u"mkfs.ext4"_s, {u"-q"_s, u"-F"_s, u"-L"_s, u"same"_s, image(name)});
#endif
    }

    [[nodiscard]] bool put(const QString& name) {
        take();
        put_ = name;
        const auto there = [this] { return !platform::volumeOf(place()).id.isEmpty(); };
#ifdef Q_OS_WIN
        return SetVolumeMountPointW(L"Y:\\", volumes_.value(name).toStdWString().c_str()) != 0 &&
               there();
#else
        return run(u"mount"_s, {u"-o"_s, u"loop"_s, image(name), place_}) && there();
#endif
    }

    void take() {
        if (put_.isEmpty()) {
            return;
        }
#ifdef Q_OS_WIN
        QVERIFY(DeleteVolumeMountPointW(L"Y:\\") != 0);
#else
        // Whoever looks for it may have it open for a moment.
        QVERIFY(QTest::qWaitFor([this] { return run(u"umount"_s, {place_}); }));
#endif
        put_.clear();
    }

private:
    [[nodiscard]] QString image(const QString& name) const {
        return QDir::toNativeSeparators(root_ + u'/' + name +
#ifdef Q_OS_WIN
                                        u".vhdx"_s);
#else
                                        u".img"_s);
#endif
    }
    static bool run(const QString& program, const QStringList& arguments) {
        return QProcess::execute(program, arguments) == 0;
    }
#ifdef Q_OS_WIN
    void diskpart(const QString& script) const {
        QFile file(root_ + u"/disk.txt"_s);
        if (file.open(QIODevice::WriteOnly)) {
            file.write(script.toUtf8());
            file.close();
            run(u"diskpart.exe"_s, {u"/s"_s, file.fileName()});
        }
    }

    QHash<QString, QString> volumes_; // the path of each one, whatever its letter
#endif

    QString root_;
    QString place_;
    QString put_;
};

} // namespace animehub::testing

#endif // ANIMEHUB_TESTS_REAL_DISKS_H
