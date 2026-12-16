# Nightly raw evidence

The controller archives a small verified subset of logs and synthetic media.
It never deletes raw originals. Quarantine means the file stays where its
receipt points and no bytes go to storage. A count of eligible bytes is
not a prediction of local savings.

## Run and recover

Use the same controller checkout, private store, holds and lock procedures
as [nightly package retention](evidence-retention.md#nightly-packages-and-desktop-results-2614).
Install the matching `putgd-nightly-raw.service` and `.timer` user units
only after integration and a checked plan. The timer schedules archive at
06:00 UTC. Keep the controller's private `archive/references.json` mode 0600.
Start with an empty JSON object. Workers need Pillow for images, plus
ffprobe and ffmpeg for recording review. Missing verification holds the file.

```sh
python3 -I tools/lab/nightly_raw.py plan
python3 -I tools/lab/nightly_raw.py archive --run RUN
python3 -I tools/lab/nightly_raw.py restore --receipt DIGEST
```

A run must pass the package policy before it is considered. Outputs stay
private. The plan gives counts, file sizes and allocation by evidence type.
Overlap reports count byte-identical loose frames found inside the mixed
archive pinned in the completion manifest. Count their logical content
only once. Preserve both copies. Retirement retries compare the whole
attempt tree, and audits and viewers still use loose paths.

Archive prints receipt digests. Keep the controller's `raw-index/` under
its state root. Its receipt maps each digest to one original host, run and
path and a versioned manifest. The remote `v1/raw/` prefix stores only
approved bytes and manifests with opaque location digests, lengths, versions
and checksums. Restore requires the original directory, run identity,
receipts, sidecars and the same approved reference. It reads the pinned
versions back through the controller, verifies them, repeats local admission
and installs exclusively. A changed destination blocks restoration. Retry
the same receipt after an interruption. Preserve all original receipts.

## What can pass

- The controller's exact one- or two-line JSON worker summaries can pass.
  Other logs, mixed archives and unverified desktop frames stay local.
- The four-color functional PNG must match the lab's fixed image byte for
  byte, including its encoding. Every decoded pixel must match its quadrant.
  This fixture is distinct from a desktop screenshot.
- Region screenshots and silent region recordings require an independent
  local visual review of the synthetic scene. The guest's successful pixel
  or motion oracle writes a scene record next to the payload and binds its
  hash in the attempt receipt. It cannot authorize its own upload.

For an independent review use the exact file on the original worker. Check
that the selected area contained only the known moving bars and fixture
clock. Review control provenance throughout capture, including overlays and
notifications, and inspect the container, embedded metadata and every
decoded RGB frame locally. Refuse any unexpected text, missing provenance,
unverified control, ambiguous frame, extra stream, audio or uninspected
metadata. Never send media to an external scanner. Never derive clearance
from file names, a successful test or sampled frames.

Only after that review, an operator can pin the exact file SHA-256 as a key
in the independent controller reference file. The entry records `scene`
as `smpte75-clock`, `controls` as `fixture-only`, and true booleans for
`controlAudit`, `metadataReviewed` and `noFreeText`. For a 600×280 RGB
PNG pin `pixels` as SHA-256 of the decoded RGB bytes in row order. For a
640×320 silent H.264 MP4 pin `frames` as an ordered array of those hashes,
one for **every** decoded RGB24 frame with no resampling. A decoder
difference or any mismatch holds the original. Keep all prior reference
entries for restore. Never populate this file automatically from the scan.
