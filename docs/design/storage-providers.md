# Storage provider contract

Implement `StorageProvider` and register it in `ProviderRegistry`. Settings validation
must be pure and must not read source content, unlock secrets or contact the network.
No profile is accepted without its registered validator. The production registry has
no test provider. S3 implementation belongs exclusively under `src/storage/s3/`,
Backblaze B2's under `src/storage/b2/` ([b2.md](../user/b2.md)), Cloudflare R2's under
`src/storage/s3/` as a provider over the S3 one (`R2Provider`, [r2.md](../user/r2.md)), Google Cloud Storage's under
`src/storage/gcs/` ([gcs.md](../user/gcs.md), [below](#google-cloud-storage)), Dropbox's under
`src/storage/dropbox/` ([dropbox.md](../user/dropbox.md), [below](#dropbox)), Google Drive's under
`src/storage/gdrive/` ([google-drive.md](../user/google-drive.md), [below](#google-drive)), the custom HTTP
uploader's under `src/storage/http/` ([custom-uploader.md](../user/custom-uploader.md)), Nextcloud's and
plain WebDAV's under `src/storage/dav/` ([nextcloud.md](../user/nextcloud.md)), Catbox's and
Litterbox's under `src/storage/catbox/` ([catbox.md](../user/catbox.md), [below](#catbox-and-litterbox)), and the SFTP
destination's under `src/storage/sftp/` ([sftp.md](../user/sftp.md), [below](#sftp)).

Nextcloud and WebDAV (#1872) are two provider IDs over one `DavProvider` class and one helper,
`putgd-webdav-worker`, which reuses the custom uploader's plain-HTTP rule
(`http::transportAllowed`). Uploads are a `PUT` with `If-None-Match: *` (a 412 is a collision);
Nextcloud files above 50 MiB use chunked upload v2 (`MKCOL` an upload folder, `PUT` chunks of 16 MiB by default, larger to stay within 10,000,
then `MOVE …/.file` with `Overwrite: F`); a `MOVE` with no answer is reconciled by the target's
size and content read back at the target's strong ETag (a failed probe leaves it unknown; a 412
stays a collision), and an abandoned upload folder is deleted through its journal, which keeps it
until the deletion is confirmed. The `MOVE` has its own 30-minute deadline and no stall limit, and
the helper sends a heartbeat while it waits. A file's identity is what the write itself returned:
the `PUT` or `MOVE` reply's strong ETag and Nextcloud's `OC-FileId` (its number, without the
padding). A server whose write returns no strong ETag (Apache returns none, and reports a weak
ETag for a file written within the last second) is asked for the file's strong ETag, and the bytes
at that ETag are read back (`GET` with `If-Match`) and compared; only then is the ETag recorded,
for files up to 256 MiB. A validator is exactly one quoted strong ETag (`"…"`, no `W/`, no `*`, no
list); anything else is neither recorded nor sent. Otherwise the receipt has no concurrency token and records
`identity: unconfirmed`: History can't delete it and Nextcloud makes no link for it. Receipts also
record the canonical DAV target (scheme, host, port, path) and, for Nextcloud, the account ID;
requests serialize on that target. `stat` compares the target and the ETag exactly as recorded (weak and strong never equal),
and the file ID and size when both the receipt and the server have them; deletion sends `If-Match` with the recorded ETag
unchanged, and the first 412 is `changed`, with no second attempt. Nextcloud has
`capabilities.sharing`: the link is a public read-only share (`shareType=3`, `permissions=1`, no
password) made in the two-step sharing pipeline, with the date an enforced expiry allows, and its
page URL is the `directUrl`. Every form value is percent-encoded, `+` included. put.gd's share
carries the label `put.gd <publication ID>`. Inspection, Finish share link and revoke find that
share by the share ID a step journaled (it stays the sharing record's progress whatever the
outcome, and History's link actions and retries pass it on), else by the recorded link's token (a
revoke from History passes a SHA-256 of the token, never the link, and the helper compares it
with each listed link's token locally and never sends it; only the share ID goes to Nextcloud,
and neither appears in History detail or share replies), else by the label, which must match exactly one share; a
lookup by ID must name exactly that share, and an ID it confirms gone is forgotten before the next
step. A confirmed absence means no share; several matches, an unreadable entry, or a link
listed without its token when put.gd's isn't found is unknown, never a guess, and revoke deletes
only a share found this way. A share that comes back as anything but a public read-only link of
the uploaded file (its `item_source`) is deleted again, and the file counts as without a link only
once that deletion is confirmed; otherwise the outcome is unknown and the journaled ID stays. A
create that can't go ahead (links off, an enforced password, a definite refusal, a share lookup
that failed before any create) answers `private` with the error and its HTTP and OCS statuses, so
History offers Finish share link. Capabilities are on, off or
unknown (an empty or malformed `files_sharing` is unknown); upload is refused beforehand only when
they confirm public links off. Upload and reconcile check the name check's and receipt's target
and account against the bound account, and write or claim nothing on a mismatch. Removing an
unfinished upload's chunk folder counts only when its `DELETE` succeeds or a 207 multistatus shows
every member removed. Test journals the Nextcloud folder it may create and the probes it sends
before them, and reports its file removed only once that is journaled. Share tokens are
secrets in a path: test journals keep receipts without the link, the journal boundary redacts
the whole `/s/<segment>` in link fields (DAV targets and identities stay), log redaction replaces
every `/s/<segment>`, diagnostics keep only the scheme and host of the server, folder and link
addresses, and server reply text never reaches a message,
journal or log (errors carry `httpStatus` and `ocsStatus`). TLS uses the system trust
store only; a refused certificate is described by issuer, expiry or host name, with its SHA-256
when one was received.
Credentials are bound to the origin they were given for and, for Nextcloud, the account ID
([credentials.md](credentials.md)); the provider refuses before sending anything when the
destination names another origin. Login Flow v2's page and poll endpoint must have the server's
scheme, host and port and a path below its base once dot segments are resolved, without user
information (Settings checks again before Open browser again); only a 404 while
polling means "not yet". Test fetches the link as a visitor through the custom uploader's
returned-address rules on every redirect.
Requests with file data have only a stall limit, as B2's. A read-back that checks a file's identity
sends no progress to the resident, so on a very slow link (about 270 KB/s or less for the 256 MiB
limit) the resident's 16-minute silence limit can stop it; during an upload that leaves the outcome
unknown with no receipt, as any lost reply does.

All network methods complete through a callback exactly once, including cancellation,
permission failure, timeout and ambiguous outcomes. Callbacks may run on provider
threads; the caller waits only on a worker. Providers enforce their own bounded network
timeouts. `serializationKey` identifies the real destination and object across aliases,
profile edits and object versions, so upload/deletion mutations cannot bypass ordering
by changing a profile revision. It must map a proposed name and its returned opaque
object reference to the same identity.

`UploadRequest.progress` is optional informational telemetry. Providers may report
`phase` (`preparing`, `uploading`, `finalizing`) and nonnegative exact-integer
`bytesTransferred`, with `bytesTotal` only when it uses the same accounting.
Retries may reduce the counter. Stop reporting before the one completion callback;
progress cannot establish publication, identity, ownership or success. Shared
services coalesce active observations without per-tick durable journal writes,
and ignore late reports after the upload attempt closes. The final observation
may be retained with the final result. Providers without progress remain valid.
Providers with reliable upload-phase reporting override `reportsUploadProgress()`
to return true. The tray then waits for `uploading` or `finalizing` before turning
green, remaining blue through provider setup and `preparing`. Other providers keep
request-boundary activity tracking. All current production providers (S3, Cloudflare R2,
Backblaze B2, Google Cloud Storage, Nextcloud, WebDAV, SFTP, custom HTTP uploaders,
Catbox, Litterbox and Proton Drive) declare phase reporting.

Capabilities explicitly describe conditional create/replace/delete, version addressing,
stat, removal, URL availability, naming byte limits and deletion effects. Unsupported
required safeguards fail explicitly when the service refuses them (an S3 501). An S3
endpoint that accepts the condition headers and ignores them (Garage, Zenko CloudServer,
and for `DeleteObject` also MinIO Community and R2) can't be detected that way; its race windows
are documented in [S3-compatible services](../user/s3.md#s3-compatible-services).
`checkName` returns absent, present or inconclusive, an opaque target reference and an
opaque precondition. Denied/time-limited checks are never treated as available names.
The conditional publishing request (`PutObject`, or `CompleteMultipartUpload` for a
multipart upload) is the final race protection on a service that enforces it.

A destination whose server names each upload declares `serverNamesObjects` (#1361).
It has no name to check, so `checkName` answers absent with a fresh nonce and contacts
nothing, and the required conditional-create safeguard does not apply. `stat` and
`reconcile` answer unknown with `unsupported_capability`: an upload whose outcome is
unknown stays unknown, History says a retry may leave a second copy, and only an
explicit retry sends the file again. A resend that fails or is cancelled leaves the
item unknown with that attempt's error, because the first request's copy may still
be there (#1572); only a confirmed upload clears it. `referenceDelete` means deletion addresses exactly
what the upload returned (a deletion URL), so there is nothing to stat first.
`receiptCapabilities(receipt)` answers for one recorded upload rather than for today's
settings: an upload that came back without a deletion URL reports no removal, with the
reason in `removeUnavailable`. `safeRemoval()` is true for a provider that can delete
by such a reference or under the conditional and versioned safeguards above.
`encryptUnavailable` and `encryptSplit` (#2079) say what a destination can do with
[encrypted links](encrypted-links.md#where-it-works). `encryptUnavailable` is one sentence saying why an
encrypted page can't be uploaded there, shown to the user and used as the `encrypt_unavailable`
message; it is empty when it can, and the destination's Test check still decides. Its default
is "This destination type doesn't support encrypted links.", so a provider encrypts only once it
clears it. `encryptSplit` means the two-file form works too: a page and its data file side by
side under one public Link address. Per-object presigned or authorized links can't give that,
because the page fetches `./NAME.bin` without the first link's query. A provider with
`serverNamesObjects` never gets the two-file form, because the page must name its data file.
Per provider:

| Provider | `encryptUnavailable` | `encryptSplit` |
| --- | --- | --- |
| S3 and R2 | Always empty, presigned links included | True unless `linkMode` is `presigned` |
| Backblaze B2 | Always empty, authorized links included | True only for `linkMode` `public` |
| Google Cloud Storage | Always empty, V4 signed links included | True only for `linkMode` `public` |
| WebDAV | Empty | True |
| Nextcloud | "Nextcloud share links download HTML files instead of opening them, so an encrypted page can't open there." | False |
| SFTP | Empty with a Link address, else "Encrypted links need a Link address for this destination." | True with a Link address |
| Custom uploader | Empty | False |
| Proton Drive | "Proton Drive already encrypts files end to end." | False |
| Catbox, Litterbox | "Catbox serves HTML files as plain text, so an encrypted page can't open there." (or Litterbox) | False |

A non-empty `encryptUnavailable` also hides the ways to ask for encryption (#2145): a destination page's
**Encrypted links** card (`EncryptedLinksPanel` reads each type's `encryptUnavailable` from the
`capabilities` the resident reports, `diagnostics.capabilities.providers`, and names the known
types itself only before that report arrives; SFTP's answer depends on its Link address), the editor's and recording review's **Encrypt** toggle and the tray's **Capture
region (encrypted)**, and file managers hide **Upload encrypted with put.gd** where they can
(#2136). A mode or choice still on there keeps the card and the toggle, so **Off** stays reachable.

So a presigned or authorized link still takes one-page encrypted uploads up to 64 MB. A file
over 64 MB and up to 2 GB fails there with `encrypt_split_unavailable`, because it needs the
two-file form; a file over 2 GB fails with `encrypt_too_large` on every destination. `ProviderCapabilities::toJson` gives the
pair as `encryptedLinks` (true when `encryptUnavailable` is empty), `encryptSplit`, and
`encryptUnavailable` only when it isn't empty, in the `capabilities` method's `providers` and in
`history.detail`'s `capabilities`. An encrypted upload is an ordinary upload to
the provider: an HTML artifact under a random name and, in the two-file form, a second ordinary
upload before it. It gets no `anticipate` warm-up, so a file put.gd refuses to encrypt never reaches the
provider ([the pipeline](encrypted-links.md#the-pipeline)).

`pageUnavailable` (#2179) is the same kind of sentence for [albums](share-as-one-page.md): why
the destination type can never show a put.gd page, empty when it can. `capabilities` reports it as
`pages` and `pageUnavailable`. `OperationService::albumEntry()` asks every saved destination's
provider and reports `capabilities.album` `{available, reason?, reasonCode?}`. It is unavailable
only when destinations are saved and none can show a page, as with Catbox, Litterbox, Proton
Drive, Nextcloud, Google Drive, Dropbox or SFTP without a Link address. The tray, the action bar
and Settings → Hotkeys then turn off **Make an album** and **Album from images…** with that reason,
while an unfinished album still opens. The tray shows **Add host for albums…** under them, which
opens Destinations. A destination whose provider this build lacks counts for
neither.

`diagnosticSettings` is what a diagnostics package may show of a profile's settings;
the custom uploader reduces rows to names and addresses to scheme and host.

A version-1 receipt preserves provider/profile/revision, original non-secret destination,
credential-store/session reference, versioned opaque object reference (including link
expiry when present), concurrency token, publication marker and direct URL as separate fields. Core/history/CLI never parse the
URL, assume bucket/key/ETag fields, or reroute through current profiles. Upload results
are uploaded, collision, failed or unknown. Reconciliation is own, foreign, missing or
unknown and must inspect the saved publication identity before any retry/rename.

`refreshLink` is an explicit copy-time operation. S3, B2 and GCS verify the saved
publication and use only its original destination and cached credential reference;
they never unlock credentials. History commits a changed URL and `linkExpiresAt`
only after checking that every other receipt field still matches. `stat` leaves an expiring link’s saved URL and expiry unchanged, so deletion
identity remains stable. B2 also checks that its filename-based download URL still serves the recorded file version before issuing another token.
`unlockLinkCredentials` is a separate explicit user action on the credential
store's owning thread; it may ask the desktop keyring to unlock the original
saved reference even when that profile no longer exists in current settings.

Deletion receives the exact receipt, persistent deletion operation ID and versioned
opaque progress. Before each driver network step call `DurableCheckpoint`, then await
its successful acknowledgement. A failed checkpoint means no associated destructive
request may be sent. Store intent and returned step identities separately. Never replace
a saved delete precondition with a replacement object's token. Report removed,
already-missing, changed, failed, unknown, hidden-version-retained, version-retained or
unsupported-safe-removal outcomes honestly. An ambiguous mutation is reconciled only
on explicit retry, with the recorded progress; it must not be silently reissued.

The synthetic opaque provider in `tests/fixtures/U2Fixtures.h` uses unrelated file and
revision identifiers and a URL that cannot reconstruct them. Its integration tests
exercise upload, SQL persistence, CLI-compatible JSON, deletion identity and durable
step checkpoints. These are provider-neutral headless evidence, not live S3 evidence.

Native source callbacks may arrive on any thread or after cancellation. The source
adapter outlives the services; cancellation need not drain callbacks synchronously.
Services lifetime-guard and marshal acquisition/copy completions to their owner thread.
Clipboard-revision inspection must not read payloads.

Explicit retry can carry an optional execution `requestTimeoutMs` separately
from the accepted destination. Providers opt in through `retryRequestTimeout`;
the default preserves existing behavior. Proton selects the longer budget only
for a matching provider/profile/account reference/root/folder. This budget never
changes saved receipt identity or accepted sharing/collision settings. A
`collision` with `upload_draft_conflict` is evidence of an unfinished reservation,
not publication or ownership; rename/skip can proceed only after reconciliation
proves `missing`. A generic collision with missing/unknown proof remains unknown.

## Per-file rules

Some destinations refuse files by name or size before any request. `ProviderCapabilities` carries
those rules, and every surface that offers an upload asks the same function:

- `maximumObjectBytes`: the largest file the destination takes; zero for no fixed limit.
- `refusedTypes`: extensions it never takes. `acceptedTypes`: the only extensions it takes (empty
  takes any). `typeMaximumBytes`: a lower limit for some extensions (Catbox: `gif` at 20 MB).
  Extensions are lowercase without the dot, and one ending in `*` matches every extension it
  starts (`doc*` matches `.doc`, `.docx` and `.docm`).
- `maximumBytesFor(fileName)` is the limit that applies to that name: the lowest positive one
  of `maximumObjectBytes` and any matching type limit. Zero means no fixed limit.
- `fileProblem(fileName, bytes, label)` answers `destination_type_unsupported` ("Catbox doesn't
  accept .exe files.", `details.extension`) or `destination_object_too_large` ("This file is 287 MB.
  Catbox accepts files up to 200 MB.", `details.bytes` and `maximumObjectBytes`), or no error.
- `toJson` gives `refusedTypes`, `acceptedTypes` and `typeMaximumBytes` when they are set, in
  `capabilities.providers` and `history.detail`'s `capabilities`.

The shared destination check in `FileUploads` (`src/app/FileUploads.h`) builds on it:

- `fileProblem(caps, file, label, policy, upTo)` is the check for a file as the upload sends it.
  Unencrypted, that is the file itself (`ProviderCapabilities::fileProblem`). Encrypted (#2405), it
  is what encrypting sends in its place: a `.html` page and, over `policy.encryptInlineBytes`
  (`OperationService`'s inline limit, 64 MB), a `.bin` data file beside it, at their largest sizes
  (`encrypt::encryptedSize`; the meta record is counted at its largest, 4 KB, so what `EncryptJob`
  writes is never larger), so an upload a destination is bound to refuse is refused before
  anything is encrypted. `destinationrules::encryptedProblem` and `encryptedPartProblem`
  (`src/core/DestinationRules.h`) word the refusal for the file: "Encrypted, this file uploads as
  a page of up to 79 KB. Backup accepts files up to 50 KB." (by the largest page), "Encrypted, this
  file uploads as a 73 KB page. …" (by the exact page), "Encrypted, this file uploads as a … page,
  with its data in a file beside it. …", "Encrypted, this file's data uploads beside its page as a
  file of up to …", or "Backup doesn't accept .html files, and encrypted, this file uploads as a
  .html page." (".bin" for the data file), with `details.encrypted`. A type with its own lower
  limit is named (".html files"). A negative size is unknown (a recording before its export):
  only the page's type is checked. `upTo` marks a size that is only an upper bound (a folder
  before it is zipped, `FileRule::checkUpTo`): whether a data file goes beside the page isn't
  known yet, so the file is refused only when every form it could take would be, and the bound
  is said as "up to".
- `eligibleDestinations(settings, providers, policy, files, except, upTo)` lists, in the Destinations tab's order,
  every saved destination but `except` that this upload could use at all (its provider is in this
  build, its settings are valid, it uploads privately when the route does, and it can encrypt and
  passed its encrypted-page check when the upload is encrypted) and that takes every one of the
  files as the upload sends them (`fileProblem` above). An encrypted file of known size over the
  inline limit also needs a destination whose links serve a page with a data file beside it
  (`servesSplit`: `encryptSplit` and not `serverNamesObjects`); a size that is only an upper
  bound (`upTo`) isn't held to it. With no files it lists every
  usable one, for the review and the editor to check themselves.
- `fit` gives the first refusal for a destination and those alternatives, and `withAlternatives`
  adds them to the refusal: the message names up to three ("You can upload it to Backup S3 or
  Litterbox instead.") and `details.alternatives` lists up to 10 as `{profileId, label}`.
- `upload.files` applies `fileProblem` to each file before it accepts the request, and names the
  alternatives with the refusal. They must take every file it checked, the ones its destination
  accepted included. `OperationService::uploadRefusal` is the check for an
  operation: `ArtifactStore::acquire` asks it, through `FileRule::check` (`checkUpTo` for a
  folder's bound), for every file before any byte is copied and again for the stored file by its
  upload name (`recording.<extension>` for a recording). The recording review and the editor get
  each destination's rules (`core/DestinationRules.h` serializes them, at most 64 types of up to
  16 characters each, with `encryptSplit`) and the encrypted page's frames (`encryptedForms`:
  `inlineFrame`, `splitFrame`, `inlineLimit`) through `OperationService::uploadChoices`, warn
  before Upload and offer a switch ([recording](recording.md#destination-limits-before-upload),
  [editor](image-editor.md#destination-limits-before-upload)). A switch moves the operation
  before it is admitted (`OperationService::rebindDestination`).
- What encrypting wrote is checked again by its exact size before it is sent
  (`OperationService::encryptItems`), which matters for an encryption the first check didn't
  see, such as a Retry that encrypts for the first time. A refused page and data file are
  removed only while each still holds what encrypting wrote (its size and SHA-256), and the item
  fails with the reason and the alternatives.

### Retry and the file rules

New bytes go out only when the destination's rules take them, checked where they go out
(#2406). A Retry is never stopped from settling an upload that may already have landed.

- **Up front.** `operation.retry` asks `OperationService::retryRefusal` first. When nothing in the
  operation needs settling (no item or data file is `unknown` or `uploading`, and no share is
  `unknown`), every
  item still to send is checked: a plain file under the name its first attempt chose, an
  already-encrypted item by the exact page and data file encrypting wrote (a data file already
  uploaded isn't judged again, and one still to send needs `servesSplit`), an item not encrypted
  yet by the largest page, and a built album page by its file (one not built yet is checked once
  it is built). A refusal sends nothing and
  answers "Retry didn't start. <file>: <reason>" with `details.itemId` and the saved destinations
  that take the files. An album's refusal names no alternative: Edit album chooses where an
  album goes.
- **Where bytes go out.** `OperationService::run` checks the object about to be sent before each
  upload attempt, under the name that attempt sends (the file, or an encrypted item's page; a
  name chosen again after a collision too). `sendData` checks a split upload's page and data file,
  and that the destination still serves that form, before any new data bytes. So a first
  attempt, a Retry and an uncertain outcome reconciled as missing are all covered. A refusal
  sends nothing, and names no other destination. It leaves the item `unknown`, with the reason, when its first copy may be at
  the destination: a resend to a destination that names its objects (`serverNamesObjects`), or a
  journaled upload. Otherwise the item fails.
- **Albums.** A page is checked against the rules after it is built and before it is sent
  ([albums](share-as-one-page.md#where-it-works)); its History thumbnail is made first. A
  possible second copy (`page.secondCopy`) is recorded only when a resend actually starts.

A provider still checks the file itself before its request: the Catbox provider refuses a file
`fileProblem` refuses without starting its helper.

### Other uploads go to

A destination that takes only some file types lists them in `acceptedTypes`: an image host
such as Imgur, or a custom uploader set to take **Images** only (its `acceptedTypes` is every
image type put.gd knows, `destinationrules::imageTypes`, and it reports `encryptUnavailable`
and `pageUnavailable`, because an encrypted link and an album are pages). Its profile can name
another saved destination in `otherUploads` ([configuration](configuration.md#other-uploads-go-to)).
There is no app-wide switch: naming one is the user's standing choice to route automatically,
and a new destination is never linked for the user. The user guide's words are in
[errors](../user/errors.md#uploads-an-image-host-doesnt-take).

The rule is the same at every entry point (a capture, **Upload clipboard**, `upload.files`, a
recording's Upload, `putgd-cli` and MCP):

- **Linked.** Whatever the destination refuses for its type goes to the linked destination
  without asking: text, other files, video recordings it can't take, and encrypted links or
  albums it can't make. A mixed selection splits, a copied file list included. A size refusal
  never follows the link. When the linked destination itself refuses (its type, its size, an
  encrypted link, an album, or it can't take this upload at all), the whole request doesn't
  start, and the refusal gives the linked destination's own reason.
- **Not linked.** A request holding any file the destination refuses for its type, or copied
  text, uploads nothing: it is refused as a whole before anything is sent.

In both, a file of several that is too large for the destination itself (or for the Largest file
limit) is left out and the rest upload, named once in the notice; only when every file is too
large is the request refused ([file-manager-upload.md](file-manager-upload.md)).

`FileUploads` holds the rule. `follow` returns the linked destination when the refusal is
`destination_type_unsupported`, the link is usable for this upload's sharing and Encrypt choice
(`candidate`) and it takes the file under its own rules; otherwise it fills `linkRefusal` with
why the link won't. `refusal` turns what each rule refused (`Refusals`: not taken, neither
takes, too large for the link, too large for the destination itself, link unusable) into one
error for the whole request. `capabilityRefusal` does the same for an encrypted link or an
album, and `withOtherUploadsFix` for a single type refusal from a destination that links none.
The type phrase (`typePhrase`, "PNG, JPEG and GIF", or "images" when every image type is taken)
and the recovery sentence R (`recovery`, "Choose where other uploads go in Destinations →
Imgur, then upload again.") live in `core/ImageTypes.h`, so Settings, the tray and the notices
say the same words.

**Rule refusals are not failures.** `ruleRefusal` marks the error with `details.ruleRefusal`,
and `fixIn: "otherUploads"` where Other uploads can fix it. Every surface that treats failures
specially honors it: the notification has normal urgency and no Save diagnostics, the tray shows
no failure badge and leaves it out of Failed uploads, and History shows a recorded request as
"Didn't start", muted, with no Retry or Save diagnostics. Save diagnostics stays for real
failures. The details are `profileId`, `otherUploads` (ID or `null`), `refusedBy`, `cause` (the
message without R), and optionally `files` and `alternatives` `[{profileId, label}]` (data only,
never said in the notice). `refusal` and `capabilityRefusal` set both, with `files` as
`[{name, code, refusedBy}]` for a refusal that covers several files; `withOtherUploadsFix` keeps
a single file's own details without them, and `privateProfile` adds neither. `error.message` is the notification's body.

- **Captures and Upload clipboard.** A still capture is a PNG, which an image host accepts, so it
  never follows the link because of its format. It can follow the link for a capability the
  destination lacks, such as encrypted links or private uploads; recordings are covered below.
  Copied text and copied files are
  checked as one request before anything is stored (`OperationService::admitImported`). What
  follows the link moves the operation there (`moveDestination`). A mixed copied file list
  splits after acquisition into two operations: the first keeps what its destination takes and
  the second, which the first names, takes the rest to the link. Both join the clipboard copy
  group before any link is committed and both are recorded before either sends. A copied folder
  the payload doesn't zip isn't split around: its acquisition refuses the whole list, so nothing
  of it uploads.
- **upload.files.** The files the destination takes are one operation, and the ones that
  follow are a second, to the linked destination. The selection is checked against the
  resource limits as a whole before it splits. Every record is saved before any part starts:
  when one can't be saved, none starts, and a part already saved ends as
  `operation_not_started` ("Upload didn't start because put.gd couldn't record the rest of this
  request. Upload the files again."). If even that can't be saved, put.gd says History has
  unsaved results and never retries that part from its row. The reply's `operationId` is the
  first, and `operations` lists every part's ID. Without `encrypt` in the request, each part
  keeps the Encrypt choice of the destination the request was for. A file manager's client
  waits until every part has acquired its files, and posts no notice of its own for a rule
  refusal: the resident posts it, with its button.
- **A recording.** When no destination was chosen in the review (or `recording.upload` names no
  `profileId`) and the chosen format is one the destination refuses (MP4 or WebM on an image
  host), the review shows the linked destination as the one **Upload** goes to and says why in
  its details ("Imgur doesn't accept MP4, so this clip goes to Files, where it sends other
  uploads."), and `recording.upload` follows the link before the export
  (`RecordingService::Host::follow`). The link's own rules still apply: an estimated size over
  its limit warns, and the exact export decides. A GIF goes to the image host itself.
  `recording.review` `inspect`'s `upload.followed` says the window shows the linked destination.
- **An encrypted upload** (**Capture region (encrypted)**, **Upload encrypted files…**,
  `encrypt` `true`, or the destination's own Encrypted links setting) goes to the linked
  destination when the destination can't encrypt and the link can
  (`OperationService::encryptingProfile`). Its encrypted-page check is the link's.
- **A new album** goes to the linked destination when the capture default can't show albums.
  An album draft keeps its own destination.
- **A private upload** (#2431) to a destination that takes only some types and can't upload
  privately goes to the link when that one can (`OperationService::privateProfile`); otherwise
  nothing starts (`unsupported_capability`, a rule refusal Other uploads can't fix, so no
  button).

Each operation that went to the link carries `request.routedFrom` and History's note,
"Destination changed to Files because Imgur doesn't accept .txt files."
(`destinationChangedNote`). The note follows the state words in History's details, never in
their place.

**One notice per request.** The parts of a split carry `request.id` and `request.parts`, and
the tray holds each part's ending until the last one ends, then says the whole request once
(`TrayController::requestNotice`). A request whose every part was stopped by a rule says its
first refusal, with **Choose what happens**. A split where a part was refused by a rule, cancelled
or skipped because its name already exists there, and nothing went wrong, is titled "N of M uploaded", M counting files across the
request, with normal urgency and no Save diagnostics. "Finished with errors" is only for a part
that really failed, whose outcome is unknown, that was interrupted, that lost a share link or
its local copy, or that ended with an operation error. Each part says its own
outcome after what it uploaded ("1 file for Pics was cancelled.", "The upload to Files was
interrupted.", "Its share link couldn't be created or confirmed. Check it in History.", "Its
local copy couldn't be saved.", or for a part that uploaded nothing "The local copy for Files
couldn't be saved.", "1 file for Files was skipped because its name already exists there."). The clipboard sentence adds up every part's copy: a split that copied
each link as it finished says "Each link was copied as it finished; the clipboard has the last
one."

**Choose what happens** is a notification action, and clicking the notice does the same. It
opens Destinations → Imgur with the Other uploads **Go to** box focused (the UI process view
`otherUploads:<profile id>`), or Destinations alone when that destination has been removed. It never uploads or replays the refused request. When no
notification server answers, the resident opens a non-error dialog with the same words ("Upload
didn't start — put.gd", **Choose what happens** and **Close**) instead of dropping the refusal;
the main window's **Upload files…** always uses that dialog.

The setting is the **Other uploads** card (`OtherUploadsCard`), shown only on a destination that
takes only some types: in the Imgur panel under **Upload with**, and on a custom uploader's
page when it takes Images only. Its **Go to** row (accessible name "Other uploads go to", a
`Ui::choiceBox()`) offers **Don't upload** (the default), each saved destination that takes every
type and doesn't send its own uploads elsewhere (`OtherUploadsCard::eligible`), a separator, and
**Add destination…**, which starts the add flow; cancelling it leaves the value as it was, and
the new destination is chosen only if it is eligible. The line under it says what happens, from
the type phrase and what the chosen destination can make:

- Don't upload: "Imgur takes PNG, JPEG and GIF files only. An upload holding anything else, or
  copied text, doesn't start. Encrypted links and albums don't upload either." ("<Name> takes
  images only." when every image type is taken.)
- Linked: "Copied text and files Imgur doesn't take, such as WebP or video recordings, go to
  Files without asking. So do encrypted links and albums. Limits on Files still apply, and
  images too large for Imgur aren't sent elsewhere." The "such as" clause names the recording
  formats the destination refuses ("WebP" for .webp, "video recordings" for .mp4 and .webm). The
  second sentence follows the linked destination: "So do encrypted links and albums.",
  "Encrypted links and albums don't upload.", "So do encrypted links, but not albums." or "So do
  albums, but not encrypted links."

Agents drive the card with `ui.imgurDestination` `setOtherUploads` and `addOtherUploads` (MCP
`drive_imgur_destination`) on any destination that shows it, and `ui.show`
`{"view":"otherUploads","profileId":…}` opens it focused, as **Choose what happens** does.

`OperationService::routes()` reports every hotkey command in `capabilities.routes` as
`{available, profileId?, acceptedTypes?, otherUploads?, reason?, reasonCode?}`. It is routing
information for the surfaces that offer a command, not a promise that an upload succeeds. A
command that still works for some of its content, such as **Upload clipboard** on an image host,
stays available, with `reason` saying what can't go and where to fix it ("Imgur takes PNG, JPEG
and GIF files only, so copied text and other files can't upload." then R). Settings → Hotkeys
shows that reason on a row with a key, and the reason of a command that can't work at all
(`available` false) on every row. **Upload files…** starts on the files the destination takes
while it links none, and the file managers that can read a marker offer **Upload with put.gd**
only for those ([file manager upload](file-manager-upload.md#image-hosts)).

The tray's Output submenu says it in its read-only summary, right after "All actions: …":
"PNG, JPEG and GIF only" (or "Images only") when nothing is linked, "Other uploads: Files" when
it is. With mixed outputs, one line for each such destination in use: "Imgur: PNG, JPEG and GIF
only" or "Imgur · other uploads: Files". Under the album rows it shows **Add host for albums…**
while no destination can show an album, which opens Destinations.

## Imgur

The `imgur` provider (`src/storage/imgur/`) has no API key to use: Imgur gives none out. It uploads
through imgur.com's own upload page in the user's installed browser, one `putgd-imgur-worker`
process per request ([imgur.md](../user/imgur.md)).

- **Transport.** Chromium-family browsers are driven over `--remote-debugging-pipe` (the DevTools
  protocol on fds 3 and 4, NUL-delimited; no port). Firefox is driven over WebDriver BiDi on the
  loopback port it picks (`--remote-debugging-port=0`, read from its stderr) through a small
  RFC 6455 client in the worker. The browser starts headless; how its processes are ended is
  under **Ending a browser** below.
- **Page.** A preload hook reports each call Imgur's page makes to `/3/album`, `/3/upload/checkcaptcha`
  and `/3/upload`, as it starts and with its answer. Every request outside Imgur's https hosts is
  refused (reCAPTCHA's hosts only in a visible window; none in the sign-in window, where a person
  may use Google or Apple). Before the file goes into `#file-input`, the page's origin is checked.
- **Outcome.** From the moment the file is handed over, the upload is unknown unless the page says
  for sure that nothing was sent: an album refused, a check asked for before the upload call
  started, the anonymous size dialog, the type toast. The receipt takes only a link that
  `imgur::acceptedLink` accepts, whose id matches the reported image, with the image's and the
  album's delete keys and the client ID the page used. A check goes to a visible window on the same
  profile (allow-list on, reCAPTCHA allowed), and the same upload continues there. A signed-in profile
  that isn't signed in opens a visible sign-in window with no allow-list; once Imgur says it's signed
  in, that window closes and the upload resumes in a new background session on the same profile, with
  the allow-list on (a check there goes to a separate check window). Albums the unfinished attempts
  made are deleted.
- **Deletion.** Imgur's own delete calls run inside its page for the image and the album. The image
  counts as deleted on Imgur's `success: true`, a 404, or its link redirecting to Imgur's removed image.
  A lost answer leaves it unknown. An album that isn't confirmed leaves a retryable
  `image_deleted` phase.
- **Keys.** `deletehash` and `albumDeletehash` stay in History's store. `StorageReceipt::withoutDeleteKeys`
  replaces them with `[redacted]` in every session reply (`LocalServer::response`), and
  `Operation::publicJson` does the same for observations.
- **Capabilities.** `acceptedTypes` png, apng, jpg, jpeg, gif; `maximumObjectBytes` is the GIF limit
  (200 or 400 MiB), and each still type has its own 20 or 50 MiB. `encryptUnavailable` and
  `pageUnavailable` are set, so [Other uploads go to](#other-uploads-go-to) applies.
- **Browsers.** `imgur::detect` puts the desktop's default browser first when put.gd can drive
  it (`imgur::defaultBrowser`): the first valid, installed application that `[Default
  Applications]` names for `x-scheme-handler/https`, then `http`, reading `mimeapps.list` files
  in XDG order with the desktop's own `<desktop>-mimeapps.list` first. With no valid default,
  Automatic uses the usual order. A default that is a browser from Flathub that put.gd drives
  resolves to that Flatpak. It then looks on `PATH` for Chromium, Chrome, Brave, Edge, Vivaldi, then Firefox and
  Firefox ESR. When the browser Automatic picked won't start, the worker tries the next one. Every
  browser runs with put.gd's own profile, never the user's. A distribution wrapper script that only execs a Snap (Ubuntu's
  `/usr/bin/firefox` and `/usr/bin/chromium-browser`) is resolved to that Snap
  (`imgur::snapBehindWrapper`), on `PATH` and as a chosen program path alike. A Flatpak export
  found on `PATH` is skipped. Flatpaks come last (`imgur::flatpakBrowsers`), in the same order:
  `org.chromium.Chromium`, `com.google.Chrome`, `com.brave.Browser`, `com.microsoft.Edge`,
  `com.vivaldi.Vivaldi`, then `org.mozilla.firefox`. For each, put.gd asks `flatpak info` for its
  installation, `flatpak info --show-permissions` for network access (without it the sandbox
  reaches neither Imgur nor Firefox's loopback BiDi port) and `flatpak info --show-location` for
  its exported `<installation>/exports/bin/<id>` launcher, and starts it with `flatpak run
  --user`, `--system` or `--installation=<name>`. `flatpak run` hands fds 3 and 4 through to a
  Chromium-family Flatpak, so it uses the same DevTools pipe as a native one and opens no port.
  A Flatpak is reported (`detectBrowsers`) and saved by its launcher, and a chosen launcher is
  accepted only for those six.
- **Ending a browser.** The browser runs in its guardian's process group: the worker forks the
  guardian first, as the group's leader, and the browser joins that group before it runs. A
  group's number can't be handed out again while any process is in it, so the guardian's
  signals reach only the browser's processes. The worker asks the browser to close and waits up
  to 1.5 s for its first process to exit; if it hasn't, the worker sends the group SIGTERM and
  waits up to another 2 s. Then it sends the group SIGKILL, which ends the guardian too. The
  browser's first process gets a SIGKILL parent-death signal (`PR_SET_PDEATHSIG`), except a
  Flatpak Chromium's (below). If the worker dies first, the guardian (its pipe closed without the worker's
  "done" byte) sends SIGTERM to its group, waits 2 s, then sends SIGKILL. A Flatpak Chromium
  gets no SIGKILL parent-death signal: its first process is bwrap, and a hard kill there would
  leave the sandbox its zygote got from the Flatpak portal running. When the worker dies, the
  pipe closes and the browser closes itself. A tab the worker opens (Vivaldi starts with no page)
  is sent to about:blank before anything else, because Vivaldi answers nothing on it until it
  navigates.
- **Folders.** A Snap's profile and staged files live under `~/snap/<snap>/common/putgd/`,
  a Flatpak's under `~/.var/app/<id>/putgd/`, and any other browser's
  signed-in profile under `<data home>/putgd/imgur/<profile id>/<browser kind>`, each 0700. A
  `putgd` folder that is a link is refused. Sign out (`signOut`) deletes every sign-in folder for
  the destination, whichever browser made it and whether or not it is still installed, and never
  deletes through a link: a folder that is one fails sign-out with `imgur_browser_profile_denied`
  and is named.
- **No browser.** An upload's `imgur_browser_missing` carries `details.handoff`; Check browser's doesn't, and opens nothing. `OperationService::handOff`
  copies the image and emits `browserHandoff`, and the resident opens imgur.com/upload.
- **Lab only.** `PUTGD_IMGUR_FORCE_CHALLENGE=1` sends a headless attempt to the visible window
  before anything is handed over, for live acceptance of that path. Production never sets it.

## SFTP

The `sftp` provider (#1871) uses the user's own OpenSSH client as its transport and speaks
SFTP version 3 over it in `putgd-sftp-worker` (invoked by the resident with `--session`, or
`--version-json` for package audits). It links no SSH library, so `~/.ssh/config`
(aliases, ProxyJump, `IdentityFile`, `IdentityAgent`, FIDO keys, crypto policy) applies as in
a terminal, and the packages depend on the OpenSSH client instead of bundling one. The
resident links only the settings rules (`SftpCommon`) and the provider; the worker is the
only SFTP target with Qt Network, for Test's link fetch.

**Transport.** Every connection runs `ssh` in a new session (no controlling terminal) with
`LC_ALL=C`, put.gd's own variables and any askpass removed and the AppImage's library
overrides undone (`host::environment()`), and these options:

```
-T -x -a -o ClearAllForwardings=yes -o RequestTTY=no -o RemoteCommand=none
-o PermitLocalCommand=no -o EscapeChar=none -o ControlMaster=no -o ControlPath=none
-o UpdateHostKeys=no -o NoHostAuthenticationForLocalhost=no -o VerifyHostKeyDNS=no
-o CheckHostIP=no -o KbdInteractiveAuthentication=no
-o StrictHostKeyChecking=yes -o NumberOfPasswordPrompts=1 -o BatchMode=no
-o ServerAliveInterval=15 -o ServerAliveCountMax=4 -o ConnectTimeout=20
-o UserKnownHostsFile=<see Host keys>
[-i <keyFile> -o IdentitiesOnly=yes]
-s [-p port] [-l user] -- host sftp
```

`BatchMode` stays off because it disables askpass. Keyboard-interactive is off so a server's
own prompts never reach askpass. A check of a recorded upload adds
`GlobalKnownHostsFile=/dev/null` (see Receipts). The `-i` pair is there only when the destination names a key file (#1892): ssh then uses only
the identities the settings name (this key, `IdentityFile` keys, and certificates: `CertificateFile`, or
else a `-cert.pub` next to a key),
in ssh's own order, and no other agent key. Before a new connection starts ssh, and in
`setup.inspectAccount` before it runs `ssh -G`, the worker checks the file
(`sftp::keyFileProblem`: missing, not a readable regular file, a public or PuTTY key, or a key
owned by the user with any group or other permission bit, which ssh's `sshkey_perm_ok` refuses)
and fails with an `ssh_key_*` code and `details.field` `keyFile`; Test reports that as a failed
sign-in step without connecting. Trust resolves the address and runs the host-key probe, which
offers no key, so it doesn't check the file. The check reads only the file's type, first bytes
and mode: a private key with corrupt contents passes it and fails in ssh. These
messages name the key file, never its folder. `ssh -G` with the same destination and `-i` arguments gives the resolved host, port,
user, `HostKeyAlias`, the key files that exist (tilde-expanded), `IdentityAgent`, whether a
ProxyJump or ProxyCommand is set (never its value), and the user's `UserKnownHostsFile` and
`GlobalKnownHostsFile`, which are split on spaces, so a path with a space in it isn't
supported. A known_hosts path that still holds a `%` token, a `${VARIABLE}` or a `~user` after put.gd's own
`~/` expansion can't be read the way ssh reads it: put.gd fails closed with
`ssh_known_hosts_unreadable` and nothing connects. The agent is `SSH_AUTH_SOCK`, else the first socket of
`$XDG_RUNTIME_DIR/{gcr/ssh, keyring/ssh, ssh-agent.socket, openssh_agent,
gnupg/S.gpg-agent.ssh}`. Only stable startup failures in ssh's stderr map to codes (unknown or
changed host key and in which file, permission denied, refused, timed out, host not found,
subsystem refused); a server whose only remaining method is `keyboard-interactive`, or a prompt
askpass doesn't answer, is `ssh_needs_one_time_code`; a stream that starts with something other
than an SFTP packet (shell startup output) is `ssh_no_sftp`; anything else is `ssh_failed` with
ssh's exit status. No error, test journal or diagnostics package carries ssh's stderr or the
server's SFTP status text: messages are put.gd's own words, the SFTP status named
(`permission denied`, `failure`, …), and the known_hosts file put.gd itself chose to check.

**Askpass.** ssh closes inherited descriptors, so a secret can't travel on a pipe. Before each
connection the worker opens a Unix socket in a new 0700 directory under `$XDG_RUNTIME_DIR`
(else the temporary directory), with a 32-byte random token, and sets `SSH_ASKPASS` to
`putgd-sftp-askpass`, `SSH_ASKPASS_REQUIRE=force`, `PUTGD_SFTP_ASKPASS_SOCKET`, and
`PUTGD_SFTP_ASKPASS_TOKEN`. The
askpass sends the token, ssh's `SSH_ASKPASS_PROMPT` kind and the prompt, one line each; the
worker checks the peer's UID, compares the token in constant time and answers `ok` and the
secret, or nothing. A secret goes only to the ssh process the worker started: the asking
process's parent (`SO_PEERCRED`, then `/proc/<pid>/stat`) must be that ssh, so the askpass of a
jump host's ssh or of a ProxyCommand's child gets nothing. Answers go only to OpenSSH's own
local prompts, compared as whole strings, the trailing `: ` included, with no trimming,
truncation or prefix match (`sftp::matchPrompt`): the password to `<user>@<host>'s password: `
for the resolved user and host or `HostKeyAlias`, the passphrase to
`Enter passphrase for key '<file>': ` for a key file the destination's settings name, each at
most once per connection. The key path is cut to its first 100 bytes, as OpenSSH's `%.100s` cuts
it; when two configured key files share those 100 bytes the prompt can't name one, nothing is
answered, and the error says so. A ProxyJump hop's password prompt, a server's keyboard-interactive
text or a PIN prompt gets nothing. A touch notice is recorded (`touched` in the error details)
and sent to the resident as a `notice` event; during Test it becomes the setup job's event and the destination's page shows "Touch your security key". When sign-in ends, either way, the socket and its
directory are removed and the worker wipes both secrets (an upload keeps them until the request
ends, for the cleanup reconnect below); the request's own credential fields are
taken out of it as it arrives and dropped once read. Only requests that sign in carry the
password and passphrase from the resident; Settings' address check (`inspect`) gets only
whether a password is set. `putgd-sftp-askpass` is C and links only the C library, because ssh
runs it under the host's library path even when put.gd runs from its AppImage.

**Sessions.** A worker serves one destination: request lines carry an `id`, and events
(`progress`, `checkpoint`, `notice`) and the one completion carry it back; `{"cancel":id}` and
`{"ack":…,"id":id}` are the control lines. A cancel holds from the moment it arrives, also for
a request still queued, which then starts no ssh. The worker keeps its ssh connection between
requests and exits after 60 seconds with none. The provider keeps a worker that answered in
the last 50 seconds for the next request to the same destination (profile, settings,
credential reference and credential generation), so one connection serves an operation's name
check and upload and a burst of uploads; a reaper thread retires idle workers every 10 seconds
whether or not their destination is asked again. `anticipate` connects one ahead when an
upload action is invoked; the provider joins those threads before it is destroyed. A worker
whose request was cancelled is not reused. A worker that sends nothing for 200 seconds, or
doesn't finish a cancel within 45, is killed and a mutation's outcome is unknown, with the path
of the worker's last checkpoint. Resident shutdown calls `SftpProvider::shutdown()` before it
waits for operations: running requests are cancelled and get at most 30 seconds from then, a
cancel already under way included.

**Client.** Every reply must answer a request still outstanding, exactly once; a reply put.gd
didn't ask for, or a second one, is a protocol error that ends the connection. One read pass
takes at most 1 MiB before it parses. Replies are bounded before use: a packet at most 1 MiB; a
version reply at most 64 extensions (names up to 256 bytes, data up to 4096); a status message
up to 4096 bytes and its language tag up to 256; a handle up to 256 bytes; a name list at most
1024 entries, each name up to 4096 bytes and its long name up to 8192. The folder setting
is at most 4096 bytes; a relative folder is joined to the login folder and the file name is appended,
so the path sent can be longer. At end of file the replies already read are still
delivered; only requests without one fail. The server must answer version 3 exactly.
Extensions are used only at the versions put.gd implements (`fsync@openssh.com` 1,
`statvfs@openssh.com` 2, `limits@openssh.com` 1); `limits@openssh.com` bounds read and write
chunks by its read, write and packet sizes (with the packet header), capped at 64 KiB, else
32 KiB.

**Host keys.** When the user's own files (`UserKnownHostsFile` and `GlobalKnownHostsFile`, each
looked up with `ssh-keygen -F` for the host token: `HostKeyAlias`, the host, or `[host]:port`)
have any key for the server, `UserKnownHostsFile` is only the user's files, and their entry
decides alone. Otherwise put.gd's own file is added after them. A lookup that fails (ssh-keygen
missing, a file that can't be read, an exit status other than found or not found) fails closed
with `ssh_known_hosts_unreadable`. `UserKnownHostsFile none` is passed on as `none`. put.gd's
file is `<config root>/ssh/known_hosts`, in its own 0700 folder; before it is handed to ssh an
`lstat` must show a regular file of this user's with mode 0600 in a folder of this user's that
isn't a symbolic link (a file not there yet is fine). put.gd never writes the user's. Ordinary
connections honour the user's `KnownHostsCommand`, but an upload needs a known_hosts line it can
record, so one whose server only that command vouches for fails before anything is sent. Keys never come from DNS or the server, localhost isn't exempt,
and there is no second check by IP address. A ProxyJump hop's own host key follows the user's
ssh settings, as in a terminal.

An unknown key fails the connection with `ssh_host_unknown_key`. Test then probes, after
askpass has stopped and with a fresh environment that has none: ssh with `BatchMode=yes`,
`StrictHostKeyChecking=accept-new`, `HashKnownHosts=no`, a new temporary `UserKnownHostsFile`,
`GlobalKnownHostsFile=/dev/null`, `PreferredAuthentications=none` and `IdentityAgent=none`
over the same route, so the key ssh accepted is written to that file and no credential is
offered to the destination (a jump host on the route still signs in with the user's own
settings). Its fingerprint (key type and unpadded base64 SHA-256 of the key blob, as
`ssh-keygen -l` prints it) goes into the error details. `trustHostKey` refuses when the user's
settings turn known_hosts off (`ssh_known_hosts_off`), when the host token isn't one literal
host (a `HostKeyAlias` pattern, list or negation: `ssh_host_alias_pattern`), and when the
user's files already know the host (`ssh_host_key_known`). Otherwise it probes again and keeps
the line only when it is recorded under that exact token with exactly the fingerprint given.
Writing holds an exclusive lock (`known_hosts.lock` in the same folder) across workers,
refuses a folder or file that is a symbolic link or not a regular one (checked with `lstat`),
reads the whole file and refuses one over 16 MiB rather than drop lines, replaces this host's earlier line only while
it still holds the fingerprint the destination recorded (else `ssh_host_key_mismatch`), writes
through a temporary file and checks the result is a regular 0600 file of this user. The
resident then records the fingerprint in the destination's `hostKeyFingerprint` itself,
conditional on the configuration revision the trust began with. The key is written first, so an
edit meanwhile leaves it trusted while the job says the fingerprint wasn't recorded; the record changes the
destination's check fingerprint, so an earlier Test no longer vouches. A changed key is in the
user's file when their files had an entry for the server, `ssh_host_key_changed`, which names
that file and `ssh-keygen -R`; otherwise only put.gd's file can hold it, `ssh_trusted_key_changed`
(old and new fingerprints, re-trust). Neither repeats ssh's own lines. A trusted
key stays in put.gd's file after its last destination is removed, a harmless leftover.

**Uploads.** The folder is resolved first (`realpath`, then `stat` must show a folder); a
resolved path that isn't valid UTF-8, or doesn't come back byte for byte, is refused before
anything is written (`sftp_path_unsupported`); a
missing one is `sftp_folder_missing` with the path as the settings name it, resolved from the
login folder for a relative path, and only `createFolder` (an explicit setup step for the saved
folder, up to 4096 bytes, given with the path its Test reported) creates it, level by level, and
only while the configured folder joined to the login folder is still that path (symbolic links
aren't resolved again, so a parent link changed meanwhile can redirect it). The canonical (realpath) folder plus the
name is the path every name check, receipt, lock key and deletion uses. The path and the
verified server are checkpointed before the open. The file opens under its final name with
`WRITE|CREAT|EXCL` and no attributes, so the server's umask applies; once that request is sent
its reply is awaited for up to 20 seconds whatever a cancel says, so a handle that comes back is
never lost and the cleanup below can be attempted; a lost reply leaves the outcome unknown. Right after the open an `fstat`
records the new file's owner; it waits at most 5 seconds, and without an answer nothing can be
removed safely, so the outcome is unknown with the path. After a cancel or failure the CLOSE and REMOVE get 3 seconds on the
upload's own connection, sending included (a packet ssh can't take in time ends that
connection); on a slow link they wait behind the writes already in ssh's buffers
(#1888), so ssh is then ended and a new connection removes the file, only while it is still a
regular file of that owner and no larger than the upload. When the connection itself broke, put.gd goes
straight to that new connection, but only when the `fstat` after the open gave the file's complete
regular-file attributes (size, owner, times, type); otherwise nothing is removed and the outcome is
unknown with the path. A new `lstat` that finds no such file confirms the file is already gone. That connection is pinned as History's
checks are: only the known_hosts lines the attempt was verified by, and the same host, port and
user; otherwise nothing is removed. An upload keeps its password and
passphrase until it ends for that reconnect. The resident gives a cancelled request 45 seconds
before it stops the helper; Quit gives an active request at most 30, even with a cancel under way; cleanup that can't be confirmed is reported as unconfirmed, with the
path. When the `fstat` answer lacks the owner, type or times, CLOSE and REMOVE share one 8-second budget on the upload's own connection and no new connection is tried. A REMOVE answered "no such file" is reported as already gone, never as removed. A refused open followed by an `lstat` that finds the name is a collision, never
reconciled into ownership. Writes are pipelined, up to 64 in flight; progress counts only
acknowledged bytes, and no acknowledgement for two minutes ends the upload. A packet is never
cut short by a cancel. The bytes sent are hashed and must match the artifact's SHA-256. Then
`fsync@openssh.com` when offered, `fstat` of the handle (which must report size, owner, times
and permissions), a checkpoint of those plus the SHA-256, close, and an `lstat` that must show
the same regular file. Finalization starts once the server has acknowledged every byte; a cancel
from then on is ignored and the upload finishes. A cancel or failure before that is a cleanup
attempt as above, with the outcome removed, already gone or unconfirmed; its message says the
partial file was removed only when the server confirmed it, and otherwise names the path to
check. A write refused
with the generic `SSH_FX_FAILURE` is `sftp_disk_full` only when `statvfs@openssh.com` shows less
free space than the file needs.

**Receipts.** `objectReference` holds `path` (canonical, absolute), `location` (`host:/path`,
the notice and Copy path), the server (`host`, `port`, `user` as `ssh -G` resolved them, and
`knownHosts`: the known_hosts lines ssh would accept for it, found with `ssh-keygen -F` in the
files that connection checked, the user's, global and put.gd's, hashed names, patterns and
`@cert-authority` lines included), `hostKeyFingerprint` (shown only, computed from the recorded
line), and `size`, `mtime`, `uid` and `sha256` from the upload's own handle. An upload whose
lines can't be found fails closed before anything is sent. ssh's own output is never read for the
server's identity: a ProxyCommand or jump host could forge or displace it; `concurrencyToken` is the SHA-256 and `directUrl` is Link address plus the
percent-encoded name, or empty. The lock key and History's identity are the resolved host, port,
user and canonical path. `reconcile` claims a file only with the attempt's own journaled
evidence: the path checkpointed before the open, then the handle's size, mtime and uid and the
SHA-256 checkpointed before the close, an `lstat` that matches them and a read-back with that SHA-256,
which is done only up to 256 MiB, so a larger file stays unknown. Without it the result is unknown with the path (`sftp_reconcile_unknown`); with
nothing journaled the attempt never opened a file, so the name is `missing` for this upload.

**Deletion and capabilities.** `stat`, the check before removal and `reconcile` connect with
`UserKnownHostsFile` set to a private temporary file holding only the recorded lines,
`GlobalKnownHostsFile=/dev/null`, `KnownHostsCommand=none` and `StrictHostKeyChecking=yes`, so
ssh itself proves the server satisfies the recorded entries: any recorded key, or a certificate
from a recorded authority (certificate authorities come only from known_hosts files, so the
recorded lines are all of them); any host-key failure there is `sftp_server_changed`, as is a
destination that now resolves to another host, port or user. A session connection verified by
exactly those lines (a test checking its own upload) is reused. A record whose server is known
only through a certificate authority has no display fingerprint (it is the first ordinary key
entry's, when there is one) and can still be deleted: the
recorded lines are what counts, in History and the worker alike. Then a
regular file with the recorded size, mtime and uid and, up to 32 MiB, the recorded SHA-256. The
intent is checkpointed through the deletion's durable checkpoint before that file check, so
waiting for the journal never makes the check stale, an
`lstat` right before `REMOVE` must still match, and an unclear outcome keeps the intent as the
deletion's progress. A receipt without the server identity and file fields can't be deleted
(`receiptCapabilities` turns removal off, `sftp_delete_unavailable`). SFTP has no conditional
remove, so a file replaced between that last check and the removal is removed too; the window is
one round trip, documented in `deletionEffect` as R2's ignored `If-Match` on DELETE is. Not
guarded against: another writer's byte-identical file with the same size, time and owner, and a
file swapped in at the path while put.gd's own exclusive handle is open. Capabilities:
conditional create, conditional delete in that sense, stat, remove, 255-byte names, and URLs only
with a Link address; no replace, so a `condition` other than `absent` is refused.
`diagnosticSettings` shows only whether server, user, folder and Link address are set. Without a
Link address, capture summaries say "Upload only", never "Shared link".

**Test.** connect, hostKey, signIn, folder, upload, link and cleanup steps, each with what it
proved. The test file `putgd-test-<uuid>.txt` is recorded in a checkpoint before it is created;
`fsync`, `fstat`, close and the `lstat` after it are all checked, and the uploaded receipt is
recorded only when that `lstat` confirmed it. A name that holds another file by then gets no
`REMOVE`, and a lost reply to the test file's open leaves the file unknown: both report cleanup
`unconfirmed` with `cleanupPath`. Its link is fetched anonymously and compared byte for byte
(skipped without a Link address); cleanup uses the deletion check above, issues no `REMOVE` for a
file that isn't the test's, and is `removed` or `missing` only when the server confirms, else
`unconfirmed` with `cleanupPath`, which fails the test with the file's path. The result's
`summary` is given only when every step passed. The test writes its journal on its own path, as the custom
uploader's does. Without a Link address the test passes without the link step.

## Google Cloud Storage

The `gcs` provider (#2339) talks to the Google Cloud Storage JSON API from a dedicated helper
process, `putgd-gcs-worker`. The resident links only the pure settings rules (`putgd_gcs_rules`)
and the provider (`putgd_gcs`); `putgd-gcs-worker` is the only GCS product binary linking
`Qt6::Network` and `OpenSSL::Crypto`.

**Authentication and secrets.** Credentials are stored under one named secret (`serviceAccountJson`)
in `CredentialStore` (keychain default `putgd/gcs/<profile id>`, or session memory). The worker
re-validates destination settings on start, parses the Service Account JSON, validates `token_uri`
against Google's HTTPS OAuth2 token endpoints (loopback HTTP allowed only when `apiUrl` is a
literal loopback fixture), signs a short-lived RS256 JWT assertion with OpenSSL `EVP_DigestSign`,
and exchanges it for a Bearer token cached in worker memory. The worker performs best-effort
scrubbing (`fill('\0')` and `OPENSSL_cleanse`) of its private key, email and access-token buffers
before exiting. The Service Account JSON key, private key and Bearer tokens never enter settings,
History, logs, test journals or diagnostics; V4 Signed URLs stored in History necessarily include
the Service Account's `client_email` in `X-Goog-Credential` (test journals strip query parameters
before writing). `diagnosticSettings` reports only non-secret flags and timeouts (never bucket,
prefix, or domain).

**Transfers and preconditions.** Authenticated API requests accept only the official GCS origin
`https://storage.googleapis.com` (default port 443, empty or `/` path) or a literal loopback HTTP
fixture (`127.0.0.1`, `::1`, `localhost`), and resumable session URIs are restricted to matching
`/upload/storage/v1/` paths on that origin. `checkName` queries object metadata
(`GET /storage/v1/b/<bucket>/o/<obj>`); a 404 is `absent` (unless the error reports a missing
bucket). Uploads up to 8 MiB use `uploadType=multipart` with `ifGenerationMatch=0` (or
`ifGenerationMatch`/`ifMetagenerationMatch` for conditional replace); HTTP 412 is reported as a
`collision`. Uploads over 8 MiB use `uploadType=resumable` in 256 KiB-aligned chunks with
`ManualRedirectPolicy` (so GCS's `HTTP 308 Resume Incomplete` is handled directly rather than
treated as a redirect). The session URI is durably checkpointed under `uploadId` before the first
chunk (matching `HistoryStore::journaledOperations` and `OperationService::cleanup`); HTTP 308
without a `Range` header means 0 bytes confirmed (never advancing past server-confirmed offsets,
with bounded no-progress retries), retries probe committed offsets via
`Content-Range: bytes */<total>`, and cancellation sends `DELETE` to the upload URI (accepting
GCS's HTTP `499 Client Closed Request` alongside 2xx/404/410; final-chunk cancellation after all
bytes are sent reconciles or stays `unknown`). Uploaded objects record `putgd-publication-id` and
`putgd-sha256` custom metadata; `reconcile` requires exact publication ID, SHA-256 and byte-size
matches before claiming ownership, and `buildReceipt` requires nonempty `generation` and
`metageneration` along with exact returned object name and parsed byte size (checking `md5Hash`
only when both an expected digest and a returned digest are present; `reconcile` supplies no
expected MD5), keeping incomplete 200/201 replies `unknown` rather than `failed`.

**Links, receipts and deletion.** Public mode (`linkMode: "public"`) produces
`<apiUrl>/<bucket>/<encodedPath>` (`https://storage.googleapis.com/<bucket>/<encodedPath>` in
production) when `publicUrlBase` is null or `<publicUrlBase>/<encodedPath>` when set. Signed mode
(`linkMode: "signed"`) signs local V4 Signed URLs (`GOOG4-RSA-SHA256`, path-style
`/<bucket>/<encodedPath>` on `apiUrl`, 1–7 days) and supports `refreshLink` after verifying the
live object matches the receipt. Receipts store `bucket`, `key`, `generation`, `metageneration`,
`etag`, `sha256`, `bytes`, optional `crc32c`/`md5Hash`, and `linkExpiresAt`, with `generation` as
`concurrencyToken`. `serializationKey` canonicalizes `apiUrl` (lowercased scheme/host, default
port stripped, no trailing slash). `remove` checkpoints `delete_intent` durably before sending the
initial conditional delete
`DELETE /storage/v1/b/<bucket>/o/<obj>?generation=<gen>&ifGenerationMatch=<gen>&ifMetagenerationMatch=<metagen>`,
atomically deleting the exact uploaded generation on both versioned and non-versioned buckets. On
retry after `delete_intent` when the live object is already missing but that generation remains
noncurrent, `remove` checkpoints `purge_generation_intent` durably and sends
`DELETE /storage/v1/b/<bucket>/o/<obj>?generation=<gen>&ifMetagenerationMatch=<metagen>` (without
`ifGenerationMatch`).
`testDestination` requires only object-level permissions (`storage.objects.create`,
`storage.objects.get`, `storage.objects.delete` — no `storage.buckets.get` or
`storage.objects.list`), runs synthetic upload, strips V4 signature query parameters before
journaling/returning receipts, fetches the link with a fresh unauthenticated client (requiring
unsigned anonymous access to return 401/403 in signed mode), conditionally deletes the test
generation, and durably checkpoints `synthetic_resumable_started` (`uploadId`) before cancelling
the resumable initiate+cancel probe.

## Dropbox

The `dropbox` provider (#2359) talks to the Dropbox API v2 and Dropbox OAuth2 endpoints from a
dedicated helper process, `putgd-dropbox-worker`. The resident links only the pure settings rules
(`putgd_dropbox_rules`) and the provider (`putgd_dropbox`); `putgd-dropbox-worker` is the only
Dropbox product binary linking `Qt6::Network` and `OpenSSL::Crypto`.

**Authentication, OAuth2 PKCE and secrets.** Credentials live under two named values in
`CredentialStore` (keychain default `putgd/dropbox/<profile id>`, or session memory):
`appKey` (optional user-supplied public-client Dropbox App key; required when no built-in
App key is compiled into `putgd-dropbox-worker` via the `PUTGD_DROPBOX_APP_KEY` configure-time
environment variable and private `0700`/`0600` build-tree header; custom keys must belong to a
Dropbox app configured for App folder access, though put.gd validates only syntax and does not
query the app's access type) and `oauthSessionJson` (managed exclusively by sign-in and token
refresh; direct injection via `setup.storeCredentials` is refused). Public-client PKCE sends
**no `client_secret`**. `connectAccount` binds the first free loopback port in the exact-match
pool `http://127.0.0.1:45821/callback`..`45824/callback`, validates `peerAddress().isLoopback()`,
generates a 32-byte OpenSSL `RAND_bytes` PKCE verifier (`S256`) and `state` (compared with
`CRYPTO_memcmp`), opens Dropbox's authorization page with `token_access_type=offline` and the
least-privilege scopes `account_info.read files.metadata.read files.content.write sharing.read
sharing.write` (never `files.content.read`)—the `signIn` event's authorization URL intentionally
includes the public-client App key in OAuth's `client_id` parameter while never exposing refresh
tokens, access tokens, or authorization codes—keeps the listener alive on stray probes or invalid
`state`, verifies every required scope is present whenever the token response includes a nonempty
`scope` string, exchanges the code using the exact redirect URI, and fetches
`/2/users/get_current_account` (`account_id`, `name.display_name`, `email`) to bind the session to
`(accountId, appKey, apiOrigin)`. Whenever a post-exchange sign-in check fails (missing required
scopes, missing offline refresh token, or failed `get_current_account`), the worker returns a
`partialSession` (retaining any `account_id` returned by `/oauth2/token`) separately from usable
sessions so `DropboxProvider` centrally preserves matching saved, shared, or unreadable-keychain
grants (handling unresolved identity conservatively) and otherwise attempts remote grant
revocation, explicitly reporting `details.grantRevoked` (and `details.sharedGrantPreserved` when
kept).

`DropboxProvider` carries the full credential-lifecycle and concurrency hardening from #2349:
per-credential serialized token refresh, admitted-operation tracking, and sign-out coordination
(`CoordTable`), atomic worker admission under `CoordTable` that revalidates the cached credential
generation and `oauthSessionJson` before launching a worker while ordinary (non-shared-reference)
sign-out enters the barrier and waits for active refreshes and already-admitted operations to
settle (whereas shared-keychain-reference sign-out leaves the shared credential entry intact and
detaches the signing-out profile's reference without entering that barrier),
generation-matched session adoption and pre-write `credential_stale` rebase retries via
`CredentialStore::updateIfGeneration`, `DestinationStatus::keychainWritten` marking on successful
`connectAccount`, conditional client-only App key saves in `SetupService`, per-credential
pending-persistence storage for rotated refresh tokens when keychain persistence fails transiently,
expired-access-token refresh using the session's bound `appKey` prior to `POST /2/auth/token/revoke`
(treating `invalid_grant` as already revoked), shared-grant preservation (skipping remote
revocation whenever another saved Dropbox destination shares the same grant) and atomic
credential-reference detachment (`detachProfileInDocument`, triggered when another saved
destination shares the same local keychain reference so that entry stays intact locally),
pre-worker-launch credential-binding re-checks, non-secret `appNamespace` (salted SHA-256 hash of
`appKey`) and `accountId` binding required when accepting an upload destination
(`Destination::binding`—refusing upload acceptance with `credential_setup_required` and
`reason: "unlock_required"` when credentials are uncached, or `credential_setup_required` and
`reason: "binding"` when the cached session is missing or malformed, the App key is invalid or
unavailable, or the account, API origin, or App namespace mismatches, so no unbound Dropbox upload
can enter the queue) and validated across object references, resumable upload journals (including
reconciliation), and receipts, and receipt-aware re-added destination
resolution (`servingProfileForReceipt` /
`Settings::profileForDestination`, matching `folderPath` case-insensitively, including the empty
`""` App folder root) across History deletion, link-sharing, and **Unlock saved credentials**. The
worker scrubs App keys and OAuth tokens with `OPENSSL_cleanse` before exiting. `diagnosticSettings`
reports only non-secret flags (`accountSet`, `subfolderSet`, `isAppFolderRoot`, `shareByDefault`,
`customApiUrl`, `builtInOAuthClient`) and timeouts, where `folderPath == ""` reports
`isAppFolderRoot: true` / `subfolderSet: false` and a nonempty `folderPath` reports
`isAppFolderRoot: false` / `subfolderSet: true`.

**Transfers, folders, sharing and deletion.** Authenticated API requests accept only
`https://api.dropboxapi.com` / `https://content.dropboxapi.com` (or a literal loopback HTTP fixture
for offline tests), with `ManualRedirectPolicy` on credential-bearing requests and
`DoNotBufferUploadDataAttribute` on sequential upload bodies with known content lengths. When the
application is configured with App folder access (as in official builds), Dropbox confines file
operations to that app's dedicated folder (`/Apps/put.gd` for official builds), where `""`
addresses the root and `"/Subfolder"` addresses a subfolder. `list_folder` paginates via
`list_folder/continue`. Every `Dropbox-API-Arg` header is encoded as strict US-ASCII JSON with
non-ASCII UTF-16 code units escaped as `\uXXXX`. Uploads are create-only (`condition == "absent"`,
`mode: "add"`, `strict_conflict: true`; overwriting by name is refused with
`unsupported_capability`), and `capabilities().settlesUploads` is `true` so confirmed collisions
are handled as foreign without adopting an identical pre-existing file. Because Dropbox carries no
publication-ownership metadata, `reconcile` after an interrupted upload returns `missing` when
absent, `foreign` when size or `content_hash` differs, and `unknown` with error
`publication_unknown` (never `own`) when a matching file exists. Uploads up to 150 MiB use single-shot `POST /2/files/upload`; larger files use
durable-checkpointed resumable `POST /2/files/upload_session/{start,append_v2,finish}` in 4 MiB-aligned
chunks with 0-byte offset probing and `incorrect_offset` recovery (handling both `append_v2`'s
top-level `incorrect_offset` and `finish`'s nested `lookup_failed.incorrect_offset`, and stopping
with `unknown` on any failed durable checkpoint acknowledgement). Persisted receipts record
`fileId`, `rev` (and `concurrencyToken`), `name`, `folderPath`, `pathDisplay`, `pathLower`,
`accountId`, `appNamespace`, `size`, `contentHash` (Dropbox's 4 MiB block-wise `content_hash`),
and `sha256`. Sharing and conditional deletion require an immutable Dropbox `fileId` (`id:…`) and
revision (path-only receipts are rejected as unsupported). Public sharing runs through
`POST /2/sharing/create_shared_link_with_settings` (`requested_visibility: "public"`) addressed by
the immutable `fileId`, fail-closed link metadata validation (`id` must match, and `rev` must match
or be confirmed via a post-mutation immutable-ID `get_metadata` check when omitted), recovering from
`shared_link_already_exists` via strictly validated `POST /2/sharing/list_shared_links`
(`direct_only: true`), preserving `create_intent` and returning `unknown` on ambiguous responses
(such as HTTP 5xx, malformed/incomplete link listings, or unconfirmed revocation of a non-public
link), and revoking via `POST /2/sharing/revoke_shared_link` after verifying link identity. History deletion checkpoints `delete_intent`
durably and sends `POST /2/files/delete_v2` addressed by the immutable `fileId` with `parent_rev`
from the receipt, giving true server-side atomic conditional deletion (`path_lookup/not_found` →
`already_missing` on an initial worker attempt, or `removed` when retrying the existing worker
deletion attempt after a prior `delete_intent` checkpoint; History's read-only reconciliation
through a replacement destination may still report `already_missing` even when a prior checkpoint
exists; `rev` mismatch → `changed`). `testDestination` verifies both shared mode (upload,
ID-addressed share create/verify, anonymous reachability check, best-effort share-revoke attempt
only after positive link-identity verification—reporting `shareCleanupStatus: "unconfirmed"`
without revoking when identity verification fails (including `shared_link_already_exists` recovery
when no listed link passes identity verification) or when the `synthetic_share_revoke_intent`
checkpoint fails, and also when `revoke_shared_link` itself fails—and atomic `parent_rev` delete; returning `shareTested: true`,
`shareVerified`, `publicReachable`, and `cleanupStatus`) and private mode (upload and atomic
`parent_rev` delete; returning `shareTested: false`, `shareVerified: false`,
`publicReachable: true` because anonymous reachability is not tested, and `cleanupStatus`, with
Settings reporting only that upload and cleanup passed). A pre-upload failure (such as a failed
initial `synthetic_upload_intent` checkpoint) omits `cleanupStatus` (as well as `shareTested` and
`shareVerified`). An early failure before reaching the cleanup phase returns `publicReachable: false`
(omitting `shareTested` and `shareVerified`) with `cleanupStatus: "unknown"` when the upload or
receipt construction fails, or `cleanupStatus: "unconfirmed"` when the post-upload
`synthetic_uploaded` checkpoint fails. Once the synthetic file is uploaded and reaches cleanup,
`cleanupStatus` reports `"removed"` or `"missing"` whenever cleanup and its final durable checkpoint
succeed—including when a sharing step fails (such as a policy-restricted link) and cleanup still
removes the file—or `"unconfirmed"` when the cleanup-intent checkpoint fails, remote deletion fails,
or the final durable checkpoint fails (even after a successful remote delete), in which case a
synthetic test file may remain in Dropbox.

## Google Drive

The `google-drive` provider (#2346) talks to the Google Drive API v3 and Google OAuth2 endpoints
from a dedicated helper process, `putgd-gdrive-worker`. The resident links only the pure settings
rules (`putgd_gdrive_rules`) and the provider (`putgd_gdrive`); `putgd-gdrive-worker` is the only
Google Drive product binary linking `Qt6::Network` and `OpenSSL::Crypto`.

**Authentication, OAuth2 PKCE and secrets.** Credentials live under two named values in
`CredentialStore` (keychain default `putgd/gdrive/<profile id>`, or session memory):
`oauthClientJson` (optional user-supplied Desktop app `"installed"` JSON; required when no
built-in OAuth client is compiled into `putgd-gdrive-worker` via the
`PUTGD_GDRIVE_OAUTH_CLIENT_ID` and `PUTGD_GDRIVE_OAUTH_CLIENT_SECRET` configure-time
environment variables and private build-tree header) and `oauthSessionJson` (managed exclusively by sign-in and
token refresh; direct injection via `setup.storeCredentials` is refused). `connectAccount` starts
a hardened RFC 8252 loopback HTTP listener on `127.0.0.1:0` (`/callback`), generates a 32-byte
OpenSSL `RAND_bytes` PKCE verifier (`S256`) and `state`, opens Google's OAuth2 consent page for
the non-sensitive `https://www.googleapis.com/auth/drive.file` scope only, keeps the listener alive
on stray probes or invalid `state` (with bounded request count, header size and timeout, rejecting
duplicate parameters and mismatched `Host` headers), rejects any nonempty returned `scope` string
missing `drive.file`, exchanges the code using the exact redirect URI, and fetches `about.user`
(`displayName`, `emailAddress`, `permissionId`) to bind the session to `(accountId, clientId,
apiOrigin)`. All token refreshes—both preemptive expiry refreshes and reactive retries after a
worker receives HTTP 401 (`authExpired`)—are centralized and serialized per credential identity
inside `GDriveProvider`. The provider refuses to refresh if sign-out removed `oauthSessionJson`,
preserves the existing refresh token when Google omits a replacement, and runs a reactive 401 retry
only when the worker returned an error with `authExpired` set, no durable checkpoint fired in that
attempt, and `DriveClient::mutationStarted` remained false (so read-only requests, `createFolder`,
multipart `POST`, and resumable session init/probe 401s can refresh and retry once, while
checkpointed or post-`mutationStarted` steps such as resumable chunk uploads, share mutations,
deletes, and destination-test steps after `synthetic_upload_intent` are never replayed; if reactive
refresh fails after a 401 on a resumable upload probe, the unfinished upload stays `unknown`).
Session-mode updates and rotated keychain refresh tokens persist through
`CredentialStore::updateIfGeneration`, which serializes keychain jobs per credential key on
`CredentialStore`'s thread, checks the cached generation and erasure counter before starting,
before retrying (returning `credential_setup_required` if erased before a retry or
`credential_stale` if the generation changed), and after completion, and returns the exact committed
generation; `error.details.durableWriteCommitted` is `false` when no durable keychain write was
confirmed (including pre-write rejections and skipped retries after a failed write) and `true` when
a durable keychain write already succeeded before cache commit saw staleness or erasure (paired
with `error.details.eraseQueued`, which indicates whether an erase job is pending in the keychain
queue, not that deletion has already succeeded). `GDriveProvider` confirms that exact committed
generation and session are still current in `CredentialStore` before adopting them, and when a
pre-write `credential_stale` occurs because a concurrent client-only save or explicit unlock
advanced the generation while leaving the underlying session identity (`refreshToken`, `accountId`,
`clientId`, `apiOrigin`) unchanged and the updated OAuth client valid, `GDriveProvider` rebases
onto that newer generation and client JSON rather than discarding a rotated refresh token. When
adopting a newer cached session (`latestCached`), `GDriveProvider` reads and validates
`oauthClientJson` from that same generation (preserving the fast path when unchanged). In
`SetupService`, Google Drive client-only `storeCredentials` updates commit through
`CredentialStore::updateIfGeneration` with bounded re-merge retries whenever a cached credential
generation already exists (using ordinary `CredentialStore::save` for an initial save with no
cached entry), and preserve a `durableWriteCommitted: true` error instead of reporting an unchanged
cancellation. If Google rotates the refresh token and keychain persistence fails transiently,
`GDriveProvider` holds the rotated token in a per-credential pending-persistence slot matched by
unchanged session identity (so an explicit `unlock` or client-only save does not discard it) and
keeps blocking Drive mutations until durable persistence succeeds, retrying persistence directly
without re-exchanging the superseded refresh token and discarding the pending slot on owner change,
new sign-in, or completed sign-out (preserving it if a local-only sign-out's client-only save fails
before writing). After any required keychain unlock, non-shared `signOut` coordinates with refresh
per credential identity: it blocks new refreshes and worker launches, waits off `CredentialStore`'s
thread up to `qBound(1000, requestTimeoutMs, 30000)` ms for any in-flight rotation to settle, and
fails with `gdrive_signout_busy` (or `operation_cancelled` on shutdown) without revoking or
discarding credentials if settlement does not complete in time; once settled, it reloads the
cached session (preferring any matching pending rotated token) before revoking. Because Google's `/revoke` revokes the entire
`(accountId, clientId)` grant across all destinations using it, `signOut` skips remote revocation
when another saved Google Drive destination shares that pair, or conservatively when another saved
destination has the same `accountId` and its credentials are not loaded or cannot be parsed (and
when reconnecting the same account). `SetupService` holds the shared keychain-entry slot across
`signOut` and `connectAccount` through completion so two destinations sharing one keychain
reference serialize sign-out and detachment. When another saved destination shares the exact same
local keychain credential reference, `signOut` preserves that shared keychain entry for the peer
destination and detaches the signing-out destination onto its own unshared credential reference
(preserving any custom `oauthClientJson` without a session unless `eraseAll: true`) while clearing
its bound account and folder settings, verifying first that the profile still holds its original
credential reference and `apiUrl` (`config_conflict` otherwise, attempting best-effort cleanup of
the newly written detached entry only when `SettingsService::save` did not write the file; when
`Result::written` is true alongside a read-back error, the detached entry is kept and
`details.destinationWritten: true` is reported); as a safeguard before worker launch,
`GDriveProvider` re-checks the saved profile's current credential binding (matching exact profile ID
first, then replacement destinations for the same `(apiUrl, accountId, folderId)` in saved document
order) right before starting the refresh or operation worker (workers already launched cannot be
stopped by this check), and resolves re-added destinations via `Settings::profileForDestination` for
History deletion, link-sharing (`inspect`/`revoke`), and **Unlock saved credentials** without
rewriting the stored receipt's recorded destination or credential reference and without falling back
to removed keychain entries (while rejecting removed profiles with no matching replacement). Ordinary sign-out retains
any custom `oauthClientJson`; destination removal passes `eraseAll: true` to clear it as well
(unless shared). Non-empty Google Drive-only `setup.signOut` options (`localOnly`, `eraseAll`) are
rejected with `invalid_request` before starting a job on any other provider. The worker scrubs client secrets and tokens with `OPENSSL_cleanse` before exiting.
`diagnosticSettings` reports only non-secret flags (`accountSet`, `folderSet`, `isRootFolder`,
`shareByDefault`, `customApiUrl`, `builtInOAuthClient`) and timeouts—never `accountName`,
`folderId`, `folderName`, client JSON, or tokens.

**Transfers, folders, sharing and deletion.** Authenticated API requests accept only
`https://www.googleapis.com` (or a literal loopback HTTP fixture for offline tests), with
`ManualRedirectPolicy` on credential-bearing requests. Selecting `"root"` (**My Drive (root)**)
skips `GET /drive/v3/files/root` (which returns HTTP 404 under `drive.file`) and uploads with
`parents: ["root"]`; subfolders are checked with `files.get` and rejected if trashed or missing.
Shared Drives are excluded. Before private uploads (`UploadRequest::privateUpload`, or
`shareByDefault: false` when unset) into a non-root folder, the worker lists that folder's
permissions and refuses the upload with `gdrive_folder_shared` if any `anyone` or `domain`
permission applies, or propagates the permission-listing error (such as `gdrive_share_failed` or a
transport/auth error) if permissions cannot be verified. `checkName` paginates
`files.list` via `nextPageToken` and returns a stable proposed `objectReference` (`name`,
`folderId`, `accountId`) on `absent` matching `serializationKey`. Uploads up to 5 MiB use
`uploadType=multipart` (treating HTTP 5xx after bytes are transmitted as `unknown` so retries
reconcile); uploads over 5 MiB use `uploadType=resumable` in 256 KiB-aligned chunks with durable
`uploadId` checkpointing, `308 Resume Incomplete` offset validation, `Content-Range: bytes */<total>`
recovery probing (preserving the saved session URI on transient or auth probe errors and replacing it
only on HTTP 404/410), and `DELETE` abort on cancellation. Files carry
`appProperties.putgd_publication_id` and `appProperties.putgd_sha256`; `reconcile` exhausts
`nextPageToken` (treating truncated listings or multiple matches as `unknown`), and `buildReceipt`
validates returned `id`, `name`, `size`, `version`, `trashed`, `appProperties`, and `md5Checksum`,
recording `headRevisionId` (fallback `md5Checksum` or `version`) as `concurrencyToken`.
`liveFileMatchesReceipt` verifies `id`, `!trashed`, `appProperties.putgd_publication_id`, exact
`size`, `md5Checksum`, and `headRevisionId` (ignoring `version` increments caused by Drive
permission mutations). Public sharing runs through the two-step sharing pipeline
(`POST /drive/v3/files/<id>/permissions` with `role: "reader"`, `type: "anyone"`, recording
`permissionId` and `webViewLink`; `inspect` and `revoke` act on the recorded permission ID, with
one recovery exception where `inspect` after an interrupted `create_intent` may adopt a single
existing `anyone`/`reader` permission when no other public permission exists; neither reports
`private` while any `anyone` permission remains active or while permission listing is incomplete,
and `revoke` retains the recorded `permissionId` until post-delete permission listing confirms its
absence).
`remove` checkpoints `delete_intent` (`schemaVersion: 1`) durably, verifies
`liveFileMatchesReceipt` (refusing with `changed` if modified externally), and sends
`DELETE /drive/v3/files/<id>`, which permanently deletes the file bypassing trash. Google Drive has
no atomic conditional delete, so a file modified in the race window between `GET` and `DELETE` can
still be deleted (disclosed in `deletionEffect`, following SFTP's precedent). Under `drive.file`,
HTTP 404 cannot distinguish deletion from lost access to an existing file, so `stat` and `remove`
preserve `unknown` on 404 rather than claiming absence or removal. `testDestination` verifies
folder access (and private-folder safety when `shareByDefault` is false), synthetic upload,
optional share creation/verification/anonymous link reachability/checkpointed revocation when
`shareByDefault` is on, checkpointed conditional cleanup with terminal `done` checkpoint compatible
with `DestinationTestTrail`, and checkpointed resumable initiate+cancel probing, stripping
upload-session query parameters and tokens before journaling.

## Catbox and Litterbox

`catbox` and `litterbox` are two provider IDs over one `CatboxProvider` class and one helper,
`putgd-catbox-worker`, started fresh for each request ([catbox.md](../user/catbox.md)). They are
public third-party hosts the user doesn't control, offered under **Public file hosts** after the
user's own storage. The resident and Settings link only the Qt Core rules (`putgd_catbox_rules`);
the worker is the only Catbox target with `Qt6::Network`. A provider runs at most 3 requests at a
time per destination.

**Settings.** `apiUrl` must be the service's own address (`https://catbox.moe/user/api.php`, or
`https://litterbox.catbox.moe/resources/internals/api.php`), or a literal loopback HTTP fixture in
tests. Catbox adds `useUserhash`, Litterbox adds `expiry` (`1h`, `12h`, `24h` or `72h`). Both have
`connectTimeoutMs` and `requestTimeoutMs` ([configuration](configuration.md)).

**Capabilities.** The host names each upload (`serverNamesObjects`), so `checkName` sends nothing
and answers absent with a fresh nonce, and `stat` and `reconcile` answer unknown with
`unsupported_capability`. `privateUploads` and `sharing` are false. `maximumObjectBytes` is 200 MB
for Catbox and 1 GB for Litterbox, with `typeMaximumBytes` `gif` at 20 MB on Catbox, and both
refuse `exe`, `scr`, `cpl`, `doc*` and `jar` ([per-file rules](#per-file-rules)). `upload` checks
`fileProblem` before it starts the helper. `encryptUnavailable` and `pageUnavailable` say that the
host serves HTML files as plain text, so neither encrypted links nor albums are offered.

**Uploads.** One `multipart/form-data` POST with `reqtype=fileupload`, the file as
`fileToUpload` (its name reduced to letters, digits, `.`, `-` and `_`; a long name is shortened
in its stem and keeps its whole extension, which is what the host keeps and what was checked),
the userhash for Catbox
when the destination uses it, and `time` for Litterbox. The worker checks the staged file's size
and SHA-256 before sending, never follows a redirect, keeps no cookies, uses HTTP/1.1 and a
request body that can't be rewound, so Qt Network can't send an upload twice behind put.gd's back.
A connection that never came up, or one that ended before the whole body was sent, is a failure:
nothing was stored. A request sent with no complete reply, a redirect, a 408, 502 or 504, or a 5xx
after the whole body is `catbox_outcome_unknown`. Any other 4xx or 5xx is a refusal and fails.
A 2xx reply must be exactly one https link on the service's file host (`files.catbox.moe`,
`litter.catbox.moe`) with one path segment: 1 to 64 ASCII letters or digits, then an optional
extension of 1 to 16 ASCII letters or digits. It has no port, query, fragment or user info, and
must not contain the userhash. Any other 2xx reply is `catbox_response_unusable` and leaves the
upload unknown, with nothing recorded as a link. Reply text quoted in a message is one short
printable line, with the userhash replaced. The receipt records the link, the nonce, the SHA-256 and size, and whether a
userhash was used (Catbox). For Litterbox it also records `expiry`, `linkExpiresAt` and
`linkRenewable: false`. `linkExpiresAt` is measured from when the successful reply arrived:
Litterbox stored the file before it answered, so the file is gone by then at the latest. History
treats it as the link's expiry. It shows the time, and once it has passed it stops offering the
link and offers no refresh, because the host deleted the file.

**Deletion.** `receiptCapabilities` decides from the receipt, not today's settings: only a Catbox
upload made with a userhash can be deleted, so adding a userhash later doesn't make earlier
anonymous uploads deletable. Its `removeUnavailable` says why otherwise, with the expiry time for
Litterbox. A deletion checkpoints `delete_intent`, then sends `reqtype=deletefiles` with the
userhash and the stored file's name taken from the link. No reply, a redirect, or a 5xx after the
whole request is unknown; a 401, 403 or 412 asks the user to check the userhash. A deletion
counts only when the whole 2xx reply, trimmed and ignoring case, is exactly `Files successfully
deleted.` and wasn't longer than put.gd keeps (64 KB). Any other 2xx reply leaves the deletion
unknown (`catbox_outcome_unknown`).

**Test connection.** It uploads nothing, because an anonymous Catbox test file could never be
deleted. The worker sends a GET to the service's site and reports `reachable`, `httpStatus` and
`uploaded: false`, with `userhash` `anonymous`, `format_ok` or `missing` for Catbox, and `expiry`
for Litterbox. A missing userhash fails it with `credential_setup_required`. The resident writes
the test's result and error to a journal file under `destination-tests/` in its data folder.

**Secrets.** Catbox keeps one optional named value, `userhash`, in `CredentialStore`
([credentials](credentials.md)). It reaches the worker only in the request line on standard input,
never in argv or the environment, and the worker overwrites it before it exits. A destination with
`useUserhash` on never uploads anonymously: while the userhash is locked or missing, the name
check and the upload fail with `credential_setup_required`. Litterbox keeps no credentials.

## Shorten links (#2788)

**Shorteners** sits between **Save & share** and **Text & redaction** in the
Settings sidebar. The list shows each name, service and connection status. Add a
shortener below the list, or select one to edit, load its key or remove it.
Test works before Save. A draft test uses the form values and a typed key
without saving either. Closing the form clears a typed key.

In **Destinations**, **Public links → Shorten links** defaults to **None**.
Hide it for Proton Drive, for signed, presigned or authorized links, and for
SFTP or WebDAV destinations without a public link address.
When the list is empty, point to Shorteners. Removing a service clears its
selections together. A service sees the original address and can track visits.

The optional `shorteners` array holds shared definitions (`id`, `label`,
`service`, `baseUrl`). A profile's optional `shortener` names one ID. A
service defines its own authentication and request format. Keychain entries
under `putgd/shorteners/` bind the ID to the service and server. A new server
needs its own key. Settings masks the key. The CLI reads a private file
with `--key-file` and passes the key over the local socket. Startup can load
saved keys. **Load key from keychain** does this on demand. Uploads never prompt.

Use the final routed destination's selection at upload time. After committing
the receipt or public share, before announcing a link to the clipboard, send
one bounded request over HTTPS (HTTP allowed on loopback). Skip private,
signed, encrypted and diagnostics links. Never send a fragment or follow an
API redirect. Keep the receipt, original address and deletion identity intact.
History and operation items add `shortening` with the service ID, label, type,
status and, on success, short URL. Copy uses the short URL only while its
original is current and usable. On refusal or an unavailable key, report
failure. On timeout, disconnect, server error or an unreadable success, the
outcome is unknown. Don't repeat a create. Both cases leave the upload
successful and use the original link. History and the completion notice say so.

Shlink takes JSON `longUrl` at `rest/v3/short-urls` with `X-Api-Key` and
returns `shortUrl`. YOURLS takes a form POST to `yourls-api.php` with
`signature`, `action=shorturl`, `format=json` and `url`. Its `shorturl` also
works for an existing mapping (409). Kutt takes JSON `target` at
`api/v2/links` with `X-API-KEY` and returns `link`. Test uses a read-only
authenticated request and discards the response content.

is.gd and v.gd need no account. GET `create.php` with `format=json` and
the encoded `url`, then read `shorturl`. Test checks reachability only.
Limit concurrent requests to five and treat error 3 as a rate limit.
Bitly (`v4/shorten`, `long_url` → `link`) and TinyURL (`create`, `url` →
`data.tiny_url`) take a bearer token. Short.io (`links`, `originalURL` → `secureShortURL`) takes a raw
Authorization key and requires a domain. TinyURL and Bitly allow an optional
domain and Bitly allows a group GUID. For Kutt, Settings fills in
`https://kutt.to` and lets you change it. JSON always requires `baseUrl`.
Reject the former domain and its subdomains before any request because
[Kutt no longer owns that address](https://github.com/thedevs-network/kutt#readme).
A quota refusal keeps the original link and tells the user the service limit was reached.

Session clients, the CLI and MCP change definitions and selections through
revision-checked settings. [Setup jobs](../automation/cli.md#link-shorteners)
store or load keys and test saved services or unsaved drafts. Setup,
operation and History replies never include a key.

### Shorten a clipboard link (#2792)

**Clipboard links** in Settings → Shorteners selects a saved service or **None**
(the default). Removing the service also clears this choice. It has no effect
on upload destinations. Explain here that the service receives the full URL,
including any private or signed parts. With no service selected, point back
to this setting.

**Shorten clipboard link** starts unbound in Hotkeys → Copy to clipboard.
The **Files & albums** tray submenu, session, CLI and MCP invoke the same
action. Agents can select the service, bind the shortcut and read the
result. Reuse Upload clipboard's native Wayland and X11 access. Read only on
request. Trim the text and accept a single complete HTTP or HTTPS URL with
a host and no embedded whitespace. Reject prose, lists and links already
shortened by that service. Check known short domains and saved results
without visiting the address.

Send one bounded request. On success, copy the short address and show the
usual feedback unless the clipboard changed while waiting. Never overwrite
newer text. Explain invalid input, refusal or an uncertain outcome without
quoting the input, changing the clipboard or retrying automatically.

Keep each confirmed result in local History, even if the clipboard changed.
The searchable **Shortened link** kind shows the time, service, short link
and original. **Copy link** copies the short link. There is no upload,
file or destination. Exclude the original from logs and diagnostics even
when names are included.

**Remove from History** always removes only the local item. Offer **Delete
from the shortener** when the API supports deletion and the response identifies
a newly created mapping. Bind its deletion identity to the original service,
server and keychain reference. Refuse a changed binding or a duplicate
mapping. Shlink uses the code and domain, Kutt and Short.io use link IDs,
TinyURL requires [a paid plan](https://tinyurl.com/blog/how-delete-tinyurl-link/)
and [Delete TinyURL permission](https://tinyurl.com/blog/what-permission-tinyurl-api-tokens/).
Bitly restricts which links can be deleted. Archiving leaves the link active. Explain unavailable deletion for
YOURLS, is.gd and v.gd, and report any refusal or uncertain result.
