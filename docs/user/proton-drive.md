# Proton Drive storage

Proton Drive is a provider in the shared upload, retry and history pipeline. The
Qt app in a Proton-enabled build uses a privately packaged executable built
from the official Drive SDK and pinned official account/CLI sources. Users of
that build do not install a CLI, Bun or Node.js. This is a third-party integration, not officially supported by Proton.
The helper starts with the app's environment minus every `BUN_*` variable, so a
Bun setting in your shell (such as `BUN_OPTIONS`) never changes how it connects.
put.gd ships and maintains it as an experimental production integration.
The 2026-10-15 product decision accepts upstream's readiness position; ongoing
compatibility, packaging and user recovery are put.gd responsibilities.
See [building and verification](#building-and-verification) for build checks,
[release gates](#release-gates) for ongoing acceptance requirements and the
[maintenance procedure](#maintenance-procedure) for SDK updates and migrations.
The [2026-10-15 audit](../history/proton-drive-release-gates.md) preserves the earlier
integration decisions and source-specific receipts.

The unmodified official CLI cannot supply the upload receipt this application
needs: its pinned upload command discards completion node/revision IDs and
prints aggregate transfer counters. Its sharing password is an argv option.
The private helper therefore calls the same official SDK directly and retains
the official CLI/account foundation for authentication. It does not reimplement
Proton cryptography. This replaces the initial CLI-only candidate.

In Destinations, add a Proton Drive destination. Non-secret edits save automatically.
Choose **Connect Proton Drive…** and finish sign-in in the browser. Authentication stays in the desktop secret service
under put.gd's own namespace; it does not use the official Drive CLI's session.
Choose a top-level folder in My files or explicitly create a new put.gd folder,
and the selection saves automatically. Settings retain its display name alongside
the folder ID so the picker still shows the selected folder after reopening.
The Refresh folders button beside Upload folder updates a renamed folder’s display
name; uploads use the ID. While put.gd asks Proton for something (the account and
folders, a connection, a new folder or a check), a strip at the top of the page says
what it is loading. It stays while that work runs; if put.gd can't get the work's
status, it asks again without ending the strip. The strip goes when the work
finishes, is refused or is no longer available, or when you show another
destination. While folders refresh, the known account email and selection stay
in place.
Existing configurations without a name keep working. Account setup never uploads a file.

Connect stores the session in the secret service's default collection (the
Secret Service `default` alias). A secret service without one refuses the write,
for example gnome-keyring with no login keyring and no prompt to create a default
one. Connect then fails with "The private keychain is unavailable."
(`keychain_unavailable`), and token refreshes report the same error. Create or
unlock a default keyring, then connect again. KWallet and KeePassXC secret
services were not tested; see [the round-11 evidence](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-20-round11-proton/README.md).

A locked default collection hides your saved session without removing it. Fedora 45's
oo7-daemon leaves its `login` keyring locked after an automatic login, for example. Uploads,
**Check account and folder** and account checks then fail with `keychain_unavailable` and
`details.locked: true`, and say: "Your system keychain is locked, so put.gd can't read the saved Proton session. Unlock the keychain and try again. If Proton still asks you to sign in, reconnect the account." Unlock the keychain (a password login unlocks `login`),
then select **Retry upload** in History or check again. Reconnect only if Proton still asks
you to sign in ([evidence](https://github.com/putgd/put.gd-evidence/tree/6be0f3ec0d73fdb8381a48913fe2689e2981871f/records/2026-12-19-proton-locked-keychain)).

Use **Check account and folder** to check that the saved account and selected upload
folder are still accessible. A successful check shows **Account and folder checked**,
and **Make default** then asks no confirmation. put.gd keeps that result across
closing Settings and restarting. It shows **Configured** again when you choose another
folder or connect the same account again with **Reconnect account…**. Connecting a
different account clears the folder and shows **Choose a folder**. A later upload that
Proton refuses because the sign-in is no longer valid, the connected account changed,
access was denied or the folder is unavailable shows **Needs checking**; a network
failure or timeout changes nothing
([destination checks](../design/configuration.md#destination-checks)). This check is
read-only: it does not verify upload permission, file transfer, or share-link
creation. Its result states those limits explicitly.

Proton enforces each plan's per-file size limit on the server; the pinned SDK sets
none of its own, so import does not reject large files. A file over the limit fails
with `destination_file_too_large_for_plan` (service error 200003), naming the file's
size and the plan limit, rather than `quota_exceeded`, which means the drive or a
sharing limit is full. After either refusal the helper asks Proton whether the file's
name is still free in the folder. Unfinished drafts hold their names too, so a free
name means nothing was created and the item fails; Retry then uploads again without
reconciling. A taken name or a failed check leaves the item unknown until Retry
reconciles it. On a free 5 GiB plan, tested live on 2026-10-20, Proton refused every
oversized file at draft creation with the storage quota (`quota_exceeded`, service
error 200002) before any per-file limit, from 5.5 GiB to 100 TiB, so 200003 was not
observed; see [the round-10 evidence](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-20-round10-proton/README.md).

Sharing is the destination default. Clear that choice for private uploads, or
use Settings → Save & share → Capture output → Different output for some actions to override
publication per action. Private upload
creates no public link and leaves the clipboard unchanged. Existing folder and
member access still applies. Hotkeys remain global app/action settings.

Advanced settings set new-link expiration (0–365 days; 0 means no expiration)
and an optional password. Store the password explicitly in the secret service;
configuration and receipts contain only its reference. Use no link password
clears that reference for future links. Password entry is excluded from retained
UI state and CLI arguments. Old receipts keep their original account, folder,
credential and sharing settings when destinations are edited.

History shows a link's expiry as Proton confirmed it, "Link expires on …".
Once it passes, the row says "Link expired on …" and Copy link and Open in
browser are off. `history.detail` carries the expiry as `shareExpiresAt` and
`share.inspect` as `expiresAt`. Inspecting an expired link never recreates it.

The Proton destination's Advanced link settings include **Request deadline** in
seconds (default 120; range 1–86,400, or 24 hours). It is saved as `requestTimeoutMs` in that
profile's settings. For `upload`, both put.gd and the helper use `max(requestTimeoutMs, 300000)` ms
(at least 5 minutes) for both the stall limit and the finalizing limit. The stall limit counts from
the start of the request and restarts on each strictly increasing byte count, so a slow upload that
keeps moving is never cut off. It switches once to the finalizing limit when the SDK sends its
revision commit after all blocks have finished uploading. All other helper requests keep the
configured whole-request limit, and browser sign-in has a separate ten-minute deadline.
Changes apply to new operations. Explicit Retry may adopt a longer upload/reconciliation deadline
from the current profile only when the provider, account reference, account root
and folder still match. Its attempt budget is saved separately as
`operation.requestTimeoutMs`; the accepted destination, settings and receipt
identity remain unchanged. Lowering a profile deadline does not shorten an
already accepted retry budget. A deadline interruption
reports its reason and active budget (and whether it happened while finalizing)
and preserves an unknown remote outcome.

Retries inspect the original publication before uploading again. Proton hides
unfinished drafts from completed-file listings. If the SDK explicitly reports
an unfinished upload collision and a complete listing proves no completed file
for that candidate, the configured rename policy can choose a new name without
removing the old draft. Unknown or incomplete listings remain unknown. Upload
and reconciliation requests use a stable client UID derived from the account
reference and publication ID, so subsequent attempts can recognize their own
new drafts. Drafts left by older builds are preserved.

History includes current activity through acquisition, preparation, upload, sharing and
clipboard results. Proton reports real SDK transferred bytes as encrypted
blocks finish, with no matching total; the current-operation row therefore shows bytes rather
than an estimated percentage. Counters can include overhead and decrease during
SDK retries. Other providers may report a matching total for percentage display.
The Lift tray uses the same byte observations and acquired source size for an
explicitly labelled estimate when there is no transfer total. This estimate
stops at 99% pending finalization/receipt; it does not change the SDK counters,
the activity row's accounting, or publication evidence.
A full byte count does not establish a completed file or a usable link: those
still require the confirmed receipt and sharing result. Notifications follow
the saved final result, independently of progress updates.

Shared results are Proton share-page URLs, including their complete access
fragment. They are not direct file/embedding URLs. URLs are sensitive: history
and explicitly requested clipboard/API results retain them; diagnostics and
helper errors do not include them.

History can create a link for a private upload, inspect uncertain sharing, or
revoke URL access without another upload. Revocation leaves the file, member
access and downloaded copies in place. Each sharing mutation has a durable
operation ID and intent before the helper starts. Interrupted results suppress
copied links and require inspection; startup does not repeat mutations. A
stale upload completion or retry cannot restore a revoked URL. If inspection
finds no link after an uncertain create, the original create intent and its
expiry/password references remain pending. `operation.retry` inspects an
uncertain link and, when it finds none while that create intent is pending,
makes the link in the same run without reuploading; a link it finds is reported,
not made again. Inspection of a previously shared expired link or
an explicitly revoked link does not restore it. A failed journal commit stops
polling, clears any unconfirmed URL and permits explicit inspection after the
journal becomes writable.

Uploads are create-only. Name preflight uses the SDK's encrypted name-availability
query rather than decrypting every file in the destination. The SDK's atomic
name collision result supports rename or skip; overwrite is rejected. Exact completion node/revision IDs and an
authenticated encrypted publication/checksum marker establish ownership during
reconciliation. Missing requires a complete successful scoped listing; denial
is uncertain. Sharing checks the recorded account, folder, name, node, revision
and marker. SDK link mutations have no atomic revision precondition, so an
external revision change can race the mutation; a fresh post-check suppresses
an unconfirmed URL. For a new link on a file it has just uploaded, put.gd sends
that check while the link is being made, which saves a fraction of a second. A
change someone else makes after that check and before the link comes back,
usually under a second, is not noticed before put.gd returns the link. Do not
treat a link as an immutable revision URL.

Proton can answer a read made straight after an upload as if the new file were
not there yet, or without the details put.gd stored with it. For the file the
helper has just uploaded, it reads the file again for about ten seconds before
it believes such an answer; a read that shows another version of the file, or
the file renamed, moved or in the trash, is believed at once. If the file still
does not read as put.gd's own, no link is made and History shows **Share link
not finished** rather than **Share link changed**, and the notification says
the file was uploaded but its share link could not be confirmed. Nothing is
uploaded again. **Finish share link** on the History row reads the file again
and makes the link in one step, with the expiry and password the upload asked
for; a link that already exists is reported, not made twice, and a file that
changed gets no link. Agents call `operation.retry` with `"scope":"sharing"`
(MCP `retry_operation` with stage `share_link`), which refuses with
`retry_would_upload` while another file of the upload still needs its upload
(#1399, #1496). **Inspect link** only reads: it never makes a link. A row whose
link is uncertain with no link wanted, such as an interrupted inspection or
revocation, shows **Share link status unknown** and offers Inspect link.
After a crash the notification is not shown again, so the History row is where
an unfinished link appears.

Safe remote deletion is unavailable because the SDK does not expose atomic
revision-guarded deletion. The app rejects deletion of a recorded Proton file;
use link revocation or manage deletion in Proton. The helper never empties Trash.

All helper operations for the same keychain reference serialize across put.gd
processes, including token refresh. Each helper loads its own copy of the session,
and Proton rotates the refresh token when it is used. If two helpers refreshed
the same session, the one holding the stale token would be refused and the
official account code would sign the account out and remove it from the
keychain. Live, three parallel helpers finished three uploads 1.7–2.7 times
faster than one at a time. Concurrent Proton uploads are not planned: #176 was
closed as not planned on 2026-10-30. They would first need token refresh
coordinated across helpers. Helper requests use bounded stdin/stdout;
passwords and sessions never use argv.

An upload's name check, transfer and link share one helper process. The helper
signs in once, keeps its connections, and answers each request in turn; the
account stays locked to it meanwhile. The app starts it when the action is
invoked, so it signs in during the region choice, the countdown, the capture and
the sensitive text check; Edit & upload starts it only when the edit is
uploaded. A helper started for an action you cancel ends by itself. An upload
you start while another is still waiting or running takes over that upload's
helper when it finishes, already signed in, instead of starting its own.

After an upload, put.gd keeps the helper ready for 90 seconds, so the next
capture or upload skips its start. A small file's link then arrives about a
second sooner; tests with 3 to 5 MB files showed no overall gain. Meanwhile it is one
extra background process, `putgd-proton-runtime`, using about 83 MB of memory.
It ends by itself after the 90 seconds, and at once when you quit put.gd.
Nothing is needed from you. A kept helper that doesn't answer within 2.5
seconds, or was just slow, is replaced by a new one. History actions use a kept
helper when one is waiting; otherwise they and setup start a helper per request.

Proton answers each connection from one of several backends, some several
times slower than others, and stays with it. So the helper sends its first
read on six connections at once, keeps the one that answers first, closes the
others, and sends its later requests to Proton's API on the kept one. This only
saves time. If no such connection can be made, if its first answer is not an
ordinary one, if you use a proxy, or if a request on it fails, the helper uses
its ordinary connections for the rest of that upload.

When a share link follows an upload, the helper prepares the link's password
while the file is in transit, so the link's requests go out without a pause.
The app also remembers, in memory only, which Proton storage host your last
large upload used, and for a file of up to 4 MiB the helper connects to it
while the next upload is being set up.
A helper keeps at most 64 SDK crypto-key entries and 64 file or folder
metadata entries in memory, so the SDK does not fetch the same parent again.
The helper's own folder and ownership checks never use that metadata: each is
a new read from the service, and sharing reads the file before and after the
link is made (for a file just uploaded, the second read is sent while the link
is being made, as described above). The one exception is an upload that follows its own name check
within ten seconds, which uses that check's folder read. Both caches are discarded with the helper process and are never
persisted. A file under 128 KiB uploads in one request.
Timeouts/cancellation can leave an uncertain mutation, which the journal reconciles instead of hiding with another upload. SDK transport retries
are separate from application-level operation replay.

## Building and verification

See [the helper provisioning instructions](../../tools/proton/README.md). The current
runtime lock supports Linux x86-64. Provision before configuring with
`cmake --preset dev -DPUTGD_BUNDLE_PROTON=ON`; use the ordinary build and test
presets. CMake checks the artifact, current helper sources, dependency lock, pinned
versions and notices against the manifest, then compiles its hash into the
adapter. Changing any of those inputs requires explicit reprovisioning. Installation uses a private libexec path, manifest and license inventory.
An app built without this bundle reports runtime unavailability on use.

Local contract tests use synthetic fixtures and prove shared pipeline/journal
behavior, not Proton service or desktop acceptance. The bundled helper's own
verification is in [VERIFICATION.md](../../tools/proton/VERIFICATION.md). Live testing
requires an explicitly connected account and a new isolated synthetic test
folder. Run all tests in Kubernetes containers. Keep live provider jobs separate
from scheduled local checks. Only the
[trusted controller](https://github.com/putgd/lab/blob/main/nightly/README.md) may use live lab sessions.
Never copy a personal session into a test. Require
authorized private account access, exclusive use, protected refresh state and
verified cleanup. If unavailable, record the live case as blocked. See
[tray progress](https://github.com/putgd/test-harness/blob/trunk/docs/testing/tray-progress.md) for the desktop evidence.

Release acceptance requires Cinnamon, GNOME and KDE functional and memory
checks (in parallel where capacity permits), authenticated helper memory, recovery, redistribution
notices and exact shipping-asset evidence under the
[acceptance matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md) and [release runbook](../release/release-runbook.md).
The [2026-10-15 register](../history/proton-drive-release-gates.md) records the earlier audit.
Upstream approval is not required for production shipment.
See [integration verification](../history/proton-drive-verification.md) for the historical
build, test and review checkpoints.

## Release gates

The integration maintainer owns P1, P2 and P5; the release maintainer owns P3, P4
and P6. The same person may perform both roles. For each affected release, retain
a dated pass, failure or blocker with the exact source, runtime and package
identity. An observed live incompatibility blocks affected publication. Upstream
endorsement or SDK general availability is not a gate.

| Gate | Current requirement |
| --- | --- |
| P1 — Recovery and recipient evidence | Exercise real expiry/refresh/revocation with an independently authenticated session, folder permission and quota failures, and changed-revision handling at upload/sharing boundaries, on isolated synthetic items. Verify preserved operation, artifact/publication and receipt identity, no duplicate confirmed upload, no unconfirmed copied link, and actionable reconnect/retry behavior. Link creation, inspection and revocation keep their original protection settings; verify unsigned-in protected/unprotected recipient bytes, expiry and revocation. Distinguish controlled service failures from observed live behavior; do not induce service-wide limits. |
| P2 — Authenticated process-family resources | Measure first use, small/large upload/share, cancellation/retry, repeated use and post-upload idle across the resident, UI and all Proton descendants. Retain RSS/PSS/private bytes, CPU, swap and helper lifetimes. Keep the separate 40 MiB post-use idle and applicable desktop memory gates; there is no approved hard active-memory ceiling. Confirm local-only/S3 work does not launch Proton. |
| P3 — Redistribution and rebuild materials | Review notices, pinned source provenance and corresponding-source/relink materials for changed runtime inputs. Preserve the source catalog. A stable release requires the exact-source production rebuild receipt; nightly collection may omit that rebuild, as the [release runbook](../release/release-runbook.md) allows, and reports it as missing. Fixture-only install checks do not prove shipping-package contents. |
| P4 — Shipping pipeline and supported assets | Provision and test the pinned Linux x86-64 helper explicitly. Audit the bundled runtime/manifest/hash, notices, redistribution files and source catalog in native packages and AppImage, and verify the corresponding-source delivery against its hashes. Packaged users need no separate runtime. |
| P5 — SDK and service compatibility | Perform the [maintenance procedure](#maintenance-procedure), including upstream migration checks, pinned updates, compatibility verification and recovery/rollback limits. Do not fabricate an extra SDK update as evidence. |
| P6 — Exact candidate and package acceptance | Freeze source/runtime identities, run the applicable app/helper/protocol checks, install actual shipping packages and retain hashes and visible native functional/memory evidence on Cinnamon/X11, GNOME/Wayland and KDE/Wayland. Run desktop checks in parallel as required by the current acceptance matrix. |

The [acceptance matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md) and
[release runbook](../release/release-runbook.md) define the complete package/desktop gates;
[verification](https://github.com/putgd/test-harness/blob/trunk/docs/testing/verification.md) records observed results and remaining application
work. The [2026-10-15 audit](../history/proton-drive-release-gates.md) credits its
completed feature gates only to their dated sources and workloads. Its old
issue-closure and local-merge notes are historical, not an open work list for the
shipping integration.

## Maintenance procedure

1. **Ownership and cadence.** The integration maintainer reviews upstream SDK,
   account foundation, Crypto and Bun releases/security and migration notes
   before each stable release, when a nightly changes Proton runtime
   inputs, and whenever an announced required update or observed incompatibility
   occurs. Record the check date,
   references, pinned versions, compatibility result and next action in the
   release receipt. This is a manual responsibility; no monitor was created.
2. **Pinned updates.** Change the upstream commit, runtime/dependency locks and
   any guarded source patches together. Reprovision explicitly, review notices
   and source fingerprints, and verify the helper protocol, version/hash mismatch
   failures, clean install and extracted-source rebuild. Do not float dependencies
   or replace a public release artifact in place.
3. **Compatibility checks.** Test browser authentication and refresh, private
   upload, anonymous protected/unprotected download equality, sharing history,
   interruption/reconciliation and old journal/config/receipt compatibility.
   Confirm fresh account/folder/node/revision proof with the upgraded SDK.
   Preserve credential references and accepted operation identities; record any
   explicit reauthentication needed. Apply the P2/P6 [release gates](#release-gates)
   to the changed candidate.
4. **Migration or incident.** A required-update response or newly incompatible
   service stops affected publication with a useful update/reconnect result.
   Preserve local archives, journals, unknown outcomes and offline history for
   explicit inspection/retry after the compatible release. Verify this behavior
   rather than assuming the current generic error proves it. Do not automatically
   replay mutations or redirect work to S3. Publish a new tested put.gd version.
5. **Rollback.** Retain the prior verified package/runtime and test compatibility
   of its journals/configuration before offering downgrade. After a server crypto
   migration an old SDK may be unusable; do not promise rollback restores service.
   Keep user data and recovery identities intact while preparing a forward fix.

## Private provider checks

Use the [lab guide](https://github.com/putgd/lab/blob/main/docs/bug-checks.md)
and [harness evidence rules](https://github.com/putgd/test-harness/blob/trunk/docs/testing/evidence-retention.md). Do not infer
live support from fixture checks. Preserve unresolved cleanup and unknown
publication outcomes for private reconciliation.
