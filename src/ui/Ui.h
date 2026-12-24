#pragma once
#include "WindowButtons.h"
#include <QUrl>
#include <QJsonObject>
#include <functional>
#include <utility>
#include "Theme.h"
#include "IconArt.h"
#include "RoundedBox.h"
#include "Dialog.h"
#include <QFont>
#include <QIcon>
#include <QList>
#include <QLabel>
#include <QLayout>
#include <QPointer>
#include <QProxyStyle>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QStringList>
#include <QWidget>
#include "putgd/strings/ui.h"

class QPushButton;class QApplication;class QLineEdit;
class QGridLayout;class QFormLayout;class QAbstractButton;class QAbstractScrollArea;class QFontMetricsF;class QBoxLayout;class QFrame;class QHBoxLayout;class QLabel;class QMenu;class QToolButton;
class QHeaderView;class QComboBox;class QAbstractItemView;

// put.gd's visual language (2026-10-26): one painted control set for every
// app-owned surface. Paint owns appearance; the Qt widget underneath keeps
// input, focus, text editing, accessibility and OS integration. Colours are
// the Theme tokens, read when painting, so a scheme switch is a repaint.
namespace putgd::Ui {
// Geometry in logical pixels at the default text scale.
namespace Metric {
constexpr int space = 4, control = 36, controlCompact = 28, compactRadius = 5, iconTarget = 32, radius = 6, segmentRadius = 6, trackRadius = 10, swatchRadius = 4, smallRadius = 4, containerRadius = 10, segmentInset = 4;
constexpr int header = 56, icon = 20, splitZone = 26;
// A split button's menu half: a full 32 px pointer target with the same small
// chevron (combo boxes and menu buttons keep splitZone for their chevron).
constexpr int splitArrow = 32;
constexpr int navRow = 38, destinationRow = 68, historyRow = 76, thumbWidth = 80, thumbHeight = 50;
constexpr int sidebar = 216, settingsSidebar = sidebar, destinationSidebar = sidebar, inspector = 340;
// Each form family measures its labels up to this bound.
constexpr int labelGutter = 220;
// Responsive content (ColumnRule): one readable column up to contentColumn; two columns of at
// least twoColumnMinimum and at most twoColumnMaximum each where both fit; the History details pane
// takes historyDetailsShare percent of the list page up to historyDetailsMaximum.
constexpr int contentColumn = 880, twoColumnMinimum = 600, twoColumnMaximum = 760;
constexpr int historyDetailsShare = 30, historyDetailsMaximum = 560;
}
// Type sizes and minimum line boxes in logical pixels.
namespace Type {
constexpr int caption = 12, metadata = caption, micro = caption, maskBadge = 12;
constexpr int body = 14, label = 14, section = 16, page = 22, compactPage = 20, technical = 13, display = 28;
constexpr int captionLine = 16, bodyLine = 20, sectionLine = 22, pageLine = 28;
constexpr int sectionAbove = 24, sectionBelow = 8;
}
enum class Space { xs = 4, s = 8, m = 12, l = 16, xl = 24, xxl = 32 };
// Decorative gaps and insets follow text only up to 1.15x; line boxes and
// control heights keep following the full font scale through scaled().
int space(Space);
int lineHeight(int pixels);
// Families registered by Fonts::load (IBM Plex) in processes that bundle them;
// the system families elsewhere.
QString uiFamily();
QString monoFamily();
void setFamilies(const QString& ui, const QString& mono);
QFont font(int pixels = Type::body, bool strong = false);
QFont labelFont(bool selected = false);
QFont monoFont(int pixels = Type::metadata);
// Places the system color emoji family behind the font's primary family so
// emoji do not fall through to Fontconfig symbol fonts.
QFont withColorEmoji(QFont);
// Escaped HTML segments (including colour spans); wrap only between segments.
QString separatedLines(QStringList segments, const QFont&, int width);
// Orthogonal to colour roles; restored on every polish.
void setMono(QWidget*, int pixels = Type::metadata);
QColor mix(const QColor& a, const QColor& b, qreal amount);
// The hairline between a raised control and its surface: quieter than border.
// Buttons use it; their labels identify them.
QColor controlStroke();
// The 3:1 boundary of an essential input (Theme's controlOutline): text
// fields, combo boxes, spin boxes, check boxes and radio buttons.
QColor controlOutline();
// True while the widget has focus that came from the keyboard.
bool keyboardFocus(const QWidget*);
// A locked value: a disabled control that still states something, such as a
// setting inherited from a default or one held while setup runs. It reads as
// information, not as an unavailable action: textMuted (4.5:1) in a quiet
// read-only frame, without a combo box's chevron or a spin box's steps. The
// mark applies only while the control is disabled; the caller still decides
// that. Unavailable actions keep textDisabled.
void setLocked(QWidget*, bool locked);
bool isLocked(const QWidget*);

// Installs the app style, palette and font on the application and keeps
// them in step with Theme scheme switches. Safe to call more than once.
void install(QApplication&);
QPalette palette();

// Glyphs drawn from paths, for chrome controls IconArt has no symbol for:
// "menu", "more", "minimize", "maximize", "restore", "close", "chevron-down",
// "chevron-right", "chevron-left", "check". Follows scheme switches like Ui::icon.
QIcon chromeIcon(const QString& name);
void paintChromeGlyph(QPainter&, const QRectF&, const QString& name, const QColor&);
void paintChevron(QPainter&, const QPointF& centre, qreal size, Qt::ArrowType, const QColor&, qreal width = 0);
// The baseline that puts the ink of text (its tight bounds) on centre.
qreal opticalBaseline(const QFontMetricsF&, const QString&, qreal centre);
// The desktop text size against the design's 14 px body (1 to 2); type and
// control heights scale with it. See Ui.cpp.
qreal textScale();
int scaled(int pixels);
// One edge for History, Settings and Destinations; text enlargement has a bounded cap.
int railWidth();
// Top inset above every rail page's header row; the row is Metric::control tall so headings share one centre line across tabs.
inline int pageHeaderTop() { return space(Space::l); }
// Text vertically centred on its ink, elided to the rectangle.
void paintText(QPainter&, const QRectF&, const QString&, const QColor&, const QFont&, Qt::Alignment = Qt::AlignLeft | Qt::AlignVCenter, Qt::TextElideMode = Qt::ElideRight);
// A chip: a short fact about a row ("Images only"), metadata text in a quiet outlined box. The
// "chip" role draws a QLabel this way; delegates paint the same with paintChip at its chipSize.
QSize chipSize(const QString&);
void paintChip(QPainter&, const QPointF& topLeft, const QString&, bool enabled = true);

class Style final : public QProxyStyle {
    Q_OBJECT
public:
    Style();
    void polish(QWidget*) override;
    void unpolish(QWidget*) override;
    void polish(QPalette&) override;
    int pixelMetric(PixelMetric, const QStyleOption* = nullptr, const QWidget* = nullptr) const override;
    int styleHint(StyleHint, const QStyleOption* = nullptr, const QWidget* = nullptr, QStyleHintReturn* = nullptr) const override;
    QSize sizeFromContents(ContentsType, const QStyleOption*, const QSize&, const QWidget* = nullptr) const override;
    QRect subElementRect(SubElement, const QStyleOption*, const QWidget* = nullptr) const override;
    QRect subControlRect(ComplexControl, const QStyleOptionComplex*, SubControl, const QWidget* = nullptr) const override;
    SubControl hitTestComplexControl(ComplexControl, const QStyleOptionComplex*, const QPoint&, const QWidget* = nullptr) const override;
    void drawPrimitive(PrimitiveElement, const QStyleOption*, QPainter*, const QWidget* = nullptr) const override;
    void drawControl(ControlElement, const QStyleOption*, QPainter*, const QWidget* = nullptr) const override;
    void drawComplexControl(ComplexControl, const QStyleOptionComplex*, QPainter*, const QWidget* = nullptr) const override;
    QPixmap generatedIconPixmap(QIcon::Mode, const QPixmap&, const QStyleOption*) const override;
protected:
    bool eventFilter(QObject*, QEvent*) override;
private:
    void drawButtonLabel(const QStyleOption*, const QString& text, const QIcon&, QSize iconSize, QPainter*, const QWidget*, QRect body) const;
};

// Whether a widget may animate: the style's animation hint, and reduced motion where Qt reports it.
bool motionAllowed(const QWidget*);
// Recessed media only: a soft shadow painted before the image.
void paintImageShadow(QPainter&, const QRectF&);

// A region of the window: its fill token and the hairlines on its edges.
// role: "bg" (default), "well", "surface" or "raised".
class Surface : public QWidget {
    Q_OBJECT
public:
    explicit Surface(const char* role = "bg", Qt::Edges hairlines = {}, QWidget* parent = nullptr);
    void setHairlines(Qt::Edges edges) { edges_ = edges; update(); }
protected:
    void paintEvent(QPaintEvent*) override;
private:
    QByteArray role_;
    Qt::Edges edges_;
};
// One hairline, horizontal unless asked otherwise.
QFrame* rule(QWidget* parent = nullptr, Qt::Orientation = Qt::Horizontal);
// A label in a type role: "page", "section", "body", "strong", "meta",
// "micro", "muted" and the status roles "success", "warning", "danger".
QLabel* label(const QString& text, const char* role = "body", QWidget* parent = nullptr);
// Shared inline notice. Text wraps; actions move below it when space is short.
// Hosts own visibility and connect the buttons to existing session commands.
class Banner final : public QWidget {
    Q_OBJECT
public:
    enum class Tone { Info, Warning, Error, Success };
    explicit Banner(Tone tone, const QString& text = {}, QWidget* parent = nullptr);
    void setTone(Tone);
    Tone tone() const { return tone_; }
    void setText(const QString&);
    void setIcon(const QIcon&); // Null restores the tone's glyph.
    void setAction(const QString& text); // Empty hides the action.
    void setDismissible(bool, const QString& name = putgd::strings::ui::ui::dismiss_notice());
    // Fills the box with the tone's surface (warningSurface for Warning), for a standing notice the
    // page leads with. Error banners are always filled.
    void setTinted(bool);
    QLabel* textLabel() const { return text_; }
    QPushButton* actionButton() const { return action_; }
    QToolButton* dismissButton() const { return dismiss_; }
    // Complex feedback can retain its existing accessible controls and IDs.
    void setContentWidget(QWidget*);
    void announce(const QString& message = {}); // Ui::announceShown, by default for the notice's own text.
protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void hideEvent(QHideEvent*) override;
private:
    void styleContent();
    void placeAction();
    Tone tone_;
    QIcon icon_;
    QGridLayout* row_;
    QLabel* text_;
    QWidget* content_;
    QPushButton* action_;
    QToolButton* dismiss_;
    bool stacked_ = false;
    bool tinted_ = false;
};
// Normal readable text with an amber alert glyph; include a word naming the problem.
QLabel* warningLabel(const QString& text, QWidget* parent = nullptr);
// Read-only details: selectable by mouse and keyboard, focusable, without a text cursor.
void readOnlyText(QLabel*);
// One privacy warning for image and recording blur; the action uses the host
// editor's existing Redact command. The host decides when it is visible.
QString blurWarningText();
QWidget* blurWarning(const std::function<void()>& useRedact, QWidget* parent = nullptr);
// Neutral item selection, distinct from the keyboard focus ring and navigation markers.
void paintSelection(QPainter&, const QRectF&, bool keyboardFocused = false, qreal radius = 8);
// A filled round status dot (a recording's state), painted with
// paintRoundedBox rather than a stylesheet radius.
class Dot final : public QWidget {
public:
    explicit Dot(QWidget* parent = nullptr) : QWidget(parent) {}
    void setColor(const QColor&);
    QColor color() const { return color_; }
protected:
    void paintEvent(QPaintEvent*) override;
private:
    QColor color_;
};

// Rows of a page's sidebar: icon, label and an optional second line (role
// SecondLineRole), with the shared hover, selected fill and focus ring.
class NavigationDelegate final : public QStyledItemDelegate {
    Q_OBJECT
public:
    static constexpr int SecondLineRole = Qt::UserRole + 40;
    static constexpr int WrapLabelRole = Qt::UserRole + 41;
    // A short muted count at the row's right edge (History's category totals);
    // TrailingDangerRole paints it in the error colour.
    static constexpr int TrailingRole = Qt::UserRole + 42;
    static constexpr int TrailingDangerRole = Qt::UserRole + 43;
    static constexpr int StatusToneRole = Qt::UserRole + 44;
    explicit NavigationDelegate(QObject* parent, int rowHeight = Metric::navRow);
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override;
    void paint(QPainter*, const QStyleOptionViewItem&, const QModelIndex&) const override;
private:
    int rowHeight_;
};

// Text that elides in the middle unless word wrapping is requested;
// the full text stays in its tooltip and accessible name. A revealable label
// (an actionable summary, not a heading) is also a tab stop: Enter, Space or a
// click opens its full plain text in a small popup a keyboard can read, select
// and close with Escape.
class ElidedLabel final : public QLabel {
    Q_OBJECT
public:
    explicit ElidedLabel(QWidget* parent = nullptr);
    void setText(const QString&);
    void setRevealable(bool);
    void setElideMode(Qt::TextElideMode mode) { elideMode_ = mode; update(); }
    void setRevealText(const QString& text) { revealText_ = text; }
    void setRevealTitle(const QString& title) { revealTitle_ = title; }
    void setRevealActionName(const QString& name) { revealActionName_ = name; }
    QString revealActionName() const { return revealActionName_; }
    bool revealable() const { return revealable_; }
    bool elided() const;
    int heightForWidth(int) const override;
    // Opens full text for a revealable label or a separately titled Details action.
    void reveal();
    QWidget* fullTextPopup() const { return popup_; }
    QSize minimumSizeHint() const override;
    QSize sizeHint() const override;
protected:
    bool event(QEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void focusInEvent(QFocusEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
private:
    Qt::TextElideMode elideMode_ = Qt::ElideMiddle;
    QRect textRect() const;
    bool revealable_ = false;
    QString revealText_;
    QString revealTitle_;
    QString revealActionName_ = putgd::strings::ui::ui::show_full_text();
    QPointer<QWidget> popup_;
};

// Browser failures stay beside the originating action, with the exact link to copy.
class BrowserFeedback final : public QWidget {
public:
    explicit BrowserFeedback(QWidget* parent = nullptr);
    std::function<void(const QJsonObject&)> opening(const QUrl&);
    void clear();
protected:
    void showEvent(QShowEvent*) override;
private:
    QLabel* message_;
    QPushButton* copy_;
    QUrl url_;
    quint64 request_ = 0;
};

// The segmented control: one track, a raised selected segment, labels centred
// on their segment. A QTabBar underneath keeps keyboard and accessible tabs.
class Segmented final : public QTabBar {
    Q_OBJECT
public:
    explicit Segmented(QWidget* parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
protected:
    QSize tabSizeHint(int) const override;
    QSize minimumTabSizeHint(int index) const override { return tabSizeHint(index); }
    void paintEvent(QPaintEvent*) override;
};

// The segmented track for a few checkable quiet buttons (List / Gallery):
// the same track as Segmented behind them; each button stays a real button.
class SegmentTrack final : public QWidget {
    Q_OBJECT
public:
    explicit SegmentTrack(QWidget* parent = nullptr);
    void addButton(QToolButton*);
protected:
    void paintEvent(QPaintEvent*) override;
};

// The window header shared by the main window and document windows: the
// application menu and name at the left, a centred slot (navigation or a
// document title), and window controls at the right when put.gd draws its own
// frame. The window manager still moves, resizes, maximizes and closes the
// window (QWindow system move/resize); with PUTGD_SYSTEM_DECORATIONS=1 the
// desktop's own frame is used instead and the window controls are hidden.
class WindowHeader final : public QWidget {
    Q_OBJECT
public:
    // Standard: the 56 px band of the main window and the editor. Compact: one
    // line for windows whose content needs the height (Review); its height
    // follows the title's text metrics with 32 px window controls, and it is
    // hidden when the desktop draws the frame (whose title bar names the window).
    enum class Density { Standard, Compact };
    explicit WindowHeader(QWidget* window, QMenu* menu = nullptr, Density density = Density::Standard);
    void setCentre(QWidget*);
    // Optional leading content takes the remaining width beside a fixed centre.
    // Passing nullptr restores the brand; the caller owns the removed content.
    void setLeading(QWidget*);
    // A document's name and its truthful upload state ("Not uploaded"). The
    // compact header shows the name only; keep the state elsewhere.
    void setDocument(const QString& name, const QString& state = {});
    void addTrailing(QWidget*);
    QToolButton* menuButton() const { return menu_; }
    Density density() const { return density_; }
    void chromeAfter(QWidget* last);
    void setButtonLayout(const WindowButtonLayout&);
    // For a small fixed-size window: only the close button, wherever the desktop
    // puts it, and no maximize on double-click or window menu on the band.
    void setCloseOnly();
    // The compact band's height for the current fonts: the title's line height
    // plus padding, never less than a 32 px control target plus padding.
    int compactHeight() const;
    // Whether put.gd draws this process's window frames.
    static bool customFrame();
    // Tests and the preview force the custom frame on or off on platforms where
    // it is otherwise decided by the platform name (offscreen). 0: no override.
    static void setCustomFrameOverride(int forced);
    // Tests: as on Hyprland, which tells every Wayland window that it is maximized (#3250).
    static void setAlwaysToldMaximized(bool);
    // Makes a top-level window frameless (when customFrame()) with resize
    // edges, and puts this header above its content.
    static WindowHeader* install(QWidget* window, QBoxLayout* rootLayout, QMenu* menu = nullptr, Density density = Density::Standard);
protected:
    void mousePressEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void contextMenuEvent(QContextMenuEvent*) override;
    void paintEvent(QPaintEvent*) override;
    void changeEvent(QEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;
private:
    void syncWindowState();
    void fitHeight();
    Density density_ = Density::Standard;
    bool closeOnly_ = false;
    QPointer<QWidget> window_;
    QToolButton* menu_ = nullptr;
    QLabel* name_ = nullptr;
    QHBoxLayout* row_ = nullptr;
    QWidget* centre_ = nullptr;
    QWidget* leading_ = nullptr;
    QWidget* leadingContent_ = nullptr;
    QWidget* trailing_ = nullptr;
    QHBoxLayout* trailingRow_ = nullptr;
    QWidget *leftButtons_ = nullptr, *rightButtons_ = nullptr;
    QList<QToolButton*> chromeOrder_;
    ElidedLabel* docName_ = nullptr;
    QLabel* docState_ = nullptr;
    QToolButton *minimize_ = nullptr, *maximize_ = nullptr, *close_ = nullptr;
};
// An item view drawn on the surface behind it (no Base fill of its own).
void transparentView(QAbstractScrollArea*);
// One gutter for a page, or a family of forms including hidden pages
// (widest label, capped at 240 scaled px). Choices cap at 400 scaled px;
// text and path fields grow. Call once a page's forms are built.
void alignForms(QWidget* page, const QList<QFormLayout*>& sharedForms = {});
// Side by side while the watched widget is at least threshold px wide,
// stacked below that: never two cramped columns.
void responsiveColumns(QBoxLayout*, QWidget* watched, int threshold);
// Responsive content (visual-language.md, "Responsive layout"). A page's content grows with the
// window up to one readable column (single); when two columns of at least minimum fit side by side
// with columnGap() between them, pages that can split use two of at most maximum each. Widths are
// logical px: single and maximum follow the text size, minimum follows it only up to 1.25x, so a
// large-text window still splits once its columns hold their rows inline (measured in the catalog).
struct ColumnRule { int single = Metric::contentColumn, minimum = Metric::twoColumnMinimum, maximum = Metric::twoColumnMaximum; };
// Rows of a short caption and a compact value (Hotkeys): they split sooner and stay narrower, so a
// caption never sits far from its value.
constexpr ColumnRule keyRows{640, 400, 560};
int columnGap();
bool splitsInto2(int room, const ColumnRule& rule = {});
int contentWidth(int room, bool splits, const ColumnRule& rule = {});
// Sections in one column, or in two when each gets at least the two-column minimum. Reading order
// runs down the left column, then the right: the first sections go left, split where the two
// column heights come closest. The split is kept while sections grow or shrink (a disclosure
// opening never moves a section to the other column) and chosen again only when the column count or
// the shown sections change. Only placement (setGeometry) commits a split; measuring is side-effect free.
class CardColumns final : public QLayout {
public:
    explicit CardColumns(QWidget* parent = nullptr);
    ~CardColumns() override;
    void setRule(const ColumnRule& rule) { rule_ = rule; splitKey_.clear(); invalidate(); }
    // Choose the split again at the next placement: for a change that settles the sections' layout
    // (rows stacking or unstacking), not for one the user makes.
    void resetSplit() { splitKey_.clear(); invalidate(); }
    // Whether these sections would use two columns at this width: two columns fit and every
    // shown section's minimum width fits one of them.
    bool splitsAt(int width) const { return plan(width, false).columns == 2; }
    void addItem(QLayoutItem*) override;
    int count() const override { return int(items_.size()); }
    QLayoutItem* itemAt(int index) const override { return items_.value(index); }
    QLayoutItem* takeAt(int index) override;
    QSize sizeHint() const override;
    QSize minimumSize() const override;
    Qt::Orientations expandingDirections() const override { return Qt::Horizontal; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override;
    void setGeometry(const QRect&) override;
    // The columns used at the current width, and the items each holds in order.
    int columns() const { return placed_.columns; }
    int columnOf(QLayoutItem*) const;
private:
    struct Plan { int columns = 1, split = 0, column = 0, height = 0; QList<QLayoutItem*> shown; };
    Plan plan(int width, bool commit) const;
    int itemHeight(QLayoutItem*, int width) const;
    QList<QLayoutItem*> items_;
    ColumnRule rule_;
    mutable QList<QLayoutItem*> splitKey_;
    mutable int split_ = -1;
    Plan placed_;
};
// Show a title from its beginning when it is not being edited. Keep the normal
// shrinkable line-edit geometry so long names cannot displace adjacent actions.
void showTextStartWhenUnfocused(QLineEdit*);
// Icon-only controls also name themselves when reached by keyboard.
void focusTooltips(QAbstractButton*);
// Plain tooltip text broken into lines of a reading width. Widget, menu and
// drop-down list tooltips get it from Ui::install; pass text shown with
// QToolTip::showText, or another view's Qt::ToolTipRole, through it.
QString tooltipText(const QString&);
// A disclosure button: a quiet, checkable button with one chevron (right when
// collapsed, down when expanded) whose accessible description says which.
void disclosure(QToolButton*);
// Builds a button in a role (see Style): "primary", "lead", "secondary" (default),
// "quiet", "danger", "link". glyph is an IconArt name, or empty.
QToolButton* toolButton(const QString& text, const QString& glyph = {}, const char* role = nullptr, QWidget* parent = nullptr);

// Application styling, scheme following, glyphs and the shared settings rows.
void apply(QApplication&);
// #237: every widget carries the active scheme in its themeScheme property,
// and stylesheets hold both schemes' rules, each scoped to that mark, so a
// switch never replaces a stylesheet: Qt re-polishes every widget below one
// that changes, which took over a second with History and Settings open. A
// switch re-polishes only the visible widgets (after the hooks, which set
// palettes); a hidden one catches up just before it is shown.
QString schemeScoped(const std::function<QString(Theme::Scheme)>& render);
void followScheme(QApplication&,std::function<void()> beforeRepolish={});
// Wheel input over a closed control scrolls the pane under it, never the
// control's value (#26, #2117). Every dropdown is a choiceBox; every other
// control that changes its value on the wheel (spin boxes, sliders, tab bars,
// font choices) is built with wheelSafe, and a subclass calls
// leaveWheelToPane(this) in its constructor. An open dropdown list still
// scrolls, and keys, clicks and the step buttons still change the value.
// tests/ci/test_wheel_input.py fails on a control built any other way.
QComboBox* choiceBox(QWidget* parent);
void leaveWheelToPane(QWidget* control);
template<class Control,class... Args> Control* wheelSafe(Args&&... args){
 auto* control=new Control(std::forward<Args>(args)...);
 if constexpr(requires{control->tabBar();})leaveWheelToPane(control->tabBar());else leaveWheelToPane(control);
 return control;
}
// A glyph in the active scheme's icon colours. QIcon users repaint it in the
// new colours after a scheme switch (#60); a pixmap taken from it does not.
QIcon icon(const QString& name);
// A glyph in a fixed colour: tray tints, glyphs drawn on the accent.
QIcon icon(const QString& name,const QColor& color,int percent=-1,int recording=0);
// One tray frame, for the Qt tray. Never cached: seasonal and progress frames come and go.
QIcon trayIcon(const IconArt::TrayIcon& icon);
// Folder of the check, radio, chevron and spin step images painted from the
// scheme's tokens (1x and @2x) in a private temporary folder for this process,
// for stylesheets' image urls; empty when it cannot be written.
QString indicators(Theme::Scheme);
QWidget* header(const QString& title,const QString& subtitle,QWidget* parent);
QFrame* card(const QString& title,const QString& subtitle,QWidget* parent);
void styleForm(QFormLayout*);
void alignChoices(QWidget* owner,const QList<QFormLayout*>& family);
void alignFormValue(QLabel* caption,QLabel* value);
void role(QWidget*,const char*);
QLabel* floatingFeedback(QWidget* area,const QList<QWidget*>& companions = {});
void feedback(QLabel*,const QString&,bool error=false);
// Has a screen reader say text now. Linux ignores QAccessible::Alert, and Qt before 6.8 has nothing else (#2956).
void announce(QWidget* source,const QString& text);
// The same for a line or notice that shows text: once, only while it is showing, and not again until its text changes
// or, for a Banner, it was hidden. An empty text forgets what was said (#2977).
void announceShown(QWidget* shown,const QString& text);
void success(QLabel*,const QString&);
QToolButton* helpButton(const QString& title,const QString& description,QWidget* control,QWidget* parent);
// The same help dialog without a button (a menu entry opens it).
QWidget* settingLabel(const QString& title,const QString& description,QWidget* control,QWidget* parent);
QWidget* settingRow(const QString& title,const QString& description,QWidget* control,QWidget* parent);
// Applies the bundled font and the scheme palette to a window and its
// descendants, with an optional window stylesheet template (same %token%
// placeholders, both schemes, see schemeScoped); a scheme switch re-applies
// the palette. Defined in putgd_ui (UiWindow.cpp): it needs the bundled fonts.
void styleWindow(QWidget& root, const QString& extraTemplate = {});
}
