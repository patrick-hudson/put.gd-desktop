# Screen recording

Status: **slices 1 to 7 of the [recording plan](../history/plans/2026-10-17-2230-feat-screen-recording-plan.md)**,
with the open items listed in its slice status. Recording ships in the DEB,
RPM, pacman package, AppImage and Nix flake; see "Packages and codecs".
The contract below is implemented and tested against a fake backend and the
real helper. On **X11 sessions** the `putgd-record` helper records monitors, the
desktop, regions and windows through `ximagesrc`, pauses and resumes on one
clip timeline, previews frames with masks, and exports MP4 (H.264, H.265), WebM
(VP9), GIF and animated WebP with a trim, cuts, timed masks and annotations; the agent path (CLI
and MCP) is complete, and the drag selection, ready bounds, outside dimming
and floating control bar are in place, and every Stop opens the private review
window. The tray's **Capture Screen Recording** entry, the dashboard's **Record
screen** button and the `record` hotkey start one (see "Tray and
hotkey" below). On Wayland the helper takes a PipeWire stream from the
compositor without a dialog where it can (KWin's screencast protocol on
Plasma, Mutter's screen cast service on GNOME) and otherwise through the
ScreenCast portal, whose picker is shown once per target kind thanks to
restore tokens. Budgie (labwc, Magpie) has no screencast service and
Hyprland's portal opens a share picker, so on those the helper takes no
PipeWire stream: it copies frames itself with `ext-image-copy-capture`
(`wlr-capture`) into `appsrc`, or with `wlr-screencopy` for an unscaled,
unrotated sub-area on Hyprland, never through the portal; see "Wayland
acquisition". A region without a rectangle is
chosen first with the desktop's own screenshot selector (KDE's layer-shell
selector, the GNOME Shell extension's), and the ready ring, the dimming and
the control bar stay outside the recorded area; see "Wayland selection, bounds
and bar". Desktop acceptance evidence is recorded
separately in [verification](https://github.com/putgd/test-harness/blob/trunk/docs/testing/verification.md) when it exists; nothing here claims it.

Choose [annotation defaults](../user/annotation-defaults.md) for **Video** in Settings → Advanced.

## Workflow

prepare → ready → start → recording ⇄ paused → stop → **private review**
(trim, cuts, timed covers and annotations, undo, preview, local copy) → explicit **Upload** → the ordinary
operation pipeline (immutable artifact, archive, destination, history,
clipboard). Cancel is available in every non-terminal state and uploads nothing.

- Stop **always** opens the private review, including an unedited clip and a
  stop while paused. No recording bytes reach the artifact store, archive or
  a destination before the separate `upload` command; preview, edits, local
  copies, closing the review, cancel and restart never authorize it. The only other
  route that publishes is the user's Try again on a failed Upload (`recording.review`
  `retryExport`), which repeats an upload that was already asked for.
- One recording session exists at a time, and it excludes the still-image
  editor (`recording_active` / `editor_active`). Its ID equals the operation
  ID that the journal holds in state `recording`. A restart turns that
  operation into `interrupted` (`recording_interrupted`), discards the
  private staging and never resumes or uploads it.
- Upload exports the current edit revision, validates the file (nonempty,
  within `limits.maxFileBytes`), then admits exactly those bytes as a
  `recording` payload: streamed from private staging, declared MIME, named
  by `naming.recordingTemplate`, category `videos` for MP4/WebM and `images`
  for GIF/WebP (animated bytes are stored as-is, never normalized). Retry
  reuses the stored artifact; a failed export keeps the review open and the
  unedited clip private.

## Destination limits before Upload

A destination can refuse files over a size or of some types (Catbox: 200 MB; Litterbox: 1 GB;
[storage providers](storage-providers.md#per-file-rules)). The review says so before Upload, and
the resident checks again with the exact file before anything is admitted.

- **What the review knows.** The review window gets `upload` in its options
  (`OperationService::uploadChoices`): the recording's destination with its file rules, and up to
  20 other saved destinations that could take this upload's sharing, each with its rules, label,
  sharing words and whether it can encrypt. It checks the upload name `recording.<extension>`
  against them. The size is exact from a saved copy or a refused export of the same revision and
  output. Otherwise, for MP4 and WebM, it is estimated from the working clip's bytes for the kept
  time, scaled to the output's pixels. GIF and WebP have no estimate.
- **The warning.** When the size or type doesn't fit, a warning strip above Upload says the size
  ("may be about" for an estimate) and the limit. When another destination would take the clip,
  it offers **Upload to … instead**, which chooses the first such destination and starts the
  upload at once. An **Upload to** switcher also replaces the destination menu. It lists the
  current destination, even when that one refuses the clip, and the destinations that would take
  it. A choice there only changes where Upload goes. With no other destination that takes it,
  the warning says to trim the clip or use a smaller (or another) format. An estimate only
  warns: Upload stays on and the exported file decides. An exact size or a refused type turns off
  Upload to that destination. With **Encrypt** on, only destinations that can encrypt are
  offered.
- **Encrypted (#2405).** With **Encrypt** on, what goes out is an encrypted `.html` page (and,
  over 64 MB, a `.bin` data file beside it), not the clip. The review judges the page at its
  largest from the frames `uploadChoices` sends (`encryptedForms`;
  `destinationrules::encryptedProblem`), with an estimate still only warning. Without a size
  (GIF and WebP before a saved copy, and the resident's check before the export, which passes
  `-1`) only the page's type is checked; the exported file is checked after. A destination whose links can't serve
  a page with a data file isn't offered for a clip over the inline limit, and `destination`
  naming one answers `encrypt_split_unavailable` ("Encrypted, this recording uploads as a page
  with a data file beside it, which Backup's links can't serve. Turn off Encrypt or choose
  another destination.").
- **Settings snapshot.** The alternatives are offered, checked and bound from the operation's own
  settings snapshot (`op.settings`), not the current Settings. Changing a destination in
  Settings while the review is open doesn't silently send this upload somewhere else.
- **The resident's checks.** `recording.upload` (and the window's Upload) asks the shared
  destination check twice: before the export with the type alone, and after it with the exact
  size. A refusal after the export sends nothing, keeps the export, returns the session to
  `reviewing` with `lastExport.error`, and reopens the review with the exact size
  (`details.export`, with the request's `encrypt` choice); the refusal's `details.alternatives` names the destinations that would take it.
  The reopened review sets **Encrypt** to the refused request's choice (an agent's
  `recording.upload` `encrypt` may differ from the toggle), so the warning, the other destinations
  and the next Upload agree. Where the toggle can't show that choice, the window doesn't judge
  the refused upload and shows the resident's refusal. Try again isn't offered for these refusals. An Upload
  to another destination at the same revision and output sends the kept export without exporting
  again; any other change discards it.
- **Moving the upload.** An upload to another saved destination (`profileId`) moves the
  operation, which isn't admitted yet, there (`OperationService::rebindDestination`): its
  destination, its route in its own settings with the same sharing, and so its History record.
  The Encrypt choice shown stays this upload's.

Agents use `recording.review` `destination {profileId}` and `recording.upload {profileId}`, and read
`inspect`'s `upload` ([review window actions](recording/agent-control-and-tests.md#review-window-actions)).
The codes are in [errors](../user/errors.md#destination-limits).

## Topic pages

The rest of the contract is split by topic, with the text unchanged. Section names
quoted above and elsewhere are headings on these pages.

- [Sessions, exports and settings](recording/session-contract.md): Time, geometry and the edit model; Session methods; Exports; Settings; Frame rate.
- [Process boundary](recording/process-boundary.md): Process boundary; Live free-space stop (#254).
- [Overlay and review](recording/overlay-and-review.md): Overlay (X11); Tray and hotkey; Review window (layout, timeline, panel, interaction rules, thumbnails and skimming); Tray feedback; Helper events.
- [Wayland](recording/wayland.md): Wayland acquisition; Timestamps and A/V sync; Wayland selection, bounds and bar.
- [Capture and export engine](recording/capture-and-export.md): Capture and export engine (X11); Kept spans, cuts and frame gaps; Selectors; Lab diagnostics.
- [History posters](recording/history-posters.md): History poster frames; Previews made on selection.
- [Packages and codecs](recording/packages-and-codecs.md): Packages and codecs; AppImage runtime.
- [Agent control and tests](recording/agent-control-and-tests.md): Agent and MCP control; Verification.
- [Microphone and click highlights](recording/microphone-and-clicks.md): Microphone (rules, device, capture and mix, measurements); Click highlights (routes per desktop, drawing, Budgie's two halves).
- [Review layout (Gemini 4 council)](recording/review-redesign-gemini-v2.md): Design progression from the Gemini 4 council and shipped workbench summary (#2518).

## Microphone and click highlights

A recording can carry the microphone, alone or mixed with the system audio into its one
audio track, and can draw a ring at the pointer on each click
([#1364](https://github.com/putgd/put.gd-desktop/issues/1364)). The microphone is
opened only while the bar's toggle is on and released at Stop; the monitor of an output is
never used as one. Click highlights exist on every supported desktop: X11, GNOME and
Hyprland for every target; KDE Plasma (KWin's own effect draws them) and Budgie on labwc
(mouse binds for the length of the recording, the pointer's place from the recorder's own
capture) for monitor, desktop and region recordings. The full contract, what each desktop
leaves out and the proof for each route are on the
[topic page](recording/microphone-and-clicks.md).

## AppImage runtime

The AppImage builds `putgd-record` against a pinned upstream FFmpeg and tries the host's GPU encoders before its bundled x264 and x265. The full contract is under [AppImage runtime](recording/packages-and-codecs.md#appimage-runtime).

## Lab diagnostics

`putgd-record` has lab diagnostics for pipeline traces, kept clips, timed exports, motion scores and A/V sync (`PUTGD_RECORD_DEBUG_LOG`, `--export`, `--motion`, `--av-marker`, `--av-sync`). They are in the [capture and export engine](recording/capture-and-export.md) page, in the paragraph that starts "Lab diagnostics:".
