# Linux acceptance coverage and execution placement

The required Linux test distributions are **Linux Mint, Ubuntu, Kubuntu, Fedora,
Debian and NixOS**. Cover Cinnamon, GNOME, Hyprland and KDE/Plasma, and real X11 and Wayland
sessions. Use a combination of the physical build servers and VMs that provides
this coverage on the exact candidate being accepted. This document sets required
coverage; it does not establish that any row has passed.

## Distribution coverage

| Distribution | Desktop/session baseline | Preferred execution placement |
| --- | --- | --- |
| Linux Mint | Cinnamon/X11 | Physical Mint 22.3 Cinnamon/X11 server `.74` (m74) for gates requiring physical Cinnamon; fresh VM on a capable build server for other versions |
| Ubuntu | GNOME/Wayland, with GNOME/X11 coverage on a release that supplies it | Builder-hosted VM of the required Ubuntu version, or an appropriate physical Ubuntu machine |
| Kubuntu | KDE/Plasma Wayland, with KDE/X11 coverage on a release that supplies it | Builder-hosted VM of the required Kubuntu version, or an appropriate physical Kubuntu machine |
| Fedora | Fedora 44 GNOME 50/Wayland | Fresh `fedora-gnome-wayland` VM overlay on f44. Use the matching profile for each other declared variant |
| NixOS 26.11 (x86_64) | Hyprland with Waybar and Plasma 6, both Wayland | [Physical nixos66 for both sessions](#nixos-on-wayland). The two nightly rows use Hyprland guests on the same builder. |
| Debian | KDE/Plasma Wayland on the existing Debian 13 server; other declared variants need their matching session/profile | Direct Debian server desktop when its version matches the gate; VM for missing variants/versions |

Across that distribution coverage, require GNOME/Wayland, GNOME/X11,
KDE/Wayland and KDE/X11 results, as well as Mint Cinnamon/X11. Use native distro
sessions and supported packages. This is coverage across supported combinations;
it does not assume that every distro version ships every desktop/session pair.
Choose and record the exact distro release for each row before a campaign.

The current checked-in VM profiles are `cinnamon-x11`, `gnome-wayland`,
`kde-wayland`, `nixos-hyprland` and `fedora-gnome-wayland` under `tools/lab/profiles/`. They do not
provide GNOME/X11, KDE/X11 or a Debian-specific automated profile. Provision the
missing VM/profile or use an appropriate native machine and retain manual
acceptance evidence. Do not relabel an existing profile as another distro or
session. An unavailable required combination remains a recorded gate.

`cinnamon-x11-appimage` and `gnome-wayland-appimage` are AppImage installation
variants of the Mint Cinnamon/X11 and Ubuntu GNOME/Wayland profiles. They use
the same corresponding immutable goldens and desktop/session requirements,
with `install: appimage`; they do not replace distro-package acceptance or
stand in for another distribution. Run them on the same capable builders as
their package variants, recording the actual guest release and exact AppImage.
For these Debian-derived AppImage worker rows, set `package: appimage` and
`probePackageManager: deb`: the app comes from the image while the existing
probe tools come from apt. GNOME preparation stages the matching extension
from the installed image before the witness reboot; the image alone does not
install a host Shell extension.

`aurora-kde-wayland` (UEFI, `install: appimage`) is the Universal Blue Aurora
(Fedora Atomic KDE) VM; see [Aurora VM](../lab/aurora-vm.md). It has no row in the
package matrix above, because Aurora installs no DEB or RPM, and it doesn't
replace the Kubuntu or Debian KDE/Wayland evidence. It is a required VM desktop,
alongside the Ubuntu GNOME VM, in the
[AppImage full-acceptance profile](#appimage-full-acceptance-profile) below. The runner takes any of these goldens through `--golden`:

| Aurora base | Golden | Plasma / KWin | Role |
| --- | --- | --- | --- |
| Fedora 45 (`ghcr.io/ublue-os/aurora:testing`, `testing-45.20261101.2`) | `aurora-testing-45.20261101.2-ec2-20261102-a1` | 6.8.2 / 6.8.2, kernel 7.2.11 | **Required** for the KDE/Wayland AppImage checks, on any builder ([Plasma 6.8 golden](../lab/aurora-vm.md#plasma-68-golden)). The nightly Aurora row uses it on `aurora-amd`. |
| Fedora 44 (`ghcr.io/ublue-os/aurora:stable`, `44.20260908.1`) | `aurora-stable-44.20260908.1-v3-492c3f8945d1` | 6.7.4 / 6.7.4, kernel 7.1.8 | The base the `stable` tag still shipped on 2026-10-22; run it when a pass compares the two bases or a finding is base-specific. |

The earlier Fedora 45 golden, removed on 2026-11-02, is recorded in [the matrix records](../history/acceptance-matrix-records.md).

`neon-kde-wayland` (BIOS, `install: appimage`) runs two KDE neon goldens for
catching KDE bugs early; see [KDE neon VMs](../lab/neon-vm.md). Like Aurora, it has no
row in the package matrix and replaces no required evidence. Run it when a
change touches KWin, the portal or Plasma integration, or when a KDE finding
needs splitting into "already released" and "new on master":

| neon edition | Golden | Plasma / KWin | Role |
| --- | --- | --- | --- |
| Unstable (git master) | `neon-unstable-noble-20261023-d613510c07bd` | master / 6.8.80, Qt 6.11.1 | Furthest-edge KDE target |
| User (release) | `neon-user-6.8.1-20261023-9ef808278853` | 6.8.1 / 6.8.1, Qt 6.11.1 | Newest released Plasma; the comparison point for Unstable findings |

Budgie runs as VM rows on the [Budgie goldens](../lab/vm-lab.md#budgie-goldens)
([#1275](https://github.com/putgd/put.gd-desktop/issues/1275)). They are
not required release gates. The nightly desktop check runs the Fedora 45 Budgie
row with its RPM, the only nightly row that installs the `fedora45` RPM
([nightly cells](../lab/remote-builders.md#what-the-nightly-check-runs)). The [Budgie page](../desktops/budgie.md) says what each row must
show; `tests/desktop/budgie.yaml` lists the scenarios.

| Row | Golden | Package | Must show |
| --- | --- | --- | --- |
| Fedora 44 Budgie (labwc 0.9.6) | `fedora44-budgie` | RPM (installed with `dnf` in the overlay; `lab.py install` takes the AppImage) | Everything except window capture and window recording. Window capture fails with `window_unavailable` naming the protocol (notification, Capture window tooltip, Settings → Advanced → Desktop support details). Window recording is not offered: `recording.capabilities` omits the `window` target with the reason and `recording.windows` answers `recording_unsupported` naming the protocol |
| Ubuntu Budgie 26.04 (labwc 0.9.3) | `ubuntu-budgie-2604` | DEB | As Fedora 44 |
| Fedora 45 Budgie (labwc 0.20.2) | `fedora45-budgie` | AppImage (`lab.py install`) and RPM (`dnf` in the overlay) | Everything, including window capture and window recording |
| Ubuntu Budgie 24.04 (Budgie 10.9, X11) | `ubuntu-budgie-2404` | DEB | Everything through the X11 adapter |
| Magpie at a recorded SHA on Mir 2.29+ | none (compositor only) | dev build or AppImage | Capture, clipboard, region and window; hotkey status truthful |

Hotkeys count only with real keyboard input (QMP or VNC), never `wtype`. The
headless `budgie_labwc_integration` test is supporting evidence only.

XWayland or `QT_QPA_PLATFORM=xcb` inside a Wayland session does not establish a
native GNOME/X11 or KDE/X11 result. Verify the actual login session/compositor
and Qt platform, along with the OS and desktop versions, in the evidence.

## Package format for issue acceptance

Acceptance for a single issue or pull request runs the exact candidate
**AppImage** on each required desktop by default. One image runs unchanged on
every distro, so a difference between desktops comes from the desktop rather
than from a different build, and the hosts need no install or removal. The
AppImage still uses the host's glibc, compositor, portals, D-Bus, AT-SPI and
clipboard.

Use the matching native DEB or RPM as well, on every desktop the issue
concerns, when the change or the finding involves:

- packaging: dependencies, maintainer scripts, the apt/dnf repositories,
  signing, upgrade or removal;
- the distro's own Qt, platform theme or accessibility stack (for example the
  Qt 6.4 AT-SPI gaps on Debian);
- the distro's GStreamer or FFmpeg (recording);
- desktop integration that differs by format: the installed desktop entry,
  icons, link handlers, autostart or the update path;
- a memory budget. The AppImage maps a different set of libraries, so its
  RSS/PSS is not what a native-package user sees; keep at least one native row.

A native-only regression report is accepted on the native package where it was
reported. Record the package format and its SHA-256 in every row; never present
an AppImage result as native evidence or the reverse.

This sets the default for issue-level runs only. The release profiles below
are unchanged: the [screen recording rows](#screen-recording-rows), the
[Linux update profile](#linux-update-profile-u1u16) and the
[native package full-acceptance profile](#native-package-full-acceptance-profile)
still test each format, and the AppImage profile does not replace them.

## NixOS on Wayland

Run the following matrix on [nixos66](../lab/remote-builders.md#nixos-nixos66-builder).
Start each install from the desktop or a terminal after a fresh login. Use the
session's own environment, including the audio, display and library paths.

| Install | Hyprland and Plasma 6 |
| --- | --- |
| Flake in a Nix profile, both AppImage modules off | Check the revision in About and the CLI, the Nix update message and login startup after reboot. |
| AppImage with `nixosModules.appimage` | Check the installed file, CLI, login after reboot and in-place zsync update. |
| AppImage with `nixosModules.appimage-run` | Repeat the AppImage checks by launching the file through binfmt. |

On each combination, check the tray, three capture hotkeys, scrolling capture,
editor and upload. Follow the link and verify the uploaded image in Firefox.
Record motion with audio and check playback. On Plasma, check that KWin grants
capture without a repeated prompt. On Hyprland use the
[documented XDG startup setup](../user/user-guide.md#launch-at-login-on-hyprland).

With a fresh reference, check that `inspectAccount` reports `authentication_required`.
A keychain error fails this check. Use the [builder's Proton session](../user/proton-drive.md#lab-sessions-on-the-builders)
under its Proton lock for a separate live upload. Keep the default builder
generation and its keep-alive intact after the run.

The [physical test record for #2746](https://github.com/putgd/put.gd-evidence/blob/04e557048d7a65012e3029898ab5ca6b693396b2/records/2026-12-19-nixos-2746/README.md)
identifies the builds tested. The [nightly rows](../lab/remote-builders.md#nixos-nightly-rows)
cover the published flake and nix-ld AppImage on Hyprland. Plasma and
appimage-run still need the physical checks.

## Hyprland (Omarchy) VM row

Hyprland was accepted on Omarchy 4.5 (`omarchy-hyprland-20261108`) in a VM.
Omarchy is not a release gate. The nightly desktop
check runs it with the AppImage on fresh overlays of the current golden
`omarchy-hyprland-20261206` (Omarchy `4.6.0-1`, Hyprland `0.57.2-12`, OpenSSL
`4.1.1-1`, Folio `0.8.4-1`, baked probe tools), profile `omarchy-hyprland`, with
real keyboard and tablet input through QEMU ([Hyprland adapter](../desktops/hyprland.md),
[Omarchy VM](../lab/omarchy-vm.md)).

| Package | Golden | Must show |
| --- | --- | --- |
| AppImage (no Arch package installed) | `omarchy-hyprland-20261206` (accepted on `omarchy-hyprland-20261108`) | Everything below; Folio (`0.8.4-1`) per-user plugin integration is implemented (`$XDG_DATA_HOME/folio/plugins/putgd/`, top-level right-click menu), full Omarchy 4.6 graphical re-acceptance pending (Nautilus was accepted on Omarchy 4.5 / `omarchy-hyprland-20261108` through **Scripts**) |
| Arch package (`pacman -U` after `pacman -Sy`) | same | Everything below; Folio (`0.8.4-1`) packaged plugin integration is implemented (`/usr/share/folio/plugins/putgd/manifest.json`, top-level right-click menu, refusing while an AppImage resident runs), full Omarchy 4.6 graphical re-acceptance pending (the packaged Nautilus plugin was accepted on Omarchy 4.5 / `omarchy-hyprland-20261108`). `omarchy-hyprland-20261206` ships OpenSSL `4.1.1-1` (`libcrypto.so.4`), unblocking Arch-package re-verification after [#1525](https://github.com/putgd/put.gd-desktop/issues/1525) |

- A drag that starts right after the region hotkey (from about 0.1 s) selects
  exactly what was dragged, on one and on two settled outputs. Just after an
  output appears, a drag started 1.5 s after the hotkey does too; an earlier one
  may reach the window underneath while the compositor is busy, and the next
  drag must then work normally.
- With a multi-second layer animation, the selector appears in one step and is
  not in the capture.
- Region (exact pixels, no selector outline, live and screenshot-first),
  desktop, window (exact against `grim -T`), refusal of put.gd's own windows.
- Hotkeys fire from real keys; conflicts with Omarchy's `PRINT` and
  `SUPER + SHIFT + S` are reported and both still work; rebind, unbind, quit
  and an Omarchy theme change leave `j/binds` with exactly Omarchy's binds plus
  put.gd's current ones; a hotkey with no resident is harmless.
- `capture_permission` with the rule text under a deny rule; capture works
  with the documented allow rules.
- Clipboard both ways with a GTK client, PRIMARY unchanged, Omarchy's
  clipboard history unaffected.
- Recording with no picker, cursor painted, motion score from a moving
  pattern; window recording by `stableId`.
- An output rotated and set back captures at the new geometry with the same
  resident.
- A real upload to an isolated `acceptance/` prefix (credentials lent through
  `tools/lab/provision_live_credentials.py`), from a hotkey and from the file
  manager (Nautilus on Omarchy 4.5 / `omarchy-hyprland-20261108`; Folio on
  Omarchy 4.6, live re-acceptance pending), each link opened from put.gd in
  Chromium; then the objects, history, profile and keychain entries are removed.
- Tray menu with one action run from it, notifications (a failure notice does
  not return after a reboot), file-manager upload menu (accepted on Nautilus in
  Omarchy 4.5; Folio plugin implemented for Omarchy 4.6, graphical re-acceptance
  pending), file dialogs, System/Dark/Light.

## Capture monitor, delay and repeat rows

Capture monitor, delayed capture and Repeat last region (#1363) are accepted on every
adapter, each in a session with two monitors of different sizes, from the release
packages. See [capture monitor, delay and repeat](../design/capture-delay.md).

| Desktop | Placement and package | Two monitors |
| --- | --- | --- |
| Cinnamon / X11 | Mint guest (`cinnamon-x11`), DEB `ubuntu24.04` | `lab.py launch` with its usual arguments (`--profile`, `--golden`, `--run`, `--bootstrap-key`, `--known-hosts`) plus `--heads 2 --layout 1280x800+0+0,1024x768+1280+0`, then `lab.py layout --run RUN` |
| GNOME 50 | Ubuntu guest (`gnome-wayland`), DEB `ubuntu26.04`; first with the golden's older extension still loaded, then after a reboot | the same |
| Plasma | Kubuntu guest (`kde-wayland`), DEB `ubuntu26.04` | the same |
| Budgie (labwc) | Fedora 45 Budgie guest (`fedora45-budgie`), AppImage | the same launch. `lab.py layout --run RUN` ended in "ssh failed" on this guest (2026-11-10); both heads are on after the launch, so read the layout with `wlr-randr` in the session and set it with `wlr-randr --output NAME --pos X,Y` if it is not the one wanted |
| Hyprland | Omarchy guest (`omarchy-hyprland`), Arch package | the same |

Each row must show:

1. Capture monitor with the pointer on each monitor gives that monitor's native size,
   and a desktop capture the union.
2. Repeat last region: refused with `repeat_unavailable` before any region; after one,
   the same rectangle again (same size, and the same pixels when nothing under it
   changed; change what is under it to see that the repeat is a new capture, not the
   old image); `repeat_layout_changed` after a monitor moves, and working again once
   the layout is restored.
3. A delayed desktop capture shows the countdown on the pointer's monitor, the image
   has no pill, and a hover state held through the delay is in it.
4. A delayed live region counts down after the selection; with Screenshot first it
   counts down before the frozen selector.
5. A click on the pill and `operation.cancel` both end the operation `cancelled` with
   no file.
6. A lock during the countdown ends it `session_locked` with no file.
7. The tray's Capture monitor, Repeat last region and Capture delay entries, the
   Capture region ▾ menu (Repeat last region) and the status band's Capture delay
   control, and the two unbound Hotkeys rows; a hotkey capture stays immediate with
   a tray delay chosen.
8. GNOME with a helper lacking capture protocol 2 reports monitor, repeat
   and delay unavailable. Verify window and desktop screenshots independently.
   With version 25 loaded, install version 28 without restarting Shell. Check
   both region modes from the tray and the existing shortcut. Cancel and
   compare saved pixels with the selected area. Verify Copy image works but
   its assigned shortcut reports `helper_outdated`. After logging back in,
   confirm version 28 and use that shortcut.

## Screen recording rows

Recording ([recording](../design/recording.md)) is accepted per package format, because
each format brings its own media stack: the DEBs and the RPM use the distro's
GStreamer and FFmpeg, while the AppImage carries its own and uses only the host's
VA-API, PipeWire and GPU drivers. Each row installs the exact package (or runs
the exact AppImage) and records a moving pattern through the production CLI:
prepare, start, pause, resume, stop, edit (a trim, a cut, a redaction over a time
selection, then undo and redo of each), preview, save copy and Upload to an isolated
local destination, for MP4, WebM, GIF and WebP. It keeps screenshots of the ready,
recording and review states, the capabilities JSON, the installed identity, and each
clip's motion score next to a static control from the same desktop. `putgd-record
--motion` is that static-control comparison only; it reports a clip-wide average and
can pass with the cut still in the clip.

**Review exports.** The export is checked as frames and sound, not by one score:

- The recorded pattern is **continuous motion** with content that identifies its moment
  (a frame counter or a timecode in the picture, and for MP4 and WebM a distinct tone in
  the part to be cut), and a cut spans part of it. The strict counter check needs that
  continuous motion; on a still or stepped pattern it proves nothing.
- Decode the exported file with a decoder that reads that format, frame by frame. For
  WebP that must be one that reads animated WebP (Pillow does; some FFmpeg `webp`
  decoders read still images only and fail every packet).
- At each join, the last frame before it and the first frame after it show the kept
  neighbours, and no counter value from inside the cut appears anywhere. The one allowed
  exception is a seam that intentionally opens on a **held picture from a cut**: where
  frames are far apart, a span that starts in a gap opens on the picture on screen at its
  start, which may come from inside the cut. Confirm from the working clip's packet
  times that the seam really lies in a gap before accepting a counter value there. A GIF
  or WebP samples at no more than 15 fps, so neighbouring pictures can merge; compare the
  nearest sampled frame.
- A cover's area is covered in every frame whose display interval overlaps the cover, or
  whose picture was captured under it (one rule, including a picture held into a kept span
  from a cover inside a cut or outside the trim), and uncovered in frames that neither
  overlap nor were captured under it. **Judge each tick by the picture it actually shows:**
  require the cover on every tick that shows a picture whose source display interval
  (its stored time to the next stored time) overlaps a cover, even when that picture's
  capture time and its exported interval lie outside the cover. The exception: where the
  exporter moves a later picture onto a span's last tick, judge that tick by that later
  picture. Allow these extra covered frames, which are not failures: a picture covered for
  its display interval stays covered for as long as it is shown, up to the next shown
  picture (there is no one-frame cap), and a capture time within the container's timestamp
  tolerance of a cover's bound counts as inside. **GIF:** times are centiseconds, so within
  a kept span require the cover wherever the ideal **or** the centisecond-rounded display
  interval overlaps it (a 66.667 ms frame stored as 70 ms is covered for both). **GIF
  allowance at a cut seam:** across a cut seam on a 66.667 ms tick the previous GIF picture
  can stay visible until 70 ms, uncovered by a cover that starts in the next span; it was
  captured before the cover, in the earlier span, so it shows nothing covered, and it
  passes. Nothing else passes just because it was captured before the cover began.
- Audio, for **MP4 and WebM with audio only** (GIF and WebP are always silent, so no
  tone check applies to them): the kept tone is present, no cut tone is heard beyond the
  allowance below, and there is no click at the join. **Audio exception:** when the source
  audio has a millisecond timestamp gap, up to about 1 ms of audio near a cut edge can
  remain, attenuated by the 4 ms fade with no guarantee of silence; a residue that short at
  the seam passes, a longer one fails.
- The decoded duration is compared with the expected number of output ticks within the
  container's timestamp precision (a GIF stores centiseconds, a Matroska file
  milliseconds). For an edit on the frame grid that is the review clock's kept time rounded
  to a tick; a GIF or WebP is
  capped at whole frames of kept time, except that the whole export keeps one tick, so an
  animation with less than one frame's worth of kept time lasts one frame, and a GIF's
  centisecond timestamps can extend it (one 15 fps tick of 66.667 ms can be stored as
  70 ms). A span of less than one frame can have zero ticks.
- Fold the window below 1180×720 and use the **Edits** overlay.

| Package | Desktop/session | Placement | What the row must show |
| --- | --- | --- | --- |
| Ubuntu 24.04 DEB | Mint 22.3 Cinnamon/X11 | physical `.74` (m74), or a Cinnamon VM on a builder | `ximagesrc` capture with the distro encoders |
| Ubuntu 26.04 DEB | Kubuntu 26.04 Plasma/X11 | physical `.72` switched to its Plasma X11 session for the check, or a Kubuntu 26.04 X11 VM | `ximagesrc` capture; VA-API live encoding |
| Ubuntu 26.04 DEB | Ubuntu 26.04 GNOME/Wayland, Kubuntu 26.04 Plasma/Wayland | physical `.72` (Plasma 6.6 Wayland, its default session) for Plasma; VMs on a builder for GNOME | Mutter and KWin native streams from the installed helper; the portal path |
| Debian 13 DEB (`putgd-VERSION-debian13-x86_64.deb`) | Debian 13 Plasma/Wayland | physical `.69` | `kde-screencast` from the installed `putgd-record.desktop`; the portal path |
| Fedora 44 RPM | Fedora 44 GNOME/Wayland | Fedora 44 GNOME 50 Wayland VM on f44 | `mutter-screencast` and the portal; explicit Cisco OpenH264 installation (the one-line installer performs it when the repo is enabled); the actionable `h264_encoder_unusable` message with the `noopenh264` placeholder. Recommends alone do not replace that conflicting placeholder |
| AppImage | Kubuntu, Debian and Fedora 44 as above | Physical Kubuntu and Debian, Fedora 44 GNOME VM | every plugin loaded from the image; the host GPU encoder used where it works and the bundled x264 where it does not (stock Fedora); AppRun's KWin entry giving `kde-screencast` on Plasma/Wayland and removed on exit |

Each DEB installs only on the release it was built for. The Ubuntu 24.04 and
26.04 DEBs require FFmpeg 6.1 and 8.0 sonames (`libavcodec60`, `libavcodec62`),
and Debian 13 ships 7.1, so Debian rows install the release `debian13` DEB, built
in a Debian 13 container against `libavcodec61` (issue #85). Before that asset
existed they used a DEB built on the Debian host.

## Scrolling capture rows

Scrolling capture (#1376, rebuilt in #1515, [design](../design/scroll-capture.md)) is accepted on
every adapter, from the release packages, on the exact build. Auto-scroll sends real wheel events,
so a physical desktop is used under its lease, with nothing else on the screen, and a guest keeps
the wall visible. "You scroll" is a relative mouse through `/dev/uinput` turning its wheel at a
person's pace (bursts, pauses, one way back up), never put.gd. A wrong place looks like a valid
image, so every case decodes the page: a ruler of 40 px rows, each painted with its index as a bar
code and as text, in a window the test opened, in Firefox or Chromium, and in a Qt and a GTK 4
application; live pages are compared with the browser's own full-page picture in 64-row bands,
leaving out what the page pins. A capture that reaches the end of the page must show every row once, in order, at the expected
height; a row that ends earlier (the cap, Done halfway, Cancel) passes as its own **Passes when**
says. No PNG has a cursor, ring, bar or notification pixel.

| Desktop | Placement and package |
| --- | --- |
| Cinnamon / X11 | physical `.74` (m74), Ubuntu 24.04 DEB |
| GNOME 50 | Fedora 44 GNOME 50 Wayland VM on f44, Fedora 44 RPM with the package's extension, at 100% and at 125% |
| Plasma, KWin 6.3 | physical `.69` (d69), Debian 13 DEB, and its AppImage (AppRun's per-mount entry must list `org_kde_kwin_fake_input`) |
| Plasma, KWin 6.8 or later | physical aurora-amd, an Aurora 45 or neon guest, AppImage |
| Budgie 10.10 (labwc 0.20) | Fedora 45 Budgie guest (`fedora45-budgie`), AppImage |
| Hyprland (Omarchy 4.5) | Omarchy guest (`omarchy-hyprland`), AppImage and Arch package |

| Case | Passes when |
| --- | --- |
| You scroll the fixture window to its end, then Done | exact, `done`, `scrolledBy: user`; the X server or compositor saw no event from put.gd |
| Auto-scroll the fixture window, left alone | exact, `end_of_content`, finished by itself |
| Fixture window with sticky header and footer, both drivers | header once, footer once, body exact |
| You scroll down, back up past the start, down again | the image grows at both ends, every row once |
| The same ruler page in Firefox and in Chromium, both drivers | every row once, in order |
| A Qt and a GTK 4 text view of 1,500 numbered lines, wide and narrow | 1,500 distinct bands at one pitch |
| Auto-scroll from halfway down with scroll to the top first on | row 0 first, every row once, `end_of_content` |
| Auto-scroll on mid-capture, then the mouse moved, then Auto-scroll again | one exact image, `scrolledBy: both`; nothing injected from the first motion until Auto-scroll |
| Lost while the user scrolls, then found again, once and several times | `foundAgain` in helper, CLI and MCP results; History note and `scroll_found_again` notice (or existing warning), correct count, unchanged `endReason` and `truncated`; repeated rows without a hint stay lost until the place is proved |
| An image that does not match the page at the end or on the way back (the ruler of #2828, the page of #2819), or a step past the screen joined at a look-alike (#3006, only some of them) | `mismatched` above 0 in helper, CLI and MCP results; History note and `scroll_mismatch` notice; the image is kept and uploaded, `endReason` and `truncated` unchanged. Good captures of real pages scrolled down, up and down again: 0 |
| One step down on a page where a piece of the first screen appears again at the bottom of the second (#2804, most of them) | the image as before, possibly reversed; `orderUnsure` above 0 in helper, CLI and MCP results; History note and `scroll_wrong_order` notice; `endReason` and `truncated` unchanged. A page without such a piece: 0 |
| A jump past the screen with the scrollbar, then back | **Lost the page**, then found again; the image exact |
| Auto-scroll on a page that rearranges itself (a GitHub pull request in Chrome) | **Auto-scroll lost the page**; scrolled back, **Found the page again**; **Auto-scroll** carries on |
| Auto-scroll in Chrome on a long page (Python's `stdtypes`, dark) | no cell of the image left unwritten (pure black on the 8-column grid) |
| Page taller than the cap | exact prefix at the cap height, `height_cap`, the warning shown and uploaded |
| The next capture right after the cap warning or an upload notice | exact: no put.gd notification in the image |
| Done halfway, in each state of the bar | exact prefix, `done` (`lost_track` when lost), uploaded |
| Cancel in each state | no history row, no staging files |
| A region that fills the screen | the bar inside its corner, Done and Cancel work, no bar pixel in the image |
| Done by the `scroll` hotkey (all desktops) and by Esc (X11) | the image kept; the bar named the key |
| Fractional scale, where the desktop has one | every row once, in order, seams at most one pixel |
| Agent-only run through MCP, both drivers | the same result with no pointer or keyboard from the driver; the PNG found by the returned SHA-256 |
| The hotkey and a real drag | the bar and ring visible beside the rectangle, an exact PNG |
| GNOME with version 25 loaded and version 28 installed | The tray and an assigned `scroll` hotkey start scrolling capture. An assigned `scrolledit` hotkey reports `helper_outdated` until the next login |
| Live web pages in Firefox and Chromium (search results, the user guide, an encyclopedia article, a documentation page, a long pull request, a reference page longer than the cap, a news front page and a long thread, a question page, an article with a cookie banner), both drivers | every page under the cap whole, with pinned parts once and the bands equal to the browser's own picture outside them; a page over the cap `height_cap` with an exact prefix; never a wrong row ([known limits](../design/scroll-capture.md#known-limits)) |
| Memory | the resident is back under the idle target after the work drains |

Hyprland shows the pointer in every frame, and Omarchy keeps closed notification cards on
screen: both are why those two cases exist.

## Text recognition and QR code rows

Copy text, the editor's text tools and History's QR code (#1428,
[design](../design/text-recognition.md)) are accepted once, on one complete candidate that is a
manually dispatched CI run of the integration branch at a recorded commit, with receipts. The final candidate
was 357210d2f1cb7b65f77166e34eb535d42e497fd0 (CI run 43448444706). Some rows were observed on the earlier
candidates fe838a950 (CI run 43394391197) or 8a3294c3c (CI run 43423721988) and are labelled below. This
section is a checklist run with scripts, not a list of tests to add to CI. Nothing in it enters CI as a
timing, latency or desktop test. A cell is one desktop with one package kind: Mint Cinnamon/X11
(m74), Fedora 44 GNOME/Wayland VM on f44, Ubuntu GNOME/Wayland, Kubuntu Plasma/Wayland (k72), Debian
Plasma/Wayland (d69), Aurora, Budgie on labwc and Hyprland, each with its native package and with
the AppImage where this matrix has an AppImage row. The matrix's GNOME/X11 and KDE/X11 rows get the
pipeline check only: the hotkey, an independent paste and the helper's exit.

Quality is scored per engine build, not per desktop, because on fixed images the result depends on the
Tesseract build and its data. The stored corpus (174 real captures from six desktops, two real
GNOME 4K screens and two 24 px pages, with transcripts) is scored offline against each engine build put.gd ships with: Ubuntu 24.04 and Mint 22,
Ubuntu 26.04, Debian 13, Fedora 44 and 45, Arch, and the AppImage's own. The desktop cells then prove
the pipeline: the hotkey, an independent paste, memory, the helper's peak and its exit.

| Case | Passes when |
| --- | --- |
| Every desktop, through the real hotkey, tray entry and window button | The selector opens, and an independent second application pastes the text |
| Text bars, per engine build and per target class, never pooled | Median character error rate at most 2 percent for body text of 11 px and larger and at most 5 percent for smaller interface text, after NFC and collapsed whitespace, case-sensitively. URLs and email addresses of 11 px and larger match exactly at least 90 percent of the time. A second language (German, from the distribution's package) meets the body bar on one engine build |
| Hidden and hostile content | Near-white text on white and 3 px glyphs are not copied. Control, bidirectional-override and zero-width characters are removed. A small code inside a page image is read |
| Limits and bands | A 24-megapixel image, the same with three languages loaded, a very wide image, an image over the limit, a dense image with no blank row at any cut (no line lost or doubled), a tall two-column page (one column at a time at 4 megapixels or more) and a code larger than a band, with `truncated` true where the time budget stops it |
| Quick redact | A synthetic page of fake emails, phone numbers, addresses, card numbers and tokens at 11 px and larger in four fonts, light and dark: every item is covered (all 17 items on each of the 24 pages and 30 of 30 hashes in #1463's measurement). A page of ordinary prose and a page of code with no item of any category: at most one redaction each. A page of hashes: each is redacted. The exported PNG holds no original pixel under a mark |
| Quick redact, name, list and patterns (#1618) | Real captures, not only synthetic pages, each opened in the editor on the desktop that took it, with every Quick redact category chosen. A Konsole or GNOME Terminal prompt with the lab user (`user@host:~$`, with the login covered and a near miss such as `users` left alone). A file manager window that shows `/home/<user>/…`. A browser page that shows "Signed in as" and the account's real name. A saved list of three words over a document, and two saved patterns (a ticket ID and an internal hostname) over a real issue tracker or chat page, with a pattern that must match across a wrapped line (written with `\s`, such as `quick\sredact`; a literal space must not match the break). A page of near-miss prose (`Patricks`, `Hudson Bay`, `pattern`, `pat`) where only the user's own surname is covered. Editing suggestions: select and move a suggested mark and see "Suggested: …" and `suggested` in `editor.inspect`; delete one, run Quick redact again and it is not added back; undo the delete and it returns; Remove suggestions takes away only the suggested marks and keeps one drawn by hand. The exported PNG holds no original pixel under any mark, and a diagnostics package made afterwards holds none of the words or patterns |
| Quick redact, pattern child (#1618) | A runaway pattern (`(?:(?=.*+)){3000}\w{12}` and `(?:(?=.*+).)+\d`, and `(a+)+$`) on a real page is skipped and named ("Pattern N didn't finish and was skipped.") with the email, the saved word and the other patterns' marks all landing, and the matcher answers within its budget plus 1 s. PCRE2's own limit can end `(a+)+$` well before the deadline. Closing the editor while a pattern runs leaves no `putgd-ui --match-patterns` process behind (checked with `ps` after the editor ends), and the resident and the editor exit normally. A Quick redact with no patterns (every kind but `list`, `list` with words only, or no list) starts no child at all (no `--match-patterns` process at any moment). A drag started during Quick redact makes the marks wait for the drag to end, up to 20 s from the start of Quick redact, and count as their own undo step; a drag still active then makes the command answer `editor_busy` and add nothing; starting Quick redact mid-drag answers `editor_busy` at once; and an agent's `editor.apply` or `editor.view` edit during a drag answers `editor_busy`. A slow account lookup (more than 1 s) lets the other categories run and says "My username and name was not checked: the account lookup did not answer in time." with `nameUnchecked: true` |
| Editor privacy | A word under a Redact mark added, moved or restored by redo after recognition cannot be selected, copied or returned by `editor.inspect`, and a late result for an old revision is rejected |
| Codes | QR from 3 px per module to full screen, light and dark, versions 1 to 10 and one version 40, rotated, on a busy background, several in one region. Micro QR, Data Matrix and Aztec. URL, Wi-Fi, contact, plain and binary payloads. Show QR code and its saved PNG are read back by two independent decoders (ZXing's and zbar's command-line tools) for a short link, a long presigned link and the longest allowed link |
| Privacy | With debug logging on, canary strings recognized in a capture appear nowhere in the journal, the History database, logs, notifications, UI checkpoints, a diagnostics package or any file under `/tmp` and the runtime directory, and pixels of a screen capture appear in no file either. A completed text operation leaves no journal row |
| Clipboard | A user copy made during recognition is not overwritten. A pending upload link does not overwrite the text. A later explicit copy supersedes it. `copy: false` leaves the clipboard alone. Multi-line Unicode text pastes intact, PRIMARY is untouched, and the text still pastes after the editor closes, after the resident quits (through the clipboard keeper on Budgie and Hyprland) and after an AppImage is unmounted |
| Helper failures | Crash, hang past the deadline, each resource limit reached, cancel, wrong build, wrong protocol, corrupt or missing data, confinement refused and the parent killed mid-job each end in the fixed error, with the exact child and any thread of it gone and no recognized text or screen pixels on disk |
| Confinement | From a test build of the helper, opening a socket, executing a program, starting a child process, writing a file in the home directory, reading a file outside the allowed directories and reading another process's memory each fail, on a first recognition and on later bands, with the distribution's OpenMP build. The Landlock ABI is recorded for every target |
| Unavailable paths | Helper or data missing. GNOME extension version 22 loaded with 23 installed. Each source on each desktop against that adapter's capability report. A locked screen. A History item with no local copy |
| Packages | A clean install of each target with recommended and weak dependencies off still has the engine and English data. An upgrade from the previous nightly through the signed apt, dnf and pacman repositories. A rebuild from the extracted source archive. The recording Recommends are unchanged. The native audit and the AppImage audit cover the helper and the vendored generator's notice |
| Window sizes | The command band at the compact width (1060 × 680) and at enlarged text, in the UI catalog and on one desktop |
| Memory | The resident's `/proc/<pid>/maps` after 20 `text.recognize` monitor jobs, 5 driven region actions and a 180 second wait holds none of the idle forbidden libraries, Tesseract, Leptonica, ZXing-cpp, libcurl or libarchive (`libgomp` is allowed). Idle RSS and PSS stay under the 40 MiB target. The result cache grows the resident by under 8 MiB after 60 seconds and is gone after 120. The helper's peak stays within its budget of 320 MiB with English data plus the trimmed size of any other language's data (384 MiB at most), including a dense 24-megapixel input and three languages |
| Latency | From the end of the selection to the clipboard acknowledgement over 30 runs on m74 for the native package and the AppImage and 5 runs in every other cell, with spawn, engine start, recognition and copy recorded separately. The times are recorded, not gated: Patrick withdrew the 1 second and 3 second bars on 2026-11-13. The hotkey-to-selector time of the other captures does not change |

### What was observed

The numbers are in [text recognition](../design/text-recognition.md). Receipts are in the
put.gd-evidence records for each candidate. A row says "met" only where the report of the run says so.

| Row | Observed |
| --- | --- |
| Every desktop, through the real hotkey, tray entry and window button | On 357210d2f, a real hotkey pasted the exact three-line fixture from an independent reader with the helper exiting 0 on 12 cells: f44 GNOME Wayland (RPM and AppImage), k72 Plasma Wayland (DEB and AppImage), Aurora Plasma Wayland (AppImage), d69 Plasma Wayland (DEB and AppImage), an Ubuntu 26.04 GNOME Wayland guest (DEB), a Fedora 44 Budgie guest (AppImage), an Omarchy Hyprland guest (AppImage), a Kubuntu 26.04 Plasma X11 guest (DEB) and an Ubuntu 24.04 GNOME 46 X11 guest (DEB). On m74 (Cinnamon X11) the hotkey, tray entry and window button each pasted the exact 55-character fixture for the native package and the AppImage, with all six helpers exiting 0. The tray rows activate the registered menu entry and are not a pointer click on the panel. On fe838a950 and 8a3294c3c the tray entry and window button also pasted on f44, k72, an Ubuntu GNOME guest, Budgie and Hyprland and, on 8a3294c3c, on both X11 guests, where a text capture left Repeat last region's rectangle alone |
| Text bars, URL and email exact match, German | Met on every engine build (Mint 22 and Ubuntu 24.04, Ubuntu 26.04, Debian 13, Fedora 44, Arch's 23 MB model and the AppImage), 178 images each. Arch's URL rate is 50 of 52 (96.15 percent) and every other rate 52 of 52. German: 12 captures, 816 words, median 0 percent |
| Hidden and hostile content | Met |
| Limits and bands | Met for a dense 24-megapixel image with English and with three languages on all six engine builds, and a tall two-column page (90 of 90 lines). The other limit cases carried forward from fe838a950 |
| Quick redact | On 357210d2f, 431 of 439 items, with the synthetic GitHub token missed on all eight 14 px pages. After #1465, measured offscreen through the real editor and helper on k72 and not on a live desktop, every item on all 24 pages, 30 of 30 hashes, 0 marks on the clean and negative pages, 456 of 456 realistic tokens and 303 of 304 held-out items. On all 12 final cells, the email category made exactly one mark on the email and the saved PNG was opaque, driven through the production editor action rather than a pointer click on the menu |
| Quick redact, name, list and patterns (#1618) | Verified in parts, by build and desktop. **Build 325344749 (tree `2f29dea71`, manual CI run 44299554859), installed native packages, f44 GNOME Wayland and m74 Cinnamon X11** ([final acceptance](https://github.com/putgd/put.gd-evidence/tree/832c6cebd48bbc35b45b9b880589dc899298ebf1/records/2026-11-18-pr-1631-final-acceptance)): every exported mark fully black and nothing outside the marks changed. With the runaway patterns `(a+)+$` and `(?:(?=.*+).)+\d`, only `(a+)+$` was skipped and named (then worded "took too long"; through the real menu on f44), in 0.4 to 1.4 s; `(?:(?=.*+).)+\d` finished within the budget and was not skipped. The editor answered every poll (slowest 0.08 s) and the email, key, name and list marks landed. Discard mid-run left no `--match-patterns` process 0.065 s later on both. The no-patterns path never started a child (sampled every 5 ms, both). `(?i)\bquick\sredact\b` covered a wrapped line on f44, including the #1618 issue page. The save-time check refused `(` and `a*` in place and saved `(a+)+$`, `\C` and `(?<=ID-)\d+` (f44). A terminal prompt (login covered, `users` and `username1` left alone) and a GitHub profile with the list word `Patrick Hudson` passed on both. Near misses (`patricks`, `pattern`, `pat`, `hudsonia`, `patrickson`) were left alone, and the name forms were checked on f44. Deleted suggestions stayed deleted on a second run (f44 and m74), one undo restored them, and `removeSuggestions` left a hand-drawn mark and then answered `edit_shape_missing` (both). A diagnostics bundle with and without names, made after saving words and patterns, held none of them and showed `{"count": 3}` for each list (f44). m74 did not run the real-package pattern rows, the Settings check or the bundle scan. **Build 1f883eeaf, m74** ([recheck](https://github.com/putgd/put.gd-evidence/tree/08015dd80a2ad95810947334804878e874fa7ebf/records/2026-11-18-pr-1631-coderabbit-recheck)): patterns see the text as shown (`^Café$` and `[A-Z]{3}-\d+` covered `Café` and `ABC-12` and not `cafe` or `abc-34`); marks per visual row (`ALPHA-\s*BETA` on a wrapped column gave two marks, one per row, and a layout with other text between `ALPHA-` and `BETA` on their rows gave none, since OCR puts that text between them); `(a+)+$` skipped with the new "didn't finish" wording through the real menu while `#\d{4}` and the list word landed; Discard mid-run left no child; Settings kept `projectalpha` and `ProjectAlpha` both and refused a 501-character pattern (500 spaces and `x`) while 500 saved. **Earlier runs** at earlier builds: the [recheck](https://github.com/putgd/put.gd-evidence/tree/fbd3313fe1d0b938f7bebdbaf3c4e926d5d16a84/records/2026-11-18-pr-1631-final-recheck) (build 31de163ea, on k72, m74 and f44, with delete-and-re-run passing on m74 under the half-overlap rule, and `removeSuggestions` passing on f44) and the [first run](https://github.com/putgd/put.gd-evidence/tree/df36acfba0583e5d3664013ced2e6c13f53b79fa/records/2026-11-18-pr-1631-quick-redact-names), which exercised delete-and-re-run (pass on f44 and k72, and a failure on m74 under the earlier exact-rectangle rule) and included a real file manager window showing `/home/<user>` (Nautilus on f44, Dolphin on k72, Nemo on m74) with the username covered on all three. Two recognition limits showed there, not matcher faults: Nautilus's selected location-bar text (light text on the blue selection) was not read until the selection was cleared, and Dolphin's small location-bar text was read as `ck/\|`, so the run set Dolphin's `ShowFullPathInTitlebar` and the title and breadcrumb were read and covered. **Not verified on the merged head `1092a9764`:** nothing was run on that merge commit itself. Its Quick redact sources (editor, runner, window, account, Settings, validators, MCP and schemas) are identical to 1f883eeaf's, but the evidence for each subcase is the build named above. **Not verified on any build:** the drag cases (marks waiting for a drag, `editor_busy` after 20 s, starting Quick redact mid-drag, agent edits answering `editor_busy` during a drag), and the account lookup's 1 s wait and `nameUnchecked` |
| Editor privacy | Met on the native package and the AppImage: the redacted word was excluded from inspect, select and copy, and old result IDs returned `edit_stale`. A forced obsolete result after a revision change was not driven on a live desktop. A test in CI covers it |
| Codes | 182 of 183 contract-safe fixtures decoded. A rotated 3 px Micro QR is unread, and the busy page read 3 of 4 codes, 4 of 4 with a black frame. Show QR code and its readback by two decoders (short, long and maximum links) were observed on fe838a950 and not rerun |
| Privacy | Met on m74 for the native package and the AppImage, with a debug-on canary absent from every checked place |
| Clipboard | Met on m74 for both package kinds, including a 50-character two-line German paste, after the editor closed, after the resident quit and after the AppImage unmounted. The keeper kept the text after the resident quit and exited when another application copied, on Budgie and Hyprland (8a3294c3c) |
| Helper failures | 18 of 18 rows including two controls, on 357210d2f |
| Confinement | 16 of 16 rows including two recognition controls, on an unsanitized native build with Landlock ABI 6 |
| Unavailable paths | With extension 22 loaded and 23 installed without a logout (8a3294c3c): the window button showed the log-out dialog, region actions returned `helper_outdated`, other hotkey recording worked, and window, monitor, desktop, clipboard and file sources worked. After a logout and login the text hotkey pasted the exact text. A History item whose retained copy was withheld returned `artifact_missing` and left the clipboard alone (fe838a950) |
| Packages | Clean installs of a DEB, an RPM and a pacman package, the source-archive rebuild, the stable CVE rehearsal and the notices were met on bcb868f9a and carried forward. The recording Recommends are unchanged |
| Upgrade through the signed repositories | Met on the first published nightly with the feature, 26.1114.5000 (df229be29), from 26.1113.4757 on systems without Tesseract data ([receipts](https://github.com/putgd/put.gd-evidence/blob/b00bc1114fc5ae1c91a2ab399afa7c95fed924a5/records/2026-11-14-issue-1428-repo-upgrade/README.md)). apt on d69 (Debian 13, Plasma Wayland): the upgrade of put.gd alone installed `tesseract-ocr-eng` and `tesseract-ocr`. dnf on f44 (Fedora 44, GNOME Wayland): the English data was already there, pulled in by FFmpeg; with extension 22 loaded, a region action answered `helper_outdated` until the next login, as documented. pacman on a fresh Omarchy guest (Hyprland): `omarchy update` installed `tesseract` and `tesseract-data-eng`, and Afrikaans data as pacman's default provider, which #1524 has since stopped. Omarchy refuses a direct `pacman -Syu`. On each, the signatures were accepted with the shipped checks, `putgd-ocr --version-json` ran, and one Copy text job pasted the exact 62-character fixture, read back with `wl-paste`. On Omarchy the job was driven by hotkey, because `putgd-cli` cannot load there ([#1525](https://github.com/putgd/put.gd-desktop/issues/1525)) |
| Window sizes | The command band at 1060 px at normal and 150 percent text was checked on f44 on fe838a950 and not rerun |
| Memory | After the workload, none of the forbidden libraries was mapped and the frozen Gate C evaluator was met on m74 (357210d2f) and nine other cells (8a3294c3c). The helper's highest peak was 126,064 KiB |
| Latency | Recorded, not gated. 30 runs per batch on m74, and five runs on each other cell |
| Other captures' hotkey-to-selector | A first A/B measured a p95 of 215.17 ms against 199.35 ms. A larger study measured -0.21 ms warm and +6.65 ms after 40 s of quiet, with both intervals including zero. It neither confirms nor rules out a difference |

**Not run.**

- Aurora with a layered native RPM. Aurora ran the AppImage, because layering and rebooting would have
  changed the host's session.
- A forced late editor result on a live desktop. A test in CI covers it.
- A physical k72 Plasma X11 session. Two fresh X11 guests ran instead.
- A final-build rerun of the broader tray, window, QR, History, word-selection, command-band and
  unavailable-path checks, which were observed on fe838a950, and of the Ubuntu Wayland AppImage smoke on
  357210d2f.
- A retest of the selector's visible hint. The generic hint was accepted.
- Quick redact's name, list and patterns (#1618) on the merged head `1092a9764`, on a saved list of
  three words over a document, on the AppImage, and on desktops other than f44 GNOME, m74 Cinnamon
  and k72 Plasma, and the drag and account-lookup cases listed in its row above.
  The runs used the native packages.

## AppImage full-acceptance profile

One pass of the exact published AppImage on every desktop below, with every item
evidenced on every desktop. A failed item is a finding and gets its own issue; the
pass still reports it as a fail. An item that can't run on a desktop needs a
written reason, and Patrick decides whether the pass counts as complete. Nothing
is skipped silently. The passes so far are
[2026-10-21, nightly 842](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-21-appimage-full-acceptance/README.md),
[2026-10-22, nightly 942](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-22-appimage-full-acceptance-rerun/README.md) and
[2026-10-23, Qt 6.12.0 (#418)](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-23-appimage-qt612-418/README.md).

| Desktop | Placement |
| --- | --- |
| Fedora 44 GNOME Wayland | Fedora 44 GNOME 50 Wayland VM on f44, with the release's own `putgd-gnome50` extension as a user copy |
| Debian 13 Plasma 6.3 Wayland | physical `.69` (d69) |
| Kubuntu 26.04 Plasma 6.6 Wayland | physical `.72` (k72) |
| Linux Mint 22.3 Cinnamon X11 | physical `.74` (m74) |
| Ubuntu 26.04 GNOME Wayland | VM: an overlay of `gnome-provisioned-20261016` on f44 or d69. Remove that golden's old put.gd DEB first, and install the release's extension. |
| Aurora 45 (Universal Blue, Fedora Atomic KDE, Fedora 45 base) | VM: an overlay of `aurora-testing-45.20261101.2-ec2-20261102-a1` on any builder ([Aurora VM](../lab/aurora-vm.md#plasma-68-golden)). Required. |
| Aurora 44 (Fedora 44 base) | VM: an overlay of `aurora-stable-44.20260908.1-v3-492c3f8945d1` on f44. Optional second Aurora row; its updater pulls a new `stable` image two minutes after boot unless `uupd.timer` is stopped first ([Aurora VM](../lab/aurora-vm.md#automatic-updates)). |

Each desktop uses a private profile: `XDG_CONFIG_HOME`, `XDG_STATE_HOME`,
`XDG_CACHE_HOME` and `XDG_RUNTIME_DIR` of its own. The data home is the user's,
because AppRun registers KWin's permissions and the Wayland icon entries there.
Uploads go to the loopback S3 fixture (`tests/fixtures/s3_server.py`) and never to
a real bucket. Physical desktops need a coordinator lock, a quiet host for the
memory window and the coordinator's OK for each logout.

- **A. Identity:** the AppImage is downloaded from its GitHub release.
  - Its SHA-256 matches `SHA256SUMS`, and `--version-json` reports the release tag.
  - `--appimage-updateinformation` is `zsync|https://app.put.gd/dl/nightly/appimage.zsync` (stable releases: the stable channel).
  - The image root holds exactly one desktop entry, `putgd.desktop`, without `NoDisplay`.
  - Record the OS, desktop and compositor versions, the type of the real login session (`loginctl`, not XWayland) and the Qt platform plugin each put.gd process loads.
- **B. Start:** the AppImage starts from a terminal or the file manager with FUSE, with no extra installs on Aurora.
  - The resident, `putgd-ui` and `session.sock` are up, and `putgd-ui` uses the native platform on Wayland.
  - The tray icon is present, and its menu opens with a real click.
  - The put.gd icon shows in the title bar (where the window decoration draws app icons) and in the task switcher.
- **C. Idle memory:** after a 180 s idle window, the resident's RSS and PSS are under the 40 MiB budget.
  - The nightly desktop check enforces the budget and the library list on every row, in its **Idle memory** cell. It reads a fresh private resident in the row's guest, without the driver's forced accessibility bridge. A size over the budget is reported as not run rather than red when the guest or builder load is at or above its core count; a forbidden library is red at any load. The receipt records RSS, PSS, USS, the libraries, the load and the resident's image page release.
  - The resident unmaps its clean library pages about 32 s after going quiet, except for segments holding a private or swapped page, or when `/proc/self/pagemap` is unreadable ([architecture](../design/architecture.md)). So the window's RSS normally leaves them out and a growth in shared libraries barely moves it. The library list catches a forbidden library that gets mapped; growth inside a library that is already allowed can go unseen.
  - No GTK, KDE platform theme, `libssl` or `libQt6Network` is mapped in the resident.
    `libcrypto` is not on the list, but the bundled Qt does not link it, so a `libcrypto` mapping in the
    AppImage resident is still recorded as a finding. (The Fedora native package maps it through the
    distro's `libQt6Core`; see the native profile's C and [#1171](https://github.com/putgd/put.gd-desktop/issues/1171).)
- **D. Capture:** region, window and desktop captures each produce a PNG with a history entry.
  - **Edit & upload:** a blur and a solid redaction, checked in the uploaded pixels, then Upload.
  - **Save a copy…** opens the desktop's portal chooser (the themed fallback only where no portal FileChooser exists), and the saved file exists.
  - The link is copied according to the clipboard setting: each link on every desktop, plus the list behaviour on at least one.
- **E. Recording:** a moving pattern, recorded through the production path: prepare, start, pause, resume, stop.
  - In the Review window ([layout and rules](../design/recording/overlay-and-review.md#review-window)): a trim, a cut over identifiable content, a redaction over a time selection, and undo and redo of each. Fold the window below 1180×720 and use the **Edits** overlay.
  - Export MP4, WebM, GIF and WebP and save one copy through the chooser; check each export by the **Review exports** list under [Screen recording rows](#screen-recording-rows): frames at the join, covered frames, audio and expected duration.
  - Each clip's motion score is compared with a static control recorded on the same desktop (the only use of `--motion`).
  - Record the live encoder (VA-API or the bundled x264).
  - On Plasma Wayland, AppRun's KWin entry gives `kde-screencast`, and the entry is removed on exit.
- **F. Notifications:** the link-ready notification appears, and a real click on it opens the link in the desktop's real default browser, which loads the image.
  - The image is a synthetic PNG uploaded public-read to the live S3 test prefix (`put.gd/acceptance/`, key set 2), so `https://put.gd/<key>` serves it. It's deleted afterwards with **Delete from destination**, and the prefix is listed empty.
  - The browser runs in a temporary profile, never one of Patrick's. Where the default `https` handler isn't a browser (the ChatGPT app on d69 and k72), Firefox is made the default for the test only, and `mimeapps.list` is restored byte for byte afterwards.
  - The frame shows the address bar and the image. A recorded `x-scheme-handler/https` handler (#326's recorder) stays as a supporting check of the opener's environment.
- **G. History:** entries show with previews, including a video poster, and **Copy image** puts the same pixels on the clipboard.
  - **Delete from destination…** removes the uploaded object from the fixture, and the row shows "Deleted from destination". The local file is kept by design.
- **H. Settings:** a theme switch (System, Dark, Light) repaints the open window live.
  - **Updates** shows **Channel** on *Nightly*, the build's own (*Stable* and *Nightly* are the only choices since #344), with a status from the live app.put.gd feed.
  - **Check now** works, and the nightly channel shows no notification.
- **I. Start at login:** turn on **Launch at login**, then do a real logout and login. Put.gd must start from the AppImage.
  - Physical desktops: with the coordinator's OK, after checking that no other session holds work on the host.
  - VMs: through their autologin.
- **J. Update check:** `appimageupdatetool --check-for-update` against the published zsync gives the correct answer for the feed at that moment. The full N→N+1 update is #296's check.
- **K. Clean exit and cleanup:** quit from the tray, and nothing of put.gd keeps running.
  - The AppImage, the `putgd-appimage-*` and icon entries, the autostart entry, the profile and the caches are removed.
  - VM overlays, tunnels and wall tiles are removed, and locks are released with `--verified-clean`.

Evidence per desktop:
- a desktops × A–K pass/fail table, with versions, memory numbers, encoders and motion scores;
- annotated full-desktop pictures of the tray menu, Settings, a capture in the editor, the Review window, the native **Save a copy…** chooser and the link-ready notification;
- every frame checked before it is kept.

## Linux update profile (U1–U16)

One pass proves that every Linux install format updates from one published nightly to the next,
through every route a user would take. The pass uses two consecutive published nightlies, N and N+1, as
CI and the signer published them. Neither is rebuilt.

The same rules as the AppImage profile apply:
- every item is evidenced on every desktop where it applies;
- a failed item is a finding with its own labelled issue, and the pass reports it as a fail;
- an item that can't run needs a written reason, and Patrick decides whether the pass counts.

The passes so far are listed in the evidence folders named `*-linux-update-acceptance`.

**Inputs:**
- **N and N+1:** the published GitHub releases, each checked against its `SHA256SUMS`. Both must contain
  every change the pass accepts, and N+1 must be the newest nightly while the desktops run.
- **Lab stable, until the first stable release exists:** U6's populated-stable leg, U10 and U14's stable
  half need a stable channel. Real nightlies trust only the real stable key, so this leg uses lab-key
  builds of N+1's commit:
  - one local commit puts a lab-only stable key in `packaging/linux/repo/keys/`, and empty commits give
    the versions;
  - the builds are nightly L1, stable S1 (older than L1) and stable S2, for every target (the three DEBs,
    the RPM and the AppImage), plus stable S3 for the AppImage;
  - they are published under `pkg.put.gd/lab/` only: nightlies by the signer's lab scope, stable signed
    with the lab key, as in #344 and #386;
  - afterwards every lab object is deleted and answers 404, and the lab keys are shredded.

  Once a real stable release exists, these legs run on the real stable channel instead, with no lab
  builds. Live feeds, the stable channel and the real stable key are never written by the pass.

**Where each item runs:**

| Item | Fedora 44 GNOME VM | d69 Debian 13 Plasma | k72 Kubuntu 26.04 Plasma | m74 Mint 22.3 Cinnamon | Ubuntu 26.04 GNOME VM | Aurora VM |
| --- | --- | --- | --- | --- | --- | --- |
| U2–U5 package updates | RPM, dnf | DEB `debian13`, apt | DEB `ubuntu26.04`, apt | DEB `ubuntu24.04`, apt | DEB `ubuntu26.04`, apt | n/a (no DEB or RPM) |
| U3 GUI updater | GNOME Software | GNOME Software (the installed updater; Discover isn't installed) | Discover | Update Manager | whatever **Open software updates** finds, or its message | n/a |
| U6 DEB/RPM channel | live + lab | live + lab | live + lab | live + lab | live | n/a |
| U7, U8, U11 AppImage updates | yes | yes | yes | yes | yes | yes |
| U9 Gear Lever, AppImageLauncher | | | | | both | Gear Lever |
| U10 AppImage channel | lab | | | lab | | |
| U12 refusals | all | restart pending, folder not writable | restart pending, folder not writable | all | | |
| U13 discovery | GNOME Software | GNOME Software | Discover | Software Manager | | |
| U14 notifications | nightly, stable | nightly | nightly | nightly, stable | nightly | nightly |
| U15 idle RSS | yes | yes | yes | yes | yes | yes |

Physical desktops need a coordinator lock (`tools/lab/desktop_lock.py`: check the acquire, `extend`
before expiry, release with `--verified-clean`). VMs are overlays of the goldens, retired afterwards.
Installs are scoped to `putgd`: `apt install --only-upgrade putgd`, `dnf upgrade putgd`, never a bare
upgrade. A GUI updater installs only put.gd: other updates are unticked, or the reason it can't be
scoped is written down. Before any full-desktop frame, close Patrick's Firefox, ChatGPT and Codex
windows, or leave that desktop until he has. No link may reach his browser:
- The drivers refuse every click unless the session's `http` and `https` default is #326's stand-in
  recorder, or a temporary Firefox profile from #397's item F helpers (the guard #415 added).
- Turn the recorder on before the first click.
- Switch to the temporary Firefox profile only for the link steps (U5, U14).

Each resident runs with private `XDG_CONFIG_HOME`,
`XDG_STATE_HOME`, `XDG_CACHE_HOME` and runtime directory unless the item tests the default profile
(U5, U11).

- **U1. Live infrastructure agrees.** Check this when N+1 is published, before the desktops start, and
  again at the end:
  - `app.put.gd` and `pkg.put.gd` `update/v1/nightly.json` name N+1, and the `.minisig` verifies with the
    nightly key, with the trusted comment naming N+1. `stable.json` verifies too and names the real stable
    release, or `release: null`.
  - `/dl/nightly/<target>` resolves to N+1's asset for `appimage`, `appimage.zsync`, `ubuntu24.04`,
    `ubuntu26.04`, `debian13`, `fedora44` and `fedora45`.
  - The `pkg.put.gd/releases/<tag>/` mirror holds the AppImage, its `.zsync`, `SHA256SUMS` and
    `SHA256SUMS.minisig`, with the same SHA-256 as the GitHub release. The `.zsync` names the mirror's
    image and its SHA-1.
  - Each apt suite's `InRelease` verifies with the nightly key, and its `Packages` lists N+1 with the
    release's SHA-256. dnf's `repomd.xml` signature verifies, and `primary` lists N+1 with that SHA-256.
  - The DEP-11 and dnf AppStream catalogs name N+1.
  - Every mismatch is a finding.
- **U2. apt and dnf.** On a desktop without put.gd, install N from its release file (`apt install ./…deb`,
  `dnf install ./…rpm`), the documented way a user starts. Check the repository file it adds.
  - Then upgrade it to N+1 with `sudo apt update && sudo apt install --only-upgrade putgd`, or
    `sudo dnf upgrade --refresh putgd`.
  - apt and dnf verify the signature. N+1 installs with no conffile prompt, and the repository file is
    unchanged.
- **U3. The desktop's GUI updater.** With N installed again, the updater lists put.gd N → N+1 (picture),
  then installs it with only put.gd selected. A polkit prompt is Patrick's to answer: ask for him through
  the coordinator, never type it. Where the updater can't install one package alone, write down why and
  apply N+1 through PackageKit (`pkcon update putgd`), the updater's own back end.
- **U4. Settings on a repository install.** On N, before the upgrade:
  - Settings → Updates shows Channel *Nightly*, read-only, set by the repository file. **Check now**
    finds N+1 "from put.gd's nightly repository".
  - **Open software updates** opens the U3 updater, shown by a real click. Where none is installed, the
    message gives the command.
  - There's no **Download and install** and no notification ("doesn't nag"). After the upgrade and a
    restart of put.gd, Settings says *Up to date*.
- **U5. An upgrade keeps settings and history.** Use put.gd's default profile, with the resident running
  through the upgrade, as a user has it:
  - Beforehand, change settings (theme, clipboard, a destination) and make history: two captures, one
    uploaded public-read to the live S3 test prefix (`put.gd/acceptance/`, key set 2).
  - After the upgrade, put.gd restarts, or it's started again. `config.json` is byte-identical, or differs
    only by a documented migration. The history entries, previews and links are all there.
  - A real click on the uploaded entry's link opens it in the desktop's real default browser, as in
    profile item F above.
  - The object is then removed with **Delete from destination**, and the prefix is listed empty.
- **U6. DEB/RPM channel switch** ([package-repositories.md](../release/package-repositories.md#switching-channels)).
  Use the commands Settings → **Other channel** copies, run as given (`apt-get -y` only in place of the
  prompt):
  - **Live:** move N+1 to stable. While stable has no release, the stable suite is empty: the last
    command installs nothing, the nightly stays and Settings says so. Move back to nightly: no conffile
    prompt, and the file equals `putgd-nightly.*`. Then N → N+1 updates through the nightly suite
    as in U2.
  - **Populated stable (lab):**
    - L1 → stable S1 (older; downgrade). S2 is published, the GUI updater shows it, and `--only-upgrade`
      takes S1 → S2.
    - The channel is kept. Back to nightly L1, then a newer lab nightly (or the downgrade when L1 is
      older), with no prompt.
- **U7. AppImage in-app update N → N+1**, through Settings → **Download and install** with a real click
  on at least one desktop, and `update.install` elsewhere. Each leg starts from N: when both run on one
  desktop, run the fallback leg from a fresh copy of N, started with a fresh private state directory;
  otherwise the first leg's update stops it before it reaches the Range request.
  - **zsync:** put.gd's own client, with no `appimageupdatetool` installed. The mirror's `.zsync` is
    used, `install.result.zsync.used` is true and `downloadedBytes` is a small part of the image.
  - **The fallback, forced once per desktop:** `PUTGD_UPDATE_MIRROR_URL` at a loopback stand-in that
    serves N+1's authentic `SHA256SUMS.minisig`, the matching `.zsync` and the full AppImage, and
    answers the image's Range GET with HTTP 200 and the whole file. The verified full download is
    then taken and `zsync.fallbackReason` is `range_refused`. Without the real signature and
    `.zsync` the install stops earlier or falls back for another reason.
  - The new image is on the same path, with its mode kept. **Restart put.gd** runs N+1, and the hidden
    backup is gone after that first start.
  - **One runtime, one mount after restart (#1165):** record the old runtime PID, its
    `/tmp/.mount_put.gd*` mount and the resident's inherited mount descriptor before restarting.
    After N+1 starts, exactly one AppImage runtime and one FUSE mount remain for this isolated
    installation. The old runtime has exited and its mount is absent from `/proc/self/mountinfo`.
    If the old mount is still listed, capture `fuser -vm` on that mount as failure evidence.
    Save before/after process, mount and fd listings with both images' hashes and build identities.
- **U8. appimageupdatetool** (continuous build, digest recorded) on N: `--check-for-update` says yes, and
  the update writes N+1 beside N, which matches `SHA256SUMS`. On Fedora this needs
  `SSL_CERT_FILE=/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem` ([#297](https://github.com/putgd/put.gd-desktop/issues/297)).
  Run put.gd from N's path afterwards: login (U11) picks N+1.
- **U9. Gear Lever and AppImageLauncher** (as in [#412](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-22-appimage-integrators-412/README.md)):
  - Each integrates N. Then put.gd's in-app update N → N+1 runs from the integrator's menu entry.
  - The entry and the record still start N+1, with no second entry and no adopted backup.
  - Each tool's own check then reports no update. Gear Lever's own **Update** on a second copy of N goes
    to N+1 too.
- **U10. AppImage channel switch.** Before the first stable, on the lab builds:
  - L1 watching Stable while lab `stable.json` has `release: null` says "no stable release yet", with
    no button. The same check against the live `app.put.gd` stable feed does too.
  - L1 → S1 (older: refused without `allowOlder`, then confirmed). S1 → S2 is an ordinary update.
  - S2 → nightly with **Switch to nightly**. A tampered stable release is refused.
- **U11. Start at login after an update.** Turn on **Launch at login** on N. Update in-app without a
  restart (and, on a second run, with appimageupdatetool). Then a real logout and login. Login starts
  N+1 from the same folder.
  - Physical desktops: with the coordinator's OK, after checking that no other session holds work on
    the host. VMs: through their autologin.
- **U12. Refusals.** Each reason is shown in Settings and in `update.status`, and the image is unchanged:
  - the AppImage's folder isn't writable;
  - the file belongs to another user;
  - no room for a second copy (a small tmpfs);
  - an upload is running (`update_install_busy`);
  - an installed update still waits for its restart;
  - a DEB or RPM build (`not_appimage`);
  - a tampered image, an unsigned `SHA256SUMS` and a rewritten `SHA256SUMS` (loopback copy of N+1).
- **U13. Discovery** ([#314](https://github.com/putgd/put.gd-desktop/issues/314)). With put.gd not
  installed, add only the live nightly repository file and its key. These are the bytes the DEB or RPM
  would install, taken from N+1's package without installing it.
  - The software centre's search finds put.gd, with name, icon and summary (Mint: "Putgd", from apt;
    [#430](https://github.com/putgd/put.gd-desktop/issues/430)).
  - Installing it from there installs N+1. A later remove leaves the system as before.
- **U14. Notifications, each checked against its feed at that moment** (a `dbus-monitor` log of
  `org.freedesktop.Notifications` beside the picture):
  - **Nightly never:** an AppImage and a repository DEB/RPM on N, against the live feed naming N+1,
    through **Check now** and a scheduled check (5–15 min after start). There is no notification,
    and the tray entry follows [updates.md](../design/updates.md#who-is-told).
  - **Stable once per version** (lab until the first stable): S1 against a stable feed naming S2 gives
    exactly one notification. A restart and **Check now** don't repeat it, and S3 gives one more.
  - A real click on the notification opens the release notes in the real default browser.
  - A stable DEB from the repository never notifies.
- **U15. Idle RSS.** The resident on N+1 after each desktop's updates, quiet host, `--background`, 30 s
  settle, then RSS every second for 180 s. The median, Pss and the mapped TLS/network libraries are
  recorded, compared with N on the same desktop. Both stay under the 40 MiB budget.
- **U16. Cleanup.** Remove put.gd, the repository files and keys the pass added, the AppImages, profiles,
  autostart entries, lab objects (404 confirmed), lab keys, VM overlays, tunnels and wall tiles.
  - Restore each desktop's default browser byte for byte.
  - Release the locks with `--verified-clean`.

**Evidence:**
- **Pictures:** one annotated full-desktop picture per desktop per route, whose footer names the build
  (version and commit). Each is captured from that build during this pass (rule 16 in the coordination
  notes), and every frame is checked for privacy before it is kept.
- **A results table:** desktops × U1–U16, with versions, methods, timings and RSS. Every cell names its build
  (version and commit), host and run name, so later passes can cite a result instead of repeating it.
- **The run logs** (`results/`) and the drivers (`lab/`).
- **A docs-only pull request** into `nightly`, with each failure linked to its issue.

## Native package full-acceptance profile

One pass of one exact published nightly's DEBs and RPM on every desktop below,
with every item evidenced on every desktop where it applies. It covers the
AppImage profile's A–K, adapted for an installed package, and the package
lifecycle of [#375](https://github.com/putgd/put.gd-desktop/issues/375)
(DEB), [#377](https://github.com/putgd/put.gd-desktop/issues/377) (RPM)
and [#382](https://github.com/putgd/put.gd-desktop/issues/382) (the
login-startup entry after uninstall). The AppImage has its own profile above.

The same rules as the AppImage profile apply:
- every item is evidenced on every desktop where it applies;
- a failed item is a finding with its own labelled issue, and the pass reports it as a fail;
- an item that can't run needs a written reason, and Patrick decides whether the pass counts as complete.

Nothing is skipped silently. The passes are in the evidence folders named
`*-native-full-acceptance`. The first was
[2026-10-23, nightly 1058](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-23-native-full-acceptance/README.md), and its drivers are in
[`2026-10-23-native-full-acceptance/lab/`](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-23-native-full-acceptance/lab/README.md).

| Desktop | Package | Placement |
| --- | --- | --- |
| Linux Mint 22.3 Cinnamon X11 | `ubuntu24.04` DEB | physical `.74` (m74) |
| Kubuntu 26.04 Plasma 6.6 Wayland | `ubuntu26.04` DEB | physical `.72` (k72); its Plasma X11 session for the recording row's X11 half (item E) |
| Ubuntu 26.04 GNOME 50 Wayland | `ubuntu26.04` DEB, with the package's `putgd@put.gd` extension | VM: an overlay of `gnome-provisioned-20261016` on f44 or d69. The golden carries an old put.gd DEB (`0.1.1~dev.63`) and a system extension: purge both first and record it. |
| Debian 13 Plasma 6.3 Wayland | `debian13` DEB | physical `.69` (d69) |
| Fedora 44 GNOME 50 Wayland | `fedora44` RPM, with the package's `putgd@put.gd` extension | Fedora 44 GNOME 50 Wayland VM on f44 |

**Inputs:**
- **The accepted nightly:** the exact `vYY.MDD.N-nightly` release the coordinator names (calendar versions, [#373](https://github.com/putgd/put.gd-desktop/issues/373)). Every asset is checked against the release's `SHA256SUMS`, and the `pkg.put.gd/releases/<tag>/SHA256SUMS` mirror copy against its `.minisig` and the nightly minisign key. The apt suites and the dnf repository carry only the newest nightly, so the items that install through pkg.put.gd (L and M2) run while the accepted nightly is still the newest. If a newer nightly is published mid-pass, those items stop, and the coordinator either names the newer nightly or approves rerunning them.
- **The schema-5 build:** `v0.1.1-dev.133.20261013004314+gb0ed0461c600` (`b0ed0461`), the last published build with history `user_version=5`. Every later build writes 7. It has `ubuntu24.04` and `ubuntu26.04` DEBs, a `fedora44` RPM and an AppImage, but no `debian13` DEB. It also predates [#56](https://github.com/putgd/put.gd-desktop/issues/56): its config and data live in `~/.config/putgd/putgd/` and `~/.local/share/putgd/putgd/`, which the first newer start moves to `~/.config/putgd/` and `~/.local/share/putgd/`. So this upgrade runs both migrations.
- **The old-scheme nightly:** `v0.1.1-nightly.947`, the last nightly before calendar versions. It adds the same pkg.put.gd nightly repository as the CalVer packages.
- **Payloads:** synthetic only. Uploads go to the loopback S3 fixture (`tests/fixtures/s3_server.py`), except item F's single object, which goes to the live S3 test prefix `put.gd/acceptance/` with builder key set 2. The key set is read on the builder into the driver's stdin and passed to put.gd over its session socket. It's never in a command line, file, log, picture or message.

**Rules on the desktops:**
- Physical desktops need a coordinator lock (`tools/lab/desktop_lock.py`): check the acquire, `extend` before expiry, release with `--verified-clean`. Every logout follows the coordinator's notice rule. VMs are overlays of the goldens, retired afterwards.
- Installs are scoped to put.gd: `apt install ./putgd-….deb`, `apt install --only-upgrade putgd`, `dnf install`/`dnf upgrade putgd`, never a bare upgrade. Check each transaction before confirming it, so nothing else comes with it. Item E's OpenH264 checks in the Fedora 44 VM change `openh264`/`noopenh264` too, and only with the coordinator's OK; they're restored afterwards.
- A software-centre step that asks for Patrick's polkit password is batched and asked for through the coordinator. Nobody types or handles it for him.
- **Privacy:**
  - Before any full-desktop frame, close Patrick's Firefox, ChatGPT and Codex windows by exact PID (builder authority), and check every frame before keeping it.
  - No link may reach his browser profile. The drivers refuse every click unless the `http` and `https` default is #326's stand-in recorder (`i326.py handler-on`), or a temporary Firefox (`ffdefault.py on` where the default isn't a browser, as on d69 and k72 with the ChatGPT app; `ffprofile.py on` where it's Firefox). Turn the recorder on before the first click. Switch to the temporary Firefox only for item F, and restore `mimeapps.list`, `kde-mimeapps.list` and `profiles.ini`/`installs.ini` byte for byte afterwards.
- **Profiles:**
  - Items A–H, J and K use a private profile: `XDG_CONFIG_HOME`, `XDG_STATE_HOME`, `XDG_CACHE_HOME` and a runtime directory of the run's own.
  - Items L, M, I, P and Q use put.gd's default profile, as a user has it. The drivers refuse to start when `~/.config/putgd`, `~/.local/state/putgd`, `~/.cache/putgd` or `~/.local/share/putgd` already exists; someone else's folders go to the coordinator. Cleanup removes only the folders the run created.

**Overlap with the [Linux update profile](#linux-update-profile-u1u16):** the
update pass covers N → N+1 through apt and dnf (U2), the GUI updaters (U3), the
repository channel switch (U6), software-centre discovery (U13), notifications
(U14) and idle RSS (U15). This profile doesn't repeat them. An item here cites
an update-pass cell only when that cell's build is this pass's accepted nightly,
on the same desktop and with the same check, and names its build, host and run.
Anything visible is pictured again from the accepted build here (rule 16 in the
coordination notes). Items L, M1, M2, I and P–Q aren't in the update profile.

### Accepted-build items (A–K)

On the accepted nightly, installed by item L.

- **A. Identity:**
  - The installed version is the release's, as the package manager has it: `dpkg-query -W putgd` gives `YY.MDD.N~nightly`, and `rpm -q putgd` gives `putgd-YY.MDD.N~nightly-…fc44`. `YY.MDD` is the UTC date of the tag's commit, and `N` is the tag's run number.
  - `putgd --version-json` reports the tag and commit that `release-builds.json` names.
  - The package file in the apt or dnf cache has the `SHA256SUMS` digest, and `dpkg --verify putgd` or `rpm -V putgd` is clean.
  - The package installs these entries:
    - `putgd.desktop`, which shows in the menu, and `putgd-record.desktop`;
    - the hicolor icon and the AppStream metainfo (`appstreamcli validate` passes);
    - the repository file and key ([package-repositories.md](../release/package-repositories.md#what-the-packages-add));
    - on GNOME, the system extension `putgd@put.gd`.
  - Record the OS, desktop and compositor versions, the type of the real login session (`loginctl`, not XWayland), and the Qt platform plugin each put.gd process loads.
- **B. Start:**
  - put.gd starts from the desktop's application menu with a real click: Cinnamon's menu, Kickoff, or the GNOME overview search. The resident, `putgd-ui` and `session.sock` are up, and `putgd-ui` uses the native platform on Wayland.
  - The tray icon is present, and its menu opens with a real click.
  - The put.gd icon shows in the menu, the title bar (where the decoration draws app icons) and the task switcher.
- **C. Idle memory:** after a 180 s idle window on a quiet host, the resident's RSS and PSS are under the 40 MiB budget.
  - The nightly desktop check's **Idle memory** cell enforces this on every row; see the AppImage profile's C for how it reads and what it records.
  - Record what the resident maps: GTK, the KDE platform theme, `libssl` and `libQt6Network`, against the AppImage's C (none).
    `libcrypto` is expected on Fedora only: Fedora's distro `libQt6Core` links it directly, so every program
    on that Qt maps it ([#1171](https://github.com/putgd/put.gd-desktop/issues/1171)); it is not a
    finding there. The Debian and Ubuntu Qt do not link it, so a mapping on those packages is recorded.
  - Record the host load beside the numbers.
- **D. Capture:**
  - Region, window and desktop captures each produce a PNG with a history entry, through the desktop's native path:
    - X11 on Cinnamon;
    - KWin's ScreenShot2 on Plasma, authorized by the installed entry;
    - the packaged extension on GNOME.
  - **Edit & upload:** a blur and a solid redaction, checked in the uploaded pixels, then Upload.
  - **Save a copy…** opens the desktop's portal FileChooser ([file-dialogs.md](../design/file-dialogs.md)). The themed fallback is used only where no portal FileChooser exists. The saved file exists.
  - The link is copied according to the clipboard setting.
- **E. Recording:** the [recording row](#screen-recording-rows) for this package, with the distro's GStreamer and FFmpeg.
  - A moving pattern, recorded through the production path: prepare, start, pause, resume, stop.
  - In the Review window ([layout and rules](../design/recording/overlay-and-review.md#review-window)): a trim, a cut over identifiable content, a redaction over a time selection, and undo and redo of each. Fold the window below 1180×720 and use the **Edits** overlay.
  - Export MP4, WebM, GIF and WebP and save one copy through the chooser; check each export by the **Review exports** list under [Screen recording rows](#screen-recording-rows): frames at the join, covered frames, audio and expected duration.
  - Each clip's motion score is compared with a static control recorded on the same desktop (the only use of `--motion`).
  - Record the capture source (`ximagesrc`, `kde-screencast`, `mutter-screencast` or the portal) and the live encoder.
  - On Plasma Wayland, `kde-screencast` comes from the installed `putgd-record.desktop`.
  - On k72, a second recording in the Plasma X11 session covers the row's `ximagesrc` and VA-API half. That's two extra logouts, each needing the coordinator's OK.
  - In the Fedora 44 VM, run `sudo dnf install openh264 gstreamer1-plugin-openh264` explicitly (the one-line installer does this with the Cisco repo enabled). The earlier item L transaction does not establish that Recommends replace an installed `noopenh264` conflict; issue #1091 confirms they do not. With the placeholder loaded, the actionable `h264_encoder_unusable` message shows, and recording works again once `openh264` is restored. Where `dnf swap` would remove other packages too (for example, `mozilla-openh264`), the extracted placeholder library is loaded into the resident only (`LD_LIBRARY_PATH`), without changing any other guest package.
- **F. Notification link:** the link-ready notification for one synthetic PNG uploaded public-read to `put.gd/acceptance/nfa/<desktop>/` (key set 2, in memory only), so that `https://put.gd/<key>` serves it.
  - A real click on the notification opens the link in the desktop's real default browser, which loads the image. The browser runs a temporary profile, never one of Patrick's. On d69 and k72 the default `https` handler is the ChatGPT app, so a temporary Firefox handler (`ffdefault.py`) is used there, and the files are restored byte for byte.
  - The frame shows the address bar and the image. An unauthenticated GET returns the uploaded bytes.
  - Afterwards the object is removed with **Delete from destination**, and the prefix is listed empty with key set 2.
- **G. History:**
  - Entries show with previews, including a video poster, and **Copy image** puts the same pixels on the clipboard.
  - **Delete from destination…** removes an uploaded object from the fixture, and the row shows "Deleted from destination". The local file is kept by design.
- **H. Settings:**
  - A theme switch (System, Dark, Light) repaints the open window live.
  - **Updates** shows **Channel** *Nightly*, read-only, "set by the repository file", with no **Download and install** ([#428](https://github.com/putgd/put.gd-desktop/pull/428)).
  - The **Other channel** commands, copied with a real click, match [package-repositories.md](../release/package-repositories.md#switching-channels) for this distro. They're compared as clipboard text, and not run; U6 runs them.
  - **Check now** gives a status from the live feed, and there's no notification.
  - **Open software updates**, with a real click, opens this desktop's updater: Update Manager on m74, Discover on k72, GNOME Software in the Fedora 44 VM and on d69, and in the Ubuntu VM whatever it finds, or its message with the command.
- **I. Start at login:** turn on **Launch at login** on the default profile.
  - Record the managed entry at `$XDG_CONFIG_HOME/autostart/putgd.desktop` and the startup script at `$XDG_DATA_HOME/putgd/login/start.sh`. With default paths these live under `~/.config` and `~/.local/share`. Check that the entry runs the script through `/bin/sh` with `--background`, both files carry `X-putgd-Managed=true`, and their startup IDs match.
  - After a real logout and login, the resident runs from `/usr/bin/putgd`.
  - Physical desktops: with the coordinator's OK, after checking that no other session holds work on the host. VMs: through their autologin.
- **J. Package manager view:**
  - `apt update` verifies the live `InRelease`, and `apt-cache policy putgd` shows the installed version as pkg.put.gd nightly's candidate. On Fedora, `dnf check-update putgd` verifies `repomd.xml` and lists nothing newer.
  - Settings says *Up to date*.
  - N → N+1 through the package manager is U2's, cited as above.
- **K. Clean exit:** quit from the tray, and no put.gd process keeps running: the resident, `putgd-ui`, `putgd-record`, the S3 worker or any other helper. The run's private profile is removed.

### Lifecycle items (L–R)

These run in this order on each desktop, around A–K: L, then A–K, then M1, M2, O, I, P and Q. R is apart from them: Fedora GNOME only, in a VM of its own.

- **L. Fresh install from live pkg.put.gd:**
  - The system starts clean: no `putgd` package, no repository file or key, and no default profile. Record each.
  - Add the live nightly repository file and key. These are the bytes the accepted package installs, taken from it with `dpkg-deb -x` or `rpm2cpio` without installing it.
  - Install with `sudo apt update && sudo apt install putgd`, or `sudo dnf install putgd`. apt or dnf verifies the live signature, and the package comes from pkg.put.gd's pool with the release's digest. There's no conffile prompt. Record the full transaction, including the Recommends on Fedora.
  - First run on the default profile, started from the menu:
    - the first-run setup appears, and a destination is added (the loopback fixture);
    - a region capture uploads and its link is copied.
  - The README's file route (`apt install ./putgd-….deb`) is item M's, for the older builds.
- **M1. Upgrade from the schema-5 build:**
  - Install dev.133 from its release file, on the default profile, and seed it through its own CLI (`action.invoke`, `setup.storeCredentials`, `delete.prepare`/`confirm`, `history.clear`):
    - a customized `config.json` (theme, clipboard mode, a fixture destination);
    - a keychain credential reference;
    - uploaded, failed (retained operation) and deleted-from-destination entries, and cleared entries;
    - local outputs.
  - Grow the history to 10,000 entries by copying those real rows with fresh ids; nothing else changes. dev.133 reopens it, and `history.list` gives a total of 10,000.
  - Record, before and after:
    - the `config.json` digest;
    - `user_version`;
    - row counts per upload, local and remote status;
    - the deletion journals;
    - the local output digests.
  - Upgrade to the accepted package with `apt install ./putgd-….deb` (dev.133 predates the repository) or `dnf upgrade ./putgd-….rpm`. Start it:
    - #56's move: `config.json` and `history.sqlite` are now in `~/.config/putgd/` and `~/.local/share/putgd/`, the `putgd/putgd` folders are gone, and the storage report says `migrated`;
    - `PRAGMA user_version` is 7 and `integrity_check` says `ok`.
  - Every row and count is preserved, and the deletion outcomes are in `item_state`. `config.json` is byte-identical, or differs only by a documented migration. The credential reference still resolves: **Test connection** passes against the fixture.
  - History opens, searches, copies a link and an image, and deletes one entry from the destination. Record the start time with 10,000 entries.
  - **d69:** dev.133 has no `debian13` DEB, and its Ubuntu DEBs need FFmpeg sonames Debian 13 doesn't have. The seed is written by the dev.133 AppImage on the same default profile, which uses the same paths. Then the accepted `debian13` DEB is installed and does the migration.
  - **Mint, Kubuntu and Ubuntu:** if a dev.133 DEB no longer installs, the same AppImage seed is used, and the reason is written down.
- **M2. Upgrade from the old-scheme nightly through pkg.put.gd:**
  - Install `0.1.1-nightly.947` from its release file. It adds the nightly repository file; record its digest.
  - Populate the default profile: settings changes, a destination, two captures, one uploaded.
  - With the resident running, upgrade it as a user would: `sudo apt update && sudo apt install --only-upgrade putgd`, or `sudo dnf upgrade --refresh putgd`.
  - Check the version ordering (`dpkg --compare-versions 0.1.1~nightly.947 lt YY.MDD.N~nightly`, `rpmdev-vercmp`). The signature is verified, the accepted version installs with no conffile prompt, and the repository file is unchanged.
  - After put.gd restarts, `config.json` and the history are as before (both entries, previews, the link).
- **O. Companion:**
  - **GNOME** (Fedora 44 and Ubuntu VMs): after M1 the running shell still has dev.133's extension (`version` 1; 947 and 1058 ship 2, so M2 can't show it).
    - `capabilities` reports `helper.outdated: true` with both versions, screenshots keep working, and an interactive region recording is refused with `helper_outdated` and its message ([gnome.md](../desktops/gnome.md)). A re-login fixes it.
    - `gnome-extensions disable putgd@put.gd` gives the documented message, and `enable` restores capture.
    - After item P, the extension is gone at the next login. `enabled-extensions` is restored to its value before the pass.
  - **Plasma** (k72, d69):
    - The installed `putgd.desktop` and `putgd-record.desktop` authorize KWin's ScreenShot2 and screencast: capture and recording work with no prompt.
    - After item P they're gone, and `kbuildsycoca6` no longer lists them.
  - **Cinnamon** (m74): the package ships no applet. Record that it has none, and check the tray only.
- **P. Removal, then a real login:** with **Launch at login** on (from item I):
  - `sudo apt remove putgd`:
    - the package files are gone (compared with `dpkg -L` before);
    - the conffile `putgd.sources` stays (record it);
    - a resident that was running keeps running from its deleted executable until it quits or the session ends, as for any package (record it).
  - `sudo apt purge putgd`: the repository file and key are gone.
  - Fedora: `sudo dnf remove putgd`. `rpm-postun.sh` removes `putgd.repo`, and the `RPM-GPG-KEY-putgd*` files go with the package.
  - User data is preserved: the default profile's digests match the ones from before.
  - After a real logout and login, there's no put.gd process.
- **Q. Launch at login after uninstall.** Follow [Patrick’s decision on #382](https://github.com/putgd/put.gd-desktop/issues/382#issuecomment-6385319633) and the [startup contract](../design/configuration.md#launch-at-login-and-uninstall-linux). Exercise both account states separately with managed files created by the updated app.
  - **Active account.** Before P’s logout, check that the session removes both managed files after the package disappears. Allow for the watcher's settling delay of about two seconds. Check cleanup even when put.gd has already quit.
  - **Inactive account.** Enable startup, log out before removal, then log in again after removal. Check that the next login removes both managed files. An active session cannot prove this case.
  - For each case, compare settings and user data with their saved digests. The preference stays enabled. Record file observations and timing, the user journal, any failed user units, notifications and the desktop’s startup list after login. Check that the package scripts leave user homes alone.
  - After reinstalling, check that the first manual start recreates the managed files when the preference is still enabled. Remove only the test account’s entries during cleanup.
  - Record legacy entries separately. An account that never ran the updated app can still point straight to a missing executable. The #382 decision excluded those accounts from the first-release gate.
- **R. No tray icon.** On Fedora GNOME as it is installed, without the AppIndicator extension, nothing shows put.gd's icon ([GNOME](../desktops/gnome.md)). Use a disposable VM; `start.no-tray` in `tools/lab/map_suite` does this by itself.
  - Close put.gd's window. put.gd keeps running, and the hotkey for a region still starts a capture. With **Keep a local copy** on, or a destination set, it is kept.
  - Open put.gd from the list of apps. Its window comes back. ☰ → **Quit put.gd** ends every process.
  - Turn on **Launch at login**, quit, log out and log in again. After about 10 seconds the window opens by itself, because there's no icon.
  - put.gd should also tell people that the icon is missing and how to get one. It doesn't yet: [#3921](https://github.com/putgd/put.gd-desktop/issues/3921). Add that to the check when it's repaired.

**Cleanup:**
- Remove put.gd, the repository files and keys the pass added, the private profiles and caches, the default-profile folders the run created, the keychain entry it stored (by its recorded name), the autostart entry, the temporary Firefox state and the recorder entry. Do this last, once nothing can open a link.
- Restore the `openh264` state in the Fedora 44 VM.
- Retire the VM overlays, tunnels and wall tiles.
- Release the locks with `--verified-clean`.

**Evidence:**
- **Pictures:** annotated full-desktop pictures per desktop. Each footer names the build (version and commit), and each is captured from that build during this pass (rule 16). They show:
  - the menu entry and tray menu;
  - Settings → Updates (read-only channel, copied commands);
  - the updater that **Open software updates** opened;
  - a capture in the editor and the native **Save a copy…** chooser;
  - the Review window;
  - the link-ready notification, and the browser showing the live image;
  - History after the 10,000-entry migration;
  - GNOME's `helper_outdated`;
  - the startup-applications listing after removal.
- **A results table:** desktops × A–R, with versions, digests, memory numbers, encoders and motion scores. Every cell names its build, host and run, and update-pass citations say so.
- **A timeline per desktop:** lock, installs, logins and release, in UTC.
- **The run logs** (`results/`) and the drivers (`lab/`).
- **A docs-only pull request** into `nightly`, with each failure linked to its issue. #375, #377 and #382 are updated with the results.

## Choose physical hardware or a VM for each gate

Since 2026-12-16, all Fedora 44 GNOME rows run in fresh disposable overlays of
the verified `fedora-gnome-wayland` golden on f44. Record the guest OS, GNOME 50
Wayland session, scale, acceleration, golden digest and run ID. There is no
physical Fedora 44 gate. Earlier results keep their original placement. Other
physical requirements still apply.

Prefer Patrick's [Fedora and Debian build servers](../lab/remote-builders.md), including
their own visible GNOME/Plasma desktops. Build and test directly there when the
host matches the required release/desktop/session. Provision a fresh VM on a
capable builder for missing distributions, versions or sessions. Discover/copy
[immutable golden inputs](../lab/remote-golden-images.md) and expose each remote guest
on the [workstation display wall](../lab/remote-vm-displays.md). If no
builder can run the profile, record the gate as blocked; don't use a VM on the workstation.

**A release gate that requires physical/native hardware must run on the
appropriate physical machine.** A VM result cannot close that gate. Mark the
required form factor before testing; record physical gates as blocked until the
appropriate machine is available. Do not downgrade hardware, display topology,
acceleration or compositor requirements to fit an available VM. VM functional
coverage and physical release evidence remain separately identifiable.

Check KVM, capacity and visible session access on the actual VM host before
launch. A server can still run direct desktop acceptance while its VM readiness
is blocked. Preserve the user's existing host projects/windows; use isolated
payloads, settings and test destinations.

## Ordering, evidence and status

Run a new release's Cinnamon, GNOME and KDE checks in parallel on the build machines,
each with its own functional and memory gates. Every declared desktop still needs
evidence on that exact build. A failure on any desktop blocks acceptance until it is
fixed or shown to predate the build, and a fix is retested on every desktop. A scoped user
waiver applies only to its named task/gate and does not certify the full matrix.

Use the same exact accepted source/build candidate across the declared matrix.
For every result retain distro/release, desktop/compositor version, X11/Wayland
session, Qt platform, physical machine or VM identity, acceleration, installed
and running build identities, scenario parameters, outcome and blocked gates.
Keep graphical interactions visible on the wall and save screenshots/recordings,
including failures, alongside independent artifact/paste witnesses as required.
SSH logs, offscreen tests, a live tile or historical acceptance cannot certify a
new row/candidate. Existing performance, geometry and fresh-agent release gates
remain in [verification](verification.md); preserve their historical evidence.
