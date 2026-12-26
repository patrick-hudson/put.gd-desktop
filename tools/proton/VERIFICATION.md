# Helper 47e0c9c7: upload stall and finalizing deadlines (#3982), gates open

For `upload` only, both the helper and `ProtonProvider` now count the stall
limit (`max(requestTimeoutMs, 300000)` ms) from the last strictly increasing
`bytesTransferred` (high-water mark, because pinned SDK `StreamUploader.uploadBlock`
retries `TimeoutError` and `404` without checking `MAX_BLOCK_UPLOAD_RETRIES`),
and switch once to the finalizing limit (`max(requestTimeoutMs, 300000)` ms)
when the SDK sends its revision commit (`PUT /drive/v2/volumes/:v/files/:f/revisions/:r`),
emitting `phase:"finalizing"`. The 5-minute floor covers up to 5 concurrent
4 MiB whole-block uploads on a ~1 Mbit/s uplink (~170 s before the first block
reports, because `HTTPClient.fetchBlob` does not stream upload progress) and the
SDK's commit plus `isRevisionUploaded` retry budget (~184 s worst case). All
other requests keep their configured whole-request deadline.

This made the helper
`47e0c9c74cf0f5a41d056012e72ba93797c04feeb4793145f1f00165715cfd0a`, which keeps
the native relink and P6 gates open in `notices/SOURCES.json`. Offline tests
only (114 Bun tests / 1,038 assertions, 12 stdio cases, 3 session cases,
1,048,337-byte stdout regression, `audit_redistribution.py`, `proton_transport`,
`proton_contract`, and `contracts.py proton`/`release` on `nixos66`); live
account proof over a slowed-down connection remains open.

# Helper 0e89e88c: a removed destination's login (#3151), gates open

`forgetCredentials` ends put.gd's session at Proton and deletes the login and the
link password from the keychain. It made the helper
`0e89e88c536c9260544ea22779ad2a5631066a2647892422a011a7f204c1cf72`, which
reopened the native relink and P6 gates; both are listed in
`notices/SOURCES.json` and have not run for this helper.

The compiled helper ran against a private gnome-keyring with made-up entries and
no network: the login and its link password went, another login stayed, and a
missing login and a locked keyring were both reported as no session, which the
application then tells apart. The sign-out itself (`DELETE /auth/v4?Child=1`) is
tested against made-up answers only. Whether Proton accepts it for this kind of
session is still to be checked with a login made for that, never the shared lab
login, which the call would end.

# Helper 51b50c9c: native relink and P6 (#2459)

#2459's helper changes (reads joining the first connection choice, the read
beside the link and the wait for a token refresh before exit, at the end of this
file) made the helper
`51b50c9c8f4a6edc6952ba697ba44a449024a7ff3b09d0386d6b2b67b0acf09c`, which
reopened the native relink and P6 gates. Both ran again on 2026-12-08, and
`notices/SOURCES.json` then had no open gate.

**Native relink.** On aurora-amd's `putgd-build` Toolbx, at head `367a73c49`,
from 21:46 to 22:08 UTC (15:46 to 16:08 US Central). The transport
`proton-sources-0.25.0-crypto2.2.0-bun1.4.5` was downloaded again from the
release's public URLs, and both parts, the joined archive and all six packets
matched `SOURCES.json`. Bun 1.4.5 then built fresh from source (`-j4`, two Rust
jobs, no resume) with the JavaScriptCore, TinyCC and Bun Rust marker patches:
the compilation took 13 minutes 54 seconds and the whole native driver 14
minutes 36 seconds (11 minutes 50 seconds for 148d4c62). The compilers and the
marker patch (`0b6cf36d…`) match the 148d4c62 run byte for byte. The helper
relinked from the current overlay with `--compile-executable-path` ran those
markers and compiled and ran TinyCC code. It passed 104 helper tests (963
assertions), 12 compiled stdio cases, 3 session cases, the full 1,048,337-byte
stdout regression and the modified Argon/OpenPGP fixture. No account or service
was used. The production helper is unchanged, and native byte identity is not
claimed: the source-built Bun (`3a405012…`) and the proof helper (`f3d0f17d…`)
differ from the 148d4c62 run's. The receipt is
`native_relink/evidence/native-proof-51b50c9c.json`. Its archive
(`proton-native-relink-51b5`, 88 members, verified by full readback) is kept on
aurora. The superseded 148d4c62 archive (`proton-native-relink-148d`) is retired
and is to be deleted after this pull request merges; it has not been deleted yet
(#1504, `native_relink/evidence/retention.json`).

**Desktop/resource and package acceptance (P6).** From 22:00 to 23:12 UTC
(16:00 to 17:12 US Central). The packages are this pull request's CI packages,
from CI run 48168289282 (`pull_request`, attempt 1), built from GitHub's test
merge `b51d948a8` of `367a73c49` into nightly `c4652cbba`. They are not a build
of the head alone and not a published nightly: their build identity is
`26.1208.8371-dev+gb51d948a89c0`. They were installed on the physical Cinnamon
X11 (m74), GNOME Wayland (f44, with the AppIndicator tray and `putgd@put.gd`
version 28 active) and Plasma Wayland (k72) desktops, each under its desktop
lock, Proton lock and quiet lease. The method is #2380's, including
`link-password`, with the changes the kept helper needs (see "Running
desktop/resource acceptance (P6) again" in `native_relink/README.md`): after an
upload or a cancel, within 15 seconds `activeHelpers` is 0 and every helper
process left is counted in `keptHelpers` (at most one); the kept-helper wait
runs after the UI exit, before the 180-second settle; and every live link met
during revoke-all was checked for HTTP 200, not only the first.

| Host | Functional | Idle window 1 / 2 (resident RSS, CPU of one core) | Active |
| --- | --- | --- | --- |
| m74 | 27/27 | 10.7 MiB, 0.003% / 10.7 MiB, 0.007% | 4/4 |
| f44 | 23/23 | 19.9 MiB, 0.000% / 19.9 MiB, 0.007% | 4/4 |
| k72 | 27/27 | 10.8 MiB, 0.007% / 10.8 MiB, 0.010% | 4/4 |

Each host checked the installed helper was `51b50c9c…` before it started. It
then passed a normal UI exit (code 0), the kept-helper wait, a 180-second
settle and two quiet idle windows of at least 300 seconds (one process, no swap,
no helper, host load below 1). On m74 the first idle window was rejected for
host load (peak 1.57, source not found; its resource gates passed) and the next
two passed; the driver allows up to four windows to get two clean ones.
`audit_assets.py --proton-ci` passed for all seven CI installers, each carrying
helper `51b50c9c…` with Bun 1.4.5 and SDK `js@0.25.0`. It ran on d69 from a
`git archive` of `367a73c49`; a wrapper answered only the auditor's
`git rev-parse HEAD` with that archive's verified commit. After each run, putgd
was put back at the host repository's newest package (`26.1208.8361~nightly`).
The receipt is `native_relink/evidence/desktop-resource-51b50c9c.json`, with
`native_relink/evidence/installers-51b50c9c.json` and the evidence record
`2026-12-08-proton-helper-51b50c9c` (put.gd-evidence `9dc8a914`).

Attempts that stopped, none for a product failure:

- The first attempt on every host (`p10m1`, `p10f1`, `p10k1`) stopped after
  cancels that worked: the old driver's check wanted no helper 40 seconds after
  a cancel, but a cancel hands an earlier upload's kept helper back to be kept.
  The reruns check that `activeHelpers` is 0 and at most one helper is kept.
- k72 `p10k2` stopped once: another campaign's build, already running when the
  quiet lease was taken, kept the load above 1. The attempt of record is
  `p10k4`/`p10k5`.
- f44 stopped twice for other sessions' work: other tests' processes overlapped
  `p10f2`'s idle window (11 of 1,404 samples), and a build held the load at 6.6
  when `p10f4` checked before its quiet lease. Once (`p10f6`), the harness's own
  pre-check ended the run while the load from put.gd's own just-finished
  functional run was still settling (1.85; 0.32 two minutes later); that check
  now waits. The attempt of record is `p10f8`/`p10f9`.
- m74's attempt of record is `p10m2`/`p10m3`.

Across all attempts 201 links were made and all 201 were revoked (m74 44, f44
92, k72 65).

Not claimed: a stable release's acceptance, or what a kept helper holds right
after an upload. On every host the last Proton action before the UI exit was a
History revoke, which ends the helper with it, so the kept-helper wait found
none (`heldWhileWaiting` 0); a planned extra 90-second observation after an
upload was dropped before it ran. The installed packages keep their build-time
catalog (`38341717…`) with its pending flags; acceptance is bound here, outside
the tested bytes.

# Kept helper between operations (2026-12-08, helper unchanged)

The application now keeps a session's helper for 90 seconds after its last
operation (`ProtonProvider::KeptHelperMs`, boot clock) instead of ending it; with
the sensitive text check on, an upload to Proton Drive is warmed when it is
invoked, not at enqueue. That change left the helper binary alone: it was made
and tested with `148d4c62…` and reopened none of its gates (the native relink
proof and the desktop acceptance of helper 148d4c62 below). The next helper
was `51b50c9c…`, from the helper changes at the end of this file; its native
relink and P6 gates passed on 2026-12-08 (its section above). The application's
lifecycle for the helper has changed, the tests below are synthetic, and live
account checks are a separate run. These rules are what the tests below hold the transport to:

- every use of a kept helper follows a `warm` request written to it after it was
  last kept, answered exactly `{"ok":true,"result":{}}`; a kept helper that said
  anything else is written nothing and killed;
- each warm-up's answer is due 2.5 seconds (`KeptWarmMs`; 30 for a helper
  started ahead) after the warm-up was written: that is the longest a request
  waits for an outstanding answer, counted from the write, not from when the
  request looks; an answer already there when the request looks is accepted
  whenever it arrived;
- a kept helper whose warm-up is late is closed, given 3 seconds
  (`KeptGraceMs`) to end by itself, and killed only then; its replacement starts
  only once it has gone;
- a request waits for this provider's retiring helpers of that account before it
  starts its own, and a retirement it waits on is killed once 3 seconds have
  passed since its input closed. The wait is given up on cancel or stop and lasts
  at most the request's deadline or 8 seconds, whichever is longer
  (`awaitRetired`); past that the request goes on to the account lock, which can
  still report `proton_account_busy`. In the ordinary case it does not. Another
  process (a second resident, `proton_latency_probe`) can still get
  `proton_account_busy` while a helper is kept;
- a request never reports `proton_account_busy`, and never starts a helper,
  while this provider has a helper for that account waiting: after its wait for
  retiring helpers, and again when the account lock is busy, it looks for one
  (an action invoked meanwhile may have started one ahead) and takes it as any
  waiting helper is taken. With none there after a busy lock it waits for this
  provider's retiring helpers once more and makes one more start; only a second
  busy lock is reported. At most two starts;
- a helper that took more than 2.5 seconds (`KeptSlowMs`) to answer a name
  check, link request, `stat` or `reconcile` sent through a session is neither
  kept nor passed on: it is retired when that session ends, and the next action,
  or an operation already waiting for the account, starts its own once it has
  gone. An upload, a warm-up and a helper's first answer do not count.

**The grace is residual risk, not a proof.** A helper still refreshing the
account's session when the grace ends, with Proton having accepted the refresh
and the new token not yet saved, is killed, and the account must be
reconnected. The second review rated this a blocker. It is accepted as residual
risk because:

- it needs a refresh that is under way at that warm-up, takes longer than 5.5
  seconds from the warm-up's write (2.5 seconds plus the grace), and is accepted
  by Proton inside the last moments before the kill;
- the same hazard already exists at 597cde259 wherever a helper is killed: a
  cancelled upload, a passed request deadline, a late first warm-up at 30
  seconds, and quitting;
- waiting the full cooperative 30 seconds instead would make every upload after
  a silently dead connection wait that long.

The same three-second grace also applies, with no 2.5-second warm-up wait
before it, when a request waits on one of the provider's own retiring helpers
that is not a late re-warm: a helper started ahead that its action never used,
and a kept helper that had just expired. Before this campaign that request
reported `proton_account_busy` after two seconds instead. A helper retired for
being slow is closed when its session ends, after a clean answer and with no
request outstanding.

Two related paths the review listed also kill at once, unchanged in kind from
before this campaign: a request cancelled while it waits for a warm-up answer,
and a helper that has spoken out of turn.

Hardening notes from the second review left as they are:

- `anticipate` destroys a helper that spoke on the invoking thread: it is
  SIGKILLed first, and a SIGKILLed process is reaped in about a millisecond.
- No test forces the watcher-registration gap of the first review's finding 6;
  it is covered by reading the code and by the loops below.

See "the session" in [README.md](README.md).

These are synthetic tests: the transport against the Python peer in
`tests/fixtures/proton_transport.py`, no SDK and no Proton account. The live
run is recorded after them.

Tested on m74 (Linux Mint 22.3, Qt 6.4.2, dev preset, SDK 1.11.945):
`proton_transport` (32 cases with init and cleanup; 13 new rows replace the
one History row they generalize), `proton_contract`, `operations_contract` (six
rows for the warm-up with the text check, three of them new: an encrypt check
not passed, a private upload, a profile with Encrypted links on) and the full
`ctest --preset dev`. On the previous provider (b89e9e0dd) 12 of the 13 new
transport rows failed; the two-account row passes there too, as does the new
kept check in `twoOperationsInvokedTogetherShareOneHelperWhicheverRunsFirst`. On
the code before the invoke-time warm-up, the "cannot encrypt" and "private
upload" rows failed. The new and changed transport cases passed 200 of 200 runs
in a loop and 50 of 50 pinned to one CPU beside a busy loop.

The slow rule (`KeptSlowMs`, above) was tested on aurora-amd's `putgd-build`
Toolbx (Fedora 45, Qt 6.11.2, dev preset, SDK 1.11.945): `proton_transport` (38
cases with init and cleanup; six new rows, the synthetic peer answering one
named method late), `proton_contract`, `operations_contract`,
`edit_operations_integration`, the full `ctest --preset dev` (182 of 182 passed)
and the CI contract groups (release, proton, lab, observer, evidence, surface).
On the previous provider (f4d1a26c2, its header given only the new test-time
parameter) the three rows that hold the rule failed: a slow share and a slow
name check were kept, and a slow helper was handed to the operation waiting for
the account. The three rows that hold what it leaves alone (a slow upload, a
share just under the threshold, a new helper's slow first answer) pass there
too; the slow-upload and first-answer rows failed against a provider that
counted uploads and first answers. The six rows passed 200 of 200 runs in a
loop and 50 of 50 pinned to one CPU beside a busy loop.

**A request never finds the account busy while a helper of its own waits.**
Review of 4522a2e9a found this ordering: an operation's helper is retired for
being slow instead of passed to the operation waiting for the account; that
operation's request waits for it to end; once it has, another action is
invoked and starts a helper ahead, which takes the account's lock; the waiting
request then went straight to `start()`, waited two seconds for that lock and
reported `proton_account_busy`, with a good helper of the same provider in the
waiting set. The same ordering followed any wait for a retiring helper (a late
re-warm, an expired kept helper). The request now looks in the waiting set
again after its wait and after a busy lock, and makes a second start after a
second wait (the rule above). Tested on aurora-amd's `putgd-build` Toolbx
(Fedora 45, Qt 6.11.2, dev preset): `proton_transport` (45 cases with init and
cleanup; seven new rows, a test-only hook on the request's thread where its wait
ends and just before it starts a helper, and the synthetic peer able to delay
its exit after its input closes), `proton_contract`, `operations_contract`,
`edit_operations_integration` and the full `ctest --preset dev` (182 of 182
passed); the CI contract groups (proton, lab, observer, evidence, release,
surface) passed on k72. The three rows for the ordering (an action invoked when
the wait ends, one invoked just before the start, one invoked and ended unused
before the start) each failed with `proton_account_busy` on 400bb8810 given only
the hook; with the fix the request takes the helper started ahead, or waits for
the unused one and starts its own, and a watcher polling every 2 ms saw at most
one helper of the account running. A request waiting on a retirement that is
cancelled, or whose provider shuts down, returns cancelled within 0.5 seconds,
starts nothing and no longer hurries the retiring helper (two rows; they pass on
400bb8810 too). With the account's lock held from outside, an upload reports
`proton_account_busy` after two lock waits, about 4.0 seconds with Qt 6.11. New
rows for a slow `stat` and a slow `reconcile` each fail when those two methods
are taken out of the slow rule. The new rows passed 200 of 200 runs in a loop,
100 on aurora-amd and 100 on m74 (Linux Mint 22.3, Qt 6.4.2, the test target
rebuilt from the same sources), and 50 of 50 on m74 pinned to one CPU beside a
busy loop.

**Live resident run (2026-12-08, d69).** Debian 13, native Plasma Wayland, 4
CPUs, the lab account through the real resident. Three variants were built from
source: BASE from 597cde259 (before this campaign), CPP from 9fc9d03d6 (the kept
helper, without the slow rule above), both with helper 148d4c62, and ALL,
9fc9d03d6 with the helper sources of 054d7fcf3 (helper `f785a6e6…`, from the
changes at the end of this file and current until the session exit fix there,
which changed only how a session helper ends; every ALL number below is from
`f785a6e6…`).
Method: per round and variant, three resident launches on a private profile with
links on: a 64 KiB PNG in a new resident, the same size and then a 360,000-byte
file each 10 seconds after the previous link, and a 64 KiB PNG and a desktop
capture with the text check on, each in a new resident. Invoke to link is to the
first link seen by polling every 40 ms (an upper bound); helper requests are
timed from `strace`; every link was revoked afterwards.

Median invoke to link in ms, n=8 per cell; 120 of 120 ended with a link:

| Cell | BASE | CPP | ALL |
| --- | ---: | ---: | ---: |
| 64 KiB, new resident | 3445.7 | 3414.0 | 3126.3 |
| 64 KiB, 10 s later | 3481.7 | 2355.9 | 2112.5 |
| 360,000 bytes, 10 s later | 5208.0 | 5395.9 | 3997.5 |
| 64 KiB, text check on | 3920.1 | 3429.4 | 2877.4 |
| Desktop capture, text check on | 7344.9 | 6428.4 | 6181.4 |

Paired by round, the median differences in ms (negative is faster) were, cell
by cell in that order, CPP−BASE -54.9, -1159.6, -886.6, -458.1 and -1040.3, and
ALL−CPP -301.0, -274.5, -151.2, -483.9 and -210.9. The CPP−BASE means of the
first three cells were +117.1, -361.6 and +1016.4, carried by round 8 (below).

Ten kept-helper cases, 39 of 39 runs passed (three each; cases 1, 2 and 4 also
three on CPP), with no `proton_account_busy`, crash or helper left behind:

1. expiry: the kept helper ended 89976.9 to 90028.5 ms after the last operation
   was seen to end (the 22 to 24 ms short of 90 s are polling latency, not an
   early expiry), `keptHelpers` went from 1 to 0 and the account lock was gone;
2. the next upload 10 s later used the same helper after one warm-up (second
   links 2169.9 to 2499.7 ms);
3. a kept helper killed with SIGKILL was replaced by a new helper at the next
   invoke (second links 2731.9 to 3268.4 ms);
4. a kept helper frozen with SIGSTOP got one warm-up it could not answer, was
   closed, killed and replaced (times below);
5. History's inspect used the kept helper after one warm-up, started none, and
   left nothing kept;
6. Check account and folder ended the kept helper before its own started (4.3
   to 9.4 ms after the old one exited); uploads after it linked;
7. two uploads invoked 209.5 to 210.5 ms apart shared one helper, seven
   requests on one pipe, which was kept afterwards;
8. quitting with a kept helper took 157.4 to 209.1 ms and left no helper or
   lock; the restarted resident's uploads linked;
9. an upload 100 seconds later started a new helper and was not refused as
   busy;
10. a second upload with the text check on used the same helper after one
    warm-up.

The frozen helper's fallback (case 4, six runs): warm-up written 28.0 to 34.8 ms
after invoke, input closed 2500.9 to 2501.6 ms later, SIGKILL 3004.8 to 3026.6
ms after that, the new helper started 3.2 to 4.3 ms after the old one exited, and
invoke to link was 8283.3 to 8406.8 ms on ALL and 8838.2 to 8905.3 ms on CPP.

The kept helper's memory (case 1), RSS / PSS in KiB: on CPP 87712 to 91028 /
81418 to 84705 at 30 seconds and 87708 to 91020 / 81415 to 84698 at 85; on ALL
89172 to 89392 / 82777 to 83013 at 30 seconds and 89168 to 89388 / 82774 to
83010 at 85. It exited at 90 seconds.

Two earlier BASE attempts failed and are not in the numbers above. In the first,
a new helper's warm-up went unanswered for 30 seconds; it was killed, its
replacement's name check failed, and the upload ended partial after 41.67 s with
no link. In the second, the 64 KiB uploads linked, but the 360,000-byte file's
share ended `operation_unknown` after 7491 ms with no link recorded; its outcome
was never confirmed and stays unknown, so a link change that went unrecorded
cannot be ruled out. Three kept-helper case runs that overlapped other activity
on d69 were run again, and only the clean reruns count.

**A slow kept helper is why the slow rule exists.** In CPP round 8, one resident
session's three uploads went through one helper, new for the first and kept for
the other two. Their share requests took 3303.6, 7180.0 and 12192.2 ms where
about 1.0 s is normal (the largest normal share in the run was 1446.0 ms), after
ordinary warm-ups of 1195, 211 and 215 ms; invoke to link for the second and
third was 8567.1 and 15293.7 ms against 3012.1 and 4928.6 ms for BASE in the
same round, whose uploads went through new helpers and were normal. What was
measured is those times: three uploads through one kept helper with link steps
of 3.3, 7.2 and 12.2 s. That Proton answers a connection from one backend for
the connection's life was measured earlier, on 2026-11-11 (recorded below).
That this session's backend was lagging behind its own writes is an inference,
not a measurement, drawn from the helper's re-read pauses: it reads a file it
has just uploaded again after pauses of 0.25, 0.5, 1, 2 and 4 seconds while the
service says it is not there yet. It was not traced. Before
this campaign each upload would have had a new helper on a newly chosen
connection, and here a kept helper was slower than none. The slow rule is a
heuristic that ends such a helper whatever made it slow; it does not depend on
that explanation being right.

**Measuring the drained resident with a helper kept.** Every check that samples
the resident's process family in an idle or settled post-use window assumed
that each helper had exited when its operation ended; one that begins within
90 seconds of the last Proton action now sees the kept helper (about 83 MiB
PSS) and fails a one-process or no-helper gate although nothing is wrong. Such
a window now starts only after `tests/performance/wait_proton_helpers.py` has
passed: it polls the resident's `diagnostics` until `storage["proton-drive"]`
reports `keptHelpers` 0 and `activeHelpers` 0 and no `putgd-proton-runtime`
process is left, fails after 120 seconds with a message naming what is still
there, never ends the helper, and records the helper's peak RSS and PSS while it
waited (`heldWhileWaiting`), so the post-upload cost is reported, not hidden.
The gates and the window lengths are unchanged. P6 runs it after the last
Proton case and the UI exit, before the 180-second settle
([native_relink/README.md](native_relink/README.md), "Running desktop/resource
acceptance (P6) again"). Left unchanged:

- `tests/performance/bench_ui_process.py`, the frozen observer: its SHA-256
  `a28c94b0…` is in every saved P6 result (`harnessSha256`), beside each saved
  copy and in `desktop-resource-current.json`; it launches no upload itself;
- `native_relink/evidence/` (receipts, `p6/measurements.tar.gz` with its
  archived workload, watcher and observer copies, `p6/replay.py`): saved
  evidence for earlier helpers, bound by `notices/SOURCES.json` for 148d4c62;
  the replay reads only saved samples and still passes;
- the gate C idle-memory cell of the nightly desktop check and the cold-family
  and view observers: a fresh resident with no Proton action, or a local-only
  fixture;
- `tools/lab/proton_lab.py` and the surface driver's cleanup: they quit the
  resident, which ends a kept helper, before they look for leftover processes.

The P6 drivers of record are outside this repository (#2025's
`proton_accept.py` and `idle.py`, reused by #2322 and #2378). Their idle windows
begin 180 seconds after the UI exit, which follows the last Proton case, so they
would already wait a kept helper out by time alone; the wait makes that a
checked condition. Their per-case check that the helper has gone within 15
seconds of an upload no longer holds and must change before the next P6;
native_relink/README.md says how.

**Realistic sizes (2026-12-08, d69, after the live run above).** Same host and
method as the live resident run, with larger files and the text check off.
BASE is 9a327ea79 (#2457's base), CPP is 6b4affa25 (#2457 before
this record, the slow rule included), both with helper 148d4c62, and ALL is CPP
with the helper sources of 054d7fcf3 (helper `f785a6e6…`, current until the
session exit fix at the end of this file; every ALL number below is from
`f785a6e6…`). Eight rounds; per round
and variant one new resident uploads 3,000,000 bytes, a different 3,000,000-byte
file 10 seconds after that link and 5,000,000 bytes (two blocks) 10 seconds
after that, and a second new resident captures a synthetic noisy desktop
(4,665,128 to 4,708,829 bytes) with a 3-second delay. 96 of 96 ended with a
link, and all 96 links were revoked; no request failed and no sample was
dropped.

Median invoke to link in ms, n=8 per cell:

| Cell | BASE | CPP | ALL |
| --- | ---: | ---: | ---: |
| 3,000,000 bytes, new resident | 6206.1 | 6329.0 | 6515.1 |
| 3,000,000 bytes, 10 s later | 6370.8 | 7432.6 | 5815.7 |
| 5,000,000 bytes, 10 s later | 8570.6 | 9231.1 | 8433.3 |
| Desktop capture, about 4.7 MB | 10451.2 | 10526.5 | 9835.1 |

Paired by round, the median differences in ms (negative is faster) were, cell
by cell in that order, CPP−BASE -12.4, +1182.5, +1395.0 and +5.3, and ALL−CPP
-52.4, -1249.0, -911.0 and -376.8. So with the application changes alone the
two repeat uploads were 1182.5 and 1395.0 ms slower end to end, while the part
outside the upload stage (invoke to link minus the upload request) was 954.1
and 1165.6 ms faster (CPP−BASE paired medians of that remainder: +311.5,
-954.1, -1165.6 and +99.1; ALL−CPP: -230.8, -363.4, -192.0 and -261.5). Single
runs ranged from 4464.1 to 33521.1 ms invoke to link, and the upload request
alone from 2981.7 to 31370.0 ms in the file cells. The upload stage was 42.3 to
77.1% of invoke to link (cell medians). **No end-to-end gain is shown at 3 to
5 MB:** the upload stage is that large a share of the total, and its noise is
larger than the saving. CPP kept its helper for 8 of 8 3,000,000-byte repeats
and 7 of 8 5,000,000-byte repeats; in round 4 the 3,000,000-byte repeat's link
request took 3846.5 ms, the helper ended before the next invoke as the slow
rule says, and the 5,000,000-byte upload started a new one.

**A kept helper's upload against a new helper's (2026-12-08, d69).** Helper
148d4c62, the one #2457 was built with, driven directly without a resident. Each
round uploads 3,000,000 bytes (X) and then, after a pause from X's link answer,
a second file (Y) either through a new helper (F) or through X's kept helper
(K), alternating the order. Upload stage of Y, paired median K−F with a
descriptive 95% bootstrap interval:

| Y | Pause | Rounds | K−F median | Interval | K slower |
| --- | ---: | ---: | ---: | --- | ---: |
| 3,000,000 bytes | 10 s | 16 | +483.2 ms | -2901.3 to +5213.6 ms | 10 of 16 |
| 5,000,000 bytes | 10 s | 16 | -24.6 ms | -6727.9 to +3426.3 ms | 8 of 16 |
| 5,000,000 bytes | 60 s | 8 | +521.0 ms | -13354.4 to +9423.9 ms | 4 of 8 |

No stale connection was seen: at 10 seconds every K upload used the storage
connection opened for X, and no storage request failed or was repeated in
either arm (all 208 storage POSTs and 32 storage GETs got response headers). At
60 seconds the idle storage connection had been closed 29,999.96 to 30,001.49
ms after X's last storage response in 8 of 8 K rounds, so both arms opened new
connections for Y, and the difference was about the same size; reusing the
connection does not explain it. The storage block request is bimodal in both
arms: at 3,000,000 bytes it took about 2 s (1908 to 2789 ms) or 7 to 16 s
(7010 to 16111 ms), the slow way in 4 of 16 F rounds and 5 of 16 K rounds.
Sampled per-connection retransmissions reached 454 (F) and 525 (K) at 3,000,000
bytes and 732 (F) and 646 (K) at 60 seconds, fast uploads included. The run
cannot prove zero difference: its intervals cannot exclude the earlier apparent
penalties of about 0.7 and 2.1 seconds. 160 of 160 uploads were shared and
revoked, and 120 of 120 helpers ended by themselves with status 0. The slow
transfer mode is tracked as #2456; #2457 neither causes nor changes it.

# Helper 148d4c62: native relink and P6 (#592, #2378)

#2378 updated `@protontech/drive-sdk` to 0.25.0 and `ky` to 2.2.0, changing the
helper to `148d4c6234bb26cd7b3173a03120aa45ae160781d8439d011a930e170187183b`,
which reopened the native relink and P6 gates. Both ran again on 2026-12-08,
and `notices/SOURCES.json` then had no open gate. The helpers since reopened
both; for helper `51b50c9c…`, both passed again (top of this file).

**Native relink.** On aurora-amd's `putgd-build` Toolbx, the transport
`proton-sources-0.25.0-crypto2.2.0-bun1.4.5` was downloaded again from the
release's public URLs and verified. Bun 1.4.5 then built fresh from source in
about 12 minutes (`-j4`, two Rust jobs, no resume) with the JavaScriptCore,
TinyCC and Bun Rust marker patches, using the same compilers and byte-identical
marker patch as the 6ad0fbc0 and 7fc568ce runs. The helper relinked from the
current overlay with `--compile-executable-path` ran those markers and TinyCC
code. It passed 79 helper tests (617 assertions), 12 compiled stdio cases, 3
session cases, the full 1,048,337-byte stdout regression and the modified
Argon/OpenPGP fixture. The production helper is unchanged, and native byte
identity is not claimed. The receipt is
`native_relink/evidence/native-proof-148d4c62.json`. Its archive is kept on
aurora; the superseded 6ad0fbc0 archive (`proton-native-relink-2317`) is
retired and scheduled for deletion after this change merges (#1504,
`native_relink/evidence/retention.json`).

**Desktop/resource and package acceptance (P6).** The packages are the push-CI
packages of nightly `2ab2b9353` (the #2378 merge), from CI run 47963845080.
They are not a published nightly: their build identity is
`26.1208.8156-nightly`, and no release carries that tag. They were installed on
the physical Cinnamon X11 (m74), GNOME Wayland (f44, with the AppIndicator tray
and `putgd@put.gd` version 28 active) and Plasma Wayland (k72) desktops. The
method matches #2322, including `link-password`: saving a random synthetic link
password in each desktop's keychain through `setup.storeSharePassword`, then
making a link with it.

| Host | Functional | Idle window 1 / 2 (resident RSS, CPU of one core) | Active |
| --- | --- | --- | --- |
| m74 | 27/27 | 11.6 MiB, 0.007% / 11.6 MiB, 0.003% | 4/4 |
| f44 | 23/23 | 13.1 MiB, 0.000% / 13.1 MiB, 0.000% | 4/4 |
| k72 | 27/27 | 11.7 MiB, 0.007% / 11.7 MiB, 0.010% | 4/4 |

Each host checked the installed helper was `148d4c62…` before it started. It
then passed a normal UI exit (code 0), a 180-second settle and two quiet idle
windows of at least 300 seconds (no swap, no helper, host load below 1). On f44
the RPM upgrade moved `putgd@put.gd` from version 27 to 28, so `gdm` was
restarted before testing; the first attempt (`p9f1`) passed 23/23 functional
cases and stopped when `Alt+F4` did not close History from GNOME's post-login
Activities Overview. After pressing `Escape` to exit Overview, `p9f2`/`p9f3`
passed in full without reinstalling. `audit_assets.py --proton-ci` at
`2ab2b9353` passes for all seven CI installers. After each run, putgd was put
back at the host repository's newest package (`26.1207.8148~nightly`). The
receipt is `native_relink/evidence/desktop-resource-148d4c62.json`, with
`native_relink/evidence/installers-148d4c62.json` and the evidence record
`2026-12-08-proton-helper-148d4c62`.

# SDK 0.25.0 / ky 2.2.0 (#592)

The helper now uses official Proton Drive JavaScript SDK **0.25.0** (upstream tag
`js/v0.25.0`, commit `792634361d6f8c5f0f7b7bd83b28bd7ddde459a0`) and **ky 2.2.0**
(required by upstream `cli` and `incubating/account/js` at this pin). Proton
Crypto stays at **2.2.0**, OpenPGP at **6.3.1** and Bun at **1.4.5**.

- **API and patch adaptations.** Upstream `incubating/account/js` and `cli` moved
  from `ky` 1.x to `ky` 2.x (`AfterResponseHook` now receives `{ request, options,
  response, state }` as a single object argument, and `HTTPError.data` holds the
  parsed error body). `accountResponseHooks` in `account.ts` and its test in
  `runtime.test.ts` adopt the `ky` 2.x object signature, and `runtime.test.ts`
  also covers `x-pm-drive-platform-requirements` refusal through that hook.
  `provision_runtime.py` now copies and applies the full official
  `config/js/patches/@protontech%2Fcrypto@2.2.0.patch`, including its three
  `WebStream` type casts, so `tsc --noEmit` passes with zero errors, and patches
  upstream `httpClient.ts` / `apiClient.ts` so `ky` 2.x's stripped `throwHttpErrors`
  and `timeout` options are preserved across token-refresh replay (covered by
  new post-refresh 422/500, AccountApi 403, and timeout regressions in
  `runtime.test.ts`).
  `cli/src/credentials/*` is unchanged, so `tools/lab/secret_bridge/proton.ts`
  requires no API change.
- **Deterministic build, tests and search-scope guard.** On d69, repeated clean
  provisions reproduce helper SHA-256
  `148d4c6234bb26cd7b3173a03120aa45ae160781d8439d011a930e170187183b`. All 79 Bun
  tests (617 assertions), `tsc --noEmit` (0 errors), the compiled `--version`
  check (`js@0.25.0`, Bun `1.4.5`), 12 no-account stdio cases, 3 session cases
  and the 1,048,337-byte stdout regression pass. `search_import_graph` confirms
  only `src/search/sdkCapabilities.ts` (2,697 bytes) and type-only `types.ts` (0
  bytes) enter the output; no search engine, vendor WASM or `@boltffi/runtime`
  code is bundled.
- **Live Proton verification.** Under d69's Proton lock, helper `148d4c6234bb`
  inspected the lab account, created the isolated folder
  `putgd-lab-d69-025-20261208T010055Z`, and in one `--session`
  process ran `warm`, `checkName` (`absent`), `upload` of a synthetic PNG with
  `linkFollows: true` (3 progress events, exact node/revision receipt), `share`
  `create` (`shared`, `linkAvailable: true`, service-confirmed `expiresAt`),
  `share` `inspect` (`shared`), `share` `revoke` (`revoked`), `share` `inspect`
  (`private`), `checkName` (`present`), `stat` (`own`) and `reconcile` (`own`).
  The lab profile's existing `proton_lab.py check` passed before and after, and
  the Proton lock was released cleanly. No session material or capability URL
  was printed or retained.
- **Corresponding-source publication.** The transport is published as the
  prerelease
  [proton-sources-0.25.0-crypto2.2.0-bun1.4.5](https://github.com/patrick-hudson/put.gd-desktop/releases/tag/proton-sources-0.25.0-crypto2.2.0-bun1.4.5)
  (never Latest, targeting `4f24efb180911f8a55fae0578c0ea72bc188366e`) via
  `tools/releases/publish_proton_sources.py`. Downloaded again on d69 through
  its public URLs by `tools/releases/proton_sources.py`, both parts, the
  combined archive (SHA-256 `f2e7839b…a9d9`) and all six inner packets verify.
  The receipt is
  [native_relink/evidence/source-publication-sdk025.json](native_relink/evidence/source-publication-sdk025.json).
- **Gates closed.** Both the native Bun 1.4.5 modification/relink proof and P6
  physical desktop/resource and package acceptance for helper `148d4c6234bb`
  passed and were bound in `notices/SOURCES.json`; see the section above.

The records below are historical and do not establish current acceptance.

# Helper 6ad0fbc0: native relink and P6 (#2317)

#2314's link password fix changed the helper to
`6ad0fbc08dcf81f374826adeffd028dbde9ef3bd33edbcee584fd756614dad4b`, which
reopened the native relink and P6 gates. Both ran again on 2026-12-03, and
notices/SOURCES.json has no open gate.

**Native relink.** On aurora-amd's `putgd-build` Toolbx, the transport was
downloaded again from the release's public URLs and verified. Bun 1.4.5 then
built from source with the JavaScriptCore, TinyCC and Bun Rust marker patches,
using the same compilers, source packets and marker patch as the 7fc568ce run.
The helper relinked from the current overlay with `--compile-executable-path`
ran those markers and TinyCC code. It passed 79 helper tests (610 assertions),
12 compiled stdio cases, 3 session cases, the full stdout regression and the
modified Argon/OpenPGP fixture. The production helper is unchanged, and native
byte identity is not claimed. The receipt is
native_relink/evidence/native-proof-6ad0fbc0.json. Its archive is kept on aurora;
the superseded ones are retired and deleted after this change merges (#1504,
native_relink/evidence/retention.json).

**Desktop/resource and package acceptance (P6).** The packages are the push-CI
packages of nightly `44769f6ef` (the #2318 merge), from CI run 47200470504. They
are not a published nightly: their build identity is `26.1203.8079-nightly`, and
no release carries that tag. They were installed on the physical Cinnamon X11
(m74), GNOME Wayland (f44, with the AppIndicator tray active) and Plasma Wayland
(k72) desktops. The method is #2025's, with one new case, `link-password`. It
saves a random synthetic link password in the desktop keychain through
`setup.storeSharePassword`, the session method Settings uses, then makes a
link with it. That covers #2314's Kubuntu KDE save.

| Host | Functional | Idle window 1 / 2 (resident RSS, CPU of one core) | Active |
| --- | --- | --- | --- |
| m74 | 27/27 | 11.7 MiB, 0.003% / 12.7 MiB, 0.003% | 4/4 |
| f44 | 23/23 | 13.1 MiB, 0.003% / 13.1 MiB, 0.000% | 4/4 |
| k72 | 27/27 | 11.6 MiB, 0.010% / 11.6 MiB, 0.007% | 4/4 |

Each host checked the installed helper was `6ad0fbc0…` before it started. It
then passed a normal UI exit, a 180-second settle and two quiet idle windows of
at least 300 seconds (no swap, no helper, host load below 1). On f44 the first
attempt failed only its two region cases, with `helper_outdated`. The RPM
upgrade moved `putgd@put.gd` from version 25 to 27, and GNOME Shell keeps
running the loaded version until the user logs out and in. After a re-login
the whole run passed. `audit_assets.py --proton-ci` at `44769f6ef` passes for
all seven CI installers. The receipt is
native_relink/evidence/desktop-resource-6ad0fbc0.json, with
native_relink/evidence/installers-6ad0fbc0.json and the evidence record
`2026-12-03-proton-helper-6ad0fbc0`.

The records below are historical and do not establish current acceptance.

# Bun 1.4.5 (#2005)

The helper is compiled with official Bun 1.4.5 (commit
`a7733435cf40429e3b35c36072769df2052b80f1`), which fixes the High advisory
GHSA-p268-p2w7-qr8x in Bun 1.4.4's bundled LSQUIC. The release archive matches
Bun's SHASUMS256.txt, whose signature verifies with Bun's release key
`F3DCC08A8572C0749B3E18888EAB4D40A7B22B59`; the npm executable is byte-identical
to the archive's. The executable reports WebKit `d6375c72affe` (unchanged),
BoringSSL `fe703e9faa3b` and c-ares `0b88066f79ac`.

On d69, repeated provisioning reproduces helper SHA-256
`7fc568ce70eeb6bbebe7e1fe676419b258e6b5f371b6daa538b6e300abef9fd0`.
All 77 Bun tests (595 assertions), the compiled version check, 12 no-account
stdio cases, 3 session cases and the full 1,048,337-byte stdout regression pass.
The compiler-backed source collector reproduces the hash from 7,395 public files.
An offline replay of the published helper-rebuild packet with the current
overlay files and the official Bun 1.4.5 executable, in a network namespace with
loopback only, reproduces the same hash and passes the same 77 tests.

The resident now removes every `BUN_*` variable from the helper's environment,
as well as `PROTON_DRIVE_*` and `PUTGD_PROTON_*`, so an inherited `BUN_OPTIONS`
or `BUN_FEATURE_FLAG_*` cannot turn on Bun's HTTP/3 client and `BUN_BE_BUN`
cannot make the helper run as the Bun CLI. `test_proton`'s
`helperEnvironmentDropsBunAndProtonSwitches` fails before the change.

Bun 1.4.5 moves only BoringSSL, c-ares and LSQUIC among its native sources and
adds zlib and zstd patches; WebKit, TinyCC, Rust nightly 2026-09-15, LLVM
23.1.1, Cargo.lock, the npm lockfiles and Node 26.3.0 headers are unchanged. The
new Bun source packet was collected with the Bun 1.4.4 packet's own collector:
356 of its 359 inputs and the WebKit Git source archive are byte-identical to
the 1.4.4 packet's, and the three moved archives were fetched fresh. Offline
assembly succeeds, and Bun 1.4.5's own `scripts/build/fetch-cli.ts` reports all
21 assembled native sources up to date with networking disabled. The notice
supplement adds Bun 1.4.5's source and the three changed archives (3,649
records, one new text).

The transport is published as the prerelease
[proton-sources-0.23.0-crypto2.2.0-bun1.4.5](https://github.com/patrick-hudson/put.gd-desktop/releases/tag/proton-sources-0.23.0-crypto2.2.0-bun1.4.5),
never Latest, by `tools/releases/publish_proton_sources.py`. Downloaded again
through its public URLs, both parts, the combined archive (SHA-256
`ede8d885…1032`) and all six packets verify, and the Bun packet assembles offline
from those bytes. The receipt is
[native_relink/evidence/source-publication-bun145.json](native_relink/evidence/source-publication-bun145.json).

Under d69's Proton lock, the helper inspected the account, created the isolated
folder `putgd-lab-d69-2005-20261125T030531Z`, uploaded one synthetic PNG, and
created, inspected, revoked and re-inspected its link (shared, then private).
The lab profile's existing check passed before and after. No session material or
link was read or kept; the folder and its file stay, as Proton removal is not
supported. On d69, `audit_assets.py --proton-ci` passes for the seven CI
installers of `617cb0c8` (Ubuntu 24.04/26.04, Debian 13, Fedora 44/45, Arch and
AppImage): each helper is `7fc568ce…` and reports Bun 1.4.5, and official Bun
advisories for 1.4.5 are empty.

On aurora-amd's `putgd-build` Toolbx, Bun 1.4.5 built from the published
packet with the JavaScriptCore, TinyCC and Bun Rust marker patches. The helper
relinked from the current overlay with `--compile-executable-path` ran those
markers and TinyCC code, and passed 77 tests, 12 compiled stdio cases, 3 session
cases, the full stdout regression and the modified Argon/OpenPGP fixture (#2024;
receipt native_relink/evidence/native-proof-7fc568ce.json). The production helper
is unchanged, and native byte identity is not claimed.

Desktop/resource and package acceptance (P6, #2025) ran on the published
scheduled nightly `v26.1125.7045-nightly` (commit `9d9f65eb`, which carries
#2021), installed on the physical Cinnamon X11 (m74), GNOME Wayland (f44, with
the AppIndicator tray active) and Plasma Wayland (k72) desktops. Each host
checked the installed helper was `7fc568ce…` before it started, then passed
every Proton upload, share, inspect and revoke case (26, 22 and 26), the
region-helper lifetime, a normal UI exit, a 180-second settle and two quiet
idle windows of at least 300 seconds (resident 11.5 to 12.6 MiB, CPU at most
0.01% of one core, no swap, no helper). `audit_assets.py --proton-ci` at that
commit passes for all seven published assets. The receipt is
native_relink/evidence/desktop-resource-7fc568ce.json, with
native_relink/evidence/installers-7fc568ce.json and the evidence record
`2026-11-25-proton-helper-7fc568ce`; notices/SOURCES.json has no open gate.

The records below are historical and do not establish current acceptance.

# SDK 0.23.0 / Crypto 2.2.0 / Bun 1.4.4 (#1071)

On d69, repeated builds of the current helper reproduce SHA-256
`9fd4d72f86352cfcf2c8b6ba1db4102ed6f7b22660077698c700989e9fda8586`.
All 46 Bun tests (319 assertions), eleven compiled protocol cases and the full
1,048,337-byte stdout regression pass. The compiler-backed source collector
independently reproduces that hash and selects 7,395 public source files.
The SDK capability adapter contributes 2,697 bytes; its type-only search input
contributes zero. No search engine, vendor WASM or BoltFFI runtime is embedded.
The helper source packet retains the installed vendor WASM and its SDK provenance
as an unbundled input; no preferred Rust-source or engine-rebuild claim is made.

The helper now uses the official SDK server-time response hook, with an isolated
real-Crypto regression test for header precedence, fallback and invalid values.
The SDK credential parser/store interfaces used by secret_bridge are unchanged;
no bridge API adaptation was needed. SDK 0.23.0 requires an explicit NodeType
argument to getAvailableName; both file preflight and quota-refusal reconciliation
now pass NodeType.File. The two argument-shape regressions fail against the old
call sites and pass with this adaptation. Full TypeScript checking now reports
only three upstream Crypto/WebStream declaration errors, with no helper or test
diagnostics; full type checking is not claimed as passing.

Under d69's Proton lock, one guarded live smoke passed existing-runtime and
private-broker checks before and after, list, new isolated test folder, synthetic
upload with exact receipt ownership, share-link creation, revoke and confirmed
private status. The synthetic file/folder remain; no existing object was changed.
The private receipt retains no session snapshot or capability URL. This is
headless helper evidence, not desktop or resource acceptance.

The native replay passed on d69: Bun Rust, JavaScriptCore C++ and TinyCC C
source markers execute from both the rebuilt native Bun and its compiled helper.
Both execute TinyCC C code; the 46 helper tests, eleven compiled protocol checks,
full stdout drain and modified Argon/OpenPGP interoperability fixture pass.
The production helper is unchanged. Native binary byte identity is not claimed.
The exact subject and receipts are in native_relink/ and notices/SOURCES.json. Earlier desktop attempts used the pre-upgrade helper;
no acceptance transfers to this SDK/Crypto build. Final desktop/resource gates
remain independently recorded in the catalog.

The records below are historical and do not establish current acceptance.

# Bun 1.4.4 update (#1054)

The current official Bun pin is 1.4.4. On d69 the helper reproduced SHA-256
4683e9fb28673df66a590660f2932f5b202fd61b1c229f49c61b8e8754113be4.
All 45 Bun tests, compiled protocol/large-stdout checks and a guarded live
read-only account/folder smoke passed, with existing-runtime checks before
and after under the Proton lock. These are helper checks. Desktop/resource
and current native Bun modification/relink acceptance remain separate gates.

The records below describe earlier builds and keep their historical scope.

# Bundled helper verification — 2026-10-13

Implemented the production one-request SDK helper and its explicit provisioning
under `tools/proton/`. No CMake, core, GUI or index changes were made by this unit.
The prior standalone CLI provisioning draft was replaced. Account authentication
uses Proton's official pinned account foundation; uploads and sharing call the
official SDK directly. Credentials are accepted through owned keychain references
only. The app identity is `external-drive-put_gd@0.1.1-alpha`.

Built with:

```sh
python3 tools/proton/provision_runtime.py --source /tmp/putgd-proton-sdk
python3 tools/proton/provision_runtime.py --source /tmp/putgd-proton-sdk --offline
```

The first provisioning installed integrity-locked registry packages. Subsequent
offline provisioning reused them. The initial committed build and repeated identical offline
build produced SHA-256
`81d8600d7af30973b9b7019c0ec823f1bc814364348e9b18679d8fdd4d913735`.
Artifact: `build/dependencies/proton-runtime/putgd-proton-runtime`.
Manifest: adjacent `manifest.json`. Exported notices: adjacent
`THIRD-PARTY-NOTICES.txt`, also retained in `tools/proton/notices/`.

The actual compiled binary reports Bun 1.4.2, SDK `js@0.22.2`, protocol 1 and
the accurate alpha app version. Provisioning runs 16 protocol and SDK-boundary
tests with 79 assertions, all passing, and the compiled version plus 7 stdio cases,
all passing. These cover exact completion identities, root/folder/name/revision
and encrypted marker ownership, changed identities, decryption uncertainty,
raw-secret rejection, receipt canonicalization, bounded strict UTF-8 input,
generic errors, and unsupported removal before keychain/network initialization.
No smoke case accesses a keychain, account, or Unix socket.
The separately compiled `stdout-fixture-test` uses the production async writer
and successfully captures all 1,048,337 synthetic output bytes before exit;
the fixture never ships as the runtime. This guards Bun's observed truncation
when exiting immediately after an unawaited stdout write.

Verification used the new helper's real parser/identity functions and real
compiled executable. There were no prior helper tests. Initial test additions
were validated after implementation; no initial red-before implementation result
is claimed.
During the safety follow-up, a realistic SDK-shaped signature regression failed
against the prior helper: decrypted metadata with `contentAuthor.ok:false` was
incorrectly classified as own. It now passes, including missing/failed key, name
and revision authorship. Ownership requires literal successful signature results
from all three authors. Further pure tests verify post-share ownership changes
suppress URLs without rollback, reconnect preserves old credentials, and SDK
Date-based expiration only marks unexpired link access usable.
Review finding #1 (P1), from the completed review at
`/tmp/compound-engineering-1000/ce-code-review/20261013-154708-d8d0f8ac`, exposed
that account-root comparison also required a selected folder. Three regression
tests failed before the fix: matching-root inspection, first-folder creation,
and the expected wrong-root rejection with an empty folder UID. The account
comparison now validates only the saved account-root UID. File operations still
require the full configured root/folder pair. Setup/stat functions are exported
for instrumented SDK-boundary tests; CLI execution is guarded by
`import.meta.main`. The tests verify top-level scope, matching/wrong roots, and
first-folder creation, plus stat lookup failures with a present UID, confirmed
absent UID, or a partial failing listing. These tests use SDK stubs to prove
branching and scope, not live account or graphical acceptance. The completed
code review was not rerun by this unit.
A separate Bun file-descriptor characterization confirmed that closing a
pinned file handle with an unconsumed Node-to-Web stream completes immediately.
It used a temporary synthetic file and no SDK/account operation.

Full `node node_modules/typescript/bin/tsc --noEmit --pretty false` in the
generated build-source tree reports four errors solely in the official Crypto
package: `pmcrypto/message/utils.ts`, `pmcrypto/utils.ts` (two), and
`proxy/endpoint/api.ts`. These are Bun/OpenPGP web-stream declaration
incompatibilities. No helper, protocol, account-adapter or upstream account
source diagnostics remain. Full TypeScript checking is not reported as passing.

Unverified acceptance: live browser login, account identity/folder operations,
upload/collision/reconciliation, link create/inspect/revoke and expiration or
password behavior. No live account authentication or mutation was attempted.
Real Cinnamon, GNOME, KDE, app memory and full application gates belong to the
integrating caller and were not run by this helper unit. Packaging and release
acceptance require a complete license review (including Bun embedded notices)
and Proton third-party/service readiness review.

Intentional capability limits: new files only; no replacement/revision upload;
safe removal unsupported because the SDK provides no atomic exact-revision
delete guard. File/link ownership checks use fresh server reads with NullCache,
but SDK sharing itself has no atomic revision compare guard: another client may
change a file after either check. Fresh checks run before and after sharing,
revocation or link inspection; changed or unknown ownership suppresses any URL.
Existing configured account roots cannot silently change during Connect or
inspection. Existing valid sessions are inspected, and an occupied invalid
reference requires a new reference rather than replacing prior credentials.
The helper never replays mutations or reuploads at the application level; the
official SDK retains its internal HTTP retries.
Uncertain outcomes require the caller's saved mutation checkpoint and explicit
reconciliation. Destination scope is MyFiles or its immediate child folder.

## Optional folder display name follow-up

The protocol now accepts an optional `folderName` display hint, bounded to a
nonempty string of at most 255 UTF-8 bytes without control characters. It does
not participate in folder identity. The new parser regression verifies legacy
absence, Unicode names, invalid values, receipt preservation and unchanged folder
UIDs. Offline provisioning passed 17 tests / 88 assertions and all existing
compiled stdio/stdout checks. Updated runtime SHA-256:
`9b147e7849474fef4fc99a4e38bc4a6758f10187e08ac56e8fe2936a91e86d68`.
The C++ compiled parser rejection also includes the optional hint and reaches
its intended no-account input validation error. Full type checking retains the
same four upstream errors; no helper diagnostics were reported.


## Request cache and name preflight follow-up

The helper now uses a 64-entry in-memory LRU crypto-key cache for one request;
entity metadata still uses NullCache. Key invalidation, request isolation, the
fixed bound, replacement/tags/enumeration and clearing are covered by tests.
The original NullCache failed the retention regression. The name preflight now
uses the supported SDK `getAvailableName` query. Original-name, occupied-name
and failed-query regressions failed against the previous folder-listing path,
then passed; failures remain inconclusive and upload creation remains atomic.

Offline provisioning passed 23 tests / 105 assertions, seven compiled stdio
cases and the complete stdout drain. Runtime SHA-256:
`146f1aa4c0e474dc76361385bd2125be1f2bf4857f1441742cccbc56bcb0e783`.
The source manifest and CMake guard now include `crypto-cache.ts`. Full type
checking retains the same four upstream stream declaration errors and no helper
source diagnostics. No configured lint command exists for this helper.

The integrating caller exercised live synthetic upload/create-link/revoke using
the actual C++ adapter in an isolated authenticated local folder. Two samples
per variant reduced mean preflight/upload/share readiness from 27.810 to 16.344
seconds. This later live evidence supplements the initial helper-only unit above;
it does not prove recipient download bytes, password/expiry recovery, total-process
memory or supported compositor acceptance. See the integration verification for
the per-stage timings, review and remaining gates.


## Upload progress and deadline follow-up

The new helper SHA-256 is
`0f8ef3ec922f7da98bcaae82d35a8b00e5c90775bab25a0d215ef9a8e65970fa`.
Its manifest now fingerprints `progress.ts` alongside the other helper sources.
Offline provisioning passed 27 tests / 117 assertions, seven compiled stdio
cases and the complete 1,048,337-byte stdout regression. Full TypeScript checking
retains the same four official Crypto/Bun stream declaration errors; no helper
or test source diagnostics appeared. No helper lint command is configured.

The regression tests observed missing SDK callback wiring in the old upload
body before the change. They now verify callback forwarding while waiting for
SDK completion to establish the receipt, total-free transfer counters, retry
rollback, 100,000 synchronous reports, slow stdout and final drain. The reporter
retains at most one in-flight write and one latest report; late/invalid counters
are ignored and write errors are surfaced. Deadline errors identify expiry and
its budget without exposing provider exception text or changing uncertainty.
These SDK-shaped tests are offline; authenticated progress evidence is recorded
separately in the integration verification document.

Review finding #2 added two controlled-clock tests for delivery before completion
and open slow-write rescheduling. Isolated disabled-scheduling and disabled-
rescheduling mutations failed the new assertions; restored source passed all
29 helper tests / 130 assertions. TypeScript still reports only the same four
upstream declaration errors. Only the test file changed; the verified production
helper SHA-256 and compiled stdio/full-stdout evidence above remain applicable.


## Extended deadline and retry errors

The maximum request budget is now 86,400,000 ms (default remains 120,000;
connect stays 600,000). An attempt override lives outside destination/receipt
identity. Publication-specific client IDs survive upload/reconciliation attempts
without storing authentication. Explicit unfinished-upload collision evidence
and deadline errors survive the status factory.

Pinned helper build SHA-256:
`68228b887f68b06d4aca742b36ba127863b30bd87bd6e9761bcb841df637f4b3`.
All 32 tests / 149 assertions passed; eleven compiled stdio cases exercise long
budget acceptance and out-of-range rejection without an account; complete
1,048,337-byte stdout drain passed. Four upstream Crypto/Bun type errors remain;
no helper/test type diagnostics remain. Live large-file recovery and release
acceptance are recorded separately in `docs/history/proton-drive-verification.md`.


## Faster publishing: fewer requests, one helper per operation, started ahead (2026-11-10)

A 64 KiB upload with a share link took 15 to 20 seconds. Tracing every request
of the three helper calls showed why: 38 sequential requests to Proton, most of
them repeats. Each helper call re-read the account and folder one request at a
time, the SDK fetched each parent again because entity metadata used NullCache,
and the application hashed the 110 MB runtime (about 0.8 s with Qt's SHA-512)
before every helper start.

Helper changes:

- Node metadata has a second bounded cache. The helper's destination and
  ownership checks read past it in one batch (root, folder and file); the SDK
  reuses that batch for its own lookups.
- The user and address reads start together beside the first Drive read; the
  root share is read as soon as My files names it; a new link's SRP modulus is
  read beside the share's creation.
- Files under 128 KiB use the SDK's single-request upload.
- `--session` answers an operation's requests from one signed-in process. Its
  Drive clients share their caches and their My files and root share answers.
  An upload reuses the destination read of the name check just before it, and
  a name query runs beside the destination read once the folder's keys are in
  the process.
- `warm` signs a session in before its first request.

Application changes: the provider hears of an upload when its action is
invoked and starts a helper with `warm`; the operation's session takes that
helper; the adapter keeps a helper only while every answer is clean; the
runtime's hash verdict is kept per file and first computed in the background.
The helper process is no longer a QProcess, which belongs to one thread, but a
small pipe-and-spawn wrapper that the invoking thread can hand to the
operation's thread.

Requests for one 64 KiB publish: 38 before; 20 with a helper per request; 8
after the warm-up's 5.

Timed on d69 against the live test account with `proton_latency_probe`, the
production adapter and compiled helper. Each row is name check + upload + share
link, in alternating runs. "Nightly" is commit 8662a5fd1 with only the probe's
folder-name allowance applied. "Cold" starts the helper at the first request;
"started ahead" starts it 1.5 s before, as an action's invocation does while a
region is chosen.

| Payload | Nightly | New, cold | New, started ahead |
| --- | --- | --- | --- |
| 64 KiB | 14.5, 18.1, 18.4, 15.8 s | 5.8, 5.3, 3.6, 2.9 s | 2.0, 2.4, 2.4, 2.4 s |
| 1 MiB | 13.8, 19.1, 15.5 s | 9.0, 6.8, 6.4 s | 9.1, 4.4, 8.8 s; then 4.3, 4.4, 7.5, 4.9, 4.3 s |

Means: 64 KiB 16.7 s to 2.3 s (4.4 s cold); 1 MiB 16.1 s to 5.9 s over all
eight runs started ahead, 4.4 s in its five typical ones. Service and uplink
latency varied between runs, so single runs are not comparable; the
alternation is what makes the columns comparable. Above 128 KiB the SDK's block
upload is five sequential requests, and the 1 MiB block alone took 1.7 to 2.0 s
on d69's uplink.

What is left in a started-ahead 64 KiB publish: the name query (about 0.2 s),
one upload request (0.5 to 0.7 s, of which 0.15 s is key generation), and the
link (1.3 to 1.5 s): an ownership read, the share's creation, about 0.55 s of
Proton's own password hashing on d69 (two bcrypt hashes and a 65 MB iterated
key derivation), the link's creation and a second ownership read.

Every run ended `absent`, `uploaded`, `shared` and `revoked`. Sharing requires
the ownership check to read back the publication marker, so the single-request
upload stores it. 51 helper tests, 12 compiled stdio cases, 3 compiled session
cases and the stdout drain pass in provisioning; `proton_transport` (45 cases,
11 new for kept helpers and helpers started ahead), `proton_contract` (31) and
`test_operations` (122) pass on d69. Type checking reports only the three
upstream Crypto stream declaration errors.

The rebuilt helper is
`3a5167cbe44c854b53d10a40e1e91f5094dc2d1cf4f950213dcb970b21324d48`, reproduced
by two provisions on d69. `SOURCES.json` binds it and its overlay sources. The
native relink proof and the desktop/resource acceptance describe helper
`9fd4d72f8635`: both are open gates again, and their flags are off, until they
are repeated for this helper.

Not done, with reasons: Bun's experimental HTTP/2 client and pre-connect API;
running the link's password hashing on another thread; raising the SDK's
128 KiB single-request limit; and keeping a helper alive between operations,
which the idle memory gate rules out.

## Faster publishing: a chosen API connection, link work beside the transfer (2026-11-11)

A started-ahead 64 KiB publish took about 2.3 s on a good run after the change
above, and 4 to 5 s on the lab desktops. Tracing about 150 live publishes on
d69 showed three things left.

**Proton answers each connection from one of several backends, and stays with
it.** On 24 new connections, the second read of `/core/v4/addresses` took
161 to 183 ms on six, 327 to 389 ms on six and 545 to 704 ms on twelve. The
network round trip (120 to 136 ms by HTTP/2 ping) and the unauthenticated
`/tests/ping` (about 140 ms) were the same on all of them, so the difference
is the service's own time. Ten name checks in one helper stayed in one band
for all ten: 178 to 197 ms in one process, 350 to 479 ms in another. Returning
the service's `Session-Id` and `Tag` cookies did not pin new connections to a
backend. The compiled `fetch` pools connections and gives no say in which one
carries a request, so a publish's requests in sequence were as slow as the
connections they happened to get. Bun 1.4.4's `fetch.preconnect` throws
`Invalid port` for every address form tried.

**The link's local work ran with nothing in transit.** After the share's
creation the SDK spent about 0.48 s before it could send the link's request:
two bcrypt hashes (about 0.1 s each), the SRP modulus read, and the share's
session key wrapped under the password by an iterated hash of 65 MB (0.25 s).

**A file over 128 KiB opens a new connection to a storage host when its bytes
are ready.** The single-request limit is the service's: a 360 KB file sent to
`/files/small` with the SDK's limit raised was refused with 422.

Helper changes:

- The first GET to the API is sent on six new HTTP/2 connections; the one that
  answers first carries every later API request, and the others are closed. A
  first answer more than 0.1 s beyond the connection's ping starts a second
  round of six in the background. The ordinary client takes over for the rest
  of the process when no candidate connects or answers in four seconds, when
  the first answer is not a 200 or a 401, when a proxy is configured, or when
  any request on the kept connection fails. A failed GET and a request the
  service did not act on (a refused stream, or one opened after the last
  stream named in a shutdown) are sent again on the ordinary client. Bun 1.4.4
  reports a reset stream's code as 0, so the refused-stream case is covered by
  a scripted connection in the tests, not by a live reset.
- An upload told that a link follows hashes the link's password and reads the
  modulus while its bytes are in transit; the session key is wrapped while the
  share's request is in transit. The password is the SDK's own generator's,
  called ahead through `sharing.management.cryptoService`; an SDK without it
  there makes links as before, and a test fails provisioning.
- An upload's answer names its storage host, and an upload request may name
  one, which the helper connects to while the draft is made (for a file of one
  block only, see below). Of 36 block
  uploads 26 went to `fra-storage` and 10 to `zrh-storage`; a hint that named
  the other host cost nothing. With the right host and the connection ready
  60 ms or more before the block, the block's request took 1.10 to 1.22 s in
  eight of nine runs (1.85 s in the ninth) instead of 1.42 to 1.56 s. A HEAD
  does not leave a reusable connection in the pool; a GET read to its end does.
- A token refresh no longer makes the account code read the user and the
  addresses a second time (two requests in sequence, 1.2 s in the trace that
  showed it). This is covered by a test against the pinned `Addresses` class;
  no later run began with an expired token.

Application changes: an upload request says whether the operation's link
follows; the provider keeps each account's last storage host in memory and
names it in the next upload; and an operation invoked while another's session
has the account takes over that session's helper when it ends, instead of
starting one.

Tried and not kept: skipping the ownership read before the link when this
helper had just uploaded the file. The SDK then reads the file itself, so no
request was saved, and the read stayed.

Timed on d69 against the live test account, in alternating runs of the nightly
helper (commit 4f80bcfff, `3a5167cbe44c`) and this one through one driver, each
started 1.5 s ahead. Seconds from the name check's request to the link's
answer; every one of the 32 runs ended `absent`, `uploaded`, `shared` and
`revoked`.

| Payload | Nightly, mean (lowest to highest), n=8 | This change, mean (lowest to highest), n=8 |
| --- | --- | --- |
| 64 KiB | 2.66 s (2.04 to 4.19) | 1.73 s (1.65 to 2.01) |
| 360 KB | 5.30 s (3.96 to 6.77) | 3.09 s (3.00 to 3.26) |

| Stage, mean | 64 KiB nightly | 64 KiB now | 360 KB nightly | 360 KB now |
| --- | --- | --- | --- | --- |
| Name check | 0.27 s | 0.19 s | 0.31 s | 0.19 s |
| Upload | 0.74 s | 0.64 s | 3.09 s | 1.98 s |
| Link | 1.64 s | 0.91 s | 1.89 s | 0.92 s |

The 360 KB runs named `fra-storage` as the last storage host, as an
application's second upload would. Through the production adapter and the
compiled helper (`proton_latency_probe`, no storage host known), three 64 KiB
publishes took 1.71, 1.75 and 1.72 s and two 360 KB ones 3.41 and 3.41 s.

Before the connection was chosen, the link work and the storage connection
alone gave 2.77 s to 2.62 s (64 KiB, n=15) and 4.82 s to 4.52 s (360 KB, n=12)
on the same account: the requests' own time on slow connections swamped them.
Adding a 0.48 s idle wait before the link's request did not make that request
faster (n=8 each), so the service does not need the pause the local work used
to make.

What is left in a started-ahead publish: one round trip for the name check,
one request or five for the upload, and four in sequence for the link (the
ownership read, the share, the link and the second ownership read), each about
0.18 to 0.26 s on a fast connection from this lab.

75 helper tests, 12 compiled stdio cases, 3 compiled session cases and the
stdout drain pass in provisioning; `proton_transport` (54 cases: upload hints
and nine for a session's helper passing to the next operation), `proton_contract`
(31) and `test_operations` (122) pass on d69. Type checking reports only the
three upstream Crypto stream declaration errors.

The timings above were taken with helper `c99f3c9fb468`. Three changes
followed them.

From review: a link preparation belongs to its account and is ended by
cleanup, so one that has not started, or is still drawing its password, is
never hashed or kept. A request for another origin is handed to the ordinary
client as it came, without a copy being made of it.

From the first desktop acceptance of this change
([record](https://github.com/patrick-hudson/put.gd-evidence/blob/c0a3ff1cb04bc6dd96a7242dcd1094775fcc58e5/records/2026-11-12-proton-chosen-connection-acceptance/README.md),
helper `ed95dc4a6d20`), which passed its Proton cases and found two faults:

- Two uploads invoked one right after the other still started two helpers on
  all four desktops. The second asked while the first's helper, started ahead,
  had not been taken yet, and that case registered nothing. It registers now
  (a test for it was removed with the helper reuse cases in #1422).
- 8 MB uploads took 7.6 to 12.9 s in their upload stage, against 5.0 to 6.2 s
  in the previous record. The storage connection opened early was the cause
  for a file of several blocks: its blocks are sent side by side, the block on
  the opened connection started ahead, and the late one crawled. With a storage
  host named, three 8 MiB uploads took 8.6, 9.9 and 10.7 s; without, five took
  4.5 to 6.6 s (the nightly helper in the same minutes: 6.4 to 12.2 s). The
  connection is now opened only for a file of one block. With the final helper
  and a host named, three 8 MiB uploads took 5.2, 8.4 and 5.2 s and opened
  nothing early.

That record's three screenshots in a row showed the early connection helping
on d69 (upload stage 2.10, 1.93, 1.87 s) and not on k72 or m74 (about 2.0 s
each time): it needs the same storage host twice and about half a second
before the block is ready, and neither is certain.

The second desktop acceptance
([record](https://github.com/patrick-hudson/put.gd-evidence/tree/4ac749f86dc322bb91023ad18b31d5c423d1c293/records/2026-11-12-proton-chosen-connection-acceptance-round2),
helper `e1237d260f4c`) showed both faults gone: one helper for two uploads
invoked together on all four desktops, and 8 MB totals of 8.2 to 8.9 s. None of
24 screenshots was black; what made one black in the first run was not
established, and this change does not touch capture. It left two questions.

- **One link ended `unknown`.** On k72, one screenshot of 63 publishes was
  uploaded and then got no link: the ownership read 0.4 s after its upload came
  back as not known to be its own, with no error, and the same read minutes
  later said it was. On d69 the read was `own` every time in 80 uploads read
  back at once on the same connection, and in 72 uploads read back on another
  connection (two fast, three medium, one slow). It was not reproduced and its
  cause is not established. Two changes follow from it, neither shown to be its
  cure. A connection is no longer replaced by a faster one once a request is
  about to change something, so a change and the reads after it reach one
  backend. And a file this process uploaded within thirty seconds, read back
  incomplete with no error, is read again up to three times, 0.3 s apart, before
  that is believed.
- **8 MiB against nightly in the same hour.** The acceptance run's single
  samples, this change first and nightly straight after, had this change's
  upload stage 0.2 to 1.1 s longer on three desktops and its totals 0.3 s
  shorter to 0.9 s longer. Order-balanced on d69 (new, nightly, nightly, new,
  twice): this change 4.5, 4.7, 6.5 and 11.6 s, nightly 6.2, 8.3, 9.9 and
  11.2 s. With the five alternating pairs above, nothing shows this change
  slower for large files; one upload's time here varies by more than the
  difference.

The third desktop acceptance
([record](https://github.com/patrick-hudson/put.gd-evidence/tree/0e94369f0480c65c990387496e85666809a30685/records/2026-11-12-proton-chosen-connection-acceptance-round3),
helper `42e1decb6d71`) had every link end `shared` (64 of 64), no black
capture in 24, and 15 of 15 cases on d69, k72 and m74 (9 of 15 on f44, whose
six capture cases need the GNOME extension an unpacked AppImage lacks). Its
order-balanced large-file samples had this change's 8 MiB totals at 8.2 to
10.5 s and nightly's at 9.6 to 17.7 s. It found one more fault: on k72 two
uploads invoked 31 ms apart used two helpers. The second invoked got the
account first and took the helper the first had started; when it ended, only
its own registration was left, because the first had withdrawn its
registration on starting a helper, so the helper was retired and the first
operation started another. Every operation now stays registered for as long
as it lives. Two tests, one with a row for each order and one running two
operations on threads ten times, failed on the code before this fix and passed
with it. #1422 removed both with the other helper reuse cases;
`test_proton_transport.cpp` now keeps `sessionKeepsOneHelperUntilItIsReleased`
and `accountBusyNeverDispatches`, which hold one helper to one session and
refuse a second request on the same account. This change is in the
application only: the helper is the same.

Through the production adapter and the final compiled helper, two 64 KiB
publishes took 1.76 and 1.76 s, two 360 KB publishes 3.44 and 3.52 s and one
8 MiB publish 5.71 s.

The rebuilt helper is
`42e1decb6d718e2640f0a419b3d135a3755f65a27e66682126ed16a2f6581065`, reproduced
by two provisions on d69. `SOURCES.json` binds it and its overlay sources. The
native relink proof and the desktop/resource acceptance still describe helper
`9fd4d72f8635` and remain open gates (#1399).

Not done: a publish that begins with an expired token.

## A keychain exchange that goes wrong for one process (#1418, 2026-11-12)

On k72 (Kubuntu 26.04, secret service `ksecretd`), with Bun 1.4.4 and nothing of
put.gd involved, 700 new processes each read the lab session's entry once: 692
got its value, 5 were refused with `Client public key size is invalid (code:
16)`, and 3 were answered with nothing. From one long-lived process the same
entry was read 400 times without a miss. In the application these were the
helper's `keychain_unavailable` (seen once with nightly) and
`authentication_required` for a connected account: 2 of 93 link revocations with
#1414's build and 1 of 93 with nightly failed that way, each within 0.32 s
([record](https://github.com/patrick-hudson/put.gd-evidence/tree/dbcfca8d16ac7ebf61191dc6314e8138f2eaf07f/records/2026-11-12-proton-k72-revoke-reliability)).

Reading again in the same process, up to four times, turned every refusal into
a value on the second attempt (5 of 5) and no empty answer into one (3 of 3
stayed empty). So:

- A refused read or write is made again in the helper up to three times, 30,
  90 and 240 ms apart. That covers the write after a token refresh, where a
  session not saved is a session lost.
- A helper that finds no session answers `session_unread` and changes nothing.
  The application asks once more through a new helper, with
  `sessionRetry:true`, and that helper believes what it finds. The compiled
  helper, asked about a reference that was never connected, answers
  `session_unread` and then, told so, `authentication_required` as before.

77 helper tests pass in provisioning with the 12 stdio and 3 session cases;
`proton_transport` (58 cases, four for the replaced helper), `proton_contract`
(31) and `test_operations` (122) pass on d69. Through the production adapter
and the compiled helper, two 64 KiB publishes took 1.72 and 1.75 s.

The rebuilt helper is
`d4bea9c8a1cdaffa6ae4efc7489bb6eb5c70720277950fe6999e6ba466b4555e`, reproduced
by two provisions on d69. `SOURCES.json` binds it and its overlay sources; the
native relink proof and the desktop/resource acceptance remain open gates
(#1399).

Not shown here: the failure rate in the application with this helper. Two
fresh helpers both answered with nothing would be about one start in 65,000 at
the rate measured.

## A link after upload reported `changed` for put.gd's own file (#1399, 2026-11-13)

The desktop acceptance of #1399 on m74 (Cinnamon X11, nightly 26.1113.4757,
helper `d4bea9c8a1cd`) had one 64 KiB upload end `uploaded` with its link
`changed` and no link
([record](https://github.com/patrick-hudson/put.gd-evidence/tree/1c5cd560aba11e20758ee317da29256db610a87e/records/2026-11-13-proton-relink-1399),
operation `1eb49f84`). Nothing had touched the file; the same case repeated at
once passed, and a later inspection answered `private`.

What happened, from the record and the code:
- Inspection found no link on the file, and a link the helper makes is never
  taken back, so the link was never made: the read before it said the file was
  not put.gd's own, as `missing` or `foreign` (both become `changed`).
- The resident logged 2.558 s from the upload's end to the link's; the seven
  other 64 KiB links in those m74 runs took 0.94 to 1.63 s. One first read
  of `foreign` would have answered in about 0.3 s. 2.56 s fits four reads that
  each had to list the folder (the `missing` path) with the three 0.3 s pauses
  of the earlier fix: the file was not returned for at least 2.2 s after its
  upload.
- The pinned SDK leaves a file the service returns without its active revision
  out of a batch read, as a draft, so that read is `missing` too. A revision
  returned without its extended attributes is read with no metadata and a valid
  author, which `classifyNode` calls `foreign`; the earlier fix did not read
  that again, so it would have become `changed` at once.

Live on d69, the helper from source with a preload that recorded, for the file
just uploaded, whether each read returned it, with its revision and its
metadata (no ids, names or bodies), 196 synthetic uploads, all removed after:
- 120 publishes of 64 KiB, alternating a link and six reads back to back: 600
  reads, every one whole; the first came 183 to 371 ms after the upload, on the
  upload's own connection every time.
- 40 more with six new connections reading the file as well: 200 reads of the
  helper and 373 on new connections (answered 0.45 to 0.96 s after the upload),
  every one whole.
- 24 publishes of 200 KB (block upload and commit): 120 reads, every one whole.
- 10 publishes with the fixed helper: 5 links in 0.95 to 0.99 s, one read
  before and one after each, as before.

The early read was not reproduced (two sightings in desktop acceptance, the
other #1414's on k72, none in these 196), so the patience is sized from the
record: at least 2.2 s on m74.

The fix: for the file this process uploaded within thirty seconds, a read the
service answered without an error that did not return the file, could not tell
whose it is, or returned its own revision with no metadata at all
(`revisionWithoutMetadata`), is made again up to five times, 0.25, 0.5, 1, 2
and 4 s apart: about ten seconds of reads, 4.5 times the longest seen. A read
that shows another revision, name, folder or trash is believed at once, and
any read with a service error is not repeated. A link is still returned only
after a read after the link that proves the file's revision and marker are
put.gd's. A file that still reads early gets no link and is `unknown`.

Why `unknown` and not `changed`, from the application: `changed` shows
**Share link changed** in History, disables Share, clears the link intent and
leaves Retry with nothing to do, so the user needed Inspect link and then
Share. `unknown` shows **Sharing outcome unknown** and keeps the intent; Retry
inspects the file and, finding it private, the next Retry makes the link, and
Inspect link then Share works too. Both leave the operation partial, and the
notification reads "Completed with a problem" and "Upload failed." with
nothing copied.

`runtime.test.ts` keeps one test for this, rewritten: a just-uploaded file read
first not returned, without its revision, or with its revision and no
metadata, is read again and ends `shared` with its link; another revision ends
`changed` with no link after one read and no change; a file that stays early is
`unknown` after six reads with no change; a file uploaded earlier is believed
on its first read. It failed on the nightly helper (`changed` for the revision
without metadata). 77 helper tests pass in provisioning with the 12 stdio and
3 session cases.

The rebuilt helper is
`34dda9fa8550029058b84b95f3a8bbb97f8c377fdd68007bfedf5d4dab21c09b`, reproduced
by two provisions on d69. `SOURCES.json` binds it and its overlay sources; the
native relink proof and the desktop/resource acceptance remain open gates for it.

Not shown here: the fix against a real early read, which was not seen in these
runs. The test drives each early shape through the SDK double.

## A link password the keychain fails to save on KDE (#2314, 2026-12-03)

Found while chasing a Tier 1 session-check failure on k72 (#2313). The account
session already hands over to a fresh helper when a new process's keychain
exchange goes wrong (#1418, above). Saving a link password and reading one for
a new link did not: they reported `keychain_unavailable` at once.

On k72 (Kubuntu 26.04, `ksecretd`, libsecret 0.21.7), with the desktop lock and
synthetic entries only, each save went to a new reference as Settings makes them,
each in a new helper process. Like the application, a `session_unread` answer
was asked once more by a new helper with `sessionRetry:true`. Afterwards one
long-lived process read every entry back.

| Helper | Saves | Failed | Entries afterwards |
| --- | --- | --- | --- |
| nightly 26.1203.8061 | 1500 | 5 `keychain_unavailable` | 1495 correct; each failed save left an entry with wrong bytes |
| first version: hand over only | 1500 | 9 `reference_in_use` after `session_unread` | not checked |
| second version: replace a non-JSON entry | 1500 | 1 (both helpers failed) | 1499 correct |
| this fix: save elsewhere, never replace | 1500 | 0 | 1492 correct where asked; 8 handed over, each saved correctly under a new reference, the asked one keeping its leftover |

- A refused save is not empty: in all 5 the service stored bytes decrypted
  under the wrong session key. So the second helper finds an entry that isn't
  the password. Nothing tells that leftover from an entry someone else made (a
  reference comes from the caller), so no entry is replaced. The helper told
  `sessionRetry` saves under a new reference and returns it; a first helper
  still answers `reference_in_use`.
- No save that reported success stored wrong bytes (all checked in each run).
- The second version's one double failure was a second unlucky process: the
  same request saved that reference 5 times out of 5 afterwards.
- An earlier count with the nightly helper re-saving one existing entry: 17 of
  1500 failed.

`runtime.test.ts` adds two tests: a link password read as nothing hands the
share to a fresh helper with no change made, and where a save goes for each
entry found, first helper or told `sessionRetry`. 79 helper tests pass in
provisioning with the 12 stdio and 3 session cases.

The rebuilt helper is
`6ad0fbc08dcf81f374826adeffd028dbde9ef3bd33edbcee584fd756614dad4b`.
`SOURCES.json` binds it and its overlay sources. Its native relink proof and
desktop/resource acceptance (#2317) are in "Helper 6ad0fbc0: native relink and
P6 (#2317)" above.

## Reads join the first connection choice (2026-12-08)

A cold helper sent `GET /core/v4/users` and `GET /drive/v2/shares/my-files` a
whole round after `GET /core/v4/addresses`, because every request waited for the
six-connection race on the first read (2026-12-08 baseline, helper 148d4c62 on
d69). A GET for the API origin that arrives while the first choice is open is now
sent on every candidate too and answered from the winning connection's stream;
anything that is not a GET still waits. No winner sends a joined read to the
ordinary client; a joined read whose stream on the winner fails, or is answered
421, 426 or 505, retires that connection and is sent once on the ordinary client;
a cancelled one ends its streams at once. A cold start now sends each of its three
reads on all six candidates, eighteen streams where there were six and then two,
all with the same token.

A joined read answered 401 is handed on like any other. In the pinned account
client (`ApiClient.refreshSessionIfPossible`, upstream
`incubating/account/js/src/apiClient.ts`, and `Credentials.setSessionInfo`, which
holds a new token before it saves it), requests refused with the token that is
still current share one refresh in flight, and a request refused with a token that
has since been replaced is sent again without a refresh. A 401 that arrives after a
refresh has failed can start another refresh with the same refresh token; that was
so before this change. Joining makes a cold start's refusals arrive together,
sharing one refresh, instead of a round later.

`runtime.test.ts` adds 9 tests through the real `fastestConnectionFetch` with
scripted connections: joined reads answered from the winner and sent on every
candidate while a POST is sent once after the choice; no winner; a failed stream on
the winner; a joined read cancelled before the choice; a first 401 with two joined
reads making one refresh through the pinned `ApiClient` and `Credentials`; a joined
read answered 421, 426 or 505 on the winner; one cancelled after the choice, before
its own answer, which rejects with its abort and is not sent again; no candidate
connecting before the choice times out (80 ms in the test), the first and joined
reads each sent once on the ordinary client and every candidate stream ended; and a
joined read still unanswered on the first winner when the second round replaces
that connection, answered on the stream it was sent on. Each of the last four
failed with the join broken the matching way (the status check ignored; the abort
swallowed; the joined stream not tied to its own signal; no decision without a
winner, which timed out; joined streams not ended with the race; the old connection
destroyed instead of closed; a resend after the replacement) and passed restored;
none found a defect. 88 helper tests pass in provisioning on m74 (79 before), and
the 9 join tests passed 15 reruns each.

Live check on d69 with the lab session, the helper from source under a
metadata-only trace (method, path shape, milliseconds), the old (148d4c62 sources)
and new helper alternating, a new `--session` helper per publish: 16 of 16
publishes uploaded, shared and revoked. The new helper in that run also held the two
changes below; neither touches the warm path these rows measure. Milliseconds, mean
(range), n=4 each:

| | 64 KiB old | 64 KiB new | 360 KB old | 360 KB new |
| --- | --- | --- | --- | --- |
| users / My files start after addresses start | 483 (465–516) | 5 / 9 | 487 (468–504) | 5 / 8 |
| spawn to warm answer | 1079 (1045–1141) | 912 (883–937) | 1088 (1066–1122) | 992 (901–1258) |

This is a sanity check, not the before/after benchmark.

Two further changes were built, reviewed and set aside; they are kept on branch
`perf/proton-helper-read-ahead-set-aside` (5fd265912). Starting the link's first
ownership read when the upload completes would have saved about 50 ms per link. It
was set aside because that read can begin a token refresh which is cut off when the
application closes the helper's input and the process exits before the new token
is saved, losing the account; because its answer was accepted for a share arriving
up to 30 s later, so a change could be authorized by an old observation; and
because a stalled started-ahead read could use up the share's whole deadline with
no fallback. It stays set aside; do not build it again without answering these.

The second, the ownership read after a new link sent beside the link's own request,
was later taken by the owner's decision with its trade accepted; see the next
section.

The rebuilt helper is
`bedc910c9fde2829da29763a0b3d1f117fc4939bb088766d1c5e6a5fd75f99dd`, provisioned
on m74 before and after `SOURCES.json` was edited. `SOURCES.json` binds it and its
overlay sources; its native relink proof and desktop/resource acceptance are open
gates.

## The post-link read beside the link's request (2026-12-08)

Patrick, the project owner, decided on 2026-12-08 to take this change (H2 of the
speed campaign) and to keep the read at upload completion (H1) set aside for the
reasons above. For a new link on a file this helper has just uploaded, the ownership
read that followed the link's answer is now sent while the link's own request
(`POST /drive/shares/:id/urls`) is in flight. The trade he accepted: a change someone
else makes to that file after that read and before the link's answer is not seen
before the link is returned. The window is as long as the link's request takes; a
slow request, or one sent again after a token refresh, makes it longer.

It was rebuilt from 0dc745874 without anything of H1, with three tightenings:

1. **Sent after the link's request, not before.** 0dc745874 started the read as the
   request reached the HTTP client. The read now starts `AFTER_DISPATCH_MS` (25 ms)
   later, the mechanism that already wraps the share's session key beside the
   share's request. The 25 ms timer is a heuristic, not an acknowledgement from the
   transport: the hook runs before the request is handed on, and the kept
   connection reads the request's body before it opens its stream. In the pinned
   account client nothing else waits in between (no hook runs before a request; a
   refresh runs only after a 401 answer), and the connection was settled before the
   share. In the live traces the read started 25-28 ms after the link POST's stream
   opened, never before it. A stream-level hook exists only on the kept connection,
   not on the ordinary client, so it would still need this timer behind it. The
   hook fires once, is cleared on every exit from `share`, and a call not yet made
   when the link answers is dropped.
2. **Only a whole `own` answer stands.** The read beside the link replaces the read
   after it only when it ended without an error and found the file this
   publication's own. Any other answer (early, unknown, failed, missing, another
   revision, renamed, moved, trashed), or none within one second of the link's
   answer, is read again after the link with the existing re-read pauses. So on a
   successful link, a verdict other than a clean `own` comes from a read made after
   the link's answer; when the link fails no ownership read follows, as before.
3. **Only where it applies.** Only `create` on a file this process has just uploaded
   (the existing `justUploaded` test) reads beside the link. Inspect, revoke, a link
   made for a file not uploaded just now, and a link the SDK updates without a new
   link request read after their change. The read beside the link is stopped
   (aborted) whenever it is not used, and stops holding the entity cache's `fresh`
   window when it is stopped (see the bound below).

In the pinned SDK (0.25.0, `internal/sharing/sharingManagement.ts`), the link's
request is the last step of `shareNode` (`shareViaLink` → `createURLAccess`). Once it
is sent, `shareNode` only waits for its answer and builds the result: it makes no
entity-cache lookup and no further request in that window, so the read beside it,
during which the entity cache answers nothing, cannot cost the SDK an extra request
or a failure.

`runtime.test.ts` adds 8 tests: the client hears the link's request once, 25 ms after
it arrives, and nothing else, and a stopped hook drops a call not yet made; through
that hook the read is sent at least 20 ms after the link's request and before its
answer; a whole `own` beside the link stands and the share makes exactly the
requests of the read after the link (two batched file reads); another revision,
name, folder or trash beside the link is read again after it and the result equals
the path before this change; early, missing and failed reads are read again after
the link with their pauses, and one still early ends `unknown` as before; inspect,
revoke and a link for an older file read after their change; the read never
holds the cache past its share (when the link fails while it is in flight, the
share waited for it then; since the bound below it is stopped and not waited for),
and a later link request starts none; and, named for the trade, a change after the read beside
the link and before the link's answer is not seen. Each failed on d136896a3's
`runtime.ts` and `account.ts` and passes on this change. 96 helper tests pass (88
before), three times in a row on d69 and in provisioning; `tsc --noEmit` is clean.

The campaign's benchmark (2026-12-08 05:55-06:01 UTC, d69, traced source runs,
12 same-round pairs per size) measured 0dc745874 against the same tree without it,
both carrying H1: the share stage was 244 ms shorter at 64 KiB and 221 ms at 360 KB
(paired medians; every one of the 24 pairs faster). Caveat: that variant started the
read at the request with no delay, carried H1, and ran from source, not compiled.

Live check on d69 with the lab session (06:55-06:57 UTC), d136896a3's sources and this
change alternating from source under a metadata-only trace (method, path shape,
milliseconds), a new `--session` helper per publish (warm, checkName, upload with
`linkFollows`, 50 ms pause, share create, share revoke), 6 publishes per size and
variant. All 24 ended absent, uploaded, shared and revoked. Milliseconds, mean /
median (range):

| | d136896a3 (n=12) | this change (n=12) |
| --- | --- | --- |
| share create, request to answer | 939.5 / 936.8 (891.5-997.1) | 766.3 / 748.0 (704.4-834.0) |
| post-link read start after the link POST's start | 231.0 / 228.0 (192-275) | 26.1 / 26.0 (25-28) |
| post-link read start after the link's answer | 1.2 / 1.0 (1-2) | -231.8 / -217.5 (-313 to -170) |
| ownership reads per link | 2 in all 12 | 2 in all 12 |
| requests during share create | 4 in all 12 | 4 in all 12 |

The read never started before the link's POST. Paired by round, the share stage was
189 ms shorter at 64 KiB (median 200, range 67-290) and 157 ms at 360 KB (median 169,
range 93-210); the 25 ms wait accounts for part of the gap to the benchmark's
figures. This is a sanity check, not a benchmark.

The rebuilt helper is
`fd5f45676a853f303d278b2726056adbca45e7ab07269f19c54e63b7a57a0228`, provisioned on
d69 before and after `SOURCES.json` was edited. `SOURCES.json` binds it and its
overlay sources (`runtime.ts`, `runtime.test.ts`, `account.ts`); its native relink
proof and desktop/resource acceptance are open gates.

### A bound on the read beside the link (review fix, 2026-12-08)

Review found that the read beside the link shared the share request's lifetime with
no bound of its own, and `share` waited for it on every path. A link refused while
that read was stalled, or inside the SDK's retry delays, waited for it, and the
request's deadline turned a known refusal into `request_timeout`; a link that
succeeded while the read was stalled waited until the deadline instead of making the
ordinary read after the link. Neither wait existed before this change, and a speed
shortcut must fall back to the previous path, never add a way to fail.

The read beside the link now has its own `AbortController` (combined with the
request's), passed through `readFile`, `readDestination` and `readNodes` (only that
plumbing was taken from the set-aside H1 commit b2c523fa3).

- When the link's request fails, `shareNode` throws or the request is aborted, the
  read is stopped and not waited for; the share returns exactly what d136896a3
  returned for that failure, with no ownership read after it.
- When the link has answered, the read is used if it has already ended as a clean
  `own`. If it has not ended, the share waits at most `BESIDE_LINK_WAIT_MS` (1000 ms)
  more and uses it if it ends as a clean `own` in that time; otherwise the read is
  stopped and the ordinary read after the link (`ownershipAfterUpload`, with its
  re-read pauses) is made, as d136896a3 does.
- No path leaves an unhandled rejection (the read's promise maps every outcome to a
  value), a timer (the bound's timer is cleared in a `finally`, the link hook in
  `share`'s `finally`), the hook, or the entity cache's `fresh` state set after
  `share` returns.

The cache's `fresh` state: the pinned SDK checks a request's signal only before each
attempt, and its retry waits (`waitSeconds`) ignore it, so a stopped read can stay
pending for a whole retry delay. `RequestCache.fresh` was one boolean, so such a read
ending later would have set the cache answering again while the read after the link
was still in flight. `fresh` now counts the reads under way (the depth count from
b2c523fa3, with its test) and takes the read's signal: a read stopped by its signal
ends its hold on the cache at once, exactly once, and its own later end changes
nothing. So a stopped read's `fresh` ends before the ordinary read after it starts,
and cannot end that read's. A stopped read can still have a token refresh under way
inside the account client; stopping the read does not cancel it, and in a `--session`
process it completes and is saved while the process lives. That was noted in the code
and left alone here; the next review fix (below) makes a session helper wait for it
before it exits.

Two review points were judged not to need code:

1. *The read beside the link can start a token refresh that a deadline cuts off.* The
   link's own request is sent 25 ms earlier with the same token, so an expired token
   is met and refreshed by the link's request, as it was before this change.
2. *The read shares the SDK's consecutive-429 counters with the link's request.* It
   would take fifty consecutive refusals to matter.

Tests: `runtime.test.ts` adds three and changes one. A link refused (permission
denied by code 2011, HTTP 403, rate limited) while the read beside it never answers,
even when stopped, returns the same result as without that read, in well under
400 ms, with the read stopped; a link refused before the read is sent sends none. A
link answered while the read beside it never answers waits the injected bound, stops
that read, and the read after the link decides (`shared` or `changed`, equal to the
path without the read beside it). A read beside the link that ends `own` within the
bound after the link's answer is used with no further read and is not stopped; one
ending past the bound is stopped and the read after the link decides. After each,
the next request of the same process (a `stat`) makes a fresh read (the cache answers
nothing during it) and the cache answers again afterwards. The test of a link that
fails while the read is in flight now expects the share to answer without waiting
for it. `crypto-cache.test.ts` adds b2c523fa3's overlapping-reads test and one for a
stopped read. The bound is a parameter of `share`, so no test waits a real second.
All six failed on 9e26e90a0's `runtime.ts` and `crypto-cache.ts` (the two stalled
cases by timeout) and pass on this change. 101 helper tests pass (96 before) on d69,
directly and in both provisionings; `tsc --noEmit` is clean;
`tools/proton/test_redistribution.py` passes (15 tests); after a dev build,
`ctest --preset dev -R 'proton|operations'` passes 4 of 4 with the new helper.

Live check on d69 with the lab session (08:43-08:44 UTC), this change from source
under the metadata-only trace, a new `--session` helper per publish (warm,
checkName, upload with `linkFollows`, 50 ms pause, share create, share revoke), 4
publishes per size. All 8 ended absent, uploaded, shared and revoked. Milliseconds,
mean / median (range):

| | 65,536 bytes (n=4) | 360,000 bytes (n=4) |
| --- | --- | --- |
| share create, request to answer | 812.1 / 813.4 (781.9-839.9) | 933.9 / 858.1 (830.4-1189.0) |
| post-link read start after the link POST's start | 27.0 / 27.0 (26-28) | 30.2 / 30.0 (28-33) |
| post-link read start after the link's answer | -203.8 / -199.0 (-262 to -155) | -261.0 / -212.0 (-446 to -174) |
| ownership reads per link | 2 in all 4 | 2 in all 4 |
| requests during share create | 4 in all 4 | 4 in all 4 |

In every publish the read beside the link answered `own` before the link did and was
used; none was stopped. This is a sanity check, not a benchmark.

The rebuilt helper is
`f785a6e6787bc99f004464381da4d7c70a4b48f4d33dd43551a5e79a3130a757`, provisioned on
d69 before and after `SOURCES.json` was edited, with the same hash both times.
`SOURCES.json` binds it and its changed overlay sources (`runtime.ts`,
`runtime.test.ts`, `account.ts`, `crypto-cache.ts`, `crypto-cache.test.ts`); its native
relink proof and desktop/resource acceptance are open gates.

### A session helper finishes a token refresh before it exits (review fix, 2026-12-08)

Review found a way the read beside the link could lose the account. The link's
request passes with the current token; 25 ms later the read beside it is answered
401 because the token expired in between, and the account client asks Proton for a
new session, which replaces the refresh token. The link is then refused, `share`
answers at once, the application closes the helper's input, and a `--session`
helper exited as soon as its input ended, possibly before the new session reached
the keychain. The keychain then held a refresh token Proton had already replaced,
and the account had to be connected again. Before the read beside the link, a
refused link started no read, so nothing was left running. It needs an expiry
inside a 25 ms window, a refused link and the input ending within a few hundred
milliseconds, but it costs the account's sign-in.

The helper now makes its account client as `SessionApiClient` (account.ts), which
records each promise returned by the pinned client's `refreshSessionIfPossible`,
the call its own 401 handling makes, until that promise ends. The promise is made
before the refresh request is sent, and ends only after `Credentials.setSessionInfo`
has saved the new session, or after the refresh or the save failed; so the time
between Proton's answer and the save, when only the client holds the new token, is
covered. At the end of its input a `--session` helper (`endSession` in runtime.ts)
waits until none is left, for at most `SESSION_SAVE_WAIT_MS`, 10 seconds, then
exits. The application lets a helper whose input it closed end by itself for up to
30 seconds (`Helper::finish`), so the helper ends by itself before that kill. With
nothing under way the exit happens within the same call, with no timer and no wait,
as before. `share` still answers at once and still stops the read; `--stdio`, a
passed deadline (`timeout`) and every request's answer are unchanged. A kill still
cuts a refresh off, as it always did: the application kills a helper three seconds
(`KeptGraceMs`) after closing its input when another request is waiting for the
account, and on quit.

Tests: `runtime.test.ts` adds three, with the pinned `ApiClient` and `Credentials`
and a scripted service. A link refused 40 ms after its request while the read beside
it is answered 401, its refresh answered after 30 ms and the new session's save
taking 300 ms: the share answers in under 250 ms with the read stopped, the session's
end does not exit until the save has finished, and the saved session holds the new
tokens. A refresh never answered: the exit comes at the injected bound (60 ms), not
before. Nothing under way: the exit happens within the call. The first two fail when
refreshes are not recorded (the exit as it was before this fix); the third fails when
the exit always waits one timer turn. 104 helper tests pass (101 before) on m74,
directly three times and in both provisionings; `tsc --noEmit` is clean.

The rebuilt helper is
`51b50c9c8f4a6edc6952ba697ba44a449024a7ff3b09d0386d6b2b67b0acf09c`, provisioned on
m74 before and after `SOURCES.json` was edited, with the same hash both times.
`SOURCES.json` binds it and its changed overlay sources (`runtime.ts`,
`runtime.test.ts`, `account.ts`). Its native relink proof and desktop/resource
acceptance passed on 2026-12-08 and are bound there too; see "Helper 51b50c9c:
native relink and P6 (#2459)" at the top of this file.
