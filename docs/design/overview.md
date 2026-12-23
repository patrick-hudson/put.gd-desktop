# put.gd today

put.gd is a Linux desktop capture and sharing app. It captures a region, window
or desktop, uploads clipboard images, text and local files, and accepts files or
folders from a file manager. It can capture a scrolling region as one tall image,
copy the text and QR codes out of a region of the screen,
edit a still image or record the screen,
review the result privately, then upload only after an explicit action. Output
can stay local, go to S3-compatible storage, Backblaze B2, Cloudflare R2, Google Cloud
Storage, Nextcloud, Proton Drive, SFTP, WebDAV or a custom HTTP uploader, and
appear in searchable local history with the resulting link copied to the
clipboard. Hotkeys and the tray keep these actions available while
the main window is closed. See the [user guide](../user/user-guide.md) for everyday use.

Windows and Flatpak are out of scope. Packages are DEB, RPM, pacman, AppImage and the [Nix flake](../release/release.md#nix-flake-and-cachix). Retired experiments and implementation checkpoints live
in [history](../history/README.md).

## Processes and ownership

One resident owns accepted work. UI windows and agent clients call that engine;
closing a window does not cancel an accepted upload. The implementation is
C++20 and Qt 6 Widgets (Qt API floor 6.4.2), CMake presets and Ninja. Native
packages use dynamically linked distribution Qt. See
[architecture](architecture.md), [build](../release/build.md) and [memory strategy](memory-strategy.md).

| Executable | Role | Links in and out | Where it runs |
| --- | --- | --- | --- |
| `putgd` | Resident: tray, hotkeys, source adapters, settings, operations, history, setup, recording coordination and updates | Native desktop APIs; private JSON socket for clients; private helper pipes | User's graphical login session; Qt Core on Cinnamon/X11, GNOME Wayland, KDE Wayland and Budgie Wayland |
| `putgd-ui` | Main window and About; separate `--edit-image` editor and `--image-job` codec modes | Window helper uses the session socket plus supervised control pipes; editor/image jobs use private pipes and staging files | On demand; image jobs use Qt offscreen |
| `putgd-cli` | JSON client; update-check, AppImage-install and on-demand PaddleOCR model download (`--download-ocr-model`) modes; the [encrypted-link](encrypted-links.md) encryption and [page](share-as-one-page.md) helper (`--encrypt-job`), `open`, `upload` and `page` | Session socket for app methods, `upload` included; HTTPS for update and model-download modes; HTTP or HTTPS for `open` and the Test check's page fetch (`--encrypt-probe`); private pipes for the encryption helper | Same user/session, or a resident-launched temporary update/download child |
| `putgd-capture` | Frozen-target X11 selection and acquisition | Resident control pipes and private PNG output; X11/Cinnamon capture APIs | Temporary graphical helper on the Cinnamon Core route |
| `putgd-region` | Wayland region selector (layer-shell), shared by Plasma and Budgie | Private control pipes; geometry out, optional frozen background in | Temporary native helper on the Plasma and Budgie Wayland routes |
| `putgd-clipboard-keeper` | Holds the last clipboard result after the resident quits, on Budgie and Hyprland | The content on an anonymous memory file on standard input; Wayland data control | Detached and short-lived: exits once anything else owns the clipboard |
| `putgd-record` | Recording, overlays, private review, previews and export; also the scrolling-capture session (frame tap, wheel injector, stitcher) | Resident control pipes; X11 or Wayland/PipeWire acquisition; wheel injection per desktop; private media files | Temporary recording or scroll session; also bounded poster jobs |
| `putgd-ocr` | Text and QR code recognition: reads one image from sealed memory under Landlock and seccomp and returns text, words and codes in memory. The only binary that links Tesseract, Leptonica and ZXing-cpp, and lazily `dlopen`s CPU-only ONNX Runtime for the default PaddleOCR engine (`PP-OCRv6 Tiny`, #2364) | Two private memfds and the control pipes, with no display, socket, configuration or file write | New process per recognition, from the resident or from the editor ([text recognition](text-recognition.md)) |
| `putgd-s3-worker` | Official AWS C++ SDK requests and private S3 module | Private framed pipes, durable-checkpoint acknowledgements and credential requests; S3 HTTPS | New Linux process per driver call |
| `putgd-b2-worker` | Native B2 HTTP and transfer work | Private newline JSON input, progress, checkpoints and result; B2 HTTPS | One-shot per request, or kept for the length of an upload operation (#2397) |
| `putgd-http-worker` | The one request of a custom HTTP uploader: upload, deletion or Test connection | Private newline JSON input carrying the stored values, progress, a deletion checkpoint and result; HTTPS, or HTTP where the destination allows it | New process per request |
| `putgd-webdav-worker` | Nextcloud or WebDAV requests: sign-in (Login Flow v2) and sign-out, upload, share link, stat, deletion or Test connection (#1872) | Private newline JSON input carrying the login and app password or password, progress, checkpoints, a sign-in page event and result; HTTPS, or HTTP where the destination allows it | One-shot per request, or kept for the length of an upload operation (#2397) |
| `putgd-sftp-worker` | SFTP v3 over the user's own `ssh`: name checks, uploads, identity checks, deletion, host-key trust, folder creation and Test | Private newline JSON request lines with ids, progress, checkpoints and results; runs `ssh` | One per destination session, reused within 50 s, exits after 60 s idle |
| `putgd-sftp-askpass` | ssh's `SSH_ASKPASS` program for one SFTP connection | A single-use Unix socket of the worker; C library only | Started by `ssh`, one answer then exit |
| `putgd-gcs-worker` | Native Google Cloud Storage JSON API transfers, OAuth2 Service Account JWT exchange and local V4 URL signing (#2339) | Private newline JSON input carrying Service Account JSON, progress, checkpoints and result; GCS HTTPS (`Qt6::Network` and `OpenSSL::Crypto` isolated here) | One-shot per request, or kept for the length of an upload operation (#2397) |
| `putgd-dropbox-worker` | Dropbox API v2 transfers, public-client OAuth2 PKCE App folder sign-in, token refresh/revocation, two-step public sharing and atomic `parent_rev` deletion (#2359) | Private newline JSON input carrying optional App key and OAuth session JSON, progress, checkpoints, sign-in URL event and result; Dropbox HTTPS (`Qt6::Network` and `OpenSSL::Crypto` isolated here) | One-shot per request, or kept for the length of an upload operation (#2397) |
| `putgd-uguu-worker` | Uploads to a self-hosted Uguu server's `upload.php` and its non-uploading Test connection | Private newline JSON input (no credentials), progress and result; the server's HTTP(S) (`Qt6::Network` isolated here) | New process per request |
| `putgd-gdrive-worker` | Google Drive API v3 transfers, RFC 8252 loopback OAuth2 PKCE sign-in, token refresh/revocation and two-step public sharing (#2346) | Private newline JSON input carrying OAuth client/session JSON, progress, checkpoints, sign-in URL event and result; Google HTTPS (`Qt6::Network` and `OpenSSL::Crypto` isolated here) | One-shot per request, or kept for the length of an upload operation (#2397) |
| `putgd-catbox-worker` | One Catbox or Litterbox request: upload, deletion with the Catbox userhash, or Test connection, which uploads nothing | Private newline JSON input carrying the optional userhash, progress, a deletion checkpoint and result; HTTPS to the host (`Qt6::Network` isolated here) | New process per request |
| `putgd-proton-runtime` | Packaged official-SDK integration for Proton account, file and sharing work | Private helper protocol, secret service and Proton APIs | On demand from the Proton provider, kept 90 s after an upload; separately provisioned package input |
| `putgd-ui-catalog` | Synthetic UI catalog renderer | Test fixtures to rendered catalog images | Test build/CI, outside the resident |
| `putgd-desktop-fixture` | Independent synthetic capture/paste witness | Lab commands, synthetic windows and artifacts | Opt-in development lab package |

Executable definitions: [cmake/Executables.cmake](../../cmake/Executables.cmake),
[recording helper](../../cmake/Recording.cmake), [B2 rules](../../cmake/B2.cmake),
[GCS rules](../../cmake/Gcs.cmake), Dropbox rules (`cmake/Dropbox.cmake`), Google Drive rules (`cmake/GDrive.cmake`), Catbox and Litterbox rules (`cmake/Catbox.cmake`), custom uploader rules (`cmake/Http.cmake`),
[Proton packaging](../../cmake/Proton.cmake) and
[Linux packaging](../../packaging/linux/CMakeLists.txt). Recording is built when
`PUTGD_RECORDING` and its GStreamer/FFmpeg dependencies are available; shipping
packages include it. `PUTGD_LAB_FIXTURE` enables the lab fixture. Catalog rendering
belongs to test builds. Helpers verify matching builds rather than mixing installed versions. Other or ambiguous desktop routes retain a graphical resident
fallback; the environment guards are in [NativeSession.h](../../src/platform/NativeSession.h).

## Capture and upload pipeline

Acquire → immutable artifact → archive/upload → history → link copy is the shared
path for finalized content. Its owners are:

| Step | Owner and contract |
| --- | --- |
| Accept and acquire | `OperationService` snapshots settings, destination and credential references and journals acceptance; the native `SourceAdapter` freezes target/clipboard identity. Pixel acquisition follows durable authorization. The caller retains the returned operation ID. |
| Commit immutable bytes | `ArtifactStore` writes private, hash-verified spools and a recoverable batch manifest. Every batch item is retained before publication begins. |
| Save locally and publish | `LocalArchive` makes atomic user-owned copies; naming and upload scheduling stay in `OperationService`. `StorageProvider` performs publication and returns an opaque receipt. Local-save and upload outcomes are independent. |
| Commit history | `HistoryStore` commits the operation and item ledger transactionally in SQLite. `HistoryService` queries, copies, manages links and prepares exact remote deletion effects. |
| Copy the result | `OperationService` serializes clipboard commits through the native adapter. Confirmed links copy after durable checkpoints, respecting user clipboard revisions: with `each_link` each link is copied as it becomes ready, and with `list` an operation's links, with those of overlapping uploads, are copied as one list in file order. |

Clipboard input prefers local file URLs, then image MIME, then text; a text URL
is uploaded as text, never fetched. File-manager selections use the same engine,
with folder ZIP or individual-file handling described in [file-manager upload](file-manager-upload.md). Upload concurrency and retained
artifact limits come from the accepted configuration.

[Text recognition](text-recognition.md) is outside this pipeline. The Copy text action, the editor's Copy text tool and History's Copy text read an image in `putgd-ocr`, write one plain-text clipboard copy and store, upload and journal nothing they read.

[Encrypted links](encrypted-links.md) are inside this pipeline. Between the immutable artifact and naming, a file to be encrypted is encrypted by a short-lived `putgd-cli --encrypt-job` child into a self-decrypting page. A file over 64 MB and up to 2 GB also gets a data file beside the page, where the destination's links can serve the two. A file put.gd can't encrypt here fails before anything is sent: over 2 GB (`encrypt_too_large`), or over 64 MB where this destination's links can't serve a page and a data file (`encrypt_split_unavailable`). A data file whose random name is taken fails with `encrypt_name_taken`, either when its name check finds it before anything is sent, or when the destination refuses its upload as a name collision, which can happen after the data file was sent. Either way the file is never uploaded unencrypted. The page uploads under a random name, except where the server names what it stores (custom uploaders), and the copied link carries the key after `#`.

[Albums](share-as-one-page.md) (the API's "page") use the same helper and viewer. An album is one operation with one item: the helper builds a bundle of the chosen History items and images from this computer (held as the draft's own copies) with their captions into one viewer page, plain or encrypted, of at most 64 MB of content, and the pipeline uploads it as one file. A page never links to its items' earlier uploads, and an item that changed or has no copy left fails the page before anything is sent.

The [image editor](image-editor.md) keeps its source private and submits only a sanitized PNG. [Recording](recording.md) keeps its working clip private through
Stop, trim, masks, preview and Save a copy; only Upload admits an export to the
pipeline. Restart never resumes or publishes an unsubmitted edit or recording.
Retry uses retained bytes and saved destination identity, reconciles unknown
publication first and skips completed uploads. Copy failure never causes reupload.
See [architecture](architecture.md) for journal, clipboard and deletion semantics.

## Desktop adapters

Capture, hotkey and clipboard capabilities are reported separately. Session
routing and native connection/protocol checks determine available actions.

| Desktop | Integration and requirements | Details |
| --- | --- | --- |
| Cinnamon/X11 | Native XCB clipboard/hotkeys and frozen window/output identities; RandR and XFixes. The temporary capture helper uses Cinnamon's compositor capture service and native region overlays. Window capture includes visible occlusion. | [Cinnamon/X11](../desktops/cinnamon.md) |
| GNOME Wayland | Matching enabled `putgd@put.gd` Shell extension, session D-Bus and the supported Shell/GJS runtime. The extension owns native selection, pixels, hotkeys and clipboard transfer; the resident authenticates the bridge. A StatusNotifier host such as AppIndicators displays the tray. Extension upgrades require a fresh login to load the installed version. | [GNOME](../desktops/gnome.md) |
| KDE Wayland | KWin ScreenShot2 and an executable-matching restricted-interface desktop entry; KGlobalAccel; ext-data-control or its supported wlr predecessor; native output metadata. Region selection needs the per-window LayerShellQt API. The Qt 6.4 compatibility build reports that selector unavailable. | [Plasma](../desktops/kde.md) |

GNOME and KDE residents keep independent native integrations without initializing
Qt's graphical platform. KDE retains screenshot authorization in the resident;
its selector returns a rectangle. GNOME delegates compositor-owned work to Shell.
Other X11 sessions use the graphical X11 route. Required test coverage includes
Mint, Ubuntu, Kubuntu, Fedora, Debian and NixOS, with real Cinnamon, GNOME, KDE,
Hyprland and X11/Wayland combinations specified by the [acceptance matrix](../testing/acceptance-matrix.md).

## Storage providers

| Provider | Current behavior | Details |
| --- | --- | --- |
| S3 (`s3`) | Official AWS C++ SDK; AWS and compatible services; conditional writes where the service enforces them, and a HEAD check before an unconditional request where it refuses them (a 501 `NotImplemented` whose message contains "header you provided"), with the documented race window. Destination settings select bucket, endpoint, naming and URL behavior. Exact receipts and guarded version-aware removal preserve object identity. | [S3](../user/s3.md) |
| Backblaze B2 (`backblaze-b2`) | Native b2api v3, public or expiring authorized links, version-ID receipts and removal. Collision handling includes a documented concurrent-name exposure window; explicit overwrite is refused. | [B2](../user/b2.md) |
| Google Cloud Storage (`gcs`) | Native GCS JSON API in `putgd-gcs-worker`, OAuth2 RS256 Service Account JWT auth, multipart and resumable uploads, generation/metageneration-guarded writes and deletion, default `storage.googleapis.com` public links, custom-domain links, or 1–7 day V4 Signed URLs (`GOOG4-RSA-SHA256`) with `refreshLink`. | [GCS](../user/gcs.md) |
| Dropbox (`dropbox`) | Dropbox API v2 in `putgd-dropbox-worker`, public-client loopback OAuth2 PKCE sign-in (App folder `/Apps/put.gd` in official builds, no app secret), root or subfolder selection, create-only single-shot (`<= 150 MiB`) and resumable upload sessions, ID-addressed two-step optional public share links, and ID-addressed atomic `parent_rev` History deletion. | [Dropbox](../user/dropbox.md) |
| Google Drive (`google-drive`) | Google Drive API v3 in `putgd-gdrive-worker`, RFC 8252 loopback OAuth2 PKCE sign-in (`drive.file` scope), My Drive root or put.gd-accessible folder selection, multipart and resumable uploads, two-step optional `anyone`/`reader` share links, and content-verified conditional History deletion. | [Google Drive](../user/google-drive.md) |
| Uguu (`uguu`) | A self-hosted nokonoko/Uguu server in `putgd-uguu-worker`: multipart `files[]` to `<server>/upload.php`, a link accepted only as one stored file on the server's own domain, the server's refusals quoted, an unknown outcome when a reply is lost and a resend only on explicit Retry. No credentials, no deletion, no encrypted links or albums; Test connection uploads nothing. | [Uguu](../user/uguu.md) |
| Catbox (`catbox`), Litterbox (`litterbox`) | Public third-party hosts in `putgd-catbox-worker`, listed under **Public file hosts**. The host names each upload and answers with its link, which is recorded only when it is one address on the host's file domain. Anonymous or userhash Catbox uploads (only a userhash upload can be deleted), Litterbox expiry of 1 to 72 hours, the hosts' size and type limits checked before anything is sent, no private uploads, encrypted links or albums, and a Test connection that uploads nothing. | [Catbox and Litterbox](../user/catbox.md) |
| Custom uploader (`custom-http`) | One HTTP request described in Destinations or imported from a ShareX `.sxcu` file, with placeholders that read the reply. Row values are secrets kept in the credential store. The server names each upload: no name check, an unknown outcome when a reply is lost, a resend only on explicit Retry, and deletion through the returned deletion URL, verified against the link. | [Custom uploader](../user/custom-uploader.md) |
| SFTP (`sftp`) | The user's own OpenSSH client (`ssh -s sftp`) carries put.gd's own SFTP v3 client in `putgd-sftp-worker`; `~/.ssh/config`, the agent and `known_hosts` apply. Exclusive create, an identity-checked deletion, optional Link address, host keys trusted by exact fingerprint into put.gd's own `known_hosts`. | [SFTP](../user/sftp.md) |
| Proton Drive (`proton-drive`) | Privately packaged official-SDK helper; browser account connection, selected My files folder, private uploads or explicit share links, optional link expiry/password. Third-party integration maintained by put.gd. | [Proton Drive](../user/proton-drive.md) |

`StorageProvider` and `ProviderRegistry` keep core, UI, history and desktop code
provider-neutral. Capabilities describe supported safeguards and effects;
receipts retain original destinations, credential references and opaque object
identities separately from URLs. Unknown outcomes remain unknown until explicit
reconciliation. Deletion uses a prepared acknowledgement of exact IDs/effects.
See the [provider contract](storage-providers.md).

## User interface

The main window has History, Destinations and Settings pages with shared capture,
clipboard, editor and recording actions. Activity is a compatibility name for
History. History has list/gallery views, filters, paging, previews and item
management. Destinations provides provider-specific setup; ordinary settings
save through a revision-checked path, while credentials require explicit storage.
The resident tray exposes actions, upload progress, notifications and window access.

The editor and recording review have on-demand windows and explicit Upload actions.
[Portal file dialogs](file-dialogs.md) select files and local exports. App-owned surfaces share `putgd::Ui`, `Theme` tokens, IBM Plex fonts and
IconArt glyphs. System, dark and light appearance use one persisted preference;
open windows follow changes. The tray follows the panel tone. See
[visual language](visual-language.md), [appearance](appearance.md) and the
[UI catalog](ui-catalog.md), whose complete synthetic dark render is published by CI for inspection.

## Agent interfaces

`LocalServer` exposes schema-1 newline JSON on the owner-only Unix socket at
`$XDG_RUNTIME_DIR/putgd/session.sock`, with no TCP listener. `putgd-cli` forwards
methods to that resident. The optional Python 3.12+ `putgd-mcp` helper uses the
official MCP SDK over stdio and calls the production CLI as an argument vector.
None owns a second capture or storage engine. Inspect capabilities and current
configuration, keep operation IDs, and inspect uncertain effects before retrying.
The interfaces cover editor, recording, history, configuration, diagnostics and UI controls. See [CLI](../automation/cli.md), [MCP](../automation/mcp.md), [agent workflow](../automation/agents.md) and [UI protocol](ui-process-protocol.md).

## Configuration and private storage

| Data | Default Linux location |
| --- | --- |
| Configuration | `$XDG_CONFIG_HOME/putgd/config.json`, normally `~/.config/putgd/config.json` |
| Journal, artifacts, previews and private staging | `$XDG_DATA_HOME/putgd/`, normally `~/.local/share/putgd/`; history is `history.sqlite` |
| Logs and update state | `$XDG_STATE_HOME/putgd/`, normally `~/.local/state/putgd/` |
| Session commands | `$XDG_RUNTIME_DIR/putgd/session.sock` |
| Credentials | OS secret store or resident-memory session cache; Proton uses its helper's secret-service namespace |

Configuration and receipts hold credential references. Secret inputs stay out of
configuration, journals, payloads, logs, diagnostics and safe UI checkpoints.
Actual roots and legacy-layout migration outcomes are reported by the resident.
See [configuration](configuration.md), [credentials](credentials.md),
[diagnostics](diagnostics.md) and [UI state](ui-process-state.md).

## Packaging, channels and updates

DEB/RPM packages install executables, private libraries/runtime helpers, desktop
entries, GNOME extension and file-manager integration from `packaging/linux/`.
The portable AppImage has AppRun and an audited runtime/media layout under
`packaging/appimage/`; file-manager entries are per-user. Package audits track
identities, dependencies, licenses, source and SBOMs. See [release](../release/release.md),
[repositories](../release/package-repositories.md), [build](../release/build.md) and [CI](../release/ci.md).

`nightly` is the integration trunk and default branch. Nightly packages publish
as GitHub prereleases, through [app.put.gd/dl](https://app.put.gd/dl) permalinks and
signed apt/dnf repositories at [pkg.put.gd](https://pkg.put.gd/). Stable promotion
uses `tools/releases/promote.py --open` from `nightly` to `main`; its tagged draft
is published manually after exact-asset acceptance. There is no candidate channel.
CalVer `YY.MDD.N` comes from the tagged commit's UTC date and full-history count;
versions are never bumped by hand. See [versioning](../release/versioning.md) and the
[release runbook](../release/release-runbook.md).

`UpdateService` schedules daily checks through a temporary CLI child. Repository
installs use the system updater and repository channel. An AppImage can explicitly
verify, install and restart an update, with active work guarded. See [updates](updates.md).

## Lab and acceptance

Six physical builders host builds and visible native sessions: f44 (Fedora
GNOME), d69 (Debian 13 Plasma), k72 (Kubuntu 26.04 Plasma), m74 (Mint 22.3 Cinnamon),
aurora-amd (Aurora Fedora 45 Plasma) and nixos66 (NixOS 26.11 Hyprland and Plasma 6).
Use desktop locks with heartbeat and
verified cleanup before release; [remote builders](../lab/remote-builders.md) defines
pins, capacity, session ownership and Aurora's Toolbx build environment.

QEMU runs use fresh disposable overlays of immutable goldens. Most live on builders
and in private S3. For NixOS, nixos66 builds the guest disk in its local Nix store.
VNC remains visible on the workstation wall, with saved visuals,
exact source/build/session identities and independent functional artifacts.
[Boat candidate builds](../lab/boat-candidates.md) and [snapshots](../lab/boat-snapshots.md) provide
disposable cloud build/sandbox capacity. The [surface driver](../../tools/lab/surface_driver)
works native controls and independent witnesses; its frozen Tier 1 outcome suite
and [prerequisites](../testing/surface-driver-prerequisites.md) govern reproducible runs.

The automatic [nightly desktop controller](../../tools/lab/nightly_desktops.py) runs
from d69's [timer](../../tools/lab/putgd-nightly-desktops.timer) and posts a red/green
table to pinned [issue #1003](https://github.com/putgd/put.gd-desktop/issues/1003).
One cell per row enforces the [idle memory gate](../testing/acceptance-matrix.md).
Each build needs desktop functional and memory evidence. Offscreen tests, fixtures
and earlier results establish their stated scope; hardware gates use the required physical host. See [acceptance matrix](../testing/acceptance-matrix.md),
[VM lab](../lab/vm-lab.md), [verification](../testing/verification.md) and [evidence retention](../testing/evidence-retention.md).

## Where to read next

| Document | Read it for |
| --- | --- |
| [README](../../README.md) | Product introduction, downloads and quick start. |
| [AGENTS](../../AGENTS.md) | Repository rules and authorized development workflow. |
| [CLAUDE](../../CLAUDE.md) | Imports AGENTS.md for Claude Code. |
| [Third-party notices](../../THIRD_PARTY_NOTICES.md) | Dependency licenses and attribution. |
| [Acceptance matrix](../testing/acceptance-matrix.md) | Required distro, desktop, package and hardware gates. |
| [Agents](../automation/agents.md) | Production interfaces and agent operating procedures. |
| [Appearance](appearance.md) | Theme selection, desktop following and tray contrast. |
| [Architecture](architecture.md) | Process, operation, clipboard and deletion contracts. |
| [Aurora VM](../lab/aurora-vm.md) | Aurora golden profiles and native Plasma testing. |
| [B2](../user/b2.md) | Native B2 setup, uploads, links and version deletion. |
| [Boat candidates](../lab/boat-candidates.md) | Exact-source candidate builds on disposable workers. |
| [Boat snapshots](../lab/boat-snapshots.md) | Reusable sandbox recipes and package targets. |
| [Build](../release/build.md) | Dependencies, official SDK, presets and packaging. |
| [CI](../release/ci.md) | Job selection, required checks and artifact coverage. |
| [CLI](../automation/cli.md) | Session JSON methods and client behavior. |
| [Configuration](configuration.md) | Schema, roots, migration, routing and retention. |
| [Credentials](credentials.md) | Secret-store references, setup and cache lifecycle. |
| [SFTP](../user/sftp.md) | Own server over SFTP: setup, host keys, uploads without links, deletion. |
| [Custom uploader](../user/custom-uploader.md) | One described HTTP request, `.sxcu` import, placeholders, secrets and deletion. |
| [Cinnamon/X11](../desktops/cinnamon.md) | X11 capture, clipboard and hotkey behavior. |
| [GNOME](../desktops/gnome.md) | Shell extension setup and authenticated bridge. |
| [KDE](../desktops/kde.md) | KWin permissions, data control and region selection. |
| [Diagnostics](diagnostics.md) | Logs, crash records and shareable redacted packages. |
| [Errors](../user/errors.md) | Structured failures and recovery actions. |
| [Evidence retention](../testing/evidence-retention.md) | Preserve, archive and restore verification evidence. |
| [File dialogs](file-dialogs.md) | Portal chooser behavior and automation. |
| [File-manager upload](file-manager-upload.md) | Menu installation, folder handling and destination choice. |
| [Google Cloud Storage](../user/gcs.md) | Native GCS JSON API setup, Service Account keys, public/custom-domain/V4 signed links and guarded deletion. |
| [Dropbox](../user/dropbox.md) | Dropbox OAuth2 PKCE (App folder) sign-in, subfolder setup, optional share links and atomic conditional deletion. |
| [Uguu](../user/uguu.md) | A self-hosted Uguu server: its address, public links put.gd can't delete, a Test connection that uploads nothing, and the server's refusals. |
| [Google Drive](../user/google-drive.md) | Google Drive OAuth2 PKCE (`drive.file`) sign-in, folder setup, optional share links and guarded deletion. |
| [Catbox and Litterbox](../user/catbox.md) | Public file hosts: anonymous or userhash Catbox uploads, Litterbox expiry, size and type limits and deletion. |
| [HTTP receivers](../lab/http-receivers.md) | Zipline, Chibisafe and XBackBone in containers for custom uploader checks. |
| [Image editor](image-editor.md) | Editing tools, sanitized output and explicit submission. |
| [Image worker](image-worker.md) | Private codec jobs, file validation and resource bounds. |
| [Lab storage](../lab/lab-storage.md) | Storage inventory, retention and disposable-run cleanup. |
| [MCP](../automation/mcp.md) | Locked Python helper setup and tool contracts. |
| [Memory strategy](memory-strategy.md) | Resident budget, process lifetimes and measurement. |
| [Neon VM](../lab/neon-vm.md) | Released and development Plasma comparison profiles. |
| [Package repositories](../release/package-repositories.md) | Signed apt/dnf installation and channel changes. |
| [Proton Drive](../user/proton-drive.md) | Account/folder setup, private uploads and sharing. |
| [README sources](../readme/sources.md) | Provenance of product images used in the README. |
| [Recording](recording.md) | Acquisition, private review, audio, edits and export. |
| [Release runbook](../release/release-runbook.md) | Ordered promotion and publication procedure. |
| [Release](../release/release.md) | Channels, package assets and source distribution. |
| [Remote builders](../lab/remote-builders.md) | Host access, native sessions and desktop locks. |
| [Remote goldens](../lab/remote-golden-images.md) | Locate, verify, transfer and restore immutable images. |
| [Remote displays](../lab/remote-vm-displays.md) | Loopback VNC tunnels and display-wall exposure. |
| [S3](../user/s3.md) | SDK transport, compatible services and safe object operations. |
| [Encrypted links](encrypted-links.md) | End-to-end encrypted uploads in a self-decrypting page, the threat table, the format and the per-destination rules. |
| [Albums (Share as one page)](share-as-one-page.md) | Several History items or images from this computer as one captioned album behind one link: the bundle, the draft-owned copies, the unfinished album, the composer and the agent contract. |
| [Scrolling capture](scroll-capture.md) | A region scrolled with injected wheel events and stitched into one tall image: frames, injectors, control loop, proof rules and limits. |
| [Text recognition](text-recognition.md) | Copy text, the editor's text tools, QR codes, the `putgd-ocr` helper, untrusted content and the agent contract. |
| [Storage providers](storage-providers.md) | Provider-neutral capabilities, receipts and checkpoints. |
| [Surface prerequisites](../testing/surface-driver-prerequisites.md) | Probe setup, admission and restoration rules. |
| [Testing](../testing/testing.md) | Test suites and verification entry points. |
| [Hotkey dispatch](../testing/shortcut-dispatch.md) | Rebinding, input and native hotkey checks. |
| [Tray progress](../testing/tray-progress.md) | Native progress, concurrency and notification recipes. |
| [ThreadSanitizer](../testing/thread-sanitizer.md) | Instrumented dependency setup and thread checks. |
| [Troubleshooting](../user/troubleshooting.md) | Diagnose common session and storage problems. |
| [UI catalog](ui-catalog.md) | Render and inspect synthetic UI states. |
| [UI protocol](ui-process-protocol.md) | Session/control transports and helper lifecycle. |
| [UI state](ui-process-state.md) | Safe RAM checkpoints and state classification. |
| [Updates](updates.md) | Check scheduling, channel choice and AppImage installation. |
| [User guide](../user/user-guide.md) | Capture, sharing, history and settings workflows. |
| [Verification](../testing/verification.md) | Evidence inventory and acceptance requirements. |
| [Versioning](../release/versioning.md) | Commit-derived calendar versions and build identities. |
| [Visual language](visual-language.md) | Shared controls, tokens, typography and UI behavior. |
| [VM lab](../lab/vm-lab.md) | Golden protection, disposable runs and cleanup receipts. |
