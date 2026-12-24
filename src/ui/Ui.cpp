#include "Ui.h"
#include "IconArt.h"
#include <limits>
#include <QAccessibleWidget>
#include <QAccessible>
#include <QClipboard>
#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QBoxLayout>
#include <QComboBox>
#include <QCursor>
#include <QEvent>
#include <QDynamicPropertyChangeEvent>
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QRawFont>
#include <QtMath>
#include <QHash>
#include <QIconEngine>
#include <QKeyEvent>
#include <QScreen>
#include <QGuiApplication>
#include <QLabel>
#include <QLibraryInfo>
#include <QVersionNumber>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QFrame>
#include <QFormLayout>
#include <QGridLayout>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QScrollBar>
#include <QScrollArea>
#include <QShowEvent>
#include <QTimer>
#include <QSlider>
#include <QStyleFactory>
#include <QStyleOption>
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
#include <QAccessibilityHints>
#include <QStyleHints>
#endif
#include <QStyledItemDelegate>
#include <QTextEdit>
#include <QTextDocument>
#include <QTextLayout>
#include <QToolButton>
#include <QToolTip>
#include <QWindow>
#include <algorithm>
#include <memory>
#include <cmath>
#include <QCheckBox>
#include <QStyleOptionComboBox>
#include <QHeaderView>
#include <QResizeEvent>
#include <QHBoxLayout>
#include <QPointer>
#include <QPalette>
#include <QStyle>
#include <QWheelEvent>
#include <QSet>
#include <QAbstractItemModel>
#include <QDir>
#include <QImage>
#include <QTemporaryDir>
#include <utility>
#include <functional>
#include "putgd/strings/history.h"
#include "putgd/strings/settings.h"
#include "putgd/strings/ui.h"

namespace putgd::Ui {
QString separatedLines(QStringList segments, const QFont& font, int width) {
    const QFontMetrics metrics(font);
    const QString separator = "<span style=\"color:" + Theme::current().textSecondary.name() + "\"> · </span>";
    QStringList lines;
    QString line, plainLine;
    for (const auto& segment : segments) {
        QTextDocument document;
        document.setHtml(segment);
        const auto plain = document.toPlainText();
        if (plain.isEmpty()) continue;
        const auto joined = plainLine.isEmpty() ? plain : plainLine + " · " + plain;
        if (!plainLine.isEmpty() && metrics.horizontalAdvance(joined) > qMax(0, width)) {
            lines.append(line);
            line.clear();
            plainLine.clear();
        }
        if (!line.isEmpty()) { line += separator; plainLine += " · "; }
        line += segment;
        plainLine += plain;
    }
    if (!line.isEmpty()) lines.append(line);
    return lines.join("<br>");
}

namespace {
QString& uiFamilyName() { static QString name; return name; }
QString& monoFamilyName() { static QString name; return name; }
const Theme::Palette& t() { return Theme::current(); }
QString role(const QWidget* widget) { return widget ? widget->property("visualRole").toString() : QString(); }
bool compactControl(const QWidget* widget) { return widget && widget->property("uiDensity") == "compact"; }
qreal controlRadius(const QWidget* widget) { return compactControl(widget) ? scaled(Metric::compactRadius) : Metric::radius; }
bool flushButton(const QWidget* widget) { return widget && (role(widget) == "quiet" || role(widget) == "link" || role(widget) == "textAction") && widget->property("uiFlush").toBool(); }
bool progressAnimationEnabled(const QWidget* widget, const QStyleOption* option = nullptr) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    if (QGuiApplication::styleHints()->accessibility()->motionPreference() == Qt::MotionPreference::ReducedMotion) return false;
#endif
    return (widget ? widget->style() : QApplication::style())->styleHint(QStyle::SH_Widget_Animate, option, widget);
}
bool keyboardState(const QStyleOption* option) {
    return (option->state & QStyle::State_HasFocus) && (option->state & QStyle::State_KeyboardFocusChange);
}
// A disabled control marked as a locked value (setLocked), or the editor
// inside one (an editable combo box's or a spin box's line edit).
bool lockedLook(const QStyleOption* option, const QWidget* widget) {
    if (option->state & QStyle::State_Enabled) return false;
    return isLocked(widget) || (widget && (qobject_cast<const QComboBox*>(widget->parentWidget()) || qobject_cast<const QAbstractSpinBox*>(widget->parentWidget())) && isLocked(widget->parentWidget()));
}
void rounded(QPainter* p, const QRectF& rect, const QColor& fill, const QColor& stroke = {}, qreal radius = Metric::radius, qreal width = 1, unsigned corners = AllCorners) {
    paintRoundedBox(p, rect, fill, stroke, radius, width, corners);
}
unsigned sides(bool left, bool right) { return (left ? LeftCorners : 0u) | (right ? RightCorners : 0u); }
// A text field's frame: raised fill, the 3:1 control outline (the quiet
// border once disabled), a stronger stroke on hover, an accent stroke while
// focused, or the danger stroke when the field is invalid.
void field(QPainter* p, const QRectF& rect, const QStyleOption* option, const QWidget* widget, bool focused, bool squareRight = false, bool squareLeft = false) {
    const bool enabled = option->state & QStyle::State_Enabled;
    const bool locked = lockedLook(option, widget);
    QColor stroke = enabled ? controlOutline() : locked ? t().borderStrong : controlStroke();
    if (Theme::scheme() == Theme::Scheme::Light && enabled && widget && widget->property("uiFullWidth").toBool())
        stroke = t().textMuted.lighter(135);
    if (widget && widget->property("invalid").toBool()) stroke = t().danger;
    else if (focused && enabled) stroke = t().accent;
    else if (enabled && (option->state & QStyle::State_MouseOver)) stroke = t().textMuted;
    // A locked value has no fill of its own: a read-only frame on the page.
    rounded(p, rect, enabled ? t().surfaceRaised : locked ? QColor() : t().surface, stroke, controlRadius(widget), 1, sides(!squareLeft, !squareRight));
}
struct Look {
    QColor fill, stroke, text;
    bool underline = false;
};
// The colours of a button in its role and state.
Look buttonLook(const QString& roleName, const QStyleOption* option, bool flat, const QWidget* widget = nullptr) {
    const auto& c = t();
    const bool enabled = option->state & QStyle::State_Enabled;
    // A button that states a fact (Default) rather than offering an action.
    if (lockedLook(option, widget)) {
        Look look;
        look.stroke = c.borderStrong;
        look.text = c.textMuted;
        return look;
    }
    const bool hover = enabled && (option->state & QStyle::State_MouseOver);
    const bool down = enabled && (option->state & QStyle::State_Sunken);
    const bool on = (option->state & QStyle::State_On) && !(widget && widget->property("uiDisclosure").toBool());
    Look look;
    if (roleName == "textAction") {
        look.text = enabled ? c.text : c.textDisabled;
        look.underline = enabled;
    } else if (roleName == "link" || roleName == "version") {
        look.text = enabled ? (roleName == "version" ? (hover ? c.textSecondary : c.textMuted) : c.link) : c.textDisabled;
        look.underline = hover;
    } else if (roleName == "primary") {
        look.fill = enabled ? (down ? c.textSecondary : hover ? c.primaryHover : c.primary) : c.surfaceRaised;
        look.text = enabled ? c.bg : c.textDisabled;
    } else if (roleName == "lead") {
        look.fill = !enabled ? c.surfaceRaised : down ? c.selected : hover ? mix(c.lead, c.selected, 0.35) : c.lead;
        look.stroke = enabled ? c.leadOutline : controlStroke();
        look.text = enabled ? c.text : c.textDisabled;
    } else if (roleName == "danger") {
        look.fill = enabled ? (down || hover ? c.dangerSurface : c.surfaceRaised) : c.surface;
        look.stroke = enabled ? c.danger : controlStroke();
        look.text = enabled ? (hover ? c.dangerHover : c.danger) : c.textDisabled;
    } else if (roleName == "info" || roleName == "quiet" || flat) {
        look.fill = down || on ? c.selected : hover ? mix(c.surface, c.surfaceRaised, 0.8) : QColor(Qt::transparent);
        look.text = enabled ? (on ? c.text : c.textSecondary) : c.textDisabled;
        // uiAccentWhenOn: a toggle whose on state must read from the button itself (a page's Encrypt) carries an
        // accent tint and outline while on, unlike the plain selected fill.
        if (on && enabled && widget && widget->property("uiAccentWhenOn").toBool()) { look.fill = mix(c.selected, c.accent, down ? 0.30 : hover ? 0.26 : 0.20); look.stroke = mix(c.borderStrong, c.accent, 0.70); }
        if (widget && widget->property("uiOnMedia").toBool()) {
            look.fill = down || on || hover ? QColor(255, 255, 255, down ? 20 : 12) : QColor(Qt::transparent);
            look.text = Theme::onMedia();
            if (!enabled) look.text.setAlpha(128);
        }
    } else {
        look.fill = !enabled ? mix(c.surface, c.surfaceRaised, 0.5) : down || on ? c.selected : hover ? mix(c.surfaceRaised, c.selected, 0.6) : c.surfaceRaised;
        look.stroke = on ? mix(c.borderStrong, c.selected, 0.45) : controlStroke();
        look.text = enabled ? c.text : c.textDisabled;
    }
    if (!enabled) {
        look.fill = QColor(Qt::transparent);
        look.stroke = roleName == "quiet" || roleName == "link" || roleName == "info" || flat ? QColor() : c.border;
    }
    return look;
}
QString buttonRole(const QWidget* widget, const QStyleOption* option) {
    auto value = role(widget);
    if (value.isEmpty()) {
        if (const auto* button = qobject_cast<const QPushButton*>(widget); button && button->isFlat()) value = "quiet";
        if (option->state & QStyle::State_AutoRaise) value = "quiet";
    }
    return value;
}
QFont buttonFont(const QWidget* widget, const QStyleOption* option) {
    const auto name = buttonRole(widget, option);
    auto f = name == "textAction" ? font(Type::body) : compactControl(widget) ? font(Type::technical) : widget ? widget->font() : QApplication::font();
    const bool selected = (option->state & QStyle::State_On) && widget
        && (widget->property("uiNavRow").toBool() || qobject_cast<SegmentTrack*>(widget->parentWidget()));
    const bool activeTextAction = name == "textAction" && (option->state & QStyle::State_Enabled)
        && (option->state & (QStyle::State_MouseOver | QStyle::State_Sunken));
    f.setWeight(widget && widget->property("uiStrong").toBool() ? QFont::DemiBold : activeTextAction || (!compactControl(widget) && (name == "primary" || name == "lead" || selected)) ? QFont::Medium : QFont::Normal);
    return f;
}
QPixmap tinted(const QPixmap& source, const QColor& colour) {
    QPixmap result(source.size());
    result.setDevicePixelRatio(source.devicePixelRatio());
    result.fill(Qt::transparent);
    QPainter p(&result);
    p.drawPixmap(0, 0, source);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.fillRect(result.rect(), colour);
    return result;
}
qreal dpr(const QWidget* widget) { return widget ? widget->devicePixelRatioF() : qApp->devicePixelRatio(); }
void check(QPainter* p, const QRectF& box, const QStyleOption* option, bool keyboard, bool locked = false) {
    const auto& c = t();
    const bool enabled = option->state & QStyle::State_Enabled;
    const bool on = option->state & QStyle::State_On, partial = option->state & QStyle::State_NoChange;
    // Checked stays visibly checked when disabled: a muted fill with the tick.
    QColor fill = on || partial ? (enabled ? (Theme::scheme() == Theme::Scheme::Dark ? c.textSecondary : c.text) : c.textMuted) : (enabled ? c.surfaceRaised : locked ? QColor(Qt::transparent) : c.surface);
    QColor stroke = keyboard ? c.accent : on || partial ? fill : enabled ? c.controlOutline : locked ? c.textMuted : c.textDisabled;
    rounded(p, box, fill, stroke, 4, keyboard ? 1.5 : 1);
    if (!on && !partial) return;
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(QPen(c.bg, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const qreal s = box.width() / 17.0;
    if (partial) p->drawLine(QPointF(box.left() + 4.5 * s, box.center().y()), QPointF(box.right() - 4.5 * s, box.center().y()));
    else {
        QPainterPath tick;
        tick.moveTo(box.left() + 4 * s, box.top() + 8.8 * s);
        tick.lineTo(box.left() + 7.2 * s, box.top() + 12 * s);
        tick.lineTo(box.left() + 13 * s, box.top() + 5.5 * s);
        p->drawPath(tick);
    }
    p->restore();
}
void radio(QPainter* p, const QRectF& box, const QStyleOption* option, bool keyboard, bool locked = false) {
    const auto& c = t();
    const bool enabled = option->state & QStyle::State_Enabled, on = option->state & QStyle::State_On;
    // A circle is a box rounded by half its side: the same ring as every outline.
    const QRectF circle = pixelSnapped(p, box.adjusted(0.25, 0.25, -0.25, -0.25));
    rounded(p, circle, enabled ? c.surfaceRaised : locked ? QColor() : c.surface, keyboard ? c.accent : on && enabled ? c.text : enabled ? c.controlOutline : locked ? c.textMuted : c.textDisabled, circle.width() / 2, keyboard ? 1.5 : 1);
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    if (on) {
        p->setPen(Qt::NoPen);
        p->setBrush(enabled ? c.text : c.textMuted);
        p->drawEllipse(circle.center(), (box.width() - 1.5) * 0.25, (box.width() - 1.5) * 0.25);
    }
    p->restore();
}
// Chrome glyphs from paths on a 20-unit grid.
class ChromeIcon final : public QIconEngine {
public:
    explicit ChromeIcon(QString name) : name_(std::move(name)) {}
    QIconEngine* clone() const override { return new ChromeIcon(name_); }
    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override {
        paintChromeGlyph(*painter, rect, name_, mode == QIcon::Disabled ? t().textDisabled : mode == QIcon::Selected ? t().iconSelected : t().icon);
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override { return scaledPixmap(size, mode, state, 1.0); }
    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
        QPixmap pixmap(size * scale);
        pixmap.setDevicePixelRatio(scale);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        paint(&painter, QRect(QPoint(), size), mode, state);
        return pixmap;
    }
private:
    QString name_;
};
}

qreal opticalBaseline(const QFontMetricsF& metrics, const QString& text, qreal centre) {
    // Centre the font's capital height, not each string's own ink: labels
    // side by side then share one baseline whether or not they have
    // descenders ("Capture window" beside "Record screen"), and still sit
    // optically in the middle whatever the platform font padding. Editable
    // text keeps Qt's own metrics; this is for painted labels only.
    if (text.trimmed().isEmpty()) return centre + (metrics.ascent() - metrics.descent()) / 2;
    const qreal cap = metrics.capHeight() > 0 ? metrics.capHeight() : metrics.tightBoundingRect(QStringLiteral("H")).height();
    return centre + cap / 2;
}
qreal textScale() {
    // Pixel sizes do not follow the desktop's text size, so the language
    // scales them by it explicitly: the desktop's general font against the
    // 14 px design body (never below 1, at most 2). PUTGD_TEXT_SCALE overrides
    // it for tests. Device pixel ratio is separate and handled by Qt.
    static const qreal scale = [] {
        bool ok = false;
        const qreal forced = qEnvironmentVariable("PUTGD_TEXT_SCALE").toDouble(&ok);
        if (ok && forced > 0) return std::clamp(forced, 0.5, 3.0);
        const auto system = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
        qreal pixels = system.pixelSize() > 0 ? system.pixelSize() : system.pointSizeF() * 96.0 / 72.0;
        // Desktop defaults are 10-11 pt (13-15 px); only a larger text size scales.
        return std::clamp(pixels / 14.666, 1.0, 2.0);
    }();
    return scale;
}
namespace {
qreal& installedBody() { static qreal pixels = 0; return pixels; }
qreal pixelsOf(const QFont& f) { return f.pixelSize() > 0 ? f.pixelSize() : f.pointSizeF() * 96.0 / 72.0; }
}
// An application font made larger after install (the recording and editor
// large-text contracts set one) scales the painted type with it.
qreal applicationScale() {
    if (installedBody() <= 0 || !qApp) return 1.0;
    return std::clamp(pixelsOf(QApplication::font()) / installedBody(), 0.75, 3.0);
}
int space(Space value) { return int(std::lround(static_cast<int>(value) * std::min(textScale() * applicationScale(), qreal(1.15)))); }
int lineHeight(int pixels) {
    const int line = pixels == Type::caption ? Type::captionLine : pixels == Type::section ? Type::sectionLine : pixels == Type::page ? Type::pageLine : Type::bodyLine;
    const qreal scale = textScale() * applicationScale();
    return int(std::lround(line * ((pixels == Type::section || pixels == Type::page || pixels == Type::compactPage) ? 1 + (scale - 1) * 0.6 : scale)));
}
int scaled(int pixels) { return int(std::lround(pixels * textScale() * applicationScale())); }
int railWidth() {
    const QFontMetrics metrics(labelFont(true));
    int text = 0;
    // The History and Settings rails' labels, from the entries those windows show.
    namespace history = putgd::strings::history::window;
    namespace settings = putgd::strings::settings::settings_window;
    for (const auto& name : {history::all_items(), history::images(), history::recordings(), history::other_files(), history::failed_uploads(),
                             settings::page_general(), settings::page_capture(), settings::save_share(), settings::page_text(), settings::hotkeys(),
                             settings::page_advanced()})
        text = std::max(text, metrics.horizontalAdvance(name));
    const int natural = 2 * space(Space::l) + 2 * space(Space::m) + scaled(Metric::icon) + space(Space::s) + text;
    return std::clamp(natural, Metric::sidebar, Metric::sidebar + 2 * space(Space::xl));
}
QString uiFamily() { return uiFamilyName().isEmpty() ? QApplication::font().family() : uiFamilyName(); }
QString monoFamily() { return monoFamilyName().isEmpty() ? QFontDatabase::systemFont(QFontDatabase::FixedFont).family() : monoFamilyName(); }
void setFamilies(const QString& ui, const QString& mono) {
    const bool first = uiFamilyName().isEmpty();
    uiFamilyName() = ui;
    monoFamilyName() = mono;
    // Fonts registered after install: adopt the family, keep the size in use.
    if (first && qApp && qApp->property("putgdUiStyle").toBool()) {
        QFont f = QApplication::font();
        f.setFamilies({ui});
        QApplication::setFont(f);
    }
}
QFont font(int pixels, bool strong) {
    QFont f(uiFamily());
    const qreal scale = textScale() * applicationScale();
    const bool heading = pixels == Type::section || pixels == Type::page || pixels == Type::compactPage;
    f.setPixelSize(heading ? int(std::lround(pixels * (1 + (scale - 1) * 0.6))) : scaled(pixels));
    if (pixels == Type::page || pixels == Type::compactPage) f.setLetterSpacing(QFont::AbsoluteSpacing, -0.2);
    f.setWeight(strong && pixels != Type::caption ? QFont::DemiBold : QFont::Normal);
    return f;
}
QFont labelFont(bool selected) {
    auto f = font(Type::label);
    f.setWeight(selected ? QFont::Medium : QFont::Normal);
    return f;
}
QFont monoFont(int pixels) {
    QFont f(monoFamily());
    f.setPixelSize(scaled(pixels));
    return f;
}
namespace {
QString colorEmojiFamily() {
    static const QString cached = []() -> QString {
        const QFont probe(QStringLiteral("emoji"));
        const auto family = QFontInfo(probe).family();
        if (family.isEmpty()) return {};
        const auto raw = QRawFont::fromFont(probe);
        if (!raw.isValid()) return {};
        const bool picture = !raw.fontTable("CBLC").isEmpty() || !raw.fontTable("CPAL").isEmpty()
            || !raw.fontTable("sbix").isEmpty() || !raw.fontTable("SVG ").isEmpty()
            || (raw.fontTable("loca").isEmpty() && raw.fontTable("CFF ").isEmpty() && raw.fontTable("CFF2").isEmpty());
        return picture ? family : QString();
    }();
    return cached;
}
}
QFont withColorEmoji(QFont font) {
    const auto emoji = colorEmojiFamily();
    if (emoji.isEmpty()) return font;
    const auto primary = QFontInfo(font).family();
    auto families = font.families();
    if (families.isEmpty() && !font.family().isEmpty()) families.append(font.family());
    if (!primary.isEmpty() && !families.contains(primary)) families.append(primary);
    if (!families.contains(emoji)) families.append(emoji);
    if (!families.isEmpty()) font.setFamilies(families);
    return font;
}
QColor mix(const QColor& a, const QColor& b, qreal amount) {
    return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * amount, a.greenF() + (b.greenF() - a.greenF()) * amount,
                            a.blueF() + (b.blueF() - a.blueF()) * amount, a.alphaF() + (b.alphaF() - a.alphaF()) * amount);
}
QColor controlStroke() { return mix(t().border, t().borderStrong, 0.35); }
QColor controlOutline() { return t().controlOutline; }
bool keyboardFocus(const QWidget* widget) {
    return widget && widget->hasFocus() && widget->window()->testAttribute(Qt::WA_KeyboardFocusChange);
}
void setLocked(QWidget* widget, bool locked) {
    if (!widget || isLocked(widget) == locked) return;
    widget->setProperty("uiLocked", locked);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->updateGeometry();
    widget->update();
}
bool isLocked(const QWidget* widget) { return widget && widget->property("uiLocked").toBool(); }
QPalette palette() {
    const auto& p = t();
    QPalette palette;
    palette.setColor(QPalette::Window, p.bg);
    palette.setColor(QPalette::WindowText, p.text);
    palette.setColor(QPalette::Base, p.surfaceRaised);
    palette.setColor(QPalette::AlternateBase, p.surface);
    palette.setColor(QPalette::Text, p.text);
    palette.setColor(QPalette::Button, p.surfaceRaised);
    palette.setColor(QPalette::ButtonText, p.text);
    palette.setColor(QPalette::BrightText, p.text);
    palette.setColor(QPalette::Light, p.borderStrong);
    palette.setColor(QPalette::Midlight, p.border);
    palette.setColor(QPalette::Mid, p.border);
    palette.setColor(QPalette::Dark, p.bg);
    palette.setColor(QPalette::Shadow, p.bg);
    palette.setColor(QPalette::Highlight, p.accent);
    palette.setColor(QPalette::HighlightedText, p.onAccent);
    palette.setColor(QPalette::PlaceholderText, p.textMuted);
    palette.setColor(QPalette::Link, p.link);
    palette.setColor(QPalette::LinkVisited, p.link);
    palette.setColor(QPalette::ToolTipBase, p.surfaceRaised);
    palette.setColor(QPalette::ToolTipText, p.text);
    for (const auto role : {QPalette::Text, QPalette::ButtonText, QPalette::WindowText}) palette.setColor(QPalette::Disabled, role, p.textDisabled);
    palette.setColor(QPalette::Disabled, QPalette::Base, p.surface);
    palette.setColor(QPalette::Disabled, QPalette::Highlight, p.selected);
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, p.textMuted);
    return palette;
}
QString tooltipText(const QString& text) {
    // Qt shows a plain-text tooltip on one line however long it is. Breaking
    // the text into lines here leaves sizing and placement to Qt, which places
    // the tip on X11 and anchors it on Wayland, including when it reuses an
    // open tip. Rich text keeps Qt's own wrapping.
    if (text.isEmpty() || Qt::mightBeRichText(text) || !qobject_cast<QApplication*>(QCoreApplication::instance())) return text;
    // The font Style::polish gives the tip label; about 45 characters a line.
    const QFont tipFont = font(Type::metadata);
    const QFontMetricsF fm(tipFont);
    const qreal cap = fm.averageCharWidth() * 45;
    QStringList lines;
    bool changed = false;
    for (const auto& paragraph : text.split(QLatin1Char('\n'))) {
        if (fm.horizontalAdvance(paragraph) <= cap) { lines << paragraph; continue; }
        // Words wrap at spaces; a word longer than a line (a file name) breaks inside it.
        QTextLayout layout(paragraph, tipFont);
        QTextOption option;
        option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layout.setTextOption(option);
        layout.beginLayout();
        for (auto line = layout.createLine(); line.isValid(); line = layout.createLine()) {
            line.setLineWidth(cap);
            QString part = paragraph.mid(line.textStart(), line.textLength());
            while (part.endsWith(QLatin1Char(' '))) part.chop(1);
            lines << part;
        }
        layout.endLayout();
        changed = true;
    }
    return changed ? lines.join(QLatin1Char('\n')) : text;
}
namespace {
// Widget, menu and drop-down list tooltips are shown from a QHelpEvent.
// Showing the wrapped text here, the way QWidget, QMenu and the list's
// delegate would show the original, wraps every such tip in every process
// and leaves the stored text (and accessibility built from it) unchanged.
class TooltipWrap final : public QObject {
public:
    using QObject::QObject;
protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() != QEvent::ToolTip || !watched->isWidgetType()) return false;
        auto* widget = static_cast<QWidget*>(watched);
        const auto* help = static_cast<QHelpEvent*>(event);
        if (auto* menu = qobject_cast<QMenu*>(widget)) {
            // QMenu shows only an explicit action tooltip, not the default one made from its text.
            const auto* action = menu->toolTipsVisible() ? menu->actionAt(help->pos()) : nullptr;
            if (!action) return false;
            // An action with the same texts and no tooltip gives Qt's default one.
            QAction fallback;
            fallback.setText(action->text());
            fallback.setIconText(action->iconText());
            const auto tip = action->toolTip();
            if (tip.isEmpty() || tip == fallback.toolTip()) return false;
            const auto wrapped = tooltipText(tip);
            if (wrapped == tip) return false;
            QToolTip::showText(help->globalPos(), wrapped, menu);
            return true;
        }
        // A drop-down list's rows show their Qt::ToolTipRole text.
        if (auto* view = qobject_cast<QAbstractItemView*>(widget->parentWidget()); view && view->viewport() == widget) {
            const auto* container = view->parentWidget();
            if (!container || !qobject_cast<QComboBox*>(container->parentWidget())) return false;
            const auto index = view->indexAt(help->pos());
            const auto tip = index.data(Qt::ToolTipRole).toString();
            const auto wrapped = tooltipText(tip);
            if (wrapped == tip) return false;
            QToolTip::showText(help->globalPos(), wrapped, widget, view->visualRect(index));
            return true;
        }
        // A tab bar shows its tabs' tooltips; leave it to Qt.
        if (qobject_cast<QTabBar*>(widget)) return false;
        const auto tip = widget->toolTip();
        const auto wrapped = tooltipText(tip);
        if (wrapped == tip) return false;
        QToolTip::showText(help->globalPos(), wrapped, widget, QRect(), widget->toolTipDuration());
        return true;
    }
};
}

void install(QApplication& app) {
    // Once per process: a later call (another window, a test) never resets
    // the application font a caller enlarged, nor the scale it implies.
    if (app.property("putgdUiStyle").toBool()) return;
    app.setProperty("putgdUiStyle", true);
    app.installEventFilter(new TooltipWrap(&app));
    if (!qobject_cast<Style*>(app.style())) app.setStyle(new Style);
    app.setPalette(palette());
    QToolTip::setPalette(palette());
    // An application font already enlarged against the desktop's (a test or a
    // caller) keeps its enlargement; the body size is the base it scales from.
    const qreal enlarged = std::max<qreal>(1.0, pixelsOf(app.font()) / std::max<qreal>(1.0, pixelsOf(QFontDatabase::systemFont(QFontDatabase::GeneralFont))));
    installedBody() = 0;
    if (!uiFamilyName().isEmpty()) {
        QFont f = font(Type::body);
        const int base = f.pixelSize();
        f.setPixelSize(int(std::lround(base * enlarged)));
        app.setFont(f);
        installedBody() = base;
    } else installedBody() = pixelsOf(app.font()) / enlarged;
    QObject::connect(&Theme::Notifier::instance(), &Theme::Notifier::changed, &app, [&app] {
        app.setPalette(palette());
        QToolTip::setPalette(palette());
        for (auto* widget : QApplication::allWidgets()) if (widget->isVisible()) widget->update();
    });
}

void paintChevron(QPainter& p, const QPointF& c, qreal size, Qt::ArrowType direction, const QColor& colour, qreal width) {
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(colour, width > 0 ? width : std::max(qreal(1.5), 1.5 * textScale() * applicationScale()), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    const qreal h = size / 2, q = size / 4;
    QPainterPath path;
    switch (direction) {
    case Qt::UpArrow: path.moveTo(c.x() - h, c.y() + q); path.lineTo(c.x(), c.y() - q); path.lineTo(c.x() + h, c.y() + q); break;
    case Qt::LeftArrow: path.moveTo(c.x() + q, c.y() - h); path.lineTo(c.x() - q, c.y()); path.lineTo(c.x() + q, c.y() + h); break;
    case Qt::RightArrow: path.moveTo(c.x() - q, c.y() - h); path.lineTo(c.x() + q, c.y()); path.lineTo(c.x() - q, c.y() + h); break;
    default: path.moveTo(c.x() - h, c.y() - q); path.lineTo(c.x(), c.y() + q); path.lineTo(c.x() + h, c.y() - q); break;
    }
    p.drawPath(path);
    p.restore();
}
void paintChromeGlyph(QPainter& painter, const QRectF& rect, const QString& name, const QColor& colour) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(rect.topLeft());
    painter.scale(rect.width() / 20.0, rect.height() / 20.0);
    painter.setPen(QPen(colour, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    if (name == "menu") for (int y : {5, 10, 15}) painter.drawLine(QPointF(3, y), QPointF(17, y));
    else if (name == "more") { painter.setPen(Qt::NoPen); painter.setBrush(colour); for (int x : {4, 10, 16}) painter.drawEllipse(QPointF(x, 10), 1.4, 1.4); }
    else if (name == "minimize") painter.drawLine(QPointF(4, 11), QPointF(16, 11));
    else if (name == "maximize") painter.drawPath(roundedPath(QRectF(4, 4, 12, 12), 1.5));
    else if (name == "restore") { painter.drawPath(roundedPath(QRectF(3, 7, 10, 10), 1.5)); painter.drawLine(QPointF(7, 3), QPointF(17, 3)); painter.drawLine(QPointF(17, 3), QPointF(17, 13)); }
    else if (name == "close") { painter.drawLine(QPointF(5, 5), QPointF(15, 15)); painter.drawLine(QPointF(15, 5), QPointF(5, 15)); }
    else if (name == "check") { QPainterPath tick; tick.moveTo(4, 10.5); tick.lineTo(8, 14.5); tick.lineTo(16, 5.5); painter.drawPath(tick); }
    else if (name == "arrow-up" || name == "arrow-down") {
        const bool up = name == "arrow-up";
        const qreal tip = up ? 4 : 16, tail = up ? 16 : 4, wing = up ? 9 : 11;
        painter.drawLine(QPointF(10, tail), QPointF(10, tip));
        QPainterPath head; head.moveTo(5, wing); head.lineTo(10, tip); head.lineTo(15, wing); painter.drawPath(head);
    }
    else if (name == "muted-speaker") {
        QPainterPath speaker; speaker.moveTo(3, 8); speaker.lineTo(6, 8); speaker.lineTo(10, 4); speaker.lineTo(10, 16); speaker.lineTo(6, 12); speaker.lineTo(3, 12); speaker.closeSubpath();
        painter.drawPath(speaker);
        painter.drawLine(QPointF(14, 7), QPointF(18, 13));
        painter.drawLine(QPointF(18, 7), QPointF(14, 13));
    }
    else if (name == "chevron-up") { painter.restore(); paintChevron(painter, rect.center(), rect.width() * 0.5, Qt::UpArrow, colour); return; }
    else if (name == "chevron-down") { painter.restore(); paintChevron(painter, rect.center(), rect.width() * 0.5, Qt::DownArrow, colour); return; }
    else if (name == "chevron-right") { painter.restore(); paintChevron(painter, rect.center(), rect.width() * 0.5, Qt::RightArrow, colour); return; }
    else if (name == "chevron-left") { painter.restore(); paintChevron(painter, rect.center(), rect.width() * 0.5, Qt::LeftArrow, colour); return; }
    painter.restore();
}
QIcon chromeIcon(const QString& name) { return QIcon(new ChromeIcon(name)); }
void paintText(QPainter& p, const QRectF& rect, const QString& text, const QColor& colour, const QFont& f, Qt::Alignment alignment, Qt::TextElideMode elide) {
    p.save();
    p.setFont(f);
    p.setPen(colour);
    const QFontMetricsF metrics(f);
    const auto shown = metrics.elidedText(text, elide, rect.width());
    const qreal width = metrics.horizontalAdvance(shown);
    qreal x = rect.left();
    if (alignment & Qt::AlignHCenter) x = rect.center().x() - width / 2;
    else if (alignment & Qt::AlignRight) x = rect.right() - width;
    qreal baseline = opticalBaseline(metrics, shown, rect.center().y());
    if (alignment & Qt::AlignTop) baseline = rect.top() + metrics.ascent();
    p.drawText(QPointF(x, baseline), shown);
    p.restore();
}
QSize chipSize(const QString& text) {
    const QFontMetrics metrics(font(Type::metadata));
    return {metrics.horizontalAdvance(text) + 2 * scaled(6), metrics.height() + scaled(4)};
}
void paintChip(QPainter& p, const QPointF& topLeft, const QString& text, bool enabled) {
    const QRectF box(topLeft, chipSize(text));
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    paintRoundedBox(&p, box.adjusted(0.5, 0.5, -0.5, -0.5), {}, t().borderStrong, Metric::smallRadius, 1);
    paintText(p, box, text, enabled ? t().textSecondary : t().textDisabled, font(Type::metadata), Qt::AlignCenter);
    p.restore();
}

// ---------------------------------------------------------------- Style
Style::Style() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) { setObjectName(QStringLiteral("putgd")); }

void setMono(QWidget* widget, int pixels) {
    widget->setProperty("uiMonoPixels", pixels);
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
}

void Style::polish(QPalette& palette) { palette = Ui::palette(); }

bool Style::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::ApplicationFontChange) {
        if (auto* widget = qobject_cast<QWidget*>(watched); widget && widget->property("uiEmojiFont").toBool()) {
            widget->setFont(QFont());
            widget->setProperty("uiEmojiFont", {});
            polish(widget);
        }
    }
    if (event->type() == QEvent::DynamicPropertyChange
        && (static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "uiDensity"
            || static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "uiTight")) {
        if (auto* widget = qobject_cast<QWidget*>(watched)) {
            unpolish(widget);
            polish(widget);
            // QToolButton caches its size hint until the style changes.
            QEvent changed(QEvent::StyleChange);
            QCoreApplication::sendEvent(widget, &changed);
            widget->updateGeometry();
            widget->update();
        }
    }
    return QProxyStyle::eventFilter(watched, event);
}

void Style::polish(QWidget* widget) {
    QProxyStyle::polish(widget);
    if (qobject_cast<QAbstractButton*>(widget) || qobject_cast<QComboBox*>(widget)) widget->installEventFilter(this);
    if (qobject_cast<QAbstractButton*>(widget) || qobject_cast<QComboBox*>(widget) || qobject_cast<QAbstractSpinBox*>(widget) || qobject_cast<QTabBar*>(widget)
        || qobject_cast<QScrollBar*>(widget) || qobject_cast<QSlider*>(widget) || qobject_cast<QLineEdit*>(widget))
        widget->setAttribute(Qt::WA_Hover);
    if (auto* button = qobject_cast<QAbstractButton*>(widget)) {
        focusTooltips(button);
        if (!button->icon().isNull()) {
            auto base = button->property("uiIconBase").toSize();
            if (!base.isValid()) {
                base = button->iconSize();
                if (base == QSize(scaled(Metric::icon), scaled(Metric::icon))) base = QSize(Metric::icon, Metric::icon);
                button->setProperty("uiIconBase", base);
            }
            button->setIconSize(QSize(scaled(base.width()), scaled(base.height())));
        }
    }
    // A multi-line field's frame draws its rounded fill; a square viewport fill would notch its corners.
    if (auto* area = qobject_cast<QAbstractScrollArea*>(widget); area && (qobject_cast<QPlainTextEdit*>(widget) || qobject_cast<QTextEdit*>(widget)) && widget->objectName() != "historySummary")
        area->viewport()->setAutoFillBackground(false);
    if (auto* edit = qobject_cast<QLineEdit*>(widget); edit && !edit->property("uiPlaceholderFont").toBool()) {
        edit->setProperty("uiPlaceholderFont", true);
        QObject::connect(edit, &QLineEdit::textChanged, edit, [edit, empty = edit->text().isEmpty()](const QString& text) mutable {
            if (empty == text.isEmpty()) return;
            empty = text.isEmpty();
            edit->style()->polish(edit);
        });
    }
    if (auto* view = qobject_cast<QAbstractItemView*>(widget)) view->viewport()->setAttribute(Qt::WA_Hover);
    if (auto* combo = qobject_cast<QComboBox*>(widget)) {
        // The popup list paints its rows like every other list.
        if (auto* delegate = combo->itemDelegate(); delegate && QByteArray(delegate->metaObject()->className()) == "QComboBoxDelegate")
            combo->setItemDelegate(new QStyledItemDelegate(combo));
        combo->view()->setProperty("uiRowHeight", scaled(32));
    }
    if (QByteArray(widget->metaObject()->className()) == "QTipLabel") {
        // Qt seeds a tip's palette from the desktop's tooltip colours, which
        // need not match the panel PE_PanelTipLabel paints from the tokens.
        widget->setFont(font(Type::metadata));
        widget->setPalette(palette());
    }
    // Type roles: size, weight and colour from the tokens. A role change
    // re-polishes (Ui::role), as does a scheme switch.
    const auto name = role(widget);
    if (qobject_cast<QAbstractButton*>(widget) && (name == "link" || name == "version")) widget->setMinimumHeight(std::max(32, widget->minimumHeight()));
    const auto tone = widget->property("feedbackTone").toString();
    const auto binding = widget->property("bindingTone").toString();
    const bool locked = isLocked(widget);
    const bool buttonControl = qobject_cast<QAbstractButton*>(widget);
    const bool bodyControl = qobject_cast<QComboBox*>(widget) || buttonControl;
    const bool textInput = qobject_cast<QLineEdit*>(widget) || qobject_cast<QPlainTextEdit*>(widget) || qobject_cast<QTextEdit*>(widget);
    const int monoPixels = widget->property("uiMonoPixels").toInt();
    const bool bannerMessage = widget->property("uiBannerMessage").toBool();
    if (name.isEmpty() && tone.isEmpty() && binding.isEmpty() && !locked && !bodyControl && !monoPixels && !bannerMessage && !textInput) return;
    const auto& c = t();
    QColor colour;
    QFont f;
    bool setFont = true;
    if (name == "wordmark") f = font(Type::display, true);
    else if (name == "title" || name == "page") f = font(widget->property("compactHeading").toBool() ? Type::compactPage : Type::page, true);
    else if (name == "sectionTitle" || name == "section") f = font(Type::section, true);
    else if (name == "label") f = labelFont();
    else if (name == "body") f = font(Type::body);
    else if (name == "bodySecondary") { f = font(Type::body); colour = c.textSecondary; }
    else if (!bodyControl && (name == "secondary" || name == "muted" || name == "subtitle" || name == "status" || name == "caption")) { f = font(Type::technical); colour = c.textSecondary; }
    else if (name == "strong") f = font(Type::body, true);
    else if (name == "eyebrow" || name == "railHeading" || name == "micro") { f = font(Type::caption); colour = c.textMuted; }
    // An error is never small print: it takes body type even in a meta slot.
    else if (name == "inspectorKey") { f = font(13); colour = c.textSecondary; }
    else if (name == "meta") { f = font(tone == "error" ? Type::body : Type::technical); colour = c.textSecondary; }
    else if (name == "textAction") f = font(Type::body);
    else if (name == "version") f = font(Type::technical);
    else if (name == "binding") { f = monoFont(Type::technical); colour = c.textSecondary; }
    else if (name == "mono" || name == "path" || (name == "link" && qobject_cast<QLineEdit*>(widget)) || name == "diagnostics") f = monoFont(Type::technical);
    // Editable technical values use the quieter 13 px Mono role.
    else if (name == "technical") f = monoFont(Type::technical);
    else if (name == "pill") { f = font(Type::technical); colour = c.textSecondary; }
    else if (name == "chip") { f = font(Type::metadata); colour = c.textSecondary; }
    else if (name == "editableTitle") f = font(widget->property("compactHeading").toBool() ? Type::compactPage : Type::page, true);
    else if (bodyControl) {
        f = font(Type::body);
        if (buttonControl && (name == "primary" || name == "lead")) f.setWeight(QFont::Medium);
    }
    else setFont = false;
    if (compactControl(widget) && bodyControl && name != "textAction") { f = font(Type::technical); setFont = true; }
    if (widget->property("uiStrong").toBool()) f.setWeight(QFont::DemiBold);
    if (monoPixels) { f = monoFont(monoPixels); setFont = true; }
    if (widget->property("uiStatus").toBool()) { f = font(13); colour = c.textSecondary; setFont = true; }
    if (auto* edit = qobject_cast<QLineEdit*>(widget); setFont && edit && edit->text().isEmpty() && !monoPixels && name != "technical" && name != "path" && name != "mono" && name != "link") f.setFamily(uiFamily());
    // An outcome's tone outranks the slot's quiet colour: an error in a muted
    // line still reads as an error.
    if (tone == "error") colour = c.danger;
    else if (tone == "success") colour = c.success;
    else if (tone == "warning") colour = c.textSecondary;
    else if (name == "default" || name == "private") colour = c.textMuted;
    else if (name == "secondary") colour = c.textSecondary;
    else if (name == "link") colour = c.link;
    else if (binding == "active") colour = c.textSecondary;
    else if (name == "success" || tone == "success") colour = c.success;
    else if (name == "warning" || binding == "warning") colour = c.textSecondary;
    else if (name == "danger" || name == "error" || tone == "error" || binding == "error") colour = c.danger;
    else if (name == "status") colour = c.textSecondary;
    else if (name == "notice") colour = c.text;
    if (bannerMessage) colour = c.text;
    if (setFont) {
        if (textInput) f = withColorEmoji(f);
        widget->setFont(f);
        widget->setProperty("uiFont", true);
        widget->setProperty("uiEmojiFont", {});
        widget->updateGeometry();
    } else if (textInput) {
        const auto current = widget->font();
        const auto updated = withColorEmoji(current);
        if (updated.families() != current.families()) {
            if (widget->testAttribute(Qt::WA_SetFont)) {
                widget->setFont(updated);
            } else {
                QFont familiesOnly;
                familiesOnly.setFamilies(updated.families());
                widget->setFont(familiesOnly);
                widget->setProperty("uiEmojiFont", true);
                widget->installEventFilter(this);
            }
        }
    }
    if (auto* label = qobject_cast<QLabel*>(widget); label && setFont && (name == "caption" || name == "body" || name == "label" || name == "section" || name == "page")) {
        const bool section = name == "section" || name == "sectionTitle";
        if (name == "section") label->setContentsMargins(0, space(Space::xl), 0, space(Space::s));
        const int pixels = name == "page" || name == "title" || name == "editableTitle" ? Type::page : section ? Type::section : f.pixelSize() == scaled(Type::caption) ? Type::caption : Type::body;
        label->setMinimumHeight(lineHeight(pixels) + label->contentsMargins().top() + label->contentsMargins().bottom());
    }
    if (colour.isValid() || locked) {
        // Only the text roles: everything else still follows the parent.
        QPalette palette;
        palette.setResolveMask(0);
        if (colour.isValid())
            for (const auto group : {QPalette::Active, QPalette::Inactive}) {
                palette.setColor(group, QPalette::WindowText, colour);
                palette.setColor(group, QPalette::Text, colour);
            }
        // A locked value's text, and its editor's, is information to read.
        if (locked)
            for (const auto textRole : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) palette.setColor(QPalette::Disabled, textRole, c.textMuted);
        widget->setPalette(palette);
        widget->setProperty("uiPalette", true);
    }
    if (bodyControl) {
        // QComboBox caches its hints across a manual unpolish/polish.
        QEvent change(QEvent::StyleChange);
        QCoreApplication::sendEvent(widget, &change);
        widget->updateGeometry();
    }
    if (auto* text = qobject_cast<QLabel*>(widget); text && (name == "status" || name == "notice")) {
        text->setMargin(9);
        widget->setProperty("uiMargin", true);
    }
    if (auto* text = qobject_cast<QLabel*>(widget); text && name == "chip") {
        const auto size = chipSize(text->text());
        text->setAlignment(Qt::AlignCenter);
        text->setFixedSize(size);
        widget->setProperty("uiMargin", true);
    }
    if (auto* text = qobject_cast<QLabel*>(widget); text && (name == "pill" || name == "unitSuffix")) {
        // Padding as a minimum size around the centred text, so it holds
        // whatever polishes the label later.
        const QFontMetrics metrics(text->font());
        text->setAlignment(Qt::AlignCenter);
        // A unit takes its field's height from the row (its field sets it), so
        // the joined pair shares top, bottom and baseline at any text size.
        text->setMinimumSize(metrics.horizontalAdvance(text->text()) + (name == "pill" ? 16 : 22), name == "pill" ? metrics.height() + 6 : 0);
        if (name == "unitSuffix") text->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
        widget->setProperty("uiMargin", true);
    }
}

void Style::unpolish(QWidget* widget) {
    if (widget->property("uiFont").toBool() || widget->property("uiEmojiFont").toBool()) {
        widget->setFont(QFont());
        widget->setProperty("uiFont", {});
        widget->setProperty("uiEmojiFont", {});
    }
    if (widget->property("uiPalette").toBool()) { widget->setPalette(QPalette()); widget->setProperty("uiPalette", {}); }
    if (widget->property("uiMargin").toBool()) {
        if (auto* text = qobject_cast<QLabel*>(widget)) { text->setMargin(0); text->setMinimumSize(0, 0); }
        widget->setProperty("uiMargin", {});
    }
    QProxyStyle::unpolish(widget);
}

int Style::pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const {
    switch (metric) {
    case PM_ButtonMargin: return 14;
    case PM_ButtonDefaultIndicator: case PM_ButtonShiftHorizontal: case PM_ButtonShiftVertical: return 0;
    case PM_DefaultFrameWidth: return 1;
    case PM_ComboBoxFrameWidth: case PM_SpinBoxFrameWidth: return 1;
    case PM_IndicatorWidth: case PM_IndicatorHeight: return scaled(17);
    case PM_ExclusiveIndicatorWidth: case PM_ExclusiveIndicatorHeight: return scaled(18);
    case PM_CheckBoxLabelSpacing: case PM_RadioButtonLabelSpacing: return space(Space::s);
    case PM_ScrollBarExtent: return std::max(12, int(std::lround(12 + 8 * (textScale() * applicationScale() - 1))));
    case PM_ScrollBarSliderMin: return 28;
    case PM_MenuPanelWidth: return 1;
    case PM_MenuHMargin: case PM_MenuVMargin: return 5;
    case PM_MenuButtonIndicator: return scaled(Metric::splitZone);
    case PM_SubMenuOverlap: return 2;
    case PM_ToolTipLabelFrameWidth: return 7;
    case PM_SplitterWidth: return 8;
    case PM_TabBarTabShiftVertical: case PM_TabBarTabShiftHorizontal: case PM_TabBarBaseOverlap: case PM_TabBarBaseHeight: return 0;
    case PM_TabBarTabHSpace: return 40;
    case PM_TabBarTabVSpace: return 16;
    case PM_SliderLength: case PM_SliderControlThickness: case PM_SliderThickness: return 32;
    case PM_ToolBarIconSize: case PM_ButtonIconSize: case PM_SmallIconSize: return scaled(Metric::icon);
    case PM_FocusFrameHMargin: case PM_FocusFrameVMargin: return 0;
    case PM_HeaderMargin: return 8;
    case PM_ProgressBarChunkWidth: return 1;
    case PM_MenuBarItemSpacing: return 4;
    default: return QProxyStyle::pixelMetric(metric, option, widget);
    }
}

int Style::styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* data) const {
    switch (hint) {
    case SH_ComboBox_Popup: return 0;
    case SH_ComboBox_ListMouseTracking: return 1;
    case SH_TabBar_Alignment: return Qt::AlignCenter;
    case SH_ItemView_ShowDecorationSelected: return 1;
    case SH_ItemView_MovementWithoutUpdatingSelection: return 1;
    case SH_Menu_MouseTracking: case SH_MenuBar_MouseTracking: return 1;
    case SH_Menu_SubMenuPopupDelay: return 160;
    case SH_Menu_SupportsSections: return 1;
    case SH_ToolTipLabel_Opacity: return 255;
    case SH_Slider_AbsoluteSetButtons: return Qt::LeftButton;
    case SH_FocusFrame_Mask: case SH_RubberBand_Mask: return 0;
    case SH_Table_GridLineColor: return int(t().border.rgb());
    case SH_DialogButtonBox_ButtonsHaveIcons: return 0;
    case SH_ScrollBar_Transient: return 0;
    case SH_Widget_Animation_Duration: return 110;
    // put.gd dialogs show no permanent mnemonic underlines (the colour picker's labels); the shortcuts still work.
    case SH_UnderlineShortcut:
        if (widget && widget->window() && widget->window()->property("uiDialog").toBool()) return 0;
        return QProxyStyle::styleHint(hint, option, widget, data);
    case SH_DialogButtonLayout:
        // put.gd dialogs (Dialog.h) put the safe choice first and the named action last, on the right.
        if (widget && widget->window()->property("uiDialog").toBool()) return QDialogButtonBox::GnomeLayout;
        return QProxyStyle::styleHint(hint, option, widget, data);
    default: return QProxyStyle::styleHint(hint, option, widget, data);
    }
}

namespace {
// Accelerator ampersands ("&File"); "&&" is a literal ampersand.
const QRegularExpression& accelerator() {
    static const QRegularExpression value(QStringLiteral("&(?!&)"));
    return value;
}
}

static bool attachedChevron(const QWidget* widget) {
    return widget && widget->property("uiAttachedChevron").toBool();
}

static int splitLabelPadding(const QWidget* widget, int inset) {
    return attachedChevron(widget) ? 0 : std::max(inset, space(Space::s));
}

static int splitArrowWidth(const QWidget* widget) {
    if (attachedChevron(widget)) return scaled(24);
    return scaled(widget && widget->property("captureAction").isValid() ? 26 : Metric::splitArrow);
}

QSize Style::sizeFromContents(ContentsType type, const QStyleOption* option, const QSize& contents, const QWidget* widget) const {
    const bool compact = compactControl(widget);
    const int height = scaled(compact ? Metric::controlCompact : Metric::control);
    const int padding = scaled(compact ? int(Space::s) : 14);
    switch (type) {
    case CT_PushButton: {
        const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option);
        const auto name = role(widget);
        if (name == "textAction" && button) {
            // Reserve the hover weight so the label and layout stay whole.
            auto f = font(Type::body); f.setWeight(widget && widget->property("uiStrong").toBool() ? QFont::DemiBold : QFont::Medium);
            const int icon = button->icon.isNull() ? 0 : button->iconSize.width() + 8;
            return {int(std::ceil(QFontMetricsF(f).horizontalAdvance(button->text))) + icon + (flushButton(widget) ? 0 : 2 * int(Space::s)), std::max(scaled(Metric::controlCompact), contents.height() + padding)};
        }
        if (name == "link" || name == "version") return {std::max(32, contents.width() + 8), std::max(32, contents.height() + 8)};
        if (name == "info") return {std::max(contents.width() + 6, 23), std::max(contents.height() + 4, 23)};
        // Measure the same role weight used to paint action labels.
        int w = contents.width() + 2 * 14;
        if (button && !button->text.isEmpty()) {
            const QFont f = buttonFont(widget, option);
            const int text = int(std::ceil(QFontMetricsF(f).horizontalAdvance(QString(button->text).remove(accelerator()))));
            const int icon = button->icon.isNull() ? 0 : button->iconSize.width() + 8;
            w = text + icon + 2 * 14 + 2;
        }
        if (button && (button->features & QStyleOptionButton::HasMenu) && !(widget && widget->property("noChevron").toBool())) w += scaled(Metric::splitZone) - scaled(8);
        if (button && button->text.isEmpty()) return {std::max(height, contents.width() + padding), std::max(height, contents.height() + padding)};
        if (widget && widget->property("uiTight").toBool()) w -= 2 * (14 - int(Space::s));
        if (flushButton(widget)) w -= compact ? 28 : 14;
        if (widget && widget->property("uiNavRow").toBool()) w -= 8;
        if (button && !button->text.isEmpty()) w = std::max(w, 64);
        return {w, std::max(height, contents.height() + padding)};
    }
    case CT_ToolButton: {
        const auto* tool = qstyleoption_cast<const QStyleOptionToolButton*>(option);
        if (!tool) break;
        const auto name = role(widget);
        const bool split = tool->features & QStyleOptionToolButton::MenuButtonPopup;
        const bool menu = (tool->features & QStyleOptionToolButton::HasMenu) && !split && !(widget && widget->property("noChevron").toBool());
        const bool text = !tool->text.isEmpty() && tool->toolButtonStyle != Qt::ToolButtonIconOnly;
        const bool icon = !tool->icon.isNull() && tool->toolButtonStyle != Qt::ToolButtonTextOnly;
        if (name == "textAction" && text) {
            auto f = font(Type::body); f.setWeight(widget && widget->property("uiStrong").toBool() ? QFont::DemiBold : QFont::Medium);
            return {int(std::ceil(QFontMetricsF(f).horizontalAdvance(tool->text))) + (icon ? tool->iconSize.width() + 8 : 0) + (flushButton(widget) ? 0 : 2 * int(Space::s)), std::max(scaled(Metric::controlCompact), QFontMetrics(f).height() + padding)};
        }
        if (name == "info") return {std::max(23, tool->iconSize.width() + 5), std::max(23, tool->iconSize.height() + 5)};
        if (name == "link" || name == "version") {
            const QFontMetrics metrics(widget ? widget->font() : QApplication::font());
            return {std::max(32, metrics.horizontalAdvance(tool->text) + 8 + (icon ? tool->iconSize.width() + 6 : 0)), std::max(32, metrics.height() + 8)};
        }
        if (!text) {
            const int side = std::max(compact ? height : scaled(Metric::iconTarget), (icon ? tool->iconSize.height() : scaled(16)) + padding);
            return {side + (split ? splitArrowWidth(widget) : 0), side};
        }
        const QFont f = buttonFont(widget, option);
        const QFontMetrics metrics(f);
        int w = int(std::ceil(QFontMetricsF(f).horizontalAdvance(QString(tool->text).remove(accelerator())))) + 2 * 14 + 2 + (icon ? tool->iconSize.width() + 8 : 0);
        if (widget && widget->property("uiTight").toBool()) w -= 2 * (int(Space::m) - int(Space::xs));
        if (split) {
            const int inset = name == "link" || name == "version" || (widget && widget->property("uiTight").toBool()) ? int(Space::xs) : int(Space::m);
            const int label = int(std::ceil(QFontMetricsF(f).horizontalAdvance(QString(tool->text).remove(accelerator())))) + (icon ? tool->iconSize.width() + 8 : 0);
            w = label + (flushButton(widget) ? 0 : inset) + splitLabelPadding(widget, inset) + splitArrowWidth(widget) + 2;
        }
        else if (menu) w += scaled(Metric::splitZone) - scaled(6);
        if (!split && flushButton(widget)) w -= 14;
        return {w, std::max(height, metrics.height() + padding)};
    }
    case CT_LineEdit: {
        const auto* frame = qstyleoption_cast<const QStyleOptionFrame*>(option);
        if (role(widget) == "editableTitle") return contents + QSize(4, 10);
        if (frame && frame->lineWidth <= 0) break;
        return {contents.width() + 22, std::max(height, contents.height() + padding)};
    }
    case CT_ComboBox: {
        const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (combo && !combo->frame && !compact) break;
        return {contents.width() + space(Space::m) + scaled(Metric::splitZone) + space(Space::xs) + 2, std::max(height, contents.height() + padding)};
    }
    case CT_SpinBox: {
        const auto* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option);
        if (spin && !spin->frame) break;
        const int buttons = spin && spin->buttonSymbols == QAbstractSpinBox::NoButtons ? 0 : 2 * scaled(32);
        return {contents.width() + space(Space::m) + buttons + space(Space::xs), std::max(height, contents.height() + padding)};
    }
    case CT_CheckBox: case CT_RadioButton: {
        auto size = QProxyStyle::sizeFromContents(type, option, contents, widget);
        return {size.width(), std::max(size.height(), 32)};
    }
    case CT_MenuItem: {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
        if (!item) break;
        const auto* menu = qobject_cast<const QMenu*>(widget);
        if (item->menuItemType == QStyleOptionMenuItem::Separator) {
            if (item->text.isEmpty()) return {contents.width(), 9};
            const QFont sectionFont = font(Type::metadata, true);
            const QFontMetrics metrics(sectionFont);
            bool first = true;
            if (menu) {
                for (const auto* action : menu->actions()) {
                    if (!action->isVisible()) continue;
                    first = action->isSeparator() && action->text() == item->text;
                    break;
                }
            }
            const int w = 12 + metrics.size(Qt::TextSingleLine | Qt::TextShowMnemonic, item->text).width() + 16;
            return {w, metrics.height() + scaled(first ? 10 : 18)};
        }
        const auto actions = menu ? menu->actions() : QList<QAction*>{};
        const bool information = std::any_of(actions.cbegin(), actions.cend(), [item](const QAction* action) { return action->text() == item->text && action->property("visualRole") == "information"; });
        const QFontMetrics metrics(information ? font(Type::technical) : item->font);
        auto text = item->text;
        QString shortcut;
        if (const int tab = text.indexOf('\t'); tab >= 0) { shortcut = text.mid(tab + 1); text = text.left(tab); }
        int w = 12 + (item->menuHasCheckableItems ? 26 : 0) + (item->maxIconWidth > 0 ? scaled(Metric::icon) + 10 : 0) + metrics.size(Qt::TextSingleLine | Qt::TextShowMnemonic, text).width() + 16;
        if (!shortcut.isEmpty()) w += 28 + int(std::ceil(QFontMetricsF(font(Type::metadata)).horizontalAdvance(shortcut)));
        else if (item->reservedShortcutWidth > 0) w += 28 + item->reservedShortcutWidth;
        if (item->menuItemType == QStyleOptionMenuItem::SubMenu) w += 20;
        return {w, std::max(scaled(32), metrics.height() + scaled(12))};
    }
    case CT_TabBarTab: {
        const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
        if (!tab) break;
        const QFontMetrics metrics(labelFont(true));
        const int icon = tab->icon.isNull() ? 0 : tab->iconSize.width() + 8;
        return {std::max(96, metrics.horizontalAdvance(QString(tab->text).remove('&')) + icon + 40), 40};
    }
    case CT_HeaderSection: {
        auto size = QProxyStyle::sizeFromContents(type, option, contents, widget);
        return {size.width(), std::max(size.height(), 34)};
    }
    case CT_ItemViewItem: {
        auto size = QProxyStyle::sizeFromContents(type, option, contents, widget);
        if (widget) if (const int rows = widget->property("uiRowHeight").toInt(); rows > 0) size.setHeight(std::max({size.height(), rows, option->fontMetrics.height() + scaled(12)}));
        return size;
    }
    default: break;
    }
    return QProxyStyle::sizeFromContents(type, option, contents, widget);
}

QRect Style::subElementRect(SubElement element, const QStyleOption* option, const QWidget* widget) const {
    switch (element) {
    case SE_LineEditContents: {
        const auto* frame = qstyleoption_cast<const QStyleOptionFrame*>(option);
        // A small inset keeps a semibold first glyph's stem clear of the clip.
        if (role(widget) == "editableTitle") return option->rect.adjusted(widget->hasFocus() ? 3 : -2, 0, -3, -2);
        if (frame && frame->lineWidth > 0) return option->rect.adjusted(10, 1, -10, -1);
        return option->rect;
    }
    case SE_PushButtonFocusRect: return option->rect;
    case SE_PushButtonContents: return option->rect.adjusted(10, 2, -10, -2);
    default: return QProxyStyle::subElementRect(element, option, widget);
    }
}

QRect Style::subControlRect(ComplexControl control, const QStyleOptionComplex* option, SubControl sub, const QWidget* widget) const {
    const QRect r = option->rect;
    switch (control) {
    case CC_Slider: {
        const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option);
        if (!slider) break;
        const bool horizontal = slider->orientation == Qt::Horizontal;
        const int length = pixelMetric(PM_SliderLength, option, widget);
        const int thickness = pixelMetric(PM_SliderControlThickness, option, widget);
        const int position = sliderPositionFromValue(slider->minimum, slider->maximum, slider->sliderPosition, std::max(0, (horizontal ? r.width() : r.height()) - length), slider->upsideDown);
        if (sub == SC_SliderHandle)
            return horizontal ? QRect(r.left() + position, r.top() + (r.height() - thickness) / 2, length, thickness)
                              : QRect(r.left() + (r.width() - thickness) / 2, r.top() + position, thickness, length);
        if (sub == SC_SliderGroove) return r;
        break;
    }
    case CC_ComboBox: {
        const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (combo && !combo->frame && !combo->editable) {
            const int inset = space(Space::xs), arrowWidth = scaled(16);
            const auto f = compactControl(widget) ? font(Type::technical) : widget ? widget->font() : QApplication::font();
            const int textWidth = std::min(int(std::ceil(QFontMetricsF(f).horizontalAdvance(combo->currentText))),
                std::max(0, r.width() - 3 * inset - arrowWidth));
            if (sub == SC_ComboBoxEditField) return visualRect(option->direction, r, QRect(r.left() + inset, r.top(), textWidth, r.height()));
            if (sub == SC_ComboBoxArrow) return visualRect(option->direction, r, QRect(r.left() + 2 * inset + textWidth, r.top(), arrowWidth, r.height()));
        }
        if (combo && !combo->frame) break;
        switch (sub) {
        case SC_ComboBoxFrame: case SC_ComboBoxListBoxPopup: return r;
        case SC_ComboBoxArrow: return visualRect(option->direction, r, QRect(r.right() - scaled(Metric::splitZone) - 2, r.top(), scaled(Metric::splitZone) + 2, r.height()));
        case SC_ComboBoxEditField: return visualRect(option->direction, r, r.adjusted(space(Space::m), 1, -(scaled(Metric::splitZone) + space(Space::xs)), -1));
        default: break;
        }
        break;
    }
    case CC_SpinBox: {
        const auto* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option);
        if (!spin || !spin->frame) break;
        const int buttons = spin->buttonSymbols == QAbstractSpinBox::NoButtons ? 0 : 2 * scaled(32);
        switch (sub) {
        case SC_SpinBoxFrame: return r;
        case SC_SpinBoxEditField: return visualRect(option->direction, r, r.adjusted(space(Space::m) - 1, 1, -(buttons + space(Space::xs) - 1), -1));
        case SC_SpinBoxUp: return buttons ? visualRect(option->direction, r, QRect(r.right() - scaled(32), r.top(), scaled(32), r.height())) : QRect();
        case SC_SpinBoxDown: return buttons ? visualRect(option->direction, r, QRect(r.right() - 2 * scaled(32), r.top(), scaled(32), r.height())) : QRect();
        default: break;
        }
        break;
    }
    case CC_ScrollBar: {
        const auto* bar = qstyleoption_cast<const QStyleOptionSlider*>(option);
        if (!bar) break;
        const bool horizontal = bar->orientation == Qt::Horizontal;
        const int length = horizontal ? r.width() : r.height();
        int slider = length;
        if (bar->maximum != bar->minimum) {
            const qint64 range = qint64(bar->maximum) - bar->minimum;
            slider = int(qint64(bar->pageStep) * length / (range + bar->pageStep));
            slider = std::clamp(slider, std::min(length, pixelMetric(PM_ScrollBarSliderMin, option, widget)), length);
        }
        const int start = sliderPositionFromValue(bar->minimum, bar->maximum, bar->sliderPosition, length - slider, bar->upsideDown);
        auto span = [&](int from, int size) { return horizontal ? QRect(r.left() + from, r.top(), size, r.height()) : QRect(r.left(), r.top() + from, r.width(), size); };
        QRect result;
        switch (sub) {
        case SC_ScrollBarSubLine: case SC_ScrollBarAddLine: return {};
        case SC_ScrollBarSubPage: result = span(0, start); break;
        case SC_ScrollBarAddPage: result = span(start + slider, length - start - slider); break;
        case SC_ScrollBarGroove: result = r; break;
        case SC_ScrollBarSlider: result = span(start, slider); break;
        default: break;
        }
        return visualRect(bar->direction, r, result);
    }
    case CC_ToolButton: {
        const auto* tool = qstyleoption_cast<const QStyleOptionToolButton*>(option);
        if (!tool || !(tool->features & QStyleOptionToolButton::MenuButtonPopup)) break;
        if (sub == SC_ToolButtonMenu) return visualRect(option->direction, r, QRect(r.right() - splitArrowWidth(widget) + 1, r.top(), splitArrowWidth(widget), r.height()));
        if (sub == SC_ToolButton) return visualRect(option->direction, r, r.adjusted(0, 0, -splitArrowWidth(widget), 0));
        break;
    }
    default: break;
    }
    return QProxyStyle::subControlRect(control, option, sub, widget);
}

QStyle::SubControl Style::hitTestComplexControl(ComplexControl control, const QStyleOptionComplex* option, const QPoint& point, const QWidget* widget) const {
    if (control == CC_Slider) {
        if (subControlRect(control, option, SC_SliderHandle, widget).contains(point)) return SC_SliderHandle;
        if (subControlRect(control, option, SC_SliderGroove, widget).contains(point)) return SC_SliderGroove;
        return SC_None;
    }
    return QProxyStyle::hitTestComplexControl(control, option, point, widget);
}

QPixmap Style::generatedIconPixmap(QIcon::Mode mode, const QPixmap& pixmap, const QStyleOption* option) const {
    if (mode == QIcon::Disabled) return tinted(pixmap, t().textDisabled);
    // Selection is a neutral fill here, not the highlight colour: a pixmap icon
    // without a selected variant stays as it is.
    if (mode == QIcon::Selected) return pixmap;
    return QProxyStyle::generatedIconPixmap(mode, pixmap, option);
}

void Style::drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* p, const QWidget* widget) const {
    const auto& c = t();
    switch (element) {
    case PE_FrameFocusRect: case PE_FrameDefaultButton: case PE_FrameButtonTool: case PE_FrameButtonBevel: case PE_FrameStatusBarItem:
    case PE_FrameTabBarBase: case PE_FrameTabWidget: case PE_IndicatorButtonDropDown: case PE_PanelScrollAreaCorner: case PE_FrameDockWidget:
        return;
    case PE_PanelButtonCommand: case PE_PanelButtonBevel: case PE_PanelButtonTool: {
        auto look = buttonLook(buttonRole(widget, option), option, element == PE_PanelButtonTool && (option->state & State_AutoRaise), widget);
        const bool segment = widget && qobject_cast<SegmentTrack*>(widget->parentWidget());
        if (segment) { look.fill = QColor(Qt::transparent); look.stroke = QColor(); }
        // A disclosure row's chevron (uiRowFocus): its row draws the focus ring around the whole row.
        const bool ring = keyboardState(option) && !(widget && widget->property("uiRowFocus").toBool());
        QColor stroke = ring ? c.accent : look.stroke;
        if (!look.fill.isValid() && !stroke.isValid()) return;
        const int inset = segment ? Metric::segmentInset / 2 : 0;
        const QRectF box = QRectF(option->rect).adjusted(inset, inset, -inset, -inset);
        rounded(p, box, look.fill.isValid() ? look.fill : QColor(Qt::transparent), stroke, controlRadius(widget), ring ? 1.5 : 1);
        if (segment && (option->state & State_On))
            p->fillRect(QRectF(box.center().x() - 12, box.bottom() - 3, 24, 2), c.accent);
        return;
    }
    case PE_PanelLineEdit: {
        const auto* frame = qstyleoption_cast<const QStyleOptionFrame*>(option);
        if (role(widget) == "editableTitle") {
            // A quiet solid underline on hover, the accent while editing; none at rest.
            const bool focused = option->state & State_HasFocus;
            if (!focused && !(option->state & State_MouseOver)) return;
            p->save();
            QPen pen(focused ? c.accent : c.borderStrong, focused ? 2 : 1, Qt::SolidLine);
            p->setPen(pen);
            const qreal y = option->rect.bottom() - (focused ? 0.5 : 0);
            p->drawLine(QPointF(option->rect.left(), y), QPointF(option->rect.right(), y));
            p->restore();
            return;
        }
        if (!frame || frame->lineWidth <= 0) return;
        field(p, option->rect, option, widget, option->state & State_HasFocus, widget && widget->property("hasUnit").toBool());
        return;
    }
    case PE_FrameLineEdit: return;
    case PE_FrameMenu: return;
    case PE_Frame: {
        if (qobject_cast<const QPlainTextEdit*>(widget) || qobject_cast<const QTextEdit*>(widget) || (widget && widget->property("uiFieldFrame").toBool())) {
            if (widget->objectName() == "historySummary") return;
            field(p, option->rect, option, widget, widget->hasFocus());
            return;
        }
        // The colour picker's wells and preview: a hairline edge, so white shows on a white card.
        if (widget && (QByteArray(widget->metaObject()->className()).endsWith("QWellArray") || QByteArray(widget->metaObject()->className()).endsWith("QColorShowLabel"))) {
            p->save();
            p->setPen(QPen(c.borderStrong, 1));
            p->setBrush(Qt::NoBrush);
            p->drawRect(QRectF(option->rect).adjusted(0.5, 0.5, -0.5, -0.5));
            p->restore();
        }
        return;
    }
    case PE_PanelMenu: rounded(p, option->rect, c.surfaceRaised, {}, Metric::containerRadius); return;
    case PE_PanelTipLabel:
        p->fillRect(option->rect, c.surfaceRaised);
        return;
    case PE_IndicatorCheckBox: case PE_IndicatorItemViewItemCheck: {
        const int side = std::min({option->rect.width(), option->rect.height(), scaled(17)});
        const QRectF box(option->rect.x() + (option->rect.width() - side) / 2.0, option->rect.y() + (option->rect.height() - side) / 2.0, side, side);
        check(p, box, option, element == PE_IndicatorCheckBox && keyboardState(option), lockedLook(option, widget));
        return;
    }
    case PE_IndicatorRadioButton: {
        const int side = std::min({option->rect.width(), option->rect.height(), scaled(18)});
        const QRectF box(option->rect.x() + (option->rect.width() - side) / 2.0, option->rect.y() + (option->rect.height() - side) / 2.0, side, side);
        radio(p, box, option, keyboardState(option), lockedLook(option, widget));
        return;
    }
    case PE_IndicatorArrowDown: case PE_IndicatorArrowUp: case PE_IndicatorArrowLeft: case PE_IndicatorArrowRight: case PE_IndicatorHeaderArrow: {
        Qt::ArrowType direction = element == PE_IndicatorArrowUp ? Qt::UpArrow : element == PE_IndicatorArrowLeft ? Qt::LeftArrow : element == PE_IndicatorArrowRight ? Qt::RightArrow : Qt::DownArrow;
        if (element == PE_IndicatorHeaderArrow) if (const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option)) direction = header->sortIndicator == QStyleOptionHeader::SortUp ? Qt::UpArrow : Qt::DownArrow;
        const qreal size = std::min<qreal>(scaled(10), std::min(option->rect.width(), option->rect.height()) * 0.7);
        paintChevron(*p, QRectF(option->rect).center(), size, direction, option->state & State_Enabled ? c.textSecondary : c.textDisabled);
        return;
    }
    case PE_IndicatorBranch: {
        if (!(option->state & State_Children)) return;
        paintChevron(*p, QRectF(option->rect).center(), scaled(8), option->state & State_Open ? Qt::DownArrow : Qt::RightArrow, c.textMuted);
        return;
    }
    case PE_PanelItemViewItem: case PE_PanelItemViewRow: {
        const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option);
        const bool selected = option->state & State_Selected;
        const bool hover = (option->state & State_MouseOver) && (option->state & State_Enabled);
        if (element == PE_PanelItemViewRow) {
            if (item && (item->features & QStyleOptionViewItem::Alternate) && !selected) p->fillRect(option->rect, c.surface);
            return;
        }
        if (!selected && !hover) return;
        QColor fill = selected ? c.selected : mix(c.surface, c.surfaceRaised, 0.6);
        bool left = true, right = true;
        if (item) switch (item->viewItemPosition) {
            case QStyleOptionViewItem::Beginning: right = false; break;
            case QStyleOptionViewItem::Middle: left = right = false; break;
            case QStyleOptionViewItem::End: left = false; break;
            default: break;
            }
        const QRectF box = QRectF(option->rect).adjusted(left ? 2 : 0, 1, right ? -2 : 0, -1);
        const bool ring = (option->state & State_HasFocus) && widget && keyboardFocus(widget) && selected;
        rounded(p, box, fill, ring ? c.accent : QColor(), 6, 1, sides(left, right));
        return;
    }
    case PE_FrameGroupBox: {
        p->save();
        p->setPen(c.border);
        p->drawLine(option->rect.topLeft(), option->rect.topRight());
        p->restore();
        return;
    }
    case PE_IndicatorToolBarSeparator: {
        p->save();
        p->setPen(c.border);
        const auto r = option->rect;
        if (option->state & State_Horizontal) p->drawLine(r.center().x(), r.top() + 6, r.center().x(), r.bottom() - 6);
        else p->drawLine(r.left() + 6, r.center().y(), r.right() - 6, r.center().y());
        p->restore();
        return;
    }
    case PE_PanelStatusBar: p->fillRect(option->rect, c.surface); return;
    case PE_Widget: return;
    default: break;
    }
    QProxyStyle::drawPrimitive(element, option, p, widget);
}

void Style::drawButtonLabel(const QStyleOption* option, const QString& rawText, const QIcon& icon, QSize iconSize, QPainter* p, const QWidget* widget, QRect body) const {
    const auto name = buttonRole(widget, option);
    auto look = buttonLook(name, option, false, widget);
    if (widget && widget->property("uiStatus").toBool() && (option->state & State_Enabled)) look.text = t().textSecondary;
    if (widget && widget->property("uiDisclosure").toBool() && (option->state & State_Enabled)) look.text = t().text;
    QFont f = buttonFont(widget, option);
    f.setUnderline(look.underline && name != "textAction");
    const QFontMetricsF metrics(f);
    const bool hasIcon = !icon.isNull() && iconSize.isValid() && iconSize.width() > 0;
    const int iconWidth = hasIcon ? iconSize.width() : 0;
    const QString plain = QString(rawText).remove(accelerator());
    const qreal available = std::max<qreal>(0, body.width() - iconWidth - (hasIcon && !plain.isEmpty() ? 8 : 0));
    const QString shown = metrics.elidedText(plain, Qt::ElideRight, available);
    const qreal textWidth = shown.isEmpty() ? 0 : metrics.horizontalAdvance(shown);
    const qreal group = iconWidth + (hasIcon && !shown.isEmpty() ? 8 : 0) + textWidth;
    const bool leftAligned = flushButton(widget) || name == "link" || name == "version" || (widget && widget->property("alignLeft").toBool());
    qreal x = leftAligned ? body.left() : body.left() + (body.width() - group) / 2.0;
    // uiIconTrailing: the glyph follows the label ("Next ›").
    const bool trailingIcon = hasIcon && !shown.isEmpty() && widget && widget->property("uiIconTrailing").toBool();
    const qreal textX = trailingIcon ? x : x + (hasIcon ? iconWidth + (shown.isEmpty() ? 0 : 8) : 0);
    if (trailingIcon) x += textWidth + 8;
    if (hasIcon) {
        const bool enabled = option->state & State_Enabled;
        const QRectF target(std::round(x), body.top() + (body.height() - iconSize.height()) / 2.0 - (widget ? scaled(widget->property("uiIconRaise").toInt()) : 0), iconSize.width(), iconSize.height());
        // A checked or pressed quiet or secondary button sits on the selected fill.
        const bool onSelected = enabled && ((option->state & State_Sunken) || ((option->state & State_On) && !(widget && widget->property("uiDisclosure").toBool()))) && name != "primary" && name != "danger" && name != "link" && name != "version";
        auto pixmap = icon.pixmap(iconSize, dpr(widget), !enabled ? QIcon::Disabled : onSelected ? QIcon::Selected : QIcon::Normal, option->state & State_On ? QIcon::On : QIcon::Off);
        const bool disabledQuiet = !enabled && (name == "quiet" || name == "info" || name == "link" || (option->state & State_AutoRaise));
        if ((disabledQuiet || name == "primary" || name == "danger" || (widget && widget->property("uiOnMedia").toBool()))
            && !(enabled && widget && widget->property("uiSemanticIcon").toBool())) pixmap = tinted(pixmap, look.text);
        if (widget && widget->property("headerInactive").toBool()) pixmap = tinted(pixmap, t().textMuted);
        p->drawPixmap(target.topLeft(), pixmap);
        // Only an action whose own output is broken is badged; a global gap is the banner's job.
        if (widget && widget->property("captureBadge").toBool()) {
            const int side = scaled(12);
            const QRect badge(qRound(target.right()) - side + 3, qRound(target.bottom()) - side + 3, side, side);
            p->save();
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(t().surface);
            p->drawEllipse(badge.adjusted(-1, -1, 1, 1));
            p->drawPixmap(badge.topLeft(), Ui::icon("alert", t().warning).pixmap(badge.size(), dpr(widget)));
            p->restore();
        }
        // Make an album's unfinished album (council 2026-12-02): an accent count, or "•", over the glyph's
        // top-right corner, clear of the label, so the button's width never changes.
        if (const auto count = widget ? widget->property("countBadge").toString() : QString(); !count.isEmpty()) {
            p->save();
            p->setRenderHint(QPainter::Antialiasing);
            const QFont small = font(Type::caption, true);
            const qreal height = scaled(16), width = std::max(height, QFontMetricsF(small).horizontalAdvance(count) + scaled(8));
            const QRectF pill(target.right() + scaled(4) - width, target.top() - scaled(6), width, height);
            paintRoundedBox(p, pill, t().accent, t().surface, height / 2.0, 1);
            p->setFont(small);
            p->setPen(t().onAccent);
            p->drawText(pill, Qt::AlignCenter, count);
            p->restore();
        }
    }
    x = textX;
    if (!shown.isEmpty()) {
        p->save();
        p->setFont(f);
        p->setPen(look.text);
        const qreal baseline = opticalBaseline(metrics, shown, body.top() + body.height() / 2.0);
        p->drawText(QPointF(x, baseline), shown);
        if (name == "textAction" && look.underline) {
            const bool active = option->state & (State_MouseOver | State_Sunken | State_HasFocus);
            p->fillRect(QRectF(x, std::round(baseline) + 2, textWidth, 1), active ? t().text : t().textMuted);
        }
        p->restore();
    }
}

void Style::drawControl(ControlElement element, const QStyleOption* option, QPainter* p, const QWidget* widget) const {
    const auto& c = t();
    switch (element) {
    case CE_PushButtonBevel: {
        const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option);
        drawPrimitive(PE_PanelButtonCommand, option, p, widget);
        if (button && (button->features & QStyleOptionButton::HasMenu) && !(widget && widget->property("noChevron").toBool())) {
            const auto look = buttonLook(buttonRole(widget, option), option, false, widget);
            paintChevron(*p, QPointF(option->rect.right() - scaled(Metric::splitZone) / 2.0 + 1, option->rect.center().y() + 0.5), scaled(8), Qt::DownArrow, look.text);
        }
        return;
    }
    case CE_PushButton: {
        drawControl(CE_PushButtonBevel, option, p, widget);
        drawControl(CE_PushButtonLabel, option, p, widget);
        return;
    }
    case CE_PushButtonLabel: {
        const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option);
        if (!button) break;
        const auto name = buttonRole(widget, option);
        const int inset = name == "textAction" ? int(Space::s) : name == "link" || name == "version" ? int(Space::xs) : widget && widget->property("uiTight").toBool() ? int(Space::s) : int(Space::m);
        QRect body = option->rect.adjusted(inset, 0, -inset, 0);
        if (flushButton(widget)) { body.setLeft(option->rect.left()); if (compactControl(widget) || name == "textAction") body.setRight(option->rect.right()); }
        if (widget && widget->property("uiNavRow").toBool()) { body.setLeft(option->rect.left() + (compactControl(widget) ? 6 : 14)); body.setRight(option->rect.right() - space(Space::xs)); }
        if ((button->features & QStyleOptionButton::HasMenu) && !(widget && widget->property("noChevron").toBool())) body.setRight(option->rect.right() - scaled(Metric::splitZone));
        drawButtonLabel(option, button->text, button->icon, button->iconSize, p, widget, body);
        return;
    }
    case CE_ToolButtonLabel: {
        const auto* tool = qstyleoption_cast<const QStyleOptionToolButton*>(option);
        if (!tool) break;
        if (tool->toolButtonStyle == Qt::ToolButtonTextUnderIcon) break;
        const auto name = buttonRole(widget, option);
        const bool textShown = tool->toolButtonStyle != Qt::ToolButtonIconOnly && !tool->text.isEmpty();
        const bool iconShown = tool->toolButtonStyle != Qt::ToolButtonTextOnly && !tool->icon.isNull();
        const int inset = name == "textAction" ? int(Space::s) : name == "link" || name == "version" || (widget && widget->property("uiTight").toBool()) ? int(Space::xs) : int(Space::m);
        const int trailing = tool->features & QStyleOptionToolButton::MenuButtonPopup ? splitLabelPadding(widget, inset) : inset;
        QRect body = textShown ? option->rect.adjusted(inset, 0, -trailing, 0) : option->rect;
        if (flushButton(widget)) { body.setLeft(option->rect.left()); if (name == "textAction") body.setRight(option->rect.right()); }
        drawButtonLabel(option, textShown ? tool->text : QString(), iconShown ? tool->icon : QIcon(), tool->iconSize, p, widget, body);
        return;
    }
    case CE_CheckBoxLabel: case CE_RadioButtonLabel: {
        const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option);
        if (!button) break;
        QStyleOptionButton copy(*button);
        copy.palette.setColor(QPalette::WindowText, option->state & State_Enabled ? c.text : lockedLook(option, widget) ? c.textMuted : c.textDisabled);
        QProxyStyle::drawControl(element, &copy, p, widget);
        return;
    }
    case CE_MenuItem: {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
        if (!item) break;
        const QRect r = option->rect;
        if (item->menuItemType == QStyleOptionMenuItem::Separator) {
            p->save();
            if (item->text.isEmpty()) {
                p->setPen(c.border);
                p->drawLine(r.left() + 10, r.center().y(), r.right() - 10, r.center().y());
            } else {
                const auto* menu = qobject_cast<const QMenu*>(widget);
                const auto* action = menu ? menu->actionAt(r.center()) : nullptr;
                bool first = true;
                if (menu && action) {
                    for (const auto* candidate : menu->actions()) {
                        if (!candidate->isVisible()) continue;
                        first = candidate == action;
                        break;
                    }
                }
                int top = r.top() + scaled(6);
                if (!first) {
                    const int ruleY = r.top() + scaled(4);
                    p->setPen(c.border);
                    p->drawLine(r.left() + 10, ruleY, r.right() - 10, ruleY);
                    top = r.top() + scaled(14);
                }
                const QFont sectionFont = font(Type::metadata, true);
                p->setFont(sectionFont);
                p->setPen(c.textMuted);
                const QRect textRect(r.left() + 12, top, std::max(0, r.width() - 24), std::max(0, r.y() + r.height() - top - scaled(4)));
                const auto elided = QFontMetrics(sectionFont).elidedText(item->text, Qt::ElideRight, textRect.width(), Qt::TextShowMnemonic);
                p->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextShowMnemonic | Qt::TextSingleLine, elided);
            }
            p->restore();
            return;
        }
        if (item->menuItemType == QStyleOptionMenuItem::EmptyArea) return;
        const bool enabled = option->state & State_Enabled;
        const auto* menu = qobject_cast<const QMenu*>(widget);
        const auto* action = menu ? menu->actionAt(r.center()) : nullptr;
        // Status text is disabled for navigation, not because it is unreadable.
        const bool information = action && action->property("visualRole") == "information";
        const bool selected = !information && enabled && (option->state & State_Selected);
        if (selected) rounded(p, QRectF(r).adjusted(2, 1, -2, -1), c.selected, {}, 5);
        const QColor ink = information ? c.textMuted : enabled ? (selected ? c.text : c.textSecondary) : c.textDisabled;
        int x = r.left() + 12;
        if (item->menuHasCheckableItems) {
            const QRectF box(x, r.center().y() - 7.5, 15, 15);
            if (item->checkType == QStyleOptionMenuItem::Exclusive) {
                if (item->checked) {
                    p->save();
                    p->setRenderHint(QPainter::Antialiasing);
                    p->setPen(Qt::NoPen);
                    p->setBrush(ink);
                    p->drawEllipse(box.center(), 3.5, 3.5);
                    p->restore();
                }
            } else if (item->checkType == QStyleOptionMenuItem::NonExclusive) {
                // A checkable item shows its state either way: a tick when on,
                // an empty box when off.
                if (item->checked) paintChromeGlyph(*p, box, QStringLiteral("check"), ink);
                else rounded(p, box.adjusted(1.5, 1.5, -1.5, -1.5), {}, enabled ? c.textMuted : c.textDisabled, 3);
            }
            x += 26;
        }
        if (item->maxIconWidth > 0) {
            if (!item->icon.isNull()) {
                const auto pixmap = item->icon.pixmap(QSize(scaled(Metric::icon), scaled(Metric::icon)), dpr(widget), !enabled ? QIcon::Disabled : selected ? QIcon::Selected : QIcon::Normal);
                p->drawPixmap(QPointF(x, r.center().y() - scaled(Metric::icon) / 2.0), pixmap);
            }
            x += scaled(Metric::icon) + 10;
        }
        auto text = item->text;
        QString shortcut;
        if (const int tab = text.indexOf('\t'); tab >= 0) { shortcut = text.mid(tab + 1); text = text.left(tab); }
        int right = r.right() - 12 - (item->menuItemType == QStyleOptionMenuItem::SubMenu ? 20 : 0);
        if (!shortcut.isEmpty()) {
            const auto f = font(Type::metadata);
            const int width = int(std::ceil(QFontMetricsF(f).horizontalAdvance(shortcut)));
            paintText(*p, QRectF(right - width, r.top(), width, r.height()), shortcut, enabled ? c.textMuted : c.textDisabled, f, Qt::AlignRight | Qt::AlignVCenter);
            right -= width + 24;
        }
        p->save();
        const auto menuFont = information ? font(Type::technical) : item->font;
        p->setFont(menuFont);
        p->setPen(ink);
        const QRect textRect(x, r.top(), std::max(0, right - x), r.height());
        const auto elided = QFontMetrics(menuFont).elidedText(text, Qt::ElideRight, textRect.width(), Qt::TextShowMnemonic);
        p->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextShowMnemonic | Qt::TextSingleLine, elided);
        p->restore();
        if (item->menuItemType == QStyleOptionMenuItem::SubMenu) paintChevron(*p, QPointF(r.right() - scaled(16), r.center().y()), scaled(8), Qt::RightArrow, enabled ? c.textMuted : c.textDisabled);
        return;
    }
    case CE_MenuEmptyArea: case CE_MenuScroller: case CE_MenuTearoff: p->fillRect(option->rect, c.surfaceRaised); return;
    case CE_MenuBarEmptyArea: p->fillRect(option->rect, c.bg); return;
    case CE_MenuBarItem: {
        const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
        if (!item) break;
        p->fillRect(option->rect, c.bg);
        if (option->state & (State_Selected | State_Sunken)) rounded(p, QRectF(option->rect).adjusted(1, 3, -1, -3), c.selected, {}, 5);
        p->save();
        p->setPen(option->state & State_Enabled ? c.text : c.textDisabled);
        p->drawText(option->rect, Qt::AlignCenter | Qt::TextShowMnemonic, item->text);
        p->restore();
        return;
    }
    case CE_TabBarTabShape: {
        const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
        if (!tab || (tab->shape != QTabBar::RoundedNorth && tab->shape != QTabBar::TriangularNorth && tab->shape != QTabBar::RoundedSouth)) break;
        const QRectF r = QRectF(option->rect).adjusted(0, 2, 0, -2);
        const bool first = tab->position == QStyleOptionTab::Beginning || tab->position == QStyleOptionTab::OnlyOneTab;
        const bool last = tab->position == QStyleOptionTab::End || tab->position == QStyleOptionTab::OnlyOneTab;
        rounded(p, r, mix(c.bg, c.surface, 0.6), {}, Metric::trackRadius, 1, sides(first, last));
        if (option->state & State_Selected) {
            rounded(p, r.adjusted(Metric::segmentInset, Metric::segmentInset, -Metric::segmentInset, -Metric::segmentInset), c.selected, keyboardState(option) ? c.accent : mix(c.borderStrong, c.selected, 0.7), Metric::segmentRadius);
        } else if (option->state & State_MouseOver) {
            rounded(p, r.adjusted(Metric::segmentInset, Metric::segmentInset, -Metric::segmentInset, -Metric::segmentInset), mix(c.surface, c.surfaceRaised, 0.6), {}, Metric::segmentRadius);
        }
        return;
    }
    case CE_TabBarTabLabel: {
        const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
        if (!tab) break;
        const bool selected = option->state & State_Selected;
        const auto f = labelFont(selected);
        const QColor ink = !(option->state & State_Enabled) ? c.textDisabled : selected ? c.text : option->state & State_MouseOver ? c.textSecondary : c.textMuted;
        QRect r = option->rect;
        if (!tab->icon.isNull()) {
            const int width = QFontMetrics(f).horizontalAdvance(QString(tab->text).remove('&')) + tab->iconSize.width() + 8;
            const int x = r.center().x() - width / 2;
            p->drawPixmap(QPoint(x, r.center().y() - tab->iconSize.height() / 2), tab->icon.pixmap(tab->iconSize, dpr(widget)));
            r.setLeft(x + tab->iconSize.width() + 8);
            paintText(*p, r, QString(tab->text).remove('&'), ink, f, Qt::AlignLeft | Qt::AlignVCenter);
            return;
        }
        paintText(*p, r.adjusted(8, 0, -8, 0), QString(tab->text).remove('&'), ink, f, Qt::AlignHCenter | Qt::AlignVCenter);
        return;
    }
    case CE_HeaderSection: {
        p->fillRect(option->rect, widget && widget->parentWidget() ? widget->parentWidget()->palette().color(QPalette::Base) : c.bg);
        p->save();
        p->setPen(c.border);
        p->drawLine(option->rect.bottomLeft(), option->rect.bottomRight());
        p->restore();
        return;
    }
    case CE_HeaderLabel: {
        const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option);
        if (!header) break;
        paintText(*p, QRectF(option->rect).adjusted(8, 0, -8, 0), header->text, c.textMuted, font(Type::metadata), Qt::Alignment(header->textAlignment) | Qt::AlignVCenter);
        return;
    }
    case CE_HeaderEmptyArea: p->fillRect(option->rect, c.bg); return;
    case CE_ItemViewItem: {
        const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option);
        if (!item) break;
        QStyleOptionViewItem copy(*item);
        for (const auto group : {QPalette::Active, QPalette::Inactive}) {
            copy.palette.setColor(group, QPalette::HighlightedText, c.text);
            copy.palette.setColor(group, QPalette::Highlight, c.selected);
        }
        QProxyStyle::drawControl(element, &copy, p, widget);
        return;
    }
    case CE_ProgressBarGroove: {
        const QRectF r = option->rect;
        const qreal h = std::min<qreal>(r.height(), 8);
        rounded(p, QRectF(r.left(), r.center().y() - h / 2, r.width(), h), c.surfaceRaised, {}, h / 2);
        return;
    }
    case CE_ProgressBarContents: {
        const auto* bar = qstyleoption_cast<const QStyleOptionProgressBar*>(option);
        if (!bar) break;
        if (bar->minimum == 0 && bar->maximum == 0) {
            auto* progress = qobject_cast<QProgressBar*>(const_cast<QWidget*>(widget));
            const bool animate = progressAnimationEnabled(widget, option);
            qreal phase = progress ? progress->property("uiBusyPhase").toDouble() : 0;
            if (progress) {
                auto* timer = progress->findChild<QTimer*>("uiBusyTimer", Qt::FindDirectChildrenOnly);
                if (!timer) {
                    timer = new QTimer(progress);
                    timer->setObjectName("uiBusyTimer");
                    timer->setInterval(60);
                    QObject::connect(timer, &QTimer::timeout, progress, [progress, timer] {
                        if (!progress->isVisible() || !progress->isEnabled() || progress->minimum() != 0 || progress->maximum() != 0
                            || !progressAnimationEnabled(progress)) { timer->stop(); return; }
                        progress->setProperty("uiBusyPhase", std::fmod(progress->property("uiBusyPhase").toDouble() + 0.015, 1.0));
                        progress->update();
                    });
                }
                if (animate && progress->isVisible() && progress->isEnabled()) { if (!timer->isActive()) timer->start(); }
                else timer->stop();
            }
            // Qt 6.4 has no reduced-motion preference API. Honour disabled style
            // animation; otherwise a quiet four-second sweep avoids flashing.
            const QRectF r = option->rect;
            const qreal h = std::min<qreal>(r.height(), 8), length = std::min(r.width(), std::max(h, r.width() * 0.28));
            const qreal position = animate ? (1 - std::cos(phase * 2 * 3.141592653589793)) / 2 : 0.5;
            const qreal x = r.left() + (r.width() - length) * (bar->invertedAppearance ? 1 - position : position);
            rounded(p, QRectF(x, r.center().y() - h / 2, length, h), option->state & State_Enabled ? c.text : c.textDisabled, {}, h / 2);
            return;
        }
        const QRectF r = option->rect;
        const qreal h = std::min<qreal>(r.height(), 8);
        const qreal fraction = std::clamp(double(qint64(bar->progress) - bar->minimum) / std::max<qint64>(1, qint64(bar->maximum) - bar->minimum), 0.0, 1.0);
        if (fraction <= 0) return;
        rounded(p, QRectF(r.left(), r.center().y() - h / 2, std::max(h, r.width() * fraction), h), option->state & State_Enabled ? c.text : c.textDisabled, {}, h / 2);
        return;
    }
    case CE_ProgressBarLabel: {
        const auto* bar = qstyleoption_cast<const QStyleOptionProgressBar*>(option);
        if (!bar || !bar->textVisible || option->rect.height() < 14) return;
        paintText(*p, option->rect, bar->text, c.textSecondary, font(Type::metadata), Qt::AlignCenter);
        return;
    }
    case CE_Splitter: {
        p->save();
        p->setPen(c.border);
        const auto r = option->rect;
        if (option->state & State_Horizontal) p->drawLine(r.center().x(), r.top(), r.center().x(), r.bottom());
        else p->drawLine(r.left(), r.center().y(), r.right(), r.center().y());
        p->restore();
        return;
    }
    case CE_ShapedFrame: {
        const auto* frame = qstyleoption_cast<const QStyleOptionFrame*>(option);
        const auto name = role(widget);
        const QRectF r = option->rect;
        if (name == "status") {
            const auto tone = widget->property("feedbackTone").toString();
            const QColor fill = tone == "success" ? c.successSurface : tone == "error" ? c.dangerSurface : c.surface;
            rounded(p, r, fill, {}, Metric::containerRadius);
            return;
        }
        if (name == "notice") {
            rounded(p, r, c.surfaceRaised, {}, Metric::containerRadius);
            return;
        }
        if (name == "card") {
            p->save();
            p->setPen(c.border);
            p->drawLine(r.topLeft(), r.topRight());
            p->restore();
            return;
        }
        if (name == "separator") { p->fillRect(option->rect, c.border); return; }
        // A recessed area for media: previews and thumbnails sit on it.
        if (name == "well") { rounded(p, r, c.well, {}, Metric::containerRadius); return; }
        if (name == "pill") { rounded(p, r, c.selected, {}, Metric::smallRadius); return; }
        if (name == "chip") { rounded(p, QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), {}, c.borderStrong, Metric::smallRadius, 1); return; }
        if (name == "unitSuffix") {
            rounded(p, r, widget->isEnabled() ? c.surfaceRaised : c.surface, widget->isEnabled() ? controlOutline() : controlStroke(), Metric::radius, 1, RightCorners);
            return;
        }
        if (frame && (frame->frameShape == QFrame::HLine || frame->frameShape == QFrame::VLine)) {
            p->save();
            p->setPen(c.border);
            if (frame->frameShape == QFrame::HLine) p->drawLine(QPointF(r.left(), r.center().y()), QPointF(r.right(), r.center().y()));
            else p->drawLine(QPointF(r.center().x(), r.top()), QPointF(r.center().x(), r.bottom()));
            p->restore();
            return;
        }
        if (frame && frame->frameShape == QFrame::NoFrame) return;
        if (frame && (frame->frameShape == QFrame::StyledPanel || frame->frameShape == QFrame::Panel || frame->frameShape == QFrame::Box || frame->frameShape == QFrame::WinPanel)) {
            drawPrimitive(PE_Frame, option, p, widget);
            return;
        }
        break;
    }
    case CE_RubberBand:
        rounded(p, option->rect, QColor(c.accent.red(), c.accent.green(), c.accent.blue(), 40), c.accent, 2);
        return;
    case CE_ComboBoxLabel: {
        const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (!combo || combo->editable) break;
        QRect r = subControlRect(CC_ComboBox, combo, SC_ComboBoxEditField, widget);
        if (!combo->currentIcon.isNull()) {
            const auto pixmap = combo->currentIcon.pixmap(combo->iconSize, dpr(widget), option->state & State_Enabled ? QIcon::Normal : QIcon::Disabled);
            p->drawPixmap(QPoint(r.left(), r.center().y() - combo->iconSize.height() / 2), pixmap);
            r.setLeft(r.left() + combo->iconSize.width() + 8);
        }
        const auto f = compactControl(widget) ? font(Type::technical) : widget ? widget->font() : QApplication::font();
        paintText(*p, r, combo->currentText, option->state & State_Enabled ? c.text : lockedLook(option, widget) ? c.textMuted : c.textDisabled, f, Qt::AlignLeft | Qt::AlignVCenter);
        return;
    }
    case CE_SizeGrip: return;
    default: break;
    }
    QProxyStyle::drawControl(element, option, p, widget);
}

void Style::drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* p, const QWidget* widget) const {
    const auto& c = t();
    switch (control) {
    case CC_ToolButton: {
        const auto* tool = qstyleoption_cast<const QStyleOptionToolButton*>(option);
        if (!tool || tool->toolButtonStyle == Qt::ToolButtonTextUnderIcon) break;
        if (widget && widget->property("preferenceDisclosure").toBool()) {
            const auto body = option->rect.adjusted(space(Space::l), space(Space::m), -space(Space::l), -space(Space::m));
            paintText(*p, body.adjusted(0, 0, -scaled(24), 0), tool->text, tool->state & State_Enabled ? c.text : c.textDisabled, font(), Qt::AlignLeft | Qt::AlignVCenter);
            const QRect icon(body.right() + 1 - tool->iconSize.width(), body.center().y() - tool->iconSize.height() / 2, tool->iconSize.width(), tool->iconSize.height());
            tool->icon.paint(p, icon, Qt::AlignCenter, tool->state & State_Enabled ? QIcon::Normal : QIcon::Disabled);
            if (keyboardState(option)) rounded(p, QRectF(option->rect).adjusted(1, 1, -1, -1), {}, c.accent, Metric::containerRadius);
            return;
        }
        if (widget && widget->property("preferenceAddRow").toBool()) {
            // Keep the quiet button's hover and pressed fill; the add row draws its own focus ring.
            QStyleOption panel(*option);
            panel.state &= ~State_HasFocus;
            if (tool->activeSubControls & SC_ToolButtonMenu) panel.state |= State_Sunken;
            if (!(tool->state & State_Enabled)) panel.state &= ~(State_MouseOver | State_Sunken);
            drawPrimitive(PE_PanelButtonTool, &panel, p, widget);
            const auto body = option->rect.adjusted(space(Space::l), 0, -space(Space::l), 0);
            tool->icon.paint(p, QRect(body.left(), body.center().y() - tool->iconSize.height() / 2, tool->iconSize.width(), tool->iconSize.height()), Qt::AlignCenter, tool->state & State_Enabled ? QIcon::Normal : QIcon::Disabled);
            paintText(*p, body.adjusted(tool->iconSize.width() + space(Space::s), 0, 0, 0), tool->text, tool->state & State_Enabled ? c.textSecondary : c.textDisabled, font(), Qt::AlignLeft | Qt::AlignVCenter);
            if (keyboardState(option)) rounded(p, QRectF(option->rect).adjusted(1, 1, -1, -1), {}, c.accent, Metric::containerRadius);
            return;
        }
        const bool split = tool->features & QStyleOptionToolButton::MenuButtonPopup;
        const bool chevron = (tool->features & QStyleOptionToolButton::HasMenu) && !split && !(widget && widget->property("noChevron").toBool())
                             && !tool->text.isEmpty() && tool->toolButtonStyle != Qt::ToolButtonIconOnly;
        QStyleOption panel(*option);
        if (tool->activeSubControls & SC_ToolButtonMenu) panel.state |= State_Sunken;
        if (!(tool->state & State_Enabled)) panel.state &= ~(State_MouseOver | State_Sunken);
        drawPrimitive(PE_PanelButtonTool, &panel, p, widget);
        const auto look = buttonLook(buttonRole(widget, option), &panel, tool->state & State_AutoRaise, widget);
        QStyleOptionToolButton label(*tool);
        if (split || chevron) label.rect = option->rect.adjusted(0, 0, -(scaled(Metric::splitZone) - scaled(4)), 0);
        if (split) label.rect = subControlRect(CC_ToolButton, tool, SC_ToolButton, widget);
        drawControl(CE_ToolButtonLabel, &label, p, widget);
        if (split) {
            const auto menu = subControlRect(CC_ToolButton, tool, SC_ToolButtonMenu, widget);
            QPointF centre = QRectF(menu).center() + QPointF(0, 0.5);
            if (attachedChevron(widget)) {
                // Retain the full menu target. Put the spare room after the
                // arrow so it reads with its label, even with a crowded bar.
                centre.rx() += scaled(3) * (tool->direction == Qt::RightToLeft ? 1 : -1);
            } else {
                p->save();
                p->setPen(mix(look.fill.isValid() && look.fill.alpha() ? look.fill : c.surfaceRaised, look.text, 0.25));
                p->drawLine(menu.left(), menu.top() + 9, menu.left(), menu.bottom() - 9);
                p->restore();
            }
            paintChevron(*p, centre, scaled(8), Qt::DownArrow, look.text);
        } else if (chevron) {
            paintChevron(*p, QPointF(option->rect.right() - scaled(Metric::splitZone) / 2.0 + 2, option->rect.center().y() + 0.5), scaled(8), Qt::DownArrow, look.text);
        }
        return;
    }
    case CC_ComboBox: {
        const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (!combo) break;
        const bool focused = combo->editable ? (option->state & State_HasFocus) : keyboardState(option) || (option->state & State_On);
        if (combo->frame) field(p, option->rect, option, widget, focused);
        // A locked value can't be opened: no chevron.
        if (lockedLook(option, widget)) return;
        const auto arrow = subControlRect(CC_ComboBox, combo, SC_ComboBoxArrow, widget);
        paintChevron(*p, QRectF(arrow).center() + QPointF(-2, 0.5), scaled(9), Qt::DownArrow, option->state & State_Enabled ? c.textSecondary : c.textDisabled);
        return;
    }
    case CC_SpinBox: {
        const auto* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option);
        if (!spin || !spin->frame) break;
        field(p, option->rect, option, widget, option->state & State_HasFocus, widget && widget->property("hasUnit").toBool());
        if (spin->buttonSymbols == QAbstractSpinBox::NoButtons || lockedLook(option, widget)) return;
        for (const auto sub : {SC_SpinBoxUp, SC_SpinBoxDown}) {
            const auto box = subControlRect(CC_SpinBox, spin, sub, widget);
            const bool enabled = (option->state & State_Enabled) && (spin->stepEnabled & (sub == SC_SpinBoxUp ? QAbstractSpinBox::StepUpEnabled : QAbstractSpinBox::StepDownEnabled));
            if (enabled && (spin->activeSubControls & sub) && (option->state & (State_MouseOver | State_Sunken)))
                rounded(p, QRectF(box).adjusted(space(Space::xs) / 2.0, 0, 0, 0), mix(c.surfaceRaised, c.selected, (option->state & State_Sunken) ? 1.0 : 0.5), {}, 4);
            p->setPen(QPen(enabled ? c.textSecondary : c.textDisabled, 1.5, Qt::SolidLine, Qt::RoundCap));
            const QPointF centre = QRectF(box).center();
            p->drawLine(centre + QPointF(-scaled(4), 0), centre + QPointF(scaled(4), 0));
            if (sub == SC_SpinBoxUp) p->drawLine(centre + QPointF(0, -scaled(4)), centre + QPointF(0, scaled(4)));
        }
        return;
    }
    case CC_ScrollBar: {
        const auto* bar = qstyleoption_cast<const QStyleOptionSlider*>(option);
        if (!bar) break;
        const auto slider = subControlRect(CC_ScrollBar, bar, SC_ScrollBarSlider, widget);
        if (slider.isEmpty() || bar->minimum == bar->maximum) return;
        const bool active = (bar->activeSubControls & SC_ScrollBarSlider) && (option->state & (State_MouseOver | State_Sunken));
        const QRectF handle = bar->orientation == Qt::Horizontal
            ? QRectF(slider.left() + 2, slider.bottom() - 7, slider.width() - 4, 6)
            : QRectF(slider.right() - 7, slider.top() + 2, 6, slider.height() - 4);
        rounded(p, handle, active ? c.textMuted : c.borderStrong, {}, 3);
        return;
    }
    case CC_Slider: {
        const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option);
        if (!slider) break;
        const auto track = subControlRect(CC_Slider, slider, SC_SliderGroove, widget);
        const auto handle = subControlRect(CC_Slider, slider, SC_SliderHandle, widget);
        const bool horizontal = slider->orientation == Qt::Horizontal;
        const auto groove = horizontal ? track.adjusted((handle.width() - 1) / 2, 0, -handle.width() / 2, 0)
                                       : track.adjusted(0, (handle.height() - 1) / 2, 0, -handle.height() / 2);
        const bool enabled = option->state & State_Enabled;
        if (horizontal) {
            const qreal y = groove.center().y() - 1.5;
            rounded(p, QRectF(groove.left() + 2, y, groove.width() - 4, 3), c.controlOutline, {}, 1.5);
            const qreal filled = slider->upsideDown ? groove.right() - handle.center().x() : handle.center().x() - groove.left();
            rounded(p, QRectF(slider->upsideDown ? handle.center().x() : groove.left() + 2, y, std::max<qreal>(0, filled - 2), 3), enabled ? c.accent : c.textDisabled, {}, 1.5);
        } else {
            const qreal x = groove.center().x() - 1.5;
            rounded(p, QRectF(x, groove.top() + 2, 3, groove.height() - 4), c.controlOutline, {}, 1.5);
        }
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(keyboardState(option) ? QPen(c.accent, 2) : Qt::NoPen);
        p->setBrush(enabled ? c.text : c.textDisabled);
        p->drawEllipse(QRectF(handle).center(), 6, 6);
        p->restore();
        return;
    }
    case CC_GroupBox: break;
    default: break;
    }
    QProxyStyle::drawComplexControl(control, option, p, widget);
}

BrowserFeedback::BrowserFeedback(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    message_ = new QLabel(putgd::strings::ui::ui::couldnt_open_the_browser(), this);
    message_->setWordWrap(true);
    message_->setTextFormat(Qt::PlainText);
    Ui::role(message_, "danger");
    layout->addWidget(message_);
    copy_ = new QPushButton(Ui::icon("copy"), putgd::strings::ui::ui::copy_link(), this);
    Ui::role(copy_, "textAction");
    copy_->setProperty("uiFlush", true);
    layout->addWidget(copy_, 0, Qt::AlignLeft);
    connect(copy_, &QPushButton::clicked, this, [this] { qApp->clipboard()->setText(url_.toString(QUrl::FullyEncoded)); });
    hide();
}
void BrowserFeedback::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    QTimer::singleShot(0, this, [this] {
        if (!isVisible()) return;
        for (auto* owner = parentWidget(); owner; owner = owner->parentWidget()) if (auto* scroll = qobject_cast<QScrollArea*>(owner)) {
            if (auto* layout = scroll->widget()->layout()) layout->activate();
            scroll->ensureWidgetVisible(this, 24, 24);
            break;
        }
    });
}
void BrowserFeedback::clear() { ++request_; hide(); }
std::function<void(const QJsonObject&)> BrowserFeedback::opening(const QUrl& url) {
    hide();
    url_ = url;
    const auto request = ++request_;
    return [guard = QPointer<BrowserFeedback>(this), request](const QJsonObject& result) {
        if (!guard || request != guard->request_) return;
        guard->setVisible(!result["opened"].toBool());
    };
}

void paintImageShadow(QPainter& painter, const QRectF& image) {
    if (Theme::scheme() != Theme::Scheme::Dark || image.isEmpty()) return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(Qt::NoBrush);
    // A bounded 12 px falloff: no full-frame image or effect allocation.
    for (int spread = 12; spread >= 0; --spread) {
        const int alpha = int(std::lround(89 * std::exp(-spread * spread / 32.0)));
        painter.setPen(QPen(QColor(0, 0, 0, alpha), 1));
        painter.drawPath(roundedPath(QRectF(image.translated(0, 2).adjusted(-spread, -spread, spread, spread)), spread, AllCorners, 0));
    }
    painter.restore();
}

bool motionAllowed(const QWidget* widget) { return progressAnimationEnabled(widget); }

// ---------------------------------------------------------------- Widgets
Surface::Surface(const char* role, Qt::Edges hairlines, QWidget* parent) : QWidget(parent), role_(role), edges_(hairlines) {}
void Surface::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const auto& c = t();
    if (property("floatingNotice").toBool()) {
        rounded(&p, rect(), c.surface, c.borderStrong, Metric::containerRadius);
        return;
    }
    if (property("preferenceCard").toBool()) {
        rounded(&p, rect(), Theme::preferenceCard(), Theme::preferenceBorder(), Metric::containerRadius);
        int previous = -1;
        if (auto* form = findChild<QFormLayout*>()) for (int row = 0; row < form->rowCount(); ++row) {
            auto* item = form->itemAt(row, QFormLayout::FieldRole);
            if (!item || !item->widget() || !form->isRowVisible(row)) continue;
            const auto* field = item->widget();
            const int y = field->mapTo(this, QPoint()).y();
            if (previous >= 0) { p.setPen(Theme::preferenceSeparator()); p.drawLine(space(Space::l), y, width() - space(Space::l), y); }
            previous = y;
        }
        return;
    }
    p.fillRect(rect(), role_ == "preferencePage" ? Theme::preferencePage() : role_ == "well" ? c.well : role_ == "surface" ? c.surface : role_ == "raised" ? c.surfaceRaised : c.bg);
    p.setPen(c.border);
    if (edges_ & Qt::TopEdge) p.drawLine(0, 0, width(), 0);
    if (edges_ & Qt::BottomEdge) p.drawLine(0, height() - 1, width(), height() - 1);
    if (edges_ & Qt::LeftEdge) p.drawLine(0, 0, 0, height());
    if (edges_ & Qt::RightEdge) p.drawLine(width() - 1, 0, width() - 1, height());
}
QFrame* rule(QWidget* parent, Qt::Orientation orientation) {
    auto* line = new QFrame(parent);
    line->setFrameShape(orientation == Qt::Horizontal ? QFrame::HLine : QFrame::VLine);
    if (orientation == Qt::Horizontal) line->setFixedHeight(1);
    else line->setFixedWidth(1);
    return line;
}
QLabel* label(const QString& text, const char* role, QWidget* parent) {
    auto* widget = new QLabel(text, parent);
    Ui::role(widget, role);
    return widget;
}
QToolButton* toolButton(const QString& text, const QString& glyph, const char* role, QWidget* parent) {
    auto* button = new QToolButton(parent);
    // A literal "&" (Capture region & edit) is not a mnemonic marker.
    button->setText(QString(text).replace('&', QLatin1String("&&")));
    button->setAccessibleName(text);
    if (!glyph.isEmpty()) button->setIcon(Ui::icon(glyph));
    button->setIconSize(QSize(Metric::icon, Metric::icon));
    button->setToolButtonStyle(text.isEmpty() ? Qt::ToolButtonIconOnly : glyph.isEmpty() ? Qt::ToolButtonTextOnly : Qt::ToolButtonTextBesideIcon);
    button->setFocusPolicy(Qt::StrongFocus);
    if (role) button->setProperty("visualRole", role);
    return button;
}

namespace {
// The full text of a revealable label: a raised panel with a hairline, the
// text selectable by mouse and keyboard, closed by Escape or a click outside.
class FullTextPopup final : public Surface {
public:
    FullTextPopup(const QString& text, const QString& title, QWidget* owner) : Surface("raised", Qt::TopEdge | Qt::BottomEdge | Qt::LeftEdge | Qt::RightEdge, owner) {
        setWindowFlags(Qt::Popup | Qt::FramelessWindowHint);
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("elidedLabelFullText");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(space(Space::s), space(Space::s), space(Space::s), space(Space::s));
        layout->setSpacing(space(Space::s));
        if (!title.isEmpty()) layout->addWidget(Ui::label(title, "meta", this));
        label_ = new QLabel(text, this);
        label_->setObjectName("elidedLabelFullTextValue");
        label_->setTextFormat(Qt::PlainText);
        label_->setWordWrap(true);
        readOnlyText(label_);
        label_->setAccessibleName(text);
        auto* scroll = new QScrollArea(this);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setWidget(label_);
        if (!title.isEmpty()) { scroll->setProperty("uiFieldFrame", true); scroll->setFrameShape(QFrame::StyledPanel); label_->setMargin(8); }
        layout->addWidget(scroll);
        label_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        setAccessibleName(text);
    }
    QLabel* label() const { return label_; }
protected:
    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Escape || event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) { close(); return; }
        Surface::keyPressEvent(event);
    }
private:
    QLabel* label_;
};
}
namespace {
class AccessibleElidedLabel final : public QAccessibleWidget {
public:
    explicit AccessibleElidedLabel(ElidedLabel* label) : QAccessibleWidget(label) {}
    QAccessible::Role role() const override { return label()->revealable() ? QAccessible::Button : QAccessible::StaticText; }
    QStringList actionNames() const override {
        auto actions = QAccessibleWidget::actionNames();
        if (label()->revealable() && !actions.contains(QAccessibleActionInterface::pressAction())) actions.prepend(QAccessibleActionInterface::pressAction());
        return actions;
    }
    QString localizedActionName(const QString& action) const override {
        return action == QAccessibleActionInterface::pressAction() && label()->revealable() ? label()->revealActionName() : QAccessibleWidget::localizedActionName(action);
    }
    void doAction(const QString& action) override {
        if (label()->revealable() && action == QAccessibleActionInterface::pressAction()) label()->reveal();
        else QAccessibleWidget::doAction(action);
    }
    QStringList keyBindingsForAction(const QString& action) const override {
        return action == QAccessibleActionInterface::pressAction() && label()->revealable() ? QStringList{putgd::strings::ui::ui::enter(), putgd::strings::ui::ui::space()} : QAccessibleWidget::keyBindingsForAction(action);
    }
private:
    ElidedLabel* label() const { return static_cast<ElidedLabel*>(widget()); }
};
}
ElidedLabel::ElidedLabel(QWidget* parent) : QLabel(parent) {
    static const bool factory = [] {
        QAccessible::installFactory([](const QString&, QObject* object) -> QAccessibleInterface* {
            if (auto* label = qobject_cast<ElidedLabel*>(object)) return new AccessibleElidedLabel(label);
            return nullptr;
        });
        return true;
    }();
    Q_UNUSED(factory);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
}
QSize ElidedLabel::sizeHint() const { return QLabel::sizeHint() + QSize(revealable_ ? scaled(14) + 18 : 0, 0); }
QSize ElidedLabel::minimumSizeHint() const { return {std::min(QLabel::minimumSizeHint().width(), fontMetrics().averageCharWidth() * 8) + (revealable_ ? scaled(14) + 18 : 0), QLabel::minimumSizeHint().height()}; }
QRect ElidedLabel::textRect() const {
    if (!revealable_) return contentsRect();
    auto box = contentsRect().adjusted(6, 0, -scaled(14) - 12, 0);
    // Keep the summary and its disclosure together even in a stretching footer.
    if (!wordWrap()) box.setWidth(std::min(box.width(), int(std::ceil(QFontMetricsF(font()).horizontalAdvance(text())))));
    return box;
}
bool ElidedLabel::event(QEvent* event) {
    if (revealable_ && (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverLeave)) update();
    return QLabel::event(event);
}
void ElidedLabel::setText(const QString& text) {
    QLabel::setText(text);
    setToolTip(text);
    setAccessibleName(text);
}
void ElidedLabel::setRevealable(bool on) {
    revealable_ = on;
    // Headings stay out of the tab order; an actionable summary is a stop.
    setFocusPolicy(on ? Qt::StrongFocus : Qt::NoFocus);
    setCursor(on ? Qt::PointingHandCursor : Qt::ArrowCursor);
    setAttribute(Qt::WA_Hover, on);
    setAccessibleDescription(on ? putgd::strings::ui::ui::output_details_press_enter_to() : QString());
    setMinimumHeight(on ? 32 : 0);
    updateGeometry();
    update();
}
int ElidedLabel::heightForWidth(int width) const { return QLabel::heightForWidth(width - (revealable_ ? scaled(14) + 18 : 0)); }
bool ElidedLabel::elided() const { return QFontMetricsF(font()).horizontalAdvance(text()) > textRect().width(); }
void ElidedLabel::reveal() {
    if ((!revealable_ && revealTitle_.isEmpty()) || text().isEmpty()) return;
    if (popup_) popup_->close();
    auto* popup = new FullTextPopup(revealText_.isEmpty() ? text() : revealText_, revealTitle_, this);
    popup_ = popup;
    const auto screen = (window() && window()->screen() ? window()->screen() : QGuiApplication::primaryScreen())->availableGeometry();
    const auto margins = popup->layout()->contentsMargins();
    const int padding = margins.left() + margins.right() + 2 * popup->label()->margin() + space(Space::s);
    const int natural = int(std::ceil(QFontMetricsF(popup->label()->font()).size(Qt::TextExpandTabs, popup->label()->text()).width()));
    const int maximum = std::max(1, std::min(scaled(560), screen.width() - 16));
    const int width = std::clamp(natural + padding, std::min(scaled(360), maximum), maximum);
    popup->setFixedWidth(width);
    const int maxHeight = std::min(screen.height() - 16, window() ? window()->height() - 16 : screen.height() - 16);
    popup->label()->setMinimumHeight(popup->label()->heightForWidth(std::max(1, width - padding)));
    popup->resize(width, std::min(maxHeight, popup->label()->minimumHeight() + (revealTitle_.isEmpty() ? 20 : scaled(48))));
    // Above a label in the lower half of its window (the status band), below
    // one higher up; the other side when the screen has no room.
    const QPoint above = mapToGlobal(QPoint(0, -popup->height() - 4)), below = mapToGlobal(QPoint(0, height() + 4));
    const bool lower = window() && mapTo(window(), QPoint(0, 0)).y() > window()->height() / 2;
    QPoint at = lower ? above : below;
    if (lower && at.y() < screen.top()) at = below;
    else if (!lower && at.y() + popup->height() > screen.bottom()) at = above;
    at.setX(std::clamp(at.x(), screen.left() + 8, std::max(screen.left() + 8, screen.right() - width - 8)));
    at.setY(std::max(at.y(), screen.top() + 8));
    popup->move(at);
    popup->show();
    popup->label()->setFocus(Qt::PopupFocusReason);
}
void ElidedLabel::keyPressEvent(QKeyEvent* event) {
    if (revealable_ && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space)) { reveal(); return; }
    QLabel::keyPressEvent(event);
}
void ElidedLabel::mouseReleaseEvent(QMouseEvent* event) {
    if (revealable_ && event->button() == Qt::LeftButton && rect().contains(event->position().toPoint())) { reveal(); return; }
    QLabel::mouseReleaseEvent(event);
}
void ElidedLabel::focusInEvent(QFocusEvent* event) { QLabel::focusInEvent(event); update(); }
void ElidedLabel::focusOutEvent(QFocusEvent* event) { QLabel::focusOutEvent(event); update(); }
void ElidedLabel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (revealable_) {
        if (isEnabled() && underMouse()) rounded(&p, rect(), t().surfaceRaised, {}, 4);
        const auto box = textRect();
        if (wordWrap()) {
            paintChevron(p, QPointF(box.right() + 7 + scaled(14) / 2.0, box.center().y()), scaled(8), Qt::DownArrow, isEnabled() ? t().textSecondary : t().textDisabled);
        } else Ui::icon("info").paint(&p, QRect(box.right() + 7, box.center().y() - scaled(14) / 2, scaled(14), scaled(14)), Qt::AlignCenter, isEnabled() ? QIcon::Normal : QIcon::Disabled);
    }
    // A revealable summary's keyboard focus: the amber ring around its text.
    if (revealable_ && keyboardFocus(this)) {
        rounded(&p, rect(), {}, t().accent, 4);
    }
    const QColor ink = property("headerInactive").toBool() ? t().textMuted : palette().color(isEnabled() ? QPalette::Normal : QPalette::Disabled, foregroundRole());
    if (wordWrap()) {
        p.setFont(font());
        p.setPen(ink);
        p.drawText(textRect(), alignment() | Qt::TextWordWrap, text());
    } else paintText(p, textRect(), text(), ink, font(), alignment(), elideMode_);
}

namespace {
class WarningLabel final : public QLabel {
public:
    WarningLabel(const QString& text, QWidget* parent) : QLabel(text, parent) { setWordWrap(true); }
protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::DynamicPropertyChange || event->type() == QEvent::FontChange) {
            const int gap = property("uiWarningGap").isValid() ? property("uiWarningGap").toInt() : 8;
            // uiWarningTop sets a gap above the line, kept through role and font changes.
            setContentsMargins(role(this) == "warning" ? scaled(Metric::icon) + gap : 0, property("uiWarningTop").toInt(), 0, 0);
        }
        return QLabel::event(event);
    }
    void paintEvent(QPaintEvent* event) override {
        QLabel::paintEvent(event);
        if (role(this) != "warning") return;
        QPainter p(this);
        const int side = scaled(Metric::icon);
        const auto glyph = IconArt::symbol("alert", t().warning, std::max(1, (side + 23) / 24), t().warning);
        p.drawImage(QRect(0, contentsMargins().top() + std::max(0, (fontMetrics().height() - side) / 2), side, side), glyph);
    }
};
}
void readOnlyText(QLabel* label) {
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    label->setFocusPolicy(Qt::StrongFocus);
    // Keyboard selection gives QLabel a caret, which reads as an editable field.
    for (auto* control : label->findChildren<QObject*>(QString(), Qt::FindDirectChildrenOnly))
        if (QByteArray(control->metaObject()->className()) == "QWidgetTextControl") control->setProperty("cursorWidth", 0);
}
QLabel* warningLabel(const QString& text, QWidget* parent) {
    auto* label = new WarningLabel(text, parent);
    Ui::role(label, "warning");
    return label;
}
Banner::Banner(Tone tone, const QString& text, QWidget* parent) : QWidget(parent), tone_(tone) {
    setAccessibleName(text);
    row_ = new QGridLayout(this);
    row_->setContentsMargins(space(Space::m) + scaled(Metric::icon) + space(Space::s), space(Space::s), space(Space::m), space(Space::s));
    row_->setHorizontalSpacing(space(Space::s));
    row_->setVerticalSpacing(space(Space::xs));
    row_->setColumnStretch(0, 1);
    text_ = label(text, "body", this);
    text_->setTextFormat(Qt::PlainText);
    text_->setWordWrap(true);
    text_->setMinimumWidth(0);
    content_ = text_;
    row_->addWidget(content_, 0, 0, Qt::AlignVCenter);
    action_ = new QPushButton(this);
    Ui::role(action_, "textAction");
    row_->addWidget(action_, 0, 1, Qt::AlignTop);
    action_->hide();
    dismiss_ = toolButton({}, {}, "quiet", this);
    dismiss_->setIcon(chromeIcon("close"));
    dismiss_->setFixedSize(scaled(Metric::iconTarget), scaled(Metric::iconTarget));
    row_->addWidget(dismiss_, 0, 2, Qt::AlignTop);
    setDismissible(false);
    styleContent();
    connect(&Theme::Notifier::instance(), &Theme::Notifier::changed, this, qOverload<>(&QWidget::update));
}
void Banner::setTone(Tone tone) { tone_ = tone; styleContent(); placeAction(); update(); }
void Banner::setText(const QString& text) { text_->setText(text); setAccessibleName(text); placeAction(); }
void Banner::setIcon(const QIcon& icon) { icon_ = icon; update(); }
void Banner::setTinted(bool tinted) { tinted_ = tinted; update(); }
void Banner::setAction(const QString& text) {
    action_->setText(text);
    action_->setVisible(!text.isEmpty());
    styleContent();
    placeAction();
}
void Banner::setDismissible(bool visible, const QString& name) {
    dismiss_->setAccessibleName(name);
    dismiss_->setToolTip(name);
    dismiss_->setVisible(visible);
    placeAction();
}
void Banner::setContentWidget(QWidget* widget) {
    if (!widget || widget == content_) return;
    row_->removeWidget(content_);
    content_->hide();
    content_ = widget;
    row_->addWidget(content_, 0, 0);
    content_->show();
    styleContent();
    placeAction();
}
void Banner::styleContent() {
    // Error content belongs to the component, including callers with custom rows.
    for (auto* label : findChildren<QLabel*>()) {
        label->setProperty("uiBannerMessage", tone_ == Tone::Error);
        label->style()->unpolish(label);
        label->style()->polish(label);
    }
    for (auto* button : findChildren<QAbstractButton*>()) {
        if (!qobject_cast<QPushButton*>(button) && !qobject_cast<QToolButton*>(button)) continue;
        button->setProperty("uiStrong", true);
        Ui::role(button, button == dismiss_ || button->text().isEmpty() ? "quiet" : "textAction");
    }
}
void Banner::announce(const QString& message) {
    if (!message.isEmpty()) setAccessibleName(message);
    announceShown(this, accessibleName());
}
void Banner::hideEvent(QHideEvent* event) { QWidget::hideEvent(event); announceShown(this, {}); }
void Banner::placeAction() {
    const auto margins = row_->contentsMargins();
    const int available = width() - margins.left() - margins.right() - (dismiss_->isHidden() ? 0 : dismiss_->sizeHint().width() + 8);
    const bool stacked = !action_->isHidden() && content_->sizeHint().width() + action_->sizeHint().width() + 8 > available;
    if (stacked == stacked_) return;
    stacked_ = stacked;
    row_->removeWidget(action_);
    row_->addWidget(action_, stacked ? 1 : 0, stacked ? 0 : 1, Qt::AlignLeft | Qt::AlignTop);
    row_->invalidate();
}
void Banner::resizeEvent(QResizeEvent* event) { QWidget::resizeEvent(event); placeAction(); }
void Banner::paintEvent(QPaintEvent*) {
    const auto& colors = t();
    const QColor tone = tone_ == Tone::Warning ? colors.warning : tone_ == Tone::Error ? colors.danger : tone_ == Tone::Success ? colors.success : colors.textMuted;
    // The rounded corners show whatever the banner sits on: a page on surface (Destinations in light)
    // kept white bg corners when the banner filled its whole rectangle first.
    QPainter painter(this);
    const bool fillOnly = tone_ == Tone::Error || tinted_;
    const QColor fill = fillOnly ? (tone_ == Tone::Error ? colors.dangerSurface : tone_ == Tone::Warning ? colors.warningSurface : tone_ == Tone::Success ? colors.successSurface : colors.surface) : colors.surface;
    const bool floating = property("floatingNotice").toBool();
    rounded(&painter, rect(), floating && !fillOnly ? colors.surfaceRaised : fill,
            floating ? colors.borderStrong : QColor{}, Metric::containerRadius);
    const int side = scaled(Metric::icon);
    QRect firstRow = content_->geometry();
    int lineHeight = text_->fontMetrics().lineSpacing();
    if (content_ != text_ && content_->layout() && content_->layout()->count()) {
        firstRow = content_->layout()->itemAt(0)->geometry().translated(content_->pos());
        lineHeight = firstRow.height();
    }
    const QRect glyph(space(Space::m), firstRow.y() + (lineHeight - side) / 2, side, side);
    if (!icon_.isNull()) icon_.paint(&painter, glyph);
    else if (tone_ == Tone::Success) paintChromeGlyph(painter, glyph, "check", tone);
    else if (tone_ == Tone::Info) {
        const int helpSide = scaled(14);
        painter.drawImage(QRect(glyph.center() - QPoint(helpSide / 2, helpSide / 2), QSize(helpSide, helpSide)), IconArt::symbol("info", colors.textMuted, std::max(1, (helpSide + 23) / 24)));
    } else painter.drawImage(glyph, IconArt::symbol("alert", tone, std::max(1, (side + 23) / 24), tone));
}
QString blurWarningText() {
    return putgd::strings::ui::ui::blurred_text_can_sometimes_be();
}
QWidget* blurWarning(const std::function<void()>& useRedact, QWidget* parent) {
    auto* warning = new QWidget(parent);
    auto* layout = new QVBoxLayout(warning);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(space(Space::s));
    auto* text = warningLabel(blurWarningText(), warning);
    text->setObjectName("blurWarningText");
    layout->addWidget(text);
    // It switches tools; unlike the review's Use Redact it converts nothing.
    auto* action = toolButton(putgd::strings::ui::ui::to_redact(), {}, "textAction", warning);
    action->setObjectName("useRedact");
    action->setToolTip(putgd::strings::ui::ui::existing_blurs_arent_converted());
    action->setAccessibleDescription(putgd::strings::ui::ui::switch_to_redact_warning());
    action->setProperty("uiFlush", true);
    auto* actions = new QHBoxLayout;
    actions->setContentsMargins(text->contentsMargins().left(), 0, 0, 0);
    actions->addWidget(action, 0, Qt::AlignLeft);
    actions->addStretch();
    layout->addLayout(actions);
    QObject::connect(action, &QToolButton::clicked, warning, useRedact);
    return warning;
}
void paintSelection(QPainter& painter, const QRectF& rect, bool keyboardFocused, qreal radius) {
    rounded(&painter, rect, t().selected, keyboardFocused ? t().accent : QColor(), radius);
}
void Dot::setColor(const QColor& color) {
    if (color == color_) return;
    color_ = color;
    update();
}
void Dot::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    rounded(&painter, rect(), color_, {}, std::min(width(), height()) / 2.0);
}

NavigationDelegate::NavigationDelegate(QObject* parent, int rowHeight) : QStyledItemDelegate(parent), rowHeight_(rowHeight) {}
QSize NavigationDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const {
    const bool two = !index.data(SecondLineRole).toString().isEmpty();
    const QFontMetrics metrics(Ui::font());
    const auto trailing = index.data(TrailingRole).toString();
    const int trailingWidth = trailing.isEmpty() ? 0 : QFontMetrics(Ui::font(index.data(StatusToneRole).isValid() ? Type::body : Type::caption)).horizontalAdvance(trailing) + space(Space::s);
    // Before the view lays its items out the option has no width: measure against the view's.
    const auto* view = qobject_cast<const QAbstractItemView*>(option.widget);
    const int width = option.rect.width() > 0 ? option.rect.width() : view ? view->viewport()->width() : 0;
    // The room paint() gives the label: 2 + 12 before the icon, 10 after it, 10 + 2 at the right edge.
    const bool wrap = index.data(WrapLabelRole).toBool() && width > 0 && QFontMetrics(Ui::labelFont(true)).horizontalAdvance(index.data().toString()) > width - scaled(Metric::icon) - 36 - trailingWidth;
    const int natural = wrap ? 2 * metrics.height() + 16 : two ? metrics.height() + QFontMetrics(Ui::font(Type::metadata)).height() + 22 : metrics.height() + 16;
    return {option.rect.width(), std::max(scaled(two && rowHeight_ < Metric::destinationRow ? Metric::destinationRow : rowHeight_), natural)};
}
void NavigationDelegate::paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const {
    const auto& c = t();
    const bool selected = option.state & QStyle::State_Selected, hover = option.state & QStyle::State_MouseOver;
    const bool enabled = option.state & QStyle::State_Enabled;
    const QRectF box = QRectF(option.rect).adjusted(2, 2, -2, -2);
    if (selected || hover) rounded(p, box, selected ? c.selected : mix(c.surface, c.surfaceRaised, 0.7), {}, 6);
    if (selected) p->fillRect(QRectF(box.left(), box.top() + 8, 2, box.height() - 16), c.accent);
    const auto* view = qobject_cast<const QAbstractItemView*>(option.widget);
    if (selected && view && keyboardFocus(view)) rounded(p, box, {}, c.accent, 6);
    const auto icon = index.data(Qt::DecorationRole).value<QIcon>();
    qreal x = box.left() + 12;
    if (!icon.isNull()) {
        const auto pixmap = icon.pixmap(QSize(scaled(Metric::icon), scaled(Metric::icon)), dpr(option.widget), !enabled ? QIcon::Disabled : selected ? QIcon::Selected : QIcon::Normal);
        p->drawPixmap(QPointF(x, box.center().y() - scaled(Metric::icon) / 2.0), pixmap);
        x += scaled(Metric::icon) + 10;
    }
    const auto first = index.data(Qt::DisplayRole).toString(), second = index.data(SecondLineRole).toString();
    const QColor ink = !enabled ? c.textDisabled : selected ? c.text : c.textSecondary;
    qreal right = box.right() - 10;
    if (const auto trailing = index.data(TrailingRole).toString(); !trailing.isEmpty()) {
        const auto tone = index.data(StatusToneRole);
        const auto font = Ui::font(tone.isValid() ? Type::body : Type::caption);
        const auto colour = !enabled ? c.textDisabled : index.data(TrailingDangerRole).toBool() || tone == "error" ? c.danger :
                            tone == "success" ? c.success : tone == "warning" ? c.warning : tone.isValid() ? c.textSecondary : c.textMuted;
        const qreal width = QFontMetricsF(font).horizontalAdvance(trailing);
        paintText(*p, QRectF(right - width, box.top(), width, box.height()), trailing, colour, font, Qt::AlignRight | Qt::AlignVCenter, Qt::ElideNone);
        right -= width + space(Space::s);
    }
    const QRectF text(x, box.top(), right - x, box.height());
    if (second.isEmpty() && index.data(WrapLabelRole).toBool()) {
        const auto labelFont = (selected ? Ui::labelFont(true) : Ui::font(Type::body));
        const QFontMetrics metrics(labelFont);
        if (metrics.horizontalAdvance(first) <= text.width()) paintText(*p, text, first, ink, labelFont);
        else {
            int split = first.lastIndexOf(' ');
            for (int i = first.indexOf(' '); i >= 0; i = first.indexOf(' ', i + 1)) {
                if (metrics.horizontalAdvance(first.left(i)) > text.width()) break;
                split = i;
            }
            const qreal top = text.center().y() - metrics.height();
            paintText(*p, QRectF(text.left(), top, text.width(), metrics.height()), first.left(split), ink, labelFont, Qt::AlignLeft | Qt::AlignVCenter, Qt::ElideNone);
            paintText(*p, QRectF(text.left(), top + metrics.height(), text.width(), metrics.height()), first.mid(split + 1), ink, labelFont, Qt::AlignLeft | Qt::AlignVCenter, Qt::ElideNone);
        }
    }
    else if (second.isEmpty()) paintText(*p, text, first, ink, (selected ? Ui::labelFont(true) : Ui::font(Type::body)));
    else {
        const qreal h = box.height();
        paintText(*p, QRectF(text.left(), box.top() + h * 0.18, text.width(), h * 0.36), first, ink, (selected ? Ui::labelFont(true) : Ui::font(Type::body)));
        paintText(*p, QRectF(text.left(), box.top() + h * 0.52, text.width(), h * 0.32), second, enabled ? c.textMuted : c.textDisabled, Ui::font(Type::metadata));
    }
}

void alignForms(QWidget* page, const QList<QFormLayout*>& sharedForms) {
    const auto forms = page->findChildren<QFormLayout*>();
    for (auto* form : forms) {
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignBaseline);
        for (int row = 0; row < form->rowCount(); ++row) {
            if (auto* label = form->itemAt(row, QFormLayout::LabelRole); label && label->widget()) label->widget()->setFixedHeight(scaled(Metric::control));
            auto* field = form->itemAt(row, QFormLayout::FieldRole);
            if (!field) continue;
            QList<QWidget*> controls;
            if (field->widget()) controls << field->widget() << field->widget()->findChildren<QWidget*>();
            for (auto* control : std::as_const(controls)) {
                const bool unitted = qobject_cast<QLineEdit*>(control) && control->parentWidget() && !qobject_cast<QComboBox*>(control->parentWidget())
                    && std::any_of(control->parentWidget()->children().cbegin(), control->parentWidget()->children().cend(), [](QObject* o) { return o->property("visualRole").toString() == "unitSuffix"; });
                if (!qobject_cast<QComboBox*>(control) && !qobject_cast<QAbstractSpinBox*>(control) && !unitted) continue;
                if (control->property("uiFullWidth").toBool()) continue;
                // A long choice is a preferred width, not the form's minimum.
                // Keep its natural size when there is room and let the style
                // elide the closed value when an enlarged-text form is narrow.
                if (qobject_cast<QComboBox*>(control) && !control->minimumWidth())
                    control->setMinimumWidth(std::min(control->minimumSizeHint().width(), scaled(160)));
                // A value with its unit is one compound control: cap and align
                // the pair, so the unit stays attached to its field.
                QWidget* target = control;
                if (auto* holder = control->parentWidget()) {
                    for (auto* sibling : holder->findChildren<QLabel*>(Qt::FindDirectChildrenOnly))
                        if (sibling->property("visualRole").toString() == "unitSuffix") { target = holder; break; }
                }
                target->setMaximumWidth(scaled(400));
                control = target;
                // A capped control starts at the field column, never centred in it.
                if (auto* parent = control->parentWidget()) {
                    QList<QLayout*> layouts = parent->findChildren<QLayout*>(Qt::FindDirectChildrenOnly);
                    if (parent->layout()) layouts.prepend(parent->layout());
                    for (int i = 0; i < layouts.size(); ++i) {
                        if (layouts[i]->setAlignment(control, Qt::AlignLeft | Qt::AlignBaseline)) break;
                        for (int j = 0; j < layouts[i]->count(); ++j) if (auto* nested = layouts[i]->itemAt(j)->layout()) layouts << nested;
                    }
                }
            }
        }
    }
    // Share within one form family, including its other provider forms.
    // Measure fields after their control sizing, and watch reflow and visibility.
    class FormMode final : public QObject {
    public:
        FormMode(QWidget* page, const QList<QFormLayout*>& forms, const QList<QFormLayout*>& sharedForms)
            : QObject(page), page_(page), forms_(forms), sharedForms_(sharedForms.isEmpty() ? forms : sharedForms), shared_(!sharedForms.isEmpty()) {
            page->installEventFilter(this);
            if (page->parentWidget()) page->parentWidget()->installEventFilter(this);
            for (auto* form : std::as_const(forms_)) {
                form->parentWidget()->installEventFilter(this);
                for (auto* child : form->parentWidget()->findChildren<QWidget*>()) child->installEventFilter(this);
                form->setRowWrapPolicy(QFormLayout::WrapAllRows);
            }
            schedule();
        }
    protected:
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest || event->type() == QEvent::Show || event->type() == QEvent::Hide || event->type() == QEvent::FontChange)
                schedule();
            return false;
        }
    private:
        void schedule() {
            if (pending_) return;
            pending_ = true;
            QTimer::singleShot(0, this, [this] { apply(); pending_ = false; });
        }
        bool measured(QFormLayout* form, int row) const {
            QWidget* body = form->parentWidget();
            for (auto* widget = body; widget; widget = widget->parentWidget())
                if (auto* scroll = qobject_cast<QScrollArea*>(widget)) { body = scroll->widget(); break; }
            return form->isRowVisible(row) && form->parentWidget()->isVisibleTo(body);
        }
        void apply() {
            QString measurement;
            for (auto* form : sharedForms_)
                for (int row = 0; row < form->rowCount(); ++row)
                    if (auto* item = form->itemAt(row, QFormLayout::LabelRole); item && item->widget()) {
                        auto* label = item->widget();
                        measurement += QString::number(measured(form, row)) + label->font().key();
                        for (auto* text : label->findChildren<QLabel*>()) measurement += text->text();
                        for (auto* text : label->findChildren<QAbstractButton*>()) measurement += text->text();
                        if (auto* text = qobject_cast<QLabel*>(label)) measurement += text->text();
                    }
            if (measurement != measurement_) {
                measurement_ = measurement;
                int gutter = 0;
                for (auto* form : sharedForms_)
                    for (int row = 0; row < form->rowCount(); ++row)
                        if (auto* item = form->itemAt(row, QFormLayout::LabelRole); item && item->widget()) {
                            auto* label = item->widget();
                            label->setFixedHeight(scaled(Metric::control));
                            label->setMinimumWidth(0);
                            int intrinsic = 0, parts = 0;
                            if (auto* text = qobject_cast<QLabel*>(label)) intrinsic = text->fontMetrics().horizontalAdvance(QString(text->text()).replace("&&", "&"));
                            else {
                                for (auto* text : label->findChildren<QLabel*>(Qt::FindDirectChildrenOnly)) { intrinsic += text->fontMetrics().horizontalAdvance(QString(text->text()).replace("&&", "&")); ++parts; }
                                for (auto* button : label->findChildren<QAbstractButton*>(Qt::FindDirectChildrenOnly)) { intrinsic += button->minimumWidth() == button->maximumWidth() ? button->width() : button->sizeHint().width(); ++parts; }
                                if (parts > 1 && label->layout()) intrinsic += (parts - 1) * label->layout()->spacing();
                            }
                            gutter = std::max(gutter, intrinsic);
                        }
                // The 16 px gap is included in the unscaled cap.
                gutter_ = std::max(0, std::min(gutter + 16, Metric::labelGutter) - 16);
                for (auto* form : sharedForms_)
                    for (int row = 0; row < form->rowCount(); ++row)
                        if (auto* item = form->itemAt(row, QFormLayout::LabelRole); item && item->widget()) {
                            auto* label = item->widget();
                            label->setFixedWidth(gutter_);
                            for (auto* text : label->findChildren<QLabel*>()) text->setWordWrap(true);
                            if (auto* text = qobject_cast<QLabel*>(label)) text->setWordWrap(true);
                            label->setFixedHeight(std::max(scaled(Metric::control), label->heightForWidth(gutter_)));
                        }
            }
            bool stack = false;
            const int pageWidth = page_->parentWidget() ? std::min(page_->width(), page_->parentWidget()->width()) : page_->width();
            for (auto* form : std::as_const(forms_)) {
                if (!form->parentWidget()->isVisibleTo(page_)) continue;
                int fieldWidth = 0;
                bool labelled = false;
                for (int row = 0; row < form->rowCount(); ++row) {
                    if (!form->isRowVisible(row)) continue;
                    auto* label = form->itemAt(row, QFormLayout::LabelRole);
                    auto* field = form->itemAt(row, QFormLayout::FieldRole);
                    if (!label || !field) continue;
                    labelled = true;
                    fieldWidth = std::max(fieldWidth, field->minimumSize().width());
                }
                if (!labelled) continue;
                int margins = 0;
                for (auto* owner = static_cast<QObject*>(form); owner && !qobject_cast<QWidget*>(owner); owner = owner->parent())
                    if (auto* layout = qobject_cast<QLayout*>(owner)) margins += layout->contentsMargins().left() + layout->contentsMargins().right();
                for (auto* widget = form->parentWidget()->parentWidget(); widget; widget = widget->parentWidget()) {
                    if (auto* layout = widget->layout()) margins += layout->contentsMargins().left() + layout->contentsMargins().right();
                    if (widget == page_) break;
                }
                const int available = pageWidth - margins;
                // A family shares a useful minimum control width.
                stack |= available < gutter_ + std::max(0, form->horizontalSpacing()) + (shared_ ? std::max(240, std::min(320, fieldWidth)) : fieldWidth);
            }
            const auto policy = stack ? QFormLayout::WrapAllRows : QFormLayout::DontWrapRows;
            for (auto* form : std::as_const(forms_)) if (form->rowWrapPolicy() != policy) form->setRowWrapPolicy(policy);
        }
        QWidget* page_;
        QList<QFormLayout*> forms_, sharedForms_;
        bool shared_;
        int gutter_ = 0;
        QString measurement_;
        bool pending_ = false;
    };
    new FormMode(page, forms, sharedForms);
}
namespace {
class ColumnSwitch final : public QObject {
public:
    ColumnSwitch(QBoxLayout* layout, QWidget* watched, int threshold) : QObject(watched), layout_(layout), threshold_(threshold) { watched->installEventFilter(this); apply(watched->width()); }
protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Resize) apply(static_cast<QWidget*>(watched)->width());
        return false;
    }
private:
    void apply(int width) {
        const auto direction = width >= scaled(threshold_) ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
        if (layout_->direction() != direction) layout_->setDirection(direction);
    }
    QBoxLayout* layout_;
    int threshold_;
};
}
void responsiveColumns(QBoxLayout* layout, QWidget* watched, int threshold) { new ColumnSwitch(layout, watched, threshold); }

int columnGap() { return space(Space::xxl); }
namespace {
int columnMinimum(const ColumnRule& rule) { return int(std::lround(rule.minimum * std::min(textScale() * applicationScale(), qreal(1.25)))); }
}
bool splitsInto2(int room, const ColumnRule& rule) { return room >= 2 * columnMinimum(rule) + columnGap(); }
int contentWidth(int room, bool splits, const ColumnRule& rule) {
    room = qMax(0, room);
    if (splits && splitsInto2(room, rule)) return qMin(room, 2 * scaled(rule.maximum) + columnGap());
    return qMin(room, scaled(rule.single));
}
CardColumns::CardColumns(QWidget* parent) : QLayout(parent) { setContentsMargins(0, 0, 0, 0); }
CardColumns::~CardColumns() { while (auto* item = takeAt(0)) delete item; }
void CardColumns::addItem(QLayoutItem* item) { items_.append(item); invalidate(); }
QLayoutItem* CardColumns::takeAt(int index) {
    if (index < 0 || index >= items_.size()) return nullptr;
    auto* item = items_.takeAt(index);
    splitKey_.clear();
    invalidate();
    return item;
}
int CardColumns::itemHeight(QLayoutItem* item, int width) const {
    return item->hasHeightForWidth() ? item->heightForWidth(width) : item->sizeHint().height();
}
CardColumns::Plan CardColumns::plan(int width, bool commit) const {
    Plan result;
    for (auto* item : items_) if (!item->isEmpty()) result.shown.append(item);
    const int gap = columnGap(), rowGap = spacing() < 0 ? space(Space::xxl) : spacing();
    result.columns = result.shown.size() >= 2 && splitsInto2(width, rule_) ? 2 : 1;
    // A section that can't shrink to one column keeps the page in one: nothing overflows its column.
    if (result.columns == 2) for (auto* item : result.shown) if (item->minimumSize().width() > (width - gap) / 2) { result.columns = 1; break; }
    result.column = result.columns == 2 ? (width - gap) / 2 : width;
    QList<int> heights;
    for (auto* item : result.shown) heights.append(itemHeight(item, result.column));
    const auto stack = [&](int from, int to) { int total = 0; for (int i = from; i < to; ++i) total += heights[i] + (i > from ? rowGap : 0); return total; };
    if (result.columns == 1) {
        result.split = int(result.shown.size());
        result.height = stack(0, result.split);
        return result;
    }
    // A placed split stays while the shown sections and the column count do; a section opening or
    // closing, or the window widening within two columns, never moves one to the other column.
    int split = split_;
    if (splitKey_ != result.shown || split < 1 || split >= result.shown.size()) {
        int bestHeight = std::numeric_limits<int>::max();
        for (int k = 1; k < result.shown.size(); ++k) {
            const int tallest = qMax(stack(0, k), stack(k, int(result.shown.size())));
            if (tallest < bestHeight) { bestHeight = tallest; split = k; }
        }
        if (commit) { splitKey_ = result.shown; split_ = split; }
    }
    result.split = split;
    result.height = qMax(stack(0, result.split), stack(result.split, int(result.shown.size())));
    return result;
}
int CardColumns::heightForWidth(int width) const {
    const auto margins = contentsMargins();
    return plan(width - margins.left() - margins.right(), false).height + margins.top() + margins.bottom();
}
QSize CardColumns::sizeHint() const {
    int width = 0;
    for (auto* item : items_) if (!item->isEmpty()) width = qMax(width, item->sizeHint().width());
    const auto margins = contentsMargins();
    width += margins.left() + margins.right();
    return {width, heightForWidth(qMax(width, geometry().width()))};
}
QSize CardColumns::minimumSize() const {
    // Height comes from heightForWidth at the width the layout is given.
    int width = 0, height = 0;
    for (auto* item : items_) if (!item->isEmpty()) { width = qMax(width, item->minimumSize().width()); height = qMax(height, item->minimumSize().height()); }
    const auto margins = contentsMargins();
    return {width + margins.left() + margins.right(), height + margins.top() + margins.bottom()};
}
void CardColumns::setGeometry(const QRect& rect) {
    QLayout::setGeometry(rect);
    const auto area = contentsRect();
    if (plan(area.width(), false).columns == 1) splitKey_.clear();
    placed_ = plan(area.width(), true);
    const int gap = columnGap(), rowGap = spacing() < 0 ? space(Space::xxl) : spacing();
    int y[2] = {area.top(), area.top()};
    for (int i = 0; i < placed_.shown.size(); ++i) {
        auto* item = placed_.shown[i];
        const int column = i < placed_.split ? 0 : 1;
        // The right column takes the odd pixel, so it ends at the content's edge.
        const int width = column ? area.width() - placed_.column - gap : placed_.column;
        const int height = itemHeight(item, width);
        item->setGeometry(QRect(area.left() + column * (placed_.column + gap), y[column], width, height));
        y[column] += height + rowGap;
    }
}
int CardColumns::columnOf(QLayoutItem* item) const {
    const int index = int(placed_.shown.indexOf(item));
    return index < 0 ? -1 : index < placed_.split ? 0 : 1;
}

void focusTooltips(QAbstractButton* button) {
    if (button->property("uiFocusTooltip").toBool()) return;
    button->setProperty("uiFocusTooltip", true);
    class FocusTooltip final : public QObject {
    public:
        explicit FocusTooltip(QAbstractButton* button) : QObject(button), button_(button) { button->installEventFilter(this); }
    protected:
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::FocusIn) {
                const auto reason = static_cast<QFocusEvent*>(event)->reason();
                const auto* tool = qobject_cast<QToolButton*>(button_);
                const bool iconOnly = tool ? tool->toolButtonStyle() == Qt::ToolButtonIconOnly : button_->text().isEmpty();
                if (iconOnly && (reason == Qt::TabFocusReason || reason == Qt::BacktabFocusReason || reason == Qt::ShortcutFocusReason)) {
                    const auto text = button_->toolTip().isEmpty() ? button_->accessibleName() : button_->toolTip();
                    if (!text.isEmpty()) { shown_ = true; QToolTip::showText(button_->mapToGlobal(QPoint(button_->width() / 2, button_->height())), tooltipText(text), button_); }
                }
            } else if (shown_ && (event->type() == QEvent::FocusOut || event->type() == QEvent::Hide || event->type() == QEvent::MouseButtonPress)) {
                QToolTip::hideText(); shown_ = false;
            }
            return false;
        }
    private:
        QAbstractButton* button_;
        bool shown_ = false;
    };
    new FocusTooltip(button);
}

void showTextStartWhenUnfocused(QLineEdit* edit) {
    class TextStart final : public QObject {
    public:
        explicit TextStart(QLineEdit* edit) : QObject(edit), edit_(edit) {
            edit->installEventFilter(this);
            QObject::connect(edit, &QLineEdit::textChanged, this, [this] { apply(); });
            apply();
        }
    protected:
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::FontChange || event->type() == QEvent::Show || event->type() == QEvent::Polish || event->type() == QEvent::Resize) apply();
            // A context menu is still part of editing: preserve its selection.
            if (event->type() == QEvent::FocusOut && static_cast<QFocusEvent*>(event)->reason() != Qt::PopupFocusReason) edit_->setCursorPosition(0);
            return false;
        }
    private:
        void apply() {
            if (!edit_->hasFocus()) edit_->setCursorPosition(0);
        }
        QLineEdit* edit_;
    };
    new TextStart(edit);
}

void transparentView(QAbstractScrollArea* view) {
    view->setAutoFillBackground(false);
    view->viewport()->setAutoFillBackground(false);
    view->setAttribute(Qt::WA_TranslucentBackground, false);
    view->setFrameShape(QFrame::NoFrame);
}

namespace {
// Qt reports every checkable button as a check box. One that opens and closes something is a button
// that is expanded or collapsed (#2951).
class AccessibleExpander final : public QAccessibleWidget {
public:
    explicit AccessibleExpander(QToolButton* button) : QAccessibleWidget(button, QAccessible::Button) {}
    QString text(QAccessible::Text type) const override {
        const auto text = QAccessibleWidget::text(type);
        return type == QAccessible::Name && text.isEmpty() ? button()->text() : text;
    }
    QAccessible::State state() const override {
        auto state = QAccessibleWidget::state();
        state.expandable = true;
        // Never "collapsed" too: Qt tells a screen reader about one change only, so Orca still had "collapsed" from
        // before and said it when the button opened. It says so by itself when an expandable button isn't expanded.
        state.expanded = button()->isChecked();
        return state;
    }
    QStringList actionNames() const override {
        auto actions = QAccessibleWidget::actionNames();
        if (button()->isEnabled()) actions.prepend(QAccessibleActionInterface::pressAction());
        return actions;
    }
    void doAction(const QString& action) override {
        if (action == QAccessibleActionInterface::pressAction()) button()->animateClick();
        else QAccessibleWidget::doAction(action);
    }
private:
    QToolButton* button() const { return static_cast<QToolButton*>(widget()); }
};
void makeExpander(QToolButton* button) {
    static const bool factory = [] {
        QAccessible::installFactory([](const QString&, QObject* object) -> QAccessibleInterface* {
            auto* button = qobject_cast<QToolButton*>(object);
            return button && button->property("uiExpander").toBool() ? new AccessibleExpander(button) : nullptr;
        });
        return true;
    }();
    Q_UNUSED(factory);
    button->setCheckable(true);
    button->setProperty("uiExpander", true);
    // A name set earlier can have made Qt keep its own interface for this button; Qt 6.4 does so even while no
    // screen reader is running.
    if (auto* kept = QAccessible::queryAccessibleInterface(button); kept && !dynamic_cast<AccessibleExpander*>(kept))
        QAccessible::deleteAccessibleInterface(QAccessible::uniqueId(kept));
    QObject::connect(button, &QToolButton::toggled, button, [button](bool open) {
        QAccessible::State changed;
        changed.expanded = true;
        QAccessibleStateChangeEvent event(button, changed);
        QAccessible::updateAccessibility(&event);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        // Before 6.12 Qt doesn't pass that change on, and Orca would say nothing after a press. So say the word.
        if (QLibraryInfo::version() < QVersionNumber(6, 12) && button->hasFocus()) {
            QAccessibleAnnouncementEvent said(button, open ? putgd::strings::ui::ui::expanded() : putgd::strings::ui::ui::collapsed());
            QAccessible::updateAccessibility(&said);
        }
#else
        Q_UNUSED(open);
#endif
    });
}
}
void disclosure(QToolButton* button) {
    makeExpander(button);
    button->setProperty("uiDisclosure", true);
    button->setProperty("uiFlush", true);
    button->setProperty("visualRole", "quiet");
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setIconSize(QSize(14, 14));
    button->setFocusPolicy(Qt::StrongFocus);
    const auto sync = [button] {
        button->setIcon(chromeIcon(button->isChecked() ? QStringLiteral("chevron-down") : QStringLiteral("chevron-right")));
    };
    sync();
    QObject::connect(button, &QToolButton::toggled, button, sync);
#if QT_VERSION < QT_VERSION_CHECK(6, 8, 0)
    // Built with Qt before 6.8, put.gd can't announce it either. Qt does pass on a new description. A button that has
    // one of its own keeps it.
    if (QLibraryInfo::version() < QVersionNumber(6, 12))
        QObject::connect(button, &QToolButton::toggled, button, [button](bool open) {
            const auto expanded = putgd::strings::ui::ui::expanded(), collapsed = putgd::strings::ui::ui::collapsed();
            if (const auto said = button->accessibleDescription(); said.isEmpty() || said == expanded || said == collapsed)
                button->setAccessibleDescription(open ? expanded : collapsed);
        });
#endif
}

Segmented::Segmented(QWidget* parent) : QTabBar(parent) {
    setDrawBase(false);
    setExpanding(false);
    setUsesScrollButtons(false);
    setElideMode(Qt::ElideNone);
    setFocusPolicy(Qt::StrongFocus);
    // The wheel never switches the page under the pointer.
    leaveWheelToPane(this);
    setMouseTracking(true);
    setAttribute(Qt::WA_Hover);
}
QSize Segmented::tabSizeHint(int index) const {
    const QFontMetrics metrics(Ui::labelFont(true));
    if (objectName() == "mainNavigation")
        return {metrics.horizontalAdvance(tabText(index)) + 30, std::max(scaled(40), metrics.height() + 20)};
    return {std::max(110, metrics.horizontalAdvance(tabText(index)) + 44), std::max(scaled(40), metrics.height() + 20)};
}
QSize Segmented::sizeHint() const {
    int width = 0;
    for (int i = 0; i < count(); ++i) width += tabSizeHint(i).width();
    return {width, count() ? tabSizeHint(0).height() : scaled(40)};
}
QSize Segmented::minimumSizeHint() const { return sizeHint(); }
void Segmented::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const auto& c = t();
    const int hovered = underMouse() ? tabAt(mapFromGlobal(QCursor::pos())) : -1;
    for (int i = 0; i < count(); ++i) {
        const QRectF r = QRectF(tabRect(i)).adjusted(Metric::segmentInset, Metric::segmentInset + 2, -Metric::segmentInset, -Metric::segmentInset - 2);
        const bool on = i == currentIndex();
        if (on) p.fillRect(QRectF(r.center().x() - 12, r.bottom() - 3, 24, 2), c.accent);
        if (on && keyboardFocus(this)) rounded(&p, r, {}, c.accent, Metric::segmentRadius, 1.5);
        const QColor ink = !isTabEnabled(i) ? c.textDisabled : on ? c.text : i == hovered ? c.textSecondary : c.textMuted;
        paintText(p, r, tabText(i), ink, Ui::labelFont(on), Qt::AlignCenter);
    }
}

SegmentTrack::SegmentTrack(QWidget* parent) : QWidget(parent) {
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(Metric::segmentInset / 2, Metric::segmentInset / 2, Metric::segmentInset / 2, Metric::segmentInset / 2);
    row->setSpacing(2);
}
void SegmentTrack::addButton(QToolButton* button) {
    button->setParent(this);
    button->setCheckable(true);
    button->setAutoExclusive(true);
    button->setProperty("visualRole", "quiet");
    // Split the visual inset between layout and paint; the target remains
    // 32 px inside a 36 px track, with 4 px around the selected fill.
    button->setFixedHeight(std::max(Metric::iconTarget, scaled(Metric::control) - Metric::segmentInset));
    static_cast<QHBoxLayout*>(layout())->addWidget(button);
}
void SegmentTrack::paintEvent(QPaintEvent*) {}

// ---------------------------------------------------------------- Window chrome
namespace {
bool& toldMaximizedInTest() { static bool told = false; return told; }
// Hyprland tells every Wayland window that it is maximized, so that apps draw no frame of their own,
// and answers a request to maximize or to restore by switching between the two (#3250).
bool alwaysToldMaximized() {
    return toldMaximizedInTest() || (QGuiApplication::platformName().startsWith(QLatin1String("wayland")) && !qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"));
}
bool knownMaximized(const QWidget* window) { return window->isMaximized() && !alwaysToldMaximized(); }
void switchMaximized(QWidget* window) {
    // Qt sends only a request that differs from what it was told, which is always "maximized" there.
    if (alwaysToldMaximized()) { if (auto* handle = window->windowHandle()) handle->setWindowStates(window->isMaximized() ? Qt::WindowNoState : Qt::WindowMaximized); }
    else if (window->isMaximized()) window->showNormal();
    else window->showMaximized();
}
class WindowEdge final : public QWidget {
public:
    WindowEdge(QWidget* owner, Qt::Edges edges) : QWidget(owner), owner_(owner), edges_(edges) {
        setAttribute(Qt::WA_NoSystemBackground);
        const bool horizontal = edges == Qt::LeftEdge || edges == Qt::RightEdge, vertical = edges == Qt::TopEdge || edges == Qt::BottomEdge;
        const bool falling = edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge);
        setCursor(horizontal ? Qt::SizeHorCursor : vertical ? Qt::SizeVerCursor : falling ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
    }
    Qt::Edges edges() const { return edges_; }
protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && owner_->windowHandle()) owner_->windowHandle()->startSystemResize(edges_);
    }
private:
    QWidget* owner_;
    Qt::Edges edges_;
};
class WindowEdges final : public QObject {
public:
    explicit WindowEdges(QWidget* owner) : QObject(owner), owner_(owner) {
        for (Qt::Edges e : {Qt::Edges(Qt::LeftEdge), Qt::Edges(Qt::RightEdge), Qt::Edges(Qt::TopEdge), Qt::Edges(Qt::BottomEdge), Qt::LeftEdge | Qt::TopEdge,
                            Qt::RightEdge | Qt::TopEdge, Qt::LeftEdge | Qt::BottomEdge, Qt::RightEdge | Qt::BottomEdge})
            edges_.append(new WindowEdge(owner, e));
        owner->installEventFilter(this);
        place();
    }
protected:
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::WindowStateChange || event->type() == QEvent::ChildAdded) place();
        return false;
    }
private:
    void place() {
        const int w = owner_->width(), h = owner_->height(), e = 4, k = 10;
        const QList<QRect> boxes{{0, k, e, h - 2 * k}, {w - e, k, e, h - 2 * k}, {k, 0, w - 2 * k, e}, {k, h - e, w - 2 * k, e},
                                 {0, 0, k, k}, {w - k, 0, k, k}, {0, h - k, k, k}, {w - k, h - k, k, k}};
        const bool free = !knownMaximized(owner_) && !owner_->isFullScreen() && owner_->minimumSize() != owner_->maximumSize();
        for (int i = 0; i < edges_.size(); ++i) {
            edges_[i]->setGeometry(boxes[i]);
            edges_[i]->setVisible(free);
            edges_[i]->raise();
        }
    }
    QWidget* owner_;
    QList<WindowEdge*> edges_;
};
QToolButton* chromeButton(const QString& glyph, const QString& name, QWidget* parent) {
    auto* button = new QToolButton(parent);
    button->setIcon(chromeIcon(glyph));
    button->setIconSize(QSize(20, 20));
    button->setFixedSize(scaled(Metric::iconTarget), scaled(Metric::iconTarget));
    button->setProperty("visualRole", "quiet");
    button->setProperty("noChevron", true);
    button->setProperty("uiChrome", true);
    button->setAccessibleName(name);
    button->setToolTip(name);
    button->setFocusPolicy(Qt::TabFocus);
    return button;
}
}

namespace {
int& customFrameOverride() { static int forced = 0; return forced; }
}
void WindowHeader::chromeAfter(QWidget* last) {
    for (auto* button : std::as_const(chromeOrder_)) { QWidget::setTabOrder(last, button); last = button; }
    if (menu_) QWidget::setTabOrder(last, menu_);
}
void WindowHeader::setCustomFrameOverride(int forced) { customFrameOverride() = forced; }
void WindowHeader::setAlwaysToldMaximized(bool told) { toldMaximizedInTest() = told; }
bool WindowHeader::customFrame() {
    if (customFrameOverride()) return customFrameOverride() > 0;
    if (qEnvironmentVariable("PUTGD_SYSTEM_DECORATIONS") == QLatin1String("1")) return false;
    const auto platform = QGuiApplication::platformName();
    return platform == QLatin1String("xcb") || platform.startsWith(QLatin1String("wayland"));
}

void WindowHeader::setCloseOnly() {
    closeOnly_ = true;
    setButtonLayout(WindowButtons::instance().layout());
}

void WindowHeader::setButtonLayout(const WindowButtonLayout& requested) {
    if (!leftButtons_) return;
    auto layout = requested;
    if (closeOnly_) for (auto* side : {&layout.left, &layout.right}) side->removeIf([](const QString& name) { return name != QLatin1String("close"); });
    for (auto* group : {leftButtons_, rightButtons_})
        while (auto* item = group->layout()->takeAt(0)) delete item;
    for (auto* button : {minimize_, maximize_, close_}) button->hide();
    chromeOrder_.clear();
    auto place = [this](QWidget* group, const QStringList& names) {
        for (const auto& name : names) {
            auto* button = name == "minimize" ? minimize_ : name == "maximize" ? maximize_ : name == "close" ? close_ : nullptr;
            if (!button || chromeOrder_.contains(button)) continue;
            group->layout()->addWidget(button);
            button->show();
            chromeOrder_.append(button);
        }
        group->setVisible(group->layout()->count() > 0);
    };
    place(leftButtons_, layout.left);
    place(rightButtons_, layout.right);
    leftButtons_->setContentsMargins(0, 0, layout.left.isEmpty() ? 0 : std::max(0, space(Space::l) - leading_->layout()->spacing()), 0);
    for (int i = 1; i < chromeOrder_.size(); ++i) QWidget::setTabOrder(chromeOrder_[i - 1], chromeOrder_[i]);
    if (row_->indexOf(trailing_) >= 0) syncWindowState();
}

WindowHeader::WindowHeader(QWidget* window, QMenu* menu, Density density) : QWidget(window), density_(density), window_(window) {
    setObjectName(QStringLiteral("windowHeader"));
    setProperty("headerDensity", density == Density::Compact ? QStringLiteral("compact") : QStringLiteral("standard"));
    row_ = new QHBoxLayout(this);
    row_->setContentsMargins(density == Density::Compact ? 10 : 12, 0, density == Density::Compact ? 4 : 12, 0);
    row_->setSpacing(6);
    leading_ = new QWidget(this);
    auto* leading = new QHBoxLayout(leading_);
    leading->setContentsMargins(0, 0, 0, 0);
    leading->setSpacing(10);
    menu_ = chromeButton(QStringLiteral("menu"), putgd::strings::ui::ui::application_menu(), leading_);
    menu_->setObjectName(QStringLiteral("applicationMenu"));
    menu_->setFocusPolicy(Qt::StrongFocus);
    menu_->setPopupMode(QToolButton::InstantPopup);
    if (menu) menu_->setMenu(menu);
    menu_->setVisible(menu);
    leading->addWidget(menu_);
    name_ = new ElidedLabel(leading_);
    name_->setText(QStringLiteral("put.gd"));
    name_->setObjectName(QStringLiteral("brandName"));
    // The compact band sets the brand at the title's size, so one text line fits it.
    Ui::role(name_, density == Density::Compact ? "strong" : "sectionTitle");
    leading->addWidget(name_);
    leading->addStretch();
    row_->addWidget(leading_);
    row_->addStretch(1);
    row_->addStretch(1);
    trailing_ = new QWidget(this);
    trailingRow_ = new QHBoxLayout(trailing_);
    trailingRow_->setContentsMargins(0, 0, 0, 0);
    trailingRow_->setSpacing(4);
    trailingRow_->addStretch();
    if (customFrame()) {
        leftButtons_ = new QWidget(leading_);
        rightButtons_ = new QWidget(trailing_);
        for (auto* group : {leftButtons_, rightButtons_}) {
            auto* buttons = new QHBoxLayout(group);
            buttons->setContentsMargins(0, 0, 0, 0);
            buttons->setSpacing(4);
        }
        leading->insertWidget(0, leftButtons_);
        trailingRow_->addWidget(rightButtons_);
        minimize_ = chromeButton(QStringLiteral("minimize"), putgd::strings::ui::ui::minimize(), trailing_);
        maximize_ = chromeButton(QStringLiteral("maximize"), putgd::strings::ui::ui::maximize(), trailing_);
        close_ = chromeButton(QStringLiteral("close"), putgd::strings::ui::ui::close_window(), trailing_);
        minimize_->setObjectName(QStringLiteral("windowMinimize"));
        maximize_->setObjectName(QStringLiteral("windowMaximize"));
        close_->setObjectName(QStringLiteral("windowClose"));
        auto& buttons = WindowButtons::instance();
        setButtonLayout(buttons.layout());
        connect(&buttons, &WindowButtons::changed, this, [this, &buttons] { setButtonLayout(buttons.layout()); });
        connect(minimize_, &QToolButton::clicked, this, [this] { if (window_) window_->showMinimized(); });
        connect(maximize_, &QToolButton::clicked, this, [this] {
            if (window_) switchMaximized(window_);
        });
        connect(close_, &QToolButton::clicked, this, [this] { if (window_) window_->close(); });
    }
    row_->addWidget(trailing_);
    window->installEventFilter(this);
    connect(&Theme::Notifier::instance(), &Theme::Notifier::changed, this, [this] {
        auto palette = name_->palette();
        palette.setColor(QPalette::WindowText, property("headerInactive").toBool() ? t().textMuted : t().text);
        name_->setPalette(palette);
    });
    // Media chrome draws its glyphs at the body icon size.
    if (density == Density::Compact)
        for (auto* button : findChildren<QToolButton*>()) if (button->property("uiChrome").toBool()) { button->setProperty("uiIconBase", QSize(16, 16)); button->setIconSize(QSize(scaled(16), scaled(16))); }
    fitHeight();
    // Without put.gd's frame the desktop's title bar names the window; a compact
    // header would only repeat it and take the content's height.
    if (density == Density::Compact && !customFrame()) hide();
    syncWindowState();
}
int WindowHeader::compactHeight() const {
    // Compact media chrome follows what it holds: the title's glyphs with 3 px
    // around them, window glyphs with 4 px, and its leading/centre controls; the
    // frame below, not a scaled pointer target, takes the remaining height.
    const QFontMetrics title(Ui::font(Type::body, true));
    int glyph = 0;
    for (const auto* button : findChildren<QToolButton*>()) if (button->property("uiChrome").toBool() && !button->isHidden()) glyph = std::max(glyph, button->iconSize().height() + 2 * 4);
    const int centre = centre_ ? centre_->sizeHint().height() : 0;
    const int lead = leadingContent_ ? leadingContent_->sizeHint().height() + 2 * 4 : 0;
    return std::max({int(Metric::iconTarget), title.tightBoundingRect(QStringLiteral("Hg")).height() + 2 * 3, glyph, centre, lead});
}
void WindowHeader::fitHeight() {
    const int height = density_ == Density::Compact ? compactHeight() : scaled(Metric::header);
    setFixedHeight(height);
    // Compact window buttons keep their scaled width and share the header's height.
    if (density_ == Density::Compact)
        for (auto* button : findChildren<QToolButton*>()) if (button->property("uiChrome").toBool()) button->setFixedHeight(height);
}
void WindowHeader::resizeEvent(QResizeEvent* event) { QWidget::resizeEvent(event); syncWindowState(); }
void WindowHeader::changeEvent(QEvent* event) {
    // A later application font (enlarged text) changes the line height.
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange) fitHeight();
    QWidget::changeEvent(event);
}
void WindowHeader::setCentre(QWidget* centre) {
    if (centre_) { row_->removeWidget(centre_); centre_->hide(); }
    centre_ = centre;
    centre->setParent(this);
    centre->installEventFilter(this);
    row_->insertWidget(2, centre, 0, Qt::AlignCenter);
    centre->show();
    fitHeight();
    syncWindowState();
}
void WindowHeader::setLeading(QWidget* content) {
    if (leadingContent_ != content) {
        if (leadingContent_) { leading_->layout()->removeWidget(leadingContent_); leadingContent_->hide(); }
        leadingContent_ = content;
        if (content) {
            static_cast<QHBoxLayout*>(leading_->layout())->insertWidget(leading_->layout()->indexOf(menu_) + 1, content, 1);
            content->show();
        } else name_->show();
    }
    syncWindowState();
}
void WindowHeader::setDocument(const QString& name, const QString& state) {
    if (!docName_) {
        // Muffin refuses to maximize an X11 dialog, even when Qt reports
        // WindowMaximized. A resizable document viewer is a normal window.
        // Keep the QDialog owner, modality, Escape and finished semantics.
        if (customFrame() && window_->windowType() == Qt::Dialog && !window_->isVisible() &&
            QGuiApplication::platformName() == QLatin1String("xcb"))
            window_->setWindowFlags((window_->windowFlags() & ~Qt::WindowFlags(Qt::WindowType_Mask)) | Qt::Window);
        auto* block = new QWidget(this);
        block->setObjectName(QStringLiteral("documentTitle"));
        auto* lines = new QVBoxLayout(block);
        lines->setContentsMargins(0, 0, 0, 0);
        lines->setSpacing(1);
        docName_ = new ElidedLabel(block);
        docName_->setObjectName(QStringLiteral("documentName"));
        docName_->setAlignment(Qt::AlignCenter);
        docName_->setTextFormat(Qt::PlainText);
        Ui::role(docName_, "strong");
        docState_ = new QLabel(block);
        docState_->setObjectName(QStringLiteral("documentState"));
        docState_->setAlignment(Qt::AlignCenter);
        docState_->setTextFormat(Qt::PlainText);
        // Metadata (12 px), not micro: the state is read, not decoration.
        Ui::role(docState_, "meta");
        lines->addWidget(docName_);
        lines->addWidget(docState_);
        setCentre(block);
    }
    docName_->setText(name);
    docName_->setToolTip(name);
    docState_->setText(state);
    // One line in the compact band: its state belongs to the window's footer.
    docState_->setVisible(!state.isEmpty() && density_ != Density::Compact);
    syncWindowState();
}
void WindowHeader::addTrailing(QWidget* widget) {
    trailingRow_->insertWidget(1, widget);
    syncWindowState();
}
void WindowHeader::syncWindowState() {
    if (maximize_ && window_) {
        const bool maximized = knownMaximized(window_);
        maximize_->setIcon(chromeIcon(maximized ? QStringLiteral("restore") : QStringLiteral("maximize")));
        maximize_->setAccessibleName(maximized ? putgd::strings::ui::ui::restore() : putgd::strings::ui::ui::maximize());
        maximize_->setToolTip(maximize_->accessibleName());
    }
    if (leadingContent_) {
        name_->hide();
        leading_->setMinimumWidth(0);
        trailing_->setMinimumWidth(0);
        row_->setStretch(0, 1);
        row_->setStretch(1, 0);
        row_->setStretch(row_->count() - 2, 0);
        setProperty("balancedTitle", false);
        // Review opts into equal side slots around its playback controls.
        if (!property("balancedLeading").toBool()) return;
    }
    row_->setStretch(0, 0);
    if (density_ == Density::Compact && !leadingContent_) {
        // The transport gets the space first; a partial window name adds noise.
        const auto margins = row_->contentsMargins();
        const int nameWidth = int(std::ceil(QFontMetricsF(name_->font()).horizontalAdvance(name_->text())));
        const int menuWidth = menu_->isHidden() ? 0 : menu_->sizeHint().width() + leading_->layout()->spacing();
        const int titleWidth = docName_ ? int(std::ceil(QFontMetricsF(docName_->font()).horizontalAdvance(docName_->text()))) : 0;
        const int centreWidth = docName_ ? titleWidth : centre_ ? centre_->sizeHint().width() : 0;
        const int available = width() - margins.left() - margins.right() - trailing_->sizeHint().width() - menuWidth - (leftButtons_ && !leftButtons_->isHidden() ? leftButtons_->sizeHint().width() + leading_->layout()->spacing() : 0) - 4 * row_->spacing();
        name_->setVisible(available >= nameWidth + centreWidth);
        if (docName_) docName_->setVisible(available >= titleWidth + (name_->isHidden() ? 0 : nameWidth));
    }
    leading_->setMinimumWidth(0);
    trailing_->setMinimumWidth(0);
    const int side = std::max(leading_->sizeHint().width(), trailing_->sizeHint().width());
    const auto margins = row_->contentsMargins();
    const int titleWidth = docName_ ? docName_->fontMetrics().horizontalAdvance(docName_->text()) : centre_ ? centre_->sizeHint().width() : 0;
    const bool balanced = width() >= margins.left() + margins.right() + 2 * side + titleWidth + 4 * row_->spacing();
    if (balanced) { leading_->setMinimumWidth(side); trailing_->setMinimumWidth(side); }
    if (docName_) { docName_->setAlignment(balanced ? Qt::AlignCenter : Qt::AlignLeft | Qt::AlignVCenter); docState_->setAlignment(docName_->alignment()); }
    row_->setStretch(1, balanced ? 1 : 0);
    // Before setCentre() there are only four items; the trailing widget
    // must never inherit the stretch intended for the spacer before it.
    row_->setStretch(row_->count() - 2, 1);
    setProperty("balancedTitle", balanced);
}
bool WindowHeader::eventFilter(QObject* watched, QEvent* event) {
    // Compact chrome follows its centre controls as they settle.
    if (density_ == Density::Compact && ((watched == centre_ && event->type() == QEvent::LayoutRequest) || (watched == window_ && event->type() == QEvent::Show)) && height() != compactHeight()) fitHeight();
    if (watched == window_ && (event->type() == QEvent::WindowStateChange || event->type() == QEvent::Show || event->type() == QEvent::Resize)) syncWindowState();
    if (watched == window_ && (event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate)) {
        const bool inactive = event->type() == QEvent::WindowDeactivate;
        setProperty("headerInactive", inactive);
        for (auto* child : findChildren<QWidget*>()) { child->setProperty("headerInactive", inactive); child->update(); }
        auto palette = name_->palette(); palette.setColor(QPalette::WindowText, inactive ? t().textMuted : t().text); name_->setPalette(palette);
        update();
    }
    if (watched == window_ && event->type() == QEvent::WindowTitleChange && !docName_) name_->setToolTip(window_->windowTitle());
    return QWidget::eventFilter(watched, event);
}
void WindowHeader::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && customFrame() && window_ && window_->windowHandle()) {
        window_->windowHandle()->startSystemMove();
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}
void WindowHeader::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && customFrame() && window_ && !closeOnly_) {
        switchMaximized(window_);
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}
void WindowHeader::contextMenuEvent(QContextMenuEvent* event) {
    if (!customFrame() || !window_ || closeOnly_) { QWidget::contextMenuEvent(event); return; }
    auto* menu = new QMenu(this);
    menu->setObjectName("windowContextMenu");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(putgd::strings::ui::ui::minimize(), window_, &QWidget::showMinimized);
    menu->addAction(knownMaximized(window_) ? putgd::strings::ui::ui::restore() : putgd::strings::ui::ui::maximize(), this, [this] { switchMaximized(window_); });
    menu->addSeparator();
    menu->addAction(putgd::strings::ui::ui::close(), window_, &QWidget::close);
    menu->popup(event->globalPos());
    event->accept();
}
void WindowHeader::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setPen(t().border);
    if (!property("uiChromePlane").toBool()) {
        p.fillRect(rect(), t().bg);
        p.drawLine(0, height() - 1, width(), height() - 1);
    }
    if (property("separateWindowButtons").toBool() && rightButtons_ && rightButtons_->isVisible()) {
        const int x = rightButtons_->mapTo(this, QPoint()).x() - row_->spacing();
        const int half = space(Space::m);
        p.drawLine(x, height()/2 - half, x, height()/2 + half);
    }
}
WindowHeader* WindowHeader::install(QWidget* window, QBoxLayout* rootLayout, QMenu* menu, Density density) {
    if (customFrame()) {
        window->setWindowFlag(Qt::FramelessWindowHint, true);
        new WindowEdges(window);
    }
    auto* header = new WindowHeader(window, menu, density);
    if (rootLayout) rootLayout->insertWidget(0, header);
    else if (auto* main = qobject_cast<QMainWindow*>(window)) main->setMenuWidget(header);
    return header;
}
}

// Application styling, scheme following, glyphs and the shared settings rows.
namespace putgd::Ui {
namespace {
// Indicator glyphs painted from the tokens, at 1x and @2x, so they change with
// the scheme and text scale. They live in a private temporary folder for this process.
void paintIndicators(const QString& folder, const Theme::Palette& p)
{
    auto save = [&](const QString& name, QSize size, const std::function<void(QPainter&)>& draw) {
        for (int scale : {1, 2}) {
            QImage image(QSize(Ui::scaled(size.width()), Ui::scaled(size.height())) * scale, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            painter.setRenderHint(QPainter::Antialiasing);
            const qreal textScale = Ui::scaled(1000) / 1000.0;
            painter.scale(scale * textScale, scale * textScale);
            draw(painter);
            painter.end();
            image.save(folder + "/" + name + (scale == 2 ? "@2x.png" : ".png"), "PNG");
        }
    };
    auto stroke = [](QPainter& painter, const QColor& color, qreal width, const QPainterPath& path) {
        painter.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    };
    // Checked but disabled (#300): a muted tick on the accent-tinted fill.
    for (const bool off : {false, true}) {
        save(off ? "check-off" : "check", {17, 17}, [&](QPainter& painter) {
            QPainterPath tick;
            tick.moveTo(4, 8.5); tick.lineTo(7, 11.5); tick.lineTo(13, 5.5);
            stroke(painter, off ? p.textMuted : p.onAccent, 1.8, tick);
        });
    }
    save("chevron", {12, 12}, [&](QPainter& painter) {
        QPainterPath chevron;
        chevron.moveTo(2, 4); chevron.lineTo(6, 8); chevron.lineTo(10, 4);
        stroke(painter, p.textSecondary, 1.7, chevron);
    });
    // Spin box steps (#233): up and down, and dimmed at a limit or disabled.
    for (const bool up : {true, false}) {
        for (const bool off : {false, true}) {
            save(QString("spin-%1%2").arg(up ? "up" : "down", off ? "-off" : ""), {10, 10}, [&](QPainter& painter) {
                QPainterPath chevron;
                if (up) { chevron.moveTo(2, 6.5); chevron.lineTo(5, 3.5); chevron.lineTo(8, 6.5); }
                else { chevron.moveTo(2, 3.5); chevron.lineTo(5, 6.5); chevron.lineTo(8, 3.5); }
                stroke(painter, off ? p.textDisabled : p.textSecondary, 1.5, chevron);
            });
        }
    }
    for (const bool checked : {false, true}) {
        for (const bool off : {false, true}) {
            save(QString("radio%1%2").arg(checked ? "-checked" : "", off ? "-off" : ""), {18, 18}, [&](QPainter& painter) {
                painter.setPen(QPen(off ? p.border : p.borderStrong, 1));
                painter.setBrush(off ? p.surface : p.surfaceRaised);
                painter.drawEllipse(QPointF(9, 9), 8, 8);
                if (!checked) return;
                painter.setPen(Qt::NoPen);
                painter.setBrush(off ? p.textMuted : p.accent);
                painter.drawEllipse(QPointF(9, 9), 4, 4);
            });
        }
    }
}
class ChoiceBox final:public QComboBox {
public:explicit ChoiceBox(QWidget* parent):QComboBox(parent){setSizeAdjustPolicy(QComboBox::AdjustToContents);leaveWheelToPane(this);}
 QSize naturalSizeHint()const{return QComboBox::sizeHint();}
 QSize sizeHint()const override{auto size=naturalSizeHint();if(const int width=property("formChoiceWidth").toInt();width>0)size.setWidth(width);return size;}
};
// One filter for every guarded control. An ignored wheel event travels on to
// the parent, so the scroll area under the control scrolls. The open dropdown
// list is its own window and never sees this filter.
class WheelToPane final:public QObject {
public:using QObject::QObject;
protected:
 bool eventFilter(QObject*,QEvent* event)override{if(event->type()!=QEvent::Wheel)return false;event->ignore();return true;}
};
}
void leaveWheelToPane(QWidget* control){
 static QPointer<WheelToPane> filter;
 if(!filter)filter=new WheelToPane(qApp);
 control->installEventFilter(filter);
 // Scrolling past a control does not focus it either; Tab and clicks still do.
 if(control->focusPolicy()==Qt::WheelFocus)control->setFocusPolicy(Qt::StrongFocus);
}
QComboBox* choiceBox(QWidget* parent){return new ChoiceBox(parent);}
void role(QWidget* widget,const char* value){widget->setProperty("visualRole",value);widget->style()->unpolish(widget);widget->style()->polish(widget);}
namespace {
// Action receipts are children of the work area, outside its layout. A second
// receipt replaces the first and restarts the same timer, even for equal text.
class FeedbackLayer final : public QWidget {
public:
    class Message final : public QLabel {
    public:
        explicit Message(FeedbackLayer* owner) : QLabel(owner), layer(owner) {}
        FeedbackLayer* const layer;
    };

    FeedbackLayer(QWidget* area, const QList<QWidget*>& companions)
        : QWidget(area), message(new Message(this)), receipt(new Banner(Banner::Tone::Info, {}, this)) {
        setObjectName("feedbackLayer");
        auto* stack = new QVBoxLayout(this);
        stack->setContentsMargins(0,0,0,0);
        stack->setSpacing(space(Space::s));
        message->setTextFormat(Qt::PlainText);
        message->setWordWrap(true);
        receipt->setProperty("floatingNotice", true);
        receipt->setContentWidget(message);
        receipt->setDismissible(true);
        receipt->dismissButton()->setObjectName("dismissFeedback");
        connect(receipt->dismissButton(), &QToolButton::clicked, this, [this]{ feedback(message, {}); });
        stack->addWidget(receipt);
        message->hide();
        receipt->hide();
        for (auto* item : companions) {
            item->setProperty("floatingNotice", true);
            stack->addWidget(item);
            item->hide();
            item->installEventFilter(this);
        }
        hide();
        expiry.setSingleShot(true);
        expiry.setInterval(3500);
        connect(&expiry, &QTimer::timeout, this, [this] {
            if (receipt->underMouse() || receipt->isAncestorOf(QApplication::focusWidget()))
                expiry.start();
            else feedback(message, {});
        });
        area->installEventFilter(this);
        message->installEventFilter(this);
    }

    void present() {
        expiry.stop();
        const auto tone = message->property("feedbackTone").toString();
        receipt->setTone(tone == "error" ? Banner::Tone::Error : tone == "success" ? Banner::Tone::Success : Banner::Tone::Info);
        receipt->setVisible(!message->isHidden());
        if (!message->isHidden()) receipt->announce(message->text());
        if (!message->isHidden() && tone != "error" && !message->property("inProgress").toBool()) expiry.start();
        place();
    }
    Message* const message;

private:
    Banner* const receipt;
    QTimer expiry;
    bool eventFilter(QObject* source, QEvent* event) override {
        if (source == message && event->type() == QEvent::DynamicPropertyChange &&
            static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "feedbackArea" && isVisible())
            QTimer::singleShot(0, this, &FeedbackLayer::place);
        if (source == parentWidget() && event->type() == QEvent::Hide && expiry.isActive()) feedback(message, {});
        if (event->type() == QEvent::Resize || event->type() == QEvent::ShowToParent || event->type() == QEvent::HideToParent)
            QTimer::singleShot(0, this, &FeedbackLayer::place);
        return false;
    }
    bool event(QEvent* event) override {
        if (event->type() == QEvent::LayoutRequest) place();
        return QWidget::event(event);
    }
    void place() {
        bool any = false;
        for (int i = 0; i < layout()->count(); ++i) any |= !layout()->itemAt(i)->widget()->isHidden();
        if (!any) { hide(); return; }
        auto area = parentWidget()->contentsRect();
        const auto anchor = message->property("feedbackArea").toRect().intersected(area);
        if (anchor.isValid()) area = anchor;
        const int inset = space(Space::l);
        const int width = qMin(qMax(1, area.width() - 2*inset), qBound(scaled(220), sizeHint().width(), scaled(520)));
        const int height = layout()->hasHeightForWidth() ? layout()->heightForWidth(width) : sizeHint().height();
        const int left = area.left() + (area.width()-width)/2;
        const int bottomGap = anchor.isValid() ? 2*inset : inset;
        const int top = qMax(area.top(),area.bottom()+1-height-bottomGap);
        setGeometry(left, top, width, height);
        show();
        raise();
    }
};
void setFeedback(QLabel* label,const QString& text,const char* tone){label->setProperty("feedbackTone",tone);label->setText(text);
 const bool keepShown=label->property("statusLine").toBool();
 if(keepShown){label->setMaximumHeight(text.isEmpty()?0:QWIDGETSIZE_MAX);label->setProperty("statusEmpty",text.isEmpty());}
 else label->setVisible(!text.isEmpty());
 label->style()->unpolish(label);label->style()->polish(label);
 if(auto* message=dynamic_cast<FeedbackLayer::Message*>(label))message->layer->present();
 if(keepShown)announceShown(label,text);
}
}
QLabel* floatingFeedback(QWidget* area,const QList<QWidget*>& companions){
 return (new FeedbackLayer(area,companions))->message;
}
void announce(QWidget* source,const QString& text){
#if QT_VERSION>=QT_VERSION_CHECK(6,8,0)
 QAccessibleAnnouncementEvent event(source,text);
#else
 QAccessibleEvent event(source,QAccessible::Alert);Q_UNUSED(text);
#endif
 QAccessible::updateAccessibility(&event);
}
void announceShown(QWidget* shown,const QString& text){
 if(shown->property("announced").toString()==text)return;
 shown->setProperty("announced",text);
 if(text.isEmpty()||shown->property("announcing").toBool())return;
 // A notice is often filled just before it shows, or on a page nobody sees.
 shown->setProperty("announcing",true);
 QTimer::singleShot(0,shown,[shown]{
  shown->setProperty("announcing",false);const auto text=shown->property("announced").toString();
  if(!shown->isVisible()||shown->maximumHeight()==0||(shown->parentWidget()&&shown->parentWidget()->maximumHeight()==0))shown->setProperty("announced",{});
  else if(!text.isEmpty())announce(shown,text);
 });
}
void feedback(QLabel* label,const QString& text,bool error){setFeedback(label,text,error?"error":"neutral");}
void success(QLabel* label,const QString& text){setFeedback(label,text,"success");}
namespace {
// Height that follows the widget's width (#1793). A form row without a label never shrinks below
// its item's size hint, and a wrapping widget's hint is its height at a narrow guessed width, so
// an opened setting's help sat in blank space above and below its text.
template<class Base> class FollowsWidth final:public Base {
public:
 using Base::Base;
 QSize sizeHint()const override{auto size=Base::sizeHint();if(this->width()>0&&this->hasHeightForWidth())size.setHeight(this->heightForWidth(this->width()));return size;}
protected:
 void resizeEvent(QResizeEvent* event)override{Base::resizeEvent(event);if(event->oldSize().width()!=this->width())this->updateGeometry();}
};
}
QToolButton* helpButton(const QString& title,const QString& description,QWidget* control,QWidget* parent){
 control->setToolTip(description);control->setAccessibleDescription(qobject_cast<QCheckBox*>(control)?putgd::strings::ui::ui::setting_description(title,description):description);control->setProperty("settingDescription",control->accessibleDescription());
 auto* button=new QToolButton(parent);button->setObjectName(control->objectName()+"Help");button->setProperty("settingHelpFor",control->objectName());button->setProperty("visualRole","quiet");button->setCheckable(true);button->setIcon(icon("info"));button->setProperty("uiIconBase",QSize(14,14));button->setIconSize(QSize(Ui::scaled(14),Ui::scaled(14)));
 // A quiet 14 px help glyph inside its 24 px pointer target.
 button->setFixedSize(Ui::scaled(24),Ui::scaled(24));button->setFocusPolicy(Qt::StrongFocus);button->setAccessibleName(putgd::strings::ui::ui::help_for(title));button->setAccessibleDescription(description);button->setToolTip(description);
 makeExpander(button);
 QObject::connect(button,&QToolButton::toggled,button,[button,control,description](bool open){
  auto* note=button->property("inlineHelp").value<QLabel*>();
  if(!note){note=new FollowsWidth<QLabel>(description);note->setObjectName(control->objectName()+"HelpText");note->setTextFormat(Qt::PlainText);note->setWordWrap(true);note->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);role(note,"muted");bool placed=false;for(auto* row=control->parentWidget();row&&!placed;row=row->parentWidget())if(row->property("inlineHelpRow").toBool()){qobject_cast<QVBoxLayout*>(row->layout())->addWidget(note);placed=true;}
   // Follow the field's layout so help appears below the value, not in the label gutter. The
   // control's own form row wins: the nearest one holding it, so a row that holds a whole panel
   // of rows (Advanced connection settings, #1787) never takes the note.
   const auto forms=control->window()->findChildren<QFormLayout*>();
   for(QWidget* field=control;field&&!placed;field=field->parentWidget())
    for(auto* form:forms)for(int row=0;row<form->rowCount()&&!placed;++row){auto* item=form->itemAt(row,QFormLayout::FieldRole);if(!item||item->widget()!=field)continue;if(auto* column=qobject_cast<QVBoxLayout*>(field->layout()))column->addWidget(note);else form->insertRow(row+1,QString{},note);placed=true;}
   if(!placed){auto* field=control->parentWidget();while(field&&field->layout()&&!qobject_cast<QVBoxLayout*>(field->layout()))field=field->parentWidget();if(field&&qobject_cast<QVBoxLayout*>(field->layout()))qobject_cast<QVBoxLayout*>(field->layout())->addWidget(note);else{delete note;button->setChecked(false);return;}}
   button->setProperty("inlineHelp",QVariant::fromValue(note));
  }
  note->setVisible(open);button->setAccessibleDescription(open?putgd::strings::ui::ui::explanation_shown(description):description);
 });return button;
}
namespace {
// A caption asks for its whole line (fractional advances rounded up, as QLabel lays them out), so a row with room never wraps it; a row without room still
// shrinks it to its longest word and wraps (heightForWidth). A plain word-wrapping QLabel beside a
// stretch gets Qt's heuristic wrapped width instead, which wrapped captions that fit (#responsive).
class FitLabel final:public QLabel {
public:
 using QLabel::QLabel;
 QSize sizeHint()const override{if(!wordWrap())return QLabel::sizeHint();const auto shown=buddy()?QString(text()).replace(QLatin1String("&&"),QLatin1String("&")):text();const auto margins=contentsMargins();return {qCeil(QFontMetricsF(font()).horizontalAdvance(shown))+margins.left()+margins.right()+2,fontMetrics().height()+margins.top()+margins.bottom()};}
};
}
QWidget* settingLabel(const QString& title,const QString& description,QWidget* control,QWidget* parent){
 // A text label keeps no name of its own: a name would be read out in place of its text (#2862).
 if(!qobject_cast<QLabel*>(control)){control->setMinimumHeight(qMax(control->minimumHeight(),Ui::scaled(Ui::Metric::control)));control->setAccessibleName(qobject_cast<QCheckBox*>(control)?static_cast<QCheckBox*>(control)->text():title);}
 auto* row=new QWidget(parent);row->setFixedHeight(Ui::scaled(Ui::Metric::control));auto* layout=new QHBoxLayout(row);layout->setContentsMargins(0,0,0,0);layout->setSpacing(space(Space::xs));
 auto* label=new FitLabel(QString(title).replace('&',QLatin1String("&&")),row);label->setBuddy(control);label->setProperty("uiFitCaption",true);layout->addWidget(label);
 if(!description.trimmed().isEmpty()&&description.simplified()!=title.simplified())layout->addWidget(helpButton(title,description,control,row));
 layout->addStretch();return row;
}
QWidget* settingRow(const QString& title,const QString& description,QWidget* control,QWidget* parent){
 control->setAccessibleName(qobject_cast<QCheckBox*>(control)?static_cast<QCheckBox*>(control)->text():title);control->setToolTip(description);control->setAccessibleDescription(qobject_cast<QCheckBox*>(control)?putgd::strings::ui::ui::setting_description(title,description):description);control->setProperty("settingDescription",control->accessibleDescription());
 auto* row=new FollowsWidth<QWidget>(parent);row->setProperty("inlineHelpRow",true);row->setMinimumHeight(Ui::scaled(32));auto* column=new QVBoxLayout(row);column->setContentsMargins(0,0,0,0);column->setSpacing(space(Space::s));auto* layout=new QHBoxLayout;column->addLayout(layout);layout->setContentsMargins(0,0,0,0);layout->setSpacing(space(Space::xs));layout->addWidget(control);if(!description.trimmed().isEmpty()&&description.simplified()!=title.simplified())layout->addWidget(helpButton(title,description,control,row));layout->addStretch();return row;
}
namespace {
void setPalette(QApplication& app){app.setPalette(Ui::palette());}
const char* const schemeProperty="themeScheme";
void repolish(QWidget* widget){widget->setProperty(schemeProperty,Theme::name(Theme::scheme()));widget->style()->unpolish(widget);widget->style()->polish(widget);widget->update();}
bool stale(const QWidget* widget){return widget->property(schemeProperty).toString()!=Theme::name(Theme::scheme());}
QList<std::function<void()>>& beforeRepolish(){static QList<std::function<void()>> hooks;return hooks;}
// Marks each widget with the active scheme before Qt first polishes it, and
// brings a widget hidden during a switch up to date before it is shown.
class SchemeMarker final:public QObject {
public:using QObject::QObject;
protected:
 bool eventFilter(QObject* object,QEvent* event)override{
  if((event->type()==QEvent::Polish||event->type()==QEvent::Show)&&object->isWidgetType()){
   auto* widget=static_cast<QWidget*>(object);
   if(event->type()==QEvent::Polish)widget->setProperty(schemeProperty,Theme::name(Theme::scheme()));
   else if(stale(widget))repolish(widget);
  }
  return QObject::eventFilter(object,event);
 }
};
}
QString schemeScoped(const std::function<QString(Theme::Scheme)>& render){
 QString result;
 static const QRegularExpression comments(QStringLiteral("/\\*.*?\\*/"),QRegularExpression::DotMatchesEverythingOption);
 for(const auto scheme:{Theme::Scheme::Dark,Theme::Scheme::Light}){
  const auto mark=QStringLiteral("[%1=\"%2\"]").arg(QLatin1String(schemeProperty),Theme::name(scheme));
  for(const auto& rule:render(scheme).remove(comments).split('}',Qt::SkipEmptyParts)){
   const auto open=rule.indexOf('{');if(open<0)continue;
   QStringList selectors;
   for(auto selector:rule.left(open).split(',')){
    selector=selector.simplified();if(selector.isEmpty())continue;
    // The mark goes on the element the rule styles: the last compound,
    // before any pseudo-state or sub-control.
    const auto last=qMax(selector.lastIndexOf(' '),selector.lastIndexOf('>'))+1;
    const auto pseudo=selector.indexOf(':',last);
    selectors.append(pseudo<0?selector+mark:selector.left(pseudo)+mark+selector.mid(pseudo));
   }
   if(!selectors.isEmpty())result+=selectors.join(", ")+" {"+rule.mid(open+1)+"}\n";
  }
 }
 return result;
}
void followScheme(QApplication& app,std::function<void()> beforeRepolishHook){
 static bool following=false;
 if(beforeRepolishHook)beforeRepolish().append(std::move(beforeRepolishHook));
 if(std::exchange(following,true))return;
 app.installEventFilter(new SchemeMarker(&app));
 for(auto* widget:QApplication::allWidgets())widget->setProperty(schemeProperty,Theme::name(Theme::scheme()));
 QObject::connect(&Theme::Notifier::instance(),&Theme::Notifier::changed,&app,[]{
  for(const auto& hook:beforeRepolish())hook();
  for(auto* widget:QApplication::allWidgets())if(widget->isVisible()&&stale(widget))repolish(widget);
 });
}
void apply(QApplication& app){
 if(app.property("putgdUiApplied").toBool())return;
 app.setProperty("putgdUiApplied",true);
 // The app style paints every control from the tokens (2026-10-26); no
 // application stylesheet, so nothing re-parses on a scheme switch.
 Ui::install(app);
 // A scheme switch restyles every open window and dialog without a restart.
 followScheme(app,[&app]{setPalette(app);});
}
namespace {
// Renders IconArt glyphs in the scheme active when Qt asks for a pixmap, so an
// icon set once on a button follows later scheme switches.
class ThemedIcon final:public QIconEngine {
public:
 explicit ThemedIcon(QString name):name_(std::move(name)){}
 QIconEngine* clone()const override{return new ThemedIcon(name_);}
 QString key()const override{return QStringLiteral("putgd-themed");}
 QSize actualSize(const QSize& size,QIcon::Mode,QIcon::State)override{const int side=qMin(size.width(),size.height());return {side,side};}
 QPixmap pixmap(const QSize& size,QIcon::Mode mode,QIcon::State state)override{return scaledPixmap(size,mode,state,1.0);}
 QPixmap scaledPixmap(const QSize& size,QIcon::Mode mode,QIcon::State,qreal scale)override{
  const int side=qMax(1,qRound(qMin(size.width(),size.height())*scale));
  const auto& p=Theme::current();const bool disabled=mode==QIcon::Disabled,selected=mode==QIcon::Selected;
  const auto key=QStringLiteral("%1/%2/%3/%4").arg(name_,Theme::name(Theme::scheme())).arg(int(disabled)+2*int(selected)).arg(side);
  static QHash<QString,QPixmap> cache;if(const auto found=cache.constFind(key);found!=cache.cend())return *found;
  // Help stays muted; action outlines use the foreground for their state.
  const auto art=IconArt::symbol(name_,disabled?p.textDisabled:name_=="info"?p.textMuted:selected?p.iconSelected:p.icon,qMax(1,(side+23)/24),disabled?p.textDisabled.darker(150):selected?p.iconSecondarySelected:p.iconSecondary);
  auto pixmap=QPixmap::fromImage(art.scaled(side,side,Qt::KeepAspectRatio,Qt::SmoothTransformation));pixmap.setDevicePixelRatio(scale);
  if(cache.size()>512)cache.clear();cache.insert(key,pixmap);return pixmap;
 }
 void paint(QPainter* painter,const QRect& rect,QIcon::Mode mode,QIcon::State state)override{
  const qreal scale=painter->device()?painter->device()->devicePixelRatioF():1.0;painter->drawPixmap(rect,scaledPixmap(rect.size(),mode,state,scale));
 }
private:QString name_;
};
}
QIcon icon(const QString& name){
 // The brand mark keeps its own colours in every scheme.
 if(name=="brand")return icon(name,Theme::brandGold());
 return QIcon(new ThemedIcon(name));
}
static QIcon trayPixmaps(const IconArt::TrayIcon& state){
 QIcon result;
 for(int size:IconArt::trayPixelSizes)
  result.addPixmap(QPixmap::fromImage(IconArt::liftTrayAtSize(state,size)));
 return result;
}
QIcon icon(const QString& name,const QColor& color,int percent,int recording){
 static QHash<QString,QIcon> cache;const auto key=name+color.name(QColor::HexArgb);
 const bool progress=name=="tray"&&(percent!=-1||recording);
 if(!progress&&cache.contains(key))return cache.value(key);
 QIcon result;
 if(name=="brand") {
  for(int scale:{1,2,4,8}) {
   auto image=IconArt::liftApp(color,scale);image.setDevicePixelRatio(1);
   result.addPixmap(QPixmap::fromImage(image));
  }
 } else if(name=="tray")result=trayPixmaps({color,percent,recording});
 else for(int scale:{1,2,3})result.addPixmap(QPixmap::fromImage(IconArt::symbol(name,color,scale)));
 if(!progress)cache.insert(key,result);
 return result;
}
QIcon trayIcon(const IconArt::TrayIcon& state){
 if(!state.done&&(state.glyph==IconArt::TrayGlyph::Mark||state.recording||state.percent==-2))return icon("tray",state.color,state.percent,state.recording);
 return trayPixmaps(state);
}
QWidget* header(const QString& title,const QString& subtitle,QWidget* parent){auto* widget=new QWidget(parent);auto* layout=new QVBoxLayout(widget);layout->setContentsMargins(0,0,0,space(Space::xs));layout->setSpacing(space(Space::s));auto* heading=new QLabel(title,widget);role(heading,"title");layout->addWidget(heading);if(!subtitle.isEmpty()){auto* description=new QLabel(subtitle,widget);description->setWordWrap(true);role(description,"subtitle");layout->addWidget(description);}return widget;}
QFrame* card(const QString& title,const QString& subtitle,QWidget* parent){auto* frame=new QFrame(parent);role(frame,"card");frame->setMaximumWidth(Ui::scaled(720));auto* layout=new QVBoxLayout(frame);layout->setContentsMargins(0,space(Space::xl),0,0);layout->setSpacing(space(Space::s));auto* heading=new QLabel(title,frame);role(heading,"sectionTitle");layout->addWidget(heading);if(!subtitle.isEmpty()){auto* description=new QLabel(subtitle,frame);description->setWordWrap(true);role(description,"subtitle");layout->addWidget(description);}return frame;}
void alignFormValue(QLabel* caption,QLabel* value){
 caption->setAlignment(Qt::AlignLeft|Qt::AlignVCenter);value->setAlignment(Qt::AlignLeft|Qt::AlignVCenter);value->setMinimumHeight(Ui::scaled(Ui::Metric::control));
 if(auto* parent=value->parentWidget())for(auto* form:parent->findChildren<QFormLayout*>()){
  int row=-1;QFormLayout::ItemRole role;form->getWidgetPosition(value,&row,&role);if(row<0)continue;
  form->setLabelAlignment(Qt::AlignLeft|Qt::AlignBaseline);form->setAlignment(caption,Qt::AlignLeft|Qt::AlignBaseline);form->setAlignment(value,Qt::AlignLeft|Qt::AlignBaseline);
 }
}
void styleForm(QFormLayout* form){form->setContentsMargins(0,0,0,0);form->setHorizontalSpacing(space(Space::l));form->setVerticalSpacing(space(Space::m));form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);form->setRowWrapPolicy(QFormLayout::DontWrapRows);form->setLabelAlignment(Qt::AlignLeft|Qt::AlignTop);}
void alignChoices(QWidget* owner,const QList<QFormLayout*>& family){
 class ChoiceFamily final:public QObject {
 public:
  ChoiceFamily(QWidget* owner,const QList<QFormLayout*>& forms):QObject(owner){
   QSet<ChoiceBox*> seen;
   for(auto* form:forms)for(int row=0;row<form->rowCount();++row){auto* item=form->itemAt(row,QFormLayout::FieldRole);if(!item||!item->widget())continue;auto* field=item->widget();auto controls=field->findChildren<QComboBox*>();if(auto* combo=qobject_cast<QComboBox*>(field))controls.prepend(combo);for(auto* combo:controls)if(auto* choice=dynamic_cast<ChoiceBox*>(combo);choice&&!seen.contains(choice)){
    seen.insert(choice);choices_.append(choice);choice->installEventFilter(this);if(auto* holder=choice->parentWidget())holder->installEventFilter(this);
    connect(choice->model(),&QAbstractItemModel::dataChanged,this,[this]{schedule();});connect(choice->model(),&QAbstractItemModel::rowsInserted,this,[this]{schedule();});connect(choice->model(),&QAbstractItemModel::rowsRemoved,this,[this]{schedule();});connect(choice->model(),&QAbstractItemModel::modelReset,this,[this]{schedule();});
   }}schedule();
  }
 protected:
  bool eventFilter(QObject*,QEvent* event)override{if(event->type()==QEvent::FontChange||event->type()==QEvent::StyleChange||event->type()==QEvent::Show||event->type()==QEvent::Hide||event->type()==QEvent::LayoutRequest)schedule();return false;}
 private:
  void schedule(){if(pending_)return;pending_=true;QTimer::singleShot(0,this,[this]{apply();pending_=false;});}
  void apply(){
   for(auto* choice:choices_){if(choice->property("uiFullWidth").toBool()){choice->setMaximumWidth(QWIDGETSIZE_MAX);continue;}QWidget* target=choice;int unitWidth=0;if(auto* holder=choice->parentWidget())for(auto* label:holder->findChildren<QLabel*>(Qt::FindDirectChildrenOnly))if(label->property("visualRole")=="unitSuffix"){target=holder;unitWidth=label->isHidden()?0:label->sizeHint().width();break;}
    const int preferred=Ui::scaled(choice->property("formWidth").toInt()>0?choice->property("formWidth").toInt():320),width=preferred+unitWidth;choice->setMinimumWidth(qMin(choice->minimumWidth(),preferred));if(choice->property("formChoiceWidth").toInt()!=preferred){choice->setProperty("formChoiceWidth",preferred);choice->updateGeometry();}
    // A shared preferred width still shrinks when a stacked form is narrow.
    target->setMaximumWidth(width);choice->setMaximumWidth(preferred);
   }
  }
  QList<ChoiceBox*> choices_;bool pending_=false;
 };
 new ChoiceFamily(owner,family);
}
QString indicators(Theme::Scheme scheme){
    static std::unique_ptr<QTemporaryDir> folder;
    static QHash<QString, QString> painted;
    const auto key = Theme::name(scheme) + "-" + QString::number(Ui::scaled(1000));
    if (const auto found = painted.constFind(key); found != painted.cend()) return *found;
    if (!folder) folder = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/putgd-theme-XXXXXX");
    if (!folder->isValid()) return {};
    const auto path = folder->filePath(key);
    QDir().mkpath(path);
    paintIndicators(path, Theme::palette(scheme));
    painted.insert(key, path);
    return path;
}
}
