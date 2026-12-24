#include "notice_posters.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFuture>
#include <QImage>
#include <QImageReader>
#include <QNetworkDiskCache>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPromise>
#include <QSaveFile>
#include <QThreadPool>

#include <chrono>
#include <memory>
#include <utility>

namespace animehub::app {
namespace {

// Windows shows it at 48 px, times the display's scale: 192 at 400 %.
constexpr int kSide = 192;
constexpr auto kPatience = std::chrono::seconds(5);
// Windows keeps a notice three days.
constexpr int kKeptDays = 7;

// Runs `work` in the pool and gives what it returns to `then` on `receiver`'s thread, unless
// `receiver` is gone by then.
void inPool(QObject* receiver, std::function<QString()> work, NoticePosters::Done then) {
    auto promise = std::make_shared<QPromise<QString>>();
    promise->start();
    promise->future().then(receiver, [then = std::move(then)](const QString& file) { then(file); });
    QThreadPool::globalInstance()->start([promise, work = std::move(work)] {
        promise->addResult(work());
        promise->finish();
    });
}

// The upper part of the poster, where its characters' faces are, as a square.
QString writeSquare(const QByteArray& data, const QString& file) {
    QBuffer buffer;
    buffer.setData(data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    const auto size = reader.size();
    if (size.isValid()) {
        reader.setScaledSize(size.scaled(kSide, kSide, Qt::KeepAspectRatioByExpanding));
    }
    auto image = reader.read();
    if (image.isNull()) {
        return {};
    }
    if (std::min(image.width(), image.height()) != kSide) {
        image =
            image.scaled(kSide, kSide, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    }
    image = image.copy((image.width() - kSide) / 2, (image.height() - kSide) / 5, kSide, kSide);
    QSaveFile out(file);
    return out.open(QIODevice::WriteOnly) && image.save(&out, "PNG") && out.commit() ? file
                                                                                     : QString();
}

} // namespace

NoticePosters::NoticePosters(QNetworkAccessManager& network, QString image_cache, QString folder,
                             QObject* parent)
    : QObject(parent), network_(network), image_cache_(std::move(image_cache)),
      folder_(std::move(folder)) {
    QThreadPool::globalInstance()->start([folder = folder_] {
        const auto oldest = QDateTime::currentDateTime().addDays(-kKeptDays);
        const auto files = QDir(folder).entryInfoList({QStringLiteral("*.png")}, QDir::Files);
        for (const auto& file : files) {
            if (file.lastModified() < oldest) {
                QFile::remove(file.absoluteFilePath());
            }
        }
    });
}

void NoticePosters::fetch(const QUrl& url, Done done) {
    const auto name = QString::fromLatin1(
        QCryptographicHash::hash(url.toEncoded(), QCryptographicHash::Sha1).toHex());
    const auto file = QDir(folder_).filePath(name + QStringLiteral(".png"));
    inPool(
        this,
        [url, file, folder = folder_, image_cache = image_cache_]() -> QString {
            if (QFile::exists(file)) {
                // Its week starts again: this notice needs it for its three days.
                QFile known(file);
                if (known.open(QIODevice::ReadWrite)) {
                    known.setFileTime(QDateTime::currentDateTime(),
                                      QFileDevice::FileModificationTime);
                }
                return file;
            }
            QDir().mkpath(folder);
            // Only read, never written: the folder is the image loader's, and what it stores
            // appears there whole.
            QNetworkDiskCache cache;
            cache.setCacheDirectory(image_cache);
            const std::unique_ptr<QIODevice> data(cache.data(url));
            return data ? writeSquare(data->readAll(), file) : QString();
        },
        [this, url, file, done = std::move(done)](const QString& found) {
            if (found.isEmpty()) {
                download(url, file, done);
            } else {
                done(found);
            }
        });
}

void NoticePosters::download(const QUrl& url, const QString& file, Done done) {
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kPatience);
    auto* reply = network_.get(request);
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    connect(reply, &QNetworkReply::finished, this, [this, reply, file, done = std::move(done)] {
        if (reply->error() != QNetworkReply::NoError) {
            done({});
            return;
        }
        inPool(this, [data = reply->readAll(), file] { return writeSquare(data, file); }, done);
    });
}

} // namespace animehub::app
