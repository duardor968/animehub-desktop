#include "speed_curve.h"

#include "display.h"

#include <QDateTime>
#include <QEvent>
#include <QImage>
#include <QLinearGradient>
#include <QMatrix4x4>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QQuickWindow>
#include <QSGGeometryNode>
#include <QSGImageNode>
#include <QSGMaterial>
#include <QSGMaterialShader>
#include <QSGRendererInterface>
#include <QTimerEvent>
#include <QVector4D>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace animehub::app {
namespace {

constexpr double kSpan = std::chrono::duration<double>(SpeedHistory::kSpan).count();
constexpr double kInterval = std::chrono::duration<double>(SpeedHistory::kInterval).count();
constexpr double kLowestTop = 1000; // bytes per second: nothing is not blown up
// The most the line moves from one frame to the next, in pixels of the screen: an edge as soft as
// this one's shows no step, and more frames would only cost more.
constexpr double kSlide = 0.25;
constexpr int kQuickest = 16; // ms per frame
constexpr int kSlowest = 40;
constexpr int kStep = 1000;      // without movement
constexpr double kScaleRate = 9; // of its spring, per second: it settles in half a second

struct Vertex {
    std::array<float, 3> place;
    std::array<float, 4> span;
    std::array<float, 4> total;
    std::array<float, 4> native;
};

const QSGGeometry::AttributeSet& vertexLayout() {
    static const std::array<QSGGeometry::Attribute, 4> attributes = {
        QSGGeometry::Attribute::create(0, 3, QSGGeometry::FloatType, true),
        QSGGeometry::Attribute::create(1, 4, QSGGeometry::FloatType),
        QSGGeometry::Attribute::create(2, 4, QSGGeometry::FloatType),
        QSGGeometry::Attribute::create(3, 4, QSGGeometry::FloatType)};
    static const QSGGeometry::AttributeSet set{static_cast<int>(attributes.size()), sizeof(Vertex),
                                               attributes.data()};
    return set;
}

// Speed.frag's block, after the matrix.
struct Uniforms {
    QVector4D box;
    QVector4D motion;
    QVector4D look;
    QVector4D light;
    QVector4D tone;
    QVector4D second;
    QVector4D limitTone;
};
static_assert(sizeof(Uniforms) == 7 * 4 * sizeof(float));
constexpr int kMatrixBytes = 64;

[[nodiscard]] QVector4D vector(const QColor& colour) {
    const auto rgb = colour.toRgb();
    return {rgb.redF(), rgb.greenF(), rgb.blueF(), rgb.alphaF()};
}

class CurveMaterial final : public QSGMaterial {
public:
    CurveMaterial() {
        // One of its kind, with a shader that is not made to be merged with others.
        setFlag(Blending | NoBatching);
    }
    [[nodiscard]] QSGMaterialType* type() const override {
        static QSGMaterialType type;
        return &type;
    }
    [[nodiscard]] int compare(const QSGMaterial* other) const override {
        return this == other ? 0 : this < other ? -1 : 1;
    }
    [[nodiscard]] QSGMaterialShader* createShader(QSGRendererInterface::RenderMode) const override;

    Uniforms uniforms;
};

class CurveShader final : public QSGMaterialShader {
public:
    CurveShader() {
        const auto file = QStringLiteral(":/qt/qml/AnimeHub/qml/downloads/shaders/speed.%1.qsb");
        setShaderFileName(VertexStage, file.arg(QStringLiteral("vert")));
        setShaderFileName(FragmentStage, file.arg(QStringLiteral("frag")));
    }
    bool updateUniformData(RenderState& state, QSGMaterial* material, QSGMaterial*) override {
        auto* data = state.uniformData()->data();
        if (state.isMatrixDirty()) {
            const auto matrix = state.combinedMatrix();
            std::memcpy(data, matrix.constData(), kMatrixBytes);
        }
        auto uniforms = static_cast<CurveMaterial*>(material)->uniforms;
        uniforms.box.setW(state.opacity());
        std::memcpy(data + kMatrixBytes, &uniforms, sizeof(uniforms));
        return true;
    }
};

QSGMaterialShader* CurveMaterial::createShader(QSGRendererInterface::RenderMode) const {
    return new CurveShader;
}

class CurveNode final : public QSGGeometryNode {
public:
    CurveNode() : geometry_(vertexLayout(), 0) {
        geometry_.setDrawingMode(QSGGeometry::DrawTriangles);
        geometry_.setVertexDataPattern(QSGGeometry::DynamicPattern);
        setGeometry(&geometry_);
        setMaterial(&material);
    }
    void setLine(const SpeedLine& line) {
        const auto& knots = line.knots();
        std::vector<Vertex> vertices;
        vertices.reserve((knots.size() + 1) * 6);
        // A box from top to foot, between two places.
        const auto box = [&vertices](Vertex corner, float from, float to) {
            for (const auto& [x, y] : {std::pair{from, 0.F},
                                       {to, 0.F},
                                       {from, 1.F},
                                       {to, 0.F},
                                       {to, 1.F},
                                       {from, 1.F}}) {
                corner.place[0] = x;
                corner.place[1] = y;
                vertices.push_back(corner);
            }
        };
        const auto real = [](double value) { return static_cast<float>(value); };
        for (std::size_t i = 1; i < knots.size(); ++i) {
            const auto& a = knots[i - 1];
            const auto& b = knots[i];
            if (a.closes) {
                continue;
            }
            box({.place = {},
                 .span = {real(a.at), real(b.at), a.opens ? 1.F : 0.F, b.closes ? 1.F : 0.F},
                 .total = {real(a.total), real(a.totalSlope), real(b.total), real(b.totalSlope)},
                 .native = {real(a.native), real(a.nativeSlope), real(b.native),
                            real(b.nativeSlope)}},
                real(a.at), real(b.at));
        }
        box({.place = {0, 0, 1}, .span = {}, .total = {}, .native = {}}, 0, 1);
        geometry_.allocate(static_cast<int>(vertices.size()));
        std::memcpy(geometry_.vertexData(), vertices.data(), vertices.size() * sizeof(Vertex));
        markDirty(DirtyGeometry);
    }

    CurveMaterial material;

private:
    QSGGeometry geometry_;
};

} // namespace

SpeedCurve::SpeedCurve(QQuickItem* parent)
    : QQuickItem(parent), clock_([] { return QDateTime::currentMSecsSinceEpoch(); }) {
    setFlag(ItemHasContents);
    now_ = clock_();
    if (window()) { // given with the parent, before itemChange() was this one's
        window()->installEventFilter(this);
    }
    connect(this, &SpeedCurve::clearChanged, this, &SpeedCurve::lookAgain);
    connect(this, &SpeedCurve::styleChanged, this, &SpeedCurve::lookAgain);
}

void SpeedCurve::setHistory(const SpeedHistory& history) {
    if (history_ == history) {
        return;
    }
    history_ = history;
    line_until_ = 0;
    line_ = {};
    emit historyChanged();
    lookAgain();
}

void SpeedCurve::setPointed(qreal x) {
    if (pointed_ == x) {
        return;
    }
    pointed_ = x;
    emit pointedChanged();
    tell();
}

void SpeedCurve::setClock(std::function<qint64()> clock) {
    clock_ = std::move(clock);
    lookAgain();
}

bool SpeedCurve::walk(int readings) {
    const auto& all = history_.readings();
    // The last one already on view, and the first that has not gone out yet.
    qsizetype last = all.size() - 1;
    while (last >= 0 && xAt(all.at(last).at) > width()) {
        --last;
    }
    qsizetype first = 0;
    while (first < last && xAt(all.at(first).at) < clear_ + fade_ / 3) {
        ++first;
    }
    if (last < 0) {
        leave();
        return false;
    }
    qsizetype place = last + 1; // now
    if (walked_) {
        place = std::ranges::lower_bound(all, *walked_, {}, &SpeedReading::at) - all.begin();
    }
    place = std::max(first, std::min(place, last + 1) + readings);
    if (place > last) {
        leave();
        return false;
    }
    walked_ = all.at(place).at;
    tell();
    return true;
}

void SpeedCurve::leave() {
    walked_.reset();
    tell();
}

double SpeedCurve::perSecond() const {
    return std::max(1.0, width()) / kSpan;
}
qreal SpeedCurve::foot() const {
    return height() - stroke_ / 2;
}
double SpeedCurve::timeAt(qreal x) const {
    return end_ - (width() - x) / perSecond();
}
qreal SpeedCurve::xOf(double time) const {
    return width() - (end_ - time) * perSecond();
}
qreal SpeedCurve::xAt(qint64 at) const {
    const auto& readings = history_.readings();
    return readings.isEmpty() ? width()
                              : xOf(static_cast<double>(at - readings.last().at) / 1000.0);
}
qreal SpeedCurve::yOf(qreal speed) const {
    return foot() - speed * std::max(1.0, foot() - top_room_) / std::exp(scale_);
}

bool SpeedCurve::onScreen() const {
    return isVisible() && window() && window()->isExposed();
}

// Something else to draw: at once, and from then on by itself.
void SpeedCurve::lookAgain() {
    advance();
    pace();
}

void SpeedCurve::advance() {
    const qint64 before = now_;
    now_ = clock_();
    const auto& readings = history_.readings();
    if (readings.isEmpty()) {
        end_ = 0;
    } else {
        // A clock set back does not take the line back past its last reading.
        const qint64 since = std::max<qint64>(0, now_ - readings.last().at);
        const qint64 shown = sliding_ ? since : since / kStep * kStep;
        end_ = static_cast<double>(shown) / 1000.0 - SpeedLine::kLag;
        if (line_.knots().empty() || end_ > line_until_) {
            line_until_ = std::max(0.0, end_) + kSpan / 6;
            line_ = SpeedLine(readings, end_ - kSpan, line_until_);
            line_changed_ = true;
        }
    }

    // The highest that can be seen, and the one about to be: the scale is there before it.
    double top = std::max(kLowestTop, limit_);
    bool shared = false;
    for (const auto& knot : line_.knots()) {
        if (xOf(knot.at) >= clear_) {
            top = std::max(top, knot.total);
            shared = shared || knot.total > knot.native;
        }
    }
    follow(std::log(top), static_cast<double>(now_ - before) / 1000.0);
    if (shared_ != shared) {
        shared_ = shared;
        emit sharedChanged();
    }
    tell();
    update();
}

// The scale goes after the highest as a spring without bounce: from wherever it is and however
// fast it was going. With nobody looking, or without movement, it is there.
void SpeedCurve::follow(double wanted, double seconds) {
    scale_wanted_ = wanted;
    if (scale_ == 0 || !sliding_ || !motion_.isActive() || !onScreen()) {
        scale_ = wanted;
        scale_speed_ = 0;
        return;
    }
    const double time = std::clamp(seconds, 0.0, 0.1);
    const double left = std::exp(-kScaleRate * time);
    const double away = scale_ - wanted;
    const double push = (scale_speed_ + kScaleRate * away) * time;
    scale_speed_ = (scale_speed_ - kScaleRate * push) * left;
    scale_ = wanted + (away + push) * left;
    if (std::abs(scale_ - wanted) < 1e-4 && std::abs(scale_speed_) < 1e-3) {
        scale_ = wanted;
        scale_speed_ = 0;
    }
}

// What is under the pointer or, without it, where the keyboard is.
void SpeedCurve::tell() {
    SpeedMoment moment;
    QPointF mark = mark_;
    const bool under_pointer = pointed_ >= 0;
    if (!under_pointer && walked_ && xAt(*walked_) < clear_ + fade_ / 3) {
        walked_.reset(); // it went out
    }
    if (under_pointer || walked_) {
        const qreal x = under_pointer ? std::clamp(pointed_, qreal{0}, width())
                                      : std::min(xAt(*walked_), width());
        if (const auto point = line_.at(timeAt(x), end_); point && x >= clear_) {
            const auto total = std::llround(point->total);
            const auto native = std::llround(point->native);
            const double ago = under_pointer ? SpeedLine::kLag + (width() - x) / perSecond()
                                             : static_cast<double>(now_ - *walked_) / 1000.0;
            moment = {.valid = true,
                      .totalText = display::speed(total),
                      .nativeText = display::speed(native),
                      .jdText = display::speed(total - native),
                      .agoText = display::secondsAgo(std::lround(ago))};
            mark = {x, yOf(point->total)};
        }
    }
    if (mark_ != mark) {
        mark_ = mark;
        emit markChanged();
    }
    if (moment_ != moment) {
        moment_ = moment;
        emit momentChanged();
    }
}

// As many frames as the movement needs, and none without it.
void SpeedCurve::pace() {
    const auto& knots = line_.knots();
    // All of it at nothing, from edge to edge: it would slide and nobody would know.
    const bool flat = !knots.empty() && xOf(knots.front().at) < clear_ &&
                      std::ranges::all_of(knots, [](const auto& knot) { return knot.total == 0; });
    const bool gone = knots.empty() || xOf(knots.back().at) < clear_;
    if (!onScreen() || ((gone || flat) && scale_ == scale_wanted_)) {
        motion_.stop();
        beat_ = 0;
        return;
    }
    int beat = kStep;
    if (sliding_) {
        const double pixels = perSecond() * window()->effectiveDevicePixelRatio();
        beat = scale_ != scale_wanted_
                   ? kQuickest
                   : std::clamp(static_cast<int>(1000 * kSlide / pixels), kQuickest, kSlowest);
    }
    if (beat_ != beat || !motion_.isActive()) {
        beat_ = beat;
        motion_.start(std::chrono::milliseconds(beat), Qt::PreciseTimer, this);
    }
}

void SpeedCurve::timerEvent(QTimerEvent* event) {
    if (event->id() != motion_.id()) {
        QQuickItem::timerEvent(event);
        return;
    }
    lookAgain();
}

void SpeedCurve::geometryChange(const QRectF& now, const QRectF& before) {
    QQuickItem::geometryChange(now, before);
    if (now.size() != before.size()) {
        lookAgain();
    }
}

void SpeedCurve::itemChange(ItemChange change, const ItemChangeData& value) {
    if (change == ItemSceneChange) {
        if (window()) {
            window()->removeEventFilter(this);
        }
        if (value.window) {
            value.window->installEventFilter(this);
        }
    }
    QQuickItem::itemChange(change, value);
    if (change == ItemVisibleHasChanged || change == ItemDevicePixelRatioHasChanged ||
        change == ItemSceneChange) {
        lookAgain();
    }
}

// Shown, minimised or sent to the tray.
bool SpeedCurve::eventFilter(QObject* watched, QEvent* event) {
    if (watched == window() && (event->type() == QEvent::Expose || event->type() == QEvent::Hide) &&
        onScreen() != motion_.isActive()) {
        QMetaObject::invokeMethod(this, &SpeedCurve::lookAgain, Qt::QueuedConnection);
    }
    return QQuickItem::eventFilter(watched, event);
}

QSGNode* SpeedCurve::updatePaintNode(QSGNode* old, UpdatePaintNodeData*) {
    if (width() <= 0 || height() <= 0) {
        delete old;
        line_changed_ = true;
        return nullptr;
    }
    const qreal ratio = window()->effectiveDevicePixelRatio();
    // Without a graphics card there are no shaders: a picture of the same.
    if (window()->rendererInterface()->graphicsApi() == QSGRendererInterface::Software) {
        auto* node = static_cast<QSGImageNode*>(old);
        if (!node) {
            node = window()->createImageNode();
            node->setOwnsTexture(true);
        }
        node->setTexture(window()->createTextureFromImage(painted(ratio)));
        node->setRect(boundingRect());
        return node;
    }

    auto* node = static_cast<CurveNode*>(old);
    if (!node) {
        node = new CurveNode;
        line_changed_ = true;
    }
    if (line_changed_) {
        node->setLine(line_);
        line_changed_ = false;
    }
    const auto real = [](double value) { return static_cast<float>(value); };
    const qreal limit = std::round(yOf(limit_) * ratio) / ratio;
    node->material.uniforms = {
        .box = {real(width()), real(height()), real(1 / ratio), 1},
        .motion = {real(end_), real(perSecond()),
                   real(std::max(1.0, foot() - top_room_) / std::exp(scale_)), real(kInterval)},
        .look = {real(clear_), real(fade_), real(top_room_), real(stroke_)},
        .light = {real(body_), real(glow_), limit_ > 0 ? real(limit) : -100, 0},
        .tone = vector(tone_),
        .second = vector(second_),
        .limitTone = vector(limit_tone_)};
    node->markDirty(QSGNode::DirtyMaterial);
    return node;
}

QImage SpeedCurve::painted(qreal ratio) const {
    QImage image((QSizeF(width(), height()) * ratio).toSize().expandedTo({1, 1}),
                 QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(ratio);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);

    const auto toned = [](QColor colour, double strength) {
        colour.setAlphaF(static_cast<float>(std::clamp(colour.alphaF() * strength, 0.0, 1.0)));
        return colour;
    };
    QLinearGradient own_body(0, top_room_, 0, foot());
    own_body.setColorAt(0, toned(tone_, body_));
    own_body.setColorAt(0.85, toned(tone_, body_ * 0.29));
    own_body.setColorAt(1, toned(tone_, 0));

    const qreal pixel = 1 / ratio;
    QPolygonF own;
    QPolygonF whole;
    const auto draw = [&] {
        if (own.size() > 1) {
            const auto line = [&painter](const QPolygonF& points, const QColor& colour,
                                         qreal width) {
                painter.setPen(QPen(colour, width, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
                painter.setBrush(Qt::NoBrush);
                painter.drawPolyline(points);
            };
            painter.setPen(Qt::NoPen);
            if (body_ > 0) {
                auto lent = whole;
                std::ranges::for_each(own.crbegin(), own.crend(),
                                      [&lent](const QPointF& point) { lent << point; });
                painter.setBrush(toned(second_, body_ * 0.5));
                painter.drawPolygon(lent);
                auto body = own;
                body << QPointF(own.last().x(), foot()) << QPointF(own.first().x(), foot());
                painter.setBrush(own_body);
                painter.drawPolygon(body);
            }
            // JDownloader's line, only where it adds something.
            QPolygonF above;
            for (qsizetype i = 0; i <= whole.size(); ++i) {
                if (i < whole.size() && own.at(i).y() - whole.at(i).y() > 1) {
                    above << whole.at(i);
                } else if (!above.isEmpty()) {
                    line(above, second_, stroke_ * 0.85);
                    above.clear();
                }
            }
            line(own, tone_, stroke_);
        }
        own.clear();
        whole.clear();
    };
    std::vector<std::pair<qreal, double>> fainter; // the columns that are not whole
    for (qreal x = std::max<qreal>(0, clear_); x <= width(); x += pixel) {
        const auto point = line_.at(timeAt(x), end_);
        if (!point) {
            draw();
            continue;
        }
        own << QPointF(x, yOf(point->native));
        whole << QPointF(x, yOf(point->total));
        if (point->presence < 1) {
            fainter.emplace_back(x, point->presence);
        }
    }
    draw();
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
    for (const auto& [x, presence] : fainter) {
        painter.fillRect(QRectF(x - pixel / 2, 0, pixel, height()),
                         QColor::fromRgbF(0, 0, 0, static_cast<float>(presence)));
    }
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    if (limit_ > 0) {
        for (qreal x = 0; x < width(); x += 9) {
            painter.fillRect(QRectF(x, std::round(yOf(limit_) * ratio) / ratio, 5, 1.4),
                             limit_tone_);
        }
    }
    painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
    QLinearGradient appears(clear_, 0, clear_ + std::max<qreal>(pixel, fade_), 0);
    appears.setColorAt(0, Qt::transparent);
    appears.setColorAt(0.5, QColor(0, 0, 0, 128));
    appears.setColorAt(1, Qt::black);
    painter.fillRect(QRectF(0, 0, width(), height()), appears);
    return image;
}

} // namespace animehub::app
