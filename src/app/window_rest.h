#ifndef ANIMEHUB_APP_WINDOW_REST_H
#define ANIMEHUB_APP_WINDOW_REST_H

#include <QFont>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <chrono>
#include <functional>
#include <memory>
#include <vector>

class QQuickItem;
class QQuickWindow;

namespace animehub::app {

// What a window nobody sees gives back. At once, the thread Qt wakes at every refresh of the
// screen. After a long while hidden, all it holds only to be drawn: its scene, its textures and
// the graphics device. The pages stay as they were left, with their pictures decoded, so the first
// frame has all of them. That frame takes a moment to make: until it is on the screen, neither is
// the window.
class WindowRest final : public QObject {
    Q_OBJECT

public:
    // Whoever comes back after an episode finds everything in place: with the breaks around it,
    // most are back within this.
    static constexpr std::chrono::minutes kPatience{45};

    // Of the window, which owns it. While something is `playing` its person comes back when it
    // ends: the wait starts again.
    WindowRest(QQuickWindow* window, std::function<bool()> playing);
    ~WindowRest() override;

    // Runs while the window is hidden and has yet to rest.
    [[nodiscard]] QTimer& patience() {
        return patience_;
    }
    // Shown by Qt and still kept out of sight.
    [[nodiscard]] bool covers() const {
        return covered_;
    }

private:
    void follow(bool visible);
    void followRefresh();
    void rest();
    void rememberLetters(QQuickItem* item);
    void drawLettersFromTheSameFonts();
    void drawGreyTexts();
    void frameShown();
    void uncover();

    // What it takes from Direct3D; nothing elsewhere.
    struct Graphics;

    // A font the letters are drawn from, those of its other optical sizes too.
    struct DrawnFont {
        QFont font;
        int quality;
        bool operator==(const DrawnFont&) const = default;
    };
    // The parts of a text drawn with grey edges, in their order.
    struct GreyText {
        QPointer<QQuickItem> item;
        std::vector<bool> parts;
    };

    QQuickWindow* window_;
    std::function<bool()> playing_;
    QTimer patience_;
    QTimer longest_cover_; // no window stays covered for want of frames
    QMetaObject::Connection frames_;
    std::vector<DrawnFont> drawn_fonts_;
    std::vector<GreyText> grey_texts_;
    int frames_left_ = 0;
    bool resting_;
    bool covered_ = false;
    std::unique_ptr<Graphics> graphics_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_WINDOW_REST_H
