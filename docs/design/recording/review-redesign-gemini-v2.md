# Recording review layout (Gemini 4 design council draft — currently v14)

Status: **design checkpoint only.** No `src/record/` code has been changed. This document records the latest accepted layout from the Gemini 4 design council (currently **v14**, accepted 4–0 over v13 in blind A/B with `8.50` vs `6.25`, and a new high of **`7.50/10`** independent Solo: `7 / 7 / 8 / 8`).

Evidence records (commit-pinned):
- Initial council (Rounds 1–4, baseline + v2): [2026-12-10-review-editor-gemini-council](https://github.com/patrick-hudson/put.gd-evidence/tree/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council)
- Accepted v3 (blind 4–0 over v2): [2026-12-10-review-editor-gemini-v3](https://github.com/patrick-hudson/put.gd-evidence/tree/6cfed5dcd56695b9a0bbc1f9c4ab1fbdec227fa6/records/2026-12-10-review-editor-gemini-v3)
- Accepted v4 (blind 4–0 over v3): [2026-12-10-review-editor-gemini-v4](https://github.com/patrick-hudson/put.gd-evidence/tree/355df13c8c5af9efa91d15ef3f049661054446de/records/2026-12-10-review-editor-gemini-v4)
- Accepted v5 (blind 4–0 over v4; solo 6.75): [2026-12-10-review-editor-gemini-v5](https://github.com/patrick-hudson/put.gd-evidence/tree/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5)
- Accepted v6 (blind 4–0 over v5; solo 7.00): [2026-12-10-review-editor-gemini-v6](https://github.com/patrick-hudson/put.gd-evidence/tree/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6)
- Accepted v7 (blind 4–0 over v6; solo 7.25): [2026-12-10-review-editor-gemini-v7](https://github.com/patrick-hudson/put.gd-evidence/tree/8ad0a19bd325037c350abd1b7004511e7bcdc910/records/2026-12-10-review-editor-gemini-v7)
- Accepted v8 (blind 4–0 over v7; solo 7.00): [2026-12-10-review-editor-gemini-v8](https://github.com/patrick-hudson/put.gd-evidence/tree/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8)
- Accepted v9 (blind 4–0 over v8; solo 6.25): [2026-12-10-review-editor-gemini-v9](https://github.com/patrick-hudson/put.gd-evidence/tree/da1c18553de026790e0ca5be747c16a944b07670/records/2026-12-10-review-editor-gemini-v9)
- Accepted v10 (blind 4–0 over v9; solo 6.75): [2026-12-10-review-editor-gemini-v10](https://github.com/patrick-hudson/put.gd-evidence/tree/a70f1f14c25cfd1a7d064039af290dc94a449a59/records/2026-12-10-review-editor-gemini-v10)
- Accepted v11 (blind 4–0 over v10; solo 7.00): [2026-12-10-review-editor-gemini-v11](https://github.com/patrick-hudson/put.gd-evidence/tree/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11)
- Accepted v12 (blind 4–0 over v11; solo 7.00): [2026-12-10-review-editor-gemini-v12](https://github.com/patrick-hudson/put.gd-evidence/tree/69f1b72d6c5cba263ffaf1143a54500009edf116/records/2026-12-10-review-editor-gemini-v12)
- Accepted v13 (blind 4–0 over v12; solo 7.25): [2026-12-10-review-editor-gemini-v13](https://github.com/patrick-hudson/put.gd-evidence/tree/64bd07052b48afb93e567c3c29bc9227eb0c7eba/records/2026-12-10-review-editor-gemini-v13)
- Accepted v14 (blind 4–0 over v13; solo 7.50): [2026-12-10-review-editor-gemini-v14](https://github.com/patrick-hudson/put.gd-evidence/tree/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14)

## Problem

The current `ReviewWindow` stacks six or seven horizontal bars beside a permanent `280 px` right sidebar (`~224,000 px²`). On an unedited clip, that sidebar holds a six-row shortcut table, leaving the video frame with roughly 36% of the window (and 28% when the `48 px` upload-limit strip opens). At `1100×700`, `EditsOverlay` shifts the stage off-center with `setRightInset(308)` and clips controls inside nested scroll areas.

## Layout

The window keeps the native desktop title bar (`visual-language.md`), retires the permanent right sidebar, and draws from `src/ui/Theme.cpp` (`Theme::Palette`) and `src/ui/Ui.cpp`. Five full-width bands fill the client area, with one unified two-row `WorkbenchBar` across both `1.0×` and `150%` text scales (`PUTGD_TEXT_SCALE=1.5`), a fixed-height filmstrip track, and in-place export progress.

| Band | `1440×900` (`1.0×`) | `1100×700` (`1.0×`) | `1100×700` (`150%`) | Contents |
| --- | --- | --- | --- | --- |
| 1. Tool bar | `48 px` | `48 px` | `56 px` | Always-labeled `Select`, non-checkable `Cut`, `Redact`, `Blur`, `Undo`, `Redo`; reserved center priority message slot (`frameError_ > toolNote_ > blurBanner_ > arrowsClaimedCue`); `[Fit · N% \| 100%]` `Ui::SegmentTrack`. |
| 2. Stage | `546 × 1440 px` (`Fit · 49%`) | `346 × 1100 px` (`Fit · 31%`) | `266 × 1100 px` (`Fit · 24%`; `214 px` w/ wrapped alert) | Full-width well framing GPU-decoded video (`#2502`). Unselected active covers keep `FrameView`'s paused `dualOutline` (`16.8:1` on dark frames). `0 px` shift across editing, cover lanes, zoom, and export progress. |
| 3. Workbench | `76 px` (`36 + 40 px`) | `76 px` (`36 + 40 px`) | `90 px` (`44 + 46 px`) | Row 1: permanently mounted `[Edits · N]` at `x = 12` (`Δx = 0 px`), playback transport, `Output m:ss.s / m:ss.s` (`· Source m:ss.s` [`· excluded`]), `muted-speaker` `Preview is silent`, and right-aligned `Skim`, `Snap`, `[Fit ▾]`. Row 2: full-width contextual inspector (`Ui::SegmentTrack` `[Redact \| Blur]`, `Starts →` / `Ends →` seek links, `TimecodeEdit`, verbatim `Set to playhead`, real `32×32 px` `putgd::BlurRadius` / `[Radius: 16 px ▾]` at `1100×700 @ 150%`) or in-place `CE_ProgressBar` export progress with `[Cancel]`. |
| 4. Timeline | `174 px` | `174 px` | `184 px` | Fixed-height filmstrip (`68 px` @ `1.0×`, `62 px` @ `150%`), AA `recording time` ruler, playhead over cover bars, reserved 2-lane cover area (`No covers yet` when empty), `6 px`-gapped overview scrollbar, and left-docked `EditsDrawer` aligned to `layoutCovers()` `(start, order)` with `[×]` close button and visible non-transient `CC_ScrollBar`. |
| 4.5. Delivery notice | `0 px` (`42 px` active) | `0 px` (`42 px` active) | `0 px` (`52 px` wrapped) | Full-width docked strip `0 px` above Band 5 for over-limit warnings, split-encryption refusals, export failures, and completed local-copy receipts (`Saved …` in `successSurface` or stale `Earlier copy saved: …` in neutral `Info` `surface`). |
| 5. Delivery footer | `56 px` (`10 px` insets) | `56 px` | `104 px` (2 rows) | Left: `Discard…` and `Not uploaded · ~size`. Right: Output Settings (native `QCheckBox` audio + `FormatBox`) separated by a divider from Delivery Actions (`Save a copy…`, `DestinationBox`, `Encrypt` when supported, sole primary `Upload`). Locked values during export use `Ui::setLocked()` without chevrons. |

### Removed from the current window

- Permanent `280 px` right sidebar (`ReviewPanel`) and its six-row idle shortcut table.
- Client-side `40 px` title row stacked above the `52 px` tool row.
- Separate `36 px` Timeline Header row above Band 4, unified into Band 3 Row 1 at all scales.
- Compact `300 px` `EditsOverlay` with nested scrollbars and `setRightInset(308)`.
- Redundant third kept-duration readout in the footer and persistent frame cover pills.
- Oversized combined delivery popover, replaced by `FormatBox` and `DestinationBox` `QListView` delegate popups (`1 px controlStroke` border).

## Visual mocks (commit-pinned in `put.gd-evidence`)

### Before (`origin/nightly`) vs. Accepted v14 (`bb151ddf`)

- Open (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/30-review.png) · [v14](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/open-dark.png)
- Open (Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/33-review-light.png) · [v14](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/open-light.png)
- Editing (Dark & Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31-review-edit.png) · [v14 Dark](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/edit-dark.png) · [v14 Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/edit-light.png)
- Time Selection & Trim (`1440×900`): [v14 time selection](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/select-time-dark.png) · [v14 trim](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/trim-dark.png)
- Placing Redact / Blur (`1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31a-review-placing.png) · [v14 redact](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/placing-dark.png) · [v14 blur](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/arm-blur-dark.png)
- Blur selected + warning: [before (Dark)](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31b-review-blur-selected.png) · [v14 Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/blur-light.png) · [v14 Compact Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/blur-compact-light.png)
- Popups & upload limit: [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/43-review-upload-limit.png) · [v14 destination dark](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/export-dark.png) · [v14 destination light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/export-light.png) · [v14 format](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/format-dark.png) · [v14 compact banner](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/limit-compact-dark.png)
- Compact (`1100×700`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/32-review-compact.png) · [v14](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/compact-dark.png)
- Exporting, earlier copy, error & zoomed multi-lane (`1440×900`): [v14 exporting](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/exporting-dark.png) · [v14 earlier copy + audio off](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/saved-audio-off-dark.png) · [v14 export error](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/error-dark.png) · [v14 zoomed lanes](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/zoomed-lanes-dark.png)
- Enlarged text (`PUTGD_TEXT_SCALE=1.5`): [v14 1440×900](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/text-150-dark.png) · [v14 1440×900 zoomed + drawer](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/text-150-zoomed-lanes-dark.png) · [v14 1100×700](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/text-150-compact-dark.png) · [v14 1100×700 Blur](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/text-150-blur-compact-dark.png) · [v14 1100×700 Cut](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/text-150-cut-compact-dark.png) · [v14 1100×700 wrapped alert](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/bb151ddf5755d567e97d26d33ea1aa1fcf7bb87c/records/2026-12-10-review-editor-gemini-v14/text-150-limit-compact-dark.png)

## Council scores (Rounds 2–4 & Optimization Passes 1–12)

Seats (strictly Gemini 4): Gemini 4 Neon, Gemini 4 Hydrogen, Gemini 4 Carbon, Argon (orchestrator) (`antigravity / gemini-pro-orchestrator-argon`). All rounds were blind, with no target score. `*` marks a seat scoring its own anonymized proposal.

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

### Optimization Passes 1–12 (Blind A/B vs. Previous Best + Independent Solo from v5)

| Pass | Candidate | Blind A/B (New vs. Prev) | Votes | Independent Solo (Neon / Hydrogen / Carbon / Argon (orchestrator)) |
| --- | --- | --- | --- | --- |
| Pass 1 | v3 vs. v2 | **8.50** vs. 7.00 (+1.50) | 4–0 | — |
| Pass 2 | v4 vs. v3 | **8.25** vs. 7.00 (+1.25) | 4–0 | — |
| Pass 3 | v5 vs. v4 | **8.50** vs. 6.75 (+1.75) | 4–0 | **6.75/10** (`7 / 7 / 6 / 7`) |
| Pass 4 | v6 vs. v5 | **8.00** vs. 6.00 (+2.00) | 4–0 | **7.00/10** (`7 / 7 / 7 / 7`) |
| Pass 5 | v7 vs. v6 | **8.63** vs. 6.00 (+2.63) | 4–0 | **7.25/10** (`7 / 7 / 7 / 8`) |
| Pass 6 | v8 vs. v7 | **8.75** vs. 6.50 (+2.25) | 4–0 | **7.00/10** (`7 / 7 / 7 / 7`) |
| Pass 7 | v9 vs. v8 | **8.50** vs. 5.75 (+2.75) | 4–0 | **6.25/10** (`6 / 6 / 7 / 6`) |
| Pass 8 | v10 vs. v9 | **8.75** vs. 6.25 (+2.50) | 4–0 | **6.75/10** (`7 / 7 / 7 / 6`) |
| Pass 9 | v11 vs. v10 | **8.75** vs. 5.75 (+3.00) | 4–0 | **7.00/10** (`7 / 6 / 7 / 8`) |
| Pass 10 | v12 vs. v11 | **9.00** vs. 6.25 (+2.75) | 4–0 | **7.00/10** (`7 / 7 / 6 / 8`) |
| Pass 11 | v13 vs. v12 | **8.75** vs. 6.25 (+2.50) | 4–0 | **7.25/10** (`7 / 7 / 7 / 8`) |
| Pass 12 | **v14** vs. v13 | **8.50** vs. 6.25 (+2.25) | 4–0 | **7.50/10** (`7 / 7 / 8 / 8`) |
