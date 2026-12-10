# Recording review layout (Gemini 4 design council draft — currently v5)

Status: **design checkpoint only.** No `src/record/` code has been changed. This document tracks the latest accepted layout from the Gemini 4 design council (currently **v5**, accepted 4–0 over v4).

Evidence records (commit-pinned):
- Initial council (Rounds 1–4, baseline + v2): [2026-12-10-review-editor-gemini-council](https://github.com/patrick-hudson/put.gd-evidence/tree/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council)
- Accepted v3 (blind 4–0 over v2): [2026-12-10-review-editor-gemini-v3](https://github.com/patrick-hudson/put.gd-evidence/tree/6cfed5dcd56695b9a0bbc1f9c4ab1fbdec227fa6/records/2026-12-10-review-editor-gemini-v3)
- Accepted v4 (blind 4–0 over v3): [2026-12-10-review-editor-gemini-v4](https://github.com/patrick-hudson/put.gd-evidence/tree/355df13c8c5af9efa91d15ef3f049661054446de/records/2026-12-10-review-editor-gemini-v4)
- Accepted v5 (blind 4–0 over v4; solo baseline 6.75): [2026-12-10-review-editor-gemini-v5](https://github.com/patrick-hudson/put.gd-evidence/tree/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5)

## Problem

The current `ReviewWindow` stacks six or seven horizontal bars beside a permanent `280 px` right sidebar (`~224,000 px²`). On an unedited clip, that sidebar holds a six-row shortcut table, leaving the video frame with roughly 36% of the window (and 28% when the `48 px` upload-limit strip opens). At `1100×700`, `EditsOverlay` shifts the stage off-center with `setRightInset(308)` and clips controls inside nested scroll areas.

## Layout

The window keeps the native desktop title bar (`visual-language.md`) and removes the permanent right sidebar. Five full-width bands fill the client area, with zero video-stage resize across tool arming, selection changes, blur warnings, or upload-limit warnings.

| Band | `1440×900` | `1100×700` | Contents |
| --- | --- | --- | --- |
| 1. Tool bar | `44 px` | `44 px` | Select, Cut, Redact, Blur, Undo, Redo; center status slot (`~620 px` at `1440`, `~420 px` at `1100`); `[Fit · N% \| 100%]` viewer toggle; flat `Edits · N ▾` popover button. |
| 2. Stage | `604 × 1440 px` | `386 × 1100 px` | Full-width `well` framing GPU-decoded video (`#2502`). Locked height across edit and alert states. |
| 3. Workbench | `44 px` (1 row) | `76 px` (2 rows) | Playback, speed, frame step, `output · source` clock, `Silent preview`; contextual inspector in the center (or Row 2); `Skim`, `Snap`, `[− \| Fit all \| +]` zoom on the right. |
| 4. Timeline | `156 px` | `142 px` | Two-tier ruler (`24 px`), `3 px` continuity rail, GPU filmstrip (`≥56 px` minimum), interval-packed cover lanes, and an `8 px` overview bar only when zoomed past `Fit all`. |
| 5. Delivery footer | `52 px` | `52 px` | `Discard…`, `Not uploaded` status and clip size on the left; 1-click `System audio`, unified format and destination capsule, `Save a copy…`, `Encrypt`, and `Upload` on the right. |

### Removed from the current window

- Permanent `280 px` right sidebar (`ReviewPanel`) and its six-row idle shortcut table.
- Client-side `40 px` title row stacked above the `52 px` tool row.
- Compact `300 px` `EditsOverlay` with nested scrollbars and `setRightInset(308)`.
- Separate `48 px` upload-limit banner that shrank the video frame from `90%` to `79%`.
- Empty `38–44 px` "No covers yet" box on unedited clips and `12 px` empty overview gutter at `Fit`.
- Persistent cover label pills on the video frame.
- Separate Format and Destination dropdowns opening the same popover, plus duplicate audio and encrypt checkboxes inside that popover.
- Four stacked "Set to playhead" buttons in the sidebar and truncated `8.2–12.6` timestamps.

## Band details

### 1. Tool bar (`StudioToolBar`, `44 px`)

- **Left:** `[Select]` (`V`), `[Cut]` (`C`), `[Redact]` (`X`), `[Blur]` (`B`), separator, `[Undo]`, `[Redo]`. `[Cut]` cuts an active time selection immediately or arms single-drag Cut Range mode on the filmstrip; it disables only while placing a cover box. `[Redact]` and `[Blur]` highlight only while placement is armed, not when an existing cover is selected.
- **Center status slot:** Shows one prioritized pill inline without shifting the stage:
  1. Placement instruction (`Draw the redaction · 0:08.2 – 0:12.6` + `[Cancel]`), or Cut Range prompt. During `armBlur`, the reversible-blur warning stays in Band 1 and the placement prompt (`Draw the blur · …` + `[Cancel]`) moves to Band 3 so both stay visible.
  2. Reversible-blur warning (`Blur may be reversible. Use Redact for private information.` + `[Use Redact]`, `warningSurface` fill with `1 px` `warning` border).
  3. Destination over-limit warning when the delivery popover is closed (`May be about 416 MB. Catbox accepts up to 200 MB.` + `[Upload to Litterbox instead]`, tightened at `1100×700` to `~416 MB (Catbox limit: 200 MB)` + `[Upload to Litterbox]`).
  4. Decode or export errors and saved-copy receipts (`Saved copy` + `[Show in folder]` + `[Copy path]`).
  5. Arrow-key ownership note (`Arrows move cover · Esc for frames` or `Arrows pan video · Esc for frames`).
- **Right:** `[Fit · N% | 100%]` segmented viewer zoom switch and `[Edits · N ▾]` (hidden when `N == 0`, neutral count badge). Opening `Edits` shows a `304 px` child `QFrame` list with a `1 px` `borderStrong` outline and no blur shadow. Rows list every Trim, Cut, and Cover in source order with full `m:ss.s–m:ss.s` spans. The trailing `28×28 px` reset/remove icon appears only on the selected row, focused row, or after `150 ms` hover. Clicking a cover row selects it, seeks to it, and closes the popover so top-right cover handles stay unobstructed.

### 2. Stage (`FrameView`)

- Active committed covers stay painted at export opacity during new cover placements so covered text is never revealed while drawing another box.
- Selected cover outlines draw `1.5 px` outside the mask bounds (`2 px` `#E8B66D` + `1 px` `#121212` outer hairline) for contrast on both dark and light footage.
- Boxes `≥36 px` tall and wide show eight resize handles; thinner boxes hide mid-edge handles along the short axis and cap inward resize hit zones at 25% of box thickness so dragging still moves the box.
- When the playhead is outside a selected cover's time span, a dashed dual-contrast outline marks its position on the frame.

### 3. Mid-deck workbench (`WorkbenchBar`)

- On resize or font change, `WorkbenchBar` checks `leftHint + maxInspectorWidth() + rightHint + gaps` using the widest inspector page (`Blur`) and worst-case edited clock width. If it fits, every state uses one `44 px` row; otherwise every state uses two `Ui::scaled(38)` rows on the same `surface` fill. Selecting different edits never changes bar height or shifts the video frame.
- **Left:** Play/Pause (`Space`), fixed-width speed button (`1× ▾`), film-frame step buttons (`frame-back` / `frame-forward`, distinct from boundary-jump arrows), `output · source` clock (`0:00.0 / 0:32.0 output` unedited; `0:07.8 / 0:20.3 output · source 0:10.4` edited), and `Silent preview` (shortened to `Silent` while editing so the muted speaker icon never reads as a toggle).
- **Center (or Row 2):**
  - Idle: `Drag filmstrip to select · I O trim · C cut · X redact`.
  - Time selection: `[Cut]`, `[Redact]`, `[Blur]`, `[Clear]`. While Band 1 placement is armed, Band 3 shows `Selected time · 0:08.2 – 0:12.6 · 4.4 s · [Clear]` without repeating the tool buttons.
  - Trim, Cut, Redaction, and Blur all share one `BoundaryControl` grammar: `Starts [⇤ | m:ss.s | Here]` and `Ends [⇥ | m:ss.s | Here]` (`32×30 px` jump buttons; `Here` sets the edge to the current playhead, tooltip `Set start/end to current playhead (I/O)`).
  - Cut adds `[Play across]` and secondary `[Restore]`. Covers add `[Redact | Blur]` and `[Remove]`; Blur adds a wheel-safe `[− | 16 px | +]` strength stepper (`350 ms` coalesced).
- **Right:** `Skim` (`S`), `Snap` (`N`), and `[− | Fit all | +]` timeline zoom stepper.

### 4. Timeline (`FilmstripTimeline`)

- **Two-tier ruler (`24 px`):** Source timestamps sit in the top `14 px`; ticks, playhead cap, and skim flag sit in the bottom `10 px`. At `0:00.0`, the playhead sits inside the Trim In bracket (`stripLeft + 11 px`) instead of splitting it.
- **Continuity rail (`3 px`):** Quiet neutral when unedited; `accent` over kept spans and `borderStrong` (35% alpha) over excluded spans once trimmed or cut.
- **Locked deck height (`156 px` default, `142 px` compact):** With zero covers, the filmstrip uses the full height (`114 px` / `100 px`). When covers exist, the filmstrip yields internally to interval-packed cover lanes (`82 px` + 1 lane, or `58 px` + 2 overlapping lanes at `1440×900`; capped at 1 lane + `+N` below `150 px` deck height) so the filmstrip stays `≥56 px` even with the `8 px` zoom overview bar.
- **Cuts and playhead:** Cut spans use a translucent dark scrim (`rgba(20, 20, 20, 0.62)` + subtle stripes) in both Dark and Light themes so thumbnails stay recognizable. A `18 px` `✂ 6.5 s` tag sits flush at the top seam (`top: 2 px`). The playhead stroke stops at `stripRect().bottom()` and never crosses cover labels. Unselected cover bars use `controlOutline` borders in both themes.

### 5. Delivery footer (`DeliveryFooter`) and output popover (`DeliveryPopover`)

- **Left:** Isolated `Discard…` (disabled while encoding), divider, `Not uploaded` (or `Saved copy`) · `0:20.3 kept · ~14.2 MB` (omits `kept` when unedited).
- **Right (causal order):**
  1. `[System audio]` toggle (calm neutral active fill `pal.selected` + `pal.borderStrong`, reserving amber for `Encrypt`, warnings, and edit marks; disabled for GIF/WebP with tooltip).
  2. Unified `[MP4 · H.264 │ Project archive · Shared link ▾]` capsule (drops codec label below `1200 px`, keeps `· Shared link` / `· Private upload`; shows `warning` border and icon when over destination limit).
  3. `[Save a copy…]`.
  4. Divider, `[Encrypt]` toggle (amber border + `warningSurface` wash when on; stays clickable with an info indicator when Catbox >64 MB split encryption is blocked so clicking explains why).
  5. Sole primary button: `[Upload]` (stays enabled on pre-export estimates per `recording.md`; disables only on exact exported size refusal, unsupported file type, or active cover placement).
- **During export:** Right controls swap for a determinate `QProgressBar` (`Saving copy… 64%` or `Preparing upload… 64%`) + `[Cancel]`.
- **Output & destination popover (`384 px` wide, max `410 px` tall, `QFrame` + `QScrollArea`, `1 px` `borderStrong` outline, no blur shadow):**
  - 4-way format selector (`MP4 | WebM | GIF | WebP`) and side-by-side `H.264` / `H.265` codec cards with size estimates (GIF/WebP shows `Max 60 s · 1280 px` + `[Trim to 60 s]` if over).
  - Flat destination rows showing limits and expiry (`Litterbox · Shared link — Expires in 72 hours · Up to 1 GB`).
  - Pinned over-limit advisory outside the scroll area. `[Try H.265]` appears only when `h265EstimateBytes <= destinationLimitBytes`.
  - No duplicate audio or encrypt checkboxes. Auto-dismisses on press in `FilmstripTimeline` or `WorkbenchBar`.

### Interaction and agent parity

- Preserves pointer physics and keyboard bindings from `overlay-and-review.md`, fixes silent `1.5 s` skim expiry, returns arrows to frame stepping on empty-canvas click or `Esc`, and keeps `Ui::choiceBox()` / `Ui::wheelSafe<T>()` everywhere except `FilmstripTimeline`.
- Keeps full `recording.review` and MCP parity (`panel` opens `EditsLedgerPopup`, `armCut` arms Cut Range mode, `setAudio` toggles audio, `deliveryPopover` opens/closes `DeliveryPopover`).
- Uses `putgd::Ui`, `Ui::paintRoundedBox` / `Ui::roundedClip` / `Ui::roundedPath`, `putgd::IconArt` glyphs, and `src/strings/en/record.toml`.

## Visual mocks (commit-pinned in `put.gd-evidence`)

### Before (`origin/nightly`) vs. Accepted v5

- Open (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/30-review.png) · [v5](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/open-dark.png)
- Open (Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/33-review-light.png) · [v5](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/open-light.png)
- Editing (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31-review-edit.png) · [v5](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/edit-dark.png)
- Editing (Light `1440×900`): [v5](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/edit-light.png)
- Placing Redact (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31a-review-placing.png) · [v5](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/placing-dark.png)
- Blur selected + warning: [before (Dark)](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31b-review-blur-selected.png) · [v5 (Light)](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/blur-light.png)
- Upload limit & destination popover: [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/43-review-upload-limit.png) · [v5 popover](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/export-dark.png) · [v5 compact banner](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/limit-compact-dark.png)
- Compact (`1100×700`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/32-review-compact.png) · [v5](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/compact-dark.png)
- Exporting progress (`1440×900`): [v5](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5/exporting-dark.png)

## Council scores (Rounds 2–4 & v3 vs. v2)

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

### Optimization Pass 1 — Blind head-to-head: v2 (`Q`) vs. v3 (`P`)

| Reviewer | v2 (`Design Q`) | **v3 (`Design P`)** | Margin (P − Q) |
| --- | ---: | ---: | ---: |
| Gemini 4 Neon | 7/10 | **8/10** | +1 |
| Gemini 4 Hydrogen | 6/10 | **8/10** | +2 |
| Gemini 4 Carbon | 7/10 | **9/10** | +2 |
| Argon (orchestrator) | 8/10 | **9/10** | +1 |
| **Mean (all 4 seats)** | **7.00/10** | **8.50/10** | **+1.50 (4–0)** |

### Optimization Pass 2 — Blind head-to-head: v3 (`R`) vs. v4 (`S`)

| Reviewer | v3 (`Design R`) | **v4 (`Design S`)** | Margin (S − R) |
| --- | ---: | ---: | ---: |
| Gemini 4 Neon | 7/10 | **8/10** | +1 |
| Gemini 4 Hydrogen | 7/10 | **8/10** | +1 |
| Gemini 4 Carbon | 7/10 | **8/10** | +1 |
| Argon (orchestrator) | 7/10 | **9/10** | +2 |
| **Mean (all 4 seats)** | **7.00/10** | **8.25/10** | **+1.25 (4–0)** |

### Optimization Pass 3 — Blind A/B (`v4` vs. `v5`) & Independent Solo (`v5`)

| Reviewer | A/B: v4 (`V`) | **A/B: v5 (`U`)** | A/B Margin | **Solo: v5 (Absolute)** |
| --- | ---: | ---: | ---: | ---: |
| Gemini 4 Neon | 6/10 | **8/10** | +2 | **7/10** |
| Gemini 4 Hydrogen | 6/10 | **8/10** | +2 | **7/10** |
| Gemini 4 Carbon | 7/10 | **9/10** | +2 | **6/10** |
| Argon (orchestrator) | 8/10 | **9/10** | +1 | **7/10** |
| **Mean (all 4 seats)** | **6.75/10** | **8.50/10** | **+1.75 (4–0)** | **6.75/10** |
