# put.gd visual language

This is put.gd's desktop visual language: warm charcoal surfaces, neutral
primary buttons, a restrained amber accent, and compact controls around the
user's content. Dark mode is the primary design target. Light mode uses the same
hierarchy and geometry with a complete warm off-white palette.

The implementation uses C++20 and Qt 6 Widgets, with a minimum Qt API of 6.4.2
and dynamically linked distribution libraries. Painting owns appearance; Qt
continues to own text entry, layout, focus, accessibility, model/view selection,
and window-system integration. There is no web view or replacement text-entry
engine.

## Shared implementation

Use the shared components before adding window-specific painting:

| Responsibility | Source |
| --- | --- |
| Semantic colors, theme notification and contrast calculation | `src/ui/Theme.h`, `Theme.cpp` |
| Control painting, geometry, type, surfaces, navigation, visual roles, help, icons and live scheme propagation (`putgd::Ui`) | `src/ui/Ui.h`, `Ui.cpp` |
| Window theme entry point, `Ui::styleWindow` (needs the bundled fonts, so it lives in `putgd_ui`) | `src/ui/UiWindow.cpp` |
| Rounded fills, outlines and clips (`Ui::paintRoundedBox`, `Ui::roundedClip`, `Ui::roundedPath`) | `src/ui/RoundedBox.h`, `RoundedBox.cpp` |
| Bundled IBM Plex Sans and Mono registration | `src/ui/Fonts.h`, `Fonts.cpp` |
| Action glyphs | `src/ui/IconArt.h` |
| Synthetic screens of every window state, rendered in CI for inspection | `putgd-ui-catalog` (`tests/gui/ui_catalog.cpp`, [the UI catalog](ui-catalog.md)) |

`Ui::Style` is a `QProxyStyle` over Fusion. It paints standard controls
without an application stylesheet. Style hints set on widgets are dynamic
properties with a `ui` prefix (`uiFlush`, `uiDensity`, …); a bare name would
shadow real Qt properties such as `font`, `palette` and `margin`. Use
`Ui::apply` for the application and `Ui::styleWindow` for each window so
late-created windows and hidden controls follow theme changes. Use IconArt for actions and the shared chrome glyphs for window
controls. Do not introduce a second icon family or local copies of color tokens.

## Color and type

These core tokens describe the visual hierarchy. `Theme::Palette` remains the
source of truth for the full palette, including status surfaces and disabled
states.

| Token | Dark | Light |
| --- | --- | --- |
| Background | `#18181B` | `#F6F6F7` |
| Navigation / inspector surface | `#202023` | `#FDFDFD` |
| Raised control | `#2A2A2E` | `#EEEEEF` |
| Selected row / segment | `#343438` | `#E8E8EB` |
| Border | white at alpha 18/255 | black at alpha 20/255 |
| Strong border | `#737373` | `#81818A` |
| Main text | `#F5F5F5` | `#202024` |
| Secondary text | `#C6C6CB` | `#44444B` |
| Muted readable text | `#AAAAB2` | `#606068` |
| Accent | `#E5BF78` | `#855911` |
| Confirmed success | `#93C59B` | `#346644` |
| Error / destructive action | `#E59B93` | `#A44139` |

A primary button uses the main-text token as its fill and the background token
as its foreground. Amber identifies keyboard focus and small active editing or
trim affordances. Success and error colors accompany words; color alone never
communicates an outcome. Ordinary settings do not need colored cards.

Use IBM Plex Sans for interface text and IBM Plex Mono for technical values that
benefit from it. Default logical sizes are 14 px body, 12 px metadata and
micro-labels, 16 px section headings and 22 px page headings (20 px compact headings). Weights are normal
and semibold. Reserve micro-labels for secondary context, not instructions or
errors that a user must read to continue.

Measure the same font and weight that will be painted. Center painted button
labels vertically using the visible text's ink bounds; center an icon, its gap
and its label as one group. Editable text retains Qt's caret and font metrics.
Elide long document names and bounded summaries, with the full value available
through a tooltip and accessibility text. Do not elide a failure's only recovery
instruction. Display-only wrapping must not change copied values: Copy diagnostics,
keyboard and context-menu copying, and X11 selections retain the original text,
including any original Unicode characters.

`Ui::tooltipText` breaks plain tooltip text into lines about 45 average
characters wide, measured in the scaled font the tooltip is shown in, so a long
tip reads as a short paragraph instead of one long line. A word longer than a
line, such as a file name, breaks inside the word; rich text is left to Qt. Qt
then sizes and places the tip as usual. `Ui::install` applies it when Qt shows a
widget's tooltip, a combo box row's tooltip, or a menu action's tooltip in a
menu with tooltips turned on, when that tooltip differs from the default Qt
derives from the action's text. Stored tooltip text, and accessibility text
built from it, stay unchanged. Tab bars keep Qt's own tooltips. Code that calls
`QToolTip::showText` itself, or returns `Qt::ToolTipRole` text for any other
view, must pass the text through `Ui::tooltipText` first. Write tooltips as
plain prose; use explicit line breaks only for separate facts.

Desktop text size and display pixel ratio are separate concerns. Use
`Ui::font` and `Ui::scaled` for painted type and scalable geometry;
let Qt handle DPR. Installation must preserve an already enlarged application
font. `PUTGD_TEXT_SCALE` is a test override, not a saved appearance preference.

## Geometry and controls

The baseline grid is 4 logical pixels. Prefer deliberate 8, 12, 16, 20 and 24 px
gaps. Controls start at 36 px high and grow when text requires it. Action icons
are normally 20 px, with 32–36 px pointer targets. The normal control radius is
6 px; compact controls use 5 px, selected segments use 6 px inside a 10 px
track, and swatches and small details use 4 px. A split button gives its arrow a
separate 32 px target; combo-box and menu chevrons use a 26 px zone.

The main header adapts to the available width and text size. History uses 76 px base
rows with 96 × 60 thumbnails and 28 px row actions, expanding for complete
failure text when needed. Reserve space for row actions before laying out text.
When an inline action would leave too little room for the item name, place
actions in a stable footer below the text. Hover and selection must not change
the row height.

Use one hairline between adjacent regions. Prefer flat sections and aligned form
rows to nested cards, oversized pills, gradients or ornamental shadows. Give
ordinary choices sensible widths; let paths use available space. Forms on one
page share a label gutter. When space requires a different layout, switch the
whole relevant group consistently rather than wrapping unrelated rows one at a
time. A value and its unit form one joined control with aligned top and bottom
edges and a shared text baseline, including at enlarged text sizes. Put effective
limit hints below that control. Scroll long forms and contextual properties while
keeping primary actions reachable.

Buttons have primary, secondary, quiet, destructive and disabled states. Hover
and press changes stay subtle. Keyboard focus is visible and distinct from
mouse hover. Text inputs keep their focused editing frame. Checkboxes and radio
buttons must remain visibly checked when disabled. Menus preserve shortcuts,
submenus, checkable state, disabled items and keyboard navigation. Literal
ampersands must survive Qt's mnemonic escaping.

### Rounded corners

Every rounded fill, outline and clip in the interface goes through
`src/ui/RoundedBox.h`: `Ui::paintRoundedBox` for a box with a fill, an
outline or both, `Ui::roundedClip` to clip a picture to a box, and
`Ui::roundedPath` for geometry only (IconArt glyphs and drawn illustrations).
A status dot is `Ui::Dot`. Never use `QPainter::drawRoundedRect`,
`QPainter::drawRoundRect`, `QPainterPath::addRoundedRect` or a stylesheet
`border-radius` (including the per-corner `border-top-left-radius` and the like)
for app chrome. `tests/ci/test_rounded_corners.py` scans the `.cpp`, `.h` and `.hpp`
files under `src/` and fails on any of them, except on a line that carries a
`rounded-box:` comment saying why.

The helper exists because QPainter draws a pen of 1 device pixel or less with
its cosmetic line stroker. That stroker gives each step of a curve one pixel of
ink split between two pixels, about 70% of what a 1 px line needs on a corner's
diagonal, so outlines thinned and stepped around every corner (#2150). The
helper instead:

- draws an outline as a filled ring, so the corner has the same weight as the
  straight edges;
- snaps the box's edges to the nearest device pixel;
- multiplies the outline's logical width by the device scale and rounds it to a
  whole number of device pixels, at least one. A 1 px border is one crisp device
  pixel at 1x and 1.25x and two at 1.5x and 2x, never a blur across two;
- under an outline, fills the box only to the middle of the ring and draws the
  ring over it, so fill and border meet without a gap and the fill's colour
  doesn't tint the outline's antialiased outer pixels. A translucent outline,
  such as the Border token, therefore blends with the fill on its inner half
  and with whatever is behind the box on its outer half. At the one or two
  device pixels an outline covers, that reads as one edge.

`bounds` is the outside of the box: the outline is drawn inside it. Pass the
widget's `rect()`, not a rect moved in by half a pixel. Snapping is skipped when
the painter rotates or shears, or its transform can't be inverted; the box is
then drawn where it is. `Ui::roundedPath` never snaps: it is plain geometry.

Corners use one continuous-curvature profile (`Ui::cornerSmoothing`, 0.6): the
curve eases in along each edge instead of meeting it with a sudden circular arc,
which keeps the outline from kinking where the straight edge ends. A box too
small for the eased corner falls back towards a circular arc, so pills and
circles stay round. A box nested inside another uses `Ui::innerRadius(outer,
inset)` so the two corners stay concentric.

The exported picture's own rounded corners and shadow (`src/core/CaptureStyleRender.cpp`,
previewed by the editor canvas) keep Qt's shape: they are image content, not app
chrome, and say so with a `rounded-box:` comment on each such line.

### Loading strips

When a page waits for slow outside work, such as the Proton helper loading an
account, the top of the page says so with `Ui::ActivityStrip`
(`src/ui/ActivityStrip.h`) instead of only greying out its controls. The strip is
a card in the preference-card tokens with a faint accent wash. It holds one line
of body text that names what is loading ("Loading your Proton account and
folders…"), a small accent orbit before the line, and a 3 px accent track under it
where a long dash and a short one sweep across every 2.1 seconds. Its card is
drawn with `Ui::paintRoundedBox`; the track and dashes are filled from
`Ui::roundedPath` without snapping, so they move by fractions of a pixel.

- It starts when the request goes out, not when an answer comes back. It stays
  while the work runs (accepting the request doesn't end it, and a failed status
  check is retried). It ends when the work finishes, is refused or is no longer
  available, and at once when the page shows something else. The host works out whether it runs from its own
  request and job state every time that state changes, so it can't be left
  running.
- It opens by growing its own height over about 0.2 s and closes by collapsing
  over about 0.25 s. The gap under it belongs to the strip, so content below
  slides instead of jumping.
- Without style animation, or with reduced motion where Qt reports it (6.12 and
  later), it opens and closes at once and holds a still frame. No part of it
  flashes.
- Controls that can't work until the answer arrives may stay disabled, but their
  values stay readable.
- What it shows is readable by agents. The host includes `state()`
  (`active`, `text`, `visible`) in its inspect answer, as `ui.protonDestination`
  does.

### The wheel over a closed control

The mouse wheel scrolls the page under the pointer. It never changes the value
of a closed control. Someone scrolling a long Settings page or History's filters
passes over dropdowns, number fields, sliders and tabs. If the control under the
pointer took the wheel, the page would stop scrolling and a setting would change
without anyone noticing. This was fixed in October 2026 (#26) and came back in
November (#2117), when new code built its dropdowns straight from Qt.

- Build an ordinary dropdown with `Ui::choiceBox()`.
- Build every other control that changes its value on the wheel with
  `Ui::wheelSafe<T>()`: spin boxes, date fields, sliders, tab bars, and
  dropdowns that need their own Qt class, such as the image editor's
  `QFontComboBox`. For a tab widget, `wheelSafe` guards the widget's tab bar.
- A class derived from one of these controls calls `Ui::leaveWheelToPane(this)`
  in its constructor, as the recording window's `FormatBox` and `MaskBox` do. A
  class derived from `QTabWidget` calls `Ui::leaveWheelToPane(tabBar())` instead,
  because the tab bar is what takes the wheel.
- Controls that Qt creates itself inside one of its own widgets get the guard
  after the widget is built, by calling `Ui::leaveWheelToPane()` on each. The
  fallback file dialog does this for its folder and file-type dropdowns
  (`src/ui/FileDialog.cpp`).
- Scrolling past such a control doesn't focus it either. Tab and a click still do.
- An open dropdown list still scrolls. Keys, clicks and the step buttons still
  change the value.
- A widget that is itself what the wheel moves, such as the image editor's canvas
  or the recording timeline, keeps the wheel. Its `wheelEvent` declaration says
  why in a `wheel-input:` comment.

`tests/ci/test_wheel_input.py` reads `src/` and fails on four things:

- a Qt control of these kinds constructed directly;
- `Ui::wheelSafe<QComboBox>()`, where `Ui::choiceBox()` belongs;
- a class derived from one of these controls that doesn't guard itself;
- a `wheelEvent` override.

A `wheel-input:` comment on the same line marks a deliberate exception to any of
them. The test reads source text, so it can't catch every way to build a
control, and review still matters. Two widget tests send wheel events through
Qt's normal event delivery:

- **Settings:** the values don't change over the guarded controls, and the page
  scrolls over **Encrypted links**.
- **Image editor:** the toolbar values don't change, and the canvas neither zooms
  nor pans.

### Responsive layout

The main window is a sovereign surface: when it is made wider, its pages use the
room instead of keeping one fixed column with empty space beside it. The same
rules hold at every text size.

- **Captions keep one line while their row has room.** A setting's caption
  (`Ui::settingLabel`) asks for its whole line and wraps only when its row is
  narrower. Settings shares one label column across its pages, measured from the
  captions that sit in it (checkbox rows and hotkeys don't): the caption part is
  at most 220 px, and the column adds the widest help button and the gap. At
  enlarged text the caption part grows with the text, up to `scaled(220)`, only
  while the narrowest shown row is at least 400 scaled px wider than that
  caption part (the help button and gap come out of that allowance). When
  one such row in a card can't fit its caption and value side by side, the
  card's rows stack, caption above value, together.
- **Ordinary choices keep sensible widths.** On Settings pages a dropdown of
  fixed options prefers the width of its longest option plus its padding and
  chevron, and at least `scaled(320)` (through `Ui::alignChoices`'
  `formWidth`); it may shrink below that in a narrow row. It starts at the
  label column;
  hints under it, paths, free text and editable dropdowns (such as Keep history
  for, which takes a typed number of days) take the row. A field or Reset that
  appears beside a dropdown widens it again. Destinations keeps its full-width
  fields.
- **Content follows the window.** Settings and Destinations content takes the
  page's width less its margins, up to one readable column of `scaled(880)`
  (`Ui::contentWidth`, `Ui::ColumnRule`).
- **Two columns where two full columns fit.** When the content room holds two
  columns of at least 600 px and the gap between them, a Settings page that
  shows two sections or more lays them out in two columns of at most
  `scaled(760)` each (`Ui::splitsInto2`, `Ui::CardColumns`). At the default
  text size that is a window about 1,530 px wide. The 600 px follows the text
  size only up to 1.25x, so at 150% text a 1920 px window still splits into two
  columns of about 760 px; both are measured to keep every row inline. A page
  also stays in one column when one of its sections can't shrink to a column's
  width (`Ui::CardColumns::splitsAt`), so nothing overflows a column. The
  first sections go in the left column and the rest in the right, split where
  the two heights come closest, so reading order, Tab order and the agent's
  answer all run down the left column, then the right. Only placing the
  sections chooses the split, and it is chosen again only when the column count
  changes, a section is shown or hidden, or rows stack or unstack as a resize
  settles. A disclosure inside a section opening or closing keeps the split, and
  so does the window widening within two columns unless its rows stack or
  unstack: nothing moves to the other column under the pointer. The right column takes any odd
  pixel, so it ends at the content's edge. The page
  heading and its introduction span both columns.
- **Hotkeys splits sooner and stays narrower.** Its 18 rows sit in four named
  cards (`Screen capture`, `Copy to clipboard`, `Upload`, and `Albums`), with a
  single-line holder caption and conditional status slot above them rather than
  a "How hotkeys work" disclosure. A hotkey row is a short caption and a compact
  keycap button, so Hotkeys uses `Ui::keyRows`: two columns from 400 px each
  (following the text size up to 1.25x, like the 600 px above; the default window
  already shows them), at most `scaled(560)` each, and one column of at most
  `scaled(640)`, so no caption sits far from its key. `ui.settingsPage inspect`
  returns the four named Hotkeys cards (`Screen capture`, `Copy to clipboard`,
  `Upload`, and `Albums`) with their rows, and `ui.hotkeys` inspects and drives
  the page directly.
- **Minimum size fits half-tiled laptop screens.** The main window's minimum
  size is 620 × 560 (#3819), so half-tiling on 1280×800, 1366×768 and 1920×1080
  displays keeps the toolbar and window controls inside the tile. When a wrapped
  command row still needs room after secondary labels collapse, the lead capture
  button shrinks down to `scaled(176)` px.
- **Appearance cards wrap when narrow.** On Settings → General, **Match the
  desktop**, **Dark** and **Light** stay on one row while their full labels fit;
  when narrower, **Match the desktop** takes a full top row above **Dark** and
  **Light**, or, when even **Dark** and **Light** don't fit side by side (as at
  high text scale), all three stack one per row (#3819).
- **Destinations stays one column.** Its forms and credentials widen with the
  window up to the readable column; it keeps one column at every width, so its
  right edge doesn't line up with a two-column Settings page. When the
  Destinations page is narrower than `scaled(800)` px, the destination rail
  stays at the standard rail width instead of widening for long names. In the
  destination header, wide keeps the name, status (state and **Add
  credentials…**) and actions on one row; when narrow, actions or status move
  onto their own row, or name, status and actions stack on three rows. Either
  way the destination name stays readable (#3819).
- **History's details pane takes its share in the list.** Beside the list it
  takes 30% of the page, at least what its buttons need (380 px or more) and
  at most `scaled(560)` unless the buttons need more; the cap on its preview's
  height may grow to three quarters of the pane's width while the file's facts
  below still fit, and is never below the 260 px it was (the picture itself can
  be shorter, by its aspect ratio or the room left). In the gallery the pane
  keeps its narrow width, so the gallery keeps its columns of tiles; there it
  leaves out the preview while the selected tile is in view. The width at which details open over the list
  instead is unchanged.
- **Error log fits the minimum window.** Its filter bar keeps the action filter,
  search box and **Open problems only** on one row while search has at least
  `scaled(180)` px; when narrower, search takes a full top row above the action
  filter and **Open problems only**, or all three stack vertically (#3819). When
  its table is too narrow for every
  column, Item, then Destination, then Action give way so the message keeps
  room (the selected entry's details still show them all), and a selected
  entry's next steps go under each other, in order, when they don't fit side by
  side. Resizing a column by hand counts: the columns give way by the widths they
  have. The details pane
  takes height only once an entry is selected, and a window too short for the
  table scrolls the page instead of squeezing the table under its pager. The
  table uses the page's width up to where a two-column Settings page ends, and
  its kind filter is as wide as its options.

`ui.settings inspect` reports `columns` and `contentWidth` for the form page on
screen; for another page, or the Error log, which isn't a form, it leaves them
out rather than give a stale width.

```
620 (min) / 1060 (compact) 1440 (default)                  1920 and wider
+----+--------------+      +----+------------------+       +----+-----------------+-----------------+
|rail| Heading      |      |rail| Heading          |       |rail| Heading                           |
|    | [section   ] |      |    | [section (880) ] |       |    | [section A    ] | [section C    ] |
|    | [section   ] |      |    | [section       ] |       |    | [section B    ] | [section D    ] |
+----+--------------+      +----+------------------+       +----+-----------------+-----------------+
Hotkeys, from 1440:  [Screen capture]  |  [Copy to clipboard] [Upload] [Albums]
History list, wide:  [list .....................................]  [details: 30%, up to 560, larger preview]
```

On a smaller screen the main window opens no larger than the screen's free area
less 24 px in width and 48 px in height, and its minimum shrinks to fit too. With no
panel, that is 829×432 on a 1280×720 screen at 150% scaling. On X11 any panel comes
off first. On Wayland the app can't see panels, so the free area there is the whole
screen. The image editor and the recording review follow the same rule
(`Ui::fitToScreen` in `src/ui/ScreenFit.h`). A window shown again on the same screen
keeps the size a person gave it. One moved to another screen keeps its size there
and is fitted the next time it opens. When the scaling or resolution of its
screen changes, an open window is fitted again right away, and gets its earlier size
back when that is undone.

The breakpoints were measured, not estimated, on catalog renders: a one-off run
of the `widths` part at 1530 px (1.0x text, just past the switch) and 2200 px
(1.5x text) windows showed every Settings card keeping its rows inline in two
columns, and the regular renders show the same at 1920 px with 1.5x text. The catalog's `widths` part renders every page at
compact (1060 × 680), default and two wide sizes at both text sizes
([UI catalog](ui-catalog.md#window-widths)), and `responsiveLayoutFollowsTheWindow`
in `tests/gui/test_settings_general.cpp` checks these rules at four window sizes,
at 1.0x and (as `gui_settings_responsive_large_text`) 1.5x text: content width,
column count, no clipping, captions on one line where their row has room and at
the card's edge, whole dropdown text, reading and Tab order across the columns,
and a split that holds while a section opens and across a resize.

## Navigation and window behavior

### Silver

The [Silver layout](appearance.md#silver-layout) puts navigation and
the most frequent actions in the header. The main capture button shows its
output beneath the action name. It defaults to **Capture region**. Its arrow
opens the other capture choices, output and delay. Leave extra space between
the main button and the secondary actions (**Edit**, **Record**, **Copy text**,
**Upload** and **Album**). When **Capture region & edit** is primary, move
**Edit** into the main button's menu for its other sources. Keep each arrow
close to its label with a separate click target. A thin line separates
the command group from right-hand window controls when they share a row.

As width decreases, the secondary actions lose their labels in groups before
the commands move to a second row. The window controls stay with navigation.
Brief feedback floats over
the work area and leaves the layout still.

### Header and tray commands

Short header labels retain the full action names for accessibility. **The ▾ rule:** a
command that belongs to a group but is not a top-level header button sits in its group's split
button, never in another group's, and a ▾ entry is a Qt menu entry that may carry an
IconArt glyph. The native tray (dbusmenu) shows no glyphs and consolidates secondary
actions into depth-1 submenus (council 2026-12-06, #2342) so the idle menu stays at
16 top-level rows in 4 groups (`Other captures`, `Edit image`, `Copy from region`,
`Files & albums`, `Capture delay`, and `Output`), swapping `Record screen` in place
for `Show recording (<phase>)` while recording and shortening top-level status titles
(`Output: <short mode>`, `Capture delay: none|Ns`, `Update: X.Y.Z`) so every
top-level row fits inside Omarchy's 24-glyph tray card. The Qt fallback tray shows
glyphs for the submenu headers too (`desktop` for `Other captures`, `copy` for
`Copy from region`, `upload` for `Files & albums`, `record` for `Show recording`),
as well as the submenu entries (`upload`, `lock`, `page-stack`, `images`, and `lock`
for `Capture region (encrypted)`). The ▾ menus are:

| Button | Primary click | ▾ menu |
| --- | --- | --- |
| Main capture | Chosen action (Capture region by default) | Repeat last region, Capture region (encrypted) when available, other capture actions, Edit submenu when editing is primary, output summary, Capture delay |
| Edit | Capture region & edit | Capture scrolling region & edit, a separator, Edit clipboard image, Edit an image file… |
| Copy text | Copy text from region | Copy image from region (`copy-image`) |
| Upload | Upload clipboard | Upload files… (`upload`); Upload encrypted files… (`lock`) under the file manager's encrypted-entry condition (`OperationService::encryptedEntryState()`) |
| Album | Opens the album composer on the current draft | Make an album from images… (`images`) |

A ▾ entry with a bound hotkey shows it in the shortcut column; a button's tooltip
keeps its hotkey line. Upload’s ▾ stays usable without a capture output,
as Edit’s does, and **Make an album** needs no destination or
output: nothing uploads before Share. Files dropped on Make an album go into the
album; a PNG or JPEG dropped on Capture region & edit still opens the editor.

A right-click on a split
button opens its ▾ menu, and Alt+Down, F4, the Menu key or Shift+F10 open it from
the keyboard; no other button has a context menu.

**The album badge.** While an unfinished album has rows or typed text, **Make an
album** carries an accent count pill over its glyph's top-right corner (bold caption
type in `onAccent` on `accent`, drawn by `Style::drawButtonLabel` from the button's
`countBadge` property): the row count, or "•" for
typed text only. It is painted over the button, clear of the label, so the
button's width never changes. The accessible name stays "Make an album"; the
tooltip and accessible description say "Unfinished album: 4 items, not shared yet.
Select to continue it." In the tray, the **Files & albums** submenu relabels to
**Album draft & files** while an unfinished album exists, and its entry reads
"Continue album (4)" (or "Continue album" for typed text only), keeping both labels
inside the 24 characters Omarchy's tray card shows of a row.

The application menu shows the running version and the update action.
The General page explains autosave, and a failed save keeps recovery actions on the page.

### Document windows

The image editor uses the shared document header with its title and truthful
upload state. Recording review keeps the desktop title bar to preserve frame
area and fit at enlarged text sizes; its Not uploaded state lives in the footer.
Both use shared controls around the working area and the app's window identity.
The editor helper receives the resident's resolved light/dark scheme so opening
it does not unexpectedly change appearance.

The About window uses the compact header with only a close button: it fits its
content, so it has no resize edges, maximize or window menu. Its top is a painted
scene, a dimmed desktop with put.gd's identity in a lit region selection, and it
follows the theme tokens.

Custom Linux chrome uses `QWindow` system move and resize rather than
compositor-specific positioning. Verify dragging, all resize edges, minimize,
maximize/restore, double-click, close and keyboard window management on both X11
and native Wayland. The `PUTGD_SYSTEM_DECORATIONS=1` fallback uses desktop
decorations for windows that otherwise use custom chrome.

Appearance remains in Settings → General → Appearance. There is one persisted
write path for the preference; a window-specific theme control must not create a
second source of truth.

### Dialogs

Every confirmation, error notice, warning, help and short question is put.gd's own
panel, built by the one dialog component in `src/ui/Dialog.h`: `Ui::confirm`,
`Ui::notice`, `Ui::showHelp`, `Ui::askText` and `Ui::chooseColor`. A dialog built by
hand from `QDialog` calls `Ui::frameDialog`. Where put.gd draws its own window chrome,
the panel has no desktop title bar or frame. It is a raised rounded card with a 4 px
scaled top edge in the accent, warning or danger color, and it moves by its body, like
the sensitive text prompt. Its heading is in the card, because no title bar shows it,
while the window title still names it for window switchers and agents.
`PUTGD_SYSTEM_DECORATIONS=1` gives dialogs the desktop's frame again.

The message dialogs (`Ui::confirm`, `Ui::notice` and `Ui::showHelp`) share one layout:
- **Heading and text.** The heading uses the section title role and the explanation uses
  body text. A one-line confirmation shows its window topic as the heading over the
  question.
- **Glyphs.** An error or warning notice has the alert glyph beside its heading and help
  has the info glyph. A confirmation has none, because its named action says what
  happens.
- **Long explanations.** An explanation taller than the screen allows scrolls inside the
  card, and the card stays within the screen.
- **Text and copying.** The text doesn't take the mouse, so the card moves when dragged
  by it, and Ctrl+C copies the whole message.
- **Buttons.** They sit on the right, the safe choice first and the action last. In a
  confirmation the safe choice is the default, has the focus and is the Escape answer.
- **Placement.** A message dialog opens at its final size. On X11, put.gd centers message
  dialogs and short questions on their parent window. Wayland compositors, and the window
  manager for a desktop-framed dialog, place dialogs themselves.

A short question's action is the default and stays disabled while the text is blank.

File choosers belong to `FileDialog`. Viewer windows (History's preview and QR code, and
a deletion's technical details) keep the desktop frame. `tests/ci/test_themed_dialogs.py`
guards the source:
- it fails on a stock `QMessageBox`, `QInputDialog`, `QColorDialog`, `QErrorMessage`,
  `QProgressDialog` or `QFontDialog` outside the component;
- it fails on a `QDialog` built by hand, in a source and header pair, that is neither
  framed with `Ui::frameDialog` nor marked with a `dialog-frame:` comment saying why.

## Words and actions

How each kind of string is worded is in [interface wording](voice.md).

Use the same canonical action names across menus, help, accessible names and
hotkey settings. One table, `Settings::actionTable()`, holds them with their
order and group for the header, outputs, and help. The tray menu defines its
consolidated depth-1 display order independently of `Settings::actionTable()`
(council 2026-12-06, #2342) and uses concise tray-only labels where needed to
stay within 24 glyphs (`Scroll capture & edit`, `Album from images…`,
`Output: <short mode>`, `Capture delay: none|Ns`, `Show recording (<phase>)`,
`Update: X.Y.Z`, and `Album draft & files` while an unfinished album exists).

| Group | Action ID | Visible action | Header label or menu |
| --- | --- | --- | --- |
| Capture | `region` | Capture region | Capture region by default |
| | `repeat` | Repeat last region | Main capture menu |
| | `window` | Capture window | Capture window |
| | `monitor` | Capture monitor | Capture monitor |
| | `desktop` | Capture desktop | Capture desktop |
| | `scroll` | Capture scrolling region | Capture scrolling region |
| Edit/Record | `edit` | Capture region & edit | Edit, or Capture region & edit when primary |
| | `scrolledit` | Capture scrolling region & edit | Edit menu |
| | `record` | Record screen | Record |
| Copy | `text` | Copy text from region | Copy text |
| | `copyimage` | Copy image from region | Copy text menu |
| | `shorten` | Shorten clipboard link | Files & albums in the tray |
| Upload/Make | `clipboard` | Upload clipboard | Upload |
| | `upload-files` | Upload files… | Upload menu |
| | `album` | Make an album | Album |
| | `album-images` | Make an album from images… | Album menu |

`regionencrypted`, `uploadfiles`, `uploadencrypted`, `album`, and `albumimages`
are shortcut-only actions: they appear in `shortcutOrder()`, Settings → Hotkeys,
the tray's shortcut column, the header's menus/tooltips, and every global
shortcut backend, without changing the tray or header layout, output
lists, or `action.invoke` capture routes.

The tray places its top-level capture, edit, copy, and record actions in one
capture group followed by separators before upload/files, delay/output, and
app/quit.
Settings → Hotkeys groups its 18 rows into four named cards
(`Screen capture`, `Copy to clipboard`, `Upload`, and `Albums`). Output lists leave out `repeat`
(it follows Capture region), `scrolledit` (it follows Capture region & edit),
`text`, `copyimage` and `shorten`. These three copy to the clipboard without an
upload route. [Shorten clipboard link](storage-providers.md#shorten-a-clipboard-link-2792)
also saves the result in History. The words of the
capture output summary and its rows come from one function
(`commandtext::outputSummary`) for the tray (`Output: <short mode>`), the header and its output submenu; a
timing word ("Uploads right away", "Upload when you choose") goes only on a row
it is true for.

Other image sources are **Edit clipboard image** and **Edit an image file…**.
Choosing either must not start a region capture. Keep drag-and-drop, tray,
keyboard, session, CLI and MCP paths working. A visual change does not create
a new upload-file pipeline or change an action ID.

Use sentence case and the actual action instead of generic Yes, OK or Proceed.
An ellipsis means another choice, picker or confirmation is required. Show units
beside values. Confirmation text names the target and consequence; destructive
actions have a named action button, with Cancel as the initial and Escape choice.
Do not display an optimistic success before the operation is accepted, or leave
completed feedback on an unrelated page.

## Feature composition and boundaries

**History.** List is the initial view. Silver keeps the category menu, search,
filters and view switcher above List, Gallery and Filmstrip. Choosing a view
saves its name in `$XDG_STATE_HOME/putgd/history.ini` (normally
`~/.local/state/putgd/history.ini`), where the list's details choice is kept
too. Selection, search and filters stay in
the in-memory session checkpoint. A live checkpoint takes precedence over the
saved view and details choice when the window reopens.

Filmstrip places the current preview above a keyboard-navigable strip of
thumbnails. Space enlarges it in place. Left and Right still move the
selection and Esc returns to the strip. Silver can decode an eligible saved
PNG or JPEG in the background after verifying the bytes against the recorded
SHA-256. A thumbnail fallback is labeled **Stored preview** in Filmstrip.
Browsing never fetches an original from a destination.

All items, Images, Recordings and Other files are content categories.
Other files includes clipboard text and arbitrary files; its aggregate filter
uses the new `history.list` category value `text+other`, matching stored `text`
and `other` rows. All other category values, including `files`, retain exact
matching; no stored category is renamed. Item, Output and Created
describe list columns. The output submenu describes routing for future captures.

Retain list and gallery views, search, filters, paging, multi-selection,
cancelled-item visibility, progress, cancellation, diagnostics and maintenance.
Every stored file has its own row, also when several files were uploaded in one
selection (#2287); only work that has stored no file yet shows as one row for its
whole operation.

The page heading is the category at the 22 px page size (20 px in a narrow
header) with a muted count note beside it: `236 items`, or `12 of 168 items`
while a search or filter narrows the category. The note counts stored files,
plus the ended rows that stored no file (a request that didn't start, a capture
that failed before storing one, a cancelled one while Include cancelled shows it),
never live activity without a file; Include cancelled alone doesn't make it
"of". It is blank while a query
loads and falls back to `12 matching items` when the category total is unknown.
With no filter other than search, the day heading's count and the pager's
"Items 1–7 of 7" count the same matching ended rows (stored files plus matching
ended rows that stored no file), so every number on the page agrees; those
no-file rows sit on the first page, so the page count stays by stored files
(or 1 when only no-file rows match). When a search or filter narrows All items,
the `of N` total is All items including all ended no-file rows; filters other
than search still show and count stored files only.
The Failed uploads shortcut appears when there are failures and space permits.
Failed uploads lists and counts uploads that failed and
uploads whose outcome is unknown, the same ones the tray's Failed uploads row
counts, so the row never opens an empty page. Stored-file totals and day counts
come from one `history.counts` request per change of
the page's files or of the days it shows, never per progress update, and
`HistoryModel` adds the ended no-file rows it counts (`categoryTotals.all` in
`ui.history` includes all ended no-file rows, so it matches the header total).

Rows sit in day sections: a 16 px semibold heading in sentence case (`Today`,
`Yesterday`, `Saturday, November 7`, with the year only when it is not the
current one) and a muted count of that day's items within the query.
Every day after the first has a hairline and 12 px of extra space above it. Work
in progress sorts first under `In progress`; a day that began on the previous
page says `· continued`. The heading of the day at the top of the viewport stays
pinned over its rows, takes no clicks, and keyboard movement never leaves the
current row under it. Failed uploads has no day sections; its time column shows
the date as well.

A wide row reads, left to right: the thumbnail (with a hairline ring in the dark
scheme), the name in Medium weight, and one detail line in the order kind · size
· destination · state. State words are never cut; the destination elides first
and goes rather than shrink below its first word, then the size
goes, and last the kind by the destination's rule, so no stub such as `Re…` is
left. A failure line is body size and names where the upload was going (`Upload to
Proton Drive failed · Connection interrupted`); it wraps rather than elides. An
[album](share-as-one-page.md#history) that was never built reads `Album not shared`, and
its row shows only the cause: the next step ("Select Edit album…") stays in the
inspector's full message, beside the button that takes it.
Right of the text come the row's labelled recovery action (Retry upload, Edit album,
Finish share link, Retry local save, Retry deletion), a right-aligned time column (relative for the last
hour, else the locale's short time; full timestamp in its tooltip) measured from
the widest text it can show, and a slot reserved for copy and more. A row with a
recovery action keeps more visible; hover never moves anything. The keyboard-
current selected row carries a 2 px accent bar. Below 480 px of row
body the time moves into the detail line and the actions collapse to one menu.

The gallery tile caption is the same three lines everywhere: the name on up to
two lines, then the detail line with the time at its right. A failed tile gives
one line to the name and two to the failure, its last line leaving room for the
time. A failure that fits one line whole keeps it, and the time takes the second
line. One that needs more than two lines becomes `Upload failed · Details in ⋯`,
and the time gives up its room whenever that saves the failure a line. A failed album's
tile gives its cause, the first clause of its message, whole across the two lines;
when that doesn't fit, a short cause (`Item 3 changed`, `Item 3 has no copy left`,
`Over the album limit`), else the cause cut at a word with an ellipsis, and
`Details in ⋯` only when less than two words of it fit. The tooltip and accessible
text always keep the whole message. A row of tiles grows together only when no
form fits. Copy link
and more sit on the picture's top-right corner over a scrim, a recovery action on
its lower-left; day sections start new rows of tiles under the same headings.

The pager is one row under the list, a hairline above, grouped at the right 24 px
inside the list's edge: `Items 51–100 of 236`, Previous and Next (Alt+Left and
Alt+Right). It never says `Page 2 of 5`, which would read like a shared
[page](share-as-one-page.md). It is absent on a single page, blank and disabled while
a page loads, and a deletion that empties the last page steps back to it.

After **Save a copy…**, the saved-copy bar (`historySavedCopy`: the saved file
name, **Show in folder**, **Copy path** and dismiss `×`) sits in History's bottom
footer bar with a top hairline instead of floating over inspector controls (#3818).
It dismisses on its own after 10 seconds when idle, pauses while hovered or while
keyboard focus is inside the bar or its buttons (restarting once pointer and focus
leave), and dismisses when History is hidden, such as switching tabs. Dismissing
the bar leaves the saved file on disk.

The details pane always has a title row with the file name (or `3 selected
files`) and a close button; Esc closes it. In the wide list it shows whenever
details are wanted and something is selected; once closed it stays closed
until Enter, a double-click or the header's details toggle asks for it. That
choice survives closing the window and restarting put.gd: `details` in
`history.ini`, beside the chosen view, keeps it. A new install starts with
details wanted. The gallery and the compact window open it on request over the current
selection. With the pane closed and two or more rows selected, the selection bar
replaces the header's heading and tools: `3 selected` at the page size, a note
with size and upload states (and an active search), Copy N links, Make an album
(Add to unfinished album while one exists), Delete from destination…, more and
Clear selection, then the view switch and details toggle; in a narrow header
Delete folds into more first, then Make an album, and Copy links last. History's
header has no draft button. **Album** in the main window header, with its badge,
is the one way back to an unfinished album from every page.

Active filters are 36 px chips under the header, aligned with the heading, at
most two lines: each opens its filter's own editor and has its own remove
button; `+N more` opens the panel of every filter; Clear filters ends the row.
Filter opens the add-filter menu directly. The view switch uses list, grid and filmstrip
glyphs in the shared segmented control; Manage holds history maintenance and
becomes `⋯` in a narrow header, as does Filter's word when the heading would
otherwise need its own row.

Show actions from actual capabilities and receipts:
Copy link requires a valid stored link; editing requires supported retained
image bytes; retry requires the corresponding retained artifact. Remote deletion
and clearing local history are separate operations with exact effects. An empty
history and a search with no matches are different states.

**Destinations and Settings.** Use aligned, scrollable forms and restrained
section dividers. S3, native Backblaze B2 and Proton Drive retain their distinct
fields and capabilities. Fresh configuration does not create a destination.
An editable destination name must remain shrinkable; never set its minimum width
from the entire value. Show its beginning when unfocused, while preserving normal
selection, context-menu copying and editing. Keep help and trailing actions
reachable by moving the action group below the name when needed. Stack credential
actions at narrow widths or enlarged text sizes without adding horizontal scroll.
Settings continue to autosave through the existing revision-checked path;
credentials require explicit Store and never enter configuration, autosave or
view checkpoints. Keep errors, conflicts, draft preservation and reload behavior.

**Image editor.** The image owns the working area. Tool properties live in a
fixed-width, scrollable panel so changing tools or selection does not refit the
canvas under the pointer. Crop, redaction, blur, arrows, shapes, highlights, text,
undo/redo and sanitized export keep their existing behavior. Document information
and actions stay visible at supported sizes. Plain Enter never uploads. See
[the image editor contract](image-editor.md).

**Recording.** The review remains frame-dominant with a compact transport,
timeline, trim and mask controls. Keep every mask lane and the existing timing
model. Labels and placement instructions over video need a contrasting backdrop;
mask outlines must remain visible over both pale and dark frame content,
independently of the app theme. The preview is silent; video export retains
recorded system audio where the format supports it. Save a copy… exports locally;
only explicit Upload enters the shared pipeline. The recording bar names Start
recording and Stop recording and exposes its actual state. See
[the recording contract](recording.md).

## Verification and evidence

Test shared control behavior and actual workflows rather than snapshotting copy
or duplicating token declarations. Preserve the existing minimum-size,
frame-share, canvas-stability, popup, hotkey, autosave and privacy regression
gates. Button centering checks must isolate label/icon ink rather than count
rounded-corner background pixels. A large-text check must verify that the text
is still enlarged after window construction.

Review both themes, narrow windows, long labels, 150% text and fractional DPR.
Include keyboard focus, menus, confirmations, disabled checked controls and live
theme changes. Check recording review's fit with its actual desktop decorations
on each native session, while retaining the existing image-area share gates.
Offscreen geometry alone cannot establish decorated desktop fit.

The synthetic UI catalog and widget tests establish design and widget behavior only.
Production acceptance needs the exact source/build on the declared desktops,
saved visuals, functional and memory evidence, and cleanup receipts under the
[acceptance matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md) and [Kubernetes lab guide](https://github.com/putgd/lab/blob/main/docs/bug-checks.md).
Prototype evidence never establishes production or release acceptance. Retain
failures and the corrected attempts under the [evidence retention rules](https://github.com/putgd/test-harness/blob/trunk/docs/testing/evidence-retention.md).
The [2026-10-26 feasibility receipt](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-26-graphite-design-feasibility.md)
records the prototype's exact scope, identities, results and preserved failures.
The separate [production review](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-26-graphite-production/README.md)
records the implemented screens, package identities, desktop workflows, memory
measurements and remaining limitations for code PR #596.

The previous blue design notes remain in [design.md](../history/design.md); the earlier
redesign experiment remains [a historical record](../history/ui-redesign-experiment.md).
Those records, the 2026-10-26 receipts and other dated evidence keep the names
they were written with: Graphite, `Graphite.h`, `VisualStyle`, `RedesignTheme`
and `putgd-redesign-preview` became `putgd::Ui` (`Ui.h`), `Ui::styleWindow` and
`putgd-ui-catalog` on 2026-10-29.
