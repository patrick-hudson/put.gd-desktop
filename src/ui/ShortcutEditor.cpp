#include "ShortcutEditor.h"
#include "ShortcutKeyboard.h"
#include "Ui.h"
#include "core/CommandText.h"
#include "core/Settings.h"
#include <QAccessible>
#include <QAccessibleWidget>
#include <QApplication>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QStyleOptionButton>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>

namespace putgd {
using Ui::Space;
using Ui::space;

namespace {
QString title(const QString& action) { return action.left(1).toUpper() + action.mid(1); }

// The width a layout gave this widget, or fallback before any layout placed it. A widget built
// on a hidden page keeps Qt's unplaced 100 px default until that page is first shown; measuring
// that as a real width stacked every hotkey row on the page's first view.
int placedWidth(const QWidget* widget, int fallback) {
 return widget->testAttribute(Qt::WA_Resized) && widget->width() > 0 ? widget->width() : fallback;
}

QString endSentence(QString text) {
 text = text.trimmed();
 if (!text.isEmpty() && !text.endsWith('.') && !text.endsWith('!') && !text.endsWith('?')) text += '.';
 return text;
}

QStringList actualList(const QJsonValue& value) {
 QStringList out;
 if (value.isString()) {
  if (!value.toString().isEmpty()) out.append(value.toString());
 } else {
  for (const auto& item : value.toArray()) if (!item.toString().isEmpty()) out.append(item.toString());
 }
 return out;
}

QString boundedPlain(QString text, int maxLen = 48) {
 text = text.simplified();
 if (text.size() > maxLen) text = text.left(maxLen - 1) + QChar(0x2026);
 return text;
}

bool matchesRequested(const QJsonObject& entry, const QString& expected) {
 const QString reported = entry["requested"].toString();
 if (expected.isEmpty()) return reported.isEmpty();
 if (reported.isEmpty()) return false;
 const auto a = QKeySequence::fromString(reported, QKeySequence::PortableText);
 const auto b = QKeySequence::fromString(expected, QKeySequence::PortableText);
 return !a.isEmpty() ? a == b : reported == expected;
}

QString formatConflictOwner(const QJsonObject& entry, const QString& holder, QString* ownActionOut = nullptr) {
 const auto conflict = entry["conflict"].toObject();
 if (conflict.isEmpty()) return {};
 if (const auto act = conflict["action"].toString(); !act.isEmpty()) {
  if (ownActionOut) *ownActionOut = act;
  return Settings::actionLabel(act);
 }
 // Hyprland conflict object: {description, dispatcher, modmask, key}
 if (conflict.contains("description")) {
  const auto desc = boundedPlain(conflict["description"].toString());
  if (desc.startsWith(QLatin1String("put.gd: "))) {
   const auto label = desc.mid(8).trimmed();
   for (const auto& action : Settings::shortcutOrder()) {
    if (Settings::actionLabel(action).compare(label, Qt::CaseInsensitive) == 0) {
     if (ownActionOut) *ownActionOut = action;
     return Settings::actionLabel(action);
    }
   }
  }
  if (!desc.isEmpty()) return holder == QLatin1String("hyprland") ? QStringLiteral("Hyprland (%1)").arg(desc) : desc;
 }
 // Budgie labwc bridge conflict object: {key, owner, command}
 if (conflict.contains("owner")) {
  const auto owner = conflict["owner"].toString().trimmed();
  if (owner == QLatin1String("rc.xml")) return QStringLiteral("your labwc config");
  if (owner.startsWith(QLatin1String("customputgd"))) {
   const auto act = owner.mid(11);
   if (const auto label = Settings::actionLabel(act); !label.isEmpty()) {
    if (ownActionOut) *ownActionOut = act;
    return label;
   }
  }
  if (!owner.isEmpty()) return QStringLiteral("Budgie's %1 shortcut").arg(boundedPlain(owner, 32));
 }
 return {};
}

// Accessible Grouping card: paints as Ui::Surface("surface") with preferenceCard=true and reports QAccessible::Grouping.
class HotkeyCard final : public Ui::Surface {
public:
 explicit HotkeyCard(const QString& sectionTitle, QWidget* parent = nullptr)
  : Ui::Surface("surface", {}, parent) {
  setProperty("preferenceCard", true);
  setAccessibleName(sectionTitle);
 }
};

class HotkeyCardAccessible final : public QAccessibleWidget {
public:
 explicit HotkeyCardAccessible(QWidget* w) : QAccessibleWidget(w, QAccessible::Grouping) {}
};

QAccessibleInterface* hotkeyCardAccessibleFactory(const QString& classname, QObject* object) {
 Q_UNUSED(classname);
 if (auto* card = dynamic_cast<HotkeyCard*>(object)) return new HotkeyCardAccessible(card);
 return nullptr;
}

void ensureAccessibleFactoryInstalled() {
 static const bool installed = [] {
  QAccessible::installFactory(hotkeyCardAccessibleFactory);
  return true;
 }();
 Q_UNUSED(installed);
}

// Painted hotkey keycap button: uses Ui::paintRoundedBox exclusively and respects dark/light Theme tokens.
class KeyButton final : public QPushButton {
public:
 enum class Visual {
  Set,
  Unset,
  Preparing,
  Recording,
  Pending,
  Unconfirmed,
  Danger,
  Warning,
  PortalUnassigned,
  PortalDeclined,
  LockedSet,
  LockedUnset,
 };

 explicit KeyButton(QWidget* parent = nullptr) : QPushButton(parent) {
  setFocusPolicy(Qt::StrongFocus);
  setCursor(Qt::PointingHandCursor);
  setMinimumHeight(Ui::scaled(Ui::Metric::control));
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
 }

 void setVisual(Visual visual, bool mono) {
  if (visual_ == visual && mono_ == mono) return;
  visual_ = visual;
  mono_ = mono;
  setCursor(visual_ == Visual::LockedSet || visual_ == Visual::LockedUnset ? Qt::ArrowCursor : Qt::PointingHandCursor);
  updateGeometry();
  update();
 }

 void setWrapping(bool wrapping) {
  if (wrapping_ == wrapping) return;
  wrapping_ = wrapping;
  setSizePolicy(wrapping_ ? QSizePolicy::Expanding : QSizePolicy::Fixed, QSizePolicy::Preferred);
  updateGeometry();
  update();
 }

 bool wrapping() const { return wrapping_; }

 QFont activeFont() const {
  if (mono_) {
   auto f = Ui::monoFont(Ui::Type::technical);
   if (visual_ != Visual::Pending && visual_ != Visual::Unconfirmed) f.setWeight(QFont::Medium);
   return f;
  }
  return Ui::font(Ui::Type::body);
 }

 int idealInlineWidth(const QString& label) const {
  const QFontMetricsF fm(activeFont());
  return int(std::ceil(fm.horizontalAdvance(label))) + 2 * space(Space::m) + 2;
 }

 bool hasHeightForWidth() const override { return wrapping_; }

 int heightForWidth(int w) const override {
  const int minH = Ui::scaled(Ui::Metric::control);
  if (!wrapping_) return minH;
  const int inner = qMax(40, w - 2 * space(Space::m));
  const QFontMetrics fm(activeFont());
  const QRect bounds = fm.boundingRect(QRect(0, 0, inner, 10000), Qt::AlignLeft | Qt::TextWordWrap, text());
  return qMax(minH, bounds.height() + 2 * space(Space::s));
 }

 QSize sizeHint() const override {
  const int minH = Ui::scaled(Ui::Metric::control);
  if (wrapping_) {
   const int w = placedWidth(this, Ui::scaled(220));
   return {w, heightForWidth(w)};
  }
  return {qMax(Ui::scaled(152), idealInlineWidth(text())), minH};
 }

 QSize minimumSizeHint() const override {
  return {wrapping_ ? Ui::scaled(120) : Ui::scaled(152), Ui::scaled(Ui::Metric::control)};
 }

protected:
 void paintEvent(QPaintEvent*) override {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  const auto& c = Theme::current();
  const bool light = Theme::scheme() == Theme::Scheme::Light;
  const QColor filled = light ? c.surface : c.surfaceRaised;
  const QColor hoverFill = light ? c.selected : Ui::mix(c.surfaceRaised, c.selected, 0.65);
  const QColor unsetHover = light ? Ui::mix(Theme::preferenceCard(), c.surface, 0.7) : Ui::mix(c.surface, c.surfaceRaised, 0.55);

  QStyleOptionButton opt;
  initStyleOption(&opt);
  const bool enabled = isEnabled();
  const bool hover = enabled && (opt.state & QStyle::State_MouseOver);
  const bool down = enabled && (opt.state & QStyle::State_Sunken);
  const bool kbdFocus = hasFocus() && Ui::keyboardFocus(this);

  QColor fill;
  QColor stroke = c.controlOutline;
  QColor ink = c.text;
  qreal strokeWidth = 1.0;

  switch (visual_) {
  case Visual::Set:
   fill = down ? c.selected : hover ? hoverFill : filled;
   stroke = kbdFocus ? c.accent : c.controlOutline;
   strokeWidth = kbdFocus ? 2.0 : 1.0;
   ink = c.text;
   break;
  case Visual::Unset:
   fill = down ? c.selected : (hover || hasFocus()) ? unsetHover : QColor();
   stroke = kbdFocus ? c.accent : c.controlOutline;
   strokeWidth = kbdFocus ? 2.0 : 1.0;
   ink = c.textMuted;
   break;
  case Visual::Preparing:
  case Visual::Recording:
   fill = filled;
   stroke = c.accent;
   strokeWidth = 2.0;
   ink = mono_ ? c.text : c.textSecondary;
   break;
  case Visual::Pending:
   fill = down ? c.selected : hover ? unsetHover : QColor();
   stroke = kbdFocus ? c.accent : c.borderStrong;
   strokeWidth = kbdFocus ? 2.0 : 1.0;
   ink = c.textSecondary;
   break;
  case Visual::Unconfirmed:
   fill = down ? c.selected : hover ? hoverFill : filled;
   stroke = kbdFocus ? c.accent : c.danger;
   strokeWidth = kbdFocus ? 2.0 : 1.5;
   ink = c.textSecondary;
   break;
  case Visual::Danger:
   fill = down ? c.selected : hover ? hoverFill : filled;
   stroke = kbdFocus ? c.accent : c.danger;
   strokeWidth = kbdFocus ? 2.0 : 1.5;
   ink = c.text;
   break;
  case Visual::Warning:
   fill = down ? c.selected : hover ? hoverFill : filled;
   stroke = kbdFocus ? c.accent : c.warning;
   strokeWidth = kbdFocus ? 2.0 : 1.5;
   ink = c.text;
   break;
  case Visual::PortalUnassigned:
   fill = down ? c.selected : (hover || hasFocus()) ? unsetHover : QColor();
   stroke = kbdFocus ? c.accent : c.warning;
   strokeWidth = kbdFocus ? 2.0 : 1.5;
   ink = c.textMuted;
   break;
  case Visual::PortalDeclined:
   fill = down ? c.selected : (hover || hasFocus()) ? unsetHover : QColor();
   stroke = kbdFocus ? c.accent : c.controlOutline;
   strokeWidth = kbdFocus ? 2.0 : 1.0;
   ink = c.textMuted;
   break;
  case Visual::LockedSet:
   fill = filled;
   stroke = c.borderStrong;
   strokeWidth = 1.0;
   ink = c.textMuted;
   break;
  case Visual::LockedUnset:
   fill = QColor();
   stroke = c.borderStrong;
   strokeWidth = 1.0;
   ink = c.textMuted;
   break;
  }

  const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  Ui::paintRoundedBox(&p, box, fill, stroke, Ui::Metric::radius, strokeWidth);

  const QFont f = activeFont();
  const QRectF inner = QRectF(rect()).adjusted(space(Space::m), space(Space::xs), -space(Space::m), -space(Space::xs));
  if (wrapping_) {
   p.save();
   p.setFont(f);
   p.setPen(ink);
   p.drawText(inner, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, text());
   p.restore();
  } else {
   Ui::paintText(p, inner, text(), ink, f, Qt::AlignCenter, Qt::ElideRight);
  }
 }

private:
 Visual visual_ = Visual::Unset;
 bool mono_ = false;
 bool wrapping_ = false;
};

// Row wrapper that propagates height-for-width inside QFormLayout (matches SettingsWindow's FormRow).
class HotkeyRow final : public QWidget {
public:
 explicit HotkeyRow(QWidget* parent = nullptr) : QWidget(parent) {}

 // Called when a layout gives the row a new width, before its height is measured for it, so the
 // row chooses side by side or stacked for the width it is about to paint at.
 std::function<void()> widthChanged;

 bool hasHeightForWidth() const override { return layout() != nullptr; }

 int heightForWidth(int w) const override {
  const int floor = Ui::scaled(Ui::Metric::control) + 2 * space(Space::s);
  if (!layout()) return floor;
  return std::max({floor, layout()->totalMinimumSize().height(), layout()->totalHeightForWidth(w)});
 }

protected:
 bool event(QEvent* e) override {
  const bool handled = QWidget::event(e);
  if (e->type() == QEvent::Resize && widthChanged && static_cast<QResizeEvent*>(e)->oldSize().width() != width()) widthChanged();
  if (layout() && (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show)) {
   const int h = heightForWidth(placedWidth(this, sizeHint().width()));
   if (minimumHeight() != h) setMinimumHeight(h);
  }
  return handled;
 }
};

// Binding note with optional alert glyph and responsive inline/wrapped action button.
class BindingNoteWidget final : public QWidget {
public:
 explicit BindingNoteWidget(QWidget* parent = nullptr) : QWidget(parent) {
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  grid_ = new QGridLayout(this);
  grid_->setContentsMargins(0, 0, 0, 0);
  grid_->setHorizontalSpacing(space(Space::xs));
  grid_->setVerticalSpacing(space(Space::xs));

  glyph_ = new QLabel(this);
  glyph_->setFixedSize(Ui::scaled(14), Ui::scaled(14));
  glyph_->hide();

  text_ = new QLabel(this);
  text_->setWordWrap(true);
  text_->setTextFormat(Qt::PlainText);
  text_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  text_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  text_->setFont(Ui::font(Ui::Type::technical));

  restore_ = new QPushButton(this);
  Ui::role(restore_, "textAction");
  restore_->setProperty("uiFlush", true);
  restore_->setProperty("uiDensity", "compact");
  restore_->setFocusPolicy(Qt::StrongFocus);
  restore_->hide();

  grid_->addWidget(glyph_, 0, 0, Qt::AlignLeft | Qt::AlignTop);
  grid_->addWidget(text_, 0, 1, 1, 3);
  grid_->setColumnStretch(0, 0);
  grid_->setColumnStretch(1, 1);
  grid_->setColumnStretch(2, 0);
  grid_->setColumnStretch(3, 0);
 }

 QPushButton* restoreButton() const { return restore_; }
 QLabel* textLabel() const { return text_; }
 QLabel* glyphLabel() const { return glyph_; }
 QString tone() const { return tone_; }

 void setContent(const QString& text, const QString& tone, const QString& restoreLabel) {
  tone_ = tone;
  text_->setText(text);
  const bool hasRestore = !restoreLabel.isEmpty();
  restore_->setText(restoreLabel);
  restore_->setVisible(hasRestore);
  const bool showGlyph = (tone == QLatin1String("danger") || tone == QLatin1String("warning")) && !text.isEmpty();
  glyph_->setVisible(showGlyph);
  applyColors();
  placeRestore(placedWidth(this, 0));
  setVisible(!text.isEmpty());
  syncMinimumHeight();
  updateGeometry();
 }

 void applyColors() {
  const auto& c = Theme::current();
  const QColor ink = tone_ == QLatin1String("danger") ? c.danger
                   : tone_ == QLatin1String("warning") ? c.warning
                   : tone_ == QLatin1String("muted") ? c.textMuted
                   : c.textSecondary;
  text_->setFont(Ui::font(Ui::Type::technical));
  QPalette pal = text_->palette();
  pal.setColor(QPalette::WindowText, ink);
  text_->setPalette(pal);
  const int glyphPx = Ui::scaled(14);
  glyph_->setFixedSize(glyphPx, glyphPx);
  const int lineH = QFontMetrics(text_->font()).height();
  glyph_->setContentsMargins(0, qMax(0, (lineH - glyphPx) / 2), 0, 0);
  glyph_->setFixedHeight(qMax(glyphPx, lineH));
  if (tone_ == QLatin1String("danger") || tone_ == QLatin1String("warning"))
   glyph_->setPixmap(Ui::icon("alert", ink).pixmap(QSize(glyphPx, glyphPx), devicePixelRatioF()));
 }

 bool hasHeightForWidth() const override { return true; }

 int heightForWidth(int w) const override {
  if (text_->text().isEmpty()) return 0;
  const int available = qMax(80, w);
  const int glyphW = glyph_->isHidden() ? 0 : glyph_->width() + space(Space::xs);
  const int textLineW = int(std::ceil(QFontMetricsF(text_->font()).horizontalAdvance(text_->text()))) + 4;
  const int textLineH = QFontMetrics(text_->font()).height();
  const bool hasRestore = !restore_->isHidden();
  const int restoreW = hasRestore ? restore_->sizeHint().width() + space(Space::s) : 0;
  const int restoreH = hasRestore ? restore_->sizeHint().height() : 0;
  if (hasRestore && glyphW + textLineW + restoreW <= available) {
   return std::max({textLineH, restoreH, glyph_->isHidden() ? 0 : glyph_->height()});
  }
  const int inner = qMax(60, available - glyphW);
  const QRect bounds = QFontMetrics(text_->font()).boundingRect(QRect(0, 0, inner, 10000), Qt::AlignLeft | Qt::TextWordWrap, text_->text());
  const int firstH = std::max(bounds.height(), glyph_->isHidden() ? 0 : glyph_->height());
  return hasRestore ? firstH + space(Space::xs) + restoreH : firstH;
 }

 QSize sizeHint() const override {
  const int w = placedWidth(this, 400);
  return {w, heightForWidth(w)};
 }

 QSize minimumSizeHint() const override {
  const int lineH = QFontMetrics(text_->font()).height();
  return {Ui::scaled(80), qMax(lineH, glyph_->isHidden() ? 0 : glyph_->height())};
 }

protected:
 void resizeEvent(QResizeEvent* e) override {
  QWidget::resizeEvent(e);
  placeRestore(width());
  syncMinimumHeight();
 }

 bool event(QEvent* e) override {
  const bool handled = QWidget::event(e);
  if (e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show) {
   placeRestore(placedWidth(this, 0));
   syncMinimumHeight();
  }
  return handled;
 }

private:
 enum class LayoutMode { TextOnly, InlineAction, StackedAction };

 void syncMinimumHeight() {
  if (isHidden() || text_->text().isEmpty()) {
   if (minimumHeight() != 0) setMinimumHeight(0);
   return;
  }
  const int w = placedWidth(this, 400);
  const int h = heightForWidth(w);
  if (minimumHeight() != h) setMinimumHeight(h);
 }

 void placeRestore(int w) {
  const bool hasRestore = !restore_->isHidden();
  LayoutMode next = LayoutMode::TextOnly;
  if (hasRestore) {
   const int available = w > 0 ? w : 400;
   const int glyphW = glyph_->isHidden() ? 0 : glyph_->width() + space(Space::xs);
   const int textW = int(std::ceil(QFontMetricsF(text_->font()).horizontalAdvance(text_->text()))) + 4;
   const int restoreW = restore_->sizeHint().width() + space(Space::s);
   next = (glyphW + textW + restoreW <= available) ? LayoutMode::InlineAction : LayoutMode::StackedAction;
  }
  if (next == mode_) return;
  mode_ = next;
  grid_->removeWidget(text_);
  grid_->removeWidget(restore_);
  if (mode_ == LayoutMode::TextOnly) {
   text_->setWordWrap(true);
   text_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
   grid_->addWidget(text_, 0, 1, 1, 3);
   grid_->setColumnStretch(1, 1);
   grid_->setColumnStretch(2, 0);
   grid_->setColumnStretch(3, 0);
   grid_->setHorizontalSpacing(space(Space::xs));
  } else if (mode_ == LayoutMode::InlineAction) {
   text_->setWordWrap(false);
   text_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
   grid_->addWidget(text_, 0, 1, Qt::AlignLeft | Qt::AlignVCenter);
   grid_->addWidget(restore_, 0, 2, Qt::AlignLeft | Qt::AlignVCenter);
   grid_->setColumnStretch(1, 0);
   grid_->setColumnStretch(2, 0);
   grid_->setColumnStretch(3, 1);
   grid_->setHorizontalSpacing(space(Space::s));
  } else {
   text_->setWordWrap(true);
   text_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
   grid_->addWidget(text_, 0, 1, 1, 3);
   grid_->addWidget(restore_, 1, 1, 1, 3, Qt::AlignLeft | Qt::AlignTop);
   grid_->setColumnStretch(1, 1);
   grid_->setColumnStretch(2, 0);
   grid_->setColumnStretch(3, 0);
   grid_->setHorizontalSpacing(space(Space::xs));
  }
  updateGeometry();
 }

 QGridLayout* grid_ = nullptr;
 QLabel* glyph_ = nullptr;
 QLabel* text_ = nullptr;
 QPushButton* restore_ = nullptr;
 QString tone_;
 LayoutMode mode_ = LayoutMode::TextOnly;
};
} // namespace

struct ShortcutEditor::Row {
 QString action;
 QString label;
 QString group;
 QWidget* wrapper = nullptr;
 QBoxLayout* line = nullptr;
 QLabel* caption = nullptr;
 QWidget* controlGroup = nullptr;
 KeyButton* keyButton = nullptr;
 QWidget* clearSlot = nullptr;
 QPushButton* clearButton = nullptr;
 BindingNoteWidget* bindingNote = nullptr;
 QLabel* commandNote = nullptr;
 QLineEdit* bridge = nullptr;
 quint64 editGeneration = 0;
 bool longTrigger = false;
};

ShortcutEditor::ShortcutEditor(QWidget* parent) : QWidget(parent) {
 ensureAccessibleFactoryInstalled();
 Ui::apply(*qApp);

 auto* layout = new QVBoxLayout(this);
 layout->setContentsMargins(0, 0, 0, 0);
 layout->setSpacing(space(Space::m));

 // Whole-page unavailable banner (replaces holder line and status slot when shortcuts cannot register).
 unavailableBanner_ = new Ui::Banner(Ui::Banner::Tone::Warning, {}, this);
 unavailableBanner_->setObjectName("shortcutUnavailableBanner");
 unavailableBanner_->actionButton()->setObjectName("refreshShortcutBanner");
 connect(unavailableBanner_->actionButton(), &QPushButton::clicked, this, [this] { triggerCheck(); });
 unavailableBanner_->hide();
 layout->addWidget(unavailableBanner_);

 // Top chrome: holder line + conditional status slot.
 holder_ = new QLabel(this);
 holder_->setObjectName("shortcutHolder");
 holder_->setWordWrap(true);
 holder_->setTextFormat(Qt::PlainText);
 Ui::role(holder_, "secondary");
 layout->addWidget(holder_);

 auto* statusNote = new BindingNoteWidget(this);
 statusSlot_ = statusNote;
 statusSlot_->setObjectName("shortcutStatusSlot");
 statusGlyph_ = statusNote->glyphLabel();
 statusText_ = statusNote->textLabel();
 statusText_->setObjectName("shortcutStatus");
 statusAction_ = statusNote->restoreButton();
 statusAction_->setText("Check again");
 statusAction_->setObjectName("refreshShortcutSupport");
 connect(statusAction_, &QPushButton::clicked, this, [this] {
  if (checking_) return;
  triggerCheck();
 });
 statusSlot_->hide();
 layout->addWidget(statusSlot_);

 // Dedicated always-visible 1x1 live announcer so healthy-edit alerts reach Orca even when statusSlot_ is hidden.
 announcer_ = new QLabel(this);
 announcer_->setObjectName("shortcutLiveAnnouncer");
 announcer_->setFixedSize(1, 1);
 announcer_->move(0, 0);
 announcer_->setAttribute(Qt::WA_TransparentForMouseEvents);
 announcer_->setFocusPolicy(Qt::NoFocus);

 // Four named sections in Ui::CardColumns (Option A): Screen capture (left), Copy to clipboard + Upload + Albums (right).
 groups_ = new QWidget(this);
 groups_->setObjectName("shortcutGroups");
 auto* flow = new Ui::CardColumns(groups_);
 flow->setRule(Ui::keyRows);
 flow->setSpacing(space(Space::xl));
 layout->addWidget(groups_);

 int cardIndex = 0;
 for (const auto& group : Settings::hotkeyGroups()) {
  auto* section = new QWidget(groups_);
  section->setProperty("preferenceSection", true);
  section->setObjectName(QStringLiteral("shortcutSection%1").arg(cardIndex));
  auto* sectionBox = new QVBoxLayout(section);
  sectionBox->setContentsMargins(0, 0, 0, 0);
  sectionBox->setSpacing(space(Space::s));

  auto* heading = Ui::label(group.title, "sectionTitle", section);
  heading->setObjectName(QStringLiteral("shortcutSectionTitle%1").arg(cardIndex));
  sectionBox->addWidget(heading);

  auto* card = new HotkeyCard(group.title, section);
  card->setObjectName(cardIndex == 0 ? QStringLiteral("shortcutPreferenceCard") : QStringLiteral("shortcutPreferenceCard%1").arg(cardIndex + 1));
  auto* cardBox = new QVBoxLayout(card);
  cardBox->setContentsMargins(0, 0, 0, 0);
  cardBox->setSpacing(0);
  auto* form = new QFormLayout;
  Ui::styleForm(form);
  form->setHorizontalSpacing(0);
  form->setVerticalSpacing(0);
  cardBox->addLayout(form);
  sectionBox->addWidget(card);
  flow->addWidget(section);
  ++cardIndex;

  for (const auto& action : group.actions) {
   const QString labelText = Settings::actionLabel(action);
   auto* r = new Row;
   r->action = action;
   r->label = labelText;
   r->group = group.title;

   auto* rowWidget = new HotkeyRow(card);
   // Rows keep their layout while a chord is being entered (§11); finishRecording's refresh applies it.
   rowWidget->widthChanged = [this, action] {
    if (auto* row = rows_.value(action); row && recordingAction_.isEmpty()) applyStacking(row);
   };
   r->wrapper = rowWidget;
   r->wrapper->setProperty("preferenceRow", true);
   r->wrapper->setObjectName("shortcutRow" + title(action));
   auto* rowBox = new QVBoxLayout(r->wrapper);
   rowBox->setContentsMargins(space(Space::l), space(Space::s), space(Space::l), space(Space::s));
   rowBox->setSpacing(space(Space::xs));

   r->line = new QBoxLayout(QBoxLayout::LeftToRight);
   r->line->setContentsMargins(0, 0, 0, 0);
   r->line->setSpacing(space(Space::m));
   rowBox->addLayout(r->line);

   r->caption = Ui::label(labelText, "body", r->wrapper);
   r->caption->setObjectName("shortcutCaption" + title(action));
   r->caption->setWordWrap(true);
   r->caption->setTextFormat(Qt::PlainText);
   r->caption->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
   r->caption->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
   r->wrapper->setProperty("preferenceLabel", QVariant::fromValue(static_cast<QObject*>(r->caption)));

   r->controlGroup = new QWidget(r->wrapper);
   auto* ctrlLayout = new QHBoxLayout(r->controlGroup);
   ctrlLayout->setContentsMargins(0, 0, 0, 0);
   ctrlLayout->setSpacing(space(Space::xs));

   r->keyButton = new KeyButton(r->controlGroup);
   r->keyButton->setObjectName("record" + title(action) + "Shortcut");
   r->keyButton->installEventFilter(this);

   r->clearSlot = new QWidget(r->controlGroup);
   r->clearSlot->setFixedWidth(Ui::scaled(32));
   auto* clearSlotLayout = new QHBoxLayout(r->clearSlot);
   clearSlotLayout->setContentsMargins(0, 0, 0, 0);
   clearSlotLayout->setSpacing(0);
   r->clearButton = new QPushButton(Ui::chromeIcon("close"), {}, r->clearSlot);
   r->clearButton->setIconSize(QSize(Ui::scaled(12), Ui::scaled(12)));
   r->clearButton->setObjectName("clear" + title(action) + "Shortcut");
   r->clearButton->setAccessibleName("Clear " + labelText + " hotkey");
   r->clearButton->setToolTip("Clear hotkey");
   r->clearButton->setFocusPolicy(Qt::NoFocus);
   Ui::role(r->clearButton, "quiet");
   r->clearButton->setFixedSize(Ui::scaled(28), Ui::scaled(28));
   r->clearButton->hide();
   clearSlotLayout->addWidget(r->clearButton, 0, Qt::AlignCenter);

   ctrlLayout->addWidget(r->keyButton, 0, Qt::AlignVCenter);
   ctrlLayout->addWidget(r->clearSlot, 0, Qt::AlignVCenter);

   r->line->addWidget(r->caption, 1);
   r->line->addWidget(r->controlGroup, 0, Qt::AlignVCenter);

   r->bindingNote = new BindingNoteWidget(r->wrapper);
   r->bindingNote->setObjectName("shortcut" + title(action) + "Status");
   r->bindingNote->restoreButton()->setObjectName("restore" + title(action) + "Shortcut");
   r->bindingNote->hide();
   rowBox->addWidget(r->bindingNote);

   r->commandNote = new QLabel(r->wrapper);
   r->commandNote->setObjectName("shortcut" + title(action) + "CommandNote");
   r->commandNote->setWordWrap(true);
   r->commandNote->setTextFormat(Qt::PlainText);
   r->commandNote->setFont(Ui::font(Ui::Type::technical));
   r->commandNote->hide();
   rowBox->addWidget(r->commandNote);

   // Internal hidden autosave bridge for SettingsWindow's bind(edit, "/actions/<action>/shortcut").
   r->bridge = new QLineEdit(r->wrapper);
   r->bridge->setObjectName("shortcut" + title(action));
   r->bridge->setFocusPolicy(Qt::NoFocus);
   r->bridge->setReadOnly(true);
   r->bridge->hide();
   editors_.insert(action, r->bridge);

   connect(r->keyButton, &QPushButton::clicked, this, [this, action] {
    if (wholePageUnavailable()) return;
    const auto p = computeRow(action);
    if (p.state == QLatin1String("unassigned") && holderKey() == QLatin1String("portal")) {
     triggerCheck();
     return;
    }
    if (recordingAction_ == action) cancelRecording();
    else startRecording(action);
   });
   connect(r->clearButton, &QPushButton::clicked, this, [this, action] {
    if (wholePageUnavailable()) return;
    if (!recordingAction_.isEmpty()) cancelRecording();
    clearRow(action, true);
   });
   connect(r->bindingNote->restoreButton(), &QPushButton::clicked, this, [this, action] {
    if (wholePageUnavailable()) return;
    triggerRestore(action);
   });
   connect(r->bridge, &QLineEdit::textChanged, this, [this] {
    if (recordingAction_.isEmpty()) refreshAll();
   });

   form->addRow(r->wrapper);
   rows_.insert(action, r);
  }
 }

 prepareTimer_.setSingleShot(true);
 prepareTimer_.setInterval(150);
 connect(&prepareTimer_, &QTimer::timeout, this, [this] {
  if (!recordingAction_.isEmpty() && !recordingReady_) {
   recordingPreparingShown_ = true;
   refreshAll();
  }
 });

 pendingTick_.setInterval(500);
 connect(&pendingTick_, &QTimer::timeout, this, [this] { refreshAll(); });

 connect(&Theme::Notifier::instance(), &Theme::Notifier::changed, this, [this] { updateThemeColors(); });

 qApp->installEventFilter(this);
 refreshAll();
}

ShortcutEditor::~ShortcutEditor() {
 settlePendingResumes({"ui_view_closed", "Settings closed while updating the hotkey.", {}});
 cancelRecording();
 settlePendingResumes({"ui_view_closed", "Settings closed while updating the hotkey.", {}});
 qDeleteAll(rows_);
 rows_.clear();
}

void ShortcutEditor::setActions(const QJsonObject& actions) {
 cancelRecording();
 for (auto it = editors_.begin(); it != editors_.end(); ++it) {
  const auto next = actions[it.key()].toObject()["shortcut"].toString();
  if (it.value()->text() != next) {
   if (auto* r = rows_.value(it.key())) ++r->editGeneration;
   const QSignalBlocker quiet(it.value());
   it.value()->setText(next);
  }
 }
 refreshAll();
}

QJsonObject ShortcutEditor::actions(const QJsonObject& base) const {
 auto out = base;
 for (auto it = editors_.begin(); it != editors_.end(); ++it) {
  auto action = out[it.key()].toObject();
  action["shortcut"] = it.value()->text();
  out[it.key()] = action;
 }
 return out;
}

void ShortcutEditor::setCommandReadiness(const QJsonObject& capabilities) {
 if (capabilities_ == capabilities) return;
 capabilities_ = capabilities;
 refreshAll();
}

void ShortcutEditor::setStatus(const QJsonObject& status) {
 status_ = status;
 checkError_.clear();
 const auto bindings = status_["bindings"].toObject();
 bool anyPending = false;
 for (const auto& action : Settings::shortcutOrder()) {
  const auto entry = bindings[action].toObject();
  const auto st = entry["state"].toString();
  const auto draft = editors_.value(action) ? editors_.value(action)->text() : QString{};
  const bool staleForPendingEdit = userEditPending_.contains(action) && !matchesRequested(entry, draft);
  const bool isPending = st == QLatin1String("pending") || staleForPendingEdit ||
                         (!draft.isEmpty() && entry.isEmpty() && status_.value("available").toBool(false));
  if (isPending) {
   anyPending = true;
   if (!pendingSince_.contains(action)) {
    QElapsedTimer t;
    t.start();
    pendingSince_.insert(action, t);
   }
  } else {
   pendingSince_.remove(action);
   userEditPending_.remove(action);
  }
 }
 if (anyPending && !pendingTick_.isActive()) pendingTick_.start();
 else if (!anyPending && pendingTick_.isActive()) pendingTick_.stop();

 // Deliver confirmed outcome announcement once when the desktop confirms the user's edit (Sol A4: match requested).
 if (!pendingAnnouncement_.action.isEmpty()) {
  const auto action = pendingAnnouncement_.action;
  const auto entry = bindings[action].toObject();
  const auto st = entry["state"].toString();
  const auto err = entry["error"].isObject() ? entry["error"].toObject()["code"].toString() : entry["error"].toString();
  const auto label = Settings::actionLabel(action);
  if (pendingAnnouncement_.clear) {
   if (matchesRequested(entry, {}) && (st == QLatin1String("unbound") || err == QLatin1String("disabled") || (!entry["bound"].toBool() && st != QLatin1String("pending") && st != QLatin1String("change_failed")))) {
    pendingAnnouncement_ = {};
    announce(QStringLiteral("%1 hotkey cleared").arg(label));
   }
  } else {
   if (matchesRequested(entry, pendingAnnouncement_.key) && entry["bound"].toBool() &&
       st != QLatin1String("pending") && st != QLatin1String("change_failed") && err.isEmpty()) {
    const auto shown = commandtext::boundHotkeys(entry).value(0, pendingAnnouncement_.key);
    const auto display = commandtext::hotkeyText(shown.isEmpty() ? pendingAnnouncement_.key : shown);
    pendingAnnouncement_ = {};
    announce(QStringLiteral("%1 hotkey set to %2").arg(label, display));
   }
  }
 }

 refreshAll();
}

QString ShortcutEditor::holderKey() const {
 const auto holder = status_["holder"].toString();
 if (!holder.isEmpty()) return holder;
 const auto backend = status_["backend"].toString();
 if (backend == QLatin1String("hyprland-ipc")) return QStringLiteral("hyprland");
 if (backend == QLatin1String("labwc-bridge")) return QStringLiteral("budgie");
 if (backend == QLatin1String("portal-global-shortcuts")) return QStringLiteral("portal");
 if (status_.contains("available") && !status_["available"].toBool()) return QStringLiteral("none");
 return {};
}

bool ShortcutEditor::wholePageUnavailable() const {
 return status_.contains("available") && !status_["available"].toBool();
}

QString ShortcutEditor::holderProse() const {
 const auto h = holderKey();
 if (h == QLatin1String("kde")) return QStringLiteral("KDE holds these keys. You can also change them in System Settings \u2192 Keyboard \u2192 Shortcuts.");
 if (h == QLatin1String("gnome")) return QStringLiteral("The put.gd GNOME extension holds these keys while put.gd runs.");
 if (h == QLatin1String("x11")) return QStringLiteral("put.gd holds these keys while it runs.");
 if (h == QLatin1String("hyprland")) return QStringLiteral("Hyprland holds these keys while put.gd runs. They aren't written to your config.");
 if (h == QLatin1String("budgie")) return QStringLiteral("Budgie holds these keys. You can also change them in Budgie Control Center.");
 if (h == QLatin1String("portal")) return QStringLiteral("Your desktop manages these keys. Changing or clearing one may ask you to confirm the others again.");
 return QStringLiteral("Waiting for the desktop to report these keys.");
}

QString ShortcutEditor::findDuplicateAction(const QString& excludingAction, const QString& portable) const {
 if (portable.isEmpty()) return {};
 const auto target = QKeySequence::fromString(portable, QKeySequence::PortableText);
 if (target.isEmpty()) return {};
 const auto bindings = status_["bindings"].toObject();
 for (const auto& action : Settings::shortcutOrder()) {
  if (action == excludingAction) continue;
  const auto entry = bindings[action].toObject();
  if (entry["state"].toString() == QLatin1String("changed")) {
   for (const auto& k : actualList(entry["actual"])) {
    if (QKeySequence::fromString(k, QKeySequence::PortableText) == target) return action;
   }
   continue;
  }
  if (entry["state"].toString() == QLatin1String("removed")) continue;
  const auto saved = editors_.value(action) ? editors_.value(action)->text() : QString{};
  if (!saved.isEmpty() && QKeySequence::fromString(saved, QKeySequence::PortableText) == target) return action;
 }
 return {};
}

ShortcutEditor::RowPresentation ShortcutEditor::computeRow(const QString& action) const {
 RowPresentation p;
 const QString draft = editors_.value(action) ? editors_.value(action)->text() : QString{};
 p.key = draft;
 const bool locked = wholePageUnavailable();
 const QString holder = holderKey();
 const bool portal = holder == QLatin1String("portal");
 const auto bindings = status_["bindings"].toObject();
 const auto entry = bindings[action].toObject();
 const QString backendState = entry["state"].toString();
 const QString errorCode = entry["error"].isObject() ? entry["error"].toObject()["code"].toString() : entry["error"].toString();
 const QStringList actuals = actualList(entry["actual"]);
 p.actual = actuals;
 p.previous = entry["previous"].toString();

 const auto displayChord = [](const QString& portable) { return commandtext::hotkeyText(portable); };
 const auto boundKeys = commandtext::boundHotkeys(entry);
 const QString firstBound = boundKeys.value(0);

 // Command readiness (§6), shown when the row has a key set or is actively recording (override #3), and on a
 // row whose command can't work at all also while it has none (council 2026-12-08).
 QString cmdNote, cmdReason;
 if (action == Settings::regionEncryptedActionName()) {
  const auto reg = capabilities_["encryptedRegion"].toObject();
  const auto reason = reg["reason"].toString();
  if (!reason.isEmpty()) {
   cmdNote = reason;
   cmdReason = reg["reasonCode"].toString();
  }
 } else if (action == Settings::uploadEncryptedActionName()) {
  const auto uf = capabilities_["uploadFiles"].toObject();
  const auto enc = uf["encryptedEntry"].toObject();
  if (!uf["unavailableReason"].toString().isEmpty()) {
   cmdNote = uf["unavailableReason"].toString();
   cmdReason = uf["unavailableCode"].toString(QStringLiteral("no_destination"));
  } else if (uf["noDestination"].toBool() || enc["reason"].toString() == QLatin1String("no_destination")) {
   cmdNote = QStringLiteral("Needs an upload destination. Add one in Destinations.");
   cmdReason = QStringLiteral("no_destination");
  } else if (!uf["encryptedUnavailableReason"].toString().isEmpty()) {
   cmdNote = uf["encryptedUnavailableReason"].toString();
   cmdReason = uf["encryptedReasonCode"].toString(QStringLiteral("encrypt_unavailable"));
  } else if (!enc["message"].toString().isEmpty()) {
   cmdNote = enc["message"].toString();
   cmdReason = enc["reason"].toString(QStringLiteral("encrypt_unavailable"));
  } else if (uf["encryptedCheckRequired"].toBool()) {
   cmdNote = QStringLiteral("Finish the Encrypted links check in Destinations first.");
   cmdReason = QStringLiteral("encrypt_check_required");
  }
 } else if (action == Settings::albumActionName() || action == Settings::albumImagesActionName()) {
  // No destination can show an album (Catbox, Litterbox, Proton Drive…): the key would open nothing useful.
  const auto album = capabilities_["album"].toObject();
  if (album.contains("available") && !album["available"].toBool()) {
   cmdNote = album["reason"].toString();
   cmdReason = album["reasonCode"].toString(QStringLiteral("page_unavailable"));
  }
 } else if (action == Settings::uploadFilesActionName()) {
  const auto uf = capabilities_["uploadFiles"].toObject();
  if (!uf["unavailableReason"].toString().isEmpty()) {
   cmdNote = uf["unavailableReason"].toString();
   cmdReason = uf["unavailableCode"].toString(QStringLiteral("no_destination"));
  } else if (uf["noDestination"].toBool()) {
   cmdNote = QStringLiteral("Needs an upload destination. Add one in Destinations.");
   cmdReason = QStringLiteral("no_destination");
  }
 }
 // Every other routed command: what its destination can't take ("Other uploads go to", OperationService routes).
 const auto route = capabilities_["routes"].toObject().value(action).toObject();
 if (cmdNote.isEmpty() && !route.value("reason").toString().isEmpty()) {
  cmdNote = route.value("reason").toString();
  cmdReason = route.value("reasonCode").toString();
 }
 const bool cmdUnavailable = !cmdNote.isEmpty() && route.contains("available") && !route.value("available").toBool();

 if (locked) {
  p.editable = false;
  p.canClear = false;
  p.state = draft.isEmpty() ? QStringLiteral("unset") : QStringLiteral("set");
  p.shownKey = draft.isEmpty() ? QStringLiteral("Not set") : displayChord(draft);
  if ((!draft.isEmpty() || cmdUnavailable) && !cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Active recording on this row.
 if (recordingAction_ == action) {
  p.editable = true;
  p.canClear = false;
  if (!recordingReady_) {
   p.state = QStringLiteral("preparing");
   if (recordingPreparingShown_) {
    p.shownKey = QStringLiteral("Preparing\u2026");
    p.bindingNote = QStringLiteral("Pausing hotkeys\u2026 Esc cancels.");
    p.bindingTone = QStringLiteral("muted");
   } else {
    p.shownKey = draft.isEmpty() ? QStringLiteral("Not set") : displayChord(draft);
   }
  } else {
   p.state = QStringLiteral("recording");
   p.shownKey = chord_.isEmpty() ? QStringLiteral("Press keys\u2026") : displayChord(chord_.toString(QKeySequence::PortableText));
   if (!recordingRefusal_.isEmpty()) {
    p.bindingNote = recordingRefusal_;
    p.bindingTone = QStringLiteral("danger");
   } else {
    p.bindingNote = QStringLiteral("Press keys, then release. Esc cancels \u00b7 Delete clears.");
    p.bindingTone = QStringLiteral("muted");
   }
  }
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Recording failed to start on this row: show its error while keeping the old key.
 const QString prepareErr = prepareErrors_.value(action);

 // Stale report for a pending edit: never show an older changed/removed/conflict/refused/bound report as current (Sol A4).
 const bool staleReport = !entry.isEmpty() && entry.contains("requested") && !matchesRequested(entry, draft) &&
                          (userEditPending_.contains(action) || !draft.isEmpty());
 if (staleReport) {
  const qint64 elapsedMs = pendingSince_.contains(action) ? pendingSince_.value(action).elapsed() : 0;
  p.shownKey = draft.isEmpty() ? QStringLiteral("Not set") : displayChord(draft);
  p.canClear = !draft.isEmpty();
  p.portalWithdraw = !draft.isEmpty() && portal;
  if (elapsedMs >= 15000) {
   p.state = QStringLiteral("unconfirmed");
   p.reason = QStringLiteral("unconfirmed");
   p.bindingNote = QStringLiteral("Hotkey not confirmed. Select Check again.");
   p.bindingTone = QStringLiteral("danger");
   p.countsAttention = true;
   p.attentionCanFire = false;
   p.attentionDanger = true;
  } else {
   p.state = QStringLiteral("pending");
   p.activePending = true;
   if (userEditPending_.contains(action)) {
    p.bindingNote = QStringLiteral("Waiting for the desktop\u2026");
    p.bindingTone = QStringLiteral("muted");
    if (elapsedMs >= 2000) p.pendingPast2s = true;
   } else if (elapsedMs >= 2000) {
    p.bindingNote = QStringLiteral("Waiting for the desktop to confirm.");
    p.bindingTone = QStringLiteral("muted");
    p.pendingPast2s = true;
   }
  }
  if (!draft.isEmpty() && !cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Desktop-changed or desktop-removed states (KDE System Settings, Budgie Control Center, Portal ShortcutsChanged).
 if (backendState == QLatin1String("changed")) {
  p.state = QStringLiteral("changed");
  const QString settingsName = entry["settings"].toString(holder == QLatin1String("budgie") ? QStringLiteral("Budgie Control Center") : QStringLiteral("System Settings"));
  if (portal) {
   p.shownKey = actuals.value(0, displayChord(draft));
   p.bindingNote = QStringLiteral("Changed by your desktop.");
   p.bindingTone = QStringLiteral("neutral");
   p.canClear = !draft.isEmpty();
   p.portalWithdraw = p.canClear;
  } else {
   QStringList formatted;
   for (const auto& k : actuals) formatted << displayChord(k);
   p.shownKey = formatted.value(0, displayChord(draft));
   p.canClear = true;
   if (p.previous.isEmpty()) {
    p.bindingNote = QStringLiteral("Set in %1.").arg(settingsName);
    p.bindingTone = QStringLiteral("neutral");
   } else if (formatted.size() > 1) {
    p.bindingNote = QStringLiteral("Changed in %1 to %2.").arg(settingsName, formatted.join(QStringLiteral(", ")));
    p.bindingTone = QStringLiteral("neutral");
    p.canRestore = true;
    p.restoreLabel = QStringLiteral("Restore %1").arg(displayChord(p.previous));
   } else {
    p.bindingNote = QStringLiteral("Changed in %1 from %2.").arg(settingsName, displayChord(p.previous));
    p.bindingTone = QStringLiteral("neutral");
    p.canRestore = true;
    p.restoreLabel = QStringLiteral("Restore %1").arg(displayChord(p.previous));
   }
  }
  if (!prepareErr.isEmpty()) { p.bindingNote = prepareErr; p.bindingTone = QStringLiteral("danger"); }
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 if (backendState == QLatin1String("removed")) {
  p.state = QStringLiteral("removed");
  p.shownKey = QStringLiteral("Not set");
  p.canClear = false;
  const QString settingsName = entry["settings"].toString(holder == QLatin1String("budgie") ? QStringLiteral("Budgie Control Center") : QStringLiteral("System Settings"));
  const QString reason = entry["reason"].toString();
  p.reason = reason;
  if (reason == QLatin1String("command_changed")) {
   p.bindingNote = QStringLiteral("This Budgie shortcut no longer runs put.gd.");
  } else {
   p.bindingNote = QStringLiteral("Removed in %1.").arg(settingsName);
  }
  p.bindingTone = QStringLiteral("neutral");
  if (!p.previous.isEmpty()) {
   p.canRestore = true;
   p.restoreLabel = QStringLiteral("Restore %1").arg(displayChord(p.previous));
  }
  if (!prepareErr.isEmpty()) { p.bindingNote = prepareErr; p.bindingTone = QStringLiteral("danger"); }
  return p;
 }

 // Change failed (left prior key still working).
 if (backendState == QLatin1String("change_failed")) {
  p.state = QStringLiteral("change_failed");
  p.reason = QStringLiteral("change_failed");
  const QString actualText = actuals.isEmpty() ? displayChord(draft) : displayChord(actuals.first());
  p.shownKey = actualText;
  p.canClear = true;
  if (draft.isEmpty()) {
   p.bindingNote = QStringLiteral("Couldn't clear this hotkey. %1 is still assigned.").arg(actualText);
  } else {
   p.bindingNote = QStringLiteral("Couldn't change to %1. %2 is still assigned.").arg(displayChord(draft), actualText);
  }
  p.bindingTone = QStringLiteral("danger");
  if (!p.previous.isEmpty()) {
   p.canRestore = true;
   p.restoreLabel = QStringLiteral("Restore %1").arg(displayChord(p.previous));
  }
  p.countsAttention = true;
  p.attentionCanFire = true;
  p.attentionDanger = true;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Unset key (no draft configured).
 if (draft.isEmpty()) {
  p.state = QStringLiteral("unset");
  p.shownKey = QStringLiteral("Not set");
  p.canClear = false;
  if (!prepareErr.isEmpty()) { p.bindingNote = prepareErr; p.bindingTone = QStringLiteral("danger"); }
  if (cmdUnavailable) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // From here on, draft is non-empty (key is configured).
 const QString draftDisplay = displayChord(draft);
 p.shownKey = draftDisplay;
 p.canClear = true;
 p.portalWithdraw = portal;

 // Portal declined state.
 if (backendState == QLatin1String("declined") || (portal && status_["declined"].toBool())) {
  p.state = QStringLiteral("declined");
  p.reason = QStringLiteral("portal_declined");
  p.shownKey = QStringLiteral("Not assigned");
  p.bindingNote = QStringLiteral("Requested %1.").arg(draftDisplay);
  p.bindingTone = QStringLiteral("muted");
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Portal registered without a key.
 if (backendState == QLatin1String("unassigned")) {
  p.state = QStringLiteral("unassigned");
  p.reason = QStringLiteral("portal_unassigned");
  p.shownKey = QStringLiteral("Not assigned");
  p.bindingNote = QStringLiteral("Your desktop registered this without a key. Assign one in your desktop's shortcut settings, or select it to ask again.");
  p.bindingTone = QStringLiteral("warning");
  p.countsAttention = true;
  p.attentionCanFire = false;
  p.attentionDanger = false;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // GNOME extension needs update.
 if (errorCode == QLatin1String("helper_outdated")) {
  p.state = QStringLiteral("needs_update");
  p.reason = QStringLiteral("helper_outdated");
  p.bindingNote = QStringLiteral("This hotkey needs the updated put.gd GNOME extension. Log out and back in to load it.");
  p.bindingTone = QStringLiteral("warning");
  p.countsAttention = true;
  p.attentionCanFire = false;
  p.attentionDanger = false;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Pending / Unconfirmed.
 const bool entryPending = backendState == QLatin1String("pending") || (entry.isEmpty() && status_.value("available").toBool(false));
 if (entryPending) {
  const qint64 elapsedMs = pendingSince_.contains(action) ? pendingSince_.value(action).elapsed() : 0;
  if (elapsedMs >= 15000) {
   p.state = QStringLiteral("unconfirmed");
   p.reason = QStringLiteral("unconfirmed");
   p.bindingNote = QStringLiteral("Hotkey not confirmed. Select Check again.");
   p.bindingTone = QStringLiteral("danger");
   p.countsAttention = true;
   p.attentionCanFire = false;
   p.attentionDanger = true;
  } else {
   p.state = QStringLiteral("pending");
   p.activePending = true;
   if (userEditPending_.contains(action)) {
    p.bindingNote = QStringLiteral("Waiting for the desktop\u2026");
    p.bindingTone = QStringLiteral("muted");
    if (elapsedMs >= 2000) p.pendingPast2s = true;
   } else if (elapsedMs >= 2000) {
    p.bindingNote = QStringLiteral("Waiting for the desktop to confirm.");
    p.bindingTone = QStringLiteral("muted");
    p.pendingPast2s = true;
   }
  }
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Conflict.
 if (backendState == QLatin1String("shortcut_conflict") || errorCode == QLatin1String("shortcut_conflict")) {
  p.state = QStringLiteral("conflict");
  p.reason = QStringLiteral("shortcut_conflict");
  QString ownConflictAction;
  const QString owner = formatConflictOwner(entry, holder, &ownConflictAction);
  p.owner = owner;
  if (!ownConflictAction.isEmpty()) {
   p.bindingNote = QStringLiteral("%1 already uses %2. Choose another key.").arg(Settings::actionLabel(ownConflictAction), draftDisplay);
  } else if (!owner.isEmpty()) {
   p.bindingNote = QStringLiteral("Already used by %1. Choose another key.").arg(owner);
  } else {
   p.bindingNote = QStringLiteral("Already used by another shortcut. Choose another key.");
  }
  p.bindingTone = QStringLiteral("danger");
  p.countsAttention = true;
  p.attentionCanFire = false;
  p.attentionDanger = true;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Refused (unsupported / unmapped / invalid / other desktop rejection).
 if (backendState == QLatin1String("shortcut_unsupported") || errorCode == QLatin1String("shortcut_unsupported")) {
  p.state = QStringLiteral("refused");
  p.reason = QStringLiteral("shortcut_unsupported");
  p.bindingNote = QStringLiteral("Your desktop can't use %1 as a hotkey. Choose another key.").arg(draftDisplay);
  p.bindingTone = QStringLiteral("danger");
  p.countsAttention = true;
  p.attentionCanFire = false;
  p.attentionDanger = true;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }
 if (backendState == QLatin1String("shortcut_unmapped") || errorCode == QLatin1String("shortcut_unmapped")) {
  p.state = QStringLiteral("refused");
  p.reason = QStringLiteral("shortcut_unmapped");
  p.bindingNote = QStringLiteral("%1 isn't on your keyboard layout. Choose another key.").arg(draftDisplay);
  p.bindingTone = QStringLiteral("danger");
  p.countsAttention = true;
  p.attentionCanFire = false;
  p.attentionDanger = true;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }
 if (backendState == QLatin1String("shortcut_invalid") || errorCode == QLatin1String("shortcut_invalid")) {
  p.state = QStringLiteral("refused");
  p.reason = QStringLiteral("shortcut_invalid");
  p.bindingNote = QStringLiteral("Use one key with modifiers, such as Ctrl+Shift+1.");
  p.bindingTone = QStringLiteral("danger");
  p.countsAttention = true;
  p.attentionCanFire = false;
  p.attentionDanger = true;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Per-row unavailable.
 if (backendState == QLatin1String("shortcut_unavailable") || errorCode == QLatin1String("shortcut_unavailable") || errorCode == QLatin1String("helper_unavailable")) {
  p.state = QStringLiteral("unavailable");
  p.reason = errorCode.isEmpty() ? QStringLiteral("shortcut_unavailable") : errorCode;
  p.bindingNote = QStringLiteral("Couldn't register %1 right now. Select Check again.").arg(draftDisplay);
  p.bindingTone = QStringLiteral("danger");
  p.countsAttention = true;
  p.attentionCanFire = false;
  p.attentionDanger = true;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Healthy bound / managed key.
 if (entry["bound"].toBool() && errorCode.isEmpty()) {
  if (portal || entry["managed"].toBool()) {
   p.state = QStringLiteral("managed");
   p.shownKey = actuals.isEmpty() ? draftDisplay : actuals.first();
   // Healthy portal rows drop "Set by your desktop." (already covered by holder line; override #3).
  } else {
   p.state = QStringLiteral("set");
   p.shownKey = firstBound.isEmpty() ? draftDisplay : displayChord(firstBound);
  }
  if (!prepareErr.isEmpty()) { p.bindingNote = prepareErr; p.bindingTone = QStringLiteral("danger"); }
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Other backend error.
 if (!errorCode.isEmpty() && errorCode != QLatin1String("disabled")) {
  p.state = QStringLiteral("refused");
  p.reason = errorCode;
  p.bindingNote = QStringLiteral("Your desktop didn't accept %1. Choose another key.").arg(draftDisplay);
  p.bindingTone = QStringLiteral("danger");
  p.countsAttention = true;
  p.attentionCanFire = false;
  p.attentionDanger = true;
  if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
  return p;
 }

 // Default set (e.g. desktop hasn't reported yet, or another row is recording).
 p.state = QStringLiteral("set");
 if (!prepareErr.isEmpty()) { p.bindingNote = prepareErr; p.bindingTone = QStringLiteral("danger"); }
 if (!cmdNote.isEmpty()) { p.commandNote = cmdNote; p.commandReason = cmdReason; }
 return p;
}

void ShortcutEditor::refreshAll() {
 const bool unavailable = wholePageUnavailable();
 const QString h = holderKey();
 const bool portal = h == QLatin1String("portal");

 int attentionCount = 0;
 bool anyCannotFire = false;
 bool anyDanger = false;
 int pendingPast2sCount = 0;

 for (const auto& action : Settings::shortcutOrder()) {
  auto* r = rows_.value(action);
  if (!r) continue;
  const auto p = computeRow(action);

  if (p.countsAttention) {
   ++attentionCount;
   if (!p.attentionCanFire) anyCannotFire = true;
   if (p.attentionDanger) anyDanger = true;
  }
  if (p.pendingPast2s) ++pendingPast2sCount;

  // Key button visual + text.
  KeyButton::Visual visual = KeyButton::Visual::Unset;
  bool mono = false;
  if (!p.editable) {
   visual = p.state == QLatin1String("set") ? KeyButton::Visual::LockedSet : KeyButton::Visual::LockedUnset;
   mono = p.state == QLatin1String("set");
  } else if (p.state == QLatin1String("preparing")) {
   visual = recordingPreparingShown_ ? KeyButton::Visual::Preparing : (p.key.isEmpty() ? KeyButton::Visual::Unset : KeyButton::Visual::Set);
   mono = !recordingPreparingShown_ && !p.key.isEmpty();
  } else if (p.state == QLatin1String("recording")) {
   visual = KeyButton::Visual::Recording;
   mono = !chord_.isEmpty();
  } else if (p.state == QLatin1String("set") || p.state == QLatin1String("changed") || p.state == QLatin1String("managed")) {
   visual = KeyButton::Visual::Set;
   mono = true;
  } else if (p.state == QLatin1String("pending")) {
   visual = KeyButton::Visual::Pending;
   mono = true;
  } else if (p.state == QLatin1String("unconfirmed")) {
   visual = KeyButton::Visual::Unconfirmed;
   mono = true;
  } else if (p.state == QLatin1String("conflict") || p.state == QLatin1String("refused") || p.state == QLatin1String("unavailable") || p.state == QLatin1String("change_failed")) {
   visual = KeyButton::Visual::Danger;
   mono = true;
  } else if (p.state == QLatin1String("needs_update")) {
   visual = KeyButton::Visual::Warning;
   mono = true;
  } else if (p.state == QLatin1String("unassigned")) {
   visual = KeyButton::Visual::PortalUnassigned;
   mono = false;
  } else if (p.state == QLatin1String("declined")) {
   visual = KeyButton::Visual::PortalDeclined;
   mono = false;
  } else {
   visual = KeyButton::Visual::Unset;
   mono = false;
  }

  r->keyButton->setText(p.shownKey);
  r->keyButton->setVisual(visual, mono);
  Ui::setLocked(r->keyButton, !p.editable);
  r->keyButton->setEnabled(p.editable);

  // Tooltips (override #2: keyboard hint lives in button tooltips & AT-SPI descriptions).
  if (!p.editable) {
   r->keyButton->setToolTip({});
  } else if (p.state == QLatin1String("recording") || p.state == QLatin1String("preparing")) {
   r->keyButton->setToolTip(QStringLiteral("Esc cancels"));
  } else if (portal) {
   r->keyButton->setToolTip(p.canClear ? QStringLiteral("Select to ask desktop \u00b7 Delete withdraws") : QStringLiteral("Select to set a hotkey"));
  } else {
   r->keyButton->setToolTip(p.canClear ? QStringLiteral("Select to change \u00b7 Delete clears") : QStringLiteral("Select to set a hotkey"));
  }

  // Clear / withdraw button (reserved slot keeps right edge aligned).
  r->clearButton->setVisible(p.canClear && p.editable);
  r->clearButton->setEnabled(p.canClear && p.editable);
  if (p.portalWithdraw) {
   r->clearButton->setAccessibleName(QStringLiteral("Withdraw %1 hotkey request").arg(r->label));
   r->clearButton->setToolTip(QStringLiteral("Withdraw hotkey request"));
  } else {
   r->clearButton->setAccessibleName(QStringLiteral("Clear %1 hotkey").arg(r->label));
   r->clearButton->setToolTip(QStringLiteral("Clear hotkey"));
  }

  // Binding note (slot 1) & command note (slot 2).
  r->bindingNote->setContent(p.bindingNote, p.bindingTone, p.canRestore ? p.restoreLabel : QString{});
  r->commandNote->setText(p.commandNote);
  r->commandNote->setVisible(!p.commandNote.isEmpty());

  // Accessibility: names & descriptions (§8).
  const QString prevDesc = r->keyButton->accessibleDescription();
  if (p.state == QLatin1String("recording") || (p.state == QLatin1String("preparing") && recordingPreparingShown_)) {
   r->keyButton->setAccessibleName(QStringLiteral("Recording %1 hotkey").arg(r->label));
   r->keyButton->setAccessibleDescription(p.bindingNote);
  } else {
   r->keyButton->setAccessibleName(QStringLiteral("%1 hotkey: %2").arg(r->label, p.shownKey));
   QStringList parts;
   if (p.editable) {
    if (p.canClear) parts << (portal ? QStringLiteral("Enter asks desktop. Delete withdraws the request.") : QStringLiteral("Enter records a new key. Delete clears it."));
    else parts << QStringLiteral("Enter records a key.");
   }
   if (!p.bindingNote.isEmpty()) parts << p.bindingNote;
   if (!p.commandNote.isEmpty()) parts << p.commandNote;
   r->keyButton->setAccessibleDescription(parts.join(' '));
  }
  if (prevDesc != r->keyButton->accessibleDescription() && (recordingAction_ == action)) {
   QAccessibleEvent ev(r->keyButton, QAccessible::DescriptionChanged);
   QAccessible::updateAccessibility(&ev);
  }
 }

 // Top chrome: whole-page unavailable banner vs holder line + conditional status slot.
 if (unavailable) {
  QString bannerText;
  QString bannerAction;
  const QString err = status_["error"].toString();
  if (h == QLatin1String("gnome")) {
   bannerText = QStringLiteral("The put.gd GNOME extension isn't running. Turn it on in Extensions, or log out and back in.");
   bannerAction = QStringLiteral("Check again");
  } else if (h == QLatin1String("kde")) {
   bannerText = QStringLiteral("KDE's global shortcut service isn't responding.");
   bannerAction = QStringLiteral("Check again");
  } else if (h == QLatin1String("budgie")) {
   bannerText = err.isEmpty() ? QStringLiteral("Budgie gave put.gd no way to register hotkeys.")
                              : QStringLiteral("Budgie gave put.gd no way to register hotkeys. ") + endSentence(err);
   bannerAction = QStringLiteral("Check again");
  } else if (h == QLatin1String("portal")) {
   bannerText = err.isEmpty() ? QStringLiteral("Your desktop's shortcut portal refused put.gd.")
                              : QStringLiteral("Your desktop's shortcut portal refused put.gd: ") + endSentence(err);
   bannerAction = QStringLiteral("Check again");
  } else {
   bannerText = QStringLiteral("This desktop doesn't let apps register hotkeys. Captures and uploads still work from this window and the tray. Your saved keys are kept for sessions that support them.");
   bannerAction = QString{};
  }
  unavailableBanner_->setTone(Ui::Banner::Tone::Warning);
  unavailableBanner_->setText(bannerText);
  unavailableBanner_->setAction(checking_ && !bannerAction.isEmpty() ? QStringLiteral("Checking\u2026") : bannerAction);
  unavailableBanner_->show();
  holder_->hide();
  statusSlot_->hide();
 } else {
  unavailableBanner_->hide();
  holder_->show();

  // Holder line: swaps to accent recording text while recording (gated by 150 ms timer for Preparing).
  const bool showPaused = !recordingAction_.isEmpty() && (recordingReady_ || recordingPreparingShown_);
  if (showPaused) {
   holder_->setText(recordingReady_ ? QStringLiteral("Hotkeys are paused while you record a key.")
                                    : QStringLiteral("Pausing hotkeys\u2026"));
  } else {
   holder_->setText(holderProse());
  }

  // Conditional status slot (priority: checking > check error > portal decline > attention > pending >= 2 s).
  auto* statusNote = static_cast<BindingNoteWidget*>(statusSlot_);
  const bool portalDeclined = portal && status_["declined"].toBool();
  const bool wasActionFocused = statusAction_->hasFocus();
  if (checking_) {
   statusAction_->setAccessibleDescription(QStringLiteral("Checking desktop hotkeys"));
   statusNote->setContent(QStringLiteral("Checking\u2026"), QStringLiteral("muted"), QStringLiteral("Checking\u2026"));
  } else if (!checkError_.isEmpty()) {
   statusAction_->setAccessibleDescription(QStringLiteral("Recheck registered desktop hotkeys"));
   statusNote->setContent(checkError_, QStringLiteral("danger"), QStringLiteral("Check again"));
  } else if (portalDeclined) {
   statusAction_->setAccessibleDescription(QStringLiteral("Ask your desktop to confirm put.gd's hotkeys again"));
   statusNote->setContent(QStringLiteral("Hotkeys were declined in your desktop's dialog."), QStringLiteral("warning"), QStringLiteral("Ask again"));
  } else if (attentionCount > 0) {
   const QString text = anyCannotFire
    ? (attentionCount == 1 ? QStringLiteral("1 hotkey isn't active.") : QStringLiteral("%1 hotkeys aren't active.").arg(attentionCount))
    : (attentionCount == 1 ? QStringLiteral("1 hotkey couldn't be updated.") : QStringLiteral("%1 hotkeys couldn't be updated.").arg(attentionCount));
   statusAction_->setAccessibleDescription(QStringLiteral("Recheck registered desktop hotkeys"));
   statusNote->setContent(text, anyDanger ? QStringLiteral("danger") : QStringLiteral("warning"), QStringLiteral("Check again"));
  } else if (pendingPast2sCount > 0) {
   const QString text = pendingPast2sCount == 1 ? QStringLiteral("Waiting for the desktop to confirm 1 hotkey.")
                                                : QStringLiteral("Waiting for the desktop to confirm %1 hotkeys.").arg(pendingPast2sCount);
   statusAction_->setAccessibleDescription(QStringLiteral("Recheck registered desktop hotkeys"));
   statusNote->setContent(text, QStringLiteral("muted"), QStringLiteral("Check again"));
  } else {
   statusNote->setContent({}, QStringLiteral("muted"), {});
   if (wasActionFocused) {
    for (const auto& action : Settings::shortcutOrder()) {
     if (auto* r = rows_.value(action); r && r->keyButton->isEnabled()) {
      r->keyButton->setFocus(Qt::OtherFocusReason);
      break;
     }
    }
   }
  }
 }

 updateThemeColors();
 // Never resize keycaps during active chord entry (§11); recalculate only when idle or on resize.
 if (recordingAction_.isEmpty()) updateWidthsAndStacking();
 if (groups_ && groups_->layout()) groups_->layout()->invalidate();
}

void ShortcutEditor::updateThemeColors() {
 const auto& c = Theme::current();
 const bool showPaused = !recordingAction_.isEmpty() && (recordingReady_ || recordingPreparingShown_);
 {
  QPalette pal = holder_->palette();
  pal.setColor(QPalette::WindowText, showPaused ? c.accent : c.textSecondary);
  holder_->setPalette(pal);
 }
 static_cast<BindingNoteWidget*>(statusSlot_)->applyColors();
 for (auto* r : std::as_const(rows_)) {
  r->bindingNote->applyColors();
  QPalette pal = r->commandNote->palette();
  pal.setColor(QPalette::WindowText, c.textMuted);
  r->commandNote->setPalette(pal);
  r->commandNote->setFont(Ui::font(Ui::Type::technical));
  r->keyButton->update();
 }
}

void ShortcutEditor::updateWidthsAndStacking() {
 const int floorW = Ui::scaled(152);
 const int capW = Ui::scaled(220);
 int shared = floorW;

 const QFont sansFont = Ui::font(Ui::Type::body);
 auto monoMed = Ui::monoFont(Ui::Type::technical);
 monoMed.setWeight(QFont::Medium);
 const QFontMetricsF sansFm(sansFont), monoFm(monoMed);
 const int pad = 2 * space(Space::m) + 2;

 shared = qMax(shared, int(std::ceil(sansFm.horizontalAdvance(QStringLiteral("Not set")))) + pad);
 shared = qMax(shared, int(std::ceil(sansFm.horizontalAdvance(QStringLiteral("Press keys\u2026")))) + pad);

 QHash<QString, bool> wideKey;
 for (const auto& action : Settings::shortcutOrder()) {
  auto* r = rows_.value(action);
  if (!r) continue;
  const int w = r->keyButton->idealInlineWidth(r->keyButton->text());
  if (w > capW) {
   wideKey.insert(action, true);
  } else {
   shared = qMax(shared, w);
  }
 }
 sharedKeyWidth_ = qMin(capW, shared);

 for (const auto& action : Settings::shortcutOrder()) {
  auto* r = rows_.value(action);
  if (!r) continue;
  const bool longTrigger = wideKey.value(action, false);
  r->longTrigger = longTrigger;

  if (longTrigger) {
   r->keyButton->setWrapping(true);
   r->keyButton->setMinimumWidth(sharedKeyWidth_);
   r->keyButton->setMaximumWidth(QWIDGETSIZE_MAX);
   if (auto* ctrl = qobject_cast<QHBoxLayout*>(r->controlGroup->layout())) ctrl->setStretch(0, 1);
  } else {
   r->keyButton->setWrapping(false);
   r->keyButton->setFixedWidth(sharedKeyWidth_);
   if (auto* ctrl = qobject_cast<QHBoxLayout*>(r->controlGroup->layout())) ctrl->setStretch(0, 0);
  }
  applyStacking(r);
 }
}

// A row puts its caption above its key when its trigger is too long to sit inline, or when the
// width a layout gave it can't hold a short caption beside the key. A row no layout has placed
// yet has no width to judge (Qt's unplaced default is 100 px), so it stays inline until it has
// one: rows built on the hidden Hotkeys page then paint correctly on the page's first view, and
// each row settles again from its own Resize (HotkeyRow::widthChanged) whenever its width changes.
void ShortcutEditor::applyStacking(Row* r) {
 const int clearW = Ui::scaled(32);
 const int ctrlGap = space(Space::xs);
 const int lineGap = space(Space::m);
 const int captionMinInline = Ui::scaled(110);
 const int placed = placedWidth(r->wrapper, 0);
 const int rowInnerW = placed > 0 ? placed - 2 * space(Space::l) : 0;
 const bool narrow = rowInnerW > 0 && rowInnerW < captionMinInline + lineGap + sharedKeyWidth_ + ctrlGap + clearW;
 const bool stack = r->longTrigger || narrow;
 const auto direction = stack ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
 r->wrapper->setProperty("stacked", stack);
 if (r->line->direction() == direction) return;
 r->line->setDirection(direction);
 r->line->setSpacing(stack ? space(Space::xs) : lineGap);
 // Place the caption and key for the new direction now, so the row never paints them in the old one.
 if (r->wrapper->testAttribute(Qt::WA_Resized)) r->wrapper->layout()->activate();
}

void ShortcutEditor::announce(const QString& message) {
 if (message.isEmpty()) return;
 announcer_->setAccessibleName(message);
 QAccessibleEvent event(announcer_, QAccessible::Alert);
 QAccessible::updateAccessibility(&event);
}

void ShortcutEditor::settlePendingResumes(const Error& error) {
 resumingRecording_ = false;
 resumingAction_.clear();
 resumingActionNeedsRestore_ = false;
 resumingActionRestoreTarget_.clear();
 auto callbacks = std::move(pendingResumeCallbacks_);
 pendingResumeCallbacks_.clear();
 for (auto it = callbacks.begin(); it != callbacks.end(); ++it) {
  for (auto& cb : it.value()) {
   if (cb) cb(error);
  }
 }
}

void ShortcutEditor::whenResumed(std::function<void(Error)> cb) {
 if (!cb) return;
 if (resumingRecording_) {
  pendingResumeCallbacks_[recordingGeneration_].append(std::move(cb));
  return;
 }
 cb({});
}

void ShortcutEditor::startRecording(const QString& action) {
 if (!rows_.contains(action) || wholePageUnavailable()) return;
 if (!recordingAction_.isEmpty()) finishRecording(false);
 // Settle any delayed post-resume continuation before starting another recording (Sol A3).
 settlePendingResumes({"shortcut_recording_interrupted", "Recording started again before hotkeys finished resuming.", {}});

 // Preserve whether this row had a restorable desktop override before pausing puts KDE/Budgie in "recording" (Sol A3).
 const auto pre = computeRow(action);
 recordingActionNeedsRestore_ = pre.canRestore && !pre.previous.isEmpty();
 recordingActionRestoreTarget_ = recordingActionNeedsRestore_ ? pre.previous : QString{};

 prepareErrors_.remove(action);
 recordingAction_ = action;
 recordingReady_ = false;
 recordingPreparingShown_ = false;
 recordingRefusal_.clear();
 chord_ = {};
 pressed_.clear();
 heldNonModifiers_.clear();
 const auto generation = ++recordingGeneration_;

 // Lock holder height so swapping to recording copy never shifts rows vertically (§11).
 if (holder_->isVisible()) {
  preRecordingHolderHeight_ = holder_->height();
  holder_->setMinimumHeight(preRecordingHolderHeight_);
 }

 rows_[action]->keyButton->setFocus(Qt::OtherFocusReason);
 keyboard_ = std::make_unique<ShortcutKeyboard>();
 prepareTimer_.start();
 refreshAll();
 if (promptChanged_) promptChanged_();

 if (!recordingControl_) {
  finishRecording(false, QStringLiteral("Couldn't start recording: Reopen Settings from the running app."));
  return;
 }
 QPointer<ShortcutEditor> guard(this);
 recordingControl_(true, [guard, generation](Error error) {
  if (!guard || generation != guard->recordingGeneration_) return;
  if (error) {
   guard->finishRecording(false, QStringLiteral("Couldn't start recording: ") + endSentence(error.message));
   return;
  }
  guard->prepareTimer_.stop();
  guard->recordingReady_ = true;
  guard->recordingPreparingShown_ = false;
  guard->refreshAll();
 });
}

void ShortcutEditor::cancelRecording() {
 if (!recordingAction_.isEmpty()) finishRecording(true);
}

void ShortcutEditor::finishRecording(bool announceCancel, const QString& prepareError, std::function<void(Error)> afterResume) {
 if (recordingAction_.isEmpty()) {
  if (afterResume) afterResume({});
  return;
 }
 const QString endedAction = recordingAction_;
 if (pendingMouseFocusCancel_) {
  if (auto* button = qobject_cast<QPushButton*>(QApplication::focusWidget())) {
   for (auto* r : std::as_const(rows_)) {
    if (r->keyButton == button) {
     canceledMouseRelease_ = button;
     button->setDown(false);
     break;
    }
   }
  }
 }
 prepareTimer_.stop();
 settlePendingResumes({"shortcut_recording_interrupted", "Recording was interrupted before hotkeys finished resuming.", {}});
 ++recordingGeneration_;
 const bool prevNeedsRestore = recordingActionNeedsRestore_;
 const QString prevRestoreTarget = recordingActionRestoreTarget_;
 recordingReady_ = false;
 recordingPreparingShown_ = false;
 recordingActionNeedsRestore_ = false;
 recordingActionRestoreTarget_.clear();
 pendingMouseFocusCancel_ = false;
 recordingAction_.clear();
 recordingRefusal_.clear();
 pressed_.clear();
 heldNonModifiers_.clear();
 chord_ = {};
 keyboard_.reset();
 holder_->setMinimumHeight(0);
 preRecordingHolderHeight_ = 0;

 if (!prepareError.isEmpty()) prepareErrors_.insert(endedAction, prepareError);
 refreshAll();
 if (promptChanged_) promptChanged_();
 if (announceCancel) announce(QStringLiteral("Recording cancelled"));

 if (recordingControl_) {
  QPointer<ShortcutEditor> guard(this);
  const auto generation = recordingGeneration_;
  resumingRecording_ = true;
  resumingAction_ = endedAction;
  resumingActionNeedsRestore_ = prevNeedsRestore;
  resumingActionRestoreTarget_ = prevRestoreTarget;
  if (afterResume) pendingResumeCallbacks_[generation].append(std::move(afterResume));
  recordingControl_(false, [guard, generation](Error error) {
   if (!guard) return;
   auto list = guard->pendingResumeCallbacks_.take(generation);
   if (generation != guard->recordingGeneration_) {
    for (auto& cb : list) {
     if (cb) cb({"shortcut_recording_interrupted", "Recording was interrupted before hotkeys finished resuming.", {}});
    }
    return;
   }
   guard->resumingRecording_ = false;
   guard->resumingAction_.clear();
   guard->resumingActionNeedsRestore_ = false;
   guard->resumingActionRestoreTarget_.clear();
   if (error) {
    if (error.code != QLatin1String("shortcut_recording_interrupted")) {
     guard->announce(QStringLiteral("Couldn't restore hotkeys: ") + endSentence(error.message));
    }
    for (auto& cb : list) {
     if (cb) cb(error);
    }
    return;
   }
   for (auto& cb : list) {
    if (cb) cb({});
   }
  });
 } else if (afterResume) {
  afterResume({});
 }
}

void ShortcutEditor::clearRow(const QString& action, bool focusRow, std::function<void(Error)> backendDone) {
 auto* r = rows_.value(action);
 if (!r || wholePageUnavailable()) {
  if (backendDone) backendDone({"shortcuts_unavailable", "Hotkeys aren't available on this desktop.", {}});
  return;
 }
 prepareErrors_.remove(action);
 const auto clearEditGen = ++r->editGeneration;
 const bool wasEmpty = r->bridge->text().isEmpty();
 const bool hadDesktopKey = computeRow(action).canClear;
 userEditPending_.insert(action);
 QElapsedTimer t;
 t.start();
 pendingSince_.insert(action, t);
 pendingAnnouncement_ = {action, {}, true, false, clearEditGen};

 if (!wasEmpty) {
  r->bridge->clear();
  if (focusRow) r->keyButton->setFocus(Qt::OtherFocusReason);
  refreshAll();
  if (backendDone) backendDone({});
  return;
 }
 if (hadDesktopKey && clearBackendAction_) {
  // Desktop-assigned key on a row whose config was already empty: ask resident to clear desktop binding directly (Sol A2).
  if (focusRow) r->keyButton->setFocus(Qt::OtherFocusReason);
  refreshAll();
  QPointer<ShortcutEditor> guard(this);
  clearBackendAction_(action, [guard, action, clearEditGen, backendDone = std::move(backendDone)](Error error, QJsonObject shortcuts) mutable {
   if (!guard) return;
   if (error) {
    guard->userEditPending_.remove(action);
    guard->pendingSince_.remove(action);
    if (guard->pendingAnnouncement_.action == action && guard->pendingAnnouncement_.editGeneration == clearEditGen) guard->pendingAnnouncement_ = {};
    guard->prepareErrors_[action] = QStringLiteral("Couldn't clear hotkey: ") + endSentence(error.message);
    if (!shortcuts.isEmpty()) guard->setStatus(shortcuts);
    else guard->refreshAll();
    guard->announce(QStringLiteral("Couldn't clear %1 hotkey: %2").arg(Settings::actionLabel(action), endSentence(error.message)));
   } else if (!shortcuts.isEmpty()) {
    guard->setStatus(shortcuts);
   } else {
    guard->refreshAll();
   }
   if (backendDone) backendDone(error);
  });
  return;
 }
 userEditPending_.remove(action);
 pendingSince_.remove(action);
 if (pendingAnnouncement_.action == action) pendingAnnouncement_ = {};
 if (focusRow) r->keyButton->setFocus(Qt::OtherFocusReason);
 refreshAll();
 if (backendDone) backendDone(hadDesktopKey ? Error{"shortcuts_unavailable", "Couldn't clear that desktop hotkey right now.", {}} : Error{});
}

void ShortcutEditor::triggerCheck(std::function<void(Error)> done) {
 if (checking_) {
  if (done) done({});
  return;
 }
 auto run = [this, done = std::move(done)]() mutable {
  // Snapshot pre-check problem state for unchanged-result announcement (§11 / override #2).
  int count = 0;
  bool anyCantFire = false;
  for (const auto& action : Settings::shortcutOrder()) {
   const auto p = computeRow(action);
   if (p.countsAttention) {
    ++count;
    if (!p.attentionCanFire) anyCantFire = true;
   }
  }
  preCheckCount_ = count;
  preCheckUpdateOnly_ = count > 0 && !anyCantFire;
  preCheckDeclined_ = holderKey() == QLatin1String("portal") && status_["declined"].toBool();
  checkHadFocus_ = statusAction_->hasFocus() || unavailableBanner_->actionButton()->hasFocus();
  checkError_.clear();
  checking_ = true;
  refreshAll();

  if (!refreshAction_) {
   checking_ = false;
   refreshAll();
   if (done) done({});
   return;
  }
  QPointer<ShortcutEditor> guard(this);
  refreshAction_([guard, done = std::move(done)](Error error, QJsonObject shortcuts) mutable {
   if (!guard) return;
   guard->checking_ = false;
   if (error) {
    if (!shortcuts.isEmpty()) guard->setStatus(shortcuts);
    guard->checkError_ = QStringLiteral("Couldn't check hotkeys: ") + endSentence(error.message);
    guard->refreshAll();
    guard->announce(guard->checkError_);
    if (done) done(error);
    return;
   }
   if (!shortcuts.isEmpty()) guard->setStatus(shortcuts);
   else guard->refreshAll();

   // Recompute post-check state for unchanged announcement.
   int afterCount = 0;
   bool afterCantFire = false;
   for (const auto& action : Settings::shortcutOrder()) {
    const auto p = guard->computeRow(action);
    if (p.countsAttention) {
     ++afterCount;
     if (!p.attentionCanFire) afterCantFire = true;
    }
   }
   const bool afterDeclined = guard->holderKey() == QLatin1String("portal") && guard->status_["declined"].toBool();
   const bool afterUpdateOnly = afterCount > 0 && !afterCantFire;
   if (afterDeclined && guard->preCheckDeclined_) {
    guard->announce(QStringLiteral("Checked again. Hotkeys are still declined in your desktop's dialog."));
   } else if (afterCount > 0 && afterCount == guard->preCheckCount_ && afterUpdateOnly == guard->preCheckUpdateOnly_) {
    if (!afterUpdateOnly) {
     guard->announce(afterCount == 1 ? QStringLiteral("Checked again. 1 hotkey still isn't active.")
                                     : QStringLiteral("Checked again. %1 hotkeys still aren't active.").arg(afterCount));
    } else {
     guard->announce(afterCount == 1 ? QStringLiteral("Checked again. 1 hotkey still couldn't be updated.")
                                     : QStringLiteral("Checked again. %1 hotkeys still couldn't be updated.").arg(afterCount));
    }
   }
   if (guard->checkHadFocus_ && !guard->statusSlot_->isVisible() && !guard->unavailableBanner_->isVisible()) {
    for (const auto& action : Settings::shortcutOrder()) {
     if (auto* r = guard->rows_.value(action); r && r->keyButton->isEnabled()) {
      r->keyButton->setFocus(Qt::OtherFocusReason);
      break;
     }
    }
   }
   if (done) done(error);
  });
 };

 // While recording, cancel recording and finish its resume before checking (§11).
 if (!recordingAction_.isEmpty()) {
  if (recordingControl_) {
   prepareTimer_.stop();
   ++recordingGeneration_;
   recordingReady_ = false;
   recordingPreparingShown_ = false;
   recordingActionNeedsRestore_ = false;
   recordingActionRestoreTarget_.clear();
   pendingMouseFocusCancel_ = false;
   recordingAction_.clear();
   recordingRefusal_.clear();
   pressed_.clear();
   heldNonModifiers_.clear();
   chord_ = {};
   keyboard_.reset();
   holder_->setMinimumHeight(0);
   preRecordingHolderHeight_ = 0;
   refreshAll();
   QPointer<ShortcutEditor> guard(this);
   recordingControl_(false, [guard, run = std::move(run)](Error) mutable {
    if (guard) run();
   });
   return;
  }
  cancelRecording();
 }
 run();
}

void ShortcutEditor::triggerRestore(const QString& action, std::function<void(Error)> done, const QString& forcedTarget) {
 auto* r = rows_.value(action);
 if (!r) {
  if (done) done({"invalid_request", "Unknown hotkey action.", {}});
  return;
 }
 if (!recordingAction_.isEmpty()) cancelRecording();
 const auto p = computeRow(action);
 const QString target = !forcedTarget.isEmpty() ? forcedTarget : (p.canRestore ? p.previous : QString{});
 if (target.isEmpty()) {
  if (done) done({"invalid_request", "This hotkey has no previous key to restore.", {}});
  return;
 }
 if (!restoreAction_) {
  if (done) done({"unsupported", "This desktop does not support restoring hotkeys.", {}});
  return;
 }
 const quint64 editGen = ++r->editGeneration;
 userEditPending_.insert(action);
 QElapsedTimer t;
 t.start();
 pendingSince_.insert(action, t);
 pendingAnnouncement_ = {action, target, false, true, editGen};

 QPointer<ShortcutEditor> guard(this);
 restoreAction_(action, [guard, action, target, editGen, done = std::move(done)](Error error, QJsonObject shortcuts) mutable {
  if (!guard) return;
  if (!shortcuts.isEmpty()) guard->setStatus(shortcuts);
  else guard->refreshAll();
  if (error) {
   if (guard->pendingAnnouncement_.action == action && guard->pendingAnnouncement_.editGeneration == editGen) {
    guard->pendingAnnouncement_ = {};
   }
   guard->announce(endSentence(error.message));
  } else if (auto* row = guard->rows_.value(action); row && row->editGeneration == editGen) {
   if (row->bridge->text() != target) row->bridge->setText(target);
   row->keyButton->setFocus(Qt::OtherFocusReason);
  }
  if (done) done(error);
 });
}

bool ShortcutEditor::eventFilter(QObject* object, QEvent* event) {
 if ((event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick) &&
     static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton)
  canceledMouseRelease_.clear();
 if (canceledMouseRelease_ && object == canceledMouseRelease_.data() &&
     event->type() == QEvent::MouseButtonRelease &&
     static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
  canceledMouseRelease_->setDown(false);
  canceledMouseRelease_.clear();
 }
 if (event->type() == QEvent::WindowActivate && object == window() && isVisible() &&
     recordingAction_.isEmpty() && !checking_ && (statusSlot_->isVisible() || (unavailableBanner_->isVisible() && !unavailableBanner_->actionButton()->isHidden())) && refreshAction_)
  triggerCheck();

 // Keyboard on focused idle key button: Enter/Return records, unmodified Delete/Backspace clears (§7).
 if (recordingAction_.isEmpty() && event->type() == QEvent::KeyPress) {
  if (auto* btn = dynamic_cast<KeyButton*>(object)) {
   auto* key = static_cast<QKeyEvent*>(event);
   QString action;
   for (auto it = rows_.cbegin(); it != rows_.cend(); ++it) {
    if (it.value()->keyButton == btn) { action = it.key(); break; }
   }
   if (!action.isEmpty() && btn->isEnabled()) {
    if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
     btn->click();
     return true;
    }
    const auto mods = key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);
    if ((key->key() == Qt::Key_Delete || key->key() == Qt::Key_Backspace) && mods == Qt::NoModifier && !key->isAutoRepeat()) {
     if (computeRow(action).canClear) {
      clearRow(action, true);
      return true;
     }
    }
   }
  }
  return false;
 }

 if (recordingAction_.isEmpty()) return false;
 auto* activeRow = rows_.value(recordingAction_);
 if (!activeRow) return false;

 if (object == activeRow->keyButton && event->type() == QEvent::FocusOut) {
  // Preserve pendingMouseFocusCancel_ so clicking another row's key button doesn't collapse the note mid-click (override #4).
  auto* focus = dynamic_cast<KeyButton*>(QApplication::focusWidget());
  bool otherKeyButton = false;
  if (focus) {
   for (auto* r : std::as_const(rows_)) if (r->keyButton == focus) { otherKeyButton = true; break; }
  }
  if (otherKeyButton && QApplication::mouseButtons().testFlag(Qt::LeftButton)) {
   pendingMouseFocusCancel_ = true;
   return false;
  }
  cancelRecording();
  return false;
 }

 if (pendingMouseFocusCancel_ && event->type() == QEvent::MouseButtonRelease &&
     static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
  const auto generation = recordingGeneration_;
  QPointer<ShortcutEditor> guard(this);
  QTimer::singleShot(0, this, [guard, generation] {
   if (guard && generation == guard->recordingGeneration_) guard->cancelRecording();
  });
 }

 if ((object == this && event->type() == QEvent::Hide) ||
     (object == window() && (event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Close || event->type() == QEvent::Hide)) ||
     event->type() == QEvent::ApplicationDeactivate) {
  cancelRecording();
  return false;
 }

 if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress && event->type() != QEvent::KeyRelease)
  return false;
 auto* key = static_cast<QKeyEvent*>(event);
 event->accept();
 if (event->type() == QEvent::ShortcutOverride) return true;

 if (key->key() == Qt::Key_Escape) {
  cancelRecording();
  return true;
 }
 if (pendingMouseFocusCancel_) return true;

 // Tab / Shift+Tab cancels and moves focus on or back (§7).
 if ((key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) && event->type() == QEvent::KeyPress) {
  const bool forward = key->key() == Qt::Key_Tab && !key->modifiers().testFlag(Qt::ShiftModifier);
  cancelRecording();
  focusNextPrevChild(forward);
  return true;
 }

 // Unmodified Backspace or Delete clears and ends recording (§7).
 const auto mainMods = key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);
 if ((key->key() == Qt::Key_Backspace || key->key() == Qt::Key_Delete) &&
     event->type() == QEvent::KeyPress && recordingReady_ && mainMods == Qt::NoModifier && !key->isAutoRepeat()) {
  const QString action = recordingAction_;
  finishRecording(false);
  clearRow(action, true);
  return true;
 }

 if (!recordingReady_ || key->isAutoRepeat()) return true;

 const quint64 identity = key->nativeScanCode() ? quint64(key->nativeScanCode()) : (quint64(1) << 32) | quint32(key->key());
 const auto modifier = [&] {
  switch (key->key()) {
  case Qt::Key_Control: return Qt::ControlModifier;
  case Qt::Key_Shift: return Qt::ShiftModifier;
  case Qt::Key_Alt: return Qt::AltModifier;
  case Qt::Key_Meta: return Qt::MetaModifier;
  default: return Qt::NoModifier;
  }
 }();

 // Helper: refusal keeps recording active, resets keycap back to "Press keys…", updates row note (override #4).
 auto refuseInRecorder = [this](const QString& note) {
  chord_ = {};
  recordingRefusal_ = note;
  refreshAll();
 };

 if (event->type() == QEvent::KeyPress) {
  if (pressed_.contains(identity)) return true;
  pressed_.insert(identity);
  if (modifier != Qt::NoModifier) return true;
  if (key->key() == Qt::Key_unknown || key->key() == 0 || key->key() == Qt::Key_AltGr ||
      key->modifiers().testFlag(Qt::GroupSwitchModifier)) {
   refuseInRecorder(QStringLiteral("That key can't be a hotkey. Press another key."));
   return true;
  }
  heldNonModifiers_.insert(identity);
  const auto pressed = keyboard_ ? keyboard_->chord(*key) : key->keyCombination();
  if (heldNonModifiers_.size() > 1 || (!chord_.isEmpty() && chord_[0].key() != pressed.key())) {
   refuseInRecorder(QStringLiteral("Press one key with optional modifiers."));
   return true;
  }
  const QString portable = QKeySequence(pressed).toString(QKeySequence::PortableText);
  if (auto err = Settings::validateShortcut(portable)) {
   if (err.details.value("reason").toString() == QLatin1String("key_not_allowed"))
    refuseInRecorder(QStringLiteral("That key can't be a hotkey. Press another key."));
   else
    refuseInRecorder(err.message);
   return true;
  }
  if (const auto dup = findDuplicateAction(recordingAction_, portable); !dup.isEmpty()) {
   refuseInRecorder(QStringLiteral("%1 already uses %2. Press another key.").arg(Settings::actionLabel(dup), commandtext::hotkeyText(portable)));
   return true;
  }
  chord_ = QKeySequence(pressed);
  recordingRefusal_.clear();
  refreshAll();
 } else {
  pressed_.remove(identity);
  heldNonModifiers_.remove(identity);
  const auto heldModifiers = key->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier) & ~Qt::KeyboardModifiers(modifier);
  if (!chord_.isEmpty() && pressed_.isEmpty() && heldModifiers == Qt::NoModifier) {
   const QString action = recordingAction_;
   const QString text = chord_.toString(QKeySequence::PortableText);
   userEditPending_.insert(action);
   QElapsedTimer t;
   t.start();
   pendingSince_.insert(action, t);
   const bool needsExplicitRestore = recordingActionNeedsRestore_;
   const QString restoreTarget = recordingActionRestoreTarget_;
   auto* row = rows_.value(action);
   if (row && row->bridge->text() != text) {
    const auto editGen = ++row->editGeneration;
    pendingAnnouncement_ = {action, text, false, false, editGen};
    recordingActionNeedsRestore_ = false;
    recordingActionRestoreTarget_.clear();
    finishRecording(false);
    row->bridge->setText(text);
    row->keyButton->setFocus(Qt::OtherFocusReason);
   } else if (row) {
    const auto editGen = ++row->editGeneration;
    pendingAnnouncement_ = {action, text, false, false, editGen};
    // Wait for recording resume to finish before restoring or rechecking on KDE/Budgie (Sol A3).
    std::function<void(Error)> followUp;
    if (needsExplicitRestore && restoreAction_) {
     followUp = [guard = QPointer<ShortcutEditor>(this), action, editGen, restoreTarget](Error resumeErr) {
      if (!guard || !guard->rows_.contains(action)) return;
      if (guard->rows_[action]->editGeneration != editGen) return;
      if (resumeErr) {
       guard->userEditPending_.remove(action);
       guard->pendingSince_.remove(action);
       if (guard->pendingAnnouncement_.action == action && guard->pendingAnnouncement_.editGeneration == editGen) guard->pendingAnnouncement_ = {};
       if (resumeErr.code != QLatin1String("shortcut_recording_interrupted")) {
        guard->prepareErrors_.insert(action, QStringLiteral("Couldn't restore hotkey: ") + endSentence(resumeErr.message));
       }
       guard->refreshAll();
       return;
      }
      guard->triggerRestore(action, {}, restoreTarget);
     };
    } else if (refreshAction_) {
     followUp = [guard = QPointer<ShortcutEditor>(this), action, editGen](Error resumeErr) {
      if (!guard || !guard->rows_.contains(action)) return;
      if (guard->rows_[action]->editGeneration != editGen) return;
      if (resumeErr) {
       guard->userEditPending_.remove(action);
       guard->pendingSince_.remove(action);
       if (guard->pendingAnnouncement_.action == action && guard->pendingAnnouncement_.editGeneration == editGen) guard->pendingAnnouncement_ = {};
       guard->refreshAll();
       return;
      }
      guard->triggerCheck();
     };
    }
    finishRecording(false, {}, std::move(followUp));
    row->keyButton->setFocus(Qt::OtherFocusReason);
   } else {
    finishRecording(false);
   }
  }
 }
 return true;
}

QJsonObject ShortcutEditor::inspectState() const {
 QJsonArray groupList;
 for (const auto& group : Settings::hotkeyGroups()) {
  QJsonArray acts;
  for (const auto& a : group.actions) acts.append(a);
  groupList.append(QJsonObject{{"title", group.title}, {"actions", acts}});
 }

 QJsonArray rowList;
 for (const auto& action : Settings::shortcutOrder()) {
  const auto p = computeRow(action);
  QJsonArray actualArr;
  for (const auto& k : p.actual) actualArr.append(k);
  rowList.append(QJsonObject{
   {"action", action},
   {"label", Settings::actionLabel(action)},
   {"group", rows_.value(action) ? rows_.value(action)->group : QString{}},
   {"state", p.state},
   {"key", p.key},
   {"shownKey", p.shownKey},
   {"actual", actualArr},
   {"previous", p.previous},
   {"owner", p.owner},
   {"reason", p.reason},
   {"bindingNote", p.bindingNote},
   {"bindingTone", p.bindingTone},
   {"commandNote", p.commandNote},
   {"commandReason", p.commandReason},
   {"canClear", p.canClear},
   {"canRestore", p.canRestore},
   {"restoreLabel", p.restoreLabel},
   {"editable", p.editable},
  });
 }

 QJsonValue bannerVal(QJsonValue::Null);
 if (!unavailableBanner_->isHidden()) {
  QJsonObject b{{"tone", "warning"}, {"text", unavailableBanner_->textLabel()->text()}};
  if (!unavailableBanner_->actionButton()->isHidden()) b["action"] = unavailableBanner_->actionButton()->text();
  bannerVal = b;
 }

 QJsonValue statusVal(QJsonValue::Null);
 if (!statusSlot_->isHidden()) {
  statusVal = QJsonObject{
   {"tone", static_cast<BindingNoteWidget*>(statusSlot_)->tone()},
   {"text", statusText_->text()},
   {"action", statusAction_->isHidden() ? QString{} : statusAction_->text()},
   {"checking", checking_},
  };
 }

 QJsonValue recordingVal(QJsonValue::Null);
 if (!recordingAction_.isEmpty()) {
  recordingVal = QJsonObject{
   {"action", recordingAction_},
   {"ready", recordingReady_},
   {"chord", chord_.toString(QKeySequence::PortableText)},
  };
 }

 int columns = 1;
 if (auto* flow = dynamic_cast<Ui::CardColumns*>(groups_->layout())) columns = flow->columns();

 return QJsonObject{
  {"visible", isVisible()},
  {"available", !wholePageUnavailable()},
  {"holder", holderKey()},
  {"holderText", !holder_->isHidden() ? holder_->text() : QString{}},
  {"banner", bannerVal},
  {"status", statusVal},
  {"recording", recordingVal},
  {"groups", groupList},
  {"columns", columns},
  {"rows", rowList},
 };
}

void ShortcutEditor::setHotkeyFromAgent(const QString& action, const QString& portable, std::function<void(Error, bool)> reply) {
 if (!rows_.contains(action)) { if (reply) reply({"invalid_request", "Unknown hotkey action.", {}}, false); return; }
 if (wholePageUnavailable()) { if (reply) reply({"shortcuts_unavailable", "Hotkeys aren't available on this desktop.", {}}, false); return; }
 if (portable.isEmpty()) { if (reply) reply({"invalid_request", "Shortcut cannot be empty; use clear to remove a hotkey.", {}}, false); return; }
 if (auto err = Settings::validateShortcut(portable)) { if (reply) reply(err, false); return; }
 const QString canonical = QKeySequence::fromString(portable, QKeySequence::PortableText).toString(QKeySequence::PortableText);
 if (const auto dup = findDuplicateAction(action, canonical); !dup.isEmpty()) {
  if (reply) reply({"shortcut_duplicate", QStringLiteral("%1 already uses %2.").arg(Settings::actionLabel(dup), commandtext::hotkeyText(canonical)), {{"action", dup}}}, false);
  return;
 }
 const auto preRow = computeRow(action);
 const bool useRecordingMeta = (recordingAction_ == action && recordingActionNeedsRestore_ && recordingActionRestoreTarget_ == canonical);
 const bool useResumingMeta = !useRecordingMeta && resumingRecording_ && resumingAction_ == action && resumingActionNeedsRestore_ && resumingActionRestoreTarget_ == canonical;
 const bool needsExplicitRestore = useRecordingMeta || useResumingMeta || (preRow.canRestore && !preRow.previous.isEmpty());
 const QString restoreTarget = useRecordingMeta
  ? recordingActionRestoreTarget_
  : (useResumingMeta ? resumingActionRestoreTarget_ : (needsExplicitRestore ? preRow.previous : QString{}));
 const bool wasRecording = !recordingAction_.isEmpty();
 auto* bridge = rows_[action]->bridge;
 if (bridge->text() != canonical) {
  recordingActionNeedsRestore_ = false;
  recordingActionRestoreTarget_.clear();
  if (resumingAction_ == action) {
   resumingActionNeedsRestore_ = false;
   resumingActionRestoreTarget_.clear();
  }
  cancelRecording();
  prepareErrors_.remove(action);
  const auto editGen = ++rows_[action]->editGeneration;
  userEditPending_.insert(action);
  QElapsedTimer t;
  t.start();
  pendingSince_.insert(action, t);
  pendingAnnouncement_ = {action, canonical, false, false, editGen};
  bridge->setText(canonical);
  refreshAll();
  if (reply) reply({}, true);
  return;
 }
 prepareErrors_.remove(action);
 const auto editGen = ++rows_[action]->editGeneration;
 userEditPending_.insert(action);
 QElapsedTimer t;
 t.start();
 pendingSince_.insert(action, t);
 pendingAnnouncement_ = {action, canonical, false, false, editGen};
 auto finishSameKey = [guard = QPointer<ShortcutEditor>(this), action, editGen, needsExplicitRestore, restoreTarget, reply = std::move(reply)](Error resumeErr) mutable {
  if (!guard || !guard->rows_.contains(action)) {
   if (reply) reply(resumeErr ? resumeErr : Error{"ui_view_closed", "Settings closed while updating the hotkey.", {}}, false);
   return;
  }
  if (guard->rows_[action]->editGeneration != editGen) {
   if (reply) reply({"shortcut_recording_interrupted", "Another hotkey edit superseded this request.", {}}, false);
   return;
  }
  if (resumeErr) {
   guard->userEditPending_.remove(action);
   guard->pendingSince_.remove(action);
   if (guard->pendingAnnouncement_.action == action && guard->pendingAnnouncement_.editGeneration == editGen) guard->pendingAnnouncement_ = {};
   if (resumeErr.code != QLatin1String("shortcut_recording_interrupted")) {
    guard->prepareErrors_.insert(action, QStringLiteral("Couldn't restore hotkey: ") + endSentence(resumeErr.message));
   }
   guard->refreshAll();
   if (reply) reply(resumeErr, false);
   return;
  }
  guard->refreshAll();
  if (needsExplicitRestore && guard->restoreAction_) {
   guard->triggerRestore(action, [reply = std::move(reply)](Error err) mutable { if (reply) reply(err, false); }, restoreTarget);
   return;
  }
  if (guard->refreshAction_) {
   guard->triggerCheck([reply = std::move(reply)](Error err) mutable { if (reply) reply(err, false); });
   return;
  }
  if (reply) reply({}, false);
 };
 if (wasRecording) {
  finishRecording(false, {}, std::move(finishSameKey));
  return;
 }
 if (resumingRecording_) {
  whenResumed(std::move(finishSameKey));
  return;
 }
 finishSameKey({});
}

void ShortcutEditor::clearHotkeyFromAgent(const QString& action, std::function<void(Error, bool)> reply) {
 if (!rows_.contains(action)) { if (reply) reply({"invalid_request", "Unknown hotkey action.", {}}, false); return; }
 if (wholePageUnavailable()) { if (reply) reply({"shortcuts_unavailable", "Hotkeys aren't available on this desktop.", {}}, false); return; }
 cancelRecording();
 const bool needsSave = !rows_[action]->bridge->text().isEmpty();
 clearRow(action, false, [reply = std::move(reply), needsSave](Error err) mutable {
  if (reply) reply(err, needsSave && !err);
 });
}

void ShortcutEditor::restoreHotkeyFromAgent(const QString& action, std::function<void(Error)> reply) {
 if (wholePageUnavailable()) {
  if (reply) reply({"shortcuts_unavailable", "Hotkeys aren't available on this desktop.", {}});
  return;
 }
 triggerRestore(action, std::move(reply));
}

void ShortcutEditor::checkFromAgent(std::function<void(Error)> reply) {
 triggerCheck(std::move(reply));
}

} // namespace putgd
