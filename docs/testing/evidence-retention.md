# Evidence retention

Keep the evidence needed to explain what shipped and reproduce a failure. Test
source and saved test results are different: this policy archives results, not
coverage. Compression changes storage, never a pass/fail decision.

## What to keep

| Material | Retention |
| --- | --- |
| Merged acceptance summaries, source/tree and binary identities, workload parameters, evaluator inputs, original failures, review resolutions, production cleanup receipts | Keep readable and indexed in [put.gd-evidence](https://github.com/patrick-hudson/put.gd-evidence) when sanitized; retain referenced raw evidence |
| Cold source-transfer tar files and large repeated build/test logs | Lossless compression with original and compressed SHA-256, original path, size, mode and restore instructions |
| Latest baseline, active experiment, pending PR/release evidence | Keep directly usable until superseded and reviewed |
| Rebuildable object files and dependency caches | Separate lifecycle decision; verify no active build or installed runtime needs them before removal |
| VM disks, bases, overlays, protected login input, credentials | Excluded from evidence cleanup; use the lab lifecycle rules and verify backing references |
| Synthetic images/databases or diagnostic dumps | Private unless explicitly sanitized; compression does not sanitize content |

Age alone does not justify deletion. A failed attempt can explain the fix better
than another passing run. Keep its first useful error, source identity, command,
expected/actual result and the successful correction. Large repetitive logs can
be archived without retaining every copy inline. Never rewrite historic receipts
or relabel old measurements with a newer documentation commit.

## Where records live

Records live in [put.gd-evidence](https://github.com/patrick-hudson/put.gd-evidence)
under `records/<name>/`. They are add-only; a correction needs an `Evidence-Amend:`
trailer. Publish a record with:

```sh
python3 tools/maintenance/evidence.py publish <dir>
```

The command arrives in the companion code pull request `feat/evidence-publish`. It
validates the record, commits it, pushes it and prints commit-pinned links. The
evidence repository's CI scans for secrets and maintains the index.

A record's own `README.md` is the acceptance summary: what was tested, the host and
session, the exact source and build identity, and the result.
[Verification](verification.md) changes only when the current state or a blocked
gate changes.

Never add files under `docs/evidence`. What remains there is the
[pointer](../evidence/README.md) and two directories this repository's checks read.

## Find the accepted checkpoints

Start at [the evidence index](https://github.com/patrick-hudson/put.gd-evidence/blob/main/records/README.md), [verification](verification.md)
and [memory strategy](../design/memory-strategy.md). Historical experiment documents remain
available, but their unmerged/open-gate statements describe their own revision.
The later source114 record includes replayable, sanitized archives and production
cleanup. Keep that curated record independent of private scratch directories.

## Archive cold local files

`tools/maintenance/archive_evidence.py` uses only Python's standard library. It
accepts explicit `.tar`, `.log` and `.xml` files, not recursive directory deletion. Before invoking it:

1. Confirm the workload is finished; inspect running builds, observers and open
   files. Do not compress files a producer or consumer is still using.
2. Record the selected paths and reason. Exclude pending work, credentials, disks,
   Git checkouts, reusable dependency installations and active benchmark inputs.
3. Use a private manifest outside source exports. Keep the summaries and any link
   index readable; consumers needing the old raw path must restore it first.

Example, from the repository root:

```sh
python3 tools/maintenance/archive_evidence.py archive \
  --root "$PWD" --manifest work/housekeeping/archive-index.json \
  work/old-experiment/source.tar
python3 tools/maintenance/archive_evidence.py restore \
  --root "$PWD" --manifest work/housekeeping/archive-index.json \
  work/old-experiment/source.tar
```

The archive is placed beside its original with `.gz` appended. Every compression
is read back and checked against the original SHA-256 before the original is
removed. The manifest records both hashes, sizes, original mode and modification
time. Changed files, symlinks, existing archives, protected paths and multi-link
files are rejected. Files that do not shrink stay untouched. Restoration verifies
both hashes and refuses to overwrite an existing file; it keeps the archive.
Run on an idle tree with one writer. The tool is not a concurrent archival service.
If interrupted, inspect the manifest and original/archive pair before resuming;
never delete an unindexed original merely because a `.gz` exists.

Tests: `python3 -m unittest discover -s tests/maintenance -v`.

## Storage reports and future passes

Record before/after allocated sizes and manifest totals separately: sparse VM
apparent sizes are not disk usage. Do not move or compress referenced VM bases.
Do not erase branches/worktrees that hold the only measured candidate or unmerged
changes. Current worktrees and open PRs need an ownership check before archival.

The October 12 housekeeping pass kept committed raw evidence in place so its
existing links and replay hashes continued to work; that evidence is now in
put.gd-evidence. The pass compressed selected cold local transfer archives/logs instead. Its private selection and hash index live
under `work/housekeeping/`; these files may contain local paths and are not release
assets. Repeating the same selection is deliberately rejected rather than
silently overwriting the first archive.

## Duplicate screenshots

Screenshots are often already compressed. Recompressing each PNG saves little;
exact-byte deduplication is more useful. Compare SHA-256, not filename, perceived
similarity or image dimensions. Keep unique screenshots and the committed visual
acceptance/failure witnesses. Do not automatically discard different frames just
because the same test passed again.

For cold local duplicates, keep one image per SHA-256 in a private ZIP, with an
index mapping every original path to its hash, size, mode and timestamp. Verify
all archive members and durably save the index before removing any loose files;
rehash each original immediately before removal. A consumer requiring an original
path must restore it first. Compression/deduplication never changes pixel bytes.

The October 12 duplicate-image pass is recorded in the local
`work/housekeeping/screenshot-index.json`, `screenshots.zip` and
`screenshot-result.json`. The saved selection and `dedupe_screenshots.py`
execution record are private operational artifacts, not files to publish.
Do not rerun it on the same output: existing archives are deliberately refused. The index lists every removed
path; each ZIP member is named by that image's SHA-256. To restore one image:

1. Verify the ZIP's SHA-256 against `archive_sha256` in the index.
2. Find the exact original path in `groups`; its group key is the ZIP member/hash.
3. Read that member and verify its SHA-256 and original byte size.
4. Create the original file exclusively (never overwrite), write the bytes, and
   restore its recorded mode and modification time. Keep the ZIP and index.

VM/ISO images are outside this screenshot policy. No visual deduplication,
resampling, lossy compression or automated deletion of unique evidence is used.

### October 12 result

The local pass compressed 25 cold source-transfer archives and consolidated
1,098 duplicate screenshot paths into 432 exact images. Selected artifacts went
from 3,658,742,266 bytes to 2,644,019,624 bytes, saving 1,014,722,642 bytes before
small manifests. This is artifact-byte accounting, not total disk allocation;
the isolated documentation checkout also takes space. Private `summary.json`
records the totals. Two dependency XML inputs caught by the initial inventory
were immediately restored byte-for-byte and excluded from the final archive index.

All archives passed decompression/hash checks, and the screenshot ZIP was
independently read back after consolidation. Seven archive-helper safety tests
passed, as did the preserved source114 saved-evidence replay. No fresh desktop
or live-S3 tests were needed or claimed for this housekeeping change.

## Nightly packages and desktop results (#2614)

On the controller, run these commands from the deployed nightly checkout.
Use the exact directory name from the plan as RUN. Keep all output private.

```sh
python3 -I tools/lab/nightly_archive.py plan
python3 -I tools/lab/nightly_archive.py archive --run RUN
python3 -I tools/lab/nightly_archive.py expire --run RUN
python3 -I tools/lab/nightly_archive.py restore --run RUN
python3 -I tools/lab/nightly_archive.py restore-transfer --run RUN
```

The default plan takes the controller lock and checks local metadata and
worker retirement over the existing pinned connections. It does no uploads
or removals. Candidate sizes are estimates before content verification.
Report file bytes and allocated blocks separately. For net savings subtract
growth in the index and other retained receipts from released allocation.

Archive adds verified packages and a typed run manifest to the private store.
It records attempt outcomes, timings, build and catalog identities, receipt
digests and available cleanup checks. The package job leaves original results,
failure evidence, catalog files, worker attachments and cleanup records in place.
Treat all of them as private. This job never expires remote versions.

Expire includes archive. It downloads the pinned versions into private staging,
checks SHA-256 and reconstructs any indexed transfer through a digest before
removing redundant files. Allow disk space for one run's packages. Keep
`archive-index/` under the controller state root with the original run directories.
It contains per-run version pins and manifests, expiry plans, completion receipts
and, for older transfers retired by this tool, original tar headers.

### Holds and scheduling

New nightly transfers are disposable once all selected hosts have received
their inputs and dispatch has returned. A failed transfer keeps the tar. A
failed test keeps its evidence independently of the transfer. Stable draft
acceptance uses a separate tree and keeps its transfers.

Downloaded packages and eligible older transfers stay for at least seven
full days after completion. The latest release in the published table, newer
work, ambiguous cleanup, incomplete publication, shared files and uncertain
distribution stay local. An unverified or unsealed latest table keeps the
previous baseline protected and pauses expiry. Before using a superseded run for investigation,
take the controller lock and place a `retain` marker in its directory. Keep
it there until all consumers have finished. Coordinate changes with the lab
owner. All maintenance writers and consumers must honor the same lock.
Never edit a historic result to clear a hold.

The private controller configuration directory contains an `archive/`
subdirectory (0700). It holds the bucket name in `bucket`, a 0600 SDK
shared credentials file named `credentials` with only the dedicated default
profile, and a 0600 `policy.json`. The policy has a `holds` array of exact
run names or release tags, `recovery` pointing at the original #2613 recovery
directory and a `history` object keyed by individually reviewed historical
run names. Each entry pins `resultsSha256` and `identitySha256` from the
original results and artifacts identity. New publications write their own
`published.json`. Never auto-enroll unrecognized directories.

Use a private versioned bucket in `us-west-2` with public access blocked,
SSE-S3 encryption (`AES256`) and
no expiration. Limit the controller identity to reads of current and pinned
versions and conditional create-only encrypted writes under `v1/`. The
package job uses `v1/packages/` and `v1/manifests/`. Workers need no storage credentials. Check the controller's system
Python has boto3 with conditional PUT support and that fuser is installed.
Verify a synthetic round trip, the plan and an individual recovery before
enabling the timer.

After integration and coordination, install the matching
`tools/lab/putgd-nightly-archive.service` and `.timer` under the controller's
user systemd units. Check the service checkout path against the nightly
controller. Run `systemctl --user daemon-reload`, then
`systemctl --user enable --now putgd-nightly-archive.timer`. Confirm the next
05:00 UTC run with `systemctl --user list-timers putgd-nightly-archive.timer`.
Inspect `journalctl --user -u putgd-nightly-archive.service` for holds and
failures. The service takes a quiet lease and refuses concurrent controller
work. A missed run waits for the next scheduled window. Disable the archive
timer alone to pause future expiry.

### Recover an indexed transfer (#2613)

Keep the original recovery directory and checksum files unchanged. The
original `./restore` covers only the 38 transfers in the #2613 index. Use
**restore-transfer** for any later retirement with an
`archive-index/<RUN>.transfer` record. It also handles the original 38.

For an original #2613 transfer, if a
package is missing, run **restore** first. It verifies the pinned manifest
and package bytes, fills missing package paths exclusively and verifies the
original transfer digest where indexed. Then use the original recovery
directory's `./restore check RUN` and `./restore restore RUN` under the lab
quiet lease for the original metadata as well as bytes. Alternatively
**restore-transfer** hydrates the packages and writes the exact tar bytes
exclusively in one operation. Recovery stages a full package set before
installing missing files. Allow space for that set, the missing files and,
when requested, the tar itself. A plan marked `partial` needs a restore retry.
New disposable transfers have no recovery index.

If interrupted, retain the plan and receipts. Check existing paths, holds
and free space before retrying the same command. Never overwrite a conflict
or remove a partial run by hand. A completed expiry leaves restored copies
in place. A changed inode during pending expiry requires investigation.

### A forced stop left a quiet lease

A normal service stop unwinds the lease. A force-kill or power loss can
leave it behind. The job refuses to take over even an expired lease. Check
the service status, journal and running archive processes on the controller.
From the workstation inspect the holder with
`python3 tools/lab/desktop_lock.py status HOST --resource quiet`.
Follow [Stale locks](../lab/remote-builders.md#stale-locks). Notify the
holder and coordinator and allow at least ten minutes for a reply. The
coordinator must rule out a live job and confirm the same stale or expired
`nightly-archive` holder and `archive-<hex>` session immediately before running
`python3 tools/lab/desktop_lock.py break HOST --resource quiet --session YOUR_SESSION --reason TEXT`.
Use the coordinator’s own session for `YOUR_SESSION`. The tool records it as
`brokenBy`. The tool checks staleness or expiry without matching a holder ID.
Leave live or ambiguous leases untouched. Preserve the break receipt,
staging files and index, then run the plan again before retrying.
