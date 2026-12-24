#ifndef ANIMEHUB_CORE_PLATFORM_MESSAGE_WINDOW_H
#define ANIMEHUB_CORE_PLATFORM_MESSAGE_WINDOW_H

#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <memory>

// Windows only: a hidden window that talks with one of another program through WM_COPYDATA, a
// number and a text each way.
namespace animehub::platform {

class MessageWindow final : public QObject {
    Q_OBJECT

public:
    explicit MessageWindow(QObject* parent = nullptr);
    ~MessageWindow() override;

    // Its handle, in decimal, as another program is told it.
    [[nodiscard]] QString id() const;
    // Only windows of this process are heard; the last one that spoke is the other side.
    void listenTo(qint64 pid) {
        pid_ = pid;
    }
    // Sends `number` once with each text, in order, from a worker: a busy program, given a second
    // for each, never holds the interface. False, and nothing goes, before the other side spoke
    // or while the last ones are on their way.
    bool send(quint32 number, const QStringList& texts);
    // Closes the window of the other side, as its own close button does.
    void closeOther() const;

signals:
    void received(quint32 number, const QString& text);

private:
    struct Handler;

    quintptr window_ = 0;
    quintptr other_ = 0;
    qint64 pid_ = 0;
    std::shared_ptr<std::atomic_bool> sending_;
};

} // namespace animehub::platform

#endif // ANIMEHUB_CORE_PLATFORM_MESSAGE_WINDOW_H
