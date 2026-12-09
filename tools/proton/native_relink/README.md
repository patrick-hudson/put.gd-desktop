# Bun 1.4.5 native modification/relink replay

These steps stage the current Bun 1.4.5 source packet and relink the current
helper. The Bun 1.4.4 replay is historical: to repeat it, run the same steps from
a checkout of `fe463abedd8f3ab5e7d9b799ce71a00f7cdca199`, the last commit whose
`../notices/SOURCES.json`, `../runtime-lock.json` and helper overlay describe
Bun 1.4.4.

Run on d69 or another authorized builder, using a new private directory. This
adapts the published 1.4.2 supplement to the current source packet. The original
sealed packets and historical receipts remain unchanged. No account, keychain,
Proton session, user payload, host directory mount or Docker socket enters the
build container. Marked executables are proof artifacts only.

Download and verify the transport from
[the current Bun 1.4.5 source release](https://github.com/patrick-hudson/put.gd-desktop/releases/tag/proton-sources-0.25.0-crypto2.2.0-bun1.4.5).
Join the two parts in numeric order and verify the combined archive and all six
packets against `../notices/SOURCES.json`. Obtain the official bootstrap Bun
executable identified in `../runtime-lock.json`.

```sh
python3 tools/proton/native_relink/prepare.py \
  --assets /absolute/path/to/verified/packets \
  --bootstrap /absolute/path/to/official/bun \
  --output /absolute/new/private/replay
```

`prepare.py` verifies all three selected packet hashes and the bootstrap hash
before creating its output. The stage contains the current Bun/helper source
packets, the unchanged historical supplement's portable fixtures, and these
current build/marker/proof scripts. The image installs version-pinned LLVM
23.1.5 distro packages and four checksum-pinned Rust nightly 2026-09-15
components inside the disposable environment. No host compiler is installed.
LLVM 23.1.5 satisfies upstream's 23.1.x toolchain range. Supporting distro
packages are recorded; this is not a hermetic distro snapshot.
Upstream probes an optional `bun-ninja` download. In the network-disabled
container that probe fails and the build uses distro Ninja; preserve that log
instead of treating the probe as a successful download or enabling the network.

Before creating the container, check the resolved Docker endpoint's Unix socket
length. The default endpoint resolves to `/run/docker.sock` (16 UTF-8 bytes);
Linux's limit is 107 bytes. This proof creates no put.gd session socket.

```sh
cd /absolute/new/private/replay
docker build --tag putgd-bun145-proof:replay image > image-build.log 2>&1
docker create --name putgd-bun145-proof --user ubuntu --init --network none \
  --cpus 2 --memory 12g --memory-swap 12g --pids-limit 2048 \
  --cap-drop ALL --security-opt no-new-privileges putgd-bun145-proof:replay
tar --owner=1000 --group=1000 --numeric-owner -cf - -C stage . |
  docker cp -a - putgd-bun145-proof:/p3
docker start putgd-bun145-proof
docker exec putgd-bun145-proof nice -n 10 python3 /p3/run_build.py > native-driver.log 2>&1
docker exec putgd-bun145-proof nice -n 10 python3 /p3/run_helper_proof.py > helper-proof.log 2>&1
```

The named `ubuntu` user has UID/GID 1000. On d69, `docker cp -a` rejects a
container configured with the numeric `1000:1000` user before staging; the named
user avoids that Docker lookup failure without changing build privilege.

The 2026-10-31 Bun 1.4.4 run on d69 began with two C/C++ jobs. Once d69's other heavy jobs finished,
both Ninja processes were intentionally interrupted, their logs retained, and
the same prepared tree resumed with `resume_build.py` and four CPUs/C/C++ jobs.
Rust retained two jobs and the container retained its 12 GiB/no-swap limit.
The resume script never assembles source or reapplies the marker patch. A fresh
recipient replay can simply leave the initial two-job build running to completion.

The preflight checks direct compiler identities and the preferred standard
library's `Cargo.lock`. Cargo must report its exact submodule commit
`7941be6fb416b4cd9666aef7b858dfea25587a8c`, rather than the Rust repository commit.
`rust-cargo-submodule.json` retains the upstream identity response.

The offline build restores the pinned sources and native patches, verifies and
merges Rust's vendored standard-library inputs, and builds local JavaScriptCore
with system ICU. The proof patch modifies Bun's Rust revision handler,
JavaScriptCore C++ and TinyCC C. The revision handler calls both linked native
marker functions. The proof then requires the markers and actual TinyCC
compilation/execution from both the source-built Bun and the helper compiled
with its explicit `--compile-executable-path`. It also runs the current helper
tests, compiled no-account protocol checks, complete stdout-drain regression,
and the historical portable Argon/OpenPGP interoperability fixture.

Preserve `/p3/proof`, `/p3/logs`, `/p3/phase.json`, actual compiler and distro
package identities, image/container inspection, failed attempts and commands
before removing the disposable container. Hash the exported evidence and retain
the proof executables privately on the builder. Source modification/relinking
does not establish native byte identity, live Proton behavior, resources,
desktop acceptance, or stable-release acceptance.


The 2026-10-31 d69 run passed for production helper
`9fd4d72f86352cfcf2c8b6ba1db4102ed6f7b22660077698c700989e9fda8586`.
See [the execution receipt](evidence/native-proof.json),
[its prerequisite installer audit](evidence/ci-before-native.json) and
[the replay input comparison](evidence/recipe-validation.json).
The native executable reports `--version` 1.4.4 and upstream release-local
`--revision` metadata `1.4.4-canary.1+38afee6c8`, alongside the three executed
source markers. Its exact source commit is the pinned Bun 1.4.4 commit; this
proof does not substitute that marked native executable for the production Bun.


## Bun 1.4.5 run for helper 51b50c9c (#2459)

On 2026-12-08 the run below was repeated for helper `51b50c9c` (#2459's reads
beside other requests and the exit wait for a token refresh) in the same
Toolbx, with the same toolchain and steps. The transport
`proton-sources-0.25.0-crypto2.2.0-bun1.4.5` was downloaded again from the
release's public URLs, and both parts, the combined archive and all six packets
matched `../notices/SOURCES.json`. Bun built fresh from source in about 14
minutes, with four C/C++ jobs and two Rust jobs and no resume. The compilers and
the marker patch match the 148d4c62 run byte for byte. The source-built Bun
reports the same `--version` and `--revision`, alongside the three markers. The
helper relinked from the current overlay calls both native markers and compiles
and runs TinyCC code. The run passed 104 helper tests (963 assertions), 12
compiled stdio cases, 3 session cases, the 1,048,337-byte stdout drain and the
modified Argon/OpenPGP fixture. See [the receipt](evidence/native-proof-51b50c9c.json).
Its archive is kept on aurora, and the superseded 148d4c62 archive is retired
(#1504); see [retention.json](evidence/retention.json).

## Bun 1.4.5 run for helper 148d4c62 (#592, #2378)

This run's raw proof archive is retired: it is deleted from aurora once the
51b50c9c receipt is bound (#1504). Its committed receipt stays.

On 2026-12-08 the run below was repeated for helper `148d4c62` (#2378's SDK
0.25.0 and ky 2.2.0 update) in the same Toolbx, with the same toolchain and
steps. The transport `proton-sources-0.25.0-crypto2.2.0-bun1.4.5` was
downloaded again from the release's public URLs, and both parts, the combined
archive and all six packets matched `../notices/SOURCES.json`. Bun built fresh
from source in about 12 minutes, with four C/C++ jobs and two Rust jobs and no
resume. The compilers and the marker patch match the 6ad0fbc0 and 7fc568ce runs
byte for byte. The source-built Bun reports the same `--version` and
`--revision`, alongside the three markers. The helper relinked from the current
overlay calls both native markers and compiles and runs TinyCC code. The run
passed 79 helper tests (617 assertions), 12 compiled stdio cases, 3 session
cases, the 1,048,337-byte stdout drain and the modified Argon/OpenPGP fixture.
See [the receipt](evidence/native-proof-148d4c62.json).

## Bun 1.4.5 run for helper 6ad0fbc0 (#2317)

This run's raw proof archive is retired: it is deleted from aurora once the
148d4c62 receipt is bound (#1504). Its committed receipt stays.

On 2026-12-03 the run below was repeated for helper `6ad0fbc0` (#2314's link
password fix) in the same Toolbx, with the same toolchain and steps. The transport
was downloaded again from the release's public URLs, and both parts, the
combined archive and all six packets matched `../notices/SOURCES.json`. Bun built
from source in about 12 minutes, with four C/C++ jobs and two Rust jobs and no
resume. The compilers, the source packets and the marker patch match the
7fc568ce run byte for byte. The source-built Bun reports the same `--version`
and `--revision`, alongside the three markers. The helper relinked from the
current overlay calls both native markers and compiles and runs TinyCC code. The
run passed 79 helper tests (610 assertions), 12 compiled stdio cases, 3 session
cases, the 1,048,337-byte stdout drain and the modified Argon/OpenPGP fixture.
See [the receipt](evidence/native-proof-6ad0fbc0.json).

## Bun 1.4.5 run for helper 7fc568ce (#2024)

This run's raw proof archive is retired: it is deleted from aurora once the
6ad0fbc0 receipt is bound (#1504). Its committed receipt stays.

On 2026-11-25 the recipe ran on aurora-amd in the `putgd-build` Toolbx, the same
environment as the #1399 run, instead of the Docker image. Fedora's clang/lld
23.1.5 replace the image's LLVM 23.1.5 packages, the four checksum-pinned Rust
nightly 2026-09-15 components install into a private prefix, and `/p3` is a
Toolbx-local symlink to the stage. Proxy variables point at a closed local port
to keep the build offline, so the optional `bun-ninja` probe fails as above. The
build ran once with four C/C++ jobs and two Rust jobs; no resume was needed.
The helper proof uses a canonical private `TMPDIR`, because the helper rejects a
data directory reached through the `/p3` symlink.

The source-built Bun reports `--version` 1.4.5 and `--revision` metadata
`1.4.5-canary.1+a7733435c` alongside the three markers. The marker patch is
byte-identical to the Bun 1.4.4 one. The helper compiled from the current overlay
with `--compile-executable-path` calls both native markers and compiles and runs
TinyCC code. The run passed 77 helper tests, 12 compiled stdio cases, 3 session
cases, the 1,048,337-byte stdout drain and the modified Argon/OpenPGP fixture.
See [the receipt](evidence/native-proof-7fc568ce.json).

Helper proof commands default to a 300-second deadline each, configurable with
`PUTGD_PROTON_PROOF_TIMEOUT_SECONDS`. A timeout fails with the command stage and
writes `proof/command-timeout.json`; it cannot produce a successful receipt.
Each command owns a separate process group, which is killed on timeout so the
smoke driver's compiled helper exits too. The binary stdout fixture uses the
same configured deadline and keeps stderr separate for its empty-stderr check.
Its stdout remains pipe-backed and is drained with `communicate`, preserving
the large-output backpressure regression before its bytes are written to a log.
The long native source build uses its separate build driver.

The first [bounded-command replay](evidence/bounded-replay.json) records the
initial deadline wrapper against the retained source-built runtime. It passes the same
suite and reproduces all three recorded primary proof executable hashes; the original complete
native build and its receipts remain unchanged.
The [process-group replay](evidence/bounded-process-group-replay.json) records
the intermediate runner and its configured deadline. Its file-backed stdout
diagnostic is superseded by the [pipe-backed replay](evidence/pipe-backed-replay.json),
which verifies the final runner and the complete large-output pipe regression.

## Running desktop/resource acceptance (P6) again

From 2026-12-08 the application keeps a session's Proton helper for 90 seconds
after the last Proton action (`ProtonProvider::KeptHelperMs`, see "the session"
in [../README.md](../README.md)). A P6 idle window that begins inside that time
sees a second process and fails its one-process and no-helper gates although
nothing is wrong. On every host, after the last Proton case and the normal UI
exit and before the 180-second settle, run the wait as its own step against
the same resident:

    python3 tests/performance/wait_proton_helpers.py --cli /usr/bin/putgd-cli \
        --socket SOCKET --pid RESIDENT_PID --output RUN/kept-helper-wait.json

It reads the resident's `diagnostics` until `storage["proton-drive"]` reports
`keptHelpers` 0 and `activeHelpers` 0 and no `putgd-proton-runtime` process of
the user is left, and fails after 120 seconds (the keep plus a margin) with a
message naming what is still there. On failure the run stops: do not start the
settle or the windows, and never kill the helper to get past it (a helper
killed while it refreshes the account's session loses the account). Count the
180-second settle from when the wait passes, so the wait's own `diagnostics`
call is not inside a window. Keep its JSON with the run and record in the
receipt how long it waited and `heldWhileWaiting` (the kept helper's peak RSS
and PSS): that is what put.gd holds right after an upload, reported beside the
idle windows rather than counted in them. When the last Proton action is a
History revoke, as in the drivers' revoke-all, the helper ends with it, so the
wait finds none and `heldWhileWaiting` is 0. A driver that cannot run it waits at
least 95 seconds after the last Proton action instead, and says so in its
receipt. The observer `tests/performance/bench_ui_process.py`, the saved
evidence and `evidence/p6/replay.py` stay as they are, as do the windows' gates
(one process, no helper, 40 MiB RSS and PSS, CPU below 0.5% of one core, no
swap, at least 300 seconds).

Before taking the quiet lease for the wait, the settle and the windows, check
that the one-minute load is below 1, that no compiler, build tool or test
runner (`cc1plus`, `clang`, `gcc`, `rustc`, `cmake`, `ninja`, `ctest`) is running
and that no put.gd process other than the resident is there (the evidence
record's `drivers/pre_quiet.py`). Wait for that, checking again every 30
seconds for up to 6 minutes, with the resident left running: put.gd's own
just-finished functional run keeps the load above 1 for about a minute. A lease
stops only work that starts after it, not a build already running.

The P6 drivers of record are not in this repository: #2025's
`drivers/proton_accept.py` and `drivers/idle.py` (evidence record
`2026-11-25-proton-helper-7fc568ce`), whose method #2322 and #2378 reused;
#2459's copies, with the changes below, are in the evidence record
`2026-12-08-proton-helper-51b50c9c`. Two of their checks assume the helper ends
with its operation and need this change before they run against a build that
keeps helpers:

- `proton_accept.py` passes an upload case only when `helpers_gone(15)` finds
  no `putgd-proton-runtime` process within 15 seconds of the operation's end.
  After an upload the helper is now kept, so that case fails. After an upload,
  check instead that within 15 seconds `activeHelpers` is 0 and every
  `putgd-proton-runtime` process left is counted in `keptHelpers` (at most one
  per account), and record `keptHelpers`. Keep the 15-second check after a
  History action (share, inspect, revoke) and a setup action: those take the
  kept helper, or end it first, and it ends with them. After a cancel during
  the countdown or the region choice, make the same kept-helper check, not "no
  helper": the cancel hands an earlier upload's kept helper back to be kept, and
  it can stay for 90 seconds. The driver's `providerDiagnostics` reads
  `diagnostics.providers`, which does not exist; the provider's counts are
  under `diagnostics.storage["proton-drive"]`.
- `idle.py` starts its windows 180 seconds after the UI exit, which follows the
  last Proton case, so it already waits a kept helper out by time alone. Run
  the wait above before that settle anyway, so a helper that is still kept, for
  whatever reason, stops the run with its cause instead of failing a window.

## Historical desktop/resource acceptance (helper 9fd4d72f)

This section and its receipt describe an earlier helper, not the current helper
`51b50c9c`. The current desktop/resource and package acceptance (P6) for `51b50c9c`
is [desktop-resource-51b50c9c.json](evidence/desktop-resource-51b50c9c.json) (#2459),
bound in `../notices/SOURCES.json`. The P6 receipts of helper `148d4c62`
([desktop-resource-148d4c62.json](evidence/desktop-resource-148d4c62.json), #592,
#2378) and earlier helpers are history.

The [receipt](evidence/desktop-resource-current.json) records live Proton
upload, share-link inspection and revocation on Cinnamon/X11 (m74),
GNOME/Wayland (d69) and KDE/Wayland (k72), followed by two 301-second idle
observations on each same used resident. All RSS, CPU, swap and helper gates
passed. Guests installed the prebuilt #1080 head CI DEBs; the receipt distinguishes
the producer head from the actual compiled CI merge identity.

The tested installers retain their original pending catalog bytes. Acceptance is
bound externally to helper `9fd4d72f86352cfcf2c8b6ba1db4102ed6f7b22660077698c700989e9fda8586`
and the complete source pins. This update changes acceptance metadata without
relabeling the tested package bytes. Guest observations do not establish physical
hardware performance or full application feature/release acceptance.

The allowlisted numeric packet is `evidence/p6/measurements.tar.gz`. Verify its
SHA-256 against the receipt, extract it into a new private directory, then replay
each desktop with `python3 tools/proton/native_relink/evidence/p6/replay.py EXTRACTED/cinnamon` (also
`gnome` and `kde`). The original frozen observer, complementary scan and workload
controls accompany those numeric records. Complete private archives, original
failures, visual witnesses, baton checks and guarded overlay retirement receipts
remain indexed on the builders.
