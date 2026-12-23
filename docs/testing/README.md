# Testing and acceptance

What must be tested, how, and what has been recorded.

## Guarantees

- Required Linux coverage is Mint, Ubuntu, Kubuntu, Fedora, Debian and NixOS, with Cinnamon, GNOME, KDE and Hyprland and real X11 and Wayland sessions. The [acceptance matrix](acceptance-matrix.md) sets coverage; it does not establish that any row has passed.
- Offscreen tests prove widget and core behavior only. Never report a mock as desktop proof.
- Every declared desktop requires current-version evidence on the exact build before acceptance. A failure on any desktop blocks acceptance until it is fixed or shown to predate the build. Retest a fix on every desktop.
- Never substitute VM or XWayland evidence for a gate that requires physical or native hardware.
- Use synthetic payloads and an isolated test destination. Never put credentials in source, configuration, logs, diagnostics, history, command lines or review packets.
- Age alone does not justify deleting evidence. Evidence records live in [put.gd-evidence](https://github.com/putgd/put.gd-evidence); never add files under `docs/evidence`.

## Documents

- [Testing](testing.md): the repository's test suites and what each proves.
- [Implementation evidence](verification.md): observed acceptance and blocked gates.
- [Removed tests](removed-tests.md): what the November 2026 cuts removed, what no longer gets caught and how to bring a test back.
- [Acceptance matrix](acceptance-matrix.md): required coverage and execution placement.
- [Rounds of the map's checks](map-rounds.md): starting, pausing, reading and publishing a round of the checks behind map.put.gd.
- [Evidence retention](evidence-retention.md): what to keep, where records go and how to publish them.
- [Nightly raw evidence](nightly-raw.md) explains which files qualify and how to restore them.
- [Action fuzzing](action-fuzzing.md): seeded random session-method sequences and crash-recovery runs against a sanitizer resident.
- [ThreadSanitizer dependency build](thread-sanitizer.md): the instrumented Qt used for thread checks.
- [Hunting data races](race-hunting.md): ThreadSanitizer and `rr record --chaos` runs of the suites and the action fuzzer, what they found and their traps.
- [Surface driver prerequisites](surface-driver-prerequisites.md): target tools and cleanup for the surface driver.
- [Fuzzing](fuzzing.md): libFuzzer targets for the code that decodes what another process sends, and the corpus replay in `clang-asan`.
- [Live S3 acceptance](live-s3.md): acceptance against an isolated synthetic S3 destination.
- [Imgur checks](imgur-canary.md): the Live Imgur Tier 1 cell and the daily Imgur canary on d69, and what each failure reason means.
- [S3 differential test](s3-differential.md): one seeded sequence against several S3-compatible servers, and the Minisign verifier against the reference tool.
- [Hotkey dispatch](shortcut-dispatch.md): testing that a hotkey's capture is accepted, not only registered.
- [Tray progress](tray-progress.md): the replay path for tray progress on the disposable desktop lab.
- [X11 hotkey refresh](x11-shortcut-refresh.md): the X11 keyboard-mapping regression and its checks.
