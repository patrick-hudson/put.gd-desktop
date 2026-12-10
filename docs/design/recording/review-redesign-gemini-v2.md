# Recording review layout (Gemini 4 design council draft — currently v11)

Status: **design checkpoint only.** No `src/record/` code has been changed. This document records the latest accepted layout from the Gemini 4 design council (currently **v11**, accepted 4–0 over v10 in blind A/B with `8.75` vs `5.75`, and `7.00/10` independent Solo).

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

## Problem

The current `ReviewWindow` stacks six or seven horizontal bars beside a permanent `280 px` right sidebar (`~224,000 px²`). On an unedited clip, that sidebar holds a six-row shortcut table, leaving the video frame with roughly 36% of the window (and 28% when the `48 px` upload-limit strip opens). At `1100×700`, `EditsOverlay` shifts the stage off-center with `setRightInset(308)` and clips controls inside nested scroll areas.

## Layout

The window keeps the native desktop title bar (`visual-language.md`), removes the permanent right sidebar, and draws from `src/ui/Theme.cpp` (`Theme::Palette`) and `src/ui/Ui.cpp`. Five full-width bands fill the client area at `1.0×` text scale (`PUTGD_TEXT_SCALE=1.0`), with `Ui::scaled(36)` primary controls (`36 px` at `1.0×`, `54 px` at `150%`) and `Ui::scaled(28)` compact workbench controls (`28 px` at `1.0×`, `42 px` at `150%`). At `150%` text scale (`PUTGD_TEXT_SCALE=1.5`), Band 4's Timeline Header merges into Band 3 Row 1 so `FrameView` keeps `268 px` (`Fit · 23%`) at `1100×700`.

| Band | `1440×900` (`1.0×`) | `1100×700` (`1.0×`) | `1100×700` (`150%`) | Contents |
| --- | --- | --- | --- | --- |
| 1. Tool bar | `48 px` | `48 px` | `64 px` | `Select`, non-checkable `Cut`, `Redact`, `Blur`, `Undo`, `Redo`; reserved center slot for canvas/editing warnings; `[Fit · N% \| 100%]` `Ui::SegmentTrack`. |
| 2. Stage | `564 × 1440 px` (`Fit · 51%`) | `364 × 1100 px` (`Fit · 33%`) | `268 × 1100 px` (`Fit · 23%`) | Full-width `well` framing GPU-decoded video (`#2502`). Holds fixed height across `0 → 1 → 2` cover lanes and timeline zoom. |
| 3. Workbench | `44 px` (1 row) | `44 px` (1 row) | `96 px` (2 rows) | Playback transport and full `Output m:ss.s / m:ss.s` clock (`· excluded` over cuts), divider, and left-aligned contextual inspector (`Time Selection`, `Trim`, `Cut`, `Redaction`, `Blur`, `Placing`, or `Exporting`). At `150%`, Row 1 absorbs Band 4's header controls. |
| 4. Timeline | `192 px` | `192 px` | `148 px` | `36 px` Timeline Header (`[≡ Edits · N]`, `Source m:ss.s`, `Preview is silent`, keyboard cue, `Skim`, `Snap`, `[− \| Fit all ▾ \| +]` — merged into Band 3 at `150%`), two-tier ruler with `recording time`, playhead painted above cover bars, GPU filmstrip, cover lanes, zoomed overview bar with playhead tick, and `QHBoxLayout` left-sibling `EditsDrawer`. |
| 4.5. Delivery notice | `0 px` (`44 px` active) | `0 px` (`44 px` active) | `0 px` (`52–64 px` active) | Full-width docked strip `0 px` above Band 5 for verbatim limit estimates, exact refusals, `> 64 MB` split-encryption refusals, indeterminate export progress (`Saving MP4 copy…`), export errors, and saved-copy receipts. |
| 5. Delivery footer | `52 px` | `52 px` | `124 px` (2 rows) | Left: `Discard…` and invariant `Not uploaded · duration · size`. Right: Output Settings (`Audio`, `Format ▾`) separated by a divider from Delivery Actions (`Save a copy…`, `Destination ▾`, `Encrypt` when supported, sole primary `Upload`). Controls stay visibly disabled in place during export. |

### Removed from the current window

- Permanent `280 px` right sidebar (`ReviewPanel`) and its six-row idle shortcut table.
- Client-side `40 px` title row stacked above the `52 px` tool row.
- Compact `300 px` `EditsOverlay` with nested scrollbars and `setRightInset(308)`.
- Separate floating upload-limit strip that shrank the stage unpredictably or overlapped the video frame.
- Empty `38–44 px` "No covers yet" box on unedited clips and `12 px` empty overview gutter at `Fit`.
- Persistent cover label pills on the video frame.
- Oversized combined delivery popover, replaced by flat `QMenu` popups (`FormatMenu`, `DestinationMenu`) anchored `2 px` above their Band 5 triggers.

## Visual mocks (commit-pinned in `put.gd-evidence`)

### Before (`origin/nightly`) vs. Accepted v11 (`36e5f1b4`)

- Open (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/30-review.png) · [v11](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/open-dark.png)
- Open (Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/33-review-light.png) · [v11](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/open-light.png)
- Editing (Dark & Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31-review-edit.png) · [v11 Dark](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/edit-dark.png) · [v11 Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/edit-light.png)
- Time Selection & Trim (`1440×900`): [v11 time selection](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/select-time-dark.png) · [v11 trim](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/trim-dark.png)
- Placing Redact / Blur (`1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31a-review-placing.png) · [v11 redact](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/placing-dark.png) · [v11 blur](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/arm-blur-dark.png)
- Blur selected + warning: [before (Dark)](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31b-review-blur-selected.png) · [v11 Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/blur-light.png) · [v11 Compact Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/blur-compact-light.png)
- Menus & upload limit: [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/43-review-upload-limit.png) · [v11 destination](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/export-dark.png) · [v11 format](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/format-dark.png) · [v11 compact banner](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/limit-compact-dark.png)
- Compact (`1100×700`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/32-review-compact.png) · [v11](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/compact-dark.png)
- Exporting, saved receipt, zoomed multi-lane (`1440×900`): [v11 exporting](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/exporting-dark.png) · [v11 saved + audio off](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/saved-audio-off-dark.png) · [v11 zoomed lanes](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/zoomed-lanes-dark.png)
- Enlarged text (`PUTGD_TEXT_SCALE=1.5`): [v11 1440×900](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/text-150-dark.png) · [v11 1100×700](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/text-150-compact-dark.png) · [v11 1100×700 Blur](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/36e5f1b4836bc4004e3afb1afc7c96bdd36edefb/records/2026-12-10-review-editor-gemini-v11/text-150-blur-compact-dark.png)

## Council scores (Rounds 2–4 & Optimization Passes 1–9)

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

### Optimization Passes 1–9 (Blind A/B vs. Previous Best + Independent Solo from v5)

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
| Pass 9 | **v11** vs. v10 | **8.75** vs. 5.75 (+3.00) | 4–0 | **7.00/10** (`7 / 6 / 7 / 8`) |
