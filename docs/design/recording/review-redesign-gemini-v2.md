# Recording review layout (Gemini 4 design council draft — currently v6)

Status: **design checkpoint only.** No `src/record/` code has been changed. This document tracks the latest accepted layout from the Gemini 4 design council (currently **v6**, accepted 4–0 over v5 in blind A/B with `8.00` vs `6.00`, and `7.00/10` independent Solo vs `6.75/10` for v5).

Evidence records (commit-pinned):
- Initial council (Rounds 1–4, baseline + v2): [2026-12-10-review-editor-gemini-council](https://github.com/patrick-hudson/put.gd-evidence/tree/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council)
- Accepted v3 (blind 4–0 over v2): [2026-12-10-review-editor-gemini-v3](https://github.com/patrick-hudson/put.gd-evidence/tree/6cfed5dcd56695b9a0bbc1f9c4ab1fbdec227fa6/records/2026-12-10-review-editor-gemini-v3)
- Accepted v4 (blind 4–0 over v3): [2026-12-10-review-editor-gemini-v4](https://github.com/patrick-hudson/put.gd-evidence/tree/355df13c8c5af9efa91d15ef3f049661054446de/records/2026-12-10-review-editor-gemini-v4)
- Accepted v5 (blind 4–0 over v4; solo baseline 6.75): [2026-12-10-review-editor-gemini-v5](https://github.com/patrick-hudson/put.gd-evidence/tree/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5)
- Accepted v6 (blind 4–0 over v5; solo 7.00): [2026-12-10-review-editor-gemini-v6](https://github.com/patrick-hudson/put.gd-evidence/tree/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6)

## Problem

The current `ReviewWindow` stacks six or seven horizontal bars beside a permanent `280 px` right sidebar (`~224,000 px²`). On an unedited clip, that sidebar holds a six-row shortcut table, leaving the video frame with roughly 36% of the window (and 28% when the `48 px` upload-limit strip opens). At `1100×700`, `EditsOverlay` shifts the stage off-center with `setRightInset(308)` and clips controls inside nested scroll areas.

## Layout

The window keeps the native desktop title bar (`visual-language.md`) and removes the permanent right sidebar. Five full-width bands fill the client area with uniform `Ui::scaled(36)` primary controls (`Ui::scaled(32)` timeline-header options) and zero video-stage resize across tool arming, selection changes, blur warnings, or upload-limit warnings.

| Band | `1440×900` | `1100×700` | Contents |
| --- | --- | --- | --- |
| 1. Tool bar | `48 px` | `48 px` | Select, Cut, Redact, Blur, Undo, Redo; expanding center status/warning slot; `[Fit · N% \| 100%]` viewer toggle; flat `Edits · N ▾` popover button. |
| 2. Stage | `578 × 1440 px` (`Fit · 51%`) | `386 × 1100 px` (`Fit · 34%`) | Full-width `well` framing GPU-decoded video (`#2502`). Locked height across edit and alert states. |
| 3. Workbench | `48 px` (1 row) | `48 px` (1 row) | Playback, speed, frame step, output clock; `1 px` divider; in-place contextual inspector (`Idle`, `Time selection`, `Trim`, `Cut`, `Redaction`, `Blur`, `Placing`, or `Exporting` summary). |
| 4. Timeline | `174 px` | `166 px` | `34 px` Timeline Header (`Source` playhead time + `Silent preview` left; `[✓ Skim]`, `[✓ Snap]`, `[− \| Fit all ▾ \| +]` right), `22 px` two-tier ruler (`0:00` through clip duration), `3 px` continuity rail (when trimmed/cut), GPU filmstrip, interval-packed cover lanes, and `8 px` overview bar when zoomed past `Fit all`. |
| 5. Delivery footer | `52 px` | `52 px` | `Discard…`, `Not uploaded` status and clip size on the left; local save cluster (`System audio`, `FormatPopover` trigger, `Save a copy…`), divider, and upload cluster (`DestinationPopover` trigger, `Encrypt`, sole primary `Upload`) on the right. |

### Removed from the current window

- Permanent `280 px` right sidebar (`ReviewPanel`) and its six-row idle shortcut table.
- Client-side `40 px` title row stacked above the `52 px` tool row.
- Compact `300 px` `EditsOverlay` with nested scrollbars and `setRightInset(308)`.
- Separate `48 px` upload-limit banner that shrank the video frame from `90%` to `79%`.
- Empty `38–44 px` "No covers yet" box on unedited clips and `12 px` empty overview gutter at `Fit`.
- Persistent cover label pills on the video frame.
- Oversized combined delivery popover and duplicate audio/encrypt checkboxes, replaced by separate `FormatPopover` and `DestinationPopover` frames that never overlap the video frame.
- Four stacked "Set to playhead" buttons in the sidebar and truncated `8.2–12.6` timestamps.

## Band details

### 1. Tool bar (`StudioToolBar`, `48 px`)

- **Left:** `[Select]` (`V`), `[Cut]` (`C`), `[Redact]` (`X`), `[Blur]` (`B`), separator, `[Undo]`, `[Redo]`. `[Select]` stays labeled at desktop and normal compact widths, collapsing to icon-only only when measured slot width collides with a Band 1 warning plus `[Edits · N ▾]`. `[Cut]` cuts an active time selection immediately or arms single-drag Cut Range mode on the filmstrip. `[Redact]` and `[Blur]` highlight only while placement is armed.
- **Center status slot:** Shows one prioritized pill inline without shifting the stage:
  1. Placement prompt (`Draw the redaction · 0:08.2 – 0:12.6` + `[Cancel]`, `Draw the blur · …` + `[Cancel]`, or Cut Range prompt). `[Cancel]` stays anchored in Band 1 across every placement mode; during `armBlur`, Band 3 holds the reversible-blur warning + `[Switch to Redact]`.
  2. Reversible-blur warning when an existing `Blur` cover is selected (`Blurred text can sometimes be recovered. Use Redact for secrets.` + `[Convert to Redact]`).
  3. Destination limit warning when `DestinationPopover` is closed (`May be about 416 MB. Catbox max 200 MB.` + `[↑ Upload to Litterbox (72h)]`).
  4. Decode errors, export failures, post-export exact-size refusal (`recording.md`), and saved-copy receipts.
  5. Quiet borderless arrow-key ownership cue (`Arrows move the box · Esc for frames` or `Arrows pan video · Esc for frames`).
- **Right:** `[Fit · N% | 100%]` segmented viewer zoom switch and `[Edits · N ▾]` (hidden when `N == 0`, neutral count badge). Opening `Edits` shows a `304 px` child `QFrame` list with a `1 px` `borderStrong` outline, full `m:ss.s – m:ss.s` spans, and always-reachable quiet trailing `↺`/`🗑` row actions. Clicking any row selects it, seeks to it, and closes the popover.

### 2. Stage (`FrameView`)

- Committed covers stay painted at 100% export opacity during new cover placements.
- Active drag placement previews 100% solid `#000000` for `Redact` and the live Gaussian blur kernel for `Blur` inside a `1 px` outer guide (`overlay-and-review.md`).
- Selected covers draw a flush dual-contrast outer ring (`#121212` + `#E8B66D` + `#121212`) with eight handles on boxes `≥36 px` tall and four sleek `6 px` corner handles on single-line covers (`<26 px` tall) so adjacent lines stay readable.

### 3. Mid-deck workbench (`WorkbenchBar`, `48 px`)

- Moving `Source` time, `Silent preview`, `Skim`, `Snap`, and timeline zoom into Band 4's Timeline Header frees `~340 px` in Band 3 so transport plus the contextual inspector sit on one `48 px` row (switching cleanly to an invariant 2-row layout at `150%` text without mid-edit shifts).
- **Left:** Play/Pause (`Space`), fixed-width speed button (`1× ▾`), distinct frame-step buttons (`frame-back` / `frame-forward`), and output clock (`0:07.8 / 0:20.3`).
- **Center:** Separated by a `1 px` divider. Trim, Cut, Redaction, and Blur share one `BoundaryControl` grammar with distinct widget roles: `[⇤]` / `[⇥]` jump button, framed editable `QLineEdit` timestamp, and `[▼| Here]` playhead-mark button. Blur adds an explicit `Strength` `[− | 16 px | +]` read-only stepper. During export, Band 3 displays a readable summary (`Exporting · MP4 (H.264) · System audio · 4 edits applied`) instead of a stale inspector.

### 4. Timeline (`FilmstripTimeline`, `174 px` / `166 px`)

- **Timeline Header (`34 px`):** `Source m:ss.s · Silent preview` on the left (omitting `Source` when unedited); unified neutral checked `[✓ Skim]` (`S`), `[✓ Snap]` (`N`), and `[− | Fit all ▾ | +]` zoom stepper on the right.
- **Ruler (`22 px`) & `11 px` trim gutters:** Shows `0:00` through the final clip duration (`0:32` / `3:14`). Unedited trim brackets render in neutral charcoal/stone and light up amber once trimmed.
- **Continuity rail (`3 px`):** Shown only when trimmed or cut.
- **Filmstrip & cover lanes:** Translucent dark scrims on trims and cuts in both Dark and Light themes, `28 px` minimum bar width for short covers, and a subtle playhead indicator behind the cover lane.

### 5. Delivery footer (`DeliveryFooter`, `52 px`) and focused popovers

- **Left:** `Discard…` (borderless quiet disabled while exporting), divider, `Not uploaded` (or `Saved copy`) · live kept duration and estimate.
- **Right:** Local cluster (`[✓ 🔊 System audio]`, `[🎬 MP4 · H.264 ▾]` opening `FormatPopover`, `[Save a copy…]`) separated by a divider from Upload controls (`[Destination · Sharing ▾]` opening `DestinationPopover`, `[🔒 Encrypt]` or quiet clickable `[🔒 Encrypt ⓘ]` with local callout when unavailable, and sole neutral primary `[↑ Upload]`).
- **During export:** No blanket band opacity wash; clocks and ruler stay readable while interactive controls use standard disabled colors and the right footer swaps for a `340×36 px` `ExportProgressBar` backed by `progress.exportFraction` + `[Cancel]`.

### Interaction and agent parity

- Preserves pointer physics and keyboard bindings from `overlay-and-review.md`, fixes silent `1.5 s` skim expiry, returns arrows to frame stepping on empty-canvas click or `Esc`, and keeps `Ui::choiceBox()` / `Ui::wheelSafe<T>()` everywhere except `FilmstripTimeline`.
- Keeps full `recording.review` and MCP parity (`panel`, `armCut`, `setAudio`, `formatPopover`, `destinationPopover`).
- Uses `putgd::Ui`, `Ui::paintRoundedBox` / `Ui::roundedClip` / `Ui::roundedPath`, `putgd::IconArt` glyphs, and `src/strings/en/record.toml`.

## Visual mocks (commit-pinned in `put.gd-evidence`)

### Before (`origin/nightly`) vs. Accepted v6

- Open (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/30-review.png) · [v6](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/open-dark.png)
- Open (Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/33-review-light.png) · [v6](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/open-light.png)
- Editing (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31-review-edit.png) · [v6](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/edit-dark.png)
- Editing (Light `1440×900`): [v6](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/edit-light.png)
- Placing Redact / Blur (`1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31a-review-placing.png) · [v6 redact](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/placing-dark.png) · [v6 blur](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/arm-blur-dark.png)
- Blur selected + warning: [before (Dark)](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31b-review-blur-selected.png) · [v6 (Light)](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/blur-light.png)
- Popovers & upload limit: [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/43-review-upload-limit.png) · [v6 destination](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/export-dark.png) · [v6 format](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/format-dark.png) · [v6 compact banner](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/limit-compact-dark.png)
- Compact (`1100×700`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/32-review-compact.png) · [v6](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/compact-dark.png)
- Exporting progress (`1440×900`): [v6](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6/exporting-dark.png)

## Council scores (Rounds 2–4 & Optimization Passes 1–4)

Seats (strictly Gemini 4): Gemini 4 Neon (`xhigh`), Gemini 4 Hydrogen (`xhigh`), Gemini 4 Carbon (`high`), Argon (orchestrator) (`antigravity / gemini-pro-orchestrator-argon`, `xhigh`). All rounds were blind, with no target score. `*` marks a seat scoring its own anonymized proposal.

### Round 2 — Blind scoring of Round 1 proposals (`A=Carbon, B=Neon, C=Argon (orchestrator), D=Hydrogen`)

| Reviewer | Cand. A (Carbon) | Cand. B (Neon) | Cand. C (Argon (orchestrator)) | Cand. D (Hydrogen) |
| --- | ---: | ---: | ---: | ---: |
| Gemini 4 Neon | 7 | 8* | 5 | 6 |
| Gemini 4 Hydrogen | 7 | 7 | 5 | 6* |
| Gemini 4 Carbon | 7* | 7 | 6 | 5 |
| Argon (orchestrator) | 9 | 8 | 7* | 7 |
| **Mean (all 4 seats)** | **7.50** | **7.50** | **5.75** | **6.00** |
| **Mean (excl. author)** | **7.67** | **7.33** | **5.33** | **6.00** |

### Round 3 — Blind scoring of Converged v1

| Reviewer | Converged v1 |
| --- | ---: |
| Gemini 4 Neon | 6/10 |
| Gemini 4 Hydrogen | 6/10 |
| Gemini 4 Carbon | 7/10 |
| Argon (orchestrator) | 8/10 |
| **Mean (all 4 seats)** | **6.75/10** |

### Round 4 — Blind head-to-head: Carbon R1 (`X`) vs. Converged v2 (`Y`)

| Reviewer | Proposal X (Carbon R1) | Proposal Y (Converged v2) | Margin (Y − X) |
| --- | ---: | ---: | ---: |
| Gemini 4 Neon | 6/10 | **8/10** | +2 |
| Gemini 4 Hydrogen | 5/10 | **8/10** | +3 |
| Gemini 4 Carbon | 6/10* | **8/10** | +2 |
| Argon (orchestrator) | 7/10 | **9/10** | +2 |
| **Mean (all 4 seats)** | **6.00/10** | **8.25/10** | **+2.25** |
| **Mean (excl. X author Carbon)** | **6.00/10** | **8.33/10** | **+2.33** |

### Optimization Passes 1–4 (Blind A/B vs. Previous Best + Independent Solo from v5)

| Pass | Candidate | Blind A/B (New vs. Prev) | Blind A/B Votes | Independent Solo (Neon / Hydrogen / Carbon / Argon (orchestrator)) |
| --- | --- | --- | --- | --- |
| Pass 1 | **v3** vs. v2 | **8.50** vs. 7.00 (+1.50) | 4–0 | — |
| Pass 2 | **v4** vs. v3 | **8.25** vs. 7.00 (+1.25) | 4–0 | — |
| Pass 3 | **v5** vs. v4 | **8.50** vs. 6.75 (+1.75) | 4–0 | **6.75/10** (`7 / 7 / 6 / 7`) |
| Pass 4 | **v6** vs. v5 | **8.00** vs. 6.00 (+2.00) | 4–0 | **7.00/10** (`7 / 7 / 7 / 7`) |
