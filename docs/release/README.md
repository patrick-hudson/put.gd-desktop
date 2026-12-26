# Versions, CI and releases

How a commit becomes a version, what CI runs and how packages ship.

## Guarantees

- Supported packages are DEB, RPM, pacman, AppImage and the Nix flake.
- Every feature, fix, documentation and tooling pull request targets `nightly`. `main` changes only through a promotion pull request from `nightly` or a hotfix pull request. Nobody pushes to either branch directly.
- Published tags are never moved or deleted. Never create, move or delete `v*` tags by hand.
- Versions come from the commit itself, never from the clock, and no file is bumped by hand.
- The `CI` summary is the only required check; a cancelled or skipped-by-failure job is not a pass.
- Each version gets exactly one tag, and every set of bytes that ships needs its own acceptance receipt. Publishing stable requires acceptance on the exact files and Patrick's explicit approval.
- Nightlies never replace GitHub's Latest stable release.

## Documents

- [Build](build.md): dependencies, the official SDK, presets, sanitizers and packaging.
- [Software versions](versioning.md): CalVer `YY.MDD.N` and build identity.
- [CI coverage and runtime](ci.md): workflows, job selection, caches and historical stress results.
- [Linux releases](release.md): branches, channels, assets and the acceptance boundary.
- [Release runbook](release-runbook.md): the agent procedure for releasing a version.
- [Package repositories](package-repositories.md): the signed apt and dnf repositories at pkg.put.gd, the signer and its keys.
- [Organization move cutover](org-move-cutover.md): historical record of transferring the repository to the putgd organization (#2554), and why `patrick-hudson/put.gd-desktop` must never be recreated.
- [ONNX and protobuf findings in the bundled OCR runtime](ort-security-2592.md) cover the AppImage and Ubuntu 24.04 DEB.
