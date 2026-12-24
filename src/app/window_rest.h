#ifndef ANIMEHUB_APP_WINDOW_REST_H
#define ANIMEHUB_APP_WINDOW_REST_H

#include <QObject>
#include <QTimer>

#include <chrono>
#include <memory>

class QQuickWindow;

namespace animehub::app {

// Gives back what a hidden window holds only to be drawn: its scene, its textures and the graphics
// device, with the thread Qt wakes at every refresh of the screen for as long as there is one. The
// pages stay as they were left, with their pictures decoded, so the first frame has all of them.
// That frame takes a moment to make: until it is on the screen, neither is the window.
class WindowRest final : public QObject {
    Q_OBJECT

public:
    // Long enough for whoever comes back at once to find everything in place.
    static constexpr std::chrono::milliseconds kPatience = std::chrono::seconds(30);

    // Of the window, which owns it.
    explicit WindowRest(QQuickWindow* window, std::chrono::milliseconds patience = kPatience);
    ~WindowRest() override;

private:
    void follow(bool visible);
    void rest();
    void frameShown();
    void uncover();

    // Another device on the same card, empty: with the driver loaded and at work, making the
    // window's again takes a third as long.
    struct Driver;

    QQuickWindow* window_;
    QTimer patience_;
    QTimer longest_cover_; // no window stays covered for want of frames
    QMetaObject::Connection frames_;
    int frames_left_ = 0;
    bool resting_;
    bool covered_ = false;
    std::unique_ptr<Driver> driver_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_WINDOW_REST_H
