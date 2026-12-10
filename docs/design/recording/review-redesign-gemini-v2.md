# Recording review layout (Gemini 4 design council — shipped in #2518)

Status: **implemented in code PR #2518** (this companion docs-only PR #2509 merges after #2518). This document records the Gemini 4 council progression through **v16** (Pass 14: 3–1 over v15 in blind A/B with `7.75` vs `6.50`; independent Solo `6.50/10`) and the final real Qt 6 Widgets implementation verified on KDE Plasma Wayland (`d69`) at both `1.0×` and `150%` text scale.

Evidence records (commit-pinned):
- **Shipped real Qt 6 & Plasma Wayland renders (`1.0×` & `150%`) + neutral real-Qt visual polish review:** [2026-12-10-review-window-workbench-qt6](https://github.com/patrick-hudson/put.gd-evidence/tree/60a6cef890ac5961bf2f08c68c399498e0092520/records/2026-12-10-review-window-workbench-qt6)
- Final mock council v16 (Pass 14, blind 3–1 over v15; solo 6.50): [2026-12-10-review-editor-gemini-v16](https://github.com/patrick-hudson/put.gd-evidence/tree/cb4f3fc9497812a4d45ec27039e47c8ea5d1b332/records/2026-12-10-review-editor-gemini-v16)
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
- Accepted v15 (blind 4–0 over v14; solo 6.75): [2026-12-10-review-editor-gemini-v15](https://github.com/patrick-hudson/put.gd-evidence/tree/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15)

## Problem

The current `ReviewWindow` stacks six or seven horizontal bars beside a permanent `280 px` right sidebar (`~224,000 px²`). On an unedited clip, that sidebar holds a six-row shortcut table, leaving the video frame with roughly 36% of the window (and 28% when the `48 px` upload-limit strip opens). At `1100×700`, `EditsOverlay` shifts the stage off-center with `setRightInset(308)` and clips controls inside nested scroll areas.

## Shipped Qt 6 implementation (#2518)

The shipped `ReviewWindow` in PR #2518 retires the permanent `280 px` right sidebar and renders five full-width bands using `src/ui/Theme.cpp` (`Theme::Palette`) and `src/ui/Ui.cpp` (full normative specification in [Overlay and review](overlay-and-review.md#size-and-layout)):

- **Band 1 — Unified header & tools:** Uses `Ui::WindowHeader(Density::Compact)` on CSD desktops by default (`PUTGD_SYSTEM_DECORATIONS=1` opts into a native title bar with a standalone tool row). Holds `"Review recording"`, labeled `Select`, `Cut`, `Redact`, `Blur`, `Undo`, `Redo`, the center message slot, and the `[Fit · N% | 100%]` `Ui::SegmentTrack`. When Band 1 is too narrow for an active placement prompt or blur warning (such as at `150%` text scale), the banner moves into a non-overlapping strip (`viewerToolBand_`) directly above the viewer.
- **Band 2 — Full-width stage + collapsible `Edits · N` left rail:** `FrameView` spans the full window width at rest. Opening `Edits · N` opens `ReviewPanel` (`LayoutMode::Workbench`) as a collapsible left pillar rail beside the viewer without shifting the filmstrip timeline (`Δx = 0 px`).
- **Band 3 — Unified two-row workbench deck:** Row 1 holds `Edits · N`, playback controls, clip/recording clock, `Preview is silent`, `uiAccentWhenOn` `Skim`/`Snap` toggles, and timeline zoom. Row 2 holds the horizontal contextual inspector (with adaptive `At playhead` and folded `Radius: N px` fallbacks at narrow/`150%` widths) and swaps in-place to determinate local-save export progress with `Cancel` (`cancelExport`).
- **Band 4 — Full-width filmstrip timeline:** `FilmstripTimeline` always spans 100% of the window width, keeping its `72 px` filmstrip track and two cover lanes.
- **Notices & Band 5 — Docked upload-check strip + responsive delivery footer:** Destination compatibility and size-limit warnings dock directly above the footer in `uploadWarningStrip_` (never overlaying the video) with a secondary upload action. Other transient notices (export failures, format advisories, upload status notices, and saved-copy receipts) remain in `bannerArea_`, positioned over the viewer by `placeBanners()`. The footer holds `Discard…`, hairline, `Not uploaded`, top-level audio checkbox (when recorded), `FormatBox`, `Save a copy…`, destination selector, optional `Encrypt`, and primary `Upload`, switching to two flush-aligned rows at compact or `150%` widths.

## Historical council mock layout (v15 / v16)

Before the Qt 6 implementation, the Gemini 4 council iterated on an earlier mock specification (`v1`–`v16`) that explored a native title bar, a `64/60 px` filmstrip with compact one-lane collapse, a timeline-mounted `EditsDrawer`, and a unified Band 4.5 strip for all notices. The table below records those historical mock targets as evaluated in the blind council rounds:

| Band (mock) | `1440×900` (`1.0×`) | `1100×700` (`1.0×`) | `1100×700` (`150%`) | Mock contents |
| --- | --- | --- | --- | --- |
| 1. Tool bar | `48 px` | `48 px` | `56 px` | Always-labeled `Select`, non-checkable `Cut`, `Redact`, `Blur`, `Undo`, `Redo`; reserved center priority message slot; `[Fit · N% \| 100%]` `Ui::SegmentTrack`. |
| 2. Stage | `542 × 1440 px` (`Fit · 49%`) | `342–380 × 1100 px` (`Fit · 31–34%`) | `308 × 1100 px` (`Fit · 28%`; `256 px` w/ wrapped alert) | Full-width `c.well` framing GPU-decoded video (`#2502`). Unselected active covers keep `FrameView`'s paused `dualOutline` (`16.8:1` on dark frames); selected handles paint in unscaled view-space pixels (`8×8 px`). |
| 3. Workbench | `80 px` (`40 + 40 px`) | `80 px` (`40 + 40 px`) | `94 px` (`46 + 48 px`) | Row 1: permanently mounted `[Edits · N]` at `x = 12` (`Δx = 0 px`), `32×32 px` (`40×40 px` @ `150%`) playback transport, `Output` / `Source` [`· excluded`] clock, `muted-speaker` `Preview is silent`, and right-aligned `Skim`, `Snap`, `[Fit ▾]`. Row 2: full-width contextual inspector (`Shows from →` / `Until →` on covers, `TimecodeEdit`, `Set to playhead`, real `32×32 px` `putgd::BlurRadius` / `[Radius: 16 px ▾]` at `1100×700 @ 150%`) or in-place local-save `CE_ProgressBar` with `[Cancel]`. |
| 4. Timeline | `174 px` | `136–174 px` | `136–184 px` | Fixed-height filmstrip (`64 px` @ `1.0×`, `60 px` @ `150%`), AA `recording time` ruler, `c.controlOutline` idle cover bars (`3.87:1` light), `No covers yet` when empty, compact 1-lane collapse at `height <= 720 px`, and left-docked `EditsDrawer` (`Edits (N)` + `28×28 px` `[×]`). |
| 4.5. Delivery notice (mock) | `0 px` (`42 px` active) | `0 px` (`42 px` active) | `0 px` (`52 px` wrapped) | Mocked docked strip `0 px` above Band 5 for over-limit warnings, split-encryption refusals, export failures, H.265/GIF/WebP advisories, and completed local-copy receipts (in `#2518`, destination compatibility and size-limit warnings dock here in `uploadWarningStrip_`; other floating status notices use `bannerArea_`). |
| 5. Delivery footer | `56 px` (`9 px` inset) | `56 px` (`9 px` inset) | `106 px` (`9 px` inset, 2 rows) | Passes `reviewFooterProblem()` (`inset >= 8 px`). Separates `Discard…` and `Not uploaded · ~size` from Output Settings (native `QCheckBox` audio + `FormatBox` two-line `FormatDelegate`) and Delivery Actions (`Save a copy…`, distinct `uploadDestinationMenu` `QToolButton` vs `uploadDestinationChoice` `QComboBox`, `Encrypt` when supported, sole primary `Upload`). |

### Removed from the previous window

- Permanent `280 px` right sidebar (`ReviewPanel`) and its six-row idle shortcut table.
- Separate `40 px` title row stacked above the `52 px` tool row (unified into Band 1).
- Compact `300 px` `EditsOverlay` with nested scrollbars and `setRightInset(308)`.
- Redundant third kept-duration readout in the footer and persistent frame cover pills.
- Oversized combined delivery popover, replaced by `FormatBox` and `DestinationBox` `QListView` delegate popups (`1 px controlStroke` border).

## Visual mocks (commit-pinned in `put.gd-evidence`)

### Before (`origin/nightly`) vs. Accepted v15 (`88e06ed9`)

- Open (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/30-review.png) · [v15](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/open-dark.png)
- Open (Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/33-review-light.png) · [v15](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/open-light.png)
- Editing (Dark & Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31-review-edit.png) · [v15 Dark](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/edit-dark.png) · [v15 Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/edit-light.png)
- Time Selection & Trim (`1440×900`): [v15 time selection](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/select-time-dark.png) · [v15 trim](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/trim-dark.png)
- Placing Redact / Blur (`1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31a-review-placing.png) · [v15 redact](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/placing-dark.png) · [v15 blur](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/arm-blur-dark.png)
- Blur selected + warning: [before (Dark)](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31b-review-blur-selected.png) · [v15 Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/blur-light.png) · [v15 Compact Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/blur-compact-light.png)
- Popups & upload limit: [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/43-review-upload-limit.png) · [v15 destination dark](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/export-dark.png) · [v15 destination light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/export-light.png) · [v15 format](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/format-dark.png) · [v15 compact banner](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/limit-compact-dark.png)
- Compact (`1100×700`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/32-review-compact.png) · [v15](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/compact-dark.png)
- Exporting, earlier copy, error & zoomed multi-lane (`1440×900`): [v15 exporting](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/exporting-dark.png) · [v15 earlier copy + audio off](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/saved-audio-off-dark.png) · [v15 export error](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/error-dark.png) · [v15 zoomed lanes](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/zoomed-lanes-dark.png)
- Enlarged text (`PUTGD_TEXT_SCALE=1.5`): [v15 1440×900](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/text-150-dark.png) · [v15 1440×900 zoomed + drawer](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/text-150-zoomed-lanes-dark.png) · [v15 1100×700](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/text-150-compact-dark.png) · [v15 1100×700 Blur](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/text-150-blur-compact-dark.png) · [v15 1100×700 Cut](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/text-150-cut-compact-dark.png) · [v15 1100×700 wrapped alert](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/88e06ed9a09d59d26c8e901f15006a82275c475b/records/2026-12-10-review-editor-gemini-v15/text-150-limit-compact-dark.png)

## Council scores (Rounds 2–4 & Optimization Passes 1–13)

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

### Optimization Passes 1–13 (Blind A/B vs. Previous Best + Independent Solo from v5)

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
| Pass 12 | v14 vs. v13 | **8.50** vs. 6.25 (+2.25) | 4–0 | **7.50/10** (`7 / 7 / 8 / 8`) |
| Pass 13 | v15 vs. v14 | **8.50** vs. 6.00 (+2.50) | 4–0 | **6.75/10** (`7 / 7 / 7 / 6`) |
| Pass 14 | **v16** vs. v15 | **7.75** vs. 6.50 (+1.25) | 3–1 | **6.50/10** (`7 / 7 / 6 / 6`) |
