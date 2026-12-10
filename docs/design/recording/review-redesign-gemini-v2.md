# Recording review layout (Gemini 4 design council draft — currently v8)

Status: **design checkpoint only.** No `src/record/` code has been changed. This document tracks the latest accepted layout from the Gemini 4 design council (currently **v8**, accepted 4–0 over v7 in blind A/B with `8.75` vs `6.50`, and `7.00/10` independent Solo; entering a targeted Breakthrough Round on Items 5, 6, and 10).

Evidence records (commit-pinned):
- Initial council (Rounds 1–4, baseline + v2): [2026-12-10-review-editor-gemini-council](https://github.com/patrick-hudson/put.gd-evidence/tree/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council)
- Accepted v3 (blind 4–0 over v2): [2026-12-10-review-editor-gemini-v3](https://github.com/patrick-hudson/put.gd-evidence/tree/6cfed5dcd56695b9a0bbc1f9c4ab1fbdec227fa6/records/2026-12-10-review-editor-gemini-v3)
- Accepted v4 (blind 4–0 over v3): [2026-12-10-review-editor-gemini-v4](https://github.com/patrick-hudson/put.gd-evidence/tree/355df13c8c5af9efa91d15ef3f049661054446de/records/2026-12-10-review-editor-gemini-v4)
- Accepted v5 (blind 4–0 over v4; solo 6.75): [2026-12-10-review-editor-gemini-v5](https://github.com/patrick-hudson/put.gd-evidence/tree/1d3a9436174f9a813eb29bfee851b6cde4d48358/records/2026-12-10-review-editor-gemini-v5)
- Accepted v6 (blind 4–0 over v5; solo 7.00): [2026-12-10-review-editor-gemini-v6](https://github.com/patrick-hudson/put.gd-evidence/tree/3c8ffbad553c23ad93296d4c6bb976ffb88e59d9/records/2026-12-10-review-editor-gemini-v6)
- Accepted v7 (blind 4–0 over v6; solo 7.25): [2026-12-10-review-editor-gemini-v7](https://github.com/patrick-hudson/put.gd-evidence/tree/8ad0a19bd325037c350abd1b7004511e7bcdc910/records/2026-12-10-review-editor-gemini-v7)
- Accepted v8 (blind 4–0 over v7; solo 7.00): [2026-12-10-review-editor-gemini-v8](https://github.com/patrick-hudson/put.gd-evidence/tree/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8)

## Problem

The current `ReviewWindow` stacks six or seven horizontal bars beside a permanent `280 px` right sidebar (`~224,000 px²`). On an unedited clip, that sidebar holds a six-row shortcut table, leaving the video frame with roughly 36% of the window (and 28% when the `48 px` upload-limit strip opens). At `1100×700`, `EditsOverlay` shifts the stage off-center with `setRightInset(308)` and clips controls inside nested scroll areas.

## Layout

The window keeps the native desktop title bar (`visual-language.md`), removes the permanent right sidebar, and renders strictly from `src/ui/Theme.cpp` (`Theme::Palette`) and `src/ui/Ui.cpp` controls. Five full-width bands fill the client area with uniform `36 px` primary controls (`32 px` timeline-header options and popover targets) and zero video-stage resize across tool arming, selection changes, blur warnings, or upload-limit warnings.

| Band | `1440×900` (`1.0×`) | `1100×700` (`1.0×`) | Contents |
| --- | --- | --- | --- |
| 1. Tool bar | `48 px` | `48 px` | `Select` (always labeled at `1.0×`), `Cut`, `Redact`, `Blur`, `Undo`, `Redo`; joined `36 px` center warning/error/receipt slot; `[Fit · N% \| 100%]`; flat `Edits · N ▾` ledger trigger. |
| 2. Stage | `572 × 1440 px` (`Fit · 51%`) | `380 × 1100 px` (`Fit · 34%`) | Full-width `well` framing GPU-decoded video (`#2502`). Locked height across edit and alert states. |
| 3. Workbench | `48 px` (1 row) | `48 px` (1 row, incl. `Blur` with `Strength` & `Cut`) | Output transport (`frame-back` disabled at `0:00.0`, output clock), `1 px` divider, and left-aligned contextual inspector (placement prompts + `[Cancel]`, `Trim`, `Cut`, `Redaction`, `Blur`, or `Saving copy` summary). |
| 4. Timeline | `180 px` | `172 px` | `32 px` Timeline Header (`Source` time + `Silent preview` left; persistent `Arrows move the box · Esc for frames` center; `[✓ Skim]`, `[✓ Snap]`, `[− \| Fit all ▾ \| +]` with `[−]` disabled at `Fit all` right), `20 px` two-tier ruler (`0:00` through clip duration), `3 px` continuity rail, two-tone playhead (`> 13:1` in Light and Dark), GPU filmstrip (`≥ 56 px` floor), interval-packed cover lanes, and `8 px` overview bar when zoomed. |
| 5. Delivery footer | `52 px` | `52 px` | `Discard…`, `Not uploaded` status and scaled clip size on the left; local save cluster (`System audio`, `FormatPopover` trigger, `Save a copy…`), divider, and upload cluster (`DestinationPopover` trigger, `Encrypt`, sole primary `Upload`) on the right with identical `1.0×` padding. |

### Removed from the current window

- Permanent `280 px` right sidebar (`ReviewPanel`) and its six-row idle shortcut table.
- Client-side `40 px` title row stacked above the `52 px` tool row.
- Compact `300 px` `EditsOverlay` with nested scrollbars and `setRightInset(308)`.
- Separate `48 px` upload-limit banner that shrank the video frame from `90%` to `79%`.
- Empty `38–44 px` "No covers yet" box on unedited clips and `12 px` empty overview gutter at `Fit`.
- Persistent cover label pills on the video frame.
- Oversized combined delivery popover and duplicate checkboxes, replaced by focused shadowless `QFrame` popovers (`FormatPopover`, `DestinationPopover`, `EncryptInfoCallout`) anchored above Band 5.
- Nested pill-in-pill warning boxes, off-palette amber radio dots, dated floppy-disk save glyph, and blanket band opacity dimming during export.

## Visual mocks (commit-pinned in `put.gd-evidence`)

### Before (`origin/nightly`) vs. Accepted v8 (`3cc1c6b4`)

- Open (Dark `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/30-review.png) · [v8](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/open-dark.png)
- Open (Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/33-review-light.png) · [v8](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/open-light.png)
- Editing (Dark & Light `1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31-review-edit.png) · [v8 Dark](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/edit-dark.png) · [v8 Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/edit-light.png)
- Placing Redact / Blur (`1440×900`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31a-review-placing.png) · [v8 redact](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/placing-dark.png) · [v8 blur](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/arm-blur-dark.png)
- Blur selected + warning: [before (Dark)](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/31b-review-blur-selected.png) · [v8 Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/blur-light.png) · [v8 Compact Light](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/blur-compact-light.png)
- Popovers & upload limit: [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/43-review-upload-limit.png) · [v8 destination](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/export-dark.png) · [v8 format](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/format-dark.png) · [v8 compact banner](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/limit-compact-dark.png)
- Compact (`1100×700`): [before](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/96bed0f6dc3ebaf562079551e54a38894f72111e/records/2026-12-10-review-editor-gemini-council/before/32-review-compact.png) · [v8](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/compact-dark.png)
- Exporting, zoomed multi-lane & enlarged text (`1440×900`): [v8 exporting](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/exporting-dark.png) · [v8 zoomed lanes](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/zoomed-lanes-dark.png) · [v8 enlarged text](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/3cc1c6b4bc449313dfbec0b99bfaa4762ed3b0c1/records/2026-12-10-review-editor-gemini-v8/text-150-dark.png)

## Council scores (Rounds 2–4 & Optimization Passes 1–6)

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

### Optimization Passes 1–6 (Blind A/B vs. Previous Best + Independent Solo from v5)

| Pass | Candidate | Blind A/B (New vs. Prev) | Votes | Independent Solo (Neon / Hydrogen / Carbon / Argon (orchestrator)) |
| --- | --- | --- | --- | --- |
| Pass 1 | v3 vs. v2 | **8.50** vs. 7.00 (+1.50) | 4–0 | — |
| Pass 2 | v4 vs. v3 | **8.25** vs. 7.00 (+1.25) | 4–0 | — |
| Pass 3 | v5 vs. v4 | **8.50** vs. 6.75 (+1.75) | 4–0 | **6.75/10** (`7 / 7 / 6 / 7`) |
| Pass 4 | v6 vs. v5 | **8.00** vs. 6.00 (+2.00) | 4–0 | **7.00/10** (`7 / 7 / 7 / 7`) |
| Pass 5 | v7 vs. v6 | **8.63** vs. 6.00 (+2.63) | 4–0 | **7.25/10** (`7 / 7 / 7 / 8`) |
| Pass 6 | **v8** vs. v7 | **8.75** vs. 6.50 (+2.25) | 4–0 | **7.00/10** (`7 / 7 / 7 / 7`) |
