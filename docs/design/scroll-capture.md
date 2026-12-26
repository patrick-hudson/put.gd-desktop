# Scrolling capture

A scrolling capture takes one tall PNG of content that is longer than the screen. You
select a region over scrollable content, and the capture follows the content as it moves,
frame by frame, whoever moves it: you (wheel, touchpad, keys, scrollbar) or put.gd
(**Auto-scroll**, which turns the mouse wheel for you). The image goes down the same route
as a region capture. It is [#1376](https://github.com/putgd/put.gd-desktop/issues/1376),
rebuilt in [#1515](https://github.com/putgd/put.gd-desktop/issues/1515). The
user's view is in the [user guide](../user/user-guide.md#capture-a-scrolling-region); this
page is the contract.

It never asks the application how long its content is. Only `end_of_content` says that
put.gd itself scrolled to the end of the page and could place every frame on the way. A
capture you finish yourself is the page as far as you scrolled it.

## Workflow

1. **Start.** The tray's **Capture scrolling region**, the main window's button, the
   `scroll` hotkey (unbound by default), `action.invoke {"action":"scroll"}` or the MCP
   `perform_action`. **Capture scrolling region & edit** (#2183: the tray, the Capture region
   & edit ▾ menu, the `scrolledit` hotkey, unbound by default, or `action.invoke
   {"action":"scrolledit"}`) and `editor.open {"source":"scroll"}` do the same and open
   the result in the [editor](image-editor.md) instead of sending it on.
2. **Select.** The recording region selector opens, live as for a recording. The ring sits
   just outside the rectangle. The bar sits beside the rectangle, or inside its bottom-right
   corner when there is no room beside it ([the bar](#the-bar)).
3. **Capture.** It starts after the drag and waits for you to scroll: the bar says
   **Scroll the page**. Nothing is injected. **Auto-scroll** on the bar hands the wheel to
   put.gd and takes it back; **Start with auto-scroll** in Settings
   (`preferences.scrollCaptureAutoScroll`, off by default) starts with it on. Moving the
   mouse pauses auto-scroll, and the capture follows you from there.
4. **End.** **Done** (the bar's button, the capture's own hotkey again, `scroll` or
   `scrolledit`, Esc on X11,
   `scroll.stop`), auto-scroll at the end of the page, the height cap, or ten minutes with
   nothing to follow. Done keeps the image; **Cancel** discards it.
5. **Result.** One PNG, routed by the `scroll` action's output like a region capture
   (local copy, upload, History, link copy). Through the editor, by the `edit` action's. A
   result over the editor's 24 MP admission opens the editor's
   [Too large to edit](image-editor.md#too-large-to-edit) panel instead.

One scroll session exists at a time. It excludes recording, the editor and any other
selection: `scroll_active` for a request that arrives during one (the record action,
`recording.prepare`, a screenshot), and `recording_active`, `editor_active` or
`busy_selecting` for a scroll request during those. A second invoke of the same action while one is
capturing is Done. The other scrolling action answers `scroll_active` and leaves it running. Installing an update is refused while a capture runs.

## Process boundary

Scroll capture is a second session kind of `putgd-record`. The helper already has region
selection, the ring, bar placement, prompt-free frame streams and the staging discipline
of a recording on every desktop; a scroll session replaces the encoder with the tracker.
Frames never leave the helper and the tall raster never enters the resident. A build
without `PUTGD_RECORDING` has no scroll capture: `scroll_unavailable`, reason
`recording_helper_missing`.

| Part | Source | Role |
| --- | --- | --- |
| `ScrollCaptureService` | `src/app/ScrollCaptureService.*` | The resident's session: states preparing, selecting, ready, capturing, finishing, then done, failed or cancelled. Commits the operation to the journal before any frame is read, validates and admits the result, keeps the last 32 results inspectable |
| `ScrollBackend` | `src/app/ScrollBackend.h` | The seam, and the only thing the service knows; tests inject a fake |
| `ScrollHelperBackend` | `src/app/ScrollHelperBackend.*` | The production backend: one `putgd-record` per session over the private control framing, as `RecordingHelperBackend` does |
| `ScrollCapture` | `src/record/ScrollCapture.*` | The helper's session: selector, ring, bar, frame tap, injector, the pointer's rest and watch (#1514), worker thread, spool and PNG |
| `ScrollSession` | `src/record/ScrollSession.*` | The loop: every frame to the tracker, the two drivers, the way to the top, the end of the page, the idle bound. Standard library only, so the same loop runs against a synthetic application in tests |
| `ScrollTracker` | `src/core/ScrollTracker.*` | The matching engine ([below](#the-tracker)) |
| `MovingScreen` | `src/core/MovingScreen.*` | Whether a playing video fills the capture's first screen ([below](#a-video-over-the-first-screen)). It only reads the frames; no place depends on it |
| `SpoolCanvas` | `src/record/ScrollSpool.*` | The image on disk, with room at both ends |
| `FrameTap` | `src/record/FrameTap.*`, `src/record/PipeWireSource.*` | Source (no-sync `putgdpipewiresrc` on PipeWire) into `videoconvert ! video/x-raw,format=BGRx ! appsink`; no `videorate`, no `videoscale` |

The contract in `ScrollBackend.h`:

- `capabilities()` is `{available, reason?, injector, frames, maxHeight}`, and from the
  helper also `message?` and `selection` (`helper`, `shell` or `none`: who selects the
  region on this desktop). `reason` is `recording_helper_missing`, `injection_unavailable`,
  `frame_source_unavailable` or `region_unavailable`, or while the first probe
  (`putgd-record --scroll-capabilities`, which opens no source and sends no input) has not
  answered, `scroll_not_probed`, `scroll_probe_pending`, `scroll_probe_failed` or
  `scroll_probe_timeout`. Those four are transient: ask again, and do not show them as a
  permanent failure. Explicit commands retry immediately after a probe timeout or failure;
  passive capability checks respect the one-minute cache so status polling cannot loop. With
  `selection: none` the probe is not `available`: its reason is `region_unavailable`, and
  the helper's `prepare` and the resident's `scroll.prepare` refuse with it whether or not
  they name a `rect` (see [known limits](#known-limits)). Auto-scroll needs the injector;
  a desktop without one has no scrolling capture at all, so both drivers are there or
  neither.
- `prepare {rect?, maxHeight, maxPixels, fromTop, autoStart, selection, driver,
  finishKey?}` then `select {rect}`, `start`, `autoScroll {on}`, `stop`, `cancel` and
  `overlay {visible, rect?, inside?}`. `driver` is `user` or `putgd`: who turns the page
  at the start. `pause` and `resume` are `autoScroll` off and on (their names from #1514).
  `finishKey` is the key the bar names. Replies come only once the helper reached the
  state. `stop` is Done and keeps the image, and its reply is the object a later
  `scroll.inspect` returns. `cancel` is accepted while a `start` or `stop` is pending (it
  is never `scroll_busy`); a `start` or `stop` waiting for the helper then ends with the
  session. Once a `cancel` is on its way it decides the end: see
  [Done and Cancel](#output-and-limits).
- Events, each with the session id: `selected {rect}`; `progress {state, driver, paused,
  pausedBy?, lostBy?, autoScrollAvailable, height, placed, skipped, steps, pixelsPerNotch}`;
  `finished` with the [result](#results-and-end-reasons); `cancelled`; `failed {error}`. After `finished`,
  `cancelled` or `failed` the helper injects nothing more for that id.
- Deadlines: 30 s for the capability probe, 10 s for the helper to start, 15 s per command,
  30 s for `stop`. A capture
  has no time limit of its own; [the idle bound](#output-and-limits) ends one nobody
  touches. A missed deadline is `scroll_helper_failed` with the check (`start_timeout`,
  `command_timeout`); a helper that dies, answers out of order or floods stderr is the
  same code (`exited`, `crashed`, `protocol`, `build`). A session client waits 15 s past
  those deadlines, so the resident's own answer arrives (70 s for `scroll.prepare` and
  `action.invoke`, 45 s for `scroll.capabilities` and `scroll.stop`, 40 s for the other
  `scroll.*` methods).

On GNOME the Shell extension selects the region and draws the ring, and the resident
places the bar through it (`ScrollShell`, a `RecordingShell` of the scroll session). The
Shell puts it below or above the rectangle, on another monitor, or inside the rectangle's
bottom-right corner; the resident sends the helper `overlay {visible: true, rect, inside}`
and the helper keeps an inside bar's rows out of the image. The ring and the beat pixel
are Shell actors that take no input. The bar never takes the keyboard.

put.gd's own notifications stay out of the picture. When a session is accepted the
resident closes those on screen and holds back new ones until the session ends: in-flight
notifications whose server reply has not come yet, the file-manager notice and Qt's
fallback balloon (the tray icon is hidden and shown again to remove it). It delays the
first frame until the server has reported the old ones closed (at the latest about 1.7 s)
and the hold on the start is bounded (5 s). A notice that cannot be closed, after the
close was retried twice, fails the preparation with `notification_close_failed`; nothing
is captured.
On Omarchy's quickshell notification server a closed card stays on screen, so the resident
also asks the shell to dismiss it by summary with `qs ipc --pid <server> call
notifications dismiss <summary>`, run with the server's own `XDG_RUNTIME_DIR`. A
notification of another application is not detected: see [known limits](#known-limits).

## Frames

The frame stream is the recording helper's own, with the cursor hidden and no resampling.
The portal screen cast is never used: without the native stream the feature is
unavailable. Every frame goes to the tracker as it arrives; the tap keeps only the
newest, so a frame the loop had no time for is dropped, never queued.

| Desktop | Stream | Cursor and scale |
| --- | --- | --- |
| X11 (Cinnamon) | `ximagesrc` on the region | `show-pointer=false` |
| GNOME | Mutter `RecordArea` in a screen cast linked to a RemoteDesktop session | `cursor-mode` 0. The Shell shows its screen-sharing indicator while it runs; ending the session from it is Stop. The extension repaints one transparent pixel of the area every 40 ms (`beat`), because Mutter's area stream sends a frame only for damage inside it |
| Plasma | KWin `zkde_screencast_unstable_v1` `stream_region` | pointer hidden, at the output's scale (from protocol version 5 scale 0 lets KWin pick). A 1×1 layer surface commits every 30 ms while frames are read, because KWin drops an isolated repaint |
| Budgie (labwc), Hyprland | `ext-image-copy-capture-v1` through `appsrc` and `videocrop` | session created without `paint_cursors`. On the Omarchy lab guest Hyprland still composited a software cursor into every copy |

PipeWire scroll streams use the shared private no-sync `putgdpipewiresrc` subclass
(`src/record/PipeWireSource.*`, shared with `RecordingPipeline`, #86) whose
`GstBaseSrc::get_times` returns `GST_CLOCK_TIME_NONE`. `FrameTap` pulls frames with
`appsink sync=false` and stamps arrival times from `FrameTap::nowMs()`, so nothing in
the scrolling pipeline reads GStreamer buffer timestamps. Skipping `GstBaseSrc`'s live
clock sync prevents a stale initial presentation timestamp — such as KWin 6.3.6's
`RegionScreenCastSource` stamping `lastPresentationTimestamp()` after the output sat
idle before the capture started — from locking a positive sync offset and sleeping the
streaming thread on later fresh frames while KWin's four-buffer pool fills (three
circulating buffers plus one held in `last_buffer`), which otherwise delivered frames in
bursts of three separated by the idle gap ([#3655](https://github.com/putgd/put.gd-desktop/issues/3655)).

Frames per second while a person scrolls, from the helper's log line `scroll: source N
frames in M ms` (the tracker takes 2 to 7 ms a frame at 1900 × 950 on the slowest
builders; at 60 frames a second a busy stretch can still fall behind, and X11 then drops to 30,
below):

| Desktop | Measured while a person scrolled |
| --- | --- |
| Plasma 6.8.2 (KWin's region stream with the heartbeat) | 18 to 26 frames a second on long pages, 23 at the median (aurora-amd, Chrome, 2026-11-14); the loop took every frame the stream delivered |
| Cinnamon X11 (`ximagesrc`, 60 a second, 30 after a fallback) | 54 to 60 frames a second at 1920 × 922 (m74, Firefox 158, 2026-11-25); 28 to 30 before #2064 |
| GNOME (Mutter's area stream with the 40 ms beat), Hyprland and Budgie (`ext-image-copy-capture`, on damage) | measured by the acceptance round from the CI packages; the helper's log line says it |

The X11 source grabs at a fixed rate, so it is the one source whose rate is chosen. It asks
for 60 frames a second: between two frames a page under a person's wheel moves half as far, and
fewer of them are lost (#2064). While the session reads, the frame tap judges windows of at least
one second: the source is slow when it sent at a rate under 48 frames a second (four fifths of what
was asked), the loop when at least a quarter of the frames that came were replaced unread. After two slow seconds in a row it restarts `ximagesrc` at 30 for the rest of the
capture and never goes back up. On m74 at 1920 × 922 the helper used 60 to 74% of a core at 60
frames a second (43 to 55% at 30) and Xorg 15 to 17% (10 to 12%); peak memory was comparable (378
to 650 MiB against 362 to 645). On a 3840 × 2160 Xvfb the tracker cannot take 60 frames a second,
and the tap went down to 30 after two seconds, at the same cost as a capture that asked for 30. In
the recheck of the final change at 1920 × 922, one brisk Stack Overflow capture fell back too (the
loop missed 31% of the frames); the other seven stayed at 60. The result's `stats.sourceRate` says
what was asked, what ran at the end, what was delivered and why it went down. Its `atAsked` says how
the tap's three threads fared while the source ran at the rate asked for: the loop, the grab
(`ximagesrc`) and the copy (the conversion and the copy into the mailbox, after the queue). For each it
gives the CPU time a frame and how long the thread was ready to run but waited for a CPU (the
kernel's `/proc/thread-self/schedstat`). Long waits with work that fits a frame interval mean a busy
host; work over a frame interval means the capture's own work is too heavy for 60 (#2099). When the
source goes down, `fallbackWindows` gives the same numbers over the two one-second pace windows that
made it go down, so a slowdown in those windows is not averaged away by the time before them. The
grab and copy threads only check a flag while nothing is measured. Their times are kept apart from
the mailbox, so a grab never waits on a frame copy. While the load is measured, the copy's time for
a frame is noted before the frame is published, so a loop that takes it, whether it was notified
or not, counts it in the window it closes.

The frame size is the logical rectangle at the output's scale. Lab runs at 125% on Plasma
and GNOME and at 150% on Cinnamon X11 gave exact images; a compositor that resamples a
client's buffer would not.

When auto-scroll is selected at the start, the pointer moves to its rest place before the first frame.

## The tracker

`putgd::scroll::ScrollTracker` (`src/core/ScrollTracker.h`, the interface and every rule;
[#1527](https://github.com/putgd/put.gd-desktop/pull/1527), the results on 160
real frame sequences) works out how far the content moved since the last frame it placed,
up or down, and composes the page into a canvas the helper owns. In brief:

- Rows are compared by brightness in column bands, with a tolerance, searched outward
  from the offset it expects (the last movement, or auto-scroll's hint).
- At a fractional scale a line of text can be 22.5 px high. Kate and Konsole draw each line on
  whole pixels, so after an odd number of lines half of the lines moved a pixel further than
  the others, and no single offset fits the frame
  ([#2832](https://github.com/putgd/put.gd-desktop/issues/2832)); Dolphin's animated icon view
  can similarly round icons and filename labels 1 px apart
  ([#3447](https://github.com/putgd/put.gd-desktop/issues/3447)). Before it searches for
  an offset, `unevenLines()` (`src/core/UnevenLines.h`) therefore checks whether two neighbouring offsets
  explain the frame together: they must account for at least 90% of the rows that show something,
  neither alone for 95%, they must change from one to the other at least three times, and no other
  place may come within 15% (`kClear`) — except when the two offsets explain at least 99% of shown
  rows (`kExact`), in which case any rival (such as one at a repeating row pitch) no longer blocks
  the pair if its share is at least 5 percentage points below the pair's (`kEach`) and it leaves at
  least 8 rows unexplained (`kEachRows`). Non-zero steps shorter than `kLineRows`
  (8 px) require that same 99% bar, while a settle at rest (`0`/`+1` or `-1`/`0`) is always
  refused. Then the frame's lines are put back on the rows they have in the last
  placed frame: a row between two lines is repeated or left out, and what stands still (a header,
  a side bar, a scroll bar) stays where it is. What lies under put.gd's own bar, in this frame or
  the last placed one, counts for nothing. The rest of the tracker sees a frame that moved by
  one offset. The last placed frame was straightened the same way, so the half pixels can't add
  up over a long page. Where one offset explains the frame, it is left alone.
- On a page with alternating row stripes, a stripe's edge can line up with the flat inside
  of another stripe of the same colour and outvote the text that really moved, causing
  duplicated, skipped or misplaced rows
  ([#2704](https://github.com/putgd/put.gd-desktop/issues/2704),
  [#2705](https://github.com/putgd/put.gd-desktop/issues/2705)). So when a band
  matches but has vertical texture in only one of the two pictures, the tracker also looks
  at the rows right above and below it in the overlap. Between two frames, if either frame
  left a neighbour out of the vote because it stood still, is pinned, or (in the reference
  frame) was marked as changing content such as a playing video, and that neighbour differs
  beyond the tolerance, the match is unconfirmed; against the saved image, the same check
  uses the incoming frame's vote mask whenever the saved neighbour holds valid data.
- Before choosing which moving layer is the page, the tracker filters unconfirmed stripe
  matches. When a candidate has at least 75% of its kept matches confirmed,
  candidates below 50% are marked unaccepted and dropped. When fewer than half of the
  compared textured cells stood still (`stillFallback`, 0.50), every decision pass (initial
  pair search, dynamic retries, narrow-overlap fallback, saved-image lookup and
  lost-recovery pair check) marks candidates below 50% confirmed as unaccepted and drops
  them (and whole-overlap rescue skips them too); if a strong phantom meeting `acceptBands`
  and `minArea` was among them, weaker aliases below `acceptBands` (accepted only via
  `acceptBandsWithCells`) are marked unaccepted and dropped too, returning `NoMatch` if
  nothing remains. Marking dropped candidates unaccepted also prevents rejected phantoms
  from re-entering later checks such as unhinted reverse-jump overrides (which additionally
  require `acceptBands` on kept bands,
  [#2733](https://github.com/putgd/put.gd-desktop/issues/2733)). As a result, if
  scrolling text is redrawn strongly enough to fall below `acceptBands` while a strong
  phantom is also present, that frame is skipped rather than misplaced unless a later
  lookup finds a confirmed match.
- With a driver hint, a far candidate is confirmed when its `edgeKept` is at least 0.75, its
  `cellsKept` at least `recoverCells` and its row `coverage` at least `minRowCoverage`. A
  hinted frame fails as explicit `NoMatch` when nothing near the hint was accepted, a
  near-hint candidate that leaves less than half a frame in common was refused for too few
  rows, and the accepted candidates away from the hint are all unconfirmed. Without an
  accepted far candidate, the last-lines rule below still applies.
- Once the hint has moved more than half a frame, a pick away from the hint needs the same
  confirmation, unless the whole frame agrees with it. The pair match is refused before
  the image check, so it marks nothing dynamic and anchors nothing; the saved-image search
  still runs, and its pick is checked the same way. Such a frame does not become the
  previous-frame anchor, whether it is skipped or looks still at the last position.
  Repeated sparse frames therefore cannot turn a weak stripe alias into a later silent
  placement, while a confirmed step that ran ahead of the hint or lagged behind it (smooth
  scrolling shows part of a step first) still places
  ([#2708](https://github.com/putgd/put.gd-desktop/issues/2708)).
- To choose the page's layer, the tracker first guards exact moving-layer matches: when a
  candidate moves at least half of the overlap's shown tiles (`area >= 0.50`) with little
  else moving (`other < secondLayer`, 0.20), at least 99% kept-band agreement
  (`bandsKept >= 0.99`) and at least 99% kept-cell agreement (`cellsKept >= 0.99`), rivals
  moving in mostly the same columns whose whole-overlap cell agreement is no higher
  (`c.cells <= ex.cells`) and whose kept-cell or kept-band agreement is more than 5
  percentage points lower are marked unaccepted and dropped so tile-rounding ties cannot
  hand the vote to a weaker stripe alias, even when a still side column or small animated
  box lowers whole-overlap area or cells without dropping below the rival, while a dense
  independent side pane cannot prune a slightly redrawn main page. For a candidate that
  agrees with the driver's scroll hint (`|d - expected| <= uncertainty`), the kept-band and
  kept-cell floors are 97.5% (`bandsKept >= 0.975`, `cellsKept >= 0.975`) instead of 99%;
  the `area` and `other` conditions still apply. It marks unaccepted and drops off-hint
  rivals (`|d - expected| > uncertainty`) in mostly the same columns whose kept-cell or
  kept-band agreement is more than 5 percentage points lower, whatever their whole-overlap
  cell agreement, because an animated box over the text takes a larger share of a shorter
  overlap ([#2734](https://github.com/putgd/put.gd-desktop/issues/2734)). This
  hint rule never drops another on-hint candidate. For the remaining
  candidates, the tracker compares how much
  of each column's height a candidate's moving tiles span against the overlap tile rows
  `(height - |d|) / 32` (at least 1), clamped to `1.0` so a narrow overlap or saved-image
  match cannot exceed a full-overlap column share. Known limit: an animated box on a
  striped page can still cause a misplacement, most often when it covers the text. The
  hint-confirmed rule covers only auto-scroll frames with a hint whose true match meets
  the limits above. A person's own scrolling has no hint and gets only the 99% rule
  ([#2734](https://github.com/putgd/put.gd-desktop/issues/2734)).
- A header or side bar that sticks stops short of the page's step in the frame in which
  it reaches its place. Header and side bars run the whole height, so they can win the
  comparison above against an article with a blank stretch. A layer that moved further
  the same way, at every offset it fits, therefore becomes the page's layer when two
  things hold. It has more moving tiles than the layer chosen so far in more columns than
  the other way round. And in more than half of its columns the chosen layer spans less
  than a quarter of the height, as a header does. A page around or beside a box that
  scrolls by itself spans more, so it stays the page
  ([#2819](https://github.com/putgd/put.gd-desktop/issues/2819)).
- Chrome sometimes switches from grey text edges to coloured ones while the page moves
  ([#1764](https://github.com/putgd/put.gd-desktop/issues/1764)). Without a hint, the
  tracker can reconsider a forward step of up to a quarter of the frame height that
  the normal search found but rejected. The last movement must also have been forward.
  The tracker must still be following, with no whole-view move and no skipped frames
  since the last placed or still frame.
  Unchanged details such as an illustration must identify the step uniquely in both
  frames on at least 16 rows spanning a tenth of the frame height. On each row at least
  four matching cells must span a quarter of the voting width. The check looks for
  horizontal RGB text edges. At least a fifth of textured cells must switch from
  near-neutral to coloured at the sampled pixel. At least 95% of those changes must
  show more blue where green rises to the right and more red where it falls. Reversed
  or vertical fringes alone cannot verify the step. A competing match or a contradiction
  in the saved image still blocks it.
- Firefox can change how it scales a diagram as scrolling starts
  ([#1558](https://github.com/putgd/put.gd-desktop/issues/1558)). The same
  rules for following without a hint, unique landmarks and vetoes apply. For forward
  steps up to a quarter of the frame height, at least a tenth of the frame height
  must consist of rows where the visible voting cells keep their means and sampled
  colours and the matching detail spans a quarter of the voting width.
  The tracker checks changed textured cells with nine visible rows around them,
  including the cell's own row. It needs at least 256 such cells and at least a fifth
  of the textured cells. More than a tenth of the checked cells must brighten beyond
  the usual tolerance and more than a tenth must darken beyond it. Averaging over
  seven rows must bring at least 90% within tolerance. Moving the comparison up or
  down one row must cut that agreement by more than 20 percentage points in each
  direction. The tracker never shifts the proposed step to make the diagram fit.
- A faster wheel step can leave only a paragraph and the top of a diagram in common.
  Without a hint, the tracker can verify a forward step larger than a quarter and
  up to three quarters of the frame height when the previous frame ends at the
  bottom of the capture.
  The ordinary search must supply the step, with no competing match. The previous
  movement must be forward and the tracker must still be following without a skip
  or a whole-view move. The check requires all voting cells in the rows it compares
  to be visible, at least 90% of the informative tiles moving together, full row
  coverage and at least 75% agreement by both bands and cells.
  At least a sixth of the overlap must have intact rows with matching detail.
  At least 32 such rows must identify the step uniquely across both frames and span
  a tenth of the frame height. All plain cells and at least 80% of textured cells
  must agree within tolerance. The seven-row check above now needs 99% agreement.
  Coloured text edges alone cannot confirm a long step. The saved image can still
  reject it.
- A coloured picture can fill the selection and leave no intact rows. If the ordinary
  search finds no match and the checks above have no competing match, the tracker can
  measure a short forward step independently. The same following and no-hint rules
  apply. The previous frame must end at the bottom of the capture. Neither frame
  may have an excluded area. There must be no pinned area and no dynamic content
  detected anywhere in the capture. The frame must have at least 192 rows
  and 32 voting columns of cells. An accepted or strong cell match blocks this search.
  The first 32 rows of the new frame must have a unique match in the previous one,
  and searching back must return to the same rows. At the other end, 64 seven-row
  averages must identify the same step in both directions. Both searches compare
  every possible start, including adjacent rows. The step must be at most a quarter
  of the frame height. At least 16 rows spanning a tenth of the frame height must
  carry matching coloured edges across a quarter of the voting width.
  Through the overlap, each column must agree in brightness and sampled red, green
  and blue after averaging over seven rows. Each block of up to 32 comparisons must
  favour the measured step over its neighbours in brightness. Repeating matches
  and contradictions in the saved picture still veto the step.
- Parts that stay where they are while the rest moves (a header, a footer, a side bar, a
  floating box) do not vote, and are in the image once: what is pinned at the top as the
  first screen showed it, what is pinned at the bottom as the last screen showed it, a
  side bar where the first screen showed it. An input field can line up with a
  short topic above the messages. In columns where the page moved, a pinned
  part that extends below the last moving block row counts as a footer if
  its widened mask starts no higher than one block above that row. A change
  in width can split off the input field's upper edge. A part that ends in
  the last moving block row also counts if it meets the same height limit
  and touches a pinned block immediately below in a moving column. It stays
  separate from other pinned parts above the page and is anchored at the
  bottom. The search for matching background blocks stops one block above
  the last moving block row, so a footer cannot claim a topic bar of the same
  colour. A header can still belong to a side bar.
- It paints the page from evidence of motion
  ([#1538](https://github.com/putgd/put.gd-desktop/issues/1538)). A cell is
  written when two frames show it moved by the page's step, unless more than half of its
  block's textured cells did not; a textured cell that looks the same where it was and a
  step away counts only if it matches within a tighter tolerance (a table of equal rows),
  and is written only when the cells right above and below it agree with the frame
  before at the page's step as well (each of the two rows that both frames hold, at
  least one of them, within the usual brightness tolerance): the
  first row of a plain bar under the page has texture wherever the page's row above it
  is another colour, is where it was, and looks like the bar's own rows a step below.
  Where the screen shows the page is judged as before, with or without that agreement.
  A flat cell (white
  space, a banner's flat inside) proves nothing either way: the frames vote on its colour,
  and the leading colour is used where nothing better was written; the first or last
  screen's copy fills a cell nothing was written for only while the lead of its vote is
  below three. Two votes are for one colour when the cells are as bright (within two
  levels) and their middle pixels are the same colour (within two levels a channel): in
  a dark window a title bar, a side pane and the desktop beside the window are about as
  bright as the page in other colours. Outside the part of the
  screen that shows the page, in a screen column where something is held back, only the
  page's own background colour can start or take over a cell's lead, written flat except in the cell right beside that
  part (the page's own edge). The tracker also keeps the span of the screen's rows that
  change: from the first to the last 8-row block in which, in one pair of placed frames
  the page moved between, two cells or more outside the excluded rectangle looked
  otherwise than the frame before showed them at the same place (by brightness or by
  their middle pixel's colour; a cell under the excluded rectangle in either frame does
  not count). The rows above and under that span (a title bar, an
  input bar, the desktop along the region's edge) are outside the part that shows the
  page too; until a first such pair is found, no row is ruled out. In those rows, and in
  the span's own first or last block where such rows lie beyond it (a bar's first or
  last rows can share that block with the page's), every vote must pass a colour test:
  before a page colour switch, most of the cell's pixels are the first screen's commonest
  colour, or a colour behind an eighth or more of the text that moved (counted once 256
  such samples were taken), within two levels a channel; once the active page colour has
  switched (below), within 12 levels a channel of the active page colour. Outside the
  part of the screen that shows the page, out-of-area plain votes must also pass the
  page-background test (brightness before a switch, colour within 12 levels a channel of
  the active colour after one). The rows that only the last frame showed when the capture
  ends are the page's and take neither test. The side margins are left out of the rule: a scroll bar's
  track is not the page's colour, and its votes from the rows under a header that stays
  are what outweighs the thumb, which passes each row of the page once. The rows above
  the span are also kept whole from the topmost frame, and the span's first block with
  them when there are such rows; the rows under the span from the bottommost, and the
  span's last block with them when there are such rows. Each end is judged by itself,
  and kept only while the rows beyond the span at that end are a quarter of the frame's
  block rows or fewer. A cell
  of the image's two ends that nothing wrote and whose vote's lead is below three is
  drawn from them (never under the excluded rectangle, where a loose pinned part lies,
  under a part pinned at the other end or in a part of the page that changes in
  place). A slow step can leave a single sighting of a bar's edge over a
  message. Under the same restrictions, when the vote's lead is below
  three, the tracker can also replace an unproved cell in the block row
  shared with a bar. At the bottom it takes the cell from the bottommost
  frame in columns where the page moved. At the top the first step can
  carry the edge into the next block row, so the correction covers both
  rows of blocks. It takes a cell from the topmost frame only if every
  pixel in it has the first screen's most common colour. Both corrections preserve proved cells, drawn pinned parts
  and content marked as changing in place. A line along the frame's first or last
  block row that the next frame shows unchanged at the same place, the page moved, is
  not written as seen once: 16 cells with texture or more, and nine in ten of the row's
  judged cells with texture, that look the same at that place and not where the page's
  step carried the row to. When the step has carried the row out of the next frame
  there is nothing to compare it with there; a cell of the line is then given up only
  where another frame showed the page's cell plain (its vote stands, or the frame still
  waits to be written), and what no other frame showed clear (a row only this frame
  held, a cell the excluded rectangle covered in the others) is written. A cell seen in one
  frame only is written where the screen shows the page there: a stretch of a screen
  column with nothing held back in it (between stuck parts or the frame's edges) where the
  page moved within the last 8 placed frames. When the capture ends, the last placed
  frame's rows past what the frames before it showed are written wherever nothing is held
  back.
- **Pages that change background colour**
  ([#3657](https://github.com/putgd/put.gd-desktop/issues/3657),
  [#3793](https://github.com/putgd/put.gd-desktop/pull/3793),
  [#3939](https://github.com/putgd/put.gd-desktop/pull/3939)): the active page colour
  starts at the first screen's commonest colour. On each moving step (not a whole-view
  move) with at least 16 plain background samples immediately above and below moving
  text, the active colour stays while any of these hold within 12 levels per channel: at
  least 1/2 of those moving-text background samples when at least 4 moving rows have
  matching outer edges (or at least 1/16 when fewer than 4 such rows were seen, so thick
  letter strokes or bright photo details cannot veto a full-width colour turn once the
  outer edges have left the old colour), at least 1/8 of plain cells on
  moving rows (when at least 32 were sampled), or at least 1/4 of moving rows whose two
  outer edges match each other (when at least 4 such rows were seen). A moving row's
  outer edges are checked only when unblocked columns span at least
  `max(8, (cellHi - cellLo) / 2)` cells (`minEdgeSpan`), taking the outermost plain cell
  within three cells of each edge and counting the row only when both edges are plain and
  within 12 levels per channel of each other. While the active colour is absent, the
  tracker accumulates scrolled rows, moving-text background colours (`missBg_`) and
  matching edge colours (`missEdge_`, tracking the majority exact shade within each
  near-colour bucket). Once scrolled distance reaches at least `H / 6` (at least 1 row)
  with at least 32 moving-text samples and 8 matching-edge rows, the active colour
  switches to a new colour (more than 12 levels off in at least one channel from the
  current one) that accounts for at least half of the matching-edge rows and at least a
  quarter of the moving-text background samples, picking the highest edge count (ties
  broken by text count). Requiring both edges and moving-text support prevents centered
  coloured cards, split-colour heroes and scrolling side gutters around a boxed column
  from replacing the page's background. Once switched, `pageSwitched_` stays set even if
  the page later returns to the opening colour (so earlier sections kept in `behindSeen_`
  and `behindColours_` do not bleed back in): `pageLike()`, `pageBackground()`,
  `flatRaw()` and flood fill judge against the active colour within 12 levels per channel
  and brightness within `max(cellTolerance, 768)` (`cellTolerance` on a bin when no RGB
  is known); `pageBackgroundBin()` and `votes()` judge by brightness within
  `cellTolerance`; `pageBackgroundColour()` (and so `flushPending()`) judges within 12
  levels per channel; flood fill also matches a stationary part's background colour
  within 12 levels per channel; `bars()` can extend a closed bar 1–2 block rows across a
  gap free of moving or astray text to a contiguous stationary horizontal border line
  touching `[c0, c1]` (at least 16 cells and a quarter of `[c0, c1]`); and `finish()`
  judges the bottommost screen copy against the background active when that copy was kept
  (the topmost copy keeps the first screen's colour).
- **Thin horizontal borders on fixed side columns**
  ([#3862](https://github.com/putgd/put.gd-desktop/issues/3862),
  [#3936](https://github.com/putgd/put.gd-desktop/pull/3936)): a 1–2 px horizontal card
  border sits in an 8-row block whose remaining rows are plain page background, so it
  stays below the three-row hold threshold in `stayed_`. `learn()` therefore counts
  consecutive moving steps where a block has at least one staying row and zero moving or
  astray rows in a separate counter (`thinStayed_`), leaving `stayed_`, `pinned_` and
  `closed_` untouched so alignment and region closing do not change. On each learned step,
  `weakHold_` is rebuilt from scratch from `thinStayed_`: outside the frame's top and
  bottom block rows (`0 < br < blockRowCount_ - 1`), any cell with a weak stationary vote,
  `stay >= 1`, and `thinStayed_ >= pinAfterSteps` enters `weakHold_`. Unbroken interior
  gaps of up to 16 cells between those promoted cells along a row (where every spanned
  cell is neither excluded nor loose, has zero moving and astray votes, and has at least
  one row textured in both frames within `tol / 8`) are bridged into both `weak` and
  `weakHold_`, and 1-cell horizontal neighbours with a weak stationary vote beside a
  promoted cell (`holdCore`, such as rounded card corners) enter `weakHold_` too. Being in
  `weakHold_` exempts the cell from the above/below check that drops lone weak votes, so
  its `weak` vote survives to be OR'd into `blocked_` at the end of `learn()` and
  `compose()` holds it out of the scrolling body; `finish()` also ORs `weakHold_` straight
  into `blocked_` so the last-frame flush excludes it. To preserve a page-coloured bottom
  bar or composer's 1-px top border at the end of the capture while still dropping sticky
  side-column borders at the bottom, `keepCopy()` skips tagging `weakHold_` blocks that
  are neither `closed_` nor `stillNow_` in `bottomCopy_` unless a `closed_` cell sits in
  the same column in rows `r..r + 4` (or at least 4 `closed_` cells sit anywhere across
  those 5 rows while the same column has nothing `closed_` in rows `r - 4..r - 1`), and
  `finish()` drops `weakHold_` cells from the bottom copy's hole fill unless they fall
  within the combined column span of all bottom-anchored parts (`!topAnchored`) whose
  `[r0 - 4, r1]` rows contain the cell's row. Both `thinStayed_` and `weakHold_` start at
  zero in `place()` and are cleared alongside `stayed_` by `applyExcluded()` and
  `followPinned()`; on the excluded or loose path in `learn()`, `thinStayed_` is cleared
  and `weakHold_` is rebuilt with those cells excluded.
- **Loose sticky parts that stick again at a new row**
  ([#3937](https://github.com/putgd/put.gd-desktop/issues/3937),
  [#3971](https://github.com/putgd/put.gd-desktop/pull/3971)): a narrow sticky header
  segment merged with lower right-aligned sticky elements can come loose when a top banner
  scrolls off, then stop and stay pinned at a non-zero offset while the lower elements
  scroll away. In `followPinned()`, each `Loose` entry records the shift where it last
  stayed put (`stillAnchor`), consecutive moving steps (`d != 0`) within 1 row of that
  anchor (`stillSteps`), and net page rows scrolled during them (`stillScroll`), resetting
  whenever the shift moves more than 1 row from `stillAnchor`. Once `stillSteps >=
  pinAfterSteps` and `|stillScroll| >= 2 * blockRows`, `followPinned()` re-pins only the
  non-excluded shifted blocks whose textured cells still agree with the current frame at
  least 80% (`blkAgree * 10 >= blkTotal * 8`, clearing `picAt_` so their picture refreshes
  on the next placed frame), marks `maskChanged` for `closeMask()`, and erases the part
  from `loose_` so `ghost_` stops holding back its old footprint.
- Beside a page's text there is often a column that is blank most of the way, with small
  pictures in it (the avatars beside comments). Blank cells don't prove that the page moves
  there, so a picture that only one frame showed isn't written as above
  ([#3177](https://github.com/putgd/put.gd-desktop/issues/3177)). The tracker keeps such a
  cell's pixels in the image without counting it as written, if the next placed frame moved
  the page (not the whole view) and shows something else at that place on the screen: a
  brightness that differs by more than a quarter of `cellTolerance`, or texture on one side
  only. What stays on the screen, such as a list's background, looks the same there and is
  not kept. Nor is a cell that is held back, written, voted plain or in a part of the page
  that changes in place. The last three cells along the right edge (17 to 24 pixels) are
  never kept: a browser's scroll bar handle moves there. A cell is kept once. Later frames
  don't replace the kept pixels, but one that writes the cell or votes it plain does. When
  the capture ends, a kept cell is used where nothing else gave the image that cell (a
  frame, the copy of the first or last screen, or a vote), unless the place on the screen
  where the frame showed it turned out to be pinned, or that part of the page to change in
  place. Cells no frame showed clear are filled from the written cells above them, or below
  where there are none above. They are never filled from a kept cell, or a line's highlight
  would run on below it. A kept cell that isn't used loses its mark (`once`), so whatever
  took its place can be filled from.
- The rows that come with the last movement are in one placed frame only, and that frame
  may not show them as they are: GTK draws a glow over a page's last lines when the page
  reaches its end, and lets it fade once the page stands
  ([#3047](https://github.com/putgd/put.gd-desktop/issues/3047)). When a capture ends, the
  session already takes a fresh frame of the screen (at the end auto-scroll found, or at
  Done). `ScrollTracker::finish()` gets that frame, and `clearVeil()` puts it in place of
  what the last placed frame gave, if nothing new is over those rows.
  - Two things tell. The eight rows next to them, blank ones too, must look as they do in the
    image, and every hard edge the fresh frame shows in them must have been in the placed
    frame too, in the same direction. A glow only makes edges fainter; something new (a
    tooltip, a link's address, a highlight) brings its own, in those rows or above them. This
    is judged per block of 8 by 8 pixels, with room for one new faint line across it.
  - The edges must also be at least as strong in the fresh frame, all rows together. If they
    are weaker, the glow is in the fresh frame and not in the placed one, and nothing is
    taken. No earlier frame is asked: after auto-scroll has asked for more than was left of
    the page, the tracker may not have one.
  - The first and last eight rows of the screen are not judged, because the glow is solid
    there and hides the page. Something that lies only in those rows can get into the image.
    In a window with its own status bar below the page the solid part is higher up, and the
    glow stays in most of the time. The page's edge is known to eight rows only, so leaving
    out more rows there would let something new in.
  - The rows show what the screen shows at the end: a last line that disappears leaves
    blank space, and at Done during the fade the lines have what is left of the glow.
  - Something new in a side margin is a scroll bar. Only its own columns are left alone.
  - A glow that starts a moment after the last movement (GTK on X11) comes and goes over
    rows that were clean, which looks like an animation. `flushPending()` does not write
    waiting rows that change in place, and at the end no later frame brings them. If the
    fresh frame passes the checks above, `clearVeil()` writes these rows from it. If it
    doesn't, `fillDynamic()` writes them from the last placed frame (see "Content that
    changes in place" below).
  - The fresh frame normally reaches the tracker first, as a frame in which the page has not
    moved. At Done the tracker may have left it out for one that waits (`half_drawn`, below).
    `clearVeil()` therefore first compares it with the newest frame that has a place, moved
    or not (`newest_`), row by row between the side margins, and does nothing unless they
    are the same. A page's end with the glow over it doesn't wait: the glow is not one
    colour.
  - Known limits are in [#3072](https://github.com/putgd/put.gd-desktop/issues/3072).
- A column of the screen that never shows the page (a side pane of a window in several
  panes, the window's own edge, a page's empty margin) is drawn as a taller window would
  show it ([#2393](https://github.com/putgd/put.gd-desktop/pull/2393)): its top
  as the topmost frame shows it, its foot as the bottommost frame shows it, and its own
  plain row between, pixel for pixel, so a border down its side runs on. Drawing the
  static columns is still a last pass over the finished image, while static-column
  tracking runs on every placed pair during capture: once a pane boundary is established
  after two placed pairs (`pinAfterSteps`), it limits mask widening across that boundary
  and records the page's scrolling sub-pixels in the shared cell (#2722, #2700).
  - **When it runs.** The final pass runs after at least three placed frames beyond the
    first, when the
    topmost and the bottommost frame are not the same one, the page was proved to move in
    two columns of some row of the screen, and at least one column, but not every one,
    came through the count of changes and the test for arrivals below (columns the page
    was proved to move in, but for one or two inside a pane, and columns that repeat, are
    taken out after that). A move of
    the whole view switches it off for the capture.
  - **Which columns.** Each 8-pixel column is judged by itself. It counts as static when
    the page was never proved to move in it (with the exception below), no more than a twentieth of its cells ever
    changed from one placed frame to the next (any pixel of the cell, compared exactly:
    in a dark window much is equally bright), and nothing arrived by the page's step. An
    arrival is a cell that changed, shows something other than the first frame showed
    there (any pixel of it), and shows exactly the pixels the cell a step away showed in
    the frame placed before; the rows right above and below the cell's must match
    exactly a step away too, where both frames have them and the excluded rectangle
    covered neither their place on the screen (in either frame) nor the place they would
    have come from (in the frame before). Then one of two things must hold. An edge came
    along: at least one of those rows differs from the cell's own row. Or a flat row
    went: what the cell's place showed in the frame before was one colour across the
    cell, and every pixel of it has changed (a header's band or a rule one pixel high
    that scrolled away, with the page's plain ground from a step below in its place).
    Brightness alone is no arrival, and without an edge that came along a plain patch
    that was partly there before is none either; they add only to the count of changes. A browser's status line fading in
    over a pane's foot is for a frame about as bright as what was a step away; and where
    its text changes, the plain patch left looks like the plain patch under it, but it
    showed between the letters before. One arrival makes the column the page's for
    the rest of the capture. A page that repeats at every step (a table of equal rows
    scrolled by whole rows) changes at no place of the screen either. So a pixel column
    counts as repeating when, at every distance the page moved by that can be compared
    (the first 16 distinct ones, each shorter than the frame), most of its pixels that
    differ from the one above or below show the same that far down in the topmost frame,
    there too beside one that differs; a plain pixel column does not count. An 8-pixel
    column with one pixel column that repeats is left to the other rules (a dashed rule
    one pixel wide down a table is the page's too): a pane's text does not look like the
    text a step under it. The proofs of the page's motion go by brightness, and in a
    pane's list two entries a step apart can look alike in one cell: one or two
    neighbouring columns the page was proved to move in, that pass every other test here
    and have a pane's column on either side, are the pane's all the same, as long as no
    cell of them ever changed in a row where neither of those two pane columns changed
    (a status line across the pane changes them all; a mark of the page's alone in a
    gutter changes only its own column, which then stays the page's). What the excluded rectangle covers, and
    what it uncovers as it moves, is not counted as a change, and nothing it covered in a
    frame is drawn from that frame. Neighbouring static columns are one pane. Its plain
    row is, per pixel column, the colour at least half of its pixels have in the topmost
    and the bottommost frame, from the top of the rows the page moves through down; a
    pixel column with no such colour takes the pane's commonest, and a pane with none in
    any pixel column (a picture down its whole height) is left as the other rules drew
    it. Columns watched past the 5% change threshold (`watchCols_`) that did not scroll
    with the page (at most 3 moved blocks and at most 4 arrived rows) still join a
    persistent non-page side pane (such as an independent comments drawer that refreshes
    its list when the main feed advances) when they carry pinned chrome and keep the same
    modal background colour in both the topmost and bottommost frames — either distinct
    from the page's background colour, or on the page's colour with zero arrivals, no
    proved page motion and at least 8 textured rows in both frames (#2510).
  - **Where the seam goes.** Every pane first gets a seam by its own plain rows. The
    pane stretches at the end of its longest run of plain
    rows (the lowest of equally long ones), when that run is at least 48 rows and at
    least a twelfth of the frame's height. A row is plain only where half the pane's
    width or more was not under the excluded rectangle in the topmost or the bottommost
    frame. Without such a run, the seam is the end of the pane's lowest plain rows when
    what lies under them is 8 rows or fewer (a border, the window's edge); else the pane
    is at the top whole: the last entries of a list that runs to the pane's foot are not
    a foot. The rules for pinned parts can overrule this, with a part they draw at the
    image's end (a widget at the pane's foot, a cookie box floating over it). The part
    is looked for 8-row block by block from the top of the screen: the first block in
    which it lies in at least two of the pane's columns and an eighth of them (in a pane
    one column wide, in that one) and has a ground of its own decides. It has one when
    the block holds a filled surface in the bottommost frame: a stretch of the part's
    cells 8 pixel columns wide that shows no pixel of the pane's plain row, the same
    stretch in at least three pixel rows of the block (a box, a picture, a widget on
    another colour, also one a few rows high that lies across two blocks, and the end of
    a box with its shadow beside it). Pixels under the excluded rectangle do not count.
    The pane's foot is the first such row (the highest, of several surfaces in the
    block). The seam is at the foot when the foot is below the top of the rows the page
    moves through; otherwise it stays where the plain rows put it. A pinned part can lie
    across two panes, cut by a column the page moves in (a box that floats over a list,
    with what stands beside its end). Two neighbouring panes are joined when no more
    than two columns lie between them and, in some 8-row block, the rules for pinned
    parts draw at the image's end in the last column of the one, the first column of the
    other and every column between; a row of panes joined pair by pair is one group. If
    any pane of the group has a foot below the top of the page's rows, the highest such
    foot is the foot of them all and replaces each one's own seam, and the move up
    described next passes over a row when it is known not to be plain in at least one of
    them. A group with no such foot, and panes that merely stand close, keep their own
    seams.
    From there it moves up over the rows right above that are known not to be plain in
    the bottommost frame alone (the frame the part is drawn from), and stops right under
    the nearest row that is plain in that frame, when that is within the larger of 16
    rows and a sixteenth of the frame's height. A row of which that frame shows too
    little to tell (less than half the pane's width, under the excluded rectangle, and
    nothing in the rest that settles it) prevents the move and leaves the seam at the
    solid row. The
    part then goes to the end whole. The rules for pinned parts sometimes take the last
    entry of a pane's list as pinned at the end: ordinary text on the pane's own
    ground shows the plain row between and inside its letters, and a letter's stem is
    narrower than 8 pixels, so it fails that test (large or heavy lettering, or a thick
    dash, may not), and an entry that fails it stays with the list above it. A rule one or two rows
    high is no foot either. For a floating rounded pane whose non-page columns end with a
    solid page-background outer margin touching the bottom of both the topmost and
    bottommost frames (at least 3 rows, up to an eighth of the frame), that margin starts
    the pane's foot when no filled pinned surface was found; if a pinned bottom widget
    (such as a composer box on the pane's own ground) sits directly above a thin plain
    padding strip there, the foot climbs to the top of that widget so it renders once at
    the bottom of the taller pane (#2510).
  - **What only the last frame shows.** A cell that changes in rows the page's step has
    just uncovered cannot be tested as an arrival: the frame before does not show where
    it would have come from. Neither can one whose source the excluded rectangle covered
    in the frame before; it is treated the same way. The next moving frame judges it again by the same rules: it
    stayed, or it changed again and is tested where it can be. When there is no next one
    (a label in an empty margin that only the last frame shows), the frames' own
    painting has the cell at its page row; if the pass would draw other pixels there
    (the topmost frame's above the seam, the bottommost frame's from the seam down, the
    plain row between), the pane is left as the other rules drew it.
  - **The pane's edge.** A pane's last pixels and its border often fall inside the
    8-pixel column it shares with the page. Each pixel column there, from the pane
    outwards, is drawn with the pane while no pixel of it changed in any placed frame and
    it does not repeat in that way. Once a static side pane is established (after two
    placed pairs, `pinAfterSteps`, outside side margins, with repeating scrolling columns
    peeled off its outer edges and its outermost pane pixel column not mostly the page's
    own background colour), horizontal mask widening (`learn`, `close`) and pinned-part
    bounding/ownership (`finish`) do not step across that boundary into the first whole
    scrolling cell beside the pane (#2722, #2700); blank page-coloured margins and gutters
    are skipped so floating boxes over them keep normal border widening.
  - **The page's pixels in that column.** The cell is mostly held back with the pane, so
    few frames, often none, write the page's few pixels in it. Rows frames already settled
    (wrote it, or its plain vote's lead is three or more and the leading colour was seen
    where the screen showed the page) are kept. Other rows are drawn first from the
    topmost frame (what is above the page, and the page on the first screen, down to the
    last 8-row block of the span that changes, which is left out with the rows under it)
    and the bottommost (the page on the last screen and what is under it, from the block
    after the span's first, which is left out with the rows above it), where that end
    screen is not hidden by the excluded rectangle: a bar may share those two blocks with
    the page. For rows not covered by an unmasked end screen, a per-cell bounded strip
    (`EdgeStrip`, bounded by `maxOutputRows + 2 * height`) restores the scrolling
    sub-pixels recorded during capture. Consecutive moving pairs whose scrolling
    sub-pixels agree across the step record pair-verified pixels (skipping excluded,
    loose-part, blocked-neighbour, and dynamic rows). For single-observation rows on
    consecutive fast flicks, `compose` captures live shared-cell pixels directly from the
    frame (when capture-time exclusion, loose-part, and neighbouring-block guards are
    clear) and `flushPending` writes them provisionally when the neighbouring page cell is
    in the page's area and not held back and the row is not dynamic; any later agreeing
    pair upgrades the row to verified. Any row still left without an unmasked end screen
    or saved strip pixel falls back to continuing the page's pixel beside it (its
    background, a band or a rule across it), provided frames settled the cell in no more
    than one row in ten of the image. A shared cell with recorded strip pixels is still
    restored even when frames settled more than one row in ten, without enabling neighbour
    smearing there (flat-margin colour extension below still applies when its colour check
    passes). All of this applies only where the pane's own edge pixel column is not the
    page's colour in most rows (a border, the pane's ground; an empty margin that runs on
    into the text's first column is the page's), and not in the side margins, where what
    is static is a scroll bar's track.
  - **A flat margin beside the pane.** The first whole cell beside the pane can still be
    held back (before the boundary is known, or by another pinned part). The tracker
    checks each end screen inside the moving span,
    leaving out its first and last block rows. The shared cell is kept with the
    pane. For each of the next two cells independently, the tracker uses the
    screen's own pixels if kept, otherwise the page pixels the frames settled
    at that row. It compares the page's part of the shared cell with the first
    pixel past the whole cell, and the whole cell too where available.
    The rows it can compare must each be flat across that margin, with at
    least two colours down it.
    After drawing the pinned parts and end screens and taking plain votes,
    the tracker can continue one of those colours across a remaining gap in
    the whole cell. The frames must have settled the cell supplying that pixel,
    and the excluded rectangle must not have hidden the gap throughout. If an
    end screen or saved strip shows the shared cell, it keeps its own pixels
    and its first page pixel must match the colour being extended.
- A pinned part that starts to move is still that part: a side column that lets go where
  its own column ends is followed, also while it slides under a header, and drawn once.
  A bar a third of the frame wide or more and a third of its height or less is held back
  as a whole rectangle, the plain parts beside its text included.
- When it finds that the whole view moved (an information bar opens above the page and
  pushes everything down, Firefox's DRM bar among them: two pinned parts or more moved
  together, one of them a bar across two thirds of the frame or more), nothing is painted
  from that frame but the page's rows it uncovered below the image (a bar above the page
  closing), which are written like any frame's, and it never replaces the first or last screen
  kept for what is pinned. A move
  against the way the page was scrolling is carried on to the next placed frames that move
  the same way, up to 8 after each frame it finds, while fewer than half of the pinned
  parts it can follow are found back in place (the bar's opening eases out).
- A frame whose top or bottom may still be drawn waits for the next one (`half_drawn`,
  #3037). After a fast drag of the scrollbar, Firefox shows the page at its new place with
  the upper or the lower part still in the page's background colour, and draws the rest 25
  to 80 ms later. The part that is drawn can be too small to be found at the right place,
  and at the right place the blank would be painted. So while a person scrolls, a frame
  waits when at least 64 rows (`halfDrawnRows`) at its top or bottom, not counting a header
  or footer that stays, are one colour from side to side, and the last placed frame doesn't
  show that blank part beside the same rows. The check comes before the tracker does
  anything else with the frame. It keeps the pixels and writes nothing. What comes next
  decides:
  - The next frame shows the same rows elsewhere, with at least 64 blank rows beside them,
    or 32 if the view ends there: the page is blank there. The waiting frame is placed
    first, because the next one may match nothing else.
  - The next frame is the same, or has nothing drawn except a header or footer that stays:
    the frame goes on waiting.
  - Any other next frame: the waiting frame is dropped, and counts as one in which the page
    may have moved. A blank part that was on the screen for a single frame, and of which
    the next frame shows less than that, is therefore missing from the image.
  - No other frame comes for 100 ms (`halfDrawnMs`), or the capture ends: it is placed as
    it is. A page that Firefox leaves half drawn for longer still gets the blank rows.

  Nothing waits longer than 100 ms in a row, and a blank part that waited that long doesn't
  wait again. Frames without a time and frames while auto-scroll turns the wheel never wait.
  Not covered: a frame in which only part of the width is still blank, and one next to a
  side bar that is already drawn.
- A frame it cannot place is skipped and nothing of it is written. After at least two in a
  row, and 60 ms since the last frame it placed or took as still, it is lost (the bar says
  **Scroll back a little**): the second skipped frame at 30 frames a second, the fourth at 60,
  so a faster source does not lose the page sooner (#2064). A stream that sends only damage may
  send nothing more after two skipped frames: the run is lost when its 60 ms are up all the same,
  and a capture that ends with such a run pending ends lost, however short it was. Frames
  without a time (the replay tool) count two frames. It finds a later frame again in the
  image it has built, so scrolling back brings it back.
  After loss without a wheel hint, a partial match at rest cannot reset the lost
  state. A repeated picture can match almost everywhere except for a label.
  The tracker compares a proposed return to the last position with the
  last placed frame, including when the page seems still. Elsewhere it
  checks written cells. A plain colour also counts if it leads by at
  least two votes and was seen in the page area. Added and missing
  detail both count. Pinned, excluded and known dynamic areas do not.
  The comparison counts disagreements and matching textured cells.
  A row conflicts when disagreements cover at least an eighth of the
  voting width and fewer than 80% of the compared cells agree. Missing
  detail also conflicts if differing plain cells replace vertical detail
  across at least an eighth of the voting width, even if the rest agrees.
  By default eight conflicting rows block immediate recovery.
  A still frame with that conflict leaves the tracker lost.
  To restore tracking on its own, a match must fit inside the image
  as it stood before the last frame extended it. The new rows are still
  waiting to be written. By default, at least 95% of the informative cells
  compared with the image must agree, and the number of rows with agreement
  must reach both 16 and 80% of the frame's textured row count. Otherwise
  the tracker holds the proposed position
  for one frame without writing it. The next frame must independently find a
  different position, and matching the two frames must give exactly the distance
  between those positions without relying on expected motion. The tracker
  checks for conflicts again, only in rows shared by those two frames.
  It ignores differences that change at the same page coordinate. It
  also ignores a strip of uniform colour that stays in place on screen
  when a visible edge shows that it did not move with the page. This
  lets a new fixed bar or a repaint pass while a different label moving
  with the picture can still block confirmation. A duplicate frame
  cannot confirm a position ([#1847](https://github.com/putgd/put.gd-desktop/issues/1847)).
- Without a wheel hint while still following (with no skipped frames), a
  direction change against the last placed nonzero movement that jumps more
  than half the frame height or would extend past the saved image's current
  extent is checked for ambiguity before the pair match is taken or retried.
  Another accepted pair match at least `kSamePlaceRows` away in mostly the
  same columns (sharing at least half the moving columns of whichever match
  has fewer, even in disjoint rows at the opposite end of the frame) within
  `tieCells`, or a look-alike elsewhere in the saved image (`lookAlike`),
  rejects the pair match as ambiguous, while an independent side bar moving
  in other columns is excluded from the look-alike check. When no rival or
  look-alike exists, genuine reversals keep the normal pair checks and
  retries. When a direction change is rejected this way, the tracker skips
  pair retries and dynamic-row marking for that match, does not confirm it
  leniently at the same offset, and falls back to searching the saved image;
  the lookup checks `lookAlike` before any retry or refusal carryover and
  skips the frame as ambiguous if another place in the saved image fits
  ([#2699](https://github.com/putgd/put.gd-desktop/issues/2699)).
- Without a wheel hint (outside `markShift`), an accepted pick or tie from
  `decide` whose entire overlap repeats elsewhere inside either the incoming
  frame or the reference frame (`overlapRepeats`) is rejected as ambiguous
  ([#2703](https://github.com/putgd/put.gd-desktop/issues/2703)),
  except that a `byExp` pick settled from the previous step stands unless its
  colour-aware overlap agreement is below `0.998`, it repeats, and a tied
  same-column accepted rival within `tieCells` in the same direction (at least
  `kSamePlaceRows`, 8 px) covering a strictly larger overlap is non-repeating
  with colour-aware overlap agreement at least `0.998` and more than `0.002`
  above the pick's.
  Overlaps shorter than `minOverlapRows` (48 px) are never treated as
  repeating. Ignoring pinned/excluded blocks (preserving `exclRef_` on the
  reference frame when the excluded rectangle moved between frames) and dynamic
  bands across the voting columns, `overlapRepeats` tests two full-coverage
  conditions: a full-slice shift of at least `kSamePlaceRows` (8 px) that fits
  completely inside the frame, or internal periodicity with
  `kSamePlaceRows <= p <= overlap / 2` so every row in the overlap participates
  with no unverified middle gap. A sampled band prefilter on up to 24 textured
  rows dismisses non-repeating shifts before the full comparison; surviving
  shifts are checked on every second row (matching `cellTally` and
  `selfRepeat`), comparing textured cells within `cellTolerance` and plain
  cells within `cellTolerance` plus a 12-level per-channel sampled-colour
  tolerance, with a stride-16 early-abort pass when remaining unmasked cells
  cannot reach the threshold. Outside `searchNarrowOverlap`, the
  `overlapRepeats` verdict and colour-aware overlap agreement score for each
  candidate offset are cached for the frame.
  Both the pair's own overlap and the repeat must have at least
  `max(1, minEvidenceRows / 2)` agreeing rows (each with at least two agreeing
  textured cells) and at least `2 * minEvidenceRows` informative cells, with
  repetition agreement at least
  `max(kWholeShare, 1 - (pairErr + min(tieCells, max(0.002, pairErr))))` where
  `pairErr` is the candidate's own overlap disagreement (keeping near-periodic
  numbered rows unique).
  When single-frame repetition does not fire on either frame (for example when a
  stationary hover row highlight darkens part of both single-frame copies),
  `cachedRepeats(step, true)` (backed by a separate `jointRepeatCache` cleared
  with `repeatCache` by `clearRepeatCache` and also cleared with `peerPool` if
  unhinted `searchNarrowOverlap` replaces `cands`) passes unique strictly
  larger-overlap accepted same-column peers `dPeer` (`dPeer != 0`,
  `|dPeer| < |d|`, from a value snapshot `peerPool` of initially accepted pair
  candidates taken before repeat pruning, only while `d` is in `cands`). This
  joint verdict feeds pick and survivor rejection, the pruning of repeating
  rivals and tied repeating matches (where pruning a joint-repeating tie can let
  the re-run `decide` settle on a surviving larger-overlap peer under the
  existing score-floor, `outranksPruned` and `largerNonRepeatingInCols` guards),
  blocking a single (`tied == 1`) `wholeRescue` candidate, dynamic-retry pick
  checks, and `searchStore` repeat vetoes. Sites where repetition would directly
  remove a veto (`largerNonRepeatingInCols`, `expMayStand`, the candidate loop
  of `wholeRescue`, and the forward `ahead` check on far reverse jumps) stay
  single-frame only, and `searchNarrowOverlap` omits `peerOffsets`. When such a
  peer exists and the candidate's own overlap meets the evidence minimums with
  colour-aware overlap agreement at least `0.998`, `overlapRepeats` runs a
  joint-frame check across deduplicated peers and shifted pairs
  `(qCur, qCur + dPeer)` fitting inside both frames at least `kSamePlaceRows`
  (8 px) away from the overlap's own rows in both frames. After a band prefilter
  on up to 24 textured rows (each probe passing when either frame agrees in
  `>= 80%` of informative bands or has no informative bands; `>= 80%` of probes
  passing, aborting early below 3 of 4 or 9 of 12) and capped at 64 shifted
  pairs reaching the full cell scan (returning `false` if the budget runs out),
  every second row selects the frame with the lower unmasked disagreement
  fraction (ties go to fewer disagreements, then more agreements, then `cur`;
  choosing the unmasked frame if the other is fully masked, and contributing
  nothing if both are fully masked, never mixing cells across frames within a
  row). Rescued disagreements (`qCur + i` when `ref` rescues `cur`,
  `qCur + dPeer + i` when `cur` rescues `ref`) must lie no more than
  `min(112, H / 4)` px apart within one stationary screen band (each frame and
  combined) with at most a `16` px gap between the `cur`- and `ref`-rescued
  screen ranges when both are non-empty, and the joint scan requires the same
  evidence minimums with joint agreement at least the larger of the repetition
  agreement above and `0.998`.
  Define the score floor as `repeatFloor - tieCells`, where `repeatFloor` starts
  at the rejected pick's `cells` score (or the best accepted `cells` score in an
  already-`Ambiguous` tie). When an accepted pick is rejected, self-repeating
  accepted matches in the same columns within `tieCells` of the dropped pick's
  `cells` score are pruned (raising `repeatFloor` to the highest pruned
  repeating score), and `decide` is re-run only if a non-repeating same-column
  match remains; its winner is kept only if it stays in the same columns, meets
  the score floor, does not repeat, outranks every pruned repeating match
  (covering a strictly larger overlap or beating its colour-aware overlap
  agreement by more than `0.002`, so a shorter overlap does not survive merely
  because it is too short to prove it repeats), and is not contested by another
  accepted non-repeating match in the same columns covering a strictly larger
  overlap.
  When `decide` already returned `Ambiguous`, tied self-repeating matches within
  `tieCells` of the best accepted score are pruned; if any were pruned, `decide`
  runs again (without the same-column restriction) and keeps its winner only if
  it meets the score floor, does not repeat, outranks every pruned repeating
  match, and has no larger-overlap accepted non-repeating competitor in the same
  columns—otherwise the frame stays `Ambiguous`. Unhinted whole-overlap rescue
  (`wholeRescue`) runs before unhinted `searchNarrowOverlap` (and runs on an
  `Ambiguous` result only when a self-repeating match was rejected, skipping
  ordinary unhinted ties with nothing pruned), skips self-repeating overlaps,
  honours the score floor, and accepts only a single winner outside `tieCells`
  that also outranks every pruned or whole-rescue repeating candidate. When an existing `pick` is
  present (and would not be discarded by `stillish`), an unhinted rescue
  candidate replaces it either by beating `pick.cells` by at least
  `kStillMargin`, or by covering a strictly larger overlap within `tieCells` of
  `pick.cells` with colour-aware overlap agreement at least `kWholeCells` (0.99)
  while `pick`'s colour-aware overlap agreement is below `kWholeShare`.
  If multiple non-repeating rescue candidates tie, the single winner does not
  outrank every pruned or whole-rescue repeating candidate, or only
  self-repeating ones qualify, `wholeAmbiguous` clears any weaker `pick`, marks
  the frame `Ambiguous`, sets `repeatRejected`, and raises `repeatFloor` to at
  least `kWholeCells` (0.99); a still frame (`stillish`) remains `Ambiguous` only
  when `repeatFloor` beats its in-place agreement by at least `kStillMargin`
  (0.01), and otherwise returns `NoMovement`. The `#1797` forward switch
  (`pick = ahead`) likewise skips self-repeating candidates (while the `#1999`
  `byExp` shorter-move switch and the redraw fallback are not rechecked). When
  a self-repeating match was rejected, whole-overlap rescue was ambiguous, or
  unhinted narrow search was ambiguous after vetoing a self-repeating overlap
  (`repeatRejected`), an unhinted saved-image lookup (`searchStore`) whose
  offset from the reference exceeds `height - minOverlapRows` (leaving no
  checkable overlap with the reference) or whose overlap with the reference
  repeats is also rejected as `Ambiguous`.
- When a page repeats almost exactly, a small mark can reveal that it moved
  a full period. When no frames have been skipped and at least 99.5% of
  textured cells agree but some differ, the tracker checks whether
  two groups of changed rows exchanged places. It takes the move only if the
  whole overlap matches in exactly one direction, comparing cell means and
  sampled colours. This check needs texture and no excluded capture bar.
  With a wheel hint, the distance must also fit the estimate or be a forward
  jump ahead of it by whole notches already sent and still unaccounted for.
- Content that changes in place (a video, a carousel, a hover effect) is taken as first
  seen and ends nothing. When a further frame is placed, `snapshotDynamic()` takes such a
  part whole from one placed frame, so that it is one picture: from the new frame, or from
  the topmost or bottommost one so far. After the last movement no further frame is placed.
  When the capture ends, `fillDynamic()` therefore writes what the image has nothing of yet
  from the last placed frame
  ([#3068](https://github.com/putgd/put.gd-desktop/issues/3068)). It takes nothing from the
  screen at the end: a tooltip or a link's address that comes up at rest changes in place
  too. A video can still be put together from more than one of its pictures.
- A see-through bar that stays on the screen, such as a page's blurred header, also changes
  the page in place: text looks different while it is under it. It is told from a video by
  where the change ends (`watchVeils()`,
  [#3842](https://github.com/putgd/put.gd-desktop/issues/3842)). A video's edge moves with the
  page, the bar's stays on one row of the screen. Each pair of frames gives the rows between
  which the edge lies. It is a bar when at least three neighbouring bands agree on one place,
  in the top or bottom quarter of the screen, over at least three pairs and 24 rows of
  scrolling. Then:
  - What was saved clearly stays. Changes under the bar count only where nothing was saved.
    While the bar isn't certain, they wait (`heldHits_`).
  - What is first seen under the bar is saved, and a clear look replaces it. So are the rows
    that the capture's first frames showed under it.
  - The rows just beside the bar go under it with the first steps, so only the capture's
    first frame shows them clear. Once the bar is certain, they are written from that frame
    again (`restoreStart()`). It is used only where the page next to them still looks the same
    (`startFits()`), and never over something a later frame showed clear.
  - A change that goes on past the bar's edge is the page's own, so a video that passes under
    the bar is still taken from one frame.
  The contract group `scroll_tracker_contract_veil` checks this.
- Once the tracker has lost the page, a frame matched at a guessed
  place marks no rows as changing in place: over look-alike rows (a pull request's tables)
  the guess is often wrong, and its marks let a sticky header be written over text the image
  already held ([#1795](https://github.com/putgd/put.gd-desktop/issues/1795)). The
  one exception is the comparison with the previous skipped frame when that frame's place
  was already known or found in the image. On snap-scrolling full-card video feeds
  ([#2510](https://github.com/putgd/put.gd-desktop/issues/2510)):
  - Low-area dynamic retries accept candidates down to `0.08` of shown tiles when their
    kept bands (`>= 0.90`) and cells (`>= 0.85`) agree strongly and their moving tiles do
    not repeat vertically at the cell level over short shifts (`6..48` px, `repeatingMatch`,
    which skips vertically constant edges such as card borders while blocking genuinely
    periodic textures such as Venetian blinds from locking onto a shifted period). Low-area
    dynamic observation disables single-frame `storeDiff` fast-tracking so speculative
    offsets cannot mark static captions dynamic in one frame.
  - A single warmup skip during dynamic observation (`dynWarmupRecovery`) does not
    escalate into strict `recoverCells` refusal, and `searchStore` feeds strong
    unexplained matches that meet the strict recovery identity bar (`cellsKept` and
    `bandsKept >= recoverCells`, at least a third of the frame overlapping the stored
    image, non-repeating and non-look-alike) back through `observeDynamic` so recovery
    onto a stored video card succeeds even after the video has advanced without letting a
    near-match foreign card mark stored bands dynamic while `Lost`.
  - When normal `searchPair` finds no match on a fast single-frame snap (and
    the frame is not still), a high-confidence narrow-overlap fallback
    (`searchNarrowOverlap`) scans every row over overlaps from `minOverlapRows`
    (48 px) up to `min(H / 2, max(sliverRows, 128))` px without subsampling
    (skipped when that upper bound is at most `minOverlapRows`), requiring
    `bandsKept >= 0.92`, `cellsKept >= 0.90`, `>= minEvidenceRows` agreeing
    rows, non-repeating moving tiles (`!repeatingMatch`), and no unresolved
    rival peak. Hinted auto-scroll keeps this fallback ahead of `wholeRescue`
    and skips `overlapRepeats`; without a wheel hint, it runs after
    `wholeRescue` (skipped if the frame is already `Ambiguous`), rejects
    self-repeating overlaps (`!overlapRepeats`,
    [#2703](https://github.com/putgd/put.gd-desktop/issues/2703))
    during both initial judging and local refinement (vetoing a peak whose
    refinement reaches a better self-repeating neighbor). When at least one
    self-repeating overlap was vetoed, it marks the frame `Ambiguous` (setting
    `repeatRejected` and raising `repeatFloor`) if `decide` picks no survivor
    or the chosen survivor falls below the highest vetoed repeating score minus
    `tieCells`. With no veto, a miss or tie leaves the result unchanged. The
    tracker never stacks zero-overlap cards by guessing.
  - Rows already marked dynamic do not accumulate `wandering_` hits (unless detected as a
    fixed overlay or boxed in above and below by pinned chrome with no page motion inside),
    and stacked full-height video feeds never self-pin from tall wandering spans, while
    compact floating animated players (`< H / 2`) keep both plain-padding edge scanning
    (across up to 6 plain blocks) and the bounded full-viewport fallback. Smooth
    low-texture stretches inside confirmed scrolling columns stay in `pageArea` while
    dynamic video is active, and non-page chrome rows (`!inArea` or outside `pageRows_`)
    are blocked in `compose`, `flushPending` and `snapshotDynamic` so unpinned flat
    headers cannot stamp over playing video.
- It never writes a row at a guessed offset. The one exception is a frame with nothing to
  compare (a blank stretch) while auto-scroll gives a hint, and only where that frame
  overlaps what the image holds. A frame that stood still is never placed on the hint.
- A frame needs 16 rows of evidence that agree. The page's last lines above a blank tail
  may have fewer: a match with at least half of them, agreeing in every lane, is taken
  when it is the only one where auto-scroll's hint says the page is, including steps over
  half a frame when there is no competing accepted far alias.
- A place found again needs `recoverCells` (0.95) agreement from its layer's cells and `recoverKeepShare` (0.80) agreement over its candidate tile area, with `keepShare` as a floor. Another place fitting within `recoverTie` (0.05) makes it ambiguous.
- Under auto-scroll's hint, a pair match outside the hint's tolerance that moved more than half the frame's height from the last placed frame also needs `recoverCells` across the whole overlap (not only the moving layer's cells), so a partial repeating look-alike cannot pass on its matching columns alone ([#2721](https://github.com/putgd/put.gd-desktop/issues/2721), [#3464](https://github.com/putgd/put.gd-desktop/pull/3464)); a real far jump with an unmasked secondary layer is then skipped and may pause as lost rather than silently stitching a wrong offset. If that off-hint move past half a frame also has an overlap that repeats verbatim inside the frame (such as an icon-only sliver several rows away at the end of a smooth-scroll notch, [#3447](https://github.com/putgd/put.gd-desktop/issues/3447)), the pair pick is refused as ambiguous and cannot be confirmed leniently by image search, because neither the hint nor the pixels point there. The other checks still apply on top, for example after skipped frames or where the image already holds every row of the frame. If such a pair match is refused, or a refused off-hint match of any size moves in the opposite direction to the hint, an image match at the same offset must pass the usual checks of a place found again ([#2734](https://github.com/putgd/put.gd-desktop/issues/2734)). On the X11 ruler page under a starved X server, a late frame of the first step was placed 452 rows up at 0.75 of its cells, against 1.00 where the page was, and the image kept 425 extra rows. While the hint itself stays within half a frame, the pair match gets no new requirement for moves of up to half a frame off the hint: under load the frames come late and the page is often some way past the hint, and a sticky header that appears while the page moves keeps a true move under `recoverCells` ([#1999](https://github.com/putgd/put.gd-desktop/issues/1999)).
- On a table of 40 px rows, an 80 px jump can leave nearly every column looking
  stationary. The retry that looks for changing content uses a lower threshold for
  moving area. If it finds no changing region, the tracker keeps the original candidates
  for the whole-overlap check. Otherwise a perfect match can disappear from that check
  ([#2626](https://github.com/putgd/put.gd-desktop/issues/2626)).
  A jump can also arrive ahead of the wheel hint. If there is no chosen match and the
  decision is unambiguous, the tracker can recover a single candidate with at least
  16 rows of evidence and at least half a frame of overlap. Its cells, bands and whole
  overlap must all agree within tolerance, and fewer than 99% of the textured cells
  may agree in place. This includes the 97–99% range where a frame can look still
  even when the hint predicts movement. The usual checks against the image still apply.
  A tie between longer moves can also leave the actual step out of the vote. On the
  repeating ruler, +257 and +261 tied in their moving tiles while the page moved +240
  ([#2638](https://github.com/putgd/put.gd-desktop/issues/2638)). A single
  longer move can also win on those tiles with less than 90% cell agreement
  ([#2644](https://github.com/putgd/put.gd-desktop/issues/2644)).
  Only a forward move can replace that weak match or resolve the tie. It must fit the wheel's
  timing estimate or arrive ahead of it by snapping to a whole number of measured
  notches. For a snap, the measured pixels per notch must be an integer, and the
  last successful wheel send must still have enough unaccounted notches. A planned
  step does not count. If four 80 px notches arrive in two frames, placing the first
  +80 leaves three notches to explain a +240 jump. A reversal or a movement that
  is not a whole number of notches clears the balance.
  Every accepted move must go farther forward. The tracker leaves out the side margins
  and cells covered by the capture bar in either frame, both when comparing the overlap
  and when checking for repeats. In the remaining columns every cell mean and sampled
  colour in the overlap must match exactly, even in plain cells. No other candidate
  may agree in 90% of the whole overlap. The tracker also looks for repeats outside
  the candidates. The new frame's first 16 rows of cell means must occur only at
  the proposed offset in the reference. The reference's first 16 rows of cell means
  must be absent from the new frame.
- A page of repeating rows can look like a scrolling pane inside a stationary
  page. On Fedora GNOME the tracker found a 400 px jump but discarded it because
  so few columns changed ([#2649](https://github.com/putgd/put.gd-desktop/issues/2649)).
  Auto-scroll keeps such a match only for a forward move with at least half a
  frame of overlap and perfect cell and band scores. The leftmost and rightmost
  moving tiles must be at least three quarters of the voting area apart. The same
  wheel, competing match and repeat checks apply as for a weak winner above, with
  three differences:

  - The step may be shorter than the wheel asked for. A busy desktop draws the page
    late. An 80 px step at a time when the wheel had asked for 166 px was taken for
    standing still, and the image lost two rows
    ([#3036](https://github.com/putgd/put.gd-desktop/issues/3036)).
  - It may also go past the wheel's estimate, by at most 40% of the frame, which is one
    wheel step of auto-scroll (`kWheelStepShare`), and only if the page moved in the
    very last frame and the wheel hasn't turned back. Auto-scroll calls a step over
    after 100 ms without a frame. On a slow desktop the page can still be moving then,
    and an image lost two rows that way
    ([#3071](https://github.com/putgd/put.gd-desktop/issues/3071)).
  - A shorter accepted match rules the step out only if it differs from the reference in
    less than 80% of its rows of tiles, 32 px each (`kLookAlikeRows`). Rows that look alike let wrong shorter
    steps be accepted too, but those differ in nearly every row. This is a second guard,
    and no test or recording needs it: where the shorter step is the right one, a longer
    one that matches everything repeats the page, and the check for repeats refuses it.
    Any other step that agrees in at least 90% of the overlap still rules it out.

  Weak matches and ties still refuse a step that comes late or goes past the estimate.
  Cell means and sampled colours must also match in the side margins.
  A fixed detail there can rule out the jump, but the margins cannot break
  a tie. A narrow pane between blank or repeating margins fails the width
  check. A wide pane with plain margins can look identical to a full page
  scrolling between the same margins.
- Among such rows the search may not list the exact step at all, only one a row beside
  it, or it picks a wrong step that agrees on the few tiles that moved with it. A page
  that had moved 240 px, exactly what the wheel asked for, was taken for standing still
  ([#3063](https://github.com/putgd/put.gd-desktop/issues/3063)). So where at least
  half of the frame looks still, but less than 99%, and no step was picked or the picked
  one agrees in less than 90% of the overlap, the frame's first 16 rows are looked up in
  the reference. The step they give must fit the wheel's estimate and pass the same proof
  as a match that looks like a scrolling pane: every cell and colour, side margins
  included, at least three quarters of the width, no other step that agrees in 90% of the
  overlap, and no repeats.
- A repeating inner pane can also win outright, or match perfectly inside
  the voting area while a mark in the margin stays put. On Mint a 400 px
  move added 426 rows and drew the mark twice
  ([#2652](https://github.com/putgd/put.gd-desktop/issues/2652)).
  When at least 70% of the textured cells agree in place and the match
  looks boxed, the tracker checks the proposed move after breaking ties.
  The tracker looks inwards from both edges for stationary columns, even
  inside the voting area. It compares cell means and sampled colours
  exactly, skipping pinned blocks and the capture bar. A fixed mark can
  rule out the jump if it disagrees at that offset and there is at least
  one plain column on each side. To let scrollbars and headers pin normally,
  the tracker checks only sparse detail. Within each column it pairs off
  rows with different means or sampled colours. It stops scanning that
  margin if the number of pairs exceeds the block height (8 by default).
  If the preceding column contradicted the jump, the tracker treats it
  as the tip of the same control and drops the margin objection. At most
  two columns may contradict the jump, since one mark can straddle a cell
  boundary.
  With or without a mark, a match below 90% band agreement that scores
  worse across the whole overlap than standing still gets one more check.
  The tracker looks up to 32 rows either side of the proposed offset for
  another nonzero offset that leaves the minimum overlap. It rejects the
  proposed move if cell means and sampled colours match exactly at that
  other offset across the voting area, skipping the capture bar in either
  frame.
  A fixed panel or a narrow strip that redraws can spoil that exact match
  ([#2657](https://github.com/putgd/put.gd-desktop/issues/2657)).
  The tracker also checks the columns of cells that changed in place in the
  voting area, ignoring pinned blocks and the capture bar. A column counts
  for an offset only if it changed in the visible overlap and its means and
  sampled colours match exactly throughout that overlap at the offset.
  The tracker rejects the proposed move if another offset in the same
  search matches at least 90% of the changed columns and more of them
  than the proposed move.
  Neither check can select a replacement. On rejection the tracker keeps
  the previous frame and hint and adds no rows. The frame cannot prove the
  page ended.
- When the expected offset breaks a tie and the pick agrees in less than 90% of the whole overlap (`wholeCells`, `kWholeShare`), the tracker may switch to another match. It does so only when exactly one other accepted match scores within `tieCells` of the pick or better, moves a nonzero, shorter distance in the same direction, and agrees in at least 90% of the whole overlap. Otherwise the pick goes on through the usual checks. At the page's end the page moves less than the step: the true +2 and a look-alike at +28 tied in their own cells, the hint chose +28 (0.47 of the whole overlap against 1.00), and the image got 26 rows too many. The switch goes only to a shorter move because a longer move leaves fewer rows to compare, and a few repeated rows can agree even at the wrong offset: on a repeating page with a panel over the true overlap, a move one period longer agreed in all of its rows ([#1999](https://github.com/putgd/put.gd-desktop/issues/1999)).
- After skipped frames, without a hint, a pair match is rejected if the frame or its reference repeats itself about as well as the pair matches (`selfRepeat`, within `kRepeatMargin` of 0.05). If the image lookup cannot find the place either, the frame is skipped, the tracker is lost under the rule above and the bar asks to scroll back; repeated rows alone do not prove the place (#1556).
- Without a hint, a pair match under `recoverCells` is also rejected, after skipped frames or not, when two things hold: the search accepted another place, and what moved with the match appears elsewhere in both frames about as well as it matched (`selfRepeat` on the tiles that moved with it, no more than `kLookAlikeMargin` (0.14) below its `bandsKept`). The image lookup may still find the frame's one place, however far back. If the lookup's strict check refuses a place, nothing there is marked as changing in place, and the next frame does not build on it. On a page whose rows share one layout, a scrollbar jump past the last screen was joined at a look-alike that agreed in 0.84 of its cells, and the image went on from there without the rows between ([#2829](https://github.com/putgd/put.gd-desktop/issues/2829)). In 160 recorded page sequences the repeats of right matches are 0.36 or more below the match. Those of look-alikes are nearly all within 0.14 of it: on the lab's page of numbered rows, drawn by Firefox, 17 of 1,934 weak look-alikes lie further below and are still joined. A limit of 0.18 is too high: a contract test then fails, because a right match beside a side pane is refused.
- The same rule also runs for a match at or above `recoverCells` when it disagrees in most rows (`disagreesInMostRows`): something doesn't fit in more than half of the 32-pixel rows in which the match compared cells, and at least two were compared. Then a second place that was first accepted and later ruled out for repeating counts too, unless the search for a narrow overlap found the match. In a folder of numbered files several places agree in 0.95 to 0.98 of the cells after a jump past the last screen, all but each row's number, and the best one was joined thousands of pixels short without a warning ([#3473](https://github.com/putgd/put.gd-desktop/issues/3473)). Rows of 64 pixels and more can have their number in too few of the 32-pixel rows for this, and numbers that look the same at the size the tracker compares, such as 20 and 30 in very plain digits, can still be taken for each other. A page that was lost can still be found again in the image where only one digit of each row differs, 100 rows too early ([#3509](https://github.com/putgd/put.gd-desktop/issues/3509)).
- Without a hint and outside steady-pace continuation (`!hinted && !mark && !expMayStand()`), a
  pair pick with `kSamePlaceRows <= |d| < H` is refused as `Ambiguous` when its moving overlap
  rests on repeating row boilerplate rather than distinctive cells (`lacksDistinctiveRows()`,
  [#3510](https://github.com/putgd/put.gd-desktop/issues/3510),
  [#3955](https://github.com/putgd/put.gd-desktop/pull/3955)). A band prefilter over every second
  anchor (`kSamePlaceRows..H/3`) skips non-repeating pages before calling `rowStep()`. On a list,
  textured cells in moving tiles (every second pixel row, skipping `closed16_` in `cur`,
  `closed_ | ghost_ | exclRef_` in `ref`, and excluded cells) are boilerplate when they match at
  least half of their in-bounds, unmasked, non-dynamic (`dynRow`) copies at `±1*step, ±2*step` in
  both frames. Agreeing boilerplate is ignored, as are boilerplate disagreements where one frame's
  value lies between the other's and its `±1`-row neighbour (a `<= 1` px vertical blend, within
  `cellTolerance`). A pick with `< 4` agreeing distinctive cells or `< 75%` distinctive agreement
  (including `distInf == 0`: an overlap with no distinctive cells is refused) sets
  `lookAlikeRefused`, clears `hasRefusedCand` if `refusedUnexplained` is set, and leaves `pairD`
  unset — forcing strict checks on any image-lookup recovery, skipping its `observeOnce` retry,
  and keeping a refused lookup out of `refusedCandPos`.
- Without a hint, standing still needs the same proof as any other step on a page that repeats. The frame isn't taken for still if something changed in more than half of the 32-pixel rows with something to compare, and it or the reference repeats itself as well as the two match in place (`overlapRepeats` at a step of 0, from the first changed row to the last). The search still runs, and a step it can prove is placed. Without one, the frame is skipped as ambiguous and the reference stays. A list with rows on two shades looks the same again after two rows: moved by a whole number of such pairs, a folder of numbered files agrees in place in 0.91 to 0.99 of its cells ([#3474](https://github.com/putgd/put.gd-desktop/issues/3474)). A clock, a caret, a small video or a lit row changes fewer rows, so the page stays at rest. So does a page that is only drawn anew, such as text with other antialiasing: it agrees at twice the cell tolerance (`kRedrawTolerance` in `ScrollTracker.cpp`), and the rule leaves it out while fewer than 0.90 of its cells (`acceptCellsStrong`) agree at the usual one. A repeating table in which some cell changes in most rows while it stands still, such as a progress bar in each row or pictures that all turn 10 to 15 levels darker, can't be told from a moved one and can end as "Lost the page". Comparing those rows at twice the cell tolerance would let the darker pictures pass, but also a moved list whose row numbers are drawn in a pale colour, and then rows go missing without a warning.
- An image-lookup match (`searchStore`) that lands outside a steady step (`skipRun_ > 0` or `|d - lastMove_| > 2`) and covers fewer than a third of a screen of the earlier written rows (`[extentLo0_, extentHi0_)`) is refused under the strict check unless the full overlap against the reference frame reaches `recoverCells` (0.95); a match that moves a full screen or more, with no overlap to compare, is always refused. Because the newest placed frame's pending rows are only partly written to the store, a lookup can otherwise match a narrow written strip while the pending rows disagree ([#3006](https://github.com/putgd/put.gd-desktop/issues/3006), [#3355](https://github.com/putgd/put.gd-desktop/pull/3355)). When refused, the frame is skipped, the tracker goes lost under the rule above, and the bar asks to scroll back instead of joining the frame silently.
- With no hint, no skipped frames in a row and a placed move before it, a pair match that turns back against that move by more than half the frame's height loses to another accepted match that goes on the way the page went. The other match must reach `recoverCells`, score no more than `recoverTie` below the turn back, move at least as many tiles, and share at least half the moving columns of whichever match has fewer. A turn back that passes the whole-overlap check (`wholeAgrees`) stays where it is, subject to the direction-change ambiguity check above ([#2699](https://github.com/putgd/put.gd-desktop/issues/2699)). For example, a person flicking back hard after a pause on a unique page is placed where the page went. On GitHub's pull request page with frames dropped, the turn back was a look-alike one table away, and taking it left every later frame a table short ([#1797](https://github.com/putgd/put.gd-desktop/issues/1797)).
- With a hint, a pick under `recoverCells` from a pair of frames is checked against the other offsets once more, because a playing video counts as disagreement and makes the page's own short step score worse than a look-alike further away ([#3152](https://github.com/putgd/put.gd-desktop/issues/3152)). If every accepted offset leaves more than a fifth of the frame's textured tiles unexplained, `searchByCells` looks at every offset once more by cells. The first look goes by bands, and a video fills whole bands. `betterStep` then compares two offsets only in the rows of tiles that both overlap. Another offset wins if it alone explains at least two tiles and eight times as many as the pick alone does, or twice as many if the driver expected it and not the pick. A tile is explained when at least 95% of its compared cells agree, with at least four compared. If the tiles don't tell the two apart, the driver's distance and direction decide. An offset fewer than 8 rows from the pick is the same place and doesn't compete. `toTheRow` then finds the winner's exact row within 7 rows. Every tile that either of two rows explains votes for the row where a larger share of its compared cells agree, so a video, which fits neither row, has few votes. The usual choice then judges the winner alone and can still refuse it. A frame the first choice refuses stays refused.
- Frames narrower or lower than 16 px (two cells, two block rows) are refused.

## Drivers

### You scroll

Nothing is injected and the pointer is not moved. No watch or rest surface is shown: over
the page there is only the ring, outside the rectangle and transparent to input (a layer
surface with an empty input region, or Shell actors that are not reactive), and the bar
where it has to sit inside the corner (it takes input only on itself). The wheel, the
touchpad, the keys and the scrollbar all reach the application. The image grows as the
page moves, at both ends: scroll above where the capture began and it grows upwards.

### Auto-scroll

Only wheel steps and pointer motion are injected, never a button, never a key, and only
while auto-scroll is on. Each injector turns stream pixels of the rectangle into its
desktop's coordinates.

| Desktop | Wheel | Pointer | Access it needs |
| --- | --- | --- | --- |
| X11 | XTest buttons 4 and 5, press and release per notch | XTest absolute motion; the user's pointer is read first and put back at the end | The XTEST extension. The loop waits up to 10 s for Ctrl, Shift, Alt and Super to be up first (Ctrl plus wheel zooms); `capture_timeout`, check `modifiers_released`, when they stay down |
| GNOME | `org.gnome.Mutter.RemoteDesktop` `NotifyPointerAxisDiscrete` on a session linked to the screen cast | `NotifyPointerMotionAbsolute` on the area stream | None, but every call must come from the D-Bus connection that created the session. The interface is private to Mutter. No owner or a refused `CreateSession` is `injection_unavailable` |
| Plasma | `org_kde_kwin_fake_input` `axis(vertical, 15.0)` per notch, after one `authenticate`; an `axis` of 0 says the wheel has come to rest | `pointer_motion_absolute` in global logical coordinates | Plasma 6.3 to 6.7: the helper's desktop entry lists the interface. 6.8 and later: open to non-sandboxed clients. Version 3 of the interface or later |
| Budgie (labwc), Hyprland | `zwlr_virtual_pointer_v1`: wheel `axis_source`, `axis_discrete` 15.0 with step 1, `frame` | `motion_absolute` mapped to the output (manager version 2 where there are several outputs) | None. Hyprland's `ecosystem.enforce_permissions` does not block it |

KWin forwards a continuous value with no discrete step, so one unit may be 15 px or a
notch depending on the application. That is why auto-scroll measures pixels per notch and
never trusts the unit.

**KWin desktop entry.** Through Plasma 6.7 KWin offers `org_kde_kwin_fake_input` (as it
does the screencast) only to a client whose executable is the first `Exec=` token of a
desktop entry that lists the interface in `X-KDE-Wayland-Interfaces`.
`packaging/linux/record.desktop.in` lists `zkde_screencast_unstable_v1,org_kde_kwin_fake_input`,
and `AppRun` writes the same list into the per-mount entry for the AppImage's
`putgd-record`. KWin caches the answer per connection. Without the entry the helper
reports `injection_unavailable` and says so. `KWIN_WAYLAND_NO_PERMISSION_CHECKS` is never
set. The AppImage also carries `libxcb-xtest.so.0` for the X11 route.

**Pace.** The first step is one notch: what the page moved, once it rests, is the distance
per notch. Only a step that began with the page at rest measures it, and a later sample
over 1.5 times the one it has is ignored: a page that lays itself out anew during a step
(GitHub in Chrome) measured 540 px for a notch of 180. Once a distance per notch is
measured, the target step is 40% of the frame's height. Until then, including after a step
that settled unmeasured, each step stays one notch. A measured step is at least one notch and at most 12, so the frames of its animation
overlap well: the tracker places small steps where 600 px bursts sometimes do not.

If the last frame repeats exactly at the planned step distance but not at one
notch, put.gd sends one notch instead. It compares the scrolling area outside
the side margins, ignoring pinned or excluded cells at either end of the
shift. The comparison needs at least 16 visible rows by default. That keeps
a late paint from looking like the page stood still. Sending three notches instead of four could still
hide a full period when a missed paint led to a one-notch retry. On the
4,320-row test page, using single notches through the repeating stretch took
57 steps instead of 30. The two nonrepeating controls kept their original pace
of 25 and 31 steps. A long repeating page can therefore exceed an external time
limit even while each movement resets the capture's ten-minute idle timer.

The first step's rest is seen on the screen. The first distance per notch is measured only
by a step that was sent after a frame that proved the page still, and that settles on another
such frame: one the tracker found where the last placed frame was (no movement with no kept
hints, or placed at offset 0). A frame it let through as still without proving it does not
count for the measurement, though it can still settle the step: the step then settles
unmeasured, before its time limit, and the next step goes on as usual. While that step has already moved, has seen no frame
for 100 ms, and neither a still frame nor its 3 s limit has settled it, the session asks for a
fresh frame. It waits for it at most 1,500 ms (the wait for Done's fresh frame) and no longer
than the step has left. If the frame shows more movement, the step keeps waiting; if it proves
the page still, the step settles, and measures if it was sent from a proved rest. With no frame, or one that proves nothing, the
step waits on. A step that reaches its 3 s limit without that proof, whether frames kept
coming or not, settles unmeasured, and a later step from a proved rest measures again. Until a
distance per notch is known, every forward step asks for that fresh frame, also one sent from
a rest nothing proved: that step measures nothing, but the frame that settles it proves the
rest the next step measures from. Without it, on a stream that sends only changes, every step after one that
settled unmeasured began unproved, and the whole capture went one notch a step: 78 steps
for 24 after a 3.5 s stall ([#2000](https://github.com/putgd/put.gd-desktop/issues/2000)). Before
this rule (#1995), a starved X server's grabs stalled 80 ms in every 100 in the middle of the
step. Taken as settled after its first frame, the step measured 27 px a notch instead of 100,
the next step of 8 notches went past what a frame can follow, and the page was lost ([#1535](https://github.com/putgd/put.gd-desktop/issues/1535)).

The next step goes only once the page has been seen at rest, as it is when a person
scrolls: a frame that shows what the last placed frame showed, at least 150 ms after the
page last moved, or no frame at all for 100 ms after the last one that moved. The step that
would measure the first distance per notch records it only from a frame that proves the page
still, as above; a frame let through as still without that proof settles it unmeasured, and
auto-scroll goes on at one notch. The second rule is for streams that send a frame only when the picture changes (KWin,
Mutter, image copy). A page that never rests gets 3 s per step.

Why: while a scroll runs on, Chrome leaves tiles of the page undrawn for a moment, black at a
fixed place in the viewport. When the next step went at 85% of the last one's way, Python's
documentation came out with 126,284 black cells from row 17,150. Seen at rest, it has none. Per 10,000 px on Plasma 6.8.2, steps from rest cost 22.4 s against 16.7 s. A
still frame alone costs 71.6 s, because KWin sends the next frame about a second later. A
step at 100% of the way, not at rest, leaves more cells unwritten (189,952).

**The pointer's visit** (#1514). Between wheel steps the pointer rests on a surface of the
helper's own, outside the rectangle: the bar where it is beside the rectangle (or inside
its corner), else a clear 32 px pad at a spot 16 px outside it (not on GNOME, where only
the Shell places windows). For a step it comes in just inside the edge it rests beyond
(48 px at the output's scale), is put there again 60 ms later (the application has to see
it enter), turns the wheel, stays 30 ms and goes back. A browser waits 80 ms after the
pointer last moved before it shows a link's address, and a visit is shorter. Where nothing
scrolls at that point, the centre a third of the way down, near the right edge and two
thirds down follow, two single notches at each. On Plasma Wayland (`kde-screencast` with
the cursor hidden), when a wheel point sits more than 84 logical pixels from its usual
rest on the bar or pad (for example after falling back past a non-scrolling sidebar or
when the bar sits inside the region), the pointer instead rests 24–36 logical pixels
beside that wheel point on the already-mapped transparent watch surface, with at least
8 logical pixels of clearance from screen edges, every 8×8 wheel hole, the bar and the
pad, where a clear spot exists; otherwise it returns to its usual rest (#2717). The
target window still receives pointer leave between steps and pointer motion on each visit,
user motion or leaving the watch surface immediately hands control back, and visits stay
well below KWin's 100-pixel Shake Cursor threshold without changing desktop settings.

Where the desktop may paint the pointer into the frames (Hyprland and Budgie), frames that
come during a visit or within 60 ms after it are left out, so the pointer never gets into
the image. A page that redraws once per wheel step shows the step only in such a frame. When
one was left out and no frame came after it, the session takes one fresh frame of the screen,
with the pointer at rest, before the step counts as still
([#2820](https://github.com/putgd/put.gd-desktop/issues/2820)).

**The hint.** Auto-scroll knows how far a step will move the page but not when, since an
application animates it. Each frame's hint is the share of the movement still owed that
its time takes up of the step's expected animation; a placed frame corrects what is owed
by what the page really did. A person's scrolling gives no hint. The tracker sums the hints
since the frame it last placed. A frame it calls still without proving it keeps that sum,
and the session does not hand the same distance out again. A step that ends without
moving the page drops what it owed on both sides
([#1543](https://github.com/putgd/put.gd-desktop/pull/1543)'s review: the sum had
grown past the frame's height). When a single wheel notch moves at least 70% of the
viewport (snap-scrolling feeds), the linear timing hint is withheld so eased snap
animations are not misclassified as off-hint jumps (#2510).

**Moving the mouse pauses it** (#1514). The helper knows where it last put the pointer.
Its active rest surface (the bar, the pad, or on Plasma for distant wheel points the watch
surface itself, #2717) reporting the pointer anywhere outside the 4-pixel rest tolerance, or
leaving with no visit sent, is the user. So is a pointer that is not where XTest left it
(X11; the server is asked, so this also works with no rest surface, as when the region fills
its output and the bar is hidden). On Plasma, Hyprland and Budgie, so is the pointer anywhere
on a clear watch surface over the output that leaves holes only at the wheel points, the bar
and the pad, other than at the helper's own watch rest spot on Plasma (#2717). On GNOME, so
is any position
the Shell extension reports other than the helper's own targets (extension 24, `pointerWatch`;
see [GNOME](../desktops/gnome.md#scrolling-capture)). The gate closes at once: nothing more is
injected, the watch and the pad go, the bar says **Paused (mouse moved)**, and the
capture follows the user. **Auto-scroll** (once the mouse has been still for 500 ms) or
`scroll.autoScroll {on: true}` turns it on again from wherever the page is.

The watch surface is new each time auto-scroll starts, and the desktop tells it where the
pointer is. On a busy desktop that report can come after the helper's first motion, with the
place the pointer had before it. Until the pointer has been seen at its rest, the first place
reported on the watch is therefore only noted. A report more than four logical pixels from it
is the user ([#2826](https://github.com/putgd/put.gd-desktop/issues/2826)).

GNOME can be late with a report too. The helper notes each target before it asks the Shell to
move the pointer there, and Mutter moves it on a thread of its own. When that thread is short of
time, the Shell still finds the pointer at the target before, at a time when the next one is
already noted. Such a report counts as the helper's own until the pointer has been seen at the
newer target ([#3338](https://github.com/putgd/put.gd-desktop/issues/3338)). A hand that moves in
that time is still seen, because it is at neither place.

A mouse on its way to the pause sign on the **Auto-scroll** button pauses auto-scroll before
it can click. After a pause by the mouse the button therefore keeps its pause sign for one
second, and for as long as a pointer that has reached it by then stays on it. A click on
that sign leaves auto-scroll off, and the button becomes the start button. The kept sign
also ends when the pointer leaves the button, when auto-scroll starts again, or when the bar
shows another state or another reason for the pause
([#2937](https://github.com/putgd/put.gd-desktop/issues/2937)).

On Hyprland the helper also asks the compositor for the cursor position while
auto-scroll runs. This can catch motion that misses both surfaces. A reply counts only
if the helper finished placing the pointer before the request and has not moved it
again or restarted auto-scroll. The reply can pause auto-scroll but cannot move
the pointer. A wheel event already sent can reach the page after the pause.

On Hyprland the helper checks the position after the pointer settles beside the
wheel point, again on the point before sending the wheel step, and once more
after the 30 ms delivery delay before moving back to rest. A movement of more
than four logical pixels pauses auto-scroll. Each check waits up to 2 seconds
for the answer, because a busy desktop can be slow to give one
([#3110](https://github.com/putgd/put.gd-desktop/issues/3110)). Until then the
helper sends nothing. Motion that a surface sees still pauses auto-scroll at
once, and **Done** and **Cancel** don't wait for the answer. If none comes in
time, or the connection to Hyprland fails, the bar says **Can’t check the
pointer** (`pausedBy: pointer_unavailable`).

Either way, the helper leaves the pointer where it is. It skips the wheel step
if it has yet to send it. If the step has gone out, the helper counts it and
skips the return to rest. The capture keeps following the page as you scroll.
A check only shows where the pointer was when the compositor sampled it.

A late answer that finds the pointer in place doesn't pause anything. The page
can finish its step while the helper waits for the check after the wheel. Frames
from that time may show the pointer, so they are left out. Only the first 250 ms
of the wait count towards the page's response time. If a late answer leaves only
one movement to see, that step isn't used to learn how long the page's animation
takes. While no step has shown that yet, the helper expects each frame after a
step's first movement to move no further than the one before.

A check that ends after more than 250 ms, with an answer or with an error, gets
a line in the debug log: how long it took, and how much of that passed before
Hyprland was asked. If the 2 seconds run out, the question is dropped, and the
log only has the pause and its reason.

If **Done** interrupts a visit on Hyprland, the helper keeps ignoring queued
frames that may show the pointer on the page. It can still pick up the last
rows from a fresh frame. It checks that the pointer is outside the capture
area before and after that grab, allowing up to 250 ms for each reply. If
either check fails, it keeps the last accepted view. It never moves the
pointer to clear the picture.

In an [earlier matched Hyprland guest test](https://github.com/putgd/put.gd-desktop/issues/1554#issuecomment-7790209108),
before these extra checks, both the nightly parent and the build with periodic
cursor checks paused on motion in
20 of 20 trials and finished on the first **Done** click in 20 of 20. These runs
showed no improvement over the parent. In five separate trials with periodic checks alone,
a single nudge inside the wheel opening never paused auto-scroll. Raw input
confirmed each nudge, but the first independent cursor query already showed
the next automatic position.

On X11 the first placement of each run discards mouse events queued
while auto-scroll was off, including after a keyboard or remote toggle.

On Wayland, if a visit moved the pointer away from the user's hand, the helper
can correct that move once as it pauses. It checks the event's age after any injection in
progress finishes. An event without a usable timestamp or more than 40 ms old
cannot trigger a correction, even when the motion followed arrival at rest by
12 ms or less.

**It hands the wheel back by itself** when the page moves up while it turns it down (you
scrolled: **Paused (scrolled)**), and when nothing scrolls at any of its wheel points
(**Nothing scrolled here**). A jump up counts as yours only if the next frame agrees: the
page stays up or goes on up. One frame placed far up and then the page back on
auto-scroll's way was a picture out of place: in one run on a starved X server,
the tracker placed a frame of the X11 test's ruler page at a look-alike far up, and auto-scroll
paused although nobody had scrolled
([#1535](https://github.com/putgd/put.gd-desktop/issues/1535)). It also hands it back when the tracker is lost and five steps
back do not find the page. Each step back is judged on at least three frames and 2.5 s,
because a lost tracker takes about a second per frame. It does the same after more than
five ways back in a row that did not make the image grow. The bar then says **Auto-scroll
lost the page** and **Scroll back a little**. Once you have scrolled back to where the image
finds the page, it says **Found the page again** (`paused`, `pausedBy: lost`), and
**Auto-scroll** carries on from there. The capture goes on following you each time.

**The end of the page.** A step that moved nothing for its response time (600 ms, or three
times the slowest answer seen, at most 3 s) is still. A second one, of one notch with
twice the patience, that also shows the page where it was in frames that arrived after its
response time, is the end, but only at the centre of the region: still steps at another
wheel point move the wheel to the centre, which keeps it from then on, and the two steps are
made again there. (A side bar that sticks once the page has moved can take the wheel for its
own list; Python's documentation in Chrome ended at 1,071 of 110,440 px before this rule.)
The stream alone does not prove the end: one that sent no frame (a damage-driven stream
while the screen is still) has nothing from after the steps, and one that went stale sends
its last picture again with new times. So every end is taken from a fresh frame of the
screen itself (image copy: a new capture session; PipeWire: the stream linked again; X11: a
grab after the call), which must show the page where it was. If the fresh frame shows movement,
auto-scroll continues. A skipped frame leads to another step or recovery. An ignored
frame cannot reuse an earlier frame's proof of stillness. On 2026-11-14 KWin twice
stopped sending new pictures while Chrome kept scrolling. The first frame after
restarting the stream arrived 33 to 56 seconds later and showed a different position.

The tracker can also return `NoMovement` while keeping the previous reference and
wheel hints (`hintsKept`). It could not establish where the new picture belongs.
On a nonblank final frame that result hands the wheel back with `pausedBy: no_movement`
and leaves `reachedEnd` false. The user can continue scrolling, finish or cancel.
When the fresh frame proves the nonblank page stayed still after both centre steps,
auto-scroll finishes the capture with `reachedEnd` true, unless a step was lost before
(below) or the way to the top moved the page and no step down has.
A blank stretch still follows the [blank-page rule](#known-limits). On the GTK 4
ruler in #2626, treating the uncertain result as proof of the end saved only 30 of
100 rows even though the screen already showed rows 18–37, numbered from zero.

**Lost wheel steps.** On Plasma the pointer leaves the page 30 ms after a wheel step. A Qt
application that is busy just then reads the pointer's arrival, the wheel and the
departure together, and drops the wheel. Two such steps looked like the end of the page
([#3229](https://github.com/putgd/put.gd-desktop/issues/3229)). So the second still step
keeps the pointer on the page until the page answers, or until about 200 ms before the step
counts as still. The first frame of that wait goes to the tracker, further ones only once
the picture changes. A change ends the wait, and the pointer leaves. Where the pointer is
painted into the frames, those frames are left out and show no answer, so the pointer
always stays 250 ms longer there.

Where a still step was followed by movement earlier in the capture, standing still proves
nothing any more, and the end has to be proved by an answer: an ordinary step up, then one
notch more down, or a single notch down where the page did not answer the step up. A page at
its end comes back to the same picture, or the tracker finds it at the same place after it
answered. Only then is it `reachedEnd`. A page that is not at its end goes on by that notch,
and the capture continues. A page that answers none of three such rounds, each with a longer
step, is handed back with `pausedBy: no_movement`. A video that plays on is not an answer;
the page has to scroll. None of these frames go into the image, so a header that slides in
on the way up stays out of it. Moving the mouse stops the check as it stops any step. A
capture that lost no step never steps up.

One case remains: an application that hangs for longer than both still steps take, about
1.8 s, and has lost no step before, still looks like a page at its end.

**Scroll to the top first** (`preferences.scrollCaptureFromTop`, off by default; it applies
to auto-scroll only) runs when auto-scroll begins before anything has moved. Steps up of
10 notches, doubled to 40 while the page moves; the top is two checked 10-notch steps that
changed nothing and a frame of the screen that agrees. Still steps prove the top only at a
wheel point where a step of the way moved the page. Where none has, the wheel may be over a
part of the page that takes no wheel, so the way tries the other wheel points, one more
step at each. Only when every point has moved nothing is the screen taken as the top (a
page already at its top, or one that does not scroll here). Auto-scroll then keeps the
point that moved the page, or looks for one from the first. At most 90 s, and the way up gives
up when no check has found the page at rest for 15 s. On pages with a playing video,
the way to the top hashes 16 horizontal bands per row and learns an in-place animation
mask only during a known-stationary window with no wheel step in flight (a 200 ms check
before the first step, or a `settleMs` zero-input cooldown plus `settleMs` observation
window after a step times out without settling — each with a bounded `+400 ms` grace
extension only when a slow source has delivered exactly one frame so far, and always
bounded by the 90 s `toTopLimitMs` deadline). A mask is committed only when consecutive
frames show no vertical scroll shift (`looksLikeVerticalScroll`), every individual masked
band column independently retains at least 6 unmasked vertically-textured unchanged rows
in `[max(H/8, firstMasked), 7*H/8)` (always excluding unproved rows above the mask), and
every contiguous run of masked columns retains at least `minEvidenceRows` (16) distinct
qualifying interior rows. Once upward steps have moved the page, only bands whose current
content arrived via a nonzero vertical displacement (`findVerticalShift`) and was not
subsequently overwritten count as evidence — so neither flat margins, independent static
sidebars (even with a blinking badge), late chrome overlays nor fixed top/bottom chrome
can vouch for a blinded scrolling column. Active upward steps and the final fresh frame also check
`looksLikeVerticalScroll` even while a mask is active, and normal upward wheel steps
and the final fresh frame still prove the top (#2510). The image then starts again with the
screen at the top; `topReached` says whether the top was proved.

A lost step looks like the top as well. In a chat whose first wheel point is a rail that takes
no wheel, each other point gets one step, and one lost there made put.gd start halfway down
([#2725](https://github.com/putgd/put.gd-desktop/issues/2725)). So every step that could confirm
the top keeps the pointer on the page until the page answers, as at the end. Where a step was
lost on the way, four still steps prove the top instead of two. A part of the page that lights
up under the pointer is no movement: what changes while the pointer comes in does not count,
and once the pointer has been gone for 150 ms, a picture that is as it was before the step makes
the step a still one. On Hyprland and Budgie, where frames that show the pointer are left out,
put.gd takes a fresh picture before it calls such a step still, if it left any out. And where
the way up moved the page but no step down does, the page has stopped answering: it is handed
back with `pausedBy: no_movement`, not called finished.

Done on the way up keeps the screen as it is then. When the mouse moves on the way up, a step
of up to 40 notches may still be gliding, faster than two frames of it can be joined. The
image then starts once the page rests, when you scroll down yourself, or three seconds after
that step at the latest ([#3099](https://github.com/putgd/put.gd-desktop/issues/3099)). Once that
step has moved the page, the page rests when nothing has changed for three times its slowest answer so far, and for at
least 150 ms: a slow browser can draw one step in two parts, 600 ms apart
([#3426](https://github.com/putgd/put.gd-desktop/issues/3426)). A step that has moved nothing yet gets the usual time to
answer, at least 600 ms.

**Switching** between the two drivers keeps the image: the tracker follows the page
through both.

### Finishing with the keyboard

Esc finishes a capture on X11: the helper reads it as an XInput 2.1 raw key press, so it
takes no key from the application (Esc also still reaches the page). On every desktop the
`scroll` hotkey pressed again finishes it, where one is bound (Settings → Hotkeys); the bar
names the key (`finishKey`). Wayland lets no client see a key it has not bound, and put.gd
binds no key for the length of a capture: on Plasma, GNOME, Hyprland and Budgie there is no
Esc, and with no `scroll` hotkey bound the bar's **Done** and the tray's **Capture scrolling
region** (which is Done during a capture) are the controls.

## The bar

| State | Says | Then |
| --- | --- | --- |
| `waiting` | Scroll the page | The finish hint (below) |
| `following` | Following | The finish hint (below) |
| `lost` | Lost the page (Auto-scroll lost the page, after it gave up) | Scroll back a little |
| `lost`, on [a video over the first screen](#a-video-over-the-first-screen) | A video fills the screen | Start again below it |
| `scrollingToTop` | Scrolling to the top… | Move the mouse to pause |
| `autoScrolling` | Auto-scrolling | Move the mouse to pause |
| `paused` | Paused (mouse moved) / Paused (scrolled) / Found the page again / Nothing scrolled here / Can’t check the pointer | Scroll, or select Auto-scroll / Scroll the page yourself |
| `resuming` | Auto-scroll in a moment… | Let go of the mouse |
| `finishing` | Saving… | |

**Auto-scroll** is disabled in `resuming`, `finishing`, `ready` and in `lost` with auto-scroll
off, because the session does not start auto-scroll while lost; its tooltip then says "Not
available while the page is lost". `ScrollBar::autoScrollAvailable` decides it for the bar and
for the `autoScrollAvailable` field of `scroll.inspect`. The bar keeps one size across all of these.

The finish hint names the keys the bar knows about (`finishKey`, one per line). With none it
says "Select Done to finish", with one key "Select Done, or press %1", with two "Select Done,
or press %1 or %2", and with more keys the earlier ones separated by commas and "or" before the
last (three keys: "press %1, %2 or %3"). On X11 the keys are Esc
and then the `scroll` hotkey where one is bound.

Beside them, the height so far. Buttons: **Auto-scroll** (a toggle), **Done** (enabled
from the first frame on, so in every state) and **Cancel**. One size for all states,
sized for the longest texts, so the buttons never move. It uses the app's style
(`putgd::Ui` roles and IconArt glyphs) and its states are in `putgd-ui-catalog`
(`scroll-bar-*`).

It goes beside the rectangle on the rectangle's own screen (below, above, left, right,
the corners outside), then on another screen. With no room anywhere (one monitor, a region
that fills it) it sits inside the rectangle's bottom-right corner, 10 px from its edges,
and the tracker is told that its rectangle (with 6 px around it, 24 px on X11 for the window
manager's shadow) is not the page (#1519, `ScrollTracker::setExcluded`): its pixels never
vote and are never drawn, and the page under it comes from frames in which it was clear. The
page's last rows beside the bar's place at the very end of the page were never clear: they
get their column's plain colour, and the result counts them in `hiddenCells` and
`hiddenRows`. The wheel is not turned over it. GNOME's Shell places it the same way. Where even the corner is too small for it, the bar is
hidden and the `scroll` hotkey, the tray and Esc on X11 finish the capture.

The finish hint names the keys that work: **Done, Esc or** the bound hotkey on X11 when both are available. When there is no room beside the region, the bar stays inside the available screen area.

### A video over the first screen

The tracker finds a page by what stayed the same. On a page that opens with a playing video
over the whole window nothing does, so the capture is lost within its first moments, and
scrolling back can't help: the video doesn't show that picture again
([#3674](https://github.com/putgd/put.gd-desktop/issues/3674)). A capture that starts below
the video works, so the bar says that, and the finished capture's note says it too. All of
this has to hold:

- The tracker is lost, and the image is at most one and a half screens tall.
- Before the page first moved, `MovingScreen` found a second of change that a video would
  give. It looks at every fourth pixel in 12 by 8 tiles, every 200 ms. In five looks in a row
  at least 20% of the tiles changed, and the box around them was large enough: 40% of the
  screen when the tracker was lost within the capture's first second, and 75% when it still
  followed the page after that. A smaller video beside other content isn't what loses
  such a page later.
- In at least half of the frames of that second that changed, the changed tiles still agree
  with the frame before (a correlation of 0.6 or more). A page that is scrolled too fast to
  follow changes everywhere too, but shows another picture with each frame.

Once the tracker is lost the page may be anywhere, so after the capture's first second nothing
more is counted. Every other loss keeps **Lost the page** (or **Auto-scroll lost the page**)
and **Scroll back a little**. So does a video that stands still for a moment at the start,
moves in less than 40% of the region or has many fast cuts in that second. On the openings
of six real pages the tracker was lost at rest in 180 of 192 starts, and 160 of those were
recognized; none of the 213 recorded captures of ordinary pages was called a video, those
that lose the page included.

## Output and limits

The image lives in a private spool file under `<data>/scroll/<id>/` (0700 directory, 0600
file), as the tracker writes it: a sparse file with room for the cap's rows and a frame
above the first frame and the cap's rows and two frames below it, page row r at file row
r plus the room above. Only rows written take disk. At the end the rows the image has are
one contiguous block of the mapped file, written as a PNG within a bound, and the spool is
deleted. When the way to the top proved the top, the spool is emptied and the image starts
there. Abandoned staging is swept at start, as for recordings. Finished files survive
helper exit until the resident has admitted them.

- **Height cap.** The image never exceeds the cap, which is the smallest of
  `preferences.scrollCaptureMaxHeight` (2,000 to 60,000, default 30,000),
  `limits.imagePixels / width` and `limits.imageBytes / (4 × width)`. The editor route has
  the same cap (#2183), so its image is never cut to the editor's 24 MP. The helper
  reports the height it applied as `appliedMaxHeight`.
- **Idle bound.** A capture with no frame placed with movement and no command for 10
  minutes ends by itself. Where a placed frame ever moved (the user's scrolling or
  auto-scroll's, over the whole session; the way to the top is not the image's movement), it
  ends as Done, the image kept, with a note. Where none ever did, the capture was forgotten:
  it ends like Cancel (the session's `Forgotten`). The helper sends `cancelled` with
  `reason: idle` and removes its files. The resident ends the operation cancelled, admits
  nothing (no save, copy, upload or History row) and closes the bar and the ring. The view
  and the operation note "Nothing was scrolled for 10 minutes, so the capture ended without
  an image."
- **Region.** On one output and at least 64 px each way (`scroll_region`).
- **Admission.** The resident checks the file (inside the session's directory, regular,
  owned, the declared size and SHA-256, the PNG header and IHDR size, bounds) and the
  result's promises (below), and re-enters the normal path as a `png` clipboard payload;
  through the editor as a one-file payload. A result that fails is `scroll_output_invalid`.
- **Done and Cancel.** Done keeps the image, in every state. Before it finishes, Done takes a
  fresh frame of the screen (the stream linked again, at most 1.5 s): KWin's region stream
  once sent the same picture 92 times while Chrome went on scrolling, and the last rows of a
  person's capture were missing. Cancel discards the files and
  leaves no History row. The helper answers a Cancel only when its worker has ended, so the
  resident remembers a Cancel that is on its way and it decides the end: other commands are
  answered `scroll_busy`; a pending Done is answered `cancelled`; a `finished` event is
  ignored and the image discarded. A Done whose image was admitted before the Cancel arrived
  has ended the session, and that Cancel gets `scroll_not_found`. Closing the control pipe,
  or the helper leaving, ends injection at once and removes the files of an unfinished capture.

## Results and end reasons

`finished`, `scroll.inspect` and the MCP result carry:

| Field | Meaning |
| --- | --- |
| `endReason`, `truncated` | What ended it, and whether the image is short of what was meant (table below) |
| `scrolledBy` | `user`, `putgd`, `both`, or `none` (nothing moved: one screen) |
| `framesPlaced`, `framesSkipped` | Frames the tracker placed (the first one included) and skipped |
| `endedLost` | The capture ended while the tracker was lost |
| `lostBy` | `video` when [a video over the first screen](#a-video-over-the-first-screen) is why it ended lost; absent otherwise. While the capture runs, `scroll.inspect` carries it as long as the bar says so |
| `reachedEnd` | Auto-scroll proved the end of the page |
| `topReached` | `false` when the way to the top was asked for and could not prove the top; absent otherwise |
| `note` | Why, for `lost_track`, `top_not_reached`, the idle bound and auto-scroll stopped at a blank stretch |
| `hiddenCells`, `hiddenRows` | Cells of the page that only the bar inside the region ever covered (filled with their column's plain colour), and the rows that hold them. `hiddenRows` also counts rows that no placed frame covered (since a frame is placed on the hint only where it overlaps the image, none should occur). Absent when there are none |
| `foundAgain` | Times the tracker lost the page while the user scrolled and found it again; included in the helper result, `scroll.inspect`, `putgd-cli` and MCP `get_scroll_capture` |
| `mismatched` | Frames that did not show what the image holds at their place or that may be joined at the wrong one, or 1 when `finish()` finds contrasting wrong-colour fills in a section whose background changed colour and no frame mismatch was counted ([below](#comparing-the-image-with-the-screen)); 0 when there are none. Reported in the same places as `foundAgain` |
| `orderUnsure` | Frames that may belong on the other side of the one before ([below](#screens-that-may-be-in-the-wrong-order)); 0 when there are none. Reported in the same places as `foundAgain` |
| `stats` | `steps`, `pixelsPerNotch` (auto-scroll's), `lowConfidenceSteps` (frames placed by expectation or on the hint), `elapsedMs`, `frames`, `recovered`, `pinnedRegions`, `framesPerSecond`, `rowsAtDone` (rows that Done's fresh frame added), and for X11 `sourceRate`: `asked` and `atEnd` (frames a second), `delivered` (the source's average frames a second while the session read, over both rates when it fell back; frames the tracker took are `framesPerSecond`), `fallback` (why it went down to 30, only when it did) and `atAsked` (while it ran at the rate asked for: `ms` and `framesTaken`, and `loopCpuMsPerFrame`, `loopWaitedMs`, `grabCpuMsPerFrame`, `grabWaitedMs`, `copyCpuMsPerFrame` and `copyWaitedMs`, the waits being time ready to run without a CPU) and `fallbackWindows` (the same fields over the two pace windows that made it go down, only when it did and both windows were measured). Either is absent when no time was measured. Their six thread-time fields are absent unless every read of the threads' times succeeded, the loop took at least one frame, and at least two grabs and two copies were measured (in `fallbackWindows`, each window needs a measurable grab interval and copy interval: one new grab and one new copy in the window when that thread had a frame before it began, or two when it had none) |

| `endReason` | `truncated` | Meaning |
| --- | --- | --- |
| `end_of_content` | false | Auto-scroll proved the end of the page and no frame was skipped, and where the way to the top was asked for, the top was proved: the page from the top (or from where it was) to its end |
| `top_not_reached` | true | The same, but the way to the top could not prove the top: the image starts partway down. `topReached` is false and `note` says why |
| `done` | false | Finished by Done, the hotkey, Esc, `scroll.stop`, the idle bound, by auto-scroll at the end of the page after skipped frames (`reachedEnd` true, `framesSkipped` above 0), or by auto-scroll at a stretch that showed nothing (`reachedEnd` false, a note): the page as far as it was scrolled |
| `lost_track` | true | Finished while the tracker was lost: the image ends where it last placed a frame, and the page went somewhere it could not follow |
| `height_cap` | true | The cap was reached first |

`lost_track` no longer ends a capture by itself: the capture waits for you to scroll back,
or for Done. The resident refuses a result that breaks these promises:
`end_of_content` without `reachedEnd`, with a skipped frame or with `topReached: false`;
`top_not_reached` without `topReached: false`; `lost_track` without `endedLost`;
`lostBy` other than `video`, or without `endedLost`;
`truncated` other than the table says; no frame placed.

`height_cap`, `top_not_reached` and `lost_track` raise a warning notification while
**Show desktop notifications** is on in Settings (titled
**Scrolling capture stopped** for `height_cap` and **Scrolling capture incomplete** for the
other two), and always put a note on the History row: "Stopped
at 30,000 px. The page continues below.", "Could not reach the top of the page. The image
starts partway down." and "Lost track of the page before finishing. The image ends where
it last matched." With `lostBy: "video"` the last one is "put.gd can't follow a page while a video
fills the screen. Scroll below the video and start a new capture." The idle bound puts "Finished by itself after 10 minutes without
scrolling." on the row with no notification (a capture in which nothing ever moved has no
row: it ends like Cancel). When the upload or the local save failed, the
row's status shows that first and the note follows after a `·`. No confirmation dialog is
ever shown.

The resident releases the helper as soon as it has validated the PNG, before the image
leaves the upload queue, so a new capture can start while the previous one still waits to
upload.

A capture that keeps nothing fails instead: `capture_timeout` (no frame in 3 s, or modifier
keys held when auto-scroll was to begin), `display_changed` (the frame size changed),
`scroll_unavailable` with `injection_unavailable` or `frame_source_unavailable` (the
desktop refused the input or the stream ended), `encoding_failed` or `input_excessive`
(the spool or the PNG). The codes and what to do are in
[errors](../user/errors.md#scrolling-capture).

A positive `foundAgain` adds a History note and, when there is no other warning and notifications are on, the notice `scroll_found_again`, titled **Scrolling capture may have gaps**: "Lost track of the page once while scrolling. Check the image for missing sections." For more than one it says "N times" instead of "once". The sentence is appended when another note exists; `endReason` and `truncated` stay unchanged. An existing warning keeps its notice kind.

### Comparing the image with the screen

The tracker places a frame by the frame before it. After one join at a look-alike every later
pair agrees, and so does a page that moved by a whole number of its stripes and was taken
for standing still ([#2828](https://github.com/putgd/put.gd-desktop/issues/2828),
[#2819](https://github.com/putgd/put.gd-desktop/issues/2819)). So the tracker also compares a frame with
the image's own pixels at the place it gave the frame (`imageFit`):

- **While the page scrolls back** over rows the image already has, at most every 200 ms
  (`kCompareEveryMs`). Only cells that moved with the page count, so a header, a side bar at its own
  pace and a film do not.
- **Once when the capture finishes**, at Done or by itself, with the newest frame that has a place,
  also one taken as not moved. Only cells that have looked the same for 250 ms (`kRestMs`) count, and
  one that has not changed since the page last moved counts as agreeing: it is as it was when the
  frame was joined.

Pinned cells, cells the tracker knows to change in place and the bar's own area are left out. So are
cells that agree and are flat on both sides; flat cells that differ count, since a block of colour is
flat but for its edges. A frame counts as `mismatched` when all of these hold: at least a third of its
rows of 32 px could be compared, fewer than 92% of the cells agree, at least 80% of the compared rows
differ, and at least 40% of the compared bands across (up to 32) differ. A row or band differs when a
tenth of its cells do. In 160 recorded captures of real pages no frame differed in more than 72% of the
rows. The last frames of #2828 and #2819 differ in 95% or more.

A frame also counts when its own step is doubtful (`doubtfulStep`). If the page moves further than a
screen between two frames, they share no rows, and the frame can still be placed where part of it
fits, such as the same column of boxes further down
([#3006](https://github.com/putgd/put.gd-desktop/issues/3006)). A step is doubted when either of
these holds:

- The compared cells that lie in whole bands, or in whole rows of 32 px, that agree throughout are
  fewer than 45% of all compared cells. A step the page really made has such bands and rows beside
  whatever changes by itself, a film for example.
- At least 32 static (non-dynamic) compared cells were checked, at least 5% of them disagree at
  redraw tolerance, and at least half of the sampled agreeing cells (at least 48 cells) repeat at
  90% or more at another shift of at least 24 rows
  ([#3355](https://github.com/putgd/put.gd-desktop/pull/3355)). Repeats inside the current or
  reference frame are compared cell by cell directly; repeats in the written image are searched for
  within ±6,000 rows (`kRepeatStoreWindow`) of the new place when at least 16 sampled whole bands
  agree, and then confirmed at the cell level against the canvas. This catches jumps onto a
  repeating table whose repeating columns keep the whole-band share above 45% while a unique column
  disagrees.

These steps are never doubted: one that agrees in at least 95% of what was compared, one of the
first two, one shorter than 40% of the screen, one as long as the step before, one that
`verifiedRedraw` proved, one that moves by at least a full screen (which has no overlap to compare),
and one placed on the wheel's hint. Pinned cells and the bar's own area are left out here too, in
both frames.

When no frame mismatch or doubtful step was counted (`mismatched == 0`), `finish()` also checks
the finished image for contrasting wrong-colour fills left in a section whose background changed
colour (`wrongColourFill`, [#3719](https://github.com/putgd/put.gd-desktop/issues/3719),
[#3727](https://github.com/putgd/put.gd-desktop/pull/3727)). Over interior rows
`[height / 2, totalHeight - height / 2)` outside static columns, a row has a switched background
when at least 8 in-area plain cells (`kMinRowBgCells`) have at least half within `binTol`
(`clamp(cellTolerance / 64, 1, 64)`) of a modal brightness that differs from the opening
background `pageCell_ / 64` by at least 56 levels (`kSwitchContrast`). An unwritten non-static
cell on such a row — either an out-of-area plain vote or a hole filled in `finish()` (excluding
bar-hidden cells) — counts as wrong-colour when its brightness differs from the row's switched
background by at least 56 levels and the cell lies within 128 rows (`kNearColRows`) of either
end of its column's contiguous span without in-area plain cells, where the 128-row window
immediately outside that end holds at least 4 sampled in-area plain cells (sampled every 4 rows,
modal within `2 * binTol` with at least half agreeing) matching the row's switched background
within `2 * binTol`, so permanent sidebars and contrasting panels stay quiet. When at least 8
interior rows (`kMinWrongRows`) each hold at least 4 such wrong-colour cells
(`kMinRowWrongCells`), `mismatched` is incremented to 1. The check runs on every capture where
`mismatched == 0`; after [#3793](https://github.com/putgd/put.gd-desktop/pull/3793) repairs
full-width colour switches, it matters mainly for colour switches that do not reach both edges
(such as a dark body inside light outer margins under fixed light bars).

Nothing is refused or drawn differently for it. A positive `mismatched` adds the History note "Parts
of this image may be missing or repeated, so check it against the page." and, when there is no
other warning and notifications are on, the notice `scroll_mismatch`, titled **Scrolling capture
may have gaps**. A positive `foundAgain` already asks for the same check, so then only its
sentence is used.

The comparison misses wrong rows that never come back on the screen: a wrong join after which the
page only goes on downwards (the last screen matches the image there), or a single frame joined above
the start. The doubt about the step itself finds some of the wrong joins after a jump past the screen,
56 of 127 in simulated captures of a real page. Auto-scroll goes downwards, so rows it leaves out on the way get no warning, such as the
two rows missing in [#3036](https://github.com/putgd/put.gd-desktop/issues/3036). The comparison
also misses damaged columns whose rows are all in place. It can warn about a good image when most of
the screen changes at rest: a paused film, or a page that swaps its content.

### Screens that may be in the wrong order

When a piece of the page appears again (a heading, an advertisement), the top of the first screen can
fit the bottom of the second one in every cell. One step down can then put the second screen above the
first ([#2804](https://github.com/putgd/put.gd-desktop/issues/2804)). The page's own step often agrees
a little less, and no rule was found that tells the two apart. So the frame stays where the tracker
puts it, and the tracker counts it in `orderUnsure` when another step has about as much for it.

This is decided on the frame's final place (`orderUnsure`), and only where the frame shares less than
half a screen with the last one and with the image, and neither the driver's step nor the pace of the
last step expects it there. The frame is counted when one of these holds:

- **Another accepted step fits the rest.** Outside the rows that the chosen place shares, the other step
  disagrees in at most a tenth of its rows of 32 px, agrees in at least the share of cells that a place
  found again needs, and has at least 80% as many agreeing cells as the chosen place. A step whose
  overlap repeats doesn't count.
- **The page moved by a part of a row.** At 125%, 150% and 175% no whole step agrees. Over an overlap at
  least twice as large, at least 92% of one screen's cells lie between two neighbouring rows of the
  other, and at most 80% agree with one row (`fitsBetweenRows`).

A positive `orderUnsure` adds the History note "Parts of this image may be in the wrong order, so check
it against the page." and, when there is no other warning and notifications are on, the notice
`scroll_wrong_order`, titled **Scrolling capture may be out of order**. The note and
the notice take the place of the `mismatched` ones, because screens in the wrong order fail that
comparison too. The note is added to the `foundAgain` note, which asks only for missing sections.

The warning doesn't come for every reversed capture, and it can come for a right one. That happens where
the page repeats at about half a screen or more and moves by more than half a screen at once: on
made-up pages that repeat every 640 rows of an 800-row screen, 32 of 75 right steps are called unsure;
at 400 rows it is 3 of 59, and at 200 and 300 rows none. When the image gave the place, its agreeing
cells are counted on every row, but those of the last screen's steps on every second one, which makes
the warning rarer there as a rule.

## Known limits

- [#1557](https://github.com/putgd/put.gd-desktop/issues/1557): small white boxes can cover content in captures you scroll yourself on Cinnamon.
- [#1558](https://github.com/putgd/put.gd-desktop/issues/1558): on Cinnamon, Firefox can redraw a scaled image when scrolling starts or stops. If the top and bottom of the overlap indicate different steps, even by one row, the picture alone cannot settle the position. The tracker can still lose the page. Scroll back to familiar content and try again once the picture settles.
- [#1547](https://github.com/putgd/put.gd-desktop/issues/1547): if even a single wheel notch moves by an exact period and no intermediate frame arrives, the pictures cannot distinguish that movement from rest.
- [#1554](https://github.com/putgd/put.gd-desktop/issues/1554): on Hyprland a short mouse movement entirely inside a wheel opening can go unseen. The page receives motion there. A nudge within the four-pixel tolerance or a move between a position sample and the next automatic action can go undetected. Delayed input can also leave the pointer away from the intended click target.
- [#3674](https://github.com/putgd/put.gd-desktop/issues/3674): a capture that starts on a playing video over the whole region keeps only that first screen. The bar says to [start again below it](#a-video-over-the-first-screen).
- [#1537](https://github.com/putgd/put.gd-desktop/issues/1537): a playing video can hold a capture you scroll yourself for minutes.
- [#2708](https://github.com/putgd/put.gd-desktop/issues/2708): at a fractional desktop scale (125%, 150%, 175%) a page that scrolls by whole logical pixels moves by a fraction of a screen row, and the tracker compares whole rows only. A step that does not land on a whole row is often skipped, so the page is lost sooner than at 100%, and a repeating page can be joined at a look-alike row without a warning. Going back to a scroll position the image already used finds the page again. At other positions it is found only where the rows land on the same fraction of a pixel, so scrolling back works less reliably than at 100%, and on a repeating page it can join at the wrong row. A sub-row matcher ([#2747](https://github.com/putgd/put.gd-desktop/pull/2747)) was taken out before it reached a stable release: in 648 simulated captures it saved 121 silently wrong images, against 10 without it ([comparison](https://github.com/putgd/put.gd-desktop/issues/2708#issuecomment-7897884958), [removal](https://github.com/putgd/put.gd-desktop/pull/2805)).
- [#3152](https://github.com/putgd/put.gd-desktop/issues/3152): beside a playing video, auto-scroll can still place a frame at a look-alike, mostly without a warning, in three cases. The driver has given no distance yet, as during the first wheel step. No step from the last frame is accepted and the frame is found in the saved image instead, where the second look doesn't run. Or the look-alike explains as much of the frame as the page's own step does. In the simulation that is 13 of 7,146 captures, against 696 before the second look. Under heavy film grain, almost half of the captures (376 of 794, 335 before) lose at least one frame.
- [#3241](https://github.com/putgd/put.gd-desktop/issues/3241): at 200%, more frames beside a video still land at a look-alike, mostly after a small scroll up beside soft colours. In the simulation that is 38 of 726 short captures, against 202 before the second look.
- [#3242](https://github.com/putgd/put.gd-desktop/issues/3242): in a 3840×2160 area, a page of rows that look alike can be joined at the wrong rows even without a video, almost always without a warning. This has been seen only in a simulation with the page enlarged four times.
- [#2832](https://github.com/putgd/put.gd-desktop/issues/2832): where lines are drawn on whole pixels but their height is a quarter pixel off a whole or half one (21.25 or 23.75 px), some lines are one row too high or too low in the image or lose a row of pixels. In the simulation every step is still followed and the place doesn't drift. At 22.5 px, the common size at 125%, every line is whole and on its row, except for the narrow columns in the next point.
- [#3263](https://github.com/putgd/put.gd-desktop/issues/3263), [#3257](https://github.com/putgd/put.gd-desktop/issues/3257): beside something that stands still, a narrow column that looks almost the same on every line can be left out below the first screen, without a warning, at any scale. Seen with Kate's line numbers in a capture of the whole window, and in Kate and Konsole with the first digit of lines that all begin with the same one.
- [#3006](https://github.com/putgd/put.gd-desktop/issues/3006): after a jump past the last screen, a look-alike that agrees in 0.95 of its cells or more can still be joined, without a warning. Before [#3355](https://github.com/putgd/put.gd-desktop/pull/3355), on a long GitHub pull request, two 600 px steps with the frame between them skipped left out 1,010 rows. A weaker look-alike is still joined when the search accepts no second place. Under the older [#2829](https://github.com/putgd/put.gd-desktop/issues/2829) look-alike check, of 446 generated jumps on a page of numbered rows, 4 end up at the wrong place, two for each reason (248 before that check); that check covers pages whose rows look alike, did nothing for a long GitHub page where part of the screen fits a wrong place and nothing repeats (11 of 400 jumps joined wrongly, as before that check), and in very small text (letters 7 px wide) left 30 of 207 jumps joined wrongly against 121 before. Refusing image-lookup matches over a narrow written strip and checking whether agreeing columns of a doubtful step repeat elsewhere ([#3355](https://github.com/putgd/put.gd-desktop/pull/3355)) stop the silent wrong joins on both recorded long GitHub burst captures (saving cleanly up to the jump with `lost_track`), cut silent one-screen-gap wrong joins from 12 to 1 on the 102 tuning captures and from 8 to 2 on a separate set of 68 captures kept back for one final run, and trim silent wrong joins on simulated jumps from 19 to 18 on the tuning set and 44 to 41 on the final set (leaving the 400-jump GitHub set above unchanged). Blocks taller than a screen that look nearly identical except for a narrow column with no other copy inside the frame or the ±6,000-row image window, or that land at a shift under 40% of a screen, can still join silently.
- [#3037](https://github.com/putgd/put.gd-desktop/issues/3037): on a fast scrollbar drag Firefox sometimes shows a frame it has not finished drawing, with the upper part still blank. The tracker treats it like any other frame. With the top 159 of 720 rows blank it found the right place and copied some of the blank spots into the image. With 509 blank it joined the frame above the page's first row.

- **A cookie banner at the bottom under a sticky header** leaves the tracker a narrow band to
  compare. On a news article in Chrome (Plasma 6.8.2) it skipped most frames, and the banner's
  colour was drawn in strips through the image while the capture ended `done`. Read
  `framesSkipped`: a capture that skipped many frames needs a look.
- **Window chrome inside the page's own rows.** Chrome as bright as the page in another
  colour is kept out of the page where it lies in rows of the screen that never change
  (a title bar, an input bar, the desktop along the region's edge;
  [#2390](https://github.com/putgd/put.gd-desktop/issues/2390),
  [#2391](https://github.com/putgd/put.gd-desktop/issues/2391)). A gap beside a pane can still take the colour of
  the rows above when the end frames lack a matching flat margin (see “A flat
  margin beside the pane” above). A plain thing as bright as the page that stays inside the page's rows,
  more than a block from their first and last row, and has no text to pin it is still
  voted like the page. Something outside the page that changes on the screen (a
  status line that fades in over a pane's foot) widens the span of rows that change to
  its own rows, and a bar between the page and it is then voted by brightness, as
  before: in the test's run with such a status line the input bar's colour is left in
  about 3,900 of the page's pixels (72,000 before). On a real desktop (Firefox, wheel
  notches drawn eased) two faults remain that this rule does not reach: after a slow
  crawl into the page's end the bar at the image's end can still come out striped or
  in pieces ([#2391](https://github.com/putgd/put.gd-desktop/issues/2391)),
  and the first screen's bar under the page can be drawn a second time right below
  the first screen, over the page's text
  ([#2458](https://github.com/putgd/put.gd-desktop/issues/2458)).
- **Pixels of a one-pixel rule beside a column that stays.** A cell that only
  ever looked the same where it was and a step away is no longer written as proved
  where the cells above or below it do not agree at the page's step, so where a thin
  vertical rule crosses such a cell it can come out in pieces (a few pixels in five of
  the 160 recorded sequences, all Firefox on Stack Overflow, where the rule was already
  in pieces).
- **A side pane is drawn as static only where it is static for the whole capture.** Each
  8-pixel column is judged by itself: one in which more than a twentieth of the cells
  change (a list that scrolls by itself, a banner that comes to cover it) goes by the
  rules for pinned parts, as before, while its neighbours can still be static. Something
  small that only the topmost frame showed in a static pane (a notice dismissed at once,
  in a capture scrolled downwards) can stay in the image. Neighbouring static columns
  are one pane with one seam. In a column not otherwise ruled out by
  the tests for motion, repetition and the last frame above,
  the count of changes rules out static drawing once more than a twentieth of its cells
  have changed; before that, an arrival needs exact pixels that moved, with an edge or in
  place of a flat row. So content the browser draws anew at each step (text at a
  fractional scale) can be painted over with the column's plain row, most likely when it
  is in an otherwise empty column for a few frames only; so can a word seen in one frame
  only, in rows that frame's step had just uncovered, unless something else in its
  column gives the column away (on a recorded Hacker News page it is the header's band
  scrolling off at the first step). A pinned part that passes the foot test above counts as
  a pane's foot even when it is an entry of the pane's list (a selected entry on another
  colour, alone, low in the pane); it is then drawn at the end, away from its list. A
  coloured part fewer than three rows high in each block it lies in, or with no stretch
  8 pixels wide free of the pane's plain row, is not taken as a foot. A
  pane cut by a column that does change (more than a twentieth of its cells) is two
  panes to the pass, each with its own seam, unless they are joined by the test for a
  shared foot above; the
  pixels between them that do not belong to either half's edge (see "The pane's edge"
  above) stay as the other rules drew them. A flat thing that comes to lie over a flat
  part of a pane in another colour, and has exactly the colour the pane shows a step
  away (a white bubble over a grey bar in a white pane), can pass the arrival test
  above; the columns in which it does are then left to the other rules for the rest of
  the capture. With put.gd's bar inside the region, a mark that appears in a pane in
  the last frame, in a cell whose source the bar covered, makes the pass leave that
  pane as the other rules drew it if the pass would draw other pixels at the mark's
  page row.
- **Pinned parts that do not line up with the tracker's 8-row blocks** can leave a row or
  two behind. A toolbar whose edge falls two rows into a block of the page keeps that
  block from being held back; a page row seen only there (after a flick past it) is
  written from the toolbar's edge. A banner that slides in at the page's own speed for a
  few frames (Wikipedia's fundraising banner in Chrome) moves like the page while it does,
  and its border can be left in the image where it arrived. A line along the frame's top
  or bottom edge (Firefox's content edge on Cinnamon, one row inside the region) is mostly
  kept out ([#1796](https://github.com/putgd/put.gd-desktop/issues/1796)). After
  the page moves, the tracker checks each row of a waiting frame's first and last 8-row
  blocks on its own: of the row's textured cells still waiting to be written, it counts
  only those whose page row is in sight and not held back where the next frame shows it.
  When at least 90% of those cells, and at least 16, look the same at the same place of the
  screen and different where their page row moved to, that row's matching cells are not
  written. Cells held back there keep their piece of the line (the scroll
  bar's column), and so does a pinned part drawn from the first screen (Firefox's link
  bubble at the bottom).
- **Frames that come far apart over a page that repeats** can still land one or more
  tables short. After losing the page during manual scrolling, the tracker no longer
  treats partial stillness as proof that the page came back. A match extending beyond
  the written image needs a second frame to confirm the movement
  ([#1847](https://github.com/putgd/put.gd-desktop/issues/1847)). Both frames
  could still fit the same wrong copy of a table if the real one lies beyond the
  captured rows ([#1823](https://github.com/putgd/put.gd-desktop/issues/1823)).
  When the tracker finds the page again while you scroll, including after auto-scroll
  hands back control, `foundAgain` adds a warning to check for missing sections.
  Recovery while auto-scroll is driving does not count. A look-alike ahead in the
  same direction after a jump of more than a screen remains possible, though it
  did not occur in the recorded frames
  ([#1797](https://github.com/putgd/put.gd-desktop/issues/1797)).
- **A header with a 1-pixel border** whose block rows are joined only by that border down the frame's edges can let
  header pixels into the captured page. The two cell columns nearest each side of the frame no longer join a held-back
  bar up or down, because the window's scroll bar there once stretched GitHub's header 280 rows down the page and those
  rows were painted flat ([#1837](https://github.com/putgd/put.gd-desktop/issues/1837)). In 8 of 4,000
  randomized scenes this left 300-486 pixels different from the expected image, roughly one row's worth.
- **A header that shows up while the steps are over half the frame** leaves page rows
  that only one frame showed clear, and a few of them can come from under it (nightly did
  the same).
- **What changes in every frame inside something that sticks** (a video advertisement in
  a sticky rail beside the Al Jazeera article in Chrome) can leave a few of its pixels in
  the page beside it, where the tracker had too little evidence to hold it back.
- **A header that sticks from the second frame on** over rows only the first frame showed
  clear can leave its own flat colour there where that colour reaches a vote lead of
  three or more: a lead of three outweighs one screen (which is what drops a notice
  dismissed after the first frame, once the page's colour under it reaches that lead).
- **An information bar above the page that closes while a banner is pinned at the
  bottom**: if the last screen kept for what is pinned still shows the banner clipped
  (no later frame replaced it), the image's last rows can lack the banner's rows the bar
  had pushed out of view (24 rows of a 64-row banner in a synthetic case, when the
  capture ended right after).
- **Something that slides in during the first frames** (Chrome's link bubble at the bottom
  left, from auto-scroll's visit with the pointer) can move by the page's step for a frame
  and be taken as the page there.
- **A blank stretch taller than the region** shows nothing that moves (fewer rows with
  texture than the tracker needs as evidence, leaving out what it has learned as pinned, the
  bar and the side margins, so a pinned header and footer do not count). Auto-scroll stops
  there: frames with nothing on them show no movement, so its steps look still, though the
  wheel may still be moving the page. It does not call that the end of the page: the capture
  ends `done` with `reachedEnd: false`, and the resident puts the note "Auto-scroll stopped
  where the page showed nothing" in History and in the result, and in a notice while
  **Show desktop notifications** is on in Settings. Your own
  scrolling past it leaves the page where the tracker cannot place it (lost) until you
  scroll back. Including the scrollbar does not help: the tracker leaves the
  side margins out of its vote.
- **The bar inside the corner** hides the page beside its place at the very end of the page:
  those cells are plain, and `hiddenCells` counts them.
- **Pages that lay themselves out anew under the viewport** while it is scrolled (a long
  GitHub pull request in Chrome, near 20,000 px) leave frames no offset explains: the
  tracker is lost. You get it back by scrolling back a little; auto-scroll goes back by its
  step up to five times and then hands the page to you.
- **While lost, the tracker looks for the frame in the whole image**: on a 20,000-row image
  that takes about a second a frame, so the bar answers slowly then.
- **Chrome under auto-scroll** can show parts of the page it has not drawn yet while it
  scrolls fast; on Python's documentation (dark theme, Plasma 6.8.2) some of them, black,
  were taken into the image below 17,000 px. Not seen in Chrome when you scroll yourself, nor
  in Firefox under auto-scroll. Firefox can do it on a fast scrollbar drag, see
  [#3037](https://github.com/putgd/put.gd-desktop/issues/3037). Open.
- **Foreign overlays** (a notification of another application over the rectangle) are
  pinned parts or changes in place to the tracker, and can be in the image. put.gd's own
  notices are handled; the Omarchy dismissal is by summary, so a card of another
  application with the same summary goes with them.
- **Hover effects** of the pointer, a tooltip and a browser's link-status bubble can be in
  the image while you scroll with the pointer over the page. Under auto-scroll the pointer
  waits outside and visits for the wheel step only.
- **Hyprland and Budgie may paint the pointer into the frames.** Under auto-scroll the
  frames of a visit and of the 60 ms after it do not go to the tracker; your own pointer
  over the page can be in the image.
- **A build with no region selector has no scroll capture, for any caller.** The Ubuntu
  24.04 DEB on KDE Wayland is built without LayerShellQt for Qt 6 (`cmake/Platform.cmake`),
  so it has no layer-shell selector and no layer-shell surfaces for the ring, the bar and
  the heartbeat. The probe reports `selection: none`, `available: false`, reason
  `region_unavailable`; the helper's `prepare` refuses on it, and the resident refuses
  `scroll.prepare` with or without `rect` as `scroll_unavailable`, reason
  `region_unavailable`, before an operation is created. The AppImage, which bundles the
  selector, works.
- **GNOME: an extension loaded before version 22** has no `scroll` hotkey
  (`helper_outdated` until the next login) and no beat. Scroll capture needs version 22 or
  later (`selectsRegions`).
- **Only vertical scrolling** exists. Horizontal scrolling, scrolling by key presses under
  auto-scroll, window and monitor targets and regions that span outputs are out of scope.
  While you scroll yourself, Page Down and the arrow keys work.

## Agent control

Every step is a session method: `scroll.capabilities`, `scroll.prepare {rect?, maxHeight?,
driver?}`, `scroll.select`, `scroll.start`, `scroll.autoScroll {id, on}` (and `scroll.pause`,
`scroll.resume`, its names from #1514), `scroll.stop` (Done), `scroll.cancel` and
`scroll.inspect`, with the MCP tools `prepare_scroll_capture`, `control_scroll_capture`
and `get_scroll_capture`. While a capture runs, `scroll.inspect` says `activity` (the bar's
state), `driver`, `paused`, `pausedBy`, `height`, `placed` and `skipped`. See
[CLI](../automation/cli.md#scrolling-capture) and [MCP](../automation/mcp.md#tools-and-effects).
`scroll.prepare` never starts by itself: select (or pass `rect`), then `scroll.start`.
Auto-scroll sends real input to whatever is under the rectangle: point it only at a window
you opened for the purpose.

## Verification

The suites and what they prove are in [Testing](https://github.com/putgd/test-harness/blob/trunk/docs/testing/testing.md#scrolling-capture-suites);
the acceptance rows are in the [acceptance matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md#scrolling-capture-rows).
