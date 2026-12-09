#include "ActivityStrip.h"
#include "Theme.h"
#include "RoundedBox.h"
#include "Ui.h"
#include <QAccessible>
#include <QEvent>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>
#include "putgd/strings/history.h"

namespace putgd::Ui {
namespace {
constexpr qreal pi = 3.141592653589793;
// One sweep of the track: a long dash, then a short one chasing it out.
constexpr qreal sweepSeconds = 2.1;
// The orbit turns once in this time while its arc breathes over breathSeconds.
constexpr qreal turnSeconds = 1.25, breathSeconds = 1.9;
constexpr qreal openSeconds = 0.22, closeSeconds = 0.26;
qreal clamp01(qreal v) { return std::clamp<qreal>(v, 0, 1); }
qreal easeInOut(qreal v) { v = clamp01(v); return v < 0.5 ? 4 * v * v * v : 1 - std::pow(-2 * v + 2, 3) / 2; }
qreal easeOut(qreal v) { v = clamp01(v); return 1 - std::pow(1 - v, 3); }
// A dash's ends as fractions of the track at phase u (0..1 of a sweep).
struct Dash { qreal tail, head; };
Dash dash(qreal u, qreal headFrom, qreal headFor, qreal tailFrom, qreal tailFor) {
    return {easeInOut((u - tailFrom) / tailFor), easeInOut((u - headFrom) / headFor)};
}
}

ActivityStrip::ActivityStrip(QWidget* parent) : QWidget(parent) {
    setObjectName("activityStrip");
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    frame_.setTimerType(Qt::PreciseTimer);
    frame_.setInterval(16);
    connect(&frame_, &QTimer::timeout, this, &ActivityStrip::tick);
    clock_.start();
    setFixedHeight(0);
    hide();
}

bool ActivityStrip::animated() const { return motionAllowed(this); }

qreal ActivityStrip::now() const { return clock_.nsecsElapsed() / 1e9; }

// A catalog or frame render pins the motion with the uiActivityClock property: seconds since start.
qreal ActivityStrip::elapsed() const {
    const auto pinned = property("uiActivityClock");
    return pinned.isValid() ? pinned.toDouble() : now() - startedAt_;
}

qreal ActivityStrip::revealed() const {
    if (revealFor_ <= 0 || property("uiActivityClock").isValid()) return revealTo_;
    const qreal t = clamp01((now() - revealAt_) / revealFor_);
    return revealFrom_ + (revealTo_ - revealFrom_) * easeOut(t);
}

void ActivityStrip::retarget(qreal target, qreal duration) {
    const qreal current = isVisible() ? revealed() : 0;
    revealFrom_ = current;revealTo_ = target;revealAt_ = now();
    // A reversal mid-way takes only the share of the time its distance needs.
    revealFor_ = animated() && isVisible() ? duration * std::abs(target - current) : 0;
}

int ActivityStrip::fullHeight() const {
    // The card: a line of body text over the track, then the gap to the next section.
    const int row = std::max(lineHeight(Type::body), scaled(Metric::icon));
    return space(Space::m) + row + space(Space::s) + 2 + std::max(3, scaled(3)) + space(Space::m) + space(Space::xl);
}

// The open height; the strip sets its own height while it opens and closes.
QSize ActivityStrip::sizeHint() const { return {scaled(240), fullHeight()}; }
QSize ActivityStrip::minimumSizeHint() const { return {0, 0}; }

void ActivityStrip::start(const QString& text) {
    const bool changed = text != text_;
    text_ = text;
    setAccessibleName(text);
    setAccessibleDescription(putgd::strings::history::activity_strip::in_progress());
    if (!active_) {
        // Reopened while it closes, the motion carries on from where it is.
        if (!isVisible() || revealed() <= 0) startedAt_ = now();
        active_ = true;
        show();
        retarget(1, openSeconds);
        // Under a hidden page the timer waits for showEvent.
        if (isVisible() && !frame_.isActive()) frame_.start();
        tick();
    } else {
        // Motion turned back on while it runs: the frames start again.
        if (isVisible() && animated() && !frame_.isActive()) frame_.start();
        if (changed) update();
    }
    if (changed) {
        QAccessibleEvent event(this, QAccessible::NameChanged);
        QAccessible::updateAccessibility(&event);
    }
}

void ActivityStrip::stop(bool immediately) {
    // A strip already closing still goes at once when asked.
    if (!active_ && !immediately) return;
    active_ = false;
    retarget(0, closeSeconds);
    if (immediately || revealFor_ <= 0) {
        // Nothing to watch: gone at once, without a frame later.
        frame_.stop();setFixedHeight(0);hide();
        return;
    }
    if (!frame_.isActive()) frame_.start();
}

QJsonObject ActivityStrip::state() const {
    return {{"active", active_}, {"text", active_ ? text_ : QString()}, {"visible", isVisible() && height() > 0}};
}

void ActivityStrip::tick() {
    const qreal shown = revealed();
    const int height = int(std::lround(fullHeight() * shown));
    if (height != this->height()) setFixedHeight(height);
    if (!active_ && shown <= 0) { frame_.stop();setFixedHeight(0);hide();return; }
    // Motion turned off mid-way: settle where it was going, and a still frame needs no timer.
    if (!animated()) {
        if (!active_) { frame_.stop();setFixedHeight(0);hide();return; }
        if (shown < revealTo_) { revealFrom_ = revealTo_;revealFor_ = 0;setFixedHeight(fullHeight()); }
        frame_.stop();
    }
    update();
}

void ActivityStrip::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (active_ || revealed() > 0) frame_.start();
}

void ActivityStrip::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    frame_.stop();
    // Hidden with its page: a stopped strip is gone, a running one opens again when shown.
    if (!active_) { revealFrom_ = revealTo_ = 0;revealFor_ = 0;setFixedHeight(0); }
    else { revealFrom_ = revealTo_ = 1;revealFor_ = 0;setFixedHeight(fullHeight()); }
}

void ActivityStrip::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) {
        updateGeometry();tick();
        // A style that animates again restarts a running strip's frames.
        if (active_ && isVisible() && animated() && !frame_.isActive()) frame_.start();
    }
}

void ActivityStrip::paintEvent(QPaintEvent*) {
    const qreal shown = revealed();
    if (shown <= 0) return;
    const auto& c = Theme::current();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setOpacity(easeOut(shown));
    const qreal t = elapsed();
    const bool moving = animated();
    // The card keeps its full size and is uncovered from the top as the strip opens.
    const qreal cardHeight = fullHeight() - space(Space::xl);
    const QRectF card(0, 0, width(), cardHeight);
    p.setClipRect(QRectF(0, 0, width(), height()));
    paintRoundedBox(&p, card, Ui::mix(Theme::preferenceCard(), c.accent, Theme::scheme() == Theme::Scheme::Dark ? 0.045 : 0.035), Theme::preferenceBorder(), Metric::containerRadius);

    const qreal inset = space(Space::l);
    const qreal row = std::max(lineHeight(Type::body), scaled(Metric::icon));
    const qreal rowTop = space(Space::m);
    // The orbit: a faint ring with a gold arc that turns and breathes.
    const qreal box = scaled(Metric::icon), diameter = box * 0.72, stroke = std::max<qreal>(1.75, scaled(2));
    const QRectF ring(inset + (box - diameter) / 2, rowTop + (row - diameter) / 2, diameter, diameter);
    QColor ringTrack = c.accent;ringTrack.setAlphaF(0.22);
    p.setPen(QPen(ringTrack, stroke, Qt::SolidLine, Qt::RoundCap));p.setBrush(Qt::NoBrush);
    p.drawEllipse(ring);
    const qreal breath = moving ? (1 - std::cos(2 * pi * t / breathSeconds)) / 2 : 0.6;
    const qreal span = 40 + 200 * breath;
    const qreal turn = moving ? -360 * std::fmod(t / turnSeconds, 1.0) : 90;
    p.setPen(QPen(c.accent, stroke, Qt::SolidLine, Qt::RoundCap));
    p.drawArc(ring, int(std::lround((turn + 90) * 16)), int(std::lround(-span * 16)));

    // The words, in the page's body type.
    const qreal textLeft = inset + box + space(Space::s);
    paintText(p, QRectF(textLeft, rowTop, width() - textLeft - inset, row), text_, c.text, Ui::font(Type::body));

    // The track and its gold dashes, rounded at both ends.
    const qreal trackHeight = std::max(3, scaled(3));
    const QRectF track(inset, rowTop + row + space(Space::s) + 2, width() - 2 * inset, trackHeight);
    QColor trackColor = c.accent;trackColor.setAlphaF(Theme::scheme() == Theme::Scheme::Dark ? 0.16 : 0.18);
    // The track and dashes move by fractions of a pixel, so they are filled unsnapped.
    p.fillPath(roundedPath(track, trackHeight / 2), trackColor);
    const auto bar = [&](qreal tail, qreal head) {
        const qreal left = track.left() + track.width() * clamp01(tail), right = track.left() + track.width() * clamp01(head);
        if (right - left < 0.5) return;
        // Never thinner than round: a dash entering or leaving keeps its caps.
        const qreal w = std::max(right - left, trackHeight);
        // max/min, not clamp: a track narrower than one cap would invert clamp's bounds.
        const qreal x = std::max(track.left(), std::min(left, track.right() - w));
        p.fillPath(roundedPath(QRectF(x, track.top(), w, trackHeight), trackHeight / 2), c.accent);
    };
    if (!moving) { bar(0.35, 0.65);return; }
    const qreal u = std::fmod(std::max<qreal>(0, t) / sweepSeconds, 1.0);
    const auto first = dash(u, 0.00, 0.56, 0.16, 0.58), second = dash(u, 0.52, 0.40, 0.66, 0.34);
    bar(first.tail, first.head);
    bar(second.tail, second.head);
}
}
