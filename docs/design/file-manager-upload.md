# Upload with put.gd from a file manager

Right-click one or more files or folders in a file manager and choose
**Upload with put.gd**. They upload right away to the capture destination,
or the only destination when there is no capture one ([Destination](#destination)),
and are shared and copied exactly as a capture is (#1105): with a share link,
the link is copied; a private upload makes no link and leaves the clipboard
alone. The usual finished or failure notification appears unless **Show
desktop notifications** is off. History manages the uploads afterwards.
There is no confirmation step and no extra "uploading" notice.

**Upload encrypted with put.gd** sits alongside it in every menu that has the
entry (most file managers list it right after; Dolphin's KF6 packages list it
further down, among its plugin actions) and uploads the same selection as encrypted links ([Encrypted
uploads](#encrypted-uploads), #2119). Where the destination can't encrypt at
all, file managers that can hide it do ([When the encrypted entry
hides](#when-the-encrypted-entry-hides), #2136).

**Upload files…** in the command band's Upload clipboard ▾ and in the tray (council 2026-12-02,
#2300) is the same upload from put.gd's own window: a multi-select chooser whose files go to
`upload.files` on this route, as one History row per file, with no confirmation. **Upload encrypted
files…** beside it shows exactly where this encrypted entry shows
(`OperationService::encryptedEntryState()`) and is refused or redirected the same way
(`OperationService::uploadFilesView`): no destination the route can take means no chooser opens, and
with none set up the Destinations tab opens, as for this entry; a required check opens the
destination's **Encrypted links** card instead of the chooser. The bar, the
tray and the file managers can never disagree. Folders aren't offered there; the chooser picks files.

The design, its council review and the decisions behind it are in
[GitHub issue #1105](https://github.com/putgd/put.gd-desktop/issues/1105).

## Where the entry appears

| Desktop | File manager | Entry | DEB/RPM/Arch | AppImage |
|---|---|---|---|---|
| GNOME, Unity, Flashback, Budgie | Nautilus 43+ | top level (plugin); AppImage: Scripts submenu | plugin `libputgd-nautilus.so` | Nautilus script |
| GNOME desktop icons (DING) | — | Scripts submenu | per-user script | per-user script |
| KDE Plasma 5.27 and 6 | Dolphin, Konqueror | top level | KIO service menu | per-user service menu (Plasma 6 only: the AppImage doesn't run on 5.27) |
| Cinnamon, Budgie | Nemo | top level | `.nemo_action` | per-user `.nemo_action` |
| XFCE | Thunar | Send To | Send To file | per-user Send To file |
| MATE | Caja | top level (plugin); AppImage: Scripts | plugin `libputgd-caja.so` | Caja script |
| LXQt, LXDE | PCManFM-Qt, PCManFM | top level | FileManager-Actions file | per-user file |
| Pantheon | Files | top level | Contractor `.contract` | per-user `.contract` |
| COSMIC | COSMIC Files epoch-1.0.10+ | top level | per-user `context_actions` entry | per-user `context_actions` entry |
| Hyprland (Omarchy 4.6+) | Folio | top level | Folio plugin `manifest.json` | per-user Folio plugin (`manifest.json` + `./upload`) |
| UKUI | Peony | top level, folders and desktop | plugin `libputgd-peony.so` (DEB) | not supported (use the DEB) |

Not supported: Deepin, COSMIC Files before epoch-1.0.10, the AppImage on UKUI
and on Plasma 5.27, Enlightenment's EFM and Trinity. Supported package formats are DEB, RPM, Arch (pacman) and AppImage.
On Plasma 5.27 the whole AppImage doesn't run, not only its menu entry: started
there, it shows a notification (a dialog with no notification server) saying it
needs Plasma 6 or the DEB, then exits.

The entry reaches desktops the rest of the app doesn't list as supported. The
[README](../../README.md) lists Cinnamon on X11, GNOME 50 and 51 on Wayland, KDE Plasma on
Wayland or X11, and Aurora on the AppImage. On XFCE, MATE, LXQt, LXDE, Budgie,
Pantheon, COSMIC and UKUI, only right-click upload, its banner and the link are
covered. Pantheon's Secure Session is the exception: the upload and banner work,
but the link isn't copied, because Gala offers no data-control
([Copying the link](#copying-the-link)). Pantheon's Classic Session copies it.

**Thunar** shows the entry under Send To for every file and folder; the Send
To file has no `MimeType` key because Thunar matches types exactly. **Pantheon
Files** may also show it on a background right-click, which uploads the
current folder. On a DEB/RPM GNOME desktop with DING, Nautilus shows the
top-level plugin entry plus the same action under Scripts; the script is the
only way into DING's menu.

## Copying the link

X11, GNOME and KDE copy the link through their own adapters. Any other Wayland
desktop has no capture or hotkeys, and copies through the compositor's
data-control protocol (`ext-data-control-v1`, or `wlr-data-control` where ext is
missing), so no put.gd window needs focus. Clipboard text, images and files, and
**Upload clipboard**, use the same route.

| Session | Compositor | Data-control | Result |
|---|---|---|---|
| COSMIC 1.11 (Fedora 44) | cosmic-comp | yes | "Upload complete", link copied |
| Budgie 10.10 (Ubuntu 26.04) | labwc | yes | "Upload complete", link copied |
| Pantheon Secure Session (elementary OS 8.1) | Gala 8.4.1, Mutter 46 | no | "Completed with a problem: Uploaded. Could not copy the link." |

On a compositor without data-control the upload still succeeds and the link is
in History. `copyStatus` is `failed` with code `source_unsupported`, and
`capabilities` reports the adapter as `wayland-data-control` with
`clipboard.available` false. Pantheon's Classic Session runs on X11, where the
link was copied on the `v26.1101.3698-nightly` DEB and AppImage.

## Turning it on

- **DEB and RPM:** installed with the package, always on, with no notice:
  installing the package is the user's own step. Files, Caja and Peony load
  their plugins only when they start, and Files keeps running after its last
  window closes, so the entry may appear only after the file manager restarts
  or the user logs in again.
- **AppImage:** the first time it runs, put.gd writes per-user entries and
  shows "Added "Upload with put.gd" and "Upload encrypted with put.gd" to your
  file manager's right-click menu.", once per installation. **Settings → General → File manager → File manager
  menu** turns them off (removing only the files this AppImage wrote) and on
  again; `preferences.fileManagerMenu` holds the switch.
- **PCManFM and PCManFM-Qt**, with the AppImage: they load their entries at
  the first file menu they show, so one that has already shown a menu may not
  show the new entry until it restarts. On LXDE and LXQt the AppImage's notice
  says to restart it if the entry is missing and, if the desktop's
  notifications can show buttons, offers **Restart PCManFM** (or PCManFM-Qt).
  It closes all of their windows; the desktop comes back. With no notification
  server, as on a plain LXDE, the notice is a balloon and a click on it
  restarts. The DEB and RPM show no notice there either.

Where the entry isn't supported ([the list above](#where-the-entry-appears)),
there is no notice.

Per-user files:

| Format | Path |
|---|---|
| KIO (mode 0755) | `$XDG_DATA_HOME/kio/servicemenus/putgd-upload.desktop`, both entries as two actions |
| Nemo | `$XDG_DATA_HOME/nemo/actions/putgd-upload.nemo_action` and `putgd-upload-encrypted.nemo_action` |
| Thunar | `$XDG_DATA_HOME/Thunar/sendto/putgd-upload.desktop` and `putgd-upload-encrypted.desktop` |
| FileManager-Actions | `$XDG_DATA_HOME/file-manager/actions/putgd-upload.desktop` and `putgd-upload-encrypted.desktop` |
| Contractor | `$XDG_DATA_HOME/contractor/putgd-upload.contract` and `putgd-upload-encrypted.contract` |
| Nautilus | `$XDG_DATA_HOME/nautilus/scripts/Upload with put.gd` and `Upload encrypted with put.gd` |
| DING | `$HOME/.local/share/nautilus/scripts/Upload with put.gd` and `Upload encrypted with put.gd` |
| Caja | `$XDG_CONFIG_HOME/caja/scripts/Upload with put.gd` and `Upload encrypted with put.gd` |
| COSMIC | `$XDG_CONFIG_HOME/cosmic/com.system76.CosmicFiles/v1/context_actions`, one entry each, backup `context_actions.putgd-backup` |
| Folio | `$XDG_DATA_HOME/folio/plugins/putgd/manifest.json` and `upload` |

The DEB, RPM and Arch packages install the same menu files under `/usr/share` (including
`/usr/share/folio/plugins/putgd/manifest.json`), and their Nautilus, Caja and (where provided) Peony plugins return both items.

The AppImage's stable launcher (`putgd-upload`, which passes the icon path to
notifications via `PUTGD_UPLOAD_ICON`), icon copy (`putgd.svg`),
ownership record (`<installation>.owned`), version stamp
(`<installation>.stamp`) and watch problem record (`<installation>.problem`)
live in `<dataRoot>/file-manager/`. The launcher finds the current AppImage the
way login startup does, so it survives updates and renamed images. When the
AppImage is deleted, the integration's own systemd path watch removes the files
it owns and its COSMIC entry, whether or not Launch at login is on. The watch
ends at log-out, and put.gd arms it again when it starts. If the AppImage is
deleted in a session in which put.gd hasn't started, the files stay until
someone uses one of the menu entries.

The same clean-up removes what else put.gd made for that AppImage (#2939): the
`putgd` and `putgd-cli` commands in `~/.local/bin`, only while they are exactly
what put.gd wrote for it; the icon copy `putgd/putgd.svg` in the cache folder;
the version stamp; and the markers `encrypted-entry-hidden` and
`upload-images-only`. The markers stay once a DEB or RPM has run for this user
(`system.stamp` exists), because its menus read them. The resident writes them
again at every start, so a reinstall shows the right entries. All of these stay
when the AppImage's folder is missing too, because it may be on a drive that
isn't mounted.

If the AppImage comes back under the same name while put.gd still runs, put.gd
writes these files again, as it does at every start (#3014). It waits until the
file is executable and hasn't changed for a few seconds.

The watch and login startup run in the user's own service manager.
`systemctl --user` and `systemd-run --user` find that manager through
`XDG_RUNTIME_DIR`, and from systemd 259 they fail if that folder doesn't hold
the manager's socket, even with a working session bus. So both scripts use the
first of `XDG_RUNTIME_DIR` and `/run/user/<uid>` that contains
`systemd/private`, which lets a resident with a private runtime folder still
set up the watch. The `systemd-run --scope` call for an upload client keeps its
own environment, because a scope passes it on to the resident.

If the watch can't be set up, one notification says that the file manager
entries may stay behind if the AppImage is deleted. The `.problem` record
holds that failure, so the notification appears once across restarts until the
failure changes or clears. Every pass still logs the stage (`start`, `timeout`,
`crash` or `exit`), the exit status and the launcher's reason. With no user
service manager at all, there is nothing to set up: that is logged, with no
notification, and a menu entry used after the AppImage is gone removes the
entries itself.

COSMIC keeps every user action in one shared list. put.gd recognises its
entry by its command, parses the list before writing, keeps a backup, parses
the result back and replaces the file atomically; other entries are never
touched. If the list can't be parsed, nothing is written and a notification
says so. A DEB/RPM install writes its DING script and COSMIC entry at every
start when the desktop is present, so enabling DING or installing COSMIC
later still adds them. Removing the package leaves both behind: the script
removes itself the next time it runs, and the COSMIC entry's command fails
harmlessly.

When a DEB/RPM and the AppImage are both installed, the AppImage skips each
per-user file whose system counterpart exists, so there is one entry.

### An AppImage used before the package (#2132)

If the AppImage ran before the DEB or RPM was installed, its per-user menu files
have the same names as the package's, and a per-user file hides the system one.
What that looks like depends on the AppImage's age and the file manager:

- **Dolphin** keeps both actions in one service menu file. An AppImage from before
  encrypted uploads (#2119) wrote that file with only **Upload with put.gd**, so
  **Upload encrypted with put.gd** disappears.
- **Nemo, Thunar, PCManFM and Pantheon Files** use a separate file per entry. An
  AppImage from before #2119 wrote only the plain file. Its **Upload with put.gd**
  replaces the package's, while the package's **Upload encrypted with put.gd**
  still shows, so the two entries run different installs.
- **A newer AppImage** wrote both entries, so both still show everywhere, but they
  run the AppImage's launcher rather than the package's.

At every start, the package's resident moves those copies out of the way. A
running resident also does this when a package is installed, upgraded or
removed (see [While put.gd runs](#while-putgd-runs)). A per-user file moves
only when all of these hold:

- **The package has its own copy.**
  - For a menu file (Dolphin, Nemo, Thunar, PCManFM, Pantheon Files, Folio), the
    highest-priority `XDG_DATA_DIRS` folder that has that file decides. It must
    be root-owned, and so must the file (and for Folio, the `folio/plugins/putgd`
    plugin directory too, with no symlinks on the way). It must not be the user's
    own folder under another name. The file must be a packaged put.gd file that
    offers both entries, either in itself (Dolphin's service menu, Folio's
    `manifest.json`) or together with its plain or encrypted sibling beside it.
    For Folio, the package moves `manifest.json` and `upload` aside together only
    when nothing else is in `$XDG_DATA_HOME/folio/plugins/putgd` and neither was
    edited (rolling back if either move fails), and removes that empty folder so
    it cannot shadow `/usr/share/folio/plugins/putgd`.
  - For a Files or Caja script, the package's plugin must offer that entry. That
    means a regular `libputgd-nautilus.so` or `libputgd-caja.so`, owned by root
    like its folder, in that file manager's extension folder. Every plugin offers
    **Upload with put.gd**, but only plugins built since #2119 offer **Upload
    encrypted with put.gd**. Every running Files or Caja must also have loaded the
    plugin now on disk, since they load plugins only when they start. Until then
    the script stays. Restarting the file manager doesn't apply the menu again;
    the script goes the next time put.gd does.
  - The GNOME desktop icons (DING) scripts are the exception, because the package
    writes its own scripts there (below).
- **It is exactly what an AppImage wrote.** Its bytes match a template put.gd has
  shipped, with only the launcher, icon and script path filled in, each in any
  spelling of the same folder (such as `/home` and `/var/home`). An edited copy
  doesn't match and stays where it is.
- **It is a plain file in the user's folder.** It is not a link, no folder
  between the user's data or config folder and it is a link, it is the user's
  own file, and it is still the one that was read.

The AppImage's own skip uses the same tests: its menu copy is skipped for such a
package copy, and its Files or Caja script for such a plugin.

A moved file goes under put.gd's state folder: `$XDG_STATE_HOME/putgd` when
`XDG_STATE_HOME` is an absolute path, otherwise `~/.local/state/putgd`. It lands
at `file-manager-replaced/<UTC time>/<area>/<path>` and keeps its mode. The
area is one of:

- `data`, for a file in the user's data folder (`$XDG_DATA_HOME`, by default
  `~/.local/share`), including the GNOME desktop icons scripts in the usual
  setup;
- `config`, for a Caja script;
- `home`, for a desktop icons script, which always lives in
  `~/.local/share/nautilus/scripts`, only when `$XDG_DATA_HOME` points elsewhere.

The resident log line "Moved aside an AppImage file manager entry that the
installed package replaces" gives both paths (`path` and `movedTo`). The
AppImage's record drops those lines.

Moving a file back isn't a lasting undo: an exact copy is moved aside again at
the package's next start. Restoring an edited desktop icons script over the
package's script replaces the package's script. To keep both, move the package's
script aside first; the package then moves the edited one aside again at its next
start, as below.

### Desktop icons scripts and removals

- **Desktop icons scripts.** These belong to the package once it writes them. An
  AppImage script that carries put.gd's managed marker (`X-putgd-Managed=true`)
  but isn't exactly what put.gd wrote is moved aside first, under the same backup
  folder, and the AppImage's record stops naming the scripts. A script without
  the marker isn't put.gd's: it is left in place and not replaced.
- **Hashes in the record.** The owned record keeps a SHA-256 for each entry file
  put.gd wrote outside its own folder (`hash <sha256> <path>`).
- **When the AppImage is gone,** its removal never deletes a file the package
  wrote, and leaves anything changed in place:
  - the launcher's shell copy deletes an entry only when its bytes match the
    recorded hash;
  - the in-process cleanup also accepts an exact rendering.
- **When the AppImage stops keeping an entry** (a package arrived, or the menu was
  turned off), a changed copy that still carries the managed marker is moved
  aside rather than deleted. One without the marker is left in place, and it is
  not backed up.
- **Earlier launchers.** A launcher written by an earlier build, before entries
  carried hashes, is upgraded by the package's start when it is exactly one of
  those earlier launchers. It keeps its paths and mode, and the record gains
  hashes for the entries that are still the AppImage's. A launcher that was
  edited, or isn't otherwise an exact earlier one, is left as it is and keeps
  that build's removal, which deletes any marked entry.

- **When put.gd rewrites an entry** it keeps, a copy that still carries the
  managed marker but was changed since put.gd wrote it is moved aside first,
  under the same backup folder. One behind a linked folder can't be moved
  safely, so it is left as it is. Either way, it is never overwritten.

### While put.gd runs

A running resident, from either installation, watches the system folders the
menu depends on. These are each file manager's menu folder, the GNOME desktop
icons and COSMIC Files entries, and the Files, Caja and Dolphin plugin folders.
A folder that doesn't exist yet is watched through the nearest folder above it.
When a package is installed, upgraded or removed, the resident applies the menu
again about two seconds after the changes stop, without a restart:

- **The AppImage** drops the copies the package now provides, and writes them
  again when the package is removed.
- **The package** moves the AppImage's copies aside as it does at start, and
  writes the scripts a newly installed GNOME desktop icons extension needs, and
  the entries for a newly installed COSMIC Files.

Next to a package from before #2119, whose files offer only **Upload with
put.gd**, a current AppImage keeps its own **Upload encrypted with put.gd** menu
files, and its Files and Caja scripts as described above, until the package is
updated. COSMIC Files isn't covered: there the AppImage defers to the package's
entry if it has one.

## What happens

The entry runs `putgd --upload -- <paths or URIs>` (the encrypted entry `putgd --upload --encrypt -- ...`) (DEB/RPM through
`/usr/bin/putgd-launcher`; the AppImage through its stable launcher, then
AppRun's `--upload` fast path). That short-lived client:

1. **Resolves** each argument before any Qt object exists: an absolute path
   stays as given; a URI (sftp, smb, an MTP phone, Recent and Starred) becomes
   its GVfs FUSE or KIOFuse path. DEB/RPM builds use GIO in-process. The
   AppImage decodes `file://` itself and asks the host's `gio info` for the
   rest, in an English UTF-8 locale with a 30 s deadline. Anything without a
   local path is refused with one "These items have no local path"
   notification. If the host's `gio` can't run, the AppImage's refusal says
   instead that the location couldn't be resolved because `gio` is unavailable.
   A refused Recent item shows as its whole `recent:///` URI, since its last
   segment is a hash, not a file name. Network locations through GVfs need
   `gvfs-fuse` (a recommended package of the DEB and RPM). If a file's whole
   mount can't be seen at its local path, the refusal says the share was
   disconnected or `gvfsd-fuse` stopped, instead of that the file no longer
   exists.
2. **Leaves the file manager's cgroup** when it was started from a
   D-Bus-activated file manager's transient `.service`, by re-running under
   `systemd-run --user --scope` (marking the re-exec with `PUTGD_UPLOAD_SCOPED`
   and reporting startup over `PUTGD_UPLOAD_STARTED_FD`), so closing the file
   manager can't stop it.
   The AppImage's launcher does this on the host before the image mounts.
3. **Hands the selection to the resident.** Without one, it starts put.gd once
   (an exclusive start lock in `$XDG_RUNTIME_DIR/putgd/start.lock`) in its own
   scope, from `$HOME`, so it never keeps a USB stick busy or lives in the file
   manager's cgroup. It sets `PUTGD_STARTED_FOR_UPLOAD=1` so a resident started
   this way doesn't open Settings when
   there is no tray. Every `systemd-run` call passes
   `--expand-environment=no`, so a file named `${USER}.txt` stays itself.
4. **Waits until put.gd holds its own copy** (the operation leaves `accepted`
   and `acquiring`), so KIO's temporary copies and slow GVfs reads stay
   available, then exits.

The resident's `upload.files` refuses a request from another installation
(`installation_mismatch`: a menu entry of the DEB never uploads through a
running AppImage, or the other way round). It checks every path before
anything is accepted. Each must be an existing, readable regular file or
folder; empty files, names the naming policy rejects (control characters,
newlines, backslashes under original names), more items than Files in a batch,
a batch over the Largest batch limit and a disk that can't hold the import are
refused, naming every bad file. Nothing is uploaded then.

A file over the Largest file limit or over the destination's own size limit
(a folder in zip mode by its zip's upper bound) is left out instead, and the
rest of the selection uploads (#2428). It still counts toward Files in a batch.
The reply lists it under `skipped` with its `path`, `code`
(`destination_object_too_large` or `input_excessive`), `message`, `bytes` and
`maximumObjectBytes`. The request's first operation carries `request.skipped`,
`request.selected` (how many files the selection held after folders were expanded, a folder
in zip mode counting as one) and `request.leftOut`,
the sentence its notice and its History note use: "big.mov is 3.1 GB and Files
accepts files up to 2 GB, so it wasn't sent." (several: "2 of these 5 files are
too large for Files (up to 2 GB), so they weren't sent."). The notice is titled
"4 of 5 files uploaded", with normal urgency. The whole selection is still
refused when every item is too large, when anything else in it is refused, or
when the destination named for other uploads refuses a file for its size. A
copied file list follows the same rule.

A selection refused before anything was sent is a rule refusal
(`details.ruleRefusal`; [errors](../user/errors.md)): the resident records it in
History as a muted **Selected file** or **Selected files** row whose state is
**Didn't start**, with the reason and no Retry, and names that row in the
refusal's `details.operationId` once it is saved. A selected file that is gone
reads "old-invoice.pdf was moved or deleted. Select it again from where it is
now." A gone file under a GVfs mount that has itself disappeared stays a
failure, so the client's own network-share notice (below) still explains it.
A file that becomes unreadable while it is copied fails the whole operation,
naming the file.

After an upgrade of the DEB or RPM, the old resident keeps running, and what
the entry does depends on how old it is:

- **From before the feature:** the resident doesn't know `upload.files`, and the
  entry says "put.gd was just updated. Quit put.gd (from its tray menu or its
  window's Quit) or log out and in, then try again." Such a build answers an
  unknown method with parameters as `invalid_request`, so on that code the client
  asks again with no parameters. Only a resident lacking the method then says
  `unknown_method`; a current resident's `invalid_request` stays its own refusal.
- **From `3644`, which has the feature:** the old resident accepts the upload,
  then fails it with "Upload failed: s3 support is missing or incompatible;
  restart put.gd after an update. If it remains unavailable, reinstall this build
  of put.gd." Quitting put.gd fixes it.

## Destination

File-manager uploads always upload; they never fall back to a local-only
save, with two exceptions from the sensitive text check: a check that is
cancelled, times out or can't run with **Keep a local copy** on, and the editor
its **Open in editor** opens (#2407). That editor's **Upload to** switcher can
move the upload to another saved destination, and a choice that can no longer
be used when the edit is handed off keeps it on this computer only, with
History saying why; both change the operation's `captureDefaults` route
([image editor](image-editor.md#destination-limits-before-upload)). Otherwise
the destination is resolved once when the request is accepted and stored
with the operation, so a retry or a restarted resident uses the same one:

1. the capture default destination (**Settings → Save & share → Capture output**)
   when it is an upload with a destination;
2. otherwise the only destination, when there is exactly one;
3. otherwise the request is refused with `destination_required` and the
   Destinations tab opens.

Sharing follows the capture default's setting (destination default, share
link or private). Keep a local copy still applies. Links are copied as for a
capture.

## Folders

**Settings → General → File manager → Folders** (`preferences.fileManagerFolders`):

- **Upload as a .zip** (default, `zip`): each folder becomes `<folder>.zip`,
  one item and one link, which opens to the folder. Hidden files and empty
  folders are included; symlinks, sockets, FIFOs and devices are skipped and
  never followed; names are UTF-8. Each entry is stored or compressed
  depending on whether its first MiB compresses, and every source file is
  read once. Archives always use ZIP64, so folders over 4 GiB or with more
  than 65,535 entries work, and memory stays at a few MiB whatever the size.
  Before anything is written, the size limits check the most the folder's
  archive could take (its files' total plus zip overhead), so a folder whose
  zip would fit can still be refused. A folder or file whose name contains a
  backslash or isn't valid UTF-8 is refused by name: a zip can't carry it
  portably. Free disk must hold the archive
  plus a temporary copy of its central directory. If a file grows while it is
  zipped past the size it was checked against, the upload fails, names the
  file and asks you to try again.
- **Upload each file** (`files`): every regular file under the folder uploads
  as its own item, named by its file name (same names get the usual collision
  handling); symlinks are skipped. The file limit (`limits.maxFiles`, 100 by
  default, up to 10,000 in Settings → Advanced) counts the expanded files, and
  a folder over it is refused by name. In zip mode a folder counts as one item.

Mixed selections of files and folders follow these rules per item, in one
upload.

## Encrypted uploads

**Upload encrypted with put.gd** (#2119) sends `upload.files` with
`encrypt: {enabled: true}`, the way `putgd-cli upload --encrypt` does. It goes
to the same destination as **Upload with put.gd** ([Destination](#destination))
and uses that destination's **Encrypted links** passphrase setting. Folders
follow **Folders**: one encrypted `.zip`, or one encrypted link per file. The
[encrypted links design](encrypted-links.md) covers the pages, keys and limits.

Nothing asked to be encrypted is ever uploaded unencrypted:

- A destination that hasn't passed **Test upload and link**, failed it, or
  changed since is refused before anything is accepted (`encrypt_check_required`,
  for every `upload.files` caller). The client's "Upload didn't start" notice
  gives the reason. Because a menu entry's request names its installation, the
  resident also opens that destination's **Encrypted links** card
  (`encryptedLinks:<profile id>`), the same place the tray's
  **Capture region (encrypted)** opens. A request from another installation's
  entry is refused with `installation_mismatch` first, so a DEB's entry never
  opens a running AppImage's Settings.
- A destination that can't encrypt at all (Proton Drive, Nextcloud, SFTP
  without a **Link address**, or one whose provider this build doesn't have:
  `encrypt_unavailable`) and a private route (`encrypt_needs_link`) are also
  refused before anything is accepted (#2136), with the destination in
  `details.profileId`. From a menu entry, `encrypt_unavailable` gives the
  destination's reason, then "Select Upload with put.gd instead." while the
  destination's **Encrypted links** is off, or "Turn off Encrypted links for
  this destination." while it is on, since **Upload with put.gd** would then
  encrypt too. `encrypt_needs_link` says "Encrypted files open only from their
  link, and Sharing is set to Private upload. Change Sharing in Settings →
  Save & share, or select Upload with put.gd instead." (Encrypted links off) or "…,
  or turn off Encrypted links for this destination." (on). A request without an
  installation (putgd-cli, MCP) gets `encrypt_unavailable` ending "Or upload it
  without encryption." and `encrypt_needs_link` with its general message,
  ending "or turn off Encrypt to upload it privately." A saved passphrase that isn't loaded
  and a file over a size limit (`encrypt_too_large`, `encrypt_split_unavailable`)
  fail each item before it is sent. The resident's failure notice says why, and
  History keeps the upload.
- The destination's own file rules judge what each file uploads as: its
  encrypted `.html` page and, over 64 MB, the `.bin` data file beside it, at
  their largest sizes, so a file they refuse is refused before anything is
  accepted, with the destinations that take it encrypted (#2405). A folder is
  judged by its zip's upper bound and refused only when every form it could
  take would be ([per-file rules](storage-providers.md#per-file-rules)).
- A build from before the encrypted entry has no `--encrypt` option, so an old
  client refuses that command line with a usage error and uploads nothing. Before
  it sends an encrypted upload, the client reads `capabilities`; only a resident
  that answers `uploadFiles.encrypt: true` gets the files. An older one, which
  would refuse the field or skip the up-front check, gets nothing, and the notice
  says "put.gd was updated. Quit put.gd and open it again, then try again." It
  never asks again without `encrypt`.

## When the encrypted entry hides

**Upload encrypted with put.gd** disappears where it could never work (#2136):
when the destination **Upload with put.gd** goes to ([Destination](#destination))
can't serve an encrypted page whatever is tested (Proton Drive, Nextcloud, SFTP
without a **Link address**, or a destination whose provider this build doesn't
have, "This destination is unavailable."), or when no destination is set up.
Neither a destination that hasn't passed **Test upload and link** nor **Private
upload** sharing hides it by itself, as long as the destination's type can
encrypt: choosing it then opens the test, or says to change **Sharing**.
Several destinations with no capture default show it too, and choosing it asks
for a default as **Upload with put.gd** does.

The resident keeps a marker for it, `encrypted-entry-hidden` in
`putgd/file-manager/` under the data home: `$XDG_DATA_HOME` when it is an
absolute path, else `~/.local/share` (an empty or relative value is ignored, as
the XDG spec says), for put.gd and every menu alike. The marker existing hides the entry, and
its one line names why: a provider ID, or `no-destination`. No marker shows it,
so a resident that never ran or an older build changes nothing. The resident
rewrites it at start and after every settings change, and only when the answer
changes. File managers read it at every menu and never call the resident:

| File manager | How it hides | Cost per menu |
|---|---|---|
| Files (Nautilus), Caja, Peony, native packages' plugins (DEB, RPM and Arch, Peony on the DEBs only) | The plugin leaves the item out | one `access()` |
| Nemo (packaged and AppImage entries) | `Conditions=exec /bin/sh -c 'test ! -e …'` | one `/bin/sh`, about 2 ms |
| PCManFM-Qt | `ShowIfTrue=` with the same test | one `/bin/sh` |
| Dolphin and Konqueror on KF6, native packages (Ubuntu 26.04 and Debian 13 DEB, Fedora 44 and 45 RPM, Arch) | The `putgd` KFileItemAction plugin, `kf6/kfileitemaction/putgd.so`, leaves its action out | one `access()` |

A change needs no file manager restart. Nemo, PCManFM-Qt and Dolphin check the
marker at every menu; Files and Caja ask their plugins again when the selection
changes, so a menu reopened on the same selection still shows the earlier
answer until another item is selected. Everywhere else
the entry stays, and choosing it is refused before anything is copied with the
destination's reason: Dolphin with the Ubuntu 24.04 DEB and with the AppImage
(service menus have no condition), Files and Caja with the AppImage (their
Scripts entries), Folio (static plugin manifest without background polling), Thunar's Send To (read once, no variables), Pantheon's
Contractor, COSMIC, PCManFM (libfm ignores `ShowIfTrue`), and the DING script.

On KF6 the native packages (DEB, RPM, Arch) split Dolphin's two entries:
**Upload with put.gd** stays in the KIO service menu, which they install
without its encrypted action, and
the plugin offers **Upload encrypted with put.gd**. Its name, icon and command
come from that service menu's `putgdUploadEncrypted` action at build time, and
KIO runs the command as it runs service menus, so remote items get KIOFuse or
kioexec paths. Dolphin lists the plugin's entry among its other plugin actions
(after Share and Compress), not right after **Upload with put.gd**. It shows for
files, folders and a selection of both (checked with KIO 6.13, 6.24 and 6.31),
and in Plasma's desktop icons too. The plugin links KF6 KIO like any Dolphin
plugin, because Plasma's desktop loads KIO with local symbols, but the packages
don't depend on KDE: the RPM leaves the KF6 libraries out of its requirements,
the DEB's dependency scan reads a `shlibs.local`, written at build time, that
names them with no dependency, and the Arch package lists Dolphin only as an
optional dependency. Where KIO isn't installed the plugin is
simply unused. When the package moves an AppImage's old menu copies aside
(#2132), this plain service menu together with the package's plugin counts as
the package offering both entries. The plugin must then be a regular file
owned, with its library folder, by root, like the package's other files.
Plugins are on by default, and Dolphin's **Configure → Context Menu** lists it
as **Upload encrypted with put.gd**.

`capabilities.uploadFiles.encryptedEntry` and
`diagnostics.fileManagerMenu.encryptedEntry` report the state as
`{shown, reason?, message?, provider?, profileId?}`. `reason` is
`encrypt_unavailable` (with the provider's `message`) or `no_destination`.
`shown` is what put.gd intends. Diagnostics adds the marker's path, and an
`error` (`file_manager_io`, with the path) when the marker couldn't be written
or removed, for example because a folder or link stands in its place. The
resident logs that failure and tries again at its next start or settings change,
and until then the menus follow the marker as it is.

## Image hosts

When the destination **Upload with put.gd** goes to takes only some file types (an image host
such as Imgur, or a custom uploader set to take **Images** only) and names no other destination
for the rest ([other uploads](storage-providers.md#other-uploads-go-to)), the entry is offered
only for files it takes, where a file manager can tell. The resident keeps a second marker,
`upload-images-only` in the same `putgd/file-manager/` folder, holding the types it takes, one
lowercase extension per line (a trailing `*` matches every extension it starts). It writes it
at start and after every settings change, only when the answer changes, and removes it once
the destination takes any file or names another for the rest.

The Files (Nautilus), Caja and Peony plugins read it at each menu (one small read) and leave
**Upload with put.gd** out unless every selected item's name ends in one of those extensions.
They read names only: a folder is left out unless its own name ends in one of them. The rule is `putgd_fm_takes` in
`src/filemanager/encrypted-entry.h`, the same plain C the plugins and the resident's tests
share. **Upload encrypted with put.gd** keeps following its own marker.

Static entries can't read it: Dolphin's service menu, Nemo, PCManFM-Qt, Thunar, Pantheon,
COSMIC, the AppImage's Scripts entries and the DING script still show the entry. Choosing it
for files the destination refuses is refused before anything is copied, as one rule refusal for
the whole selection ("Imgur doesn't accept 1 of these 5 files (payload.txt). Choose where other
uploads go in Destinations → Imgur, then upload again.", `destination_type_unsupported`). The
client posts no notice of its own for a rule refusal: the resident posts **Upload didn't start**,
with normal urgency and a **Choose what happens** button
([errors](../user/errors.md#uploads-an-image-host-doesnt-take)). With another destination named,
a mixed selection uploads: the files the image host takes go to it, the rest to the other
destination, as two operations of one request with one notification. The client waits until
both have their own copy of the files before it exits.

## Notifications without a tray

Notifications go to `org.freedesktop.Notifications` whether or not a
StatusNotifier tray exists, so tray-less GNOME shows the finished banner (with
its Open in browser button) and failures. The urgency is always 1 (normal), a
D-Bus byte. Nothing is sent as critical: Cinnamon shows one banner at a time and
never lets a critical one expire, so it would hold back every program's later
notifications ([#3384](https://github.com/putgd/put.gd-desktop/issues/3384)).
Failures and warnings carry put.gd's own `x-putgd-warning` hint instead. Turn
notifications off with **Show desktop notifications**; the client's own refusal
notices still appear, and a running put.gd keeps them in its
[error log](diagnostics.md#error-log). With no notification server, those refusals show in a
dialog from the host's `zenity`, `kdialog` or `xmessage`, whichever comes first.

## Agents and the CLI

`upload.files` `{paths, profileId?, installation?, encrypt?}` takes absolute paths;
`encrypt` is `{enabled, passphrase?}`. The
CLI form is `putgd-cli upload.files '{"paths":["/abs/a.png","/abs/folder"]}'`,
and the MCP tool is `upload_files(paths, profile_id?, encrypt?)`. An agent drives
the encrypted entry exactly as a menu does with
`putgd-cli upload.files '{"paths":[...],"installation":"system","encrypt":{"enabled":true}}'`
(or `"appimage"`). `operation.inspect` reports the request's `encrypt.requested`
at once, and an item's `encrypt` details (status, form, key) only once that item
is encrypted. Without `installation`
there is no identity check. Poll `operation.inspect` with the returned
`operationId`, and with every ID in `operations` when the reply has it (a selection split
between a destination and the one it names for other uploads). Both settings take `settings.patch` and MCP
`patch_configuration` like any other.
