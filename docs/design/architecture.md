# Architecture

put.gd is a Linux desktop application with one resident operation engine and
on-demand graphical and network helpers. [Overview](overview.md) maps the
features, executables and documentation; this page describes their boundaries
and the behavioral contracts shared by GUI, hotkeys and agent clients.

## Process boundaries

`putgd` owns `SettingsService`, `ProviderRegistry`, the native `SourceAdapter`,
`OperationService`, `HistoryService`, `RecordingService`, `SetupService`,
`UpdateService`, `OcrModelService`, the tray and the private `LocalServer` command endpoint.
The production registry contains Amazon S3, Backblaze B2, Cloudflare R2, Google Cloud
Storage, Nextcloud, WebDAV, SFTP, custom HTTP uploaders and Proton Drive. Shared core,
GUI, history and platform contracts are provider-neutral; AWS headers stay under
`src/storage/s3/`.

Cinnamon/X11, GNOME Wayland, KDE Wayland and Budgie Wayland use `QCoreApplication` residents.
`src/platform/NativeSession.h` guards routing before application construction;
the adapters independently verify their native connections and capabilities.
Other or ambiguous routes retain a `QApplication` fallback, including GNOME/X11
and Plasma/X11. Its generic platform theme avoids eager desktop theme loading;
the temporary environment change is restored before helpers start.
QtGui remains linked for image and key-sequence support on Core routes.

| Desktop route | Resident ownership | Transient graphical work |
| --- | --- | --- |
| Cinnamon/X11 | Native XCB hotkeys, target/layout snapshots and `X11Clipboard`; session-bus tray | `putgd-capture` selects and captures against the frozen target |
| GNOME Wayland | `GnomeAdapter` authenticates the GNOME Shell bridge over the session bus; the extension owns Shell selection, capture, hotkeys and clipboard MIME transfer | Shell actors provide selection; `putgd-ui` provides application windows |
| KDE Wayland | Independent native Wayland output/data-control connections, KGlobalAccel and KWin ScreenShot2; session-bus tray | `putgd-region` provides the LayerShellQt selector; KWin pixel capture stays in the resident, preserving executable authorization |
| Budgie Wayland (labwc, Magpie) | Independent native Wayland output/data-control/ext-image-copy-capture connections; the labwc bridge or GlobalShortcuts portal for hotkeys; session-bus tray | `putgd-region` provides the LayerShellQt selector; screenshots stay in the resident, recordings copy frames in `putgd-record` ([Budgie](../desktops/budgie.md)) |

Targets and display layouts are frozen at invocation. A later focus change never
retargets a window capture. Layout changes invalidate acquisition; app-owned
windows are excluded. Region selection is live by default. With
`preferences.regionSelectionMode=screenshot_first`, pixels are acquired after
durable authorization and before selection, and the result is cut from those
frames. On KDE the selector can receive a sealed background memfd; it still
returns geometry rather than capturing pixels itself. Helper protocols validate
build identity, nonce, generation, bounds, message order and normal exit.
One exception covers `putgd-capture` and `putgd-region`. The resident first
validates the complete result (decoded and hashed for `putgd-capture`, checked
against the frozen layout for `putgd-region`) and sends `accept`. It then gives
the helper 2 s to exit. If the helper is still running when that deadline
fires, the resident checks it is alive and sends SIGKILL. The capture keeps its
result only when there is no recorded failure and the exit is reported as a
crash by SIGKILL, and `lastExit` records `stoppedAfterAccept`. A helper killed
before accept, or one that exits nonzero or crashes by itself, still fails.
Missing required selector-cleanup proof fails closed. See the
[desktop contracts](overview.md#desktop-adapters) for compositor-specific details.

A live selection starts ahead of the operation's two journal saves on every
route, and returns geometry only. On KDE the region helper runs from a
`prepare`/`begin` ticket, as `putgd-capture` does on X11. On GNOME the resident
calls the Shell bridge's `Preview` when `Hello` advertises `previewVersion`, and
`Acquire` takes up that geometry; an extension loaded before `Preview` existed
selects through `Acquire` with no logout. Screenshot first keeps its order on all
of them. Pixels wait for both checkpoints in every case.

On Cinnamon/X11 the crosshair shows at the key press, from the resident, before
`putgd-capture` has loaded. It needs a cursor from an earlier selection: the
helper reports the image Qt chose, so the first press after startup has none, and
Qt below 6.5 seeds the cache from libXcursor as before. The hold is an ordinary
pointer grab on the resident's cursor connection, with button events only. The
helper maps its surfaces, asks for the pointer and receives the buttons pressed
meanwhile, in order, before it takes its own grab, so a drag begun during the hold
is kept with its real coordinates. A sync grab would replay a press at the
pointer's final position. Escape during the hold releases it and cancels the
operation, and the focused window receives the key as well, since the keyboard is
not held. A right-click is applied when the helper arrives. A second press of the
hotkey is ignored. A failed or cancelled helper releases the hold, and it never
outlasts `crosshairHoldMs` (5 s).

On KDE Wayland the resident shows the crosshair at the key press too, before
`putgd-region` has loaded, for the hotkeys that open a live selection: region, Edit &
upload, Copy text and Copy image (not screenshot first). It maps a transparent overlay
surface on every output from its own Wayland connection and sets the crosshair cursor
shape on it (`wp_cursor_shape_manager_v1`; without it the selector alone shows the crosshair).
With `wp_viewporter` the surface is one pixel stretched over the output; without it, an
output-sized transparent buffer. A drag begun on it reaches the selector with its real
coordinates, as on Hyprland; the surface keeps that drag and goes away at its release.
A right-click on it, with no drag under way, cancels the selection. It takes no keyboard, so until the selector
takes the keyboard, Escape goes to the focused window and cancels nothing. With no
drag, once the pointer has left it for another surface for 100 ms, as when the
selector maps above it, the surface goes away (a leave followed by an enter on another
output's surface is the pointer crossing outputs), so the selector's closing frame and
the capture are unchanged. The same press starts `putgd-region` before the operation is
accepted; the selection takes that process over and only then sends its bootstrap. If
the press opens no selector (refused, or a countdown first), both stop at once.

`UiProcessController` starts one matching `putgd-ui` window helper on demand.
`UiApplicationController` owns the main History/Destinations/Settings window and
About. `UiSession` caches JSON and bounded thumbnails; it owns no SQLite
connection, provider or credential store. Commands use the same resident endpoint
as the CLI. Private pipes carry bootstrap, activation, invalidation and validated
RAM-only checkpoints. The last ordinary window close completes the checkpoint
handshake and exits the helper; accepted work and clipboard ownership continue.
Explicit Quit shuts down the helper and resident. Minimize keeps the helper alive.
See [protocol](ui-process-protocol.md) and [checkpoint state](ui-process-state.md).

Separate `putgd-ui --edit-image` invocations own image editing. The original stays
private until explicit submission; only the sanitized PNG enters the shared
pipeline. `putgd-ui --image-job` performs generic codec discovery, decoding and
preview work offscreen without providers, credentials or application windows.
The parent validates private file identity, limits, hashes and normal exit.
The image editor has one exception: a helper still running 5 s after a handed-off image is
stopped, and its image can still be checked and used (see [image editor](image-editor.md#process-and-privacy-boundaries)).
Known PNG readers verify the signature and disable automatic format discovery.
See [image editor](image-editor.md) and [image worker](image-worker.md).

`putgd-record` owns GStreamer acquisition, the working clip, overlays, review,
previews and FFmpeg export. `RecordingService` owns the authoritative session,
durable intent and edit revision. Stop opens private review; preview, editing,
Save a copy, cancellation and restart never authorize upload. Only explicit
Upload (or Try again on a failed one) admits a validated export to `OperationService`. The editor and recording
session exclude one another. A [scrolling capture](scroll-capture.md) is a second
session kind of the same helper, owned by `ScrollCaptureService`; it excludes recording,
the editor and any other selection, and its stitched PNG enters the pipeline as an
ordinary image payload when it ends.

A resident belongs to its login session. `SessionWatch` observes logind; loss of
the resident's X server also triggers shutdown. A launcher hands off to a live
resident and can retire an exact identified resident from an ended graphical
session. Failure to open a window never authorizes a second resident.

## Acquisition, artifacts and publication

`OperationService` owns acceptance, acquisition, naming, immutable artifacts,
local archive copies, publication, retries and result copying. `HistoryService`
owns offline browsing, explicit copies, sharing and separately identified remote
deletion. Hotkeys, windows and JSON clients use these services.

Acceptance snapshots the action, configuration revision, complete non-secret
settings, original destination and credential reference. The operation ID is
returned after durable acceptance and identifies work independently of the client connection.
Native target preparation can precede journal I/O, and a selector can collect
geometry early, but pixel acquisition waits for both durable checkpoints.
Interactive ownership is tied to that operation ID; cancelling an unrelated
upload cannot cancel the current selector.

Acquired file batches commit every private spool before the first publication.
Aggregate acquisition is serialized against the spool budget while publication
can run concurrently under shared upload slots. A bounded private manifest
recovers committed artifacts if the item checkpoint is interrupted. Journal
ownership precedes recovery; incomplete staging is discarded before new work.
File imports stream in bounded chunks and uploads stream from retained artifacts.
PNG encoding, file copying, SQL, configuration I/O and provider work run on workers.

Clipboard acquisition never fetches URLs: local file URLs take precedence over
image MIME, then text. A plain-text URL is text. Finalized image, recording,
text and arbitrary-file payloads share the artifact/archive/upload pipeline.
File-manager selections enter through `uploadFiles`; folder handling is described
in [file-manager upload](file-manager-upload.md).

A destination's own file rules (a size limit, refused or accepted types, a lower limit for some
types) are checked by one shared rule, `ProviderCapabilities::fileProblem`, before anything is
copied or sent: by `uploadFiles` for each file, by the artifact store for every file of an
upload route and again for the stored file by its upload name, and by the recording review and
the editor before Upload, and on every Retry before any new bytes go out. An encrypted upload is
checked by what it sends, its page and any data file beside it (`FileUploads::fileProblem`),
before it is encrypted and again by exact size after. A refusal before an upload starts, a Retry's up-front one included, names the other saved destinations that would take the file
(`FileUploads::eligibleDestinations`; an album's names none; a refusal just before bytes go out names none), and the review and the editor can move a capture that
isn't admitted yet to one of them
([storage providers](storage-providers.md#per-file-rules)).

The operation journal and per-item history commit in one SQLite transaction.
If History refuses any write an operation makes (a full disk, an I/O error), its row
may stay stale for the rest of the session; that is a known limit. A later write that
succeeds can still update the row, but put.gd remembers the operation either way, says once per session that a
restart finishes saving such results (a notification that follows the notifications
preference), and refuses its Retry with `history_io` until the restart, whether or not
a later write updated the row. A failed read does not count. After the restart the row shows what recovery
could establish, which may be an unknown upload; a later Retry still faces the
destination's usual checks. A local save that created its file but could not record
it is not recovered: the earlier copy may already be in the folder, so check there
before saving again (#1579).
An unknown publication has no invented URL or deletion target. Recovery marks
interrupted uploads unknown and never automatically publishes. Explicit retry
retains artifacts, candidate names, conditions and publication markers, reconciles
unknown results first and skips completed uploads. Archive failure is independent
of publication. Local-only actions never call a provider. Archives are unique,
atomic user-owned files; retries read private hash-verified spools rather than
mutable archive copies.

## Storage and secrets

`StorageProvider` declares capabilities, name checks, upload, reconciliation,
stat, removal and optional sharing. Receipts preserve the original destination,
credential reference, opaque object identity, publication marker and direct URL
separately. Core and history never reconstruct an object from its URL or route
an old receipt through an edited profile. Validation performs no network or
credential-unlock work. See [provider contract](storage-providers.md).

S3 is lazy: on Linux, a driver call starts `putgd-s3-worker`; the resident
does not load AWS libraries. The worker loads the private module from the exact
build/install path, checks its ABI/build/transport identity, and owns SDK
initialization, clients, requests and shutdown on its SDK thread. Module code
stays pinned for that process lifetime; normal worker exit releases its mappings.
While any upload operation runs (each holds `StorageProvider::openSession`),
every S3 call keeps its lane's worker afterwards in place of letting it exit,
whatever the call (a deletion or Test connection made meanwhile too). A lane's
next call, such as an upload's name check, the upload and what follows, then uses
that process and can reuse its S3 client and open connections (#2388). After a
kept call the worker answers `idle` in place of exiting, and its result counts only
once it has. After the last operation's session ends, each lane's worker is shut
down as soon as that lane has no request waiting; a request already waiting on the
lane uses it once more, then it exits. A kept worker that ended while idle, sent an unexpected protocol
message while idle, was asked to cancel or returned a result that doesn't decode is
not used again. When a call made while an upload operation runs fails on a reused
worker before the worker acknowledged it, and the call was neither cancelled nor
stopped by Quit, nothing of it reached S3, so it runs once more on a new worker. With no upload operation running and no
kept worker left, each call starts its own worker.
Dispatch lanes and admission are bounded. SDK automatic retries are disabled,
except for a request whose connection was never set up (no reply, and libcurl's
"couldn't connect" or a failed TLS handshake) that is safe to send again: a read,
which changes nothing even if libcurl already resent it, or a request on a fresh
never-reused connection such as every DELETE, which libcurl can't have sent before.
It is sent up to twice more (#2051). Uploads and parts get no SDK resend; the adapter
reconciles its own bounded attempts. A crashed, timed-out or abnormal
worker never authorizes blind replay of a possible mutation. See [S3](../user/s3.md).

`putgd-b2-worker` performs B2 HTTP, `putgd-gcs-worker` performs Google Cloud
Storage JSON API and OpenSSL V4/JWT signing work (#2339), `putgd-dropbox-worker`
performs Dropbox API v2 and public-client OAuth2 PKCE work (#2359),
`putgd-gdrive-worker` performs Google Drive API v3 and RFC 8252 OAuth2 PKCE work
(#2346), and `putgd-webdav-worker` performs Nextcloud and WebDAV HTTP (#1872).
While an upload operation runs (`StorageProvider::openSession`), each of these
five providers keeps its worker process (`--session`) and persistent
`QNetworkAccessManager` (`NoCookies`) warm in a bounded destination- and
credential-scoped pool (`worker::SessionPool`) across the operation's name check,
upload and follow-up calls, reusing open connections (and, in `putgd-gcs-worker`,
an account-scoped in-memory OAuth2 access token cleansed on clear and exit) (#2397).
Bootstrap verifies the build manifest and a per-process nonce; each kept call
requires an `activated` acknowledgement before execution and counts only once the
worker reports `idle` while still alive. A call that a reused worker never
acknowledged runs once more on a fresh worker if neither cancelled nor stopped by
Quit. Workers asked to cancel, returning an uncertain failure, or failing a
protocol check are not re-parked; Dropbox and Google Drive evict matching idle
workers (and prevent pre-eviction in-flight workers from parking back) on sign-out
and live-session clearing, Nextcloud and WebDAV do the same on sign-out, and B2
and GCS bind each pooled worker to the active credential identity so a credential
change retires mismatched idle workers while any kept worker exits when the
operation's last session ends. Ending the operation's last session synchronously
shuts down and reaps its idle workers. Calls outside an upload operation (and setup,
sign-in/sign-out, folder creation, and Test connection) run one-shot (`--stdio`).
`putgd-catbox-worker` performs the one request of a Catbox or Litterbox
destination, `putgd-imgur-worker` drives the user's installed browser through
imgur.com's upload page for the one request of an Imgur destination (the browser
runs in its own process group, killed with the request;
[storage providers](storage-providers.md#imgur)), `putgd-http-worker` performs
the one request of a custom HTTP uploader, and `putgd-sftp-worker`
runs the user's own `ssh` and keeps that connection for a destination's requests
(see [storage providers](storage-providers.md#sftp)). Proton uses the
privately packaged `putgd-proton-runtime`, with account operations serialized by
the provider. One runtime process serves an operation's name check, upload and
link (`StorageProvider::openSession`, held with the destination lease on the
operation's thread); other Proton requests start one each, or take a kept one
(History). That process starts
when the action is invoked (`StorageProvider::anticipate`) and is handed to the
operation's thread, which is why it is not a QProcess. An operation invoked
while another's session has the account takes over that session's process when
it ends; with none waiting, the process is kept for the next action for 90
seconds and then ends ([memory strategy](memory-strategy.md)). The runtime sends its API requests on one HTTP/2 connection it chose
as the fastest of several, and falls back to its ordinary client whenever that
connection is unavailable or fails; an upload request tells it whether a link
follows (`UploadRequest::linkFollows`) and which storage host the account last
used, both only to save time. The provider checks
the runtime's hash once per file, in the background after start when a Proton
destination is configured. Their distinct collision, version and sharing semantics remain
behind the common receipt contract. See [B2](../user/b2.md), [GCS](../user/gcs.md), [Dropbox](../user/dropbox.md), [Google Drive](../user/google-drive.md), [Catbox and Litterbox](../user/catbox.md), [Imgur](../user/imgur.md), [SFTP](../user/sftp.md) and [Proton](../user/proton-drive.md).

`SetupService` owns explicit credential storage/unlock and destination/account
setup. Configuration and journals contain references, never secret inputs.
S3, Cloudflare R2, Backblaze B2, Google Cloud Storage, Dropbox, Google Drive, Nextcloud, WebDAV, SFTP,
Catbox (its optional userhash) and custom HTTP uploaders use `CredentialStore`; Proton account and share-password storage uses its
helper's secret-service namespace. Startup can read saved credentials; uploads
do not initiate unlock. `UpdateService` delegates checks and AppImage installation
to short-lived `putgd-cli` children, and `OcrModelService` delegates explicit on-demand
PaddleOCR model downloads (`--download-ocr-model`) to short-lived `putgd-cli` children and
ONNX Runtime probing (`--ort-probe`) to `putgd-ocr`, keeping TLS, QtNetwork and ONNX
Runtime out of the idle resident.

## Clipboard result policy

Upload copying follows issue #32. `preferences.uploadClipboardBehavior` defaults
to `each_link`, including legacy configurations. A confirmed link becomes eligible
after its durable item checkpoint. With `each_link`, every link is copied on its
own as it becomes ready, in the order the files finish, also when one operation has
several files (a folder uploaded file by file, several files chosen in one action):
the clipboard ends with the last link to finish, and a clipboard manager can keep
each one (#2289, which replaced #2127's one-list copy for such an operation). Each copy
re-reads its item at dispatch. With `list`, an operation is one member of the group
below and its links share one list, in file order, with other overlapping uploads
(#2127). A separate sharing step, as on Proton, makes the link after the transfer;
the link counts as ready only then (#478). The operation's `copy` record holds how
many links it was to copy, how many the clipboard commits held, whether they were
encrypted, and `separately` when several were copied one at a time; the notice
counts from it. When a later copy is refused or fails after earlier ones landed
(`copyStatus` `partial`), the notice says how many of the links were copied.

Each link is written in the operation's `preferences.linkFormat` snapshot (#2180)
by one formatter, `src/core/LinkFormat.cpp`, from the durable item read at dispatch:
the bare link, Markdown or HTML. The image form needs an image type browsers draw
(by the recorded MIME type) and a destination whose link serves the file's bytes (a
WebDAV link only when it isn't the file's own WebDAV address, the receipt's
`objectReference.target`), or a custom uploader link whose path ends in an image extension; nothing fetches the link; encrypted links, share pages,
videos and other files get the named-link form, and an encrypted link is named
`Encrypted file`. File names are escaped and flattened to one line, a Markdown
destination with spaces, parentheses or a backslash goes in `<…>` with each backslash
doubled, and an `&` that starts a
character reference is escaped, so the rendered link is the recorded one. The
operation's `copy` record keeps a non-default `format`. The desktop completion notice
(`TrayController::completionMessage`) names it, also after Copy result, which records
its own `copy` and emits `resultReady`; History's own status line after Copy result
says only "Copied to clipboard". History's Copy link stays the bare link; Copy as Markdown and the
session methods' `format` choose per copy.

`list` groups overlapping operations with the same saved mode, explicit-copy
epoch and expected clipboard revision. It copies available links in invocation
and item order after every member settles. Durable receipts are refreshed before
copying so known removed or revoked links are excluded.

All clipboard commits are serialized. Native adapters acknowledge the exact
revision of a successful application write; only pending copies that expected
the overwritten revision advance to it. Later user edits remain distinct even
before a queued callback runs. New uploads do not invalidate earlier upload-link
copies. Explicit operation/history copies and local-only actions advance the
upload-copy epoch. Clipboard imports reserve their source until acquisition ends;
confirmed unsent native suppression during a new import is paused and retried.

Copy outcomes wait for their individual commits or list group. Partial copying
uses `copyStatus=partial`; failed or suppressed copying never causes reupload.
Publication receipts stay durable independently. Local-only MIME copying retains
its latest-invocation/revision guard. Legitimate native clipboard ownership can
retain encoded image bytes and bounded incremental transfers until release.

## History and destructive actions

History uses indexed SQLite filters and bounded LIMIT/OFFSET pages of 1–200
records. Browsing never fetches remote content. By default, 256 px thumbnails
and video posters stay in `previews/` for the lifetime of their History entry.
High adds image previews up to 1,280 px in `previews/detail/`. The rolling
`retention.previewCacheBytes` limit covers these and, when
`retention.keepHistoryThumbnails` is false, thumbnails and posters too.
Zero disables writes. Otherwise `retention.unlimitedPreviews` lifts the limit
while preserving the disk reserve. Recovery checks local originals first.
Only explicit `history.previews` recovery with `allowRemote: true` can download
an image from WebDAV or Nextcloud. Recovery verifies its size and SHA-256.

SQL connections belong to their worker
threads. Schema upgrades are transactional; invalid legacy data preserves the
previous schema and records.

Clearing History removes associated previews and leaves local originals and remote objects alone. It preserves
pending remote-management identities and uses tombstones so later status writes
cannot resurrect cleared rows. Remote-management fields remain independent of
upload, local-save and copy-status updates. Default diagnostics packages exclude
payload bytes and the raw history database, redact secrets/references and hash
names and URLs unless explicitly included; see [diagnostics](diagnostics.md).

Deletion preparation binds exact selected IDs, immutable receipts and
provider-declared effects into an acknowledgement. Confirmation revalidates that
set and journals it before network work. Mutations serialize by provider-owned
destination/object identity, without adopting replacements. Drivers await durable
checkpoint acknowledgement before each destructive step. Failed, unknown or
partial deletion retains its original receipt and versioned opaque progress for
explicit retry. Each record follows its newest deletion, the one recorded last: a new
deletion takes a record over in the transaction that journals it. That
transaction refuses while the record's current deletion may still need its own
retry (its outcome is pending, deleting, unknown, changed or
hidden_version_retained, or it saved a `phase` checkpoint without a final
outcome), and while any deletion keeping the record in History can't let it go.
A read-only lookup saves no destructive checkpoint, but the outcome it leaves
(`unknown`, for example) can still refuse a takeover and keep the record. An
older deletion's later retry sends nothing for a record taken over and leaves
the record's state alone. In its own journal it keeps a final outcome (removed,
already_missing, changed) it had already recorded for that record and marks any
other `taken_over`; either way the item names the newer deletion in `takenOverBy`. Cancellation cannot undo a sent mutation. Shutdown cancels queued
targets and drains sent work before history services are destroyed. Browser/CDN
cache invalidation is outside this pipeline.

## Linux command transport and idle memory

Linux uses native Unix-domain sockets with Qt Core socket notifications, rather
than an eager Qt Network dependency, on both sides: the resident's server and
the interface helper's `SessionClient` (#1174), so neither process maps QtNetwork. The runtime directory is owner-only and the
socket is 0600. Live or indeterminate endpoints are preserved; stale cleanup
requires an owned socket with an explicitly refused/missing endpoint. Complete
socket paths fit within 107 encoded bytes, excluding NUL. Lab launches preflight
resolved UTF-8 paths with `tools/diagnostics/check_socket_paths.py`.

Requests have a 1 MiB limit, ten-second framing deadline and 64-client admission
limit. Nonblocking writes drain replies to slow readers. Bounded input draining
continues after dispatch to detect disconnects and release admission slots;
lifetime-guarded late replies are harmless. Schema-1 commands serve `putgd-cli`,
`UiSession` and the optional MCP helper. See [CLI](../automation/cli.md) and [MCP](../automation/mcp.md).

On glibc Linux, startup recovery, accepted acquisition, explicit local
image/text copying, every finished background worker once the resident is
ready (each journal read or write runs on one and frees its connection's page
cache and results there, #1184), the interface helper's exit and each
artifact cleanup pass mark allocator reclamation pending. One two-second quiet
timer waits for selectors, operations, copy queues, workers, payload
leases and recording to drain, then calls `malloc_trim(0)` once. New background
work stops the timer. Live clipboard data and widgets are preserved. Diagnostics
expose the pending flag, count and duration; shutdown stops the timer.

After that trim, a second single-shot timer waits for thirty seconds of the same
quiet and then releases the clean pages of the loaded images' read-only and code
segments (`src/core/ImagePages.cpp`): whole pages only, never a writable
segment, and a segment holding any private or swapped page is skipped whole;
without readable page flags nothing is released. The pages stay in the page
cache and return through minor faults on the next touch, the state the kernel
leaves an idle resident in under memory pressure, so reported RSS and PSS fall
while the heap and every live object are untouched; the memory actually
returned is the trim's. Diagnostics expose the release's pending flag, count,
duration and bytes. A periodic probe that maps library pages again, the GNOME
adapter's helper discovery retry (#1187), asks for that release alone: no trim,
and a release already scheduled keeps its time, so the retry's backoff cannot
postpone the startup release. The fixed allocator policy and whole-family
measurement budget are in [memory strategy](memory-strategy.md).
