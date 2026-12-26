# Linux releases

Release builds use C++20, Qt 6, the pinned official AWS SDK, CMake presets, Ninja
and native packaging tools. The application is MIT licensed. The first public
track is a prerelease. Supported packages are DEB, RPM, pacman, AppImage and the Nix flake.

## Branches and channels

`nightly` is the default branch and the integration trunk. Every feature, fix,
documentation and tooling pull request targets `nightly`. `main` is the release
branch. It changes only through a promotion pull request from `nightly`, or a
hotfix pull request. Rulesets on both branches require a pull request and the
`CI` check, and block force-pushes and deletion. Nobody pushes to either branch
directly, and published tags are never moved or deleted.

| Channel | Tag | Cut by | Publication |
| --- | --- | --- | --- |
| Nightly | `vYY.MDD.N-nightly` | daily schedule on changed `nightly` | automated, build-tested prerelease |
| Stable | `vYY.MDD.N` | every push to `main` | draft pending acceptance on the exact files and Patrick's approval |

Versions are calendar versions (#373, [versioning.md](versioning.md)):

- `YY.MDD` is the tagged commit's UTC committer date, as month times 100 plus
  day, with no leading zeros.
- `N` is the commit's full-history count.

For example, `v26.1022.942-nightly` is titled "put.gd 26.1022.942 nightly". The
tag, full commit, tree and count must match the clean source. Because the
version comes from the commit, no file is bumped before or after a release.

There is no release-candidate channel. The stable draft is what exact-asset
acceptance runs on. A failed acceptance is fixed on `nightly` and promoted again,
which makes a new commit on `main` and so a new version.

Earlier tags keep their names and stay readable: `v0.1.1-nightly.N`, the
unpublished `v0.1.1-rc.1` draft, and before 2026-10-18
`vBASE-dev.COUNT.UTC+gSHORT`. Every calendar version sorts after them.
Nightlies never replace GitHub's Latest stable release. New releases publish
seven installers and twelve support files. Source downloads are linked
separately; debug files stay in CI artifacts. Older releases retain their original
asset layouts and remain verifiable.

### Nix flake and Cachix

The [NixOS install guide](../user/user-guide.md#install-on-nixos) covers
`x86_64-linux`. The flake lives in the source tree. It adds no installer to
the GitHub release or to `SHA256SUMS`.

| Channel | Flake reference | Update |
| --- | --- | --- |
| Stable branch | `github:putgd/put.gd-desktop/main#putgd` | Upgrade the profile entry or run `nix flake update putgd` and rebuild. A promotion advances `main` before draft acceptance and publication. |
| Published Stable | `github:putgd/put.gd-desktop/vYY.MDD.N#putgd` | Pin the latest published stable tag. Replace it after the next stable release. |
| Nightly | `github:putgd/put.gd-desktop/vYY.MDD.N-nightly#putgd` | Pin the published nightly tag. The `nightly` branch includes unpublished changes. |

For either pinned channel, copy the new tag from Releases. In a profile,
remove the old entry and add the new tagged reference. In a system flake,
replace the tag in `inputs.putgd.url`, run `nix flake update putgd` and
rebuild. Updating the lock alone keeps the old tag. Until a channel includes
`flake.nix`, use a published tag that does or the AppImage.

The Nix build records the Git revision. About shows **Nix build ·** and
the short hash. The version string `0.0.0-dev+Nix.<short hash>` identifies
the source without claiming a release number. The app skips update checks.

`flake.lock` pins nixpkgs for Qt 6, KDE libraries, PipeWire, GStreamer,
FFmpeg, Tesseract, ZXing and ONNX Runtime. The AWS SDK and CRT use the
revisions in `cmake/dependency-lock.json`. The Proton build uses
`tools/proton/runtime-lock.json` for the SDK and Bun and checks the helper
against `SOURCES.json`. See [the Nix derivations](../../packaging/nix/).

After publication, the nightly and stable workflows check out the release
tag and verify the release, channel and commit. They compare the local
output path with the path Nix evaluates for the public tag before pushing
to the public [putgd cache](https://putgd.cachix.org). Only the publishing jobs
in this repository use the cache write token. Pull requests and forks
cannot publish. A user can build from source on a cache miss. The
[NixOS cache check](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md#nixos-on-wayland)
requires a signed cache hit.

### Nightly

`.github/workflows/nightly.yml` runs at 10:23 UTC on `nightly` and on demand
(`gh workflow run nightly.yml --ref nightly`). GitHub can delay scheduled work;
this is not a delivery-time guarantee. Its `plan` job derives the nightly tag for
`nightly` HEAD. When that exact source is already a complete, verified public
nightly, the run stops there: nothing is built or published. Otherwise it
creates the immutable tag. Push CI on `nightly` has normally already tested and
packaged that commit under the nightly's name; the run then verifies those
packages against the tag and publishes them as a prerelease. When no such push-CI
run is usable, it reuses passing source CI for that exact commit when available
(otherwise runs the full suite), builds and checks all tagged packages, and
publishes the collected installers. [CI coverage](ci.md#nightly-package-reuse)
describes the exact evidence required for reuse. A tag, draft
or failed run alone is not a published nightly, so unchanged source whose last
attempt failed is retried.

After publishing, the run notifies the download site
(`putgd/put.gd-site`), which refreshes its links within about a minute
instead of at its next six-hourly deploy. The step needs the `SITE_DISPATCH_TOKEN`
secret and only warns when the notification fails; see
[Notifying put.gd-site](ci.md#notifying-putgd-site).

`plan` refuses a tag that wouldn't sort after the newest existing nightly. Only
a rewritten committer date on `nightly` HEAD could cause that; check the commit
and its date.

Nightly notes state automated coverage: Linux test suites, package audits and
the extracted-source production build. put.gd ships only Linux DEB, RPM, pacman and
AppImage packages; native Windows support was dropped on 2026-10-31. Nightlies
are development releases, not new graphical, memory or live-S3 certification.

### Changes in the release notes

Every release's notes start with a "Changes since <previous tag>" section,
written by `tools/releases/changelog.py` when `publish.py` stages the release.
It lists the pull requests whose merge commits are in `<previous>..<tag>`:

- **Nightly:** since the previous nightly tag reachable from this one.
- **Stable:** since the previous stable release, so the notes list everything
  the version adds. Documentation, lab and test pull requests are
  folded into one "Also N documentation, lab and test changes" line.
- Only published releases count as the previous one. A stable tag whose
  acceptance failed, or a nightly whose publication failed, is skipped. The
  publisher reads the list with `gh`; with `--offline` every tag counts.
- The promotion (`release: promote nightly YY.MDD.N`, head `nightly`) and back-merge pull requests
  (head `main`) aren't listed themselves; the pull requests they carry are.
- With no earlier tag of that kind, the section is "Changes in <tag>" and lists
  the whole history.

Entries are grouped as Features, Fixes, Recording, Uploads, Packaging and
releases, Other changes, Documentation, Lab, and Tests and CI. A pull request's
labels decide its group (`bug`, `enhancement`, `documentation`, or a group name
such as `recording`); otherwise its title prefix does (`feat:`, `fix:`,
`feat(s3):`, `docs:`, `lab:`, `test:`, `ci:`, `Recording:`, `AppImage:`...).
Unrecognised prefixes go under Other changes. Each entry links its pull request
and the issues it closes. The labels and closing issues come from one GitHub
GraphQL query per 50 pull requests, which is why the `publish` and `draft` jobs
have `pull-requests: read` and `issues: read`. If that query fails, the issue
numbers a title ends with, such as `(#146 #148)`, stand in, and publication
continues. If the history itself can't be read, the section says so instead.

Preview a section from a local checkout with
`python3 tools/releases/changelog.py --tag vYY.MDD.N-nightly --repository putgd/put.gd-desktop`
(add `--offline` to skip the GitHub query). The fixture history in
`tests/releases/test_changelog.py` covers the ranges, grouping and folding.

![The changes section for the range v0.1.1-nightly.588 to the current nightly: grouped entries with PR and closing-issue links; on the right, the same range as historical release notes with documentation, lab and test changes folded into one line](https://raw.githubusercontent.com/putgd/put.gd-evidence/874703b35562c732268c6fe0bc9b42614ffda928/records/release-changelog-188/changes-section-annotated.png)

### CHANGELOG.md

`CHANGELOG.md` at the repository root is the curated history of stable versions,
in [Keep a Changelog 1.1](https://keepachangelog.com/en/1.1.0/) style (#217).
`tools/releases/promote.py` writes the section from the same data as the release
notes: the pull requests merged since the previous published stable release, with
their labels and closing issues. Entries are grouped by change type instead of
area. `bug` and `enhancement` labels win; otherwise a `feat:` or `fix:` title
(any scope) gives Added or Fixed, and everything else is Changed. Documentation,
lab and test pull requests fold into one line.

A stable version is the date and count of `main`'s merge commit, so it exists
only after the promotion merges (#373). The section is therefore written in two
steps:

1. **Before the promotion.** `promote.py --open` pushes `changelog/promote-YY.MDD.N`.
   That is one commit on `origin/nightly` that adds the section as `## [Unreleased]`,
   built without touching the working tree, and named after the nightly version
   being promoted. It opens a `changelog: next stable release` pull request into
   `nightly`. Curate the entries there and merge it. The promotion pull request,
   opened next, shows the same section as its change list and carries the file
   once that pull request is in `nightly`. A rerun after that opens only the
   promotion, and never replaces an `[Unreleased]` section that is being curated.
2. **After the stable release is published.** `promote.py --finalize vYY.MDD.N --open`
   opens `changelog: vYY.MDD.N` into `nightly`. It renames the heading to
   `## [YY.MDD.N] - <publication date>` and links it to the compare view from the
   previous stable release, or to the release itself for the first one. If
   `nightly` has no `[Unreleased]` section, it writes the version's section
   instead. It refuses a tag that isn't a published calendar stable release.

The stable release's own source tree therefore carries its section under
"Unreleased". `CHANGELOG.md` is prose, so CI runs `contracts` alone for it.
`tests/releases/test_promote.py` covers the section, the file update, the pull
request order and `--finalize`.

![A rendered CHANGELOG.md excerpt from a promote.py dry run on nightly: the Keep a Changelog header, the 0.1.1 section, Added, Fixed and Changed entries with PR and issue links, and the folded documentation, lab and test line](https://raw.githubusercontent.com/putgd/put.gd-evidence/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-20-changelog-md-217/217-changelog-excerpt.png)

### Stable

Agents releasing a version follow [the release runbook](release-runbook.md),
which adds the version checks, acceptance recording and confirmation points.

1. Run `python3 tools/releases/promote.py` to preview, then `--open` to create
   the `changelog: next stable release` pull request into `nightly` (see
   [CHANGELOG.md](#changelogmd)) and the pull request from `nightly` into `main`
   titled `release: promote nightly YY.MDD.N`. Merge the changelog pull request
   first. Merge the promotion with a merge commit once `CI` passes, so every
   `nightly` commit keeps its SHA.
2. The push to `main` starts `.github/workflows/release.yml`. It tags the merge
   commit's version, `vYY.MDD.N`, or reuses that tag when rerun (a manual run
   does the same for `main` HEAD). It runs full CI and packaging on the tag and
   stages a verified stable draft. The run summary names the tag and the next
   steps.
3. Run exact-package acceptance on the draft's assets, as described under
   [Acceptance boundary](#acceptance-boundary). Obtain Patrick's explicit approval for those
   exact files before publishing with the passed receipt. A published stable
   release becomes GitHub's Latest release.

   ```sh
   git checkout vYY.MDD.N
   gh release download vYY.MDD.N -D build/publish
   python3 tools/releases/publish.py --tag vYY.MDD.N --directory build/publish --publish --acceptance /private/current-package-acceptance.json
   ```

   After the draft goes public, the command notifies `putgd/put.gd-site`
   with your `gh` login (a `release-published` dispatch with the tag and whether
   it is a prerelease), and the receipt's `siteNotified` records whether that
   worked. A "could not notify" warning doesn't undo the publication: the site
   catches up on its six-hour schedule, or run its deploy by hand with
   `gh workflow run deploy.yml -R putgd/put.gd-site`.

   If acceptance fails, leave the draft unpublished, fix it on `nightly` and
   promote again. The next push to `main` is a new commit with a new version;
   nothing is retagged. The failed tag stays as an unreleased tag, and the
   release notes and CHANGELOG skip it because it was never published.
4. Run `python3 tools/releases/promote.py --finalize vYY.MDD.N --open` to name the
   CHANGELOG.md section after the release, and merge that pull request into
   `nightly`. Nothing else changes for the next version: nightlies continue
   with the next commit's date and count.

A hotfix is a pull request into `main`. Its merge tags that commit's version and
stages its draft; follow steps 3 and 4. Then merge `main` into `nightly` through
a pull request so the fix is not lost at the next promotion. Promotion does not
need `nightly` to contain `main`'s merge commits.

### Recovery

Use GitHub's "Re-run failed jobs" on the original run. A rerun reuses the
successful package and collection artifacts of that run, and the publisher
resumes a partial draft: matching uploaded bytes are kept and only missing
assets are uploaded. Conflicting bytes, an ambiguous draft or an already
published release stop with an error for inspection; assets are never silently
replaced. A new run for the same source rebuilds packages, so it cannot resume a
partially uploaded draft from another run. Inspect that draft, and delete it only
when nothing has been published, before retrying.

Plans, tag decisions and publication receipts are retained as Actions artifacts
for 90 days, package handoffs for 30 days and the collected `release-assets` for
14 days. A nightly that published push-CI packages has no `release-assets`: its
packages stay in that push-CI run, which its receipt and notes name. The public `release-builds.json`, checksums and release notes remain the
source of truth after Actions artifacts expire.

## Proton experimental production integration

The user approved shipping and maintaining Proton on 2026-10-15. Its
experimental designation records compatibility maturity. Upstream endorsement
or SDK general availability is not a publication prerequisite; the concrete
[current Proton release gates](../user/proton-drive.md#release-gates) and
[SDK maintenance procedure](../user/proton-drive.md#maintenance-procedure) remain applicable.

Linux x86-64 Build and release jobs provision and test the pinned official JS
helper, enable its bundle explicitly, and require matching runtime, notices and
source catalog in native/AppImage audits. Proton ships on Linux only. The
curated source archive includes Proton build inputs and its production rebuild
checks the extracted helper.

Every Proton-enabled release delivers the current `proton-source-catalog.json`.
Its permanent URLs point to the unchanged corresponding-source transport parts,
which are no longer downloaded and uploaded again for each nightly. Publication
requires those URLs to identify public GitHub assets with the pinned sizes and
SHA-256 digests (falling back to a byte download when the server has no digest).
The current catalog/helper hashes must still match every installer. Concatenate
the parts in numeric order and verify their combined hash before extracting.
The application source overlay accompanies the AppImage sources in the linked
source release. Preserve those sources while their binaries remain available.

Native Linux packages also generate `/usr/share/doc/putgd/copyright` in DEP-5
format and a deterministic `changelog.gz` from the source commit. The copyright
file reproduces all shipped attribution, including compressed Bun notices and
ICU 78.3, so it survives Debian's usual minimized-documentation exception. RPM
notice files are `%license` and survive `--excludedocs`/`tsflags=nodocs` (#470).
Product ELF executables explicitly use PIE and full RELRO; the native artifact
audit rejects regressions (#475). Bun's upstream helper is outside that compiler
change and remains tracked in #471. Proton's installed dependency notices are
stable across npm 9/10/11 because the formerly optional peer dependency is pinned
directly (#369), and ICU 78.3 is bound into both Linux redistribution copies
(#461).

The [native packaging evidence](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-24-native-packaging-540/README.md)
records the clean Fedora/Debian build, strict metadata and filtered-install
checks, npm-version comparison, original failures and the final CI run.

Final packaged functional/resource acceptance remains a separate receipt.
Previously tested private deployments do not establish package acceptance. P5
credits the actual Crypto source update and completed rebuild work; ongoing
compatibility checks remain in the maintenance procedure.

For each subsequent release carrying Proton, the release maintainer retains the
integration maintainer's dated compatibility/migration check, pinned SDK/Crypto/
Bun versions, runtime/manifest/notices hashes, supported asset list and current
acceptance evidence. Follow the [maintenance procedure](../user/proton-drive.md#maintenance-procedure).
An upstream required update or observed service incompatibility requires a
compatible put.gd release and preserved recovery state. Existing stable
and nightly coverage classes continue to apply.

## Formats and build environments

| Asset | Builder | Qt distribution |
| --- | --- | --- |
| Ubuntu 24.04 / Mint 22.3 DEB | pinned Ubuntu 24.04 container | distro Qt 6.4.2 minimum API |
| Ubuntu 26.04 / Kubuntu DEB | pinned Ubuntu 26.04 container | distro Qt and LayerShellQt |
| Debian 13 DEB | pinned Debian 13 container | distro Qt 6.8, LayerShellQt and FFmpeg 7.1 |
| Fedora 44 RPM | pinned Fedora 44 container | distro Qt and LayerShellQt |
| Fedora 45 RPM | pinned Fedora 45 container | distro Qt and LayerShellQt; its own build because Fedora 45's FFmpeg 9 has other sonames than Fedora 44's 8.1 |
| Arch Linux pacman | pinned Arch container, rolling repositories | distro Qt and LayerShellQt |
| x86_64 AppImage | Ubuntu 24.04, official Qt 6.12.1, locked ECM/LayerShellQt | dynamically bundled Qt/plugins |

AppImage requires glibc 2.39 or newer; it does not substitute the host libc.
DEB/RPM/pacman continue using system Qt. AppImage's normal bundled runtime is the
explicit distribution exception added by the user's October 12 release request.
The GTK platform theme must remain available for native dialogs/fonts. Never
substitute a newer-glibc build or omit KDE region support to produce an asset.

Screen recording ships in every installer. The DEBs and the RPM depend on the
distro's GStreamer plugin packages and link the distro FFmpeg; the RPM also
recommends `gstreamer1-plugin-openh264` and `openh264`, Cisco's library that
replaces Fedora's `noopenh264` placeholder. Recommends do not replace an installed
conflicting placeholder: Fedora recording needs the explicit command
`sudo dnf install openh264 gstreamer1-plugin-openh264`. The one-line installer
runs that codec step when the Cisco repository is enabled; otherwise it prints
the enable-then-install commands (see [codec setup](../design/recording/packages-and-codecs.md#packages-and-codecs)).
Each DEB therefore installs only
on the release it was built for: the Ubuntu 24.04 and 26.04 DEBs need
`libavcodec60` and `libavcodec62`, which Debian 13 does not ship, so Debian 13
has its own DEB built against its `libavcodec61` (issue #85; see the
[acceptance matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md#screen-recording-rows)).

The AppImage builds `putgd-record` against a pinned FFmpeg configured with
`--enable-gpl` (`packaging/appimage/tools.lock.json`, options in `media.json`)
and bundles the Ubuntu 24.04 GStreamer plugins the helper uses, including
`x264enc`, with the distro's `libx264` and `libx265`. The host's GPU encoders
(VA-API, NVENC) are tried first; the bundled x264 and x265 are the fallback when
none of them works. VA-API, PipeWire and NVIDIA's libraries always come from
the host. This was Patrick's decision on 2026-10-19 ("bundle x264, and then
default to whatever is best ... only fall back to the library when absolutely
necessary"; "x265 can be bundled too").

Recording needs `h264parse`. Its GStreamer plugin loads
`libgstcodecparsers-1.0.so.0`, which also contains the H.265 parser.
For [CVE-2025-3887](https://gstreamer.freedesktop.org/security/sa-2025-0001.html),
`tools/releases/appimage_gst.py` rebuilds only that library with Meson and
Ninja from Ubuntu's `gst-plugins-bad1.0` source at `1.24.2-1ubuntu4` and both
[upstream fixes](https://gitlab.freedesktop.org/gstreamer/gstreamer/-/merge_requests/8884).
The complete-source archive includes the Ubuntu source under `ubuntu/` and the
recipe and patch under `build-recipes/`. When Noble changes the source version,
the build stops for a check of whether the backport is still needed.

To rebuild the parser offline, unpack the complete-source archive and run
these commands at its root in the Ubuntu 24.04 AppImage build environment.
Use the same compiler, Meson, Ninja, dpkg-dev, binutils, patchelf and
GStreamer development packages as the builder for a byte comparison.

```sh
PYTHONPATH=build-recipes/tools/releases python3 - <<'PY'
from pathlib import Path
import shutil
import tempfile
import appimage_gst as gst

source, = Path("ubuntu").glob("gst-plugins-bad1.0-*")
with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    for name in gst.INPUTS:
        shutil.copyfile(source / name, work / name)
    gst.build(work, Path(gst.LIBRARY).name)
PY
sha256sum libgstcodecparsers-1.0.so.0
```

Because of x264, x265 and the GPL FFmpeg, the AppImage is a GPL-2.0-or-later
combined work; put.gd's own code stays MIT and each component keeps its
licence. The image carries `usr/share/doc/putgd/APPIMAGE-GPL-NOTICE.txt` and
the licence texts under `usr/share/doc/putgd/bundled-licenses`. Every release
links `putgd-VERSION-appimage-complete-source.tar.gz` from its source release, built automatically by
`tools/releases/appimage_complete_sources.py` from the exact image's component
inventory. It carries all pinned Qt module trees (including embedded third-party
code), LayerShellQt, QtKeychain, ICU, AWS SDK/CRT submodules, FFmpeg with its
configure/build scripts, and the exact distro sources of every bundled Ubuntu
binary. Distro source includes the `.dsc`, original archives and Debian changes,
verified by source version and checksums after download through signed apt
indexes. The runtime's source, libfuse patch, static-library sources and Alpine
recipes/patches are included too; their closure is pinned to the runtime digest
in `packaging/appimage/runtime-source.json`.

The source asset's `SOURCES.json` maps every component to its source and checksums.
`upstream/*/TREES.json` maps root and recursive submodule archives to their
original paths. The collector rejects missing components, changed Qt/runtime
pins, a partial media-only asset or mismatched archive contents. put.gd's own
`-source.tar.gz` and the linked Proton source catalog/transport parts remain separately
verified downloads linked from the installer release. Keep all these source assets available
alongside the corresponding binary. No three-year written-offer process or
separate source mirror is substituted for these automated assets (#416).

The upstream runtime's old build logs have expired. Its exact binary and debug
hashes, identified static-library versions, available packaging revisions and
reproduction limits are recorded in the runtime source lock. Source delivery
is not a claim that the official runtime or Qt binaries rebuild byte for byte.
The runtime also embeds mimalloc 2.1.7; its original MIT notice is now included
in the image's notice inventory.

### Text recognition dependencies (#1428)

Copy text and the editor's text tools ([design](../design/text-recognition.md)) run in the
temporary `putgd-ocr` helper, which links Tesseract 5 (recognition on the LSTM engine; the legacy engine, where the build has it, runs only script detection, #1981), Leptonica and ZXing-cpp.
These are hard dependencies of every package, because one complete package is the house rule:

| Package kind | English data and libraries it requires | Build packages |
| --- | --- | --- |
| DEB | `tesseract-ocr-eng`, with `libtesseract5` and `libzxing3` found by the ELF dependency scan. Recommends `tesseract-ocr-osd` and the nine script languages (#1981). Requires `libonnxruntime1.21` (Debian 13) or `libonnxruntime1.23` (Ubuntu 26.04) for PaddleOCR (#2601), which `native.py` checks. Ubuntu 24.04/Mint 22.3 bundles pinned CPU-only `libonnxruntime.so.1` privately | `libtesseract-dev`, `libleptonica-dev`, `libzxing-dev` |
| RPM | `tesseract-langpack-eng`, with `tesseract-libs` and `zxing-cpp` found by the ELF dependency scan. Recommends `tesseract-osd` and the nine script languages (#1981). Requires `onnxruntime` (#2601), which `native.py` checks | `tesseract-devel`, `leptonica-devel`, `zxing-cpp-devel` |
| pacman and the AUR recipe | `tesseract-data-eng`, `tesseract`, `zxing-cpp`, in that order: with the data first pacman does not ask which of 128 `tessdata` packages to use or add Afrikaans by default. `arch.py` refuses the other order. It also refuses a package whose linked OpenSSL soname differs from `arch_libcrypto` in `packaging/install.sh` (set in its template, `packaging/install.sh.in`), which the installer uses to choose between this package and the AppImage. Requires the shared `onnxruntime` dependency (default provider `onnxruntime-cpu`) for PaddleOCR (#2364) | The same |

- `PUTGD_OCR` is `AUTO` for developer builds and `ON` in every package configure, the extracted-source
  rebuild included. A package build without the libraries fails. Recording's Recommends are unchanged.
- The distributions ship ZXing-cpp 2.2.1 (Ubuntu 24.04, Mint 22, Fedora), 2.3.0 (Ubuntu 26.04, Debian
  13) and 3.1.1 (Arch). The helper uses only `ReadBarcodes(ImageView, ReaderOptions)`, which all three
  have, so every package build proves it compiles and links. Fedora 45 has its own RPM
  ([#1509](https://github.com/putgd/put.gd-desktop/pull/1509)). On Aurora and other Atomic systems the one-line installer installs the AppImage, so the
  system image is not changed. Mint's names come from its Ubuntu base and are confirmed in package acceptance.
- Tesseract languages other than English come from the distribution's Tesseract language packages or from
  `~/.local/share/putgd/tessdata/`. put.gd downloads no Tesseract language data. Every package includes the
  Apache-2.0 PP-OCRv6 Tiny pack (6,310,176 bytes) inside `putgd-ocr`. CMake and the helper
  check the sizes and SHA-256 digests in `src/core/PaddleModelManifest.h`. The source archive
  carries the original files. See `paddleocr-LICENSE` and `runtime-notices.txt` for the
  license and upstream revisions. Downloaded copies remain separate.
- **ONNX Runtime for PaddleOCR (#2601).** `putgd-ocr` vendors the MIT ONNX Runtime v1.23.2 C API
  headers (`src/ocr/ort/`) and loads `libonnxruntime` lazily via `dlopen` (requesting ONNX Runtime C API v21, CPU-only).
  No binary — including `putgd-ocr` — has a `DT_NEEDED` dependency on `libonnxruntime`, and every package
  installs `/usr/share/doc/putgd/onnxruntime-LICENSE`. Debian 13 requires `libonnxruntime1.21`, Ubuntu 26.04
  requires `libonnxruntime1.23`, Fedora 44/45 requires `onnxruntime`, and Arch/AUR requires `onnxruntime` so an installed CUDA or ROCm provider can stay in place. Because Ubuntu 24.04 has no distro package, CI builds pinned CPU-only ONNX Runtime `1.32.0`
  (`cmake/dependency-lock.json`, commit `fab30a46491a40f5e4c968b80e8a59acbbb91b53`, provisioned by
  `tools/releases/provision-ort.py`) and bundles `libonnxruntime.so.1` privately in the Ubuntu 24.04/Mint 22.3
  DEB (`PUTGD_BUNDLE_ORT=ON`, installed under `${CMAKE_INSTALL_LIBDIR}/putgd/libonnxruntime.so.1` with
  `/usr/share/doc/putgd/onnxruntime-ThirdPartyNotices.txt` and `/usr/share/putgd/ort-runtime-manifest.json`)
  and in the AppImage (`usr/lib/libonnxruntime.so.1`, `bundled-components.json` `onnxruntime`, MIT `LICENSE`
  and `ThirdPartyNotices.txt`). Package audits (`audit_native.py`, `portable_appimage.py`) refuse any
  `DT_NEEDED` on `libonnxruntime` across all product ELFs and run `putgd-ocr --ort-probe` under an empty
  environment on bundled packages to prove discovery. In `tools/releases/sbom.py`, bundled-ORT packages emit
  `onnxruntime` (`microsoft:onnx_runtime`) plus all 12 statically linked embedded dependencies pinned in
  `cmake/dependency-lock.json` (`abseil-cpp`, `re2`, `protobuf` C++ 6.33.6, `date`, `boost-mp11`,
  `nlohmann-json`, `cpuinfo`, `microsoft-gsl`, `safeint`, `flatbuffers`, `onnx` 1.23.2, `eigen`) with verified NVD
  CPEs (`google:protobuf`, `google:protobuf-cpp`, `abseil:common_libraries`, `google:flatbuffers`, `onnx:onnx`,
  `linuxfoundation:onnx`). The [#2592 investigation](ort-security-2592.md) distinguishes the C++
  checker from the Python and Java findings.
- The vendored QR code generator is compiled into the core library, so it needs no package. It is Nayuki's
  QR Code generator, unmodified at tag v1.8.0 (tag commit `720f62bddb7226106071d4728c292cb1df519ceb`), in
  `src/core/qrcodegen/`. The dependency lock records the SHA-256 of `qrcodegen.cpp`
  (`1f3b3fcdac6954c32cf583ccd02ec9b5901f756a38c461acedc70be4a77d3757`) and `qrcodegen.hpp`
  (`b779c3b156cf7a57ce789d6fee4fc991ccc2913774d26c909d22bb8f26b2a793`), and the dependency verifier
  rejects a changed, missing or unsafe file. Every package gets its MIT notice, a `qrcodegen` SBOM
  component, and a line in `THIRD_PARTY_NOTICES.md`. The RPM carries it in its `%license` metadata.
- The emoji templates ([#1748](https://github.com/putgd/put.gd-desktop/issues/1748)) are
  built into `putgd-ocr`, so they need no package either. `src/ocr/emoji/templates.bin` is made by
  `tools/text/emoji_templates.py` from Noto Color Emoji 2.051, 2.047 and 2.057 (OFL-1.1) and
  Twemoji Mozilla 0.7.0 (CC-BY-4.0), for the sequences of Unicode's `emoji-test.txt` 16.0 (Unicode-3.0);
  `src/ocr/emoji/SOURCE.md` records the inputs and their SHA-256. Every package installs the three
  licences and that record in `share/doc/putgd/emoji`, the runtime notices and
  `THIRD_PARTY_NOTICES.md` name them, and the AppImage's notices list them as parts of put.gd. The RPM
  carries them in its `%license` metadata.

**The AppImage** builds Leptonica (with no image-format libraries at all), Tesseract (with the legacy engine
for script detection only, no curl, no archive, no OpenMP, no training tools) and ZXing-cpp (readers only)
from pinned sources, and carries English `tessdata_fast` with `osd` and nine script languages (#1981). Everything starts at the newest upstream release on the day it is pinned. The pins
are in `packaging/appimage/tools.lock.json` beside FFmpeg and QtKeychain, and their commits are derived by
`tools/maintenance/refresh_pins.py`:

| Component | Version | Commit |
| --- | --- | --- |
| Tesseract | 5.5.6 | `fd17c671c51d6f752f5497345b8cd789297042a6` |
| Leptonica | 1.87.0 | `13275a278eb55b5746e33f95fbf5a2c8f604b3ab` |
| ZXing-cpp | 3.2.2 | `16f1d281f280700abb73ea14b16f6af197a98a09` |
| English `tessdata_fast` | the repository head | `87416418657359cb625c412a48b6e1d6d41c29bd`, `eng.traineddata` SHA-256 `7d4322bd2a7749724879683fc3912cb542f19906c83bcc1a52132556427170b2` |
| Script data, `tessdata_fast` (#1981) | the same commit | `osd`, `chi_sim`, `jpn`, `kor`, `rus`, `ara`, `heb`, `hin`, `tha`, `ell`: each file's SHA-256 is in the lock's `scriptFiles`, refreshed with the commit by `refresh_pins.py` and checked by the provisioning and the AppImage audit |

Each is built with upstream's CMake as shared libraries in Release, `libdir=lib`, `CMAKE_INSTALL_RPATH=$ORIGIN`
and the pinned prefix first in the CMake and pkg-config paths. The recipes are in the lock and in the
complete-source asset:

- Leptonica: `-DBUILD_PROG=OFF -DSW_BUILD=OFF -DENABLE_ZLIB=OFF -DENABLE_PNG=OFF -DENABLE_GIF=OFF
  -DENABLE_JPEG=OFF -DENABLE_TIFF=OFF -DENABLE_WEBP=OFF -DENABLE_OPENJPEG=OFF`
- Tesseract: `-DDISABLED_LEGACY_ENGINE=OFF -DDISABLE_CURL=ON -DDISABLE_ARCHIVE=ON -DDISABLE_TIFF=ON
  -DOPENMP_BUILD=OFF -DBUILD_TRAINING_TOOLS=OFF -DBUILD_TESTS=OFF -DGRAPHICS_DISABLED=ON
  -DINSTALL_CONFIGS=OFF -DENABLE_NATIVE=OFF`
- ZXing-cpp: `-DZXING_READERS=ON -DZXING_WRITERS=OFF -DZXING_EXAMPLES=OFF -DZXING_C_API=OFF
  -DZXING_UNIT_TESTS=OFF -DZXING_BLACKBOX_TESTS=OFF -DZXING_DEPENDENCIES=LOCAL`

The engine libraries go under `usr/lib` and the English data under `usr/share/putgd/tessdata`, which is
the layout the helper's Landlock rules allow it to read. The RUNPATH matters: a Tesseract built without
`$ORIGIN` resolves `libleptonica` to the host's copy, because the helper's RUNPATH does not cover
transitive dependencies, and on a host with Leptonica installed that brings back every image-format
library. The helper gets `$ORIGIN/../lib` after deployment and before the final notice hashes. A built
image is checked from an empty environment: the identity probe and `ldd` keep every resolved path, so
every image-owned library must resolve inside the image, and a host copy cannot satisfy it.

Measured on k72 (Kubuntu 26.04, GCC 15.2.0), the three minimal builds link only libc, libm and the C++
runtime, plus put.gd's own Leptonica for Tesseract. No codec, curl, archive, OpenMP or writer library is in
their closures. The libraries total 8,071,312 bytes unstripped and the English data is 4,113,088 bytes.
These are standalone inputs, not a measured change in the AppImage or in a native install.

**Audits.** `tools/releases/audit_native.py` and the AppImage audit require `putgd-ocr`. They refuse
Tesseract, Leptonica, ZXing-cpp or `libonnxruntime` in any other product ELF, so the resident and
`putgd-ui` can never need them, and they refuse QtGui, QtSql, QtNetwork, QtDBus and `DT_NEEDED`
`libonnxruntime` in the helper. `libgomp` is allowed everywhere,
because Qt Core already brings it into every resident through `libb2`. The helper's identity is its
`--version-json` output, which needs no control pipe, no data and no confinement, and the audit requires
the full manifest as it does for the storage workers. Native package audits require
`putgd-ocr --verify-model` to return `ppocrv6-tiny`. The AppImage audit checks the
`bundled` flag in the runtime probe and verifies the English data
against its SHA-256 and runs `putgd-ocr --ort-probe` with an empty environment (as `audit_native.py` does
when ONNX Runtime is bundled).

**SBOM, notices and the CVE gate.** The three engines and the English data join `bundled-components.json`
with their package identities and commits, SBOM components, complete-source collection with the
configure recipes, and notices. Tesseract carries two CPEs, the current `tesseract-ocr:tesseract_ocr` and
the deprecated `tesseract_project:tesseract`, and Leptonica `leptonica:leptonica`. No NVD product mapping
was verified for ZXing-cpp or `tessdata_fast`, so they keep their package and commit identities without a
CPE. The engines do not bypass the CVE gate. Grype matches Leptonica and Tesseract by name whatever is
compiled in, so a finding in code that is not built gets an acceptance in `packaging/sbom/policy.json`
with the configure recipe as the evidence, as FFmpeg's do. A fixed critical or high finding in bundled
code warns on a nightly and blocks a stable release, as above. Pull-request CI skips the stable policy,
so rehearse the exact-asset scan in a private Kubernetes job before merging.

**Measured on the integration branch at bcb868f9a** (CI run 43380438975, all six package builds, the SBOM
job and source collection green):

- **Size.** The whole AppImage grew from 158,030,328 bytes (nightly head `466449a4c`, run 43355658846) to
  164,518,392 bytes, which is 6,488,064 bytes, below the 12,000,000 byte target. A no-Recommends DEB install
  adds 13,537,280 bytes (13,220 KiB, with putgd's own 2,388 KiB) over the exact nightly head, and the
  recording Recommends are byte for byte unchanged. The named engine and data packages install at 11,283,456
  bytes on Ubuntu 24.04 and 12,387,251 on Fedora 44. On Arch they are 35,214,737 bytes, of which 23,466,654
  is `tesseract-data-eng`, a larger English model than the other distributions ship, so the roughly 12 MB
  native estimate does not hold there. put.gd loads only the part of that model the LSTM engine reads.
- **Clean installs.** A DEB with `apt-get install --no-install-recommends`, an RPM with
  `dnf install --setopt=install_weak_deps=False` and a pacman package with required dependencies only each
  started with no Tesseract, Leptonica, ZXing-cpp or English data, and each ended with `putgd-ocr
  --version-json` answering under an empty environment, every linked library resolved, the English data
  present and Nayuki's MIT notice installed. These cover one fresh container for each package kind, not a
  graphical session or a signed-repository upgrade.
- **The mounted AppImage.** The exact image passed an independent read-only FUSE mount audit on k72. With
  an empty environment, the helper and each engine resolved `libtesseract.so.5.5`, `libleptonica.so.6` and
  `libZXing.so.4` below the image's `usr/lib`, the helper's RUNPATH was `$ORIGIN/../lib`, and the English
  data matched its pinned SHA-256.
- **The stable CVE policy**, rehearsed on d69 with Grype 0.121.2, Syft 1.57.0 and a database built
  2026-11-12, against all six SBOMs: exit 0 with zero flagged findings. The AppImage has 176 bundled
  components and 163 findings (9 high, 138 medium, 16 low), none flagged, and the others have 25 components
  and none. No finding names Tesseract, Leptonica, ZXing-cpp, libzueci, `tessdata_fast` or `qrcodegen`, so no
  policy acceptance was added.
- **The source archive.** The Ubuntu 24.04 job configured, compiled and linked the extracted curated source
  archive (24,463,898 bytes, 687 members, no `.git`) with `PUTGD_OCR=ON` in 541 seconds, and all ten product
  binaries, `putgd-ocr` included, returned the build identity.

**Renovate.** `.github/renovate.json` watches the three source tags (the pull requests are labelled
`dependencies` and `area: packaging`, and a new minor or major version waits for approval on the dependency
dashboard) and, through a git-refs manager, the digest of `tessdata_fast`'s `main` branch. A lookup run
listed Tesseract 5.5.4, Leptonica 1.87.0, ZXing-cpp 3.1.1 and the data digest without warnings, and a
disposable fixture with a wrong digest produced a digest update proposal.

### SFTP destination dependency (#1871)

The SFTP destination ([design](../design/storage-providers.md#sftp), [user guide](../user/sftp.md))
runs the user's own OpenSSH client as a program; put.gd links and bundles no SSH library, so the
SBOM is unchanged. No dependency generator sees a program put.gd starts, so every package names it:

| Package kind | Runtime dependency |
| --- | --- |
| DEB | `openssh-client` |
| RPM | `openssh-clients` |
| pacman and the AUR recipe | `openssh` |
| AppImage | none: the host's `ssh` is used, and Settings and uploads say `ssh_not_installed` without it |

Two binaries are installed with every package and in the AppImage: `putgd-sftp-worker` (Qt Core and
Qt Network, the crash handler, a debug file, and a `--version-json` identity that the install step,
`check_source_build.py`, `audit_native.py` and `debug_symbols.py` require) and `putgd-sftp-askpass`,
ssh's askpass program, which links only the C library so that ssh can start it under the host's
library path from the AppImage. `audit_native.py` requires it at mode 0755 and requires the DEB and
RPM dependency above (`RUNTIME_PACKAGES` in `tools/releases/native.py`).

### Google Cloud Storage helper (#2339)

The Google Cloud Storage destination ([design](../design/storage-providers.md#google-cloud-storage),
[user guide](../user/gcs.md)) runs every GCS API request and local RS256 signing operation in one
packaged helper executable, `putgd-gcs-worker`. It is installed with every package (DEB, RPM,
pacman) and in the AppImage, links `Qt6::Core`, `Qt6::Network`, `OpenSSL::Crypto` and the crash
handler, produces a split `.debug` file in release debug-split builds (verified by
`debug_symbols.py` against its GNU build ID), and provides the `--version-json` build identity
checked by the install step, `check_source_build.py` and `audit_native.py`. Neither `putgd` nor
`putgd-ui` links `Qt6::Network` or `OpenSSL::Crypto` for GCS, and OpenSSL is already a standard
runtime library across packages, so the SBOM adds no new third-party dependency.

### Dropbox helper (#2359)

The Dropbox destination ([design](../design/storage-providers.md#dropbox),
[user guide](../user/dropbox.md)) runs every Dropbox OAuth2 PKCE and API v2 request in one
packaged helper executable, `putgd-dropbox-worker`. It is installed with every package (DEB, RPM,
pacman) and in the AppImage, links `Qt6::Core`, `Qt6::Network`, `OpenSSL::Crypto` and the crash
handler, produces a split `.debug` file in release debug-split builds (verified by
`debug_symbols.py` against its GNU build ID), and provides the `--version-json` build identity
checked by the install step, `check_source_build.py` and `audit_native.py`. Official builds inject
the public-client Dropbox App key at CMake configure time strictly through the
`PUTGD_DROPBOX_APP_KEY` environment variable (never a `-D` cache variable or compiler flag;
passing a nonempty value via `-DPUTGD_DROPBOX_APP_KEY` scrubs it from the cache at the start of
`CMakeLists.txt` and fails configure, while a stale empty cache entry is scrubbed silently). When
configured, `cmake/Dropbox.cmake` writes an escaped, non-installed `0600` header under a `0700`
build-tree directory (`generated/dropbox-oauth/DropboxBuiltInOAuth.h`) included only by
`putgd-dropbox-worker`, clears `CXX_COMPILER_LAUNCHER` on `putgd-dropbox-worker` so
credential-bearing object files never enter shared compiler caches such as CI `ccache`, and gives
`putgd` and `putgd-ui` only the boolean `PUTGD_DROPBOX_HAS_BUILTIN_OAUTH` flag. An automatic Ninja
reconfigure with `PUTGD_DROPBOX_APP_KEY` unset preserves an existing configured header, while
passing it explicitly empty (`""`) disables built-in OAuth and scrubs the header. Neither the App
key nor the generated header enters `CMakeCache.txt`, `compile_commands.json`, `build.ninja`,
`CPackConfig.cmake`, `ccache`, split `.debug` files, Arch `.BUILDINFO`, or source archives. Builds
configured with `PUTGD_DROPBOX_APP_KEY` empty (`PUTGD_DROPBOX_HAS_BUILTIN_OAUTH=0`, including fork
PRs and curated source-archive rebuilds) accept a user-provided Dropbox App key on the destination's page in Destinations.
Neither `putgd` nor `putgd-ui` links `Qt6::Network` or `OpenSSL::Crypto` for Dropbox, adding no
new third-party dependency.

### Google Drive helper (#2346)

The Google Drive destination ([design](../design/storage-providers.md#google-drive),
[user guide](../user/google-drive.md)) runs every Google OAuth2 and Drive API v3 request in one
packaged helper executable, `putgd-gdrive-worker`. It is installed with every package (DEB, RPM,
pacman) and in the AppImage, links `Qt6::Core`, `Qt6::Network`, `OpenSSL::Crypto` and the crash
handler, produces a split `.debug` file in release debug-split builds (verified by
`debug_symbols.py` against its GNU build ID), and provides the `--version-json` build identity
checked by the install step, `check_source_build.py` and `audit_native.py`. Official builds inject the Desktop OAuth client credentials at CMake configure time strictly
through the `PUTGD_GDRIVE_OAUTH_CLIENT_ID` and `PUTGD_GDRIVE_OAUTH_CLIENT_SECRET` environment
variables (never `-D` cache variables or compiler flags; passing either with a nonempty value
via `-D` scrubs both from the cache at the start of `CMakeLists.txt` and fails configure,
while stale empty cache entries are scrubbed silently). Both environment
variables must be supplied together or both left empty; setting only one fails configure. When
both are configured, `cmake/GDrive.cmake` writes an escaped, non-installed `0600` header under
a `0700` build-tree directory (`generated/gdrive-oauth/GDriveBuiltInOAuth.h`) included only by
`putgd-gdrive-worker`, clears `CXX_COMPILER_LAUNCHER` on `putgd-gdrive-worker` so
credential-bearing object files never enter shared compiler caches such as CI `ccache`, and
gives `putgd` and `putgd-ui` only the boolean `PUTGD_GDRIVE_HAS_BUILTIN_OAUTH` flag. An
automatic Ninja reconfigure with both variables unset preserves an existing configured header,
while passing both explicitly empty (`""`) disables built-in OAuth and scrubs the header.
Neither the secret nor the generated header enters `CMakeCache.txt`, `compile_commands.json`,
`build.ninja`, `CPackConfig.cmake`, `ccache`, split `.debug` files, Arch `.BUILDINFO`, or
source archives. Builds configured with both environment variables empty
(`PUTGD_GDRIVE_HAS_BUILTIN_OAUTH=0`, including fork PRs and curated source-archive rebuilds)
accept user-provided Desktop OAuth client JSON on the destination's page in Destinations. Neither `putgd` nor `putgd-ui`
links `Qt6::Network` or `OpenSSL::Crypto` for Google Drive, adding no new third-party
dependency.

### Uguu helper

The Uguu destination ([user guide](../user/uguu.md)) runs every request to a self-hosted Uguu server
in one packaged helper executable, `putgd-uguu-worker`. It is installed with every package (DEB,
RPM, pacman) and in the AppImage, links `Qt6::Core`, `Qt6::Network` and the crash handler (no new
dependency and no credentials), produces a split `.debug` file in release debug-split builds
(verified by `debug_symbols.py`), and provides the `--version-json` build identity checked by the
install step, `check_source_build.py` and `audit_native.py`.

### Catbox and Litterbox helper

The Catbox and Litterbox destinations ([design](../design/storage-providers.md#catbox-and-litterbox),
[user guide](../user/catbox.md)) run every request in one packaged helper executable,
`putgd-catbox-worker`, shared by both destination types. It is installed with every package (DEB,
RPM, pacman) and in the AppImage, links `Qt6::Core`, `Qt6::Network` and the crash handler, produces
a split `.debug` file in release debug-split builds (verified by `debug_symbols.py` against its GNU
build ID), and provides the `--version-json` build identity checked by the install step,
`check_source_build.py` and `audit_native.py`. It needs no build-time key or secret. Neither
`putgd` nor `putgd-ui` links `Qt6::Network` for it, and it adds no third-party dependency.

### Codec distribution decision (#419)

Patrick delegated the distribution choice on 2026-10-23. Retain the software
H.264 encoder/decoder, H.265 encoder and AAC encoder/decoder in the free,
directly downloadable stable and nightly AppImage. This preserves recording
fallback and MP4/H.265 export on systems without a working host hardware encoder,
following the approved functional choice to bundle x264/x265. AAC is included
explicitly: GStreamer vo-aacenc supplies recording audio and FFmpeg AAC supplies
working-clip decoding/export. The DEB/RPM continue to use distribution codecs.

This chooses distribution under the upstream software licences, with complete
notices and corresponding source; it does not assert a patent licence or
universal patent clearance. Do not infer an exemption from free downloads,
source availability, small download counts or the AVC royalty threshold. The
[AVC programme](https://www.via-la.com/licensing-programs/avc-h-264/) describes
product licensing and threshold terms; the [AAC programme](https://www.via-la.com/licensing-programs/aac/)
addresses end-user encoder/decoder products; [Access Advance's FAQ](https://accessadvance.com/faq/)
addresses downloadable HEVC software. Those are the administrators' published
positions, not a finding that every patent in their pools applies to this build.
[FFmpeg's legal guidance](https://www.ffmpeg.org/legal.html) distinguishes code
licensing from jurisdiction-dependent patent questions.

No patent-pool agreement, payment, territorial clearance or downstream patent
sublicence is represented or entered into by this decision. Reassess this
posture if distribution becomes paid, bundled with hardware or services, or a
specific applicable claim/licensing obligation is established. Source compliance
and the existing security, exact-package and desktop release gates still apply.

GNOME capture targets Shell 50 and 51 and requires the host extension.
Release collection also emits the matching extension ZIP. Installing files inside
an AppImage does not install a host extension. See [GNOME setup](../desktops/gnome.md).
Minimum-Qt DEB compatibility compilation is separate from GNOME/KDE compositor
qualification. CI builds Linux only; historical Windows compilation does not
represent a supported release target.

## Package repositories

The Kubernetes publisher polls for nightly and stable releases every ten minutes.
It updates the signed apt, dnf and pacman repositories at `pkg.put.gd`,
and the update feed follows once the repositories carry it. A stable release needs the
user's stable key ([release runbook](release-runbook.md#6-sign-the-stable-repositories)). The layout, keys
and operation are in [package-repositories.md](package-repositories.md).

## AppImage updates

Tagged AppImages carry zsync update information, so AppImageUpdate, Gear Lever and
AppImageLauncher can update them (design: issue #293). The runtime's `.upd_info`
section holds `zsync|https://app.put.gd/dl/<channel>/appimage.zsync`, the
put.gd-site permalink to the newest `.zsync` of the channel:

| Tag | Channel in the update information |
| --- | --- |
| `vYY.MDD.N-nightly` (and pre-#373 `v0.1.1-nightly.N`) | `nightly` |
| `vYY.MDD.N` (and the pre-#373 `v0.1.1-rc.N`) | `stable` |
| none (pull requests, CI pushes, local builds) | nothing is embedded and no `.zsync` is made |

An untagged build carries nothing, so no updater offers to replace a development
build with a release. Each release publishes `putgd-VERSION-x86_64.AppImage.zsync`,
made in the AppImage job from the final image bytes. Its `URL` is the image's
copy on the release signer's mirror, `https://pkg.put.gd/releases/TAG/putgd-VERSION-x86_64.AppImage`,
so the updater fetches that exact image however it reached the `.zsync`, and with no
redirect: zsync2 follows redirects with a request that ignores the CA bundle, which fails
on Fedora 44 (#297). The signer mirrors each release's image and `.zsync` (verified against
`SHA256SUMS`, the receipt and GitHub's digest) before it moves the channel's
`dl/<channel>/appimage.zsync`, which `app.put.gd/dl/<channel>/appimage.zsync` serves from
the pkg bucket, and the feed ([package repositories](package-repositories.md#layout)).
Releases built before that name the GitHub download, and the mirror accepts both. The AppImage receipt records the update
information and the `.zsync`'s URL, size and SHA-256 under `update`. Read an
image's value with `./putgd-VERSION-x86_64.AppImage --appimage-updateinformation`.
Assembly details are in
[AppImage assembly](../../packaging/appimage/README.md#update-information); the lab
update from one build to the next is recorded in
[AppImage zsync updates](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-20-appimage-zsync-293/README.md).
On Fedora, appimageupdatetool can't find the certificate bundle; `SSL_CERT_FILE` alone
isn't enough. The workaround and Gear Lever (unaffected) are in
[Updating the AppImage](../design/updates.md#fedora) (#297).

Gear Lever and AppImageLauncher both move N to N+1 through a 302, like the site
permalink's, in a lab Mint 22.3 guest
([desktop acceptance](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-21-updates-acceptance-303/README.md#4-appimage-updates-gear-lever-appimagelauncher-start-at-login-295)).

**Gear Lever** downloads the whole image and replaces the file in place.
**AppImageLauncher**'s updater and appimageupdatetool do a zsync delta and write the
new version under the `.zsync`'s file name beside the old one; AppImageLauncher keeps
the old file, `appimageupdatetool --remove-old` deletes it. Start at login from an
AppImage runs a script put.gd keeps current, which starts the newest put.gd AppImage
in that folder with the same update information, so the next login starts the new
version after all three
([#307](https://github.com/putgd/put.gd-desktop/issues/307); the rules are in
[AppImage assembly](../../packaging/appimage/README.md#start-at-login-after-an-update)).

The image root holds exactly one desktop entry, `putgd.desktop`, and the build checks
it, so AppImageLauncher integrates put.gd and offers **Update this AppImage**
([#306](https://github.com/putgd/put.gd-desktop/issues/306)). Both are recorded
in a Mint 22.3 guest with real logouts and logins:
[AppImage login and integration](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-21-appimage-login-306-307/README.md).

A live delta update from nightly 801 to 816 through the site permalink and GitHub's
download CDN worked with appimageupdatetool in the Mint guest (95 % of the image reused,
6.8 MB fetched, SHA-256 equal to 816's `SHA256SUMS` line;
[pre-check](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-21-appimage-login-306-307/README.md#live-pre-check-801-to-816)).
The live close-out moved nightly 842 to 847 (both with #307) through the permalink with
appimageupdatetool, Gear Lever and AppImageLauncher in the Mint guest; after each, a real
logout and login started 847, and the feed and permalinks answered as designed (no stable
permalink yet): [live update](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-21-appimage-live-294-296/README.md).

## GitHub downloads and source

The current `installers-v2` layout has 19 uploaded assets on the main GitHub
Release page. [The inventory](../../tools/releases/support_assets.py) defines
the filenames, and [the collector](../../tools/releases/collect.py) checks
the complete set before uploading. Earlier `installers-v1` releases have 17
assets because they omit the Fedora 45 RPM and its SBOM.

The current set includes the following files.

- Seven installers covering Ubuntu 24.04, Ubuntu 26.04 and Debian 13 DEBs, Fedora 44
  and 45 RPMs, the Arch Linux pacman package, and the x86_64 AppImage.
- The AppImage `.zsync`, needed by update clients.
- Seven package SBOMs (`putgd-VERSION-LABEL.cdx.json`).
- `SHA256SUMS`, `release-builds.json`, `source-delivery.json`, and the current
  `proton-source-catalog.json`.

There is no new combined ZIP or public debug archive. GitHub's automatic source
links remain available, and developers can clone the release tag.

Release notes and `source-delivery.json` link a separate
`sources-vVERSION-files` release containing the exact application source tarball,
AppImage complete-source tarball, optional GNOME extension ZIP and their
`SHA256SUMS`. The delivery manifest binds filenames, sizes and hashes to the
installer commit. Source releases are always prereleases, never Latest, and use
a suffix that the download site's nightly selector cannot mistake for an
installer. Publishing installers first requires these sources to be publicly
available and checksum-verified. Interrupted uploads resume only matching bytes;
existing source tags/assets are never overwritten. The Proton catalog links its
unchanged source parts at their permanent release instead of duplicating 2.5 GB
per version.

Each package job retains its checked debug tar and manifest in the separate
`debug-symbols-LABEL` Actions artifact for 90 days. Download the artifact from the
run the release notes link as "CI artifacts" (for a nightly that reused push CI, that
push-CI run) before it expires; archive it privately
when longer retention is needed. [Diagnostics](../design/diagnostics.md#kept-debug-symbols)
describes extraction and build-ID lookup. Package binaries remain stripped.

The installer and source handoffs are separate Actions artifacts,
`release-assets` and `release-source-assets`, retained for 14 days. A nightly that
reuses push CI collects in its `publish` job and keeps neither. The public
source release remains available after Actions artifacts expire.

The curated source tarball exports committed files from a positive allowlist:
the application's `src/`, CMake files/presets, native packaging, GNOME integration,
licenses, dependency provisioning/verifier, the bounded `tools/proton/` build
inputs and build instructions. Helper tests required by provisioning are included;
application test/lab targets and outputs are excluded. It contains no `work/`,
builds, credentials, agent context, plans/reviews/evidence, lab images or run logs. Its generated `source-info.json` records the original
commit/tree/count and every included file hash. Archive timestamps, modes and
ownership are deterministic.

`README_SOURCE.md` gives normal CMake/Ninja commands for the extracted source.
No Git history or third-party SDK binary prefix is bundled; provision the official
pinned AWS SDK separately. Extracted builds use the existing supplied-provenance
CMake flags, retaining the original commit/count with a development version.
They do not claim locally observed clean Git or an exact release-tag build.
Official binary release assets continue to come from a clean tagged checkout.
On untagged runs, the Ubuntu 24.04 packaging job compiles an extracted export
with the normal release preset. Tagged builds export the exact committed source
without repeating that compilation. Collection always verifies its identity,
size and checksum; a source-build receipt, when present, must match as well.

## SBOMs and vulnerability scans

The stable draft workflow also runs `tools/releases/audit_assets.py` on exact
GitHub downloads, including all seven packages and their SBOMs, the linked complete/curated
sources and the pinned Proton transport parts. It verifies the published SBOM
declarations against the extracted files before regenerating/scanning them with
the current database and stable policy. Official Bun advisories supplement the
scanner because a database can miss a newly published embedded-runtime advisory.
A critical or high advisory with a fix that affects the packaged Bun version
blocks the stable cut unless `packaging/sbom/policy.json`'s `upstreamAdvisories`
accepts it. An acceptance names one advisory id, component and Bun version, and
the reviewed helper (`helperSha256`, which every package's helper must equal),
with a reason, an expiry, its issue and evidence. It covers only that exact
match, through its expiry date.
The audit records each advisory's status in `audit.json`. A repository test
requires every such acceptance to name the Bun version in
`tools/proton/runtime-lock.json` and the helper hash in
`tools/proton/notices/SOURCES.json`, so a Bun or helper change removes or
reassesses it.
No upstream advisory is accepted at present. The 26.1124 stable accepted
GHSA-p268-p2w7-qr8x for Bun 1.4.4; the helper moved to Bun 1.4.5, which fixes it,
and the acceptance was removed (#2005).
The retained `exact-asset-audit-TAG` artifact includes failures and raw findings.
See [the runbook](release-runbook.md#4-run-acceptance-on-the-stable-draft) for the
builder command and the separate manual review/acceptance boundary.

Every `package.yml` run, tagged or not, ends with an `sbom` job (#420). It
downloads the seven packages, pins Syft and Grype by version and SHA-256
(`packaging/sbom/tools.lock.json`), and runs `tools/releases/sbom.py`:

1. **SBOM.** Each package is unpacked (the AppImage with `--appimage-extract`, DEBs
   with `dpkg-deb`, the RPM with `rpm2cpio`) and catalogued by Syft. Syft alone
   finds almost nothing there: the AppImage carries no dpkg database, and it reads
   FFmpeg's library sonames as FFmpeg versions. So `sbom.py` adds the components
   the packages' own inventories name, and drops Syft's guesses for the same
   components:
   - the AppImage's `bundled-components.json`: the 124 Ubuntu 24.04 packages as
     `pkg:deb/ubuntu/...?distro=ubuntu-24.04` with their source packages, the Qt
     modules, the third-party code Qt builds in (libpng, PCRE2, SQLite, HarfBuzz,
     libjpeg-turbo, libtiff, libwebp, md4c, ...), FFmpeg, ICU, LayerShellQt,
     QtKeychain and the type2 runtime;
   - every package's `dependency-lock.json`: the AWS SDK and the CRT libraries it
     links, by commit;
   - every package's Proton helper notices: the npm packages bundled into the
     helper and its embedded Bun runtime.
   Components with NVD entries carry a CPE (`qt:qt`, `ffmpeg:ffmpeg`, ...). The
   SBOM's metadata names the package file and its SHA-256, and `collect` checks
   that binding before publishing it.
2. **Scan.** Grype matches each SBOM against its vulnerability database. The job
   downloads the current database archive (about 195 MB), checks it against
   its listed SHA-256, keeps it in the `grype-db-v6-<sha256>` cache and imports it.
3. **Report.** `packaging/sbom/policy.json` sorts the findings, which go to the job
   summary and the `vulnerability-report` artifact (`vulnerability-report.json`
   and each SBOM's Grype output, kept 90 days).

| Finding | Pull request and nightly | Stable tag |
| --- | --- | --- |
| Critical or high, in bundled code, with a fixed version | flagged: warning annotation and summary row | blocks: the `sbom` job fails, so `collect` and the draft don't run |
| Critical or high with no fix yet, or medium and below | reported | reported |
| Accepted in `policy.json` and not expired | reported as accepted | reported as accepted |

Bundled code is everything the AppImage ships, Ubuntu packages included (the
image freezes them), and the pieces the native packages ship themselves: the AWS
SDK and the Proton helper. The native packages' distro dependencies, Qt among
them, are the distribution's to fix; their SBOMs don't list them.

Accept a finding only with a reason and an expiry. An expired acceptance counts
as a new finding again:

```json
"ignore": [
  {"id": "CVE-YYYY-NNNNN", "component": "ffmpeg", "reason": "the affected decoder is not built (media.json)",
   "expires": "2027-01-21", "issue": 511, "scope": "appimage-ffmpeg-9.1"}
]
```

`id` also matches a finding's aliases (a GHSA's CVE). Legacy entries permit
`component: "*"`; the #511 acceptances name one component and an explicit scope.
Policy schema version 2 requires a scope for every acceptance and is rejected
by older scanner helpers. The policy's `scopes` bind each acceptance to the package
label, component version, upstream source commit, actual library bytes and absence
of the omitted tools. `sbom.py generate` calculates `putgd:filesSha256` from the extracted image's
component paths and file hashes, and records `putgd:toolsAbsent`. FFmpeg's
compiled configure string is part of those library bytes. Adding a tool,
changing a library/configuration, source pin or version, or passing an older
SBOM without these properties stops the acceptance from matching. Regenerate an
old SBOM from its verified package; never copy scope properties into it by hand.
The repository contract also requires reassessment when an accepted component's
locked source changes, and, while an FFmpeg acceptance is active, when the
`media.json` configure list changes. The existing stable severity/fix gate stays
unchanged, and all accepted findings remain in the report with reasons and expiry.

The [#511 evidence](../../packaging/sbom/dispositions/511.json) records the omitted
RTSP demuxer and muxer behind FFmpeg 9.0.2's one Critical/High match,
CVE-2026-107696 (#1249; 7.1.5 had 29). The 9.1 build's scan (CI run 45606650620,
Grype database built 2026-11-25) matched no FFmpeg finding, so that acceptance was
retired with the move (#2047), and no FFmpeg finding is accepted.
It also resolves the reachability question for ICU 73.2 CVE-2025-5222: the
[upstream fix](https://github.com/unicode-org/icu/commit/2c667e31cfd0b6bb1923627a932fd3453a5bac77)
changes `tools/genrb/parse.cpp`, and that parser and `SRBRoot` belong to the
`genrb` executable. The audited AppImage ships only `libicudata`, `libicui18n`
and `libicuuc`; neither `genrb` nor `libicutu` is present. This acceptance applies
to those exact runtime bytes, not to the ICU source package or a system `genrb`.
No new upstream patch or ICU ABI substitution is needed for this disposition.
The ICU acceptance expires on 2027-01-21 and does not cover other CVEs.

The same evidence file records the SQLite 3.54.1 that Qt 6.12.1 embeds (#1210).
CVE-2026-119586 matches it by version alone: the bug is in the `.recover` command
of the `sqlite3` command-line shell, which is not part of the `sqlite3.c`
amalgamation Qt compiles, and the AppImage ships no `sqlite3` executable. Its
acceptance is bound to the qtbase commit and the exact `libqsqlite.so`, and
expires on 2027-03-01. Its evidence is the published `v26.1130.7495-nightly`
AppImage and its SBOM, not the #1249 package described below.

The evidence package is the development-identity AppImage of pull request
#1249 (CI run 42393675852), not a published nightly or stable draft. Each
later package must satisfy the fingerprint guards of the acceptances still in
`policy.json` (ICU and SQLite), and the exact stable draft still requires its current scan and other
release acceptance. The [remaining-findings assessment](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-24-release-blockers-511-416-419/README.md)
checks the exact source behind libtiff CVE-2026-4775 and GStreamer CVE-2025-3887.
Qt's pinned libtiff already contains all four upstream overflow corrections.
The assessed image shipped the unpatched H.265 parser. After the backport
(#2596), Grype can still report CVE-2025-3887 for both
`gstreamer1.0-plugins-bad` and `libgstreamer-plugins-bad1.0-0` because they
retain their Ubuntu versions. Check the SHA-256 of the extracted
`usr/lib/libgstcodecparsers-1.0.so.0` against
`source.backport.sha256` in `usr/share/doc/putgd/bundled-components.json` and
`putgd:backportSha256` on the library package in the SBOM. The plugin package
still loads that library. Neither match has a policy exception.

CPE matching takes NVD's version ranges literally. FFmpeg's maintenance branches
backport fixes that NVD records only against the next major, and the AppImage
builds FFmpeg with `--disable-everything` plus a short list of components, so
check an FFmpeg finding against `packaging/appimage/media.json` before acting on
it. The AWS SDK and CRT have no NVD product entries, so nothing matches them. Qt's
own security advisories mostly don't reach NVD's CPE data either: on the
`v26.1023.1058-nightly` AppImage, Qt 6.8.3 matched one medium finding per module,
while Qt had published about 23 fixes since it (#418). For Qt, the scan is a
backstop; Renovate's Qt updates, whose patch releases open at once, are the
main defence.

**Stable releases after they ship.** A stable AppImage keeps the Ubuntu packages,
Qt and FFmpeg it was built with; it gets none of the fixes published later. So
`nightly.yml`'s `stable-scan` job re-scans the latest stable release every day,
whether or not a nightly is built. It downloads that release's published SBOMs,
checks them against its `SHA256SUMS`, scans them with that day's database
(`sbom.py scan --released`, which flags and never fails), and keeps one issue
current: "Stable vYY.MDD.N: bundled components with fixed critical or high CVEs",
labelled `area: packaging` and `needs-patrick`. The issue is opened when the
first finding is flagged, and its body is replaced with each day's table after
that; close it by hand once a new stable ships or every finding is accepted.
Whether a finding calls for a new stable release is the re-release policy in
[#420](https://github.com/putgd/put.gd-desktop/issues/420). Releases
before the first with SBOMs are skipped.

To scan a published release yourself, download its SBOM and run any CycloneDX
scanner, for example
`grype sbom:putgd-VERSION-appimage.cdx.json --distro ubuntu:24.04`.
Renovate keeps the pinned components themselves current
([ci.md](ci.md#dependency-updates)).

## Version identity

Normal builds are `YY.MDD.N-dev+gHASH`, the commit's calendar version; each
commit changes their identity. An explicit clean exact tag of that commit,
`vYY.MDD.N-nightly` or `vYY.MDD.N`, produces `YY.MDD.N-nightly` or `YY.MDD.N`;
any other date or count is rejected. Dirty, missing, mismatched and
arbitrary archive release labels are rejected. [versioning.md](versioning.md)
explains package ordering and the archive provenance boundary.

Every product executable exposes `--version-json` before GUI initialization.
Package installation checks the entire embedded manifest, not only the version
string: equal-version binaries from different commits must be rejected. Module
runtime hashes and the pinned SDK/component license snapshot remain mandatory.

## Build and audit locally

Run the following steps only inside a Kubernetes build job.

Use the standard packages and SDK provisioning in [build.md](build.md). For a
fixture-free native package:

```sh
cmake --preset release -DBUILD_TESTING=OFF -DPUTGD_LAB_FIXTURE=OFF -DPUTGD_PHYSICAL_BENCHMARKS=OFF -DCMAKE_INSTALL_PREFIX=/usr -DPUTGD_RELEASE_TAG=vYY.MDD.N-nightly
cmake --build --preset release
python3 tools/releases/native.py --build build/release --format DEB --output /tmp/new-release-deb
```

Run `--format RPM` on Fedora with its matching system libraries. Never convert
a DEB into an RPM or reuse another distro's SDK binary prefix. The output must
be a new absent directory. The wrapper uses stock CPack/dpkg-deb or RPM/cpio,
then checks package ownership/modes, helper identities, licenses, SDK/module
SHA256 values and ELF resolution. RPM dependency detection excludes private
SDK SONAMEs while retaining system requirements; post-install stripping is
suppressed because it would invalidate recorded runtime digests.

Outputs include the package, extracted inventory, native-audit.json,
build-info.json, SHA256SUMS and CPack logs. [AppImage assembly](../../packaging/appimage/README.md)
uses locked official deployment tools around the same CMake install tree.
It has a separate inventory because Qt/plugins are bundled and ELF RPATHs may
change. Its receipt explicitly records desktop acceptance pending after assembly.

## GitHub build and publication

`.github/workflows/package.yml` builds and audits the six native packages and
the AppImage. CI calls it on pull requests that touch packaging, CMake, Proton
or CI inputs, on every push to `nightly`, and from the nightly and release runs
with an exact tag. Builders are ABI-separated, keep read-only permissions and
use the normal presets rather than an alternate build system.

Each package job sets `PUTGD_PACKAGE_TARGET` to its matrix name (`appimage` for the
AppImage), so the build's update check offers that same package. `native.py
--package-target` and the AppImage build check it with `putgd-cli --update-info`
([updates.md](../design/updates.md)).

Each package job stages split debug files with `tools/releases/debug_symbols.py stage`, verifying them against the installed binary build IDs, and uploads them
as separate CI artifacts. They are not downloaded for SBOMs or publication.

With a tag, `collect --installers-only` requires the six native installers and
AppImage from one clean tagged commit/tree/count/version, the seven matching
SBOMs, the exact application source export and complete AppImage source receipt.
It recalculates hashes and assigns distro-specific filenames. The AppImage's
embedded update information and `.zsync` must describe this release's bytes and
URL. The required source, SBOM and PipeWire jobs run concurrently after image
assembly; publication waits for every selected job. Nightly source CI may be
reused as documented in [CI coverage](ci.md), with its exact producer recorded.
Only the nightly `publish` job and stable `draft` job write releases. They publish
the linked source materials before exposing the installers; stable installers
remain a draft pending exact-asset acceptance.

Draft staging uses `gh release create --verify-tag`. A rerun can resume a
partial draft: existing uploaded bytes must match exactly, and only missing
assets are uploaded. Incomplete or conflicting assets and an already published
release are rejected for inspection; existing assets are never silently replaced.
For stable releases, public publication is the last step after
actual package-specific acceptance. Nightlies use the explicit automated class
described above; `--nightly` cannot publish stable tags.
The publisher compares GitHub's SHA-256 asset digests with every collected
checksum, downloading bytes when a digest is absent. It verifies the checksum
file too and rejects missing/extra assets, a different remote tag,
or assets changed during verification. GitHub does not offer an atomic lock
across verification and publication; coordinate other release writers. The
publication receipt retains verified remote asset identities:


```sh
python3 tools/releases/publish.py --tag vYY.MDD.N --directory build/publish --publish --acceptance /private/current-package-acceptance.json
```

The acceptance receipt must identify the exact tag/commit and every collected
asset checksum, with actual passed results. It is a summary of observed tests,
not a replacement for their evidence. Preserve the commands, parameters, source
and package hashes, desktop/backend versions, JUnit/logs, screenshots, operation
IDs, public byte comparisons, exact guarded cleanup and quiet-family memory
results. Never include credentials, private login input or payloads in release
artifacts, logs or review material.

## Acceptance boundary

Hosted packaging/ELF checks and saved historical live-S3 evidence replay establish their
stated contracts. They do not prove the new packages' compositor integration.
Run all tests in Kubernetes containers. Use [the harness matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md)
for the applicable rows and evidence. Require exact-file acceptance and explicit
release-owner approval before publishing stable.

AppImage format overhead is accepted as a documented exception to the native
40 MiB target. Preserve the measured strict-gate result and report the entire
family; do not count only the application or label an over-budget sample as
passing. See the measured compression tradeoff in [AppImage assembly](../../packaging/appimage/README.md).

For AppImage, include the outer launcher/mount processes in family memory and
prove GTK dialogs/fonts, persistent-image autostart, KDE permission registration
and cleanup (both the ScreenShot2 and the recorder's screencast entries), all
capture/clipboard actions, screen recording with the bundled runtime, local
archives, live S3/history and production CLI/MCP behavior. Native packages need install/upgrade/removal and
host integration checks appropriate to the target distro. Release certification
requires the current [acceptance matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md),
[release runbook](release-runbook.md) and [verification](https://github.com/putgd/test-harness/blob/trunk/docs/testing/verification.md) gates.
A prerelease must describe its observed coverage honestly, without relabeling
historical tests.

## Arch packaging addition (#1275)

The packaging implementation adds the `archlinux` native target, built against
Arch's rolling distro libraries in a pinned `archlinux:base` container. Assets
are named `putgd-VERSION-archlinux-x86_64.pkg.tar.zst`, with the same release
identity, notices, private AWS runtime, Proton source binding, split debug
artifact and package SBOM as other native builds. Nightly and stable collection
both require the Arch receipt. Clean-container package checks do not establish
Hyprland or other desktop acceptance. An unpublished AUR recipe template lives
under `packaging/aur/`; [#1279](https://github.com/putgd/put.gd-desktop/issues/1279)
tracks Patrick's publication decision.
