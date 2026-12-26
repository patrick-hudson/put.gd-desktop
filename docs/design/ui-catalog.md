# UI catalog

`putgd-ui-catalog` (`tests/gui/ui_catalog.cpp`) renders every window, menu,
dialog, editor, review and overlay state from synthetic data, one PNG per
state, plus a `<state>.controls.json` inventory per capture and a
`manifest.json`. The Ubuntu 26.04 CI leg keeps one complete dark render for
human inspection, the surface map and exact-build nightly desktop admission.
There is no pixel-comparison gate or committed reference-image set. The catalog
is synthetic: it proves design and widget behaviour, not desktop support
(see [the visual language](visual-language.md)).

An inventory row for a field carries its `echo` mode, and `sensitive: true` when the
field is masked or its widget sets the `putgdSensitive` property (a body text kept
secret, #1361). The surface driver's secret-control gate counts such a row beside the
controls whose names match its pattern, and compares every capture with
the [harness pin](https://github.com/putgd/test-harness/blob/trunk/tools/lab/surface_driver/secret-states.json).
If a new sensitive control appears in a capture, review the exact build's
`ui-catalog` artifact from nightly or release CI. Regenerating the pin requires
an isolated container with that catalog and a harness checkout. Inside it, run
`python3 -m tools.lab.surface_driver.gate write-pin CATALOG` from the harness root.
Coordinate the harness change with the product change. While product CI also
checks its own copy, update that copy in the same product commit.

## Running it

These commands run inside a build container with synthetic data.
The [available lab jobs](https://github.com/putgd/lab/blob/main/docs/workloads.md)
render a private catalog during branch checks. They do not export that directory
or provide a standalone job to regenerate the pin.

```sh
QT_QPA_PLATFORM=offscreen putgd-ui-catalog OUTPUT_DIR      # dark
PUTGD_CATALOG_THEME=light QT_QPA_PLATFORM=offscreen putgd-ui-catalog OUTPUT_DIR
```

`PUTGD_CATALOG_RECORD_ONLY` and `PUTGD_CATALOG_EDITOR_ONLY` limit the run;
`PUTGD_TEXT_SCALE=1.5` renders at 150% text. `PUTGD_CATALOG_HANDSHAKE` is the
native capture mode for the lab drivers. A restricted, native or skipping run
is never a complete CI render: `manifest.json` records its `scope`, every image
it wrote and any `skippedCaptures`.

## The render-only test

With `-DPUTGD_UI_CATALOG_RENDER=ON` (the Ubuntu 26.04 CI leg only), CTest
registers six shard tests, `ui_catalog_render_1` to `_6`, and `ui_catalog_render`,
which needs them (a CTest fixture). Each runs `tools/ci/check_catalog_render.py`,
which renders offscreen and keeps the catalog's own checks (stepper sizes,
review footers, state waits, no source reads). A nonzero renderer exit,
unreadable manifest, restricted or native run, skipped capture, empty image
inventory or missing listed image fails the check.

The shards render in parallel, each into `build/dev/ui-catalog/shards/N`, and
`ui_catalog_render` merges them (`putgd-ui-catalog --merge`) into
`build/dev/ui-catalog/dark`: the same files and the same `manifest.json`, byte
for byte, as one unsharded run, apart from `catalog-check.json`. The merge
moves the shards' files rather than copying them, so running it again needs the
shards again; CTest reruns all six with it, as the fixture requires. The surface map and secret-control gate check
that directory afterwards. CI uploads it as `ui-catalog` with missing files
treated as an error; the nightly desktop checker downloads the exact-build
artifact for live gate admission. `catalog-check.json` records render status
and timing; the merged report records each shard's time.

### Shards

`PUTGD_CATALOG_PARTS` names the parts a run keeps, in catalog order: `main-1`,
`main-2` and `main-3` (the main window's states), `pages` (the 68-item History),
`editor`, `review` (recording review, control bars, overlays and the Proton
recovery window), `about`, `widths` and `large-text`. `cmake/TestsGui.cmake`
lists the shards: `main-1`, `main-2`, `main-3`, `pages,editor`,
`review,large-text` and `about,widths`. Without the variable, one run renders
everything.

- Every shard builds the same session and main window first.
- A shard keeping any main part runs all three, since each starts from the
  state the one before leaves. A state it doesn't keep makes the capture's
  changes (focus, scroll pose, busy phase) without its waits. It writes the
  other files to a folder it discards.
- Only the shard keeping `main-1` has the fixed data folder. A state whose shown
  widgets hold the folder's path in their text (labels, fields, buttons, the
  current choice, visible rows) belongs to that shard, and the others use
  folders of their own. A shard without the fixed folder fails if a state it
  keeps outside the main parts holds its own path, or a main-window capture
  holds it once the capture has settled, so such a state moves to a main part
  or waits until it settles. The check reads widget text, not pixels: a path
  drawn some other way is the comparison's to catch.
- The merge checks that shards rendering the same part saw the same captures in
  it, that every capture of every part is kept by exactly one shard, and that no
  two shards wrote the same file. It writes the manifest as one run would.

Skipped captures don't wait, so a state that worked only because the capture
before it waited fails or differs in a shard. Wait for the condition the state
needs (`tests/fixtures/Waits.h`). Before adding a state, render the catalog
sharded and unsharded and compare the two folders, leaving out
`catalog-check.json`, which holds timings.

On k72 (2026-11-29) one unsharded run took 229 s, and the original five shards
(the fifth then `review,about,large-text`) 70, 71, 74, 54 and 35 s side by side,
using about 1.4 cores together. On 2026-12-01 a sixth shard took the window-width
renders and `about` moved into it; that `about,widths` shard took 102 s on k72 on
2026-12-02, as `cmake/TestsGui.cmake` records. The shards
stay out of the `cpu` pool. A failed shard leaves `ui_catalog_render` unrun, and
`tools/ci/ctest_retry.py` reruns it with the shard's retry.

### Reproducible renders

The checker and catalog retain stable synthetic inputs for inspection:

- **Clock:** libfaketime stops the wall clock at 2026-06-15 12:00:00 UTC
  (monotonic time runs, so Qt timers work).
- **Paths:** the catalog's data folders are `/tmp/putgd-catalog-<variant>`,
  under a lock, because Settings shows them.
- **Build identity:** the catalog links `tests/gui/catalog_build_identity.cpp`,
  a fixed version, instead of the commit's.
- **Captures:** `steadyGrab()` waits for History's thumbnails, draws the busy
  indicator at a fixed phase with a steady text cursor, and grabs until two
  frames 150 ms apart are identical. `reveal()` scrolls from the top once
  pending layout settles.

## History states

The stock catalog fixture has eight History items. A second seeded history of 68
images over six days, with two failed uploads, renders the states that need
several pages and days: `history-pages` (heading with its count, sidebar counts,
day sections and the pager), `history-pinned-day` (a pinned day heading),
`history-details-closed` (the pane closed with a selection), `history-selection-header`
(the selection bar in the header), `history-page-continued` (page 2 starting
with a `· continued` day), `history-filter-chips` and `history-filter-chips-more`
(one line, and two lines with `+N more` in the 1060 × 680 window) and
`history-gallery-days` (gallery captions and day sections). `history-in-progress`
shows the `In progress` section; `47-history-filtering` the blank count while a
query loads and `43-history-no-matches` the `0 of N items` note.

## Album states

The [album](share-as-one-page.md) window renders from fixed draft answers, not a live
resident: `page-composer` (three captioned items with a title, To and Encrypt), `page-composer-empty`
(the empty state's text with **Add images…** and **Open History**), `page-composer-adding` ("Adding 4
images…" while an add of images from this computer is under way), `page-composer-unfinished` (an
unfinished album from Edit as new album with two images from this computer: the quiet line "Unfinished
album · not shared yet · from Reset a destination", **Add images…** in the header and an add's
left-out files, one `not_image` and one `over_size_limit`),
`page-composer-untested` and `page-composer-check-failed` (the destination's reasons and Open
Destinations), `page-composer-over-limit`, `page-composer-problems` (rows with no copy left),
`page-composer-encrypted-note` (items uploaded encrypted on a plain page),
`page-composer-custom-uploader` (no deletion URL) and `page-composer-theme-switched`. Each composer sizes
itself in a 1080p screen's free area (1920 × 1040), since the offscreen screen is 800 × 600:
`page-composer-items-1`, `-6` and `-20` show the size it opens at for that many items, each also
`-narrow` (its minimum width), and again at text ×1.5 (`page-composer-items-N[-narrow]-large-text`)
(#2288). History's album
states are `history-page-row`, `history-page-gallery` (the `page-stack` badge), `history-page-inspector`
(the items with their captions), `history-page-failed`, `history-page-unavailable` (an item that can't
go in an album), `history-page-add-to-draft` (Add to unfinished album), and the deletion confirmations `history-page-delete-confirmation`,
`history-page-delete-batch`, `history-page-item-delete-confirmation` and
`history-page-item-delete-two-pages`.

## Hotkeys states

In addition to `06-settings-shortcuts` (the four named groups in two columns with
set and unset keycaps), the catalog renders `06a-settings-shortcuts-states`
(conflicts, desktop-changed keys with Restore, pending/unavailable rows, and the
status slot), `06b-settings-shortcuts-unavailable` (the whole-page unavailable
banner on sessions without global shortcuts), and
`06c-settings-shortcuts-recording` (the active keycap recording state and paused
holder line).

## Window widths

The `widths` part renders every main-window page at four window sizes, 1060 × 680
(compact; the main window's minimum is 620 × 560, #3819), 1440 × 880 (the default),
1920 × 1080 and 2560 × 1440: History's
list, gallery and gallery with details, Destinations (Proton Drive, and the
longer S3 form as `destinations-s3-*`), and each Settings page
(`settings-hotkeys-1920` and the like). It runs the catalog twice more as child
processes, like `large-text`, so the images come from a fresh window whichever
shard runs them: once at the default text size into `widths/` and once at 150%
text into `widths-large-text/`. Each folder's `responsive-measurements.json`
records, per state, the Settings and Destinations content column (its width,
how many columns its sections and the Hotkeys groups use, and its stacked rows),
the visible History list and details pane, and every visible word-wrapping
label without a line break of its own that wraps, with its one-line width, and
each visible widget that ends more than a pixel past the right edge of the
nearest scroll area's viewport it sits in. Any such widget fails the run
(#2258). That is the one kind of cut-off the sweep checks: a widget's right edge
past the viewport it scrolls in. The
Error log has no content column to record; `settings-errors-details-*` shows a
selected entry's details and next steps at each size. The rules
these show are in [the visual language](visual-language.md#responsive-layout).

## Tray and command band

`tray-native-layout.txt` is the native (dbusmenu) tray menu as text, from the
table both trays read (`src/ui/TrayMenu.cpp`), in thirteen states: idle, uploading,
several uploads, failure, recording, update, mixed outputs with a long
destination name, a delay set (hotkeys at once, and hotkeys waiting), the
encrypted entries shown (Capture region (encrypted) and Upload encrypted files…),
an unfinished album of 4 items ("Continue album (4)" under "Album draft & files"), one with a
typed title only ("Continue album"), and everything at once (with both
encrypted entries and a 1-item album). Idle has 16 top-level rows in 4 groups
(16 with encrypted entries shown, 21 worst-case), with depth-1 submenus for
`Other captures`, `Edit image`, `Copy from region`, `Files & albums`, `Capture delay`,
and `Output`. The file ends with the
same menu as Omarchy's tray card shows it (its quickshell card: a monospace font, 24 glyphs to a row
and no shortcut column) across idle, recording, update, delay, encrypted, the two unfinished-album
states, and everything at once: each row with its length out of
24, a longer row cut to 23 characters and "…", and a `cut:` list naming every cut row (`none` when
nothing is cut; every top-level row fits within 24 glyphs). It is catalog output for review, never a failing check. Hidden rows are left out, `[…]` marks a disabled row and
`#n` its native menu ID. The `00-tray-*` captures are the Qt fallback menu, including
the `Other captures`, `Edit image`, `Copy from region`, `Files & albums`, and `Output` submenus.

The command band renders at 1,320 px (`80-command-band-1320`), at the default
1,440 px (`80a-command-band-1440`, two rows) and at 1,060 × 680 (`81-command-band-1060`),
and at 1,440 px with the unfinished album's badge (`80b-command-band-album-badge`, 4
items, and `80c-command-band-album-typed`, "•" for a typed title only, both set
through a whole `ui.snapshot`). `command-band-measurements.json` gives each state's
window and minimum size, the band's size, whether it wrapped, its buttons, the
History rows left whole, and `widths`: `oneRow` (the width one row needs),
`widestGroup` (the widest group with the band's margins, which sets the minimum),
`rows` (how many rows the band takes) and `groups` (each group's width). Before
#2300 `widths` held `oneRow`, `twoRows`, `firstRow` and `secondRow`. A second run of
the catalog with `PUTGD_TEXT_SCALE=1.5` and `PUTGD_CATALOG_BAR_ONLY=1` writes its
enlarged-text states to `large-text/`, since the text scale is read once per process:
the command band pair at 1,440 and 1,060 px (`82-command-band-large-text`,
`83-command-band-large-text-narrow`, measured in `command-band-measurements-large-text.json`;
whole groups wrap to three rows at 1,060 px), the sensitive text prompt
(`70e-sensitive-prompt-large-text`), the Capture, Save & share and Text pages at
the default and compact (1060 × 680) window sizes (`settings-capture-large-text`,
`settings-save-share-large-text`, `settings-text-redaction-large-text`, each also
with `-compact`), the sensitive text kinds and the no-output warning at the compact
size (`settings-sensitive-kinds-large-text-compact`,
`settings-no-output-large-text-compact`), and
`01a-history-preview-focus-large-text`. The default window is compact at
enlarged text, so History details open over the list.
Every ▾ menu renders open: `84-capture-region-menu` (Capture region),
`84b-capture-edit-menu` (Capture region & edit), `84c-copy-text-menu` (Copy text),
`84d-upload-clipboard-menu` (Upload clipboard) and `84e-album-menu` (Make an album).
`85-command-band-delay-set` and `86-capture-delay-menu` show the status band's
capture delay set and open.

The History preview-focus states (`01a-history-preview-focus`,
`10a-history-compact-preview-focus` and the enlarged-text one) reach the preview
from the keyboard, as a user does. Once the window is active, focus starts on
the details' Back to list button when it shows (details open over the list) and
on Close otherwise. From Back, Tab moves on to Close, then exactly one Tab from
Close must land on the preview. Focusing the preview directly in code, instead
of testing that Tab, would hide a broken Tab order.

## Reviewing a UI change

Inspect the published `ui-catalog` artifact when changing the UI. Moved,
clipped or recoloured controls no longer fail an automatic pixel comparison;
human review of the rendered states is required. There is no reference-update
command or regeneration commit. A failed render must be fixed before the
surface map and nightly consumers can use the catalog.

A new catalog state must be deterministic: use `save()`/`steadyGrab()`, wait
for the settled state through `tests/fixtures/Waits.h` rather than a fixed
delay, and never show the real clock, a temporary path or the build version.
Render it twice before adding it.
