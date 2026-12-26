# Build

Run builds and tests in disposable Kubernetes containers. Follow the
[lab guide](https://github.com/putgd/lab/blob/main/docs/bug-checks.md) to submit a branch and
[choose a workload](https://github.com/putgd/lab/blob/main/docs/workloads.md). The commands below describe
the build environment inside the job. Leave the workstation and nodes unchanged.

Linux baseline: GCC 13, CMake 3.24+, Ninja, Qt 6.4.2+, QtKeychain 0.14.2+.
Install normal distribution development packages (Ubuntu/Mint/Debian 13):

```sh
sudo apt-get update
sudo apt-get install libtesseract-dev libleptonica-dev libzxing-dev tesseract-ocr-eng \
  build-essential git cmake ninja-build pkg-config \
  qt6-base-dev qt6-svg-dev qt6-base-dev-tools libqt6sql6-sqlite qt6-wayland-dev \
  qtkeychain-qt6-dev libxcb1-dev libxcb-keysyms1-dev libxcb-util-dev \
  libxcb-image0-dev libxcb-randr0-dev libxcb-xfixes0-dev libxcb-damage0-dev libxcb-shape0-dev libxcb-xinput-dev libxcb-xtest0-dev xvfb xauth dbus-daemon \
  libxcursor-dev libxkbcommon-dev libxkbcommon-x11-dev libcurl4-openssl-dev libssl-dev \
  zlib1g-dev libwayland-dev wayland-protocols liblayershellqtinterface-dev \
  libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev libavcodec-dev libavformat-dev \
  libavfilter-dev libavutil-dev libswscale-dev libswresample-dev
```

The last line builds the optional `putgd-record` screen-recording helper
(GStreamer >= 1.24, FFmpeg libraries >= 6.1; Fedora: `gstreamer1-devel
gstreamer1-plugins-base-devel ffmpeg-free-devel`). Without them CMake reports
`putgd-record not built` and the resident answers `recording_helper_missing`.
See [recording](../design/recording.md).

`liblayershellqtinterface-dev` (Qt 6.5+ distributions) enables the native KDE
Plasma/Wayland region selector, which Edit & upload also uses. CMake finds it
quietly; a build without it reports KDE region selection as unavailable.

X11 global shortcuts also listen to XInput2 raw key events, so they work while another client's menu holds the keyboard (#341); they need the distro XCB XInput library (`libxcb-xinput-dev`; part of `libxcb-devel` on Fedora). Generic composited X11 region capture follows root repaints through the distro XCB Damage library (`libxcb-damage0-dev`; part of `libxcb-devel` on Fedora). Linux capture helpers use the distro Xcursor development library. On Fedora, install `libXcursor-devel` alongside the normal Qt/X11 development packages. Runtime package dependencies remain distro-resolved; do not vendor Xcursor or build a replacement toolchain.

The file manager's `putgd --upload` client resolves network URIs through GIO
(`libglib2.0-dev`, `glib2-devel` on Fedora), and folder uploads deflate through
zlib (`zlib1g-dev`, `zlib-devel`). The native packages also carry the Upload
with put.gd menu plugins (#1105): Nautilus (`libnautilus-extension-dev` /
`nautilus-devel`), Caja (`libcaja-extension-dev` / `caja-devel`, plus GTK 3
headers) and Peony (`libpeony-dev`; Qt 6 on Ubuntu 26.04, while Ubuntu 24.04 and
Debian 13 also need `qtbase5-dev qtbase5-dev-tools`).
`PUTGD_NAUTILUS_PLUGIN`, `PUTGD_CAJA_PLUGIN` and `PUTGD_PEONY_PLUGIN` are `AUTO`
by default (built when pkg-config finds the headers); package builds set `ON`
(Peony `OFF` on Fedora) and the AppImage sets all three `OFF`. The plugins link
neither the file manager's library nor Qt; their symbols resolve in the file
manager. `tools/releases/install-native-deps.sh` installs all of these.

Linux packaging renders menu PNG sizes from `packaging/linux/putgd.svg` at build time with Qt SVG (`qt6-svg-dev`, or `qt6-qtsvg-devel` on Fedora). The small headless renderer is a build tool and is not installed. Native packages refresh the hicolor icon cache after installation and removal.

Build the pinned AWS SDK with its own official CMake project. The app configuration
never downloads dependencies. SDK libraries install under `build/sdk`; this is a normal
CMake dependency install prefix, not a replacement compiler or Qt distribution.
The provisioning script reads the release from `cmake/dependency-lock.json`,
verifies the source and submodule commits, then builds the official SDK.

```sh
bash tools/ci/provision-linux-sdk.sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
./build/dev/putgd
```

Every ordinary build refreshes its software version from the release base and Git
commit, including a dirty marker for local changes. `putgd --version` and
`putgd-cli --version` and `putgd-ui --version` work without a display. See [versioning](versioning.md) for
the installed build manifest, package identity, and required provenance when
building exported source archives in the desktop lab.

`cmake/dependency-lock.json` records the source commit and transitive submodule commits.
Verify these before configuring the SDK. Source hashes, rather than a floating branch,
define the dependency. Refresh the manifest deliberately when updating the SDK.
Only S3/core and their CRT dependencies are built. The SDK uses its own C++ settings;
application targets require C++20. SDK headers are isolated to the S3 adapter.

The build creates resident `putgd`, client `putgd-cli`, on-demand `putgd-ui`, and the private `putgd_s3_module` target
(`libputgd-s3.so` on Linux). Keep the app and module from the same build together.
Build-tree lookup uses its configured absolute directory. Installed applications
resolve the module under the package's private library directory; there is no
working-directory or user-configured plugin search. The module validates its
contract, source/toolchain/Qt build identity and safe-delete transport before use.
After a package update, restart a running resident before using S3; an incompatible
or missing module produces `s3_module_unavailable` with restart/reinstall guidance.

Local-only startup does not initialize or load the AWS SDK. The first provider
request starts its dedicated worker and loads the module. That worker owns SDK
initialization, requests and shutdown; the module's code remains mapped until
process exit. The official SDK runtime and module are packaged privately with
hashes in `share/putgd/aws-runtime-manifest.json`. Qt remains dynamically linked
to distribution libraries. No test checks module loading since
`s3_module_integration` was removed (#1422). The resident mapping the SDK early
would go unnoticed; an incompatible module that reaches creation crashes.

For a Linux DEB, use the normal Release preset and CPack with a standard package
umask and a fresh output directory:

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
(umask 022; cpack --config build/release/CPackConfig.cmake -G DEB -B build/release/packages-fresh)
```

Build each DEB on the release it targets. `dpkg-shlibdeps` writes the
build host's FFmpeg sonames into `Depends`, so an Ubuntu-built DEB cannot
install on Debian 13 and the reverse. The release matrix builds Ubuntu 24.04,
Ubuntu 26.04 and Debian 13 DEBs in their own containers
([release.md](release.md#formats-and-build-environments)).

Qt loads plugins by name, so neither `dpkg-shlibdeps` nor RPM's dependency
generator sees them. `packaging/linux/CMakeLists.txt` names them: the platform
and SQLite plugins, Qt Wayland, and Qt's image formats (`qt6-image-formats-plugins`,
`qt6-qtimageformats`), whose WebP plugin reads History's WebP previews (#189).
`tools/releases/native.py` refuses a DEB or RPM that does not require the
image formats package, and `tools/releases/portable_appimage.py` refuses an
AppImage without `libqgif.so`, `libqjpeg.so` and `libqwebp.so`.

Choose an absent output directory for each package attempt. CPack can otherwise
reuse staging directories created under a permissive host umask. Inspect the
actual DEB directory ownership/modes and executable hashes before installation;
package directories should be root-owned `0755`. Preserve any failed package
audit, then regenerate with CPack rather than repairing the archive manually.
Installation rewrites the S3 module's RPATH to `$ORIGIN`, so its packaged digest
can differ from the build-tree digest. Compare the packaged module against the
packaged AWS runtime manifest and record both identities separately.

A test that uses `putgd-desktop-fixture` needs a lab build configured with
`-DPUTGD_LAB_FIXTURE=ON`. Check for the fixture in that package and record the
option with the results. Production builds leave it off. A fixture build cannot
supply acceptance for a shipping package.

Release builds compile with `-g` and split each product binary's debug information
into `<binary>.debug` beside it in the build tree (`PUTGD_SPLIT_DEBUG`: `AUTO`, the
default, splits Release builds; `ON` also splits Debug builds; `OFF` never splits;
it needs `objcopy`). Packages install only the stripped binaries; the release
publishes the `.debug` files by build ID (see [diagnostics.md](../design/diagnostics.md)).
Development builds also get the test-only crash trigger (`PUTGD_CRASH_TRIGGER`,
`PUTGD_TEST_CRASH=<process>:<kind>[:<delay ms>]`); a Release build or one with
`PUTGD_RELEASE_TAG` refuses it.

Use `release`, `asan`, or `tsan` in place of `dev` for application presets. ASan/UBSan
and TSan are separate builds. The SDK is currently built in Release; sanitizer evidence
applies to application code, not an instrumented dependency. Set `-DBUILD_TESTING=OFF`
at configure time to exclude QtTest. `ctest` uses the offscreen Qt platform for shared
contract tests and a disposable Xvfb display for native X11 protocol tests. These
checks do not certify capture, clipboard ownership, or global hotkeys on a real desktop.

put.gd builds and ships for Linux only: DEB, RPM and AppImage. Native Windows
support was dropped on 2026-10-31; CI has no Windows build or MSVC provisioning.

Local bootstrap evidence (Mint 22.3, GCC 13.3, Qt 6.4.2, QtKeychain 0.14.2):
the pinned SDK compiled and installed; the Debug app and both contract tests built;
SQLite transaction rollback, keychain fallback settings, SDK lifetime, and conditional
PUT/DELETE header serialization passed. Release also built with `BUILD_TESTING=OFF`
and contains no QtTest target. ASan/UBSan contract tests passed outside the restricted
process sandbox; inside that sandbox LeakSanitizer could not inspect its own threads.
Thread-checking setup and dependency instrumentation are documented in
[thread-sanitizer.md](https://github.com/putgd/test-harness/blob/trunk/docs/testing/thread-sanitizer.md). Current observed results are recorded
in [verification.md](https://github.com/putgd/test-harness/blob/trunk/docs/testing/verification.md).
The S3 integration tests use an isolated local HTTP fixture with synthetic keys;
keychain tests use an isolated D-Bus protocol peer or an unavailable service.
They do not contact AWS or read the user's secret store. The four hosted jobs
passed for main `b1ed4ae6c2128ad189889b61c18798994ebf210c` in
[Build run 38438946727](https://github.com/putgd/put.gd-desktop/actions/runs/38438946727):
That historical run built and tested Ubuntu 24.04/26.04 and established shared
compile success on Windows/macOS only. It predates the Linux-only CI policy;
those compile jobs are retired. These results do not certify native desktop behavior.

U1 changes build configuration and introduces the skeleton. No prior implementation or
tests existed. Replacement evidence is the actual dependency compile/link and runtime
contract tests above; the first app configure failed as expected before SDK provisioning.

The Linux resident uses Unix-domain sockets through Qt Core notifications. Qt
Network remains a build dependency for the CLI, compatibility tests and lazy S3
module; non-Linux builds retain Qt local sockets. The native IPC contracts join
the ordinary `ctest --preset dev` run and its existing CI JUnit artifact. For container
measurements, use the [acceptance matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md)
and report any missing observer as a gap. The [earlier measurement record](../history/testing-memory.md)
describes the retired physical workload.
Headless CI alone cannot prove desktop memory usage.

Proton-enabled Linux x86-64 builds additionally provision the private runtime:

```sh
python3 tools/proton/provision_runtime.py
cmake --preset dev -DPUTGD_BUNDLE_PROTON=ON
cmake --build --preset dev
ctest --preset dev
```

Use the same bundle option with Release when packaging. Provisioning is explicit;
CMake does not fetch it. Users receive the executable in the package and need no
separate CLI/runtime installation. See [Proton Drive](../user/proton-drive.md) for the
account, sharing, unsupported deletion and current acceptance limits.

## Arch Linux native package

Build in a disposable `archlinux:base` container, using distro Qt dynamically.
As root run `bash tools/releases/install-native-deps.sh`, then create an
unprivileged builder owning the full Git checkout. As that user run
`RELEASE_TAG=vYY.MDD.N-nightly bash tools/releases/build-arch.sh` (omit
RELEASE_TAG for development). The script verifies the pinned official AWS SDK,
provisions Proton, uses the Release CMake install and `packaging/arch/PKGBUILD`,
and preserves native runtime hashes by disabling makepkg stripping.

`tools/releases/arch.py` derives pkgver from the compiled CalVer identity:
`26.1107.4000-nightly` becomes `26.1107.4000nightly-1`; the numeric final
release sorts after its alphabetic nightly suffix in libalpm. No epoch or
manual application version bump is used. The installed build-info retains the
original version. Packages include recording, LayerShellQt, Nautilus/Caja
plugins and Nemo/Dolphin/Thunar actions. Peony has no official Arch package.
`gst-plugin-va` is an optional dependency for hardware (VA-API) recording
encoders, as the DEB recommends `gstreamer1.0-vaapi`; Omarchy installs none.

CI downloads the package artifact in a separate clean Arch container and runs
`bash tools/releases/smoke-arch.sh PACKAGE.pkg.tar.zst` to install dependencies,
check payload and linkage, start the resident offscreen, and uninstall. This
establishes package behavior; compositor acceptance remains separate.
