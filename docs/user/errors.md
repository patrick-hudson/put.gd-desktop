# Structured failures and recovery

Every service/CLI failure has `code`, a source-free `message` and bounded `details`.
Ordinary diagnostics contain versions/stages/capability status, never source contents,
filenames, history URLs, authorization values or credential references.

| Code/state | User action |
|---|---|
| `output_required` | Choose an upload destination or turn on **Keep a local copy** in **Settings → Save & share**. Neither output is currently enabled |
| `source_unsupported` | Inspect native support and choose an available source |
| `window_unavailable` | This compositor offers no window capture; the message names the missing protocol (on Budgie, labwc 0.20 or later and Mir 2.29 or later have it). Capture a region or the desktop instead |
| `recording_unavailable` | `recording.prepare` can't start here; `details.reason` says why (a later request for a recording that has ended returns the same code with no reason). `recording_probe_timeout`, `recording_probe_failed` and `recording_probe_invalid` mean the availability check timed out, failed, or returned unreadable output rather than an installation gap: try again immediately. When it is `wlr_capture_unavailable` (Budgie and Hyprland), the compositor does not offer the Wayland protocol the message names, or the connection to it failed: update the compositor, or restart the session if the connection failed |
| `busy_selecting` | Finish or cancel that interactive selection, or wait for the running capture countdown |
| `repeat_unavailable` | Repeat last region has nothing to repeat: no region was captured since put.gd started. Capture a region first |
| `repeat_layout_changed` | The monitors changed (added, removed, moved, resized, rescaled or rotated) since the last region capture. Capture a region again |
| `session_locked` | The screen was locked or blanked when a capture delay ended (the countdown was no longer on screen), so nothing was captured. Unlock and capture again |
| `delay_unavailable` | put.gd couldn't show the capture countdown here (`details.check` says why), so a delayed capture is refused. Capture without a delay, or restart put.gd if it continues |
| `queue_full`, `input_excessive` | Wait for queued work to finish, or raise the limit the message names in **Settings → Advanced → Resource limits** (**Largest file**, **Largest batch**, **Space for queued files**, **Files in a batch** or **Queued actions**) |
| `disk_space_insufficient` | Free up space in put.gd's data folder and try again (the details give `freeBytes`, `reserveBytes` and what was needed; a recording also gives `shortfallBytes`): an import needs its size, and a recording three 64 MB budgets, above the system reserve. Nothing was accepted |
| `source_unavailable` | Fix the reported item index; invoke again; nothing was published |
| `archive_failed` | Check the local folder, then select **Retry local save** in History. Uploading is independent |
| `artifact_missing`, `artifact_changed` | The queued copy of this file is missing, unreadable or changed, so it can't be retried. Restore access to it if you can. If the upload's status is unknown, check the destination before you start another upload, because the file may already be there. Local copies in your own folders are never used for a retry |
| `operation_settling` | "Previous attempt is still finishing. Wait a moment and try again." The attempt has finished but is still recording its result (its link copy, for example), and nothing was queued. Try again once `operation.inspect` for the same operation ID no longer shows `settling: true` (`operation.recent` is a bounded list, and a newer operation can push this one out of it while it still settles); History hides **Retry upload**, **Retry local save** and **Finish share link** until then. The new retry faces the usual checks |
| `retry_would_upload` | Finish share link (a retry with `scope` `sharing`) only makes links, and a file of this upload still needs its upload (`details.itemId`). Select **Retry upload**, which finishes the links too |
| `provider_unavailable` | Restore the adapter/credential access for the recorded destination |
| `keychain_unavailable` (Proton Drive, `details.locked: true`) | "Your system keychain is locked, so put.gd can't read the saved Proton session. Unlock the keychain and try again. If Proton still asks you to sign in, reconnect the account." The keychain's default collection is locked. Your saved session is still in it. Unlock the keychain, then select **Retry upload** or check again. Reconnect only if Proton still asks you to sign in |
| `unsupported_capability` | Choose a provider/policy that supports the required safeguards |
| `existence_unknown`, `collision_exhausted`, `precondition_changed` | Inspect the saved candidate and retry deliberately |
| `history_io` | put.gd could not read or write its History database. "Free up disk space and try again." means that the disk is full. Otherwise put.gd says "Couldn't read or save History. Try again.", for example after a disk error or when the database was busy for more than 10 seconds. put.gd's [log files](../design/diagnostics.md#location-and-permissions), not the error log in Settings, have SQLite's own error code and text ("The History database reported an error"). If History couldn't save an upload's result, put.gd says once "Couldn't save recent items to History. Restart put.gd to finish saving them." (when notifications are on). Until the restart, that upload's row may be out of date (a later successful save can still update it), and retrying it answers `history_io` either way. After it, History shows what put.gd could establish. The **Upload** line in the file's details may read "Upload status unknown", and **Retry upload** checks with the destination as usual. If a local save made its file but couldn't record it, the copy may already be in your folder: check there before saving again |
| `unknown` upload / `publication_unknown` | put.gd couldn't confirm whether the upload succeeded, or whether a file already there with this name came from this upload. Check the destination, then select **Retry upload**. On S3 it can also mean put.gd couldn't clean up an unfinished multipart upload before starting a new one. Select **Retry upload**, or grant `s3:AbortMultipartUpload` if the cleanup was denied. When S3 attempts ran out after a lost reply, the message names the last attempt's error |
| `s3_upload_interrupted` | Every S3 attempt ended (a stall, a dropped connection, or a server error) before S3 had the whole file, so nothing was stored. Check the network and select **Retry upload**. The message names the last attempt's error |
| copy `suppressed` / `failed` | Explicitly copy the existing result; no new PUT is needed |
| `delete_confirmation_changed`, `delete_target_changed` | Review the exact original targets/effects again. When an earlier deletion of the file saved its progress, a new deletion isn't started: select **Retry deletion** in History |
| `delete_taken_over` | After this deletion stopped for the file, a newer deletion of the same file was started and took it over. Retrying this deletion leaves the file alone, and the error log's **Retry deletion** for that file is refused. The file may still be at its destination: check that file's entry in History, which shows the newer deletion's progress and outcome |
| remote `unsupported_safe_removal` / `version_retained` | The file, or an earlier version of it, may still be at the destination. Select **Retry deletion**, or select **Remove from History only…** to stop tracking it; check the file at the destination yourself |
| `destination_removed` | The destination the file was uploaded to was removed from Destinations, so put.gd can't delete it there. The file stays where it was uploaded. Select **Remove from History only**, or add a destination for the same place again (an S3 destination with the same endpoint, bucket and effective addressing (Auto counts as Path, or as Virtual on an amazonaws.com endpoint for a bucket name without dots), a Cloudflare R2 destination with the same account, jurisdiction and bucket, a Backblaze B2 destination with the same API address and bucket, a Google Cloud Storage destination with the same API address and bucket, a Dropbox destination with the same account, API endpoint, App folder path and App key, a Google Drive destination with the same account, API endpoint, folder and OAuth client (the one that uploaded the files), or an SFTP destination with the same Server, User and Folder on server) and delete it through that. Proton Drive and custom uploader files can't move to another destination |
| `destination_readded` | A deletion saved its progress through one destination, which was then removed, and a destination for the same place was added back; or it saved its progress through a destination added back whose credentials were changed afterwards. A request may have reached the file, so put.gd won't finish that deletion through the new destination or credentials. **Retry deletion** checks the recorded file there without changing anything. If the check reports the recorded file missing, the deletion ends as already missing; if what it finds is no longer that recorded file, it ends as changed. Either way History lets the entry go. If the check found the file (`details.found` is `own`), the deletion stays as it was: open **Advanced file details** for its exact name and version, delete that file at the destination yourself and select **Retry deletion** again. If the check failed (`details.found` is `unknown`, with the reason in `details.checkError`), the deletion stays as it was: select **Retry deletion** to check again rather than deleting anything by hand. If only the credentials of the destination added back changed, restore the original credentials in Destinations and select **Retry deletion** to resume the saved deletion. put.gd doesn't check when a version can remain while the file looks gone (the deletion ended `hidden_version_retained` or `version_retained`, or its saved progress names an S3 delete marker), or when no destination points at the recorded place any more: check the file at the destination. Remove from History only is offered only when that deletion had ended `unsupported_safe_removal` or `version_retained`, after a warning that put.gd stops tracking the file |
| `history_record_retained` | Remove from History only kept the record: an earlier deletion may have reached the file, or a share link change hasn't finished (`details.retainedBy` says which). Check the file at the destination, or its link in History, first |
| `destination_not_removed` | The error log entry's destination is back in Destinations, so the file can be deleted there: delete it from History instead of removing the record |
| remote `changed` | Replacement is preserved; no destructive request was sent |
| remote `unknown` / `hidden_version_retained` | Explicitly retry the recorded deletion/progress |
| `history_migration`, `history_version` | Preserve the database and restore a supported version; no partial migration is committed |
| `config_invalid`, `config_missing`, `config_too_large` | Fix the original file; accepted settings remain available |
| `config_copy_failed` | put.gd couldn't copy the configuration file, so it didn't save over a file it can't load, or didn't switch to an older version. Free some disk space, or fix the permissions of the folder or `config.json`, then try again. Before a switch it also means `config.json` is over 1 MiB ([how copies work](../design/configuration.md#a-file-putgd-cant-load)) |
| `config_busy`, `config_conflict`, `config_unwritable` | Reload settings and save again, or fix folder permissions. Your earlier settings were kept |
| `invalid_json`, `invalid_request`, `unsupported_version`, `wrong_session`, `request_too_large` | Correct the versioned session request; no operation was accepted |
| `session_unavailable` | Start the resident app in the same user session |
| `storage_busy` | Quit the other or earlier put.gd process that holds the data folder, then start put.gd again; nothing was moved |
| `storage_migration_failed` | Fix access to the reported folders and start put.gd again; the move resumes from its staging folder and nothing was removed |
| `storage_unavailable` | Make the user configuration and data folders resolvable and writable |
| `sxcu_invalid`, `sxcu_unreadable` | The file is not a ShareX custom uploader, or could not be read; export it again from the service |
| `import_busy` | Another `.sxcu` import is still being saved; import again when it has finished. Nothing of this file was stored |
| `credential_reference_in_use` | The keychain entry this import's ID would use (`putgd/http/<ID>`) already belongs to another destination, or is still being written; choose another ID. Nothing was stored |
| `credential_store_timeout` | The system keychain did not answer an import within two minutes, usually an unanswered prompt; nothing was imported. Unlock the keychain, or import with credentials for this session only |
| `sxcu_unsupported`, `sxcu_unsupported_type` | The message says which part put.gd does not take (a URL shortener, an interactive placeholder, a credential repeated in the link, another method); set the destination up by hand without it ([custom uploader](custom-uploader.md)) |
| `http_settings_invalid`, `http_insecure_url` | Fix the named field of the custom uploader; for a plain `http://` address beyond loopback, turn on **Allow plain HTTP for this destination** or use `https://` |
| `http_text_only`, `http_type_unsupported` | This uploader does not take that kind of file; choose another destination, or change its body type or **Uploads** |
| `http_connect_failed`, `http_upload_interrupted` | Nothing was stored. Check **Request URL** and the network, then select **Retry upload** |
| `http_authentication_failed` | The server rejected this destination's credentials (HTTP 401 or 403). Check **Headers**, **URL parameters** and **Form fields** in Destinations, then select **Save to keychain** or **Use for this session** |
| `http_too_large`, `http_rate_limited`, `http_request_refused` | The server refused the upload with a 4xx status, and put.gd records a failure. Its own message follows when the destination has an Error message value |
| `http_server_error` | The server answered 5xx before the request was complete; nothing of it was accepted. put.gd's HTTP client reads no reply while it is still sending, so such a server usually shows as `http_upload_interrupted`. A 5xx after the whole request is `http_outcome_unknown` |
| `http_redirect_refused` | The server redirected to another host, to plain HTTP, or too often; put.gd did not follow. Set the address it named as the request URL if that is right |
| `http_outcome_unknown`, `http_response_unreadable` | The upload was sent and may be on the server; put.gd cannot check. This includes a 5xx that arrived after the whole request was sent and a reply that ended before it was complete (shorter than its `Content-Length`, or a chunked reply without its last chunk). Look on the server, or **Retry upload**, which sends the file again and may leave a second copy. For an unreadable reply, fix the URL value under Response first |
| `http_link_holds_secret` | The server accepted the upload. The file may already be there. The returned link includes a value marked as secret, so put.gd didn't save or copy the link. **Retry upload** sends the file again and will fail the same way until you [fix the returned link](custom-uploader.md#what-counts-as-a-credential). |
| `http_delete_unsupported` | The upload has no deletion URL put.gd may use: none came back, or the one that did is on another host and would need a stored value, uses plain HTTP the destination does not allow, or points at this computer. History says which; delete it on the server |
| `public_url_unreachable` (custom uploader) | **Test upload and link** uploaded the file but couldn't open the returned link. When the link is plain HTTP and **Allow plain HTTP for this destination** is off, put.gd does not open it and says so |
| `http_delete_refused`, `http_delete_unconfirmed` | The server refused the deletion, or answered while the link still serves the file (also when a check of the link was cut short and its bytes match as far as they came); nothing is recorded as deleted. Select **Retry deletion** later, or delete it on the server |

## SFTP

These come from the [SFTP destination](sftp.md) (#1871). The `ssh_` codes are what put.gd
reads from the startup errors of your own `ssh`; anything it doesn't recognize is
`ssh_failed` with ssh's exit status. No error carries ssh's own output or the server's status
text, which can name hosts, users and paths. Each refusal before a file was created leaves
nothing on the server.

| Code | `details` | User action |
|---|---|---|
| `ssh_not_installed` | none | "put.gd uploads over SFTP with your OpenSSH client, and ssh isn't installed". Install `openssh-client` (Debian, Ubuntu, Mint), `openssh-clients` (Fedora) or `openssh` (Arch) |
| `ssh_config_invalid` | none | `ssh -G` couldn't read your SSH settings for this server. Run `ssh -G <server>` in a terminal to see what it says, and fix `~/.ssh/config` |
| `ssh_host_unknown_key` | `fingerprint`, `host` after a test | put.gd doesn't know the server's host key yet. Uploads refuse; **Test upload** (or **Test upload and link**) shows the key with **Trust key**. Select **Trust key** only if it matches the key your server's admin gave you |
| `ssh_trusted_key_changed` | `fingerprint`, `previousFingerprint`, `host` after a test | The key you trusted in put.gd changed; the message gives both fingerprints. Select **Trust new key** only if your server's admin confirms it was replaced |
| `ssh_host_key_changed` | `knownHostsFile` | The key in your own `known_hosts` (the file put.gd found the server's key in) no longer matches. It can mean someone is intercepting the connection. Only after your server's admin confirms the key was rotated, run `ssh-keygen -R '<lookup name>' -f '<known_hosts file>'` with the name and file the error gives, then test again. It names the first file with an entry for the server, which may not be the one ssh objected to, so check the others too; for a system-managed file, ask its admin |
| `ssh_host_key_mismatch` | `fingerprint` | **Trust key** fetched the key again and it isn't the one you were shown, an agent passed another fingerprint, or put.gd's `known_hosts` holds another key for the server than the one this destination trusted. Nothing was trusted; test again and compare |
| `ssh_host_key_known` | none | **Trust key** refused: your own `known_hosts` already has a key for this server, and that one decides. If the server's key changed, and only after its admin confirms that, run `ssh-keygen -R '<lookup name>'` with the name the message gives, then test again. That edits `~/.ssh/known_hosts`; when the entry is in another file (a `UserKnownHostsFile` from your ssh config), add `-f '<that file>'`, and for a system-wide file ask the admin |
| `ssh_known_hosts_off` | none | **Trust key** refused: your SSH settings turn known_hosts files off for this server (`UserKnownHostsFile none`), so put.gd can't keep a key for it |
| `ssh_known_hosts_unreadable` | none | put.gd couldn't check your known_hosts files: ssh-keygen is missing or failed on a file, a file can't be read, or your settings name a file with a `%` token, `${VARIABLE}` or `~user` put.gd can't expand. Nothing connects until it can; fix the file or setting the message names |
| `ssh_host_alias_pattern` | none | **Trust key** refused: the server's `HostKeyAlias` isn't one literal host name (a pattern or a list), or ssh recorded the key under another name. put.gd trusts a key only for one exact host |
| `ssh_auth_failed` | `touched` when a security key was asked for a touch | The server refused the sign-in. The message says why when put.gd knows: a key that needs its passphrase in **Key passphrase**, a server that asks for a password, a chosen **SSH key** the server didn't accept (check User and that the key's public half is in that user's `~/.ssh/authorized_keys`; the message also points to Key passphrase when ssh asked for one), or no agent, key file or password at all |
| `ssh_key_missing`, `ssh_key_unreadable` | `field` (`keyFile`) | The file chosen in **SSH key** isn't there, or isn't a file put.gd can read. Select the private key again, or leave SSH key empty |
| `ssh_key_public` | `field` (`keyFile`) | **SSH key** names a public key. Select the private key, usually the same name without `.pub`; picking a `.pub` on the destination's page takes the private key next to it when there is one |
| `ssh_key_putty` | `field` (`keyFile`) | **SSH key** names a PuTTY key, which OpenSSH can't read. Convert it with `puttygen key.ppk -O private-openssh -o key` and select the converted file |
| `ssh_key_permissions` | `field` (`keyFile`) for the chosen key | The key is yours and other users have some access to it (any group or other permission bit), so ssh refuses it. Run `chmod 600` on the key file's full path; the message names only the file. Also given when ssh skipped a key from `~/.ssh/config` for the same reason |
| `ssh_needs_one_time_code` | none | The server asks for keyboard-interactive sign-in (a one-time code, or a password typed into its own prompt), or something else put.gd can't answer. Sign in with a key or your SSH agent, or ask the admin to allow password authentication |
| `ssh_host_not_found` | none | ssh couldn't find the server; check its name or the Host alias |
| `ssh_connection_refused` | none | The server refused the connection on its port; check the port and that its SSH service runs |
| `ssh_connection_timeout` | none | The server didn't answer on its port; check the name, port and network |
| `ssh_no_sftp` | none | The server has no SFTP subsystem for this account, or text a shell prints at startup broke the SFTP stream. Ask its admin to enable `sftp`, or print that text only in interactive shells. SCP-only servers aren't supported |
| `ssh_failed` | `exitStatus` | ssh stopped before SFTP started for another reason. The message gives its exit status; run `ssh -v <server>` in a terminal to see why |
| `sftp_settings_invalid` | `field` | Fix the named field: `server`, `user`, `folder`, `publicUrlBase`, `hostKeyFingerprint` or `keyFile` |
| `sftp_folder_missing` | `path` | Folder on server doesn't exist; the path is the one put.gd looked for. Select **Create folder**, which **Test upload** (or **Test upload and link**) offers, or create it on the server, then test again. Uploads never create folders |
| `sftp_not_folder` | `path` | That path is a file; enter a different Folder on server |
| `sftp_permission_denied` | `path` | The server refused to create, write or delete there; the user needs write access |
| `sftp_disk_full` | `path` | The server's free-space figure confirms there's no room (it says how much is free). Free space on the server. The message says the partial file was removed only when the server confirmed it, and otherwise names it to check |
| `sftp_failed` | `path`, `status` | The server refused a request; the message names the SFTP status (permission denied, failure, …), never the server's own text |
| `sftp_name_taken` | none | The name was taken when the file was created; your naming rules rename or skip it |
| `sftp_connection_lost` | `path` when an upload had created its file | The connection ended. An upload this cut short is unknown when its partial file couldn't be removed; check the path |
| `sftp_timeout` | `path` when an upload had created its file or its exclusive create got no answer | The server stopped answering: the exclusive create got no answer within 20 seconds, the new file's attributes none within 5, or a request or the upload's writes none for two minutes. An upload this cut short is unknown, so check the path, unless its cleanup confirmed the partial file is gone: then it simply failed. A timeout before the exclusive create was sent fails with no path and nothing to clean up |
| `sftp_protocol` | none | The server sent something that isn't valid SFTP |
| `sftp_reconcile_unknown` | `path` | After an upload whose outcome was lost, a file is at its name but put.gd has no evidence of its own that it is this upload (the size, time and owner its handle reported and its SHA-256, journaled before the file was closed), or it is over 256 MB, which put.gd doesn't read back. Check it on the server |
| `sftp_server_changed` | none | Checked with only the `known_hosts` lines recorded at the upload, the server no longer holds that key, or the destination now reaches another host, port or user, so put.gd won't check or delete the file there |
| `sftp_path_unsupported` | `path` | The folder's path on the server isn't valid UTF-8, so put.gd can't record it. Nothing was written; enter a Folder on server with a plain UTF-8 name |
| `sftp_delete_unavailable` | none | This upload's record lacks the server identity and file details put.gd checks before deleting it |
| `sftp_known_hosts_failed` | none | put.gd won't use or couldn't update its own `known_hosts` (`ssh/known_hosts` in its configuration folder): the folder or file is a symbolic link, not yours or not private (the file must be a regular 0600 file), it is over 16 MB, or it couldn't be locked, read or written |
| `sftp_link_mismatch` | `httpStatus` | **Test upload and link** uploaded the file, but its link returned other content. Check that Link address serves Folder on server |
| `public_url_unreachable` (SFTP) | `httpStatus` | **Test upload and link** uploaded the file, but its link didn't open. Check the Link address and the web server in front of it |
| `destination_test_incomplete` (SFTP) | `path` | The server didn't confirm the test file was deleted, or the name held another file by then (which put.gd left alone); check the path on the server and delete the test file if it is still there |
| `sftp_worker_start` | none | put.gd's SFTP helper didn't start or didn't take its request. Try again; if it keeps failing, reinstall put.gd |
| `sftp_transport_unknown` | `reason` (`quit`, `cancelled` or `deadline`) when put.gd ended the helper, and `path` when it had journaled one | The helper stopped answering, a cancel didn't finish within 45 seconds, put.gd quit (an active request gets up to 30 seconds), or the helper ended without a result. Check the path on the server before retrying |
| `sftp_checkpoint_timeout` | none | "Couldn't save progress for this request in time." put.gd couldn't record how far an upload, deletion or destination test got, so the request stopped. Try again |

## Scrolling capture

These come from [scrolling capture](../design/scroll-capture.md). A capture that ends with
an image is not a failure: its `endReason` says how it ended and the image is kept.
`end_of_content` (put.gd scrolled to the end of the page) and `done` (you finished it) are
whole as far as the page was scrolled, unless the note in History says otherwise: after put.gd
lost the page and found it again (`foundAgain`), rows may be missing there, so check the image. When the note says "Parts of this image
may be missing or repeated" (`mismatched`), the screen showed something else than the image at the same place, or the page may have jumped by more than a screen while you scrolled: compare it with the page. When it says "Parts of this image may be in the wrong order" (`orderUnsure`), a piece of the page appears more than once and a screen may be joined on the wrong side of the one before: compare it with the page. `height_cap`, `lost_track` (finished while put.gd
had lost the page: the image ends where it last found it) and `top_not_reached` (the way
to the top could not reach the top, so the image starts partway down) are marked
`truncated`, with a warning and a note in History. Losing the page doesn't end a
capture. Try scrolling back a little to a part you already captured. At 125%, 150% or 175%
display scale that may not work. If put.gd doesn't find its place, select **Done** to keep the
image so far. When a playing video fills the first screen (`lostBy: "video"`), scrolling back
doesn't help: scroll below the video and start a new capture.

| Code | `details` | User action |
|---|---|---|
| `scroll_unavailable` | `reason` | Scrolling capture can't start here, or the desktop stopped giving it what it needs mid-capture. `recording_helper_missing`: this installation has no `putgd-record`, reinstall the package. `injection_unavailable`: the desktop gave no way to turn the wheel (X11 without XTEST; GNOME without Mutter's RemoteDesktop service; Plasma 6.7 or earlier without the `putgd-record` desktop entry that lists `org_kde_kwin_fake_input`, restart the resident after installing it; a wlroots compositor without `zwlr_virtual_pointer_v1`); the message says which. `frame_source_unavailable`: the desktop's native frame stream or a GStreamer element is missing, or the stream ended during the capture. `region_unavailable`: this build has no region selector for the desktop (the Ubuntu 24.04 DEB on Plasma Wayland has none; use the AppImage). Scroll capture is unavailable for every caller there: it is refused with it before anything starts, with a rectangle named through `putgd-cli` or MCP as well as without one, and the window's button reports it. On GNOME the same reason, or `helper_outdated`, means the loaded Shell extension is older than version 22: log out and back in once. The reasons `scroll_not_probed`, `scroll_probe_pending`, `scroll_probe_failed` and `scroll_probe_timeout` are transient: try again |
| `scroll_active` | `operationId` | A scrolling capture is already running, or a recording, the editor or another capture wants to start during one. Stop or cancel it first |
| `scroll_region` | `rect`, `minimum` | The region spans monitors, lies off the output, or is under 64 px in a direction. Select again inside one monitor |
| `scroll_helper_failed` | `check` | The recording helper died or broke protocol (`exited`, `crashed`, `protocol`, `start_timeout`, `command_timeout`, `build`). Nothing was captured or kept. For `build`, reinstall the package and restart put.gd; otherwise try again and send a [diagnostics package](../design/diagnostics.md) if it repeats |
| `scroll_output_invalid` | none | The resident refused the helper's PNG (wrong size, hash, header or location), or a result whose end reason does not match how it was made. Nothing was admitted. Try again |
| `scroll_state`, `scroll_busy`, `scroll_not_found` | none | A `scroll.*` session call that does not fit the session: the command is not valid in its state (`autoScroll` only while capturing; an auto-scroll toggle, pause or resume while stopping answers `scroll_state` and leaves the capture as it is), another `start`, `select` or `stop` is pending, or a `cancel` is on its way (`cancel` itself is always accepted, but a `stop` whose image was admitted before it arrived has ended the session, so that `cancel` is `scroll_not_found`), or no session has that ID. Inspect the session and send the right command |
| `notification_close_failed` | none | A put.gd notification was on screen and the notification server did not close it after three tries, so the capture was not started (a notice on screen would end up in the image). Dismiss the notification and capture again |
| `capture_timeout` | `check` | `first_frame`: the frame stream sent nothing within 3 seconds. `modifiers_released`: a modifier key stayed down for 10 seconds on X11 when auto-scroll was to begin, so no wheel step was sent. Release the keys and try again |
| `display_changed` | `stage` | The monitors or the size of the captured area changed during the capture. Nothing was kept. Try again |
| `encoding_failed`, `input_excessive` | `stage`, `check` | The spool or the PNG could not be written, or the PNG would pass its size bound. Free disk space in put.gd's data folder, or lower the height cap |

`output_required`, `recording_active`, `editor_active` and `busy_selecting` also mean what
they do elsewhere here. `invalid_request` covers a `scroll.prepare` whose rectangle is
under 64 px or whose `maxHeight` is outside 2,000 to 60,000.

## Text recognition and QR codes

These come from [text recognition](../design/text-recognition.md), which runs in the temporary
`putgd-ocr` helper. Recognition-job errors carry fixed messages with no user-specific resolved
paths or recognized text/payloads (using only static troubleshooting guidance such as the
`~/.local/share/putgd/models/paddleocr` or `$XDG_DATA_HOME/putgd/models/paddleocr` folder
name, never the resolved folder); PaddleOCR model-management errors
(`ocr_model_*`) may carry diagnostic details such as an unexpected entry name (`details.entry`),
the downloader executable path (`details.program`), or network error text. `putgd-cli capabilities` has a `text` block with `available`, `engine`
(`tesseract` or `paddle`), the `error` that stops it, `tesseract` and `paddle` status blocks,
`landlockAbi`, the installed `languages` and the state of each source. It starts no helper, and
the separate user download status checks file type, ownership, exact byte sizes and cached corruption records
without hashing files (preliminary availability, not verified integrity). `putgd-cli text.status`
returns the same block and can re-probe ONNX Runtime or request full SHA-256 verification of
installed PaddleOCR files (`{"verify":true}`; check `paddle.model.verified` and
`paddle.model.state`). A completed operation that found nothing is not a failure: it ends as
"No text found", or as "Couldn't read any text in time. Try a smaller area." when the
time ran out first.

| Code | `details` | Message and user action |
|---|---|---|
| `engine_unavailable` | none (Tesseract), or `engine: "paddle"` with optional `reason` (`ort_missing`, `model_missing`, `model_outdated`, `model_corrupt`, `model_unsafe`) | **Tesseract:** "Text recognition needs the Tesseract English data. Install tesseract-ocr-eng (Debian, Ubuntu, Mint), tesseract-langpack-eng (Fedora) or tesseract-data-eng (Arch)". Install that package. The DEB and RPM require it, so it is missing only after it was removed or when installed without dependencies. The AppImage carries English data and a development build reads the folders in [languages](../design/text-recognition.md#languages-and-where-data-is-read-from). Arch's English data is a larger model, and put.gd loads only the part it needs. A model with no LSTM data is refused as `language_unavailable`. The same code means Tesseract itself failed to start. **PaddleOCR:** The default can use Tesseract if PaddleOCR is unavailable. For **PaddleOCR only**, reinstall put.gd if the included pack is damaged. User model errors apply when no bundled pack is usable. ONNX Runtime is missing (`ort_missing`: install `libonnxruntime1.21` on Debian 13, `libonnxruntime1.23` on Ubuntu 26.04, `onnxruntime` on Fedora, `onnxruntime-cpu` on Arch, or use the AppImage / Ubuntu 24.04 DEB), the model pack isn't downloaded (`model_missing`: select **Download model** in **Settings → Text & redaction**), an older put.gd pack is installed (`model_outdated`, with `paddle.model.error` `"outdated_pack"`: update it with **Download model**), the model files are incomplete or damaged (`model_corrupt`: delete and download again), the model folder failed ownership/symlink safety checks (`model_unsafe`: fix the model folder, `~/.local/share/putgd/models/paddleocr` or `$XDG_DATA_HOME/putgd/models/paddleocr` when an absolute `XDG_DATA_HOME` moves it; **Download model** stays off until then), or PaddleOCR failed to initialize ONNX Runtime even after model checks (`reason` omitted). Or switch **Recognition engine** to **Tesseract** |
| `text_helper_missing` | none | "Text recognition needs the putgd-ocr helper. Reinstall put.gd". `putgd-ocr` is not next to the resident, or is not executable. Reinstall the package or the AppImage. A development build needs `PUTGD_OCR` on and the Tesseract and ZXing-cpp development packages |
| `helper_sandbox_unavailable` | `landlockAbi` in capabilities | "Text recognition isn't available because this system can't confine the recognition helper". put.gd refuses to read an image unless the helper can lock itself down first, and it needs the kernel's Landlock at version 3, which is Linux 6.2 or newer with Landlock enabled (`landlockAbi` of 0, 1 or 2 in capabilities means it is not). Update the kernel, or enable Landlock in the kernel's list of security modules (`lsm=` on the boot command line). A container or a security policy that stops a process from restricting itself with seccomp or resource limits gives the same error. Nothing is read and nothing is copied until it is fixed |
| `language_unavailable` | `language`, plus `engine: "paddle"` for PaddleOCR | **Tesseract:** "Text recognition data for this language is not installed". A language you or a caller named has no data, or its file did not load, or the job named more than three languages or more than 64 MB of data. Install the language package or copy its `.traineddata` file to `~/.local/share/putgd/tessdata/`, or choose other languages in Settings → Text & redaction → Text recognition. A language chosen in Settings that cannot load is only skipped when another loads, and the notification says so. **PaddleOCR:** "PaddleOCR's model pack does not support this language. Switch to Tesseract for other languages." `PP-OCRv6 Tiny` covers English, Simplified Chinese (`chi_sim`), and the Latin-script languages listed in `capabilities.text.paddle.pack.languages`, not Cyrillic, Arabic, Hebrew, Japanese, Korean, Greek, Indic/SE Asian, or Traditional Chinese |
| `ocr_model_busy` | none | Another PaddleOCR model download, deletion or recognition read is currently using the model folder. Wait for it to finish (or cancel the download first) and try again |
| `ocr_model_unsafe` | optional `reason` or `entry` | The PaddleOCR model path, its parent folder or its lock file contains a symbolic link, unsafe ownership/permissions, or an unexpected user file (`details.entry`), so put.gd refused to download into or delete it. Inspect the model folder (`~/.local/share/putgd/models/paddleocr`, or `$XDG_DATA_HOME/putgd/models/paddleocr` when an absolute `XDG_DATA_HOME` moves it) and its parent, remove unexpected files or symlinks, and fix permissions to owner-only |
| `ocr_model_download_failed` | optional `program` or HTTP details | Downloading the PaddleOCR model pack failed (couldn't start `putgd-cli`, network error, non-200 HTTP response, or timeout). Check your network connection and select **Download model** again |
| `ocr_model_verification_failed` | optional `file` | A downloaded or installed PaddleOCR model file did not match its pinned byte size or SHA-256 digest. Nothing was installed (or post-install verification flagged a mismatch). Select **Delete model** if damaged files remain, then **Download model** again |
| `ocr_model_io` | optional `file` or `reason` | Filesystem error while staging, replacing or deleting the PaddleOCR model pack (check free disk space and folder permissions). If `reason` is `atomic_exchange_unsupported`, the filesystem doesn't support `renameat2` `RENAME_EXCHANGE`: select **Delete model** before downloading again |
| `ocr_model_unavailable` | none | This resident instance cannot manage PaddleOCR models |
| `input_excessive` | none | "The image is too large for text recognition". The image is over 24 megapixels, or a side is over 32,768 pixels, or it is so wide that no band could hold four lines of text. Select a smaller region |
| `text_busy` | none | "Text recognition is still running". Another text operation is running (a selection that is not finished counts). Wait for it, or end it with Escape or `text.cancel`. Nothing queues |
| `text_job_timeout` | none | "Text recognition timed out". The helper did not answer within its 20 second deadline. Select a smaller region. A page with a lot of text normally returns what it read after about 16 seconds instead, marked as cut |
| `text_job_failed` | none | "Text recognition failed". The helper crashed, was stopped, hit a memory or time limit or exited with an error. Try a smaller region, and send a [diagnostics package](../design/diagnostics.md) if it repeats. Nothing was copied |
| `text_job_io` | none | "Text recognition could not read the image or write its result". Try again, with a smaller region if it repeats |
| `text_incompatible` | none | "The text recognition helper does not match this build of put.gd". The installed `putgd-ocr` is from another build or answered out of turn. Let uploads finish, then restart put.gd, and reinstall the package if it stays |
| `text_interrupted` | none | "Text recognition was interrupted. Nothing was copied." put.gd quit or crashed while it was reading. It is listed in History as "Text recognition failed" and is never run again. Start Copy text again |
| `edit_stale` | none | "A Redact mark or the crop changed before recognition finished", "A Redact mark or the crop changed while Quick redact was matching", or "That recognition result is no longer current; inspect the editor again". You or a script changed a Redact mark or the crop, so the old result no longer belongs to the image. Quick redact added nothing. Run it again, and read the editor's `text.result` again before a script copies |
| `edit_command_invalid` (`redactText`) | none | "redactText takes categories: 1 to 7 of email, phone, ip, card, key, name and list", "redactText terms are 1 to 200 words or phrases of up to 100 characters on one line", "redactText patterns are 1 to 50 regular expressions of up to 500 characters", "An entry needs a letter or digit", "redactText terms and patterns need the list category", "redactText must be the only command in its batch", or an entry error such as "redactText patterns entry 2: This pattern does not compile: … at offset 5." or "… This pattern matches empty text". Entries count from 0, and the message never repeats the word or pattern. Through MCP, an invalid field or value is refused first as `invalid_request`, and the editor's verdict is final: a pattern that does not compile or matches empty text reaches this error with its index, and so can a term whose character Python and Qt classify differently as a letter. Fix the command and send it again. Nothing was recognized or added |
| `editor_finalizing` | none | "The edit was already submitted or discarded". Quick redact or another editor method arrived after the edit ended, so it added nothing. Open the editor again |
| `editor_too_large` | none | "The capture is too large to edit: inspect it, then submit to upload it without editing, saveCopy, or cancel". Any other editor command reached the Too large to edit panel of a scrolling capture over 24 megapixels. The panel takes only `editor.inspect`, `editor.raise`, `editor.submit`, `editor.saveCopy`, `editor.fileDialog` and `editor.cancel` |
| `sensitive_check_failed` | `cause` | Two cases. With `cause` `file_changed`: "<file>: changed after the sensitive text check, so the upload didn't start. Upload it again to recheck." The whole upload stopped before anything was archived or sent. Otherwise: "Couldn't check for sensitive text, so the upload didn't start. …". The check ended without being able to ask, because the image couldn't be staged (over the size limit, or a failed disk write) or the checking helper is missing, crashed or didn't answer within 40 seconds. With Keep a local copy on, the capture is saved locally instead, and History says "Couldn't check for sensitive text, so the upload didn't start."; this error isn't shown then. The same happens when put.gd couldn't prepare the covered image after covering text automatically, after **Upload anyway** with covers, or after **Redact and upload** (it couldn't encode it, it was over the output limit, or a disk write failed): the original is never sent instead. A check that ran but couldn't finish is not this error: it asks, with "Couldn't finish checking this capture". If it repeats, send a [diagnostics package](../design/diagnostics.md) |
| `sensitive_check_running` | `operationId` | "The capture is still being checked for sensitive text". `operation.decide` came before the check finished. Ask again |
| `sensitive_decision_unavailable` | `operationId`, or none | "This operation is not waiting for a sensitive text decision" (with `operationId`): it was already decided, timed out, or was never checked. "This capture isn't waiting for that sensitive text decision." (no details): the decision's `prompt` named another prompt of a file selection. Inspect the operation and answer its current `sensitive.prompt`. A second decision that reached the panel after the first answers `editor_finalizing` instead |
| `sensitive_choice_unavailable` | none | "Open in editor is not offered for this capture" (`edit`): the capture is a selection of several files, an image over 24 megapixels, or an image that couldn't be read. "Redact and upload is not offered for this capture: nothing was found to cover" (`redact_upload`): no kind set to Warn was found, so `sensitive.found` is empty (a check that couldn't finish, with only automatic covers or nothing). Choose another of the prompt's choices |
| `editor_busy` | none | For a sensitive text decision: "Another decision for this capture is still being answered". In report mode, an agent sent `operation.decide` while its earlier decision was still being answered. Depending on how far the earlier decision got, a repeat can instead get `editor_finalizing`, `sensitive_decision_unavailable` or `sensitive_check_running`. Wait for that reply, inspect the operation, then answer its current prompt |
| `qr_too_long` | `bytes`, `maximumBytes` | "This link is too long for a QR code". A QR code holds at most 2,331 bytes at the error-correction level put.gd uses. Use a shorter link |

`link_unavailable` with a `reason` of `private`, `revoked`, `removed`, `expired` or `none` is
Show QR code's refusal for a link that cannot be offered. An `expired` link that put.gd cannot refresh
is final. `image_unavailable` means History's Copy text has no retained local copy. `source_unsupported`
for a source of text recognition means it holds no PNG, JPEG or clipboard image, and
`source_unavailable` that a file could not be read.

## GNOME setup states

For first-time GNOME setup, follow the login prompt. Each
state below has its own step. These states report what's missing
(`result.source.helper.setup` in `putgd-cli capabilities`, `desktop.setup`, the MCP
helper). An older connected extension can still provide compatible actions. An action that needs the staged update reports `helper_outdated` with its recovery step.

| State | Code | What to do |
|---|---|---|
| `login_required` | `gnome_login_required` (`gnome_extension_updated` after an update) | Log out and back in once for first-time setup. After an update, you can wait until your next login unless you need a new feature now |
| `user_extensions_disabled` | `gnome_user_extensions_off` | Turn on **Extensions** in the Extensions app; put.gd's extension starts with them |
| `disabled_by_user` | `gnome_extension_disabled` | Turn the put.gd extension on again in the Extensions app |
| `foreign_user_copy` | `gnome_foreign_extension` | A copy put.gd didn't install is in your user extensions folder (by default `~/.local/share/gnome-shell/extensions/putgd@put.gd`). Remove it, start put.gd again, then log out and back in once, or turn that copy on yourself in the Extensions app |
| `unsupported_shell` | `gnome_shell_unsupported` | The extension supports GNOME 50 and 51, not this Shell. Check for a put.gd update, or use a supported session |
| `settings_locked` | `gnome_settings_locked` | Your administrator has locked GNOME's extension list |
| `settings_unavailable` | `gnome_settings_unavailable` | `gsettings` is missing or failed, or put.gd couldn't check which settings database GNOME uses (it reads that from the running `dconf-service`), so it changed nothing. The message gives the reason. Start put.gd from your GNOME session |
| `install_failed` | `gnome_extension_install_failed` | A directory or file under `~/.local/share/gnome-shell/` isn't writable or can't be removed (`putgd --remove-gnome-extension` can also return this code). The message names it. Logging out won't help until that's fixed; then start put.gd again |
| `not_installed` | `gnome_extension_missing` | Reinstall the put.gd package |
| `extension_blocked` | `gnome_extension_blocked` | Per-user extensions are off on this system; use the DEB or RPM |
| `extension_error` | `gnome_extension_error` | GNOME Shell couldn't start the extension; the message gives its reason |
| `system_copy_outdated` | `gnome_system_extension_outdated` | Update the system package that provides the put.gd extension |

Unknown publication/deletion, failed local save and successful remote upload are
independent states. Cancelling a job cannot promise rollback after a network mutation
was sent. Origin deletion does not invalidate browser/CDN caches or remove local files.

The UI also reports `settings_not_saved` when an action cannot proceed with unsaved
settings, and `credentials_not_stored` when a screen capture would close unfinished
credential entry. The window stays open. Resolve the displayed save failure, or save or clear the credentials in Destinations, then start the action again. No action is admitted
by either rejection.

## Nextcloud and WebDAV

| Code | User action |
|---|---|
| `webdav_auth_failed` | Nextcloud rejected the saved app password (it may have been revoked): select **Sign in again…**. WebDAV: check **User** and **Password**, then select **Save to keychain** or **Use for this session** |
| `webdav_quota` | The account is out of space (507). For Nextcloud the message gives the space left or used and the quota. Free some space or ask the administrator for more, then select **Retry upload** |
| `webdav_folder_missing` | The WebDAV folder doesn't exist; **Test upload and link** offers **Create folder** (`details.createFolder`). For Nextcloud, the folder disappeared during the upload: select **Retry upload** to create it again |
| `webdav_too_large` | The server refused a file this large (413). Its upload size limit is lower than the file |
| `webdav_forbidden`, `webdav_locked` | The server refused access (403) or the file is locked by another app (423) |
| `webdav_rate_limited` | The server is limiting requests (429). Try again in a few minutes |
| `webdav_server_error`, `webdav_failed`, `webdav_unreachable` | The server had an error, gave another answer, or couldn't be reached; the message names the status or the connection problem |
| `webdav_tls_failed` | The server's certificate isn't trusted, has expired, or is for another host. When a certificate was received, the message gives its SHA-256 and, for an untrusted issuer, the command that adds your own certificate authority to this distribution's trust store |
| `webdav_plain_http_refused` | An `http://` address on another computer needs **Allow plain HTTP for this destination** |
| `public_url_unreachable` (Nextcloud, WebDAV) | **Test upload and link** uploaded the file, but Nextcloud made no share link, or the link didn't open without signing in, opened a web page, or gave other bytes than the test file. WebDAV: set **Link address** to where the folder is served publicly, or allow public reading. Nextcloud: check the server's sharing settings |
| `webdav_settings_invalid`, `webdav_name_invalid` | Fix the field the message names |
| `webdav_cleanup_failed` | put.gd couldn't remove the parts of an unfinished chunked upload; Nextcloud's own cleanup removes them later |
| `credential_setup_required` (Nextcloud, WebDAV) | Not signed in, or the saved credentials are locked or missing. If saved credentials are locked, select **Unlock saved credentials**. Otherwise, for Nextcloud select **Sign in…**, and for WebDAV enter **User** and **Password** and select **Save to keychain** or **Use for this session**. `details.reason` `binding`: they were saved for another server address. Nextcloud: select **Sign in again…**. WebDAV: enter **User** and **Password** again and save them. `unbound`: a Nextcloud app password entered by hand hasn't been checked yet. Select **Test upload and link**, or **Sign in…** to replace it. Without a reason: the app password belongs to another account; select **Sign in again…**. Or the item was prepared for a folder this destination no longer uses (a folder edit on the same server, for example); signing in doesn't change that, so upload the file again |
| `webdav_transport_unknown` | The helper stopped or didn't answer without confirming the result. After an upload, the file may already be on the server, so select **Retry upload**, which checks before sending again. After a deletion, the file may already be deleted, so check the server before you retry the deletion. After another request that changes something, such as a share link or a test upload, check the server before trying again. A request that changes nothing can simply be tried again |
| `nextcloud_not_found` | The address doesn't answer like a Nextcloud server; use the address you open Nextcloud at in a browser |
| `nextcloud_sharing_disabled` | Public links are turned off on the server. Found before the upload, nothing was uploaded; found by the share step, the file stays without a link and History offers Finish share link. Ask the administrator to allow sharing with public links |
| `nextcloud_share_password_required` | The server enforces a password on public links, which put.gd doesn't set. The upload stays in your files without a link |
| `nextcloud_signin_unavailable` | The server has no browser sign-in (Login Flow v2); select **Use an app password instead** |
| `nextcloud_signin_timeout`, `nextcloud_signin_cancelled` | Sign-in wasn't finished in the browser within 20 minutes, or was cancelled. Select **Sign in…** to try again. When you were reconnecting an account, the button reads **Sign in again…** |
| `nextcloud_server_mismatch` | Nextcloud named another address for sign-in or finished it for another server (its `overwrite.cli.url` or trusted proxies may be wrong); enter the address it names, or ask the administrator |

## Google Cloud Storage

These come from the [Google Cloud Storage destination](gcs.md) (#2339).

| Code | `details` | User action |
|---|---|---|
| `gcs_settings_invalid` | `field` when one field failed | Fix the named field: `bucket`, `objectPrefix`, `apiUrl`, `linkMode`, `linkValidityDays`, `publicUrlBase`, `storageClass`, or timeouts |
| `credential_setup_required` (GCS) | none | Saved credentials are locked or missing. Select **Unlock saved credentials**, or paste/import the Google Cloud Service Account JSON key and select **Save to keychain** or **Use for this session** |
| `credential_invalid` (GCS) | none | The Service Account JSON failed structural validation (empty, over 32 KB, malformed JSON, `"type"` not `"service_account"`, missing/invalid `client_email`, missing PEM `private_key` envelope, unsupported `token_uri`, or unknown credential field). Paste or import an intact Service Account JSON key file in Destinations |
| `gcs_key_invalid`, `gcs_crypto_error` | none | In `putgd-gcs-worker`, OpenSSL couldn't parse the PEM `private_key`, it isn't an RSA key of at least 1024 bits (or is empty when passed to signing), or local RS256 signing failed. Export a fresh RSA Service Account JSON key from Google Cloud Console and save it again in Destinations |
| `gcs_authentication_failed` | `requestStage`, `httpStatus`, `serviceCode` | Google rejected the Service Account JWT assertion or OAuth2 Bearer token (HTTP 400/401). Check that the key is still active and your system clock is accurate, then save the key again in Destinations |
| `gcs_permission_denied` | `requestStage`, `httpStatus`, `serviceCode` | The Service Account lacks object permission for the reported stage (HTTP 403). Grant `storage.objects.create`, `storage.objects.get`, and `storage.objects.delete` on the bucket (for example **Storage Object User** or **Storage Object Admin**) |
| `gcs_bucket_not_found` | `requestStage`, `httpStatus`, `serviceCode` | Google Cloud Storage couldn't find the bucket (HTTP 404). Check **Bucket** in Destinations and make sure it exists |
| `precondition_changed` (GCS) | `requestStage`, `httpStatus`, optional `serviceCode` | Google Cloud Storage returned HTTP 412: the object already exists or its generation/metageneration changed. Inspect the object and retry deliberately |
| `gcs_rate_limited`, `gcs_service_unavailable`, `gcs_request_failed` | `requestStage`, `httpStatus`, `serviceCode` | Google Cloud Storage rate-limited (429), returned a 5xx server error, or refused the request. Wait and select **Retry upload** or **Retry deletion**; any unconfirmed upload stays in History |
| `gcs_worker_start` | `reason` | put.gd couldn't start `putgd-gcs-worker`. Try again; if it keeps failing, reinstall put.gd |
| `gcs_transport_unknown` | `requestStage`, `httpStatus`, `serviceCode`, `transport` (HTTP transport/timeout errors), or `reason` (`quit`, `cancelled`, `deadline`) / none (helper exchange failures) | An HTTP request timed out or failed at the transport layer, or `putgd-gcs-worker` failed to accept the request, stopped responding, was killed on quit/cancel, or exited without confirming the result. Check your network and select **Retry upload** or **Retry deletion** to reconcile before sending again |
| `gcs_upload_unconfirmed` | `requestStage` | GCS answered 200/201 without complete object identity (`generation`, `metageneration`, matching object name or byte size), or returned a different `md5Hash` than uploaded when both an expected and returned digest were present (an omitted `md5Hash` alone does not cause this error). Check the bucket, then select **Retry upload** |
| `gcs_resumable_unconfirmed` | none | **Test upload and link** failed its resumable-upload probe because GCS answered 2xx without returning a valid resumable session URI. Check the destination settings and run **Test upload and link** again |
| `public_url_unreachable` (GCS) | `httpStatus` | **Test upload and link** uploaded the file, but in **Public bucket** mode the public link didn't open (make the bucket publicly readable, check **Link domain**, or switch to **Private bucket**), or in **Private bucket** mode the V4 signed link didn't open or unsigned anonymous access wasn't denied with HTTP 401/403 |
| `gcs_protocol` | optional `requestStage` | Unexpected GCS OAuth2, resumable-range, or worker protocol response. Check the bucket before retrying |
| `gcs_name_invalid`, `gcs_receipt_invalid`, `gcs_journal_invalid`, `gcs_failed` | none | Invalid GCS object name, incomplete saved receipt or resumable upload journal, or generic GCS failure. Inspect the message and check the bucket before retrying |
| `gcs_not_selected` | none | `ui.gcsDestination` ran without a Google Cloud Storage destination selected in Destinations (select one or pass `profileId`), or `ui.fileDialog` `open` for `gcsKey` ran without a Google Cloud Storage destination currently shown (`ui.fileDialog` does not accept `profileId`, so select the destination first) |

## Dropbox

These come from the Dropbox destination (`dropbox`, #2359; [dropbox.md](dropbox.md)).

| Code | `details` | User action |
|---|---|---|
| `dropbox_auth_failed`, `credential_setup_required` | optional `httpStatus`, `reason` (`reason: "binding"` when account, App key / app namespace, or API origin differs; `reason: "unlock_required"` when upload acceptance finds locked/uncached Dropbox credentials) | The stored OAuth session is locked, missing, expired, revoked, or belongs to a different Dropbox account, App key, or API endpoint. Unlock saved credentials or select **Sign in with Dropbox…** (or **Sign in again…**) in Destinations |
| `dropbox_signin_cancelled`, `dropbox_signin_denied`, `dropbox_signin_timeout`, `dropbox_signin_failed`, `dropbox_scope_missing`, `dropbox_loopback_failed`, `dropbox_crypto_failed` | optional `grantRevoked`, `sharedGrantPreserved` (on cancel or partial sign-in after token exchange: `grantRevoked: false` with `sharedGrantPreserved: true` means revocation was intentionally skipped to protect a saved, shared, or unreadable-keychain grant; `grantRevoked: false` without `sharedGrantPreserved` means revocation could not be confirmed); `dropbox_scope_missing` may also carry `httpStatus`, `reason` when returned by an authenticated API response | Browser OAuth2 sign-in was cancelled, denied on Dropbox's consent screen, timed out, could not bind a loopback callback port (`45821`–`45824`), or Dropbox returned a nonempty scope or API response missing one of the required permissions. Select **Sign in with Dropbox…** again and approve access |
| `dropbox_folder_unavailable`, `dropbox_folder_exists`, `dropbox_folder_check_failed` | optional `folderPath`, `httpStatus`, `reason` | The configured subfolder no longer exists inside the App folder, a folder with that name already exists, or folder access could not be checked. Choose **App folder (/Apps/put.gd)**, pick another subfolder, or select **New folder…** |
| `dropbox_quota_exceeded` | optional `httpStatus`, `reason` | Your Dropbox account does not have enough free space for this upload. Free space in Dropbox and retry |
| `dropbox_share_failed`, `dropbox_share_policy_restricted`, `dropbox_share_ambiguous`, `dropbox_share_revoke_failed`, `dropbox_share_unknown`, `dropbox_link_unreachable` | optional `httpStatus`, `reason` | Dropbox refused to create, verify, or revoke the public share link (for example team policy disallows public links), returned multiple ambiguous public links, or the test share link was not reachable anonymously. Check sharing settings in Dropbox or switch Links to **Keep private (upload only)** |
| `dropbox_not_found` | optional `httpStatus`, `reason` | Dropbox reported `path_lookup/not_found` for the file. Check Dropbox before removing the entry from History |
| `dropbox_file_changed`, `remote_changed` (Dropbox) | none | The file's `rev`, `size`, or `content_hash` changed in Dropbox since upload (or Dropbox's atomic `parent_rev` check rejected deletion), so put.gd did not modify its share link or delete it |
| `dropbox_permission_denied`, `dropbox_rate_limited`, `dropbox_account_failed`, `dropbox_list_failed`, `dropbox_create_folder_failed`, `dropbox_name_check_failed`, `dropbox_name_invalid`, `dropbox_upload_failed`, `dropbox_upload_stalled`, `dropbox_checksum_mismatch`, `dropbox_stat_failed`, `dropbox_reconcile_failed`, `dropbox_delete_failed`, `dropbox_cleanup_failed`, `dropbox_failed` | optional `httpStatus`, `reason` (plus optional `grantRevoked`, `sharedGrantPreserved` on `dropbox_account_failed` or another mapped error when post-exchange account lookup fails: `grantRevoked: false` with `sharedGrantPreserved: true` means revocation was intentionally skipped to protect a saved, shared, or unreadable-keychain grant; `grantRevoked: false` alone means revocation could not be confirmed) | Dropbox refused permission, rate-limited (`429`), reported a content-hash mismatch, or returned an error for that operation. Wait and retry, or re-run **Test upload and link** (**Test upload** in private mode) |
| `dropbox_token_exchange_failed`, `dropbox_missing_refresh_token`, `dropbox_token_refresh_failed` | optional `httpStatus`, `reason` (plus optional `grantRevoked`, `sharedGrantPreserved` on `dropbox_missing_refresh_token`, with the same preservation vs. unconfirmed-revocation semantics above) | Dropbox rejected the authorization code exchange, omitted a refresh token on initial sign-in, or refused to refresh the access token (for example after access was revoked). Select **Sign in with Dropbox…** in Destinations to reconnect |
| `dropbox_signout_busy`, `dropbox_signout_detach_failed`, `dropbox_revoke_failed` | optional `httpStatus`, `reason` | A Dropbox token refresh was still in progress when sign-out's wait timed out, detaching a shared keychain reference failed, or remote token revocation failed. Wait a moment and retry **Sign out**, or remove put.gd under Dropbox **Settings → Connected apps** |
| `dropbox_settings_invalid` | optional `field` | One or more Dropbox settings failed validation (for example an unsupported `apiUrl`, invalid `folderPath`, or out-of-range timeout). Review the Dropbox settings in Destinations |
| `dropbox_client_required`, `credential_invalid` | none | Official builds have a built-in App key, so this appears only on builds without one or when you entered your own. No Dropbox App key is available, or the entered App key is invalid. Enter a public-client App key from the Dropbox App Console (App folder access, no app secret) under Credentials |
| `dropbox_transport_unknown`, `dropbox_protocol` | optional `httpStatus`, `reason` | `putgd-dropbox-worker` couldn't start, lost connection, timed out, or received an unexpected response. Check your network and retry to reconcile before sending again |
| `dropbox_not_selected` | none | `ui.dropboxDestination` ran without a Dropbox destination selected in Destinations (select one or pass `profileId`) |

## Uguu

These come from the Uguu destination (`uguu`, a self-hosted nokonoko/Uguu server; [uguu.md](uguu.md)). Messages name the server by its host and quote the server's own short, plain-text answer.

| Code | `details` | User action |
|---|---|---|
| `uguu_settings_invalid` | optional `field` (`server`, `allowInsecureHttp`, `connectTimeoutMs`, `requestTimeoutMs`) | The server address is missing, isn't a base `https://` address, or is plain `http://` to another computer without **Allow plain HTTP**. Enter the address you open your Uguu site at |
| `uguu_connect_failed`, `uguu_upload_interrupted` | `transport`; `requestStage` on an upload | The server couldn't be reached (by **Test connection** or an upload), or an upload's connection ended before the whole file was sent; nothing was stored. Check the address and network, then test again or select **Retry upload** |
| `uguu_not_detected` | `httpStatus` | **Test connection** reached the address, but its `upload.php` answered with something other than Uguu's `400` "No input file(s)", a redirect (`uguu_redirected`) or a server error (`uguu_server_error`). Check the address (an install in a subfolder needs that folder) |
| `uguu_redirected` | `httpStatus`, optional `requestStage` | The server answered with a redirect, which put.gd never follows. Enter the address uploads should go to, for example with `https://`. From **Test connection**, nothing was uploaded. During an upload, a redirect before the whole file was sent stored nothing (the upload failed); one after it leaves the outcome unknown, so the file may be on the server and **Retry upload** may leave a second copy |
| `uguu_type_refused` | `httpStatus`, `requestStage` | The server refuses this type of file (`415`, its `FILTER_EXTENSIONS` or `FILTER_MIME`). Upload it to another destination |
| `uguu_too_large` | `httpStatus`, `requestStage` | The file is over the server's size limit (`413`). Upload it elsewhere, or ask the server's owner to raise the limit |
| `uguu_rate_limited` | `httpStatus`, `requestStage` | The server is limiting uploads. Wait, then **Retry upload** |
| `uguu_request_refused`, `uguu_server_error` | `httpStatus`; `requestStage` on an upload | The server refused the request or failed to handle it; the message quotes why. From **Test connection**, `uguu_server_error` is any `5xx` answer from `upload.php` |
| `uguu_outcome_unknown` | optional `requestStage`, `httpStatus`, `transport`, `reason` | From an upload: it may have reached the server, and no answer established whether the file was stored. The reply was lost or cut off, a gateway gave up (`408`, `502`, `504`), the server answered with a `5xx` other than Uguu's rate limit after the whole file was sent (even in Uguu's own JSON, which it also uses after storing a file), or `putgd-uguu-worker` didn't take the request, stopped responding or exited. The file may be on the server. put.gd can't check: **Retry upload** sends it again and may leave a second copy. From **Test connection**, which uploads nothing, it means the helper didn't answer; test again |
| `uguu_response_unusable` | `requestStage`, `httpStatus`, `replyBytes` | The server answered, but not with a link put.gd trusts (another domain than the server's own host or a subdomain of it, more than one file, a different size). Nothing from the reply was kept; the file may be on the server |
| `delete_unsupported`, `unsupported_capability` (Uguu) | none | Uguu has no deletion request. Delete the file on the server, or let the server's expiry remove it |
| `uguu_worker_start` | `reason` | `putgd-uguu-worker` didn't start. The message says whether trying again helps (the system was short of resources) or put.gd needs reinstalling |
| `uguu_protocol` | none | `putgd-uguu-worker` got a request it doesn't support, or sent an invalid, unreadable or oversized reply. If it happened during an upload, the file may already be on the server: check your links before **Retry upload**, which may leave a second copy. Reinstall put.gd if it persists |
| `uguu_failed` | none | The upload failed without a more specific reason. Select **Retry upload** |
| `uguu_not_selected` | none | `ui.uguuDestination` ran without an Uguu destination selected in Destinations (select one or pass `profileId`) |

## Google Drive

These come from the Google Drive destination (`google-drive`, #2346; [google-drive.md](google-drive.md)).

| Code | `details` | User action |
|---|---|---|
| `gdrive_auth_failed`, `credential_setup_required` | optional `httpStatus`; `reason: "binding"` when account, OAuth client, or API origin differs | The stored OAuth session is missing, expired, revoked, or belongs to a different Google account, OAuth client, or API endpoint. Select **Sign in with Google…** (or **Sign in again…**) in Destinations |
| `gdrive_signin_cancelled`, `gdrive_signin_denied`, `gdrive_signin_timeout`, `gdrive_signin_failed`, `gdrive_scope_missing` | optional `grantRevoked`, `sharedGrantPreserved` (on cancel after exchange) | Browser OAuth2 sign-in was cancelled, denied in Google's consent screen, timed out, returned an error, or Google returned a nonempty scope missing `drive.file`. Select **Sign in with Google…** again and allow Google Drive file access |
| `gdrive_folder_required`, `gdrive_folder_unavailable` | optional `folderId` | No upload folder is selected, or the configured folder was deleted, trashed, or is no longer accessible to put.gd. Choose **My Drive (root)**, pick another folder, or select **New folder…** |
| `gdrive_folder_shared` | optional `folderId`, `permissionType` | Private uploads (`Keep private`) cannot upload into a non-root Google Drive folder that has an `anyone` or `domain` sharing permission (if folder permissions cannot be listed, the permission-listing error such as `gdrive_share_failed` is returned instead). Choose a private folder, select **My Drive (root)**, or switch Links to **Create a share link** |
| `gdrive_share_failed`, `gdrive_share_ambiguous`, `gdrive_share_changed`, `gdrive_share_revoke_failed`, `gdrive_link_unreachable` | optional `httpStatus` | Google Drive refused to create, verify, or revoke the `anyone`/`reader` share permission, another public permission still applies to the file, or the test share link wasn't reachable anonymously. Check sharing in Google Drive or switch to **Keep private (upload only)** |
| `gdrive_not_found` | optional `httpStatus` | Google Drive returned HTTP 404, which under `drive.file` can mean either the file was deleted or put.gd lost access to an existing file. Check Google Drive before removing the entry from History |
| `gdrive_file_changed`, `remote_changed` (Google Drive) | none | The file's content (`size`, `md5Checksum`, or `headRevisionId`) or `putgd_publication_id` changed in Google Drive since upload, so put.gd did not modify its share link or delete it |
| `gdrive_permission_denied`, `gdrive_rate_limited`, `gdrive_upload_failed`, `gdrive_stat_failed`, `gdrive_delete_failed`, `gdrive_list_failed`, `gdrive_create_folder_failed`, `gdrive_folder_check_failed` | optional `httpStatus` | Google Drive refused permission, rate-limited (429), or returned an error for that operation. Wait and retry, or re-run **Test upload and link** (**Test upload** in private mode) |
| `gdrive_token_exchange_failed`, `gdrive_missing_refresh_token`, `gdrive_token_refresh_failed` | optional `httpStatus` | Google rejected the authorization code exchange, omitted a refresh token on initial sign-in, or refused to refresh the access token (for example after access was revoked). Select **Sign in with Google…** in Destinations to reconnect |
| `gdrive_signout_busy` | none | A Google Drive token refresh was still in progress when sign-out's wait timed out, so put.gd did not revoke or clear credentials. Wait a moment and select **Sign out** again |
| `gdrive_settings_invalid` | none | One or more Google Drive settings failed validation (for example an unsupported `apiUrl`, invalid `folderId`, or out-of-range timeout). Review the Google Drive settings in Destinations |
| `gdrive_client_required`, `credential_invalid` | none | Official builds have a built-in OAuth client, so this appears only on builds without one or when you entered your own. No Google OAuth Desktop client is available, or the pasted/imported JSON isn't a valid Desktop app (`"installed"`) OAuth client (web and Service Account JSONs are rejected). Import a Desktop app OAuth client JSON from Google Cloud Console under Credentials |
| `gdrive_worker_start`, `gdrive_transport_unknown`, `gdrive_protocol` | optional `reason` | `putgd-gdrive-worker` couldn't start, lost connection, timed out, or received an unexpected response. Check your network and retry to reconcile before sending again |
| `gdrive_not_selected` | none | `ui.gdriveDestination` ran without a Google Drive destination selected in Destinations (select one or pass `profileId`), or `ui.fileDialog` `open` for `gdriveClient` ran without a Google Drive destination currently shown and its **Import JSON file…** button visible (on a built-in-client build, expand **Use your own OAuth client** first) |

## Catbox and Litterbox

These come from the Catbox and Litterbox destinations (`catbox`, `litterbox`;
[catbox.md](catbox.md)). A file over the host's limit or of a type it refuses never starts a
request: that is `destination_object_too_large` or `destination_type_unsupported`
([below](#destination-limits)).

| Code | `details` | User action |
|---|---|---|
| `catbox_connect_failed` | optional `requestStage`, `transport`, `httpStatus` | put.gd couldn't reach the host, so the upload or deletion didn't start, or Test connection failed. Check your network and select **Retry upload** or **Retry deletion** |
| `catbox_upload_interrupted` | `requestStage`, `transport` | The connection ended before the whole file was sent, so nothing was stored. Select **Retry upload** when the host is reachable |
| `catbox_outcome_unknown` | optional `requestStage`, `httpStatus`, `transport`, `reason` | The request was sent, but no complete reply came back (a lost or cut-off reply, a timeout, a redirect, a 408, 502 or 504, or a 5xx after the whole file was sent), the host answered a deletion without confirming it ("Files successfully deleted."), or the helper stopped first. When the helper stopped, `details` is empty or has only `reason`. The file may already be on the host, or still be there after a deletion, and put.gd can't check. **Retry upload** sends it again and may leave a second copy. For a deletion, select **Retry deletion** |
| `catbox_response_unusable` | `requestStage`, `httpStatus`, `replyBytes` | The host answered the upload, but not with one link on its own file domain, or the link repeated the userhash. The upload's status is unknown and nothing from the reply is recorded or copied. **Retry upload** may leave a second copy |
| `catbox_too_large` | `requestStage`, `httpStatus` | The host refused the file as too large (HTTP 413). Choose another destination |
| `catbox_rate_limited` | `requestStage`, `httpStatus` | The host is limiting requests (HTTP 429). Wait, then retry |
| `catbox_server_error` | `requestStage` or none, `httpStatus` | The host failed to handle the request (HTTP 5xx) before it had the whole file, or Test connection got a 5xx. Try again later |
| `catbox_request_refused` | `requestStage`, `httpStatus` | The host refused the request with another 4xx status. Its reply is quoted when it is short plain text. A refused deletion (401, 403 or 412) asks you to check that the userhash in Destinations is the one the file was uploaded with |
| `credential_setup_required` (Catbox) | none | The destination uploads with your userhash, which is locked or missing, or a deletion needs it. put.gd never falls back to an anonymous upload. Unlock saved credentials, or enter the userhash and select **Save to keychain** or **Use for this session**, or choose **Anonymous** under **Uploads** |
| `credential_invalid` (Catbox) | none | The userhash isn't letters and digits only (8 to 128 of them), or a credential was sent for Litterbox, which keeps none. Copy the userhash again from your Catbox account page |
| `delete_unsupported` (Catbox, Litterbox) | none | The file was uploaded to Catbox anonymously, or to Litterbox, so it can't be deleted. History says why, and for Litterbox when the file expires |
| `diagnostics_destination_unsuitable` | `profileId` | put.gd doesn't send a diagnostics package to an anonymous Catbox destination, because it couldn't be deleted. Choose another destination, or switch this one to uploads with your userhash |
| `catbox_worker_start`, `catbox_protocol`, `catbox_checkpoint_timeout`, `catbox_failed` | optional `reason` | `putgd-catbox-worker` couldn't start, sent a reply put.gd couldn't use, or failed in another way. Reinstall put.gd if the helper can't start |
| `catbox_not_selected` | none | `ui.catboxDestination` ran without a Catbox or Litterbox destination selected in Destinations (select one or pass `profileId`) |

## Imgur

These come from the Imgur destination (`imgur`, [imgur.md](imgur.md)). A file of a type Imgur
doesn't take, or over its limit, never starts a browser: that is `destination_type_unsupported`
or `destination_object_too_large` ([below](#destination-limits)). put.gd's messages never quote
Imgur's own reply text.

| Code | `details` | User action |
|---|---|---|
| `imgur_challenge` | none | Imgur wanted to check that a person is uploading, and put.gd's window for it closed before that was done. Nothing was uploaded. Upload again and complete the check in the window put.gd opens |
| `imgur_sign_in_required` | none | The destination uploads to your account but its profile isn't signed in, or the sign-in window closed first, or (anonymous) the image is over 20 MB, which Imgur takes only from an account. Sign in, choose **Signed in**, or upload a smaller image |
| `imgur_rate_limited` | `httpStatus`, `requestStage` | Imgur is limiting uploads from your network. Wait a while, then try again |
| `imgur_upload_refused` | `httpStatus`, `requestStage` | Imgur refused the upload (another 4xx). Nothing was stored |
| `imgur_unavailable_region` | none | Imgur isn't available where you are. Choose another destination |
| `imgur_outcome_unknown` | optional `httpStatus` | The image was handed to Imgur, then the browser closed or Imgur didn't answer, so it may already be there; or a deletion went unanswered. Check your links. **Retry upload** may leave a second copy; **Retry deletion** asks again |
| `imgur_album_left` | none | The image is deleted, its empty album isn't yet. **Retry deletion** deletes the album alone |
| `imgur_delete_refused` | `httpStatus` | Imgur refused the deletion (HTTP 403). **Retry deletion**, or delete it on imgur.com |
| `imgur_layout_changed` | none | Imgur's upload page didn't work the way put.gd expects, or its answer wasn't a link put.gd trusts. Imgur may have changed it; put.gd needs an update. If the image may be on Imgur, the status is unknown |
| `imgur_browser_missing` | optional `handoff` (upload failures only) | No browser put.gd can drive is installed, the one set in **Destinations → Imgur** is gone, or the program set there is a Flatpak browser put.gd doesn't drive, or one without network access. When an upload hits this error, put.gd opens imgur.com/upload in your default browser and, when it can, copies the image. Install Chromium, Chrome, Brave, Edge, Vivaldi or Firefox from your distribution, as a Snap or from Flathub, or choose another browser in the Imgur panel |
| `imgur_handoff_not_copied` | none | put.gd opened imgur.com/upload for that handoff but couldn't copy the image. Open it from History, or drag the file into the page |
| `imgur_browser_profile_busy` | none | Another window is using put.gd's Imgur profile, or the browser didn't answer because of one. Close it, or wait for the other upload, then try again |
| `imgur_browser_profile_denied` | none | put.gd couldn't make the private folder or profile the browser needs, or couldn't put the copy of the file it hands the browser in that folder. From **Sign out**: a sign-in folder is a link to another place, which put.gd never deletes through (the message names it; delete it yourself, then select **Sign out** again), or a folder couldn't be deleted (close any browser window using it, then select **Sign out** again) |
| `imgur_browser_failed`, `imgur_browser_closed`, `imgur_browser_timeout` | optional `step`, `bidi` | The browser didn't start safely, refused a step, closed, or stopped answering. Try again |
| `imgur_unreachable` | none | The browser couldn't open Imgur. Check your network |
| `imgur_worker_start`, `imgur_protocol`, `imgur_failed` | optional `reason` | `putgd-imgur-worker` couldn't start, sent a reply put.gd couldn't use, or failed in another way. Reinstall put.gd if the helper can't start |

## Destination limits

A destination can refuse files over a size, or files of some types (Catbox and Litterbox
refuse `.exe`, `.scr`, `.cpl`, `.doc*` and `.jar`). put.gd checks every file against those
rules before anything is copied or sent: in **Upload files…** and **Upload with put.gd**, when a
capture is queued, in the recording review and editor before **Upload**, and again with the
exact file before it is uploaded. **Retry upload** checks them again before it sends anything.

An [encrypted](#encrypted-links) upload is checked by what it sends: a `.html` page, and over
64 MB a `.bin` data file beside it. Before anything is encrypted the check uses their largest
sizes, and after encrypting it checks them again by their exact sizes. Those checks say so in
the message ("Encrypted, this file uploads as a page of up to 79 KB. Backup accepts files up to
50 KB.", "Backup doesn't accept .html files, and encrypted, this file uploads as a .html page."),
and the destinations named take the file encrypted. A single file's refusal has
`details.encrypted` true; an **Upload files…** selection keeps only each file's `{path, code,
message}`. The last check, made just before the page or data file is sent (for example after
**Retry upload** found an uncertain upload missing), judges it as an ordinary file under its own
random name, in the ordinary words and without other destinations.

| Code | `details` | User action |
|---|---|---|
| `destination_object_too_large` | A refused file or recording: `bytes`, `maximumObjectBytes`, optional `alternatives`, `itemIndex`, `estimated`, `export`. A refused **Upload files…** selection: `files`, optional `alternatives` (below) | The file is over the destination's limit. The message names the size and the limit ("This file is 287 MB. Catbox accepts files up to 200 MB."), and a type with its own lower limit is named (".gif files"). Encrypted, it names the page or data file instead: "Encrypted, this file uploads as a page of up to 79 KB." before encrypting, "Encrypted, this file uploads as a 73 KB page." after, "Encrypted, this file uploads as a … page, with its data in a file beside it." or "Encrypted, this file's data uploads beside its page as a file of up to …" (a split upload's page or data file), then the destination's limit. Trim or crop it, or choose one of the destinations the message names |
| `destination_type_unsupported` | A refused file or recording: `extension`, optional `alternatives`, `itemIndex`. A refused **Upload files…** selection: `files`, optional `alternatives` (below). From a destination that takes only some types: the details of a [rule refusal](#uploads-an-image-host-doesnt-take) | The destination never takes files with this extension ("Catbox doesn't accept .exe files."). Encrypted, the extension is the page's or the data file's: "Backup doesn't accept .html files, and encrypted, this file uploads as a .html page." or "Backup doesn't accept .bin files, and encrypted, a file over 64 MB uploads its data as a .bin file beside its page." Choose another destination or format, or turn off **Encrypt** |
| `destination_unavailable` | `profileId` or none | `recording.upload` or the review's destination switcher (`recording.review` `destination`) named a saved destination that can't take this upload at all: it can't take encrypted uploads (turn off **Encrypt**), it has no private uploads, its settings aren't valid, or this capture isn't set to upload. The message says which. `editor.destination` answers every refusal with this code and the reason, a size or type included |
| `profile_not_found` | `profileId` | `recording.upload` named a destination that isn't saved, or `recording.review` `destination` named one its switcher doesn't offer |

`details.alternatives` lists up to 10 saved destinations, in the Destinations tab's order, that would take
this upload's sharing and Encrypt choice and every file put.gd checked (in a selection of more
than 10,000 files, such as a large folder, the first 10,000): `[{profileId, label}]`. For an
encrypted file over 64 MB they are only destinations whose links can serve its page with the data
file beside it (a folder, judged before it is zipped by the most its zip could take, isn't held to this).
For an **Upload files…** selection that means every file in it, the ones the first destination
accepted included. The message names up to three ("You can upload it to Backup S3, Litterbox,
Team WebDAV or another saved destination instead.").

In a selection of several files (**Upload files…**, **Upload with put.gd** or a copied file
list), a file over the destination's own size limit or over **Largest file** doesn't stop the
others. It is left out, the rest upload, and the notice names it once, titled **4 of 5 files
uploaded**: "big.mov is 3.1 GB and Files accepts files up to 2 GB, so it wasn't sent." (several:
"2 of these 5 files are too large for Files (up to 2 GB), so they weren't sent."). History's
note on the upload says the same. `upload.files` answers with the usual `operationId` and a
`skipped` list, `[{path, code, message, bytes, maximumObjectBytes}]`, and the operation has
`request.skipped`, `request.selected` and `request.leftOut`. `putgd-cli upload` exits 0 for such
a partial batch. The whole selection is still refused when every file is too large, when any
other problem refuses it, or when the destination named for other uploads refuses a file for its
size ([image hosts](#uploads-an-image-host-doesnt-take)).

There are two kinds of refusal. A refused **Upload files…** or **Upload with put.gd**
selection (`upload.files`) lists each refused file in `details.files` (at most 200) as
`[{path, code, message}]`, beside the optional `alternatives`. It keeps
`destination_object_too_large` or `destination_type_unsupported` as its code only when every
refused file has that one code, and otherwise is `files_rejected`. A single refused file, such as
a capture or a recording, has the file's own details instead: `bytes` and `maximumObjectBytes`
for a size, `extension` for a type, and the optional `alternatives`. A recording whose exported file is refused keeps the export
(`details.export` has its `bytes`, `revision`, `config` and `encrypt`, the refused request's Encrypt choice, which the review shows when it opens again where its toggle can show it), and an upload to one of the
alternatives at the same revision sends it without exporting again. Try again isn't offered for
these refusals, because the same destination refuses the file again.

**Retry upload** (`operation.retry`) answers a file the destination's rules refuse with the same
code before it sends anything: "Retry didn't start. notes.txt: Backup doesn't accept .txt files.
You can upload it to Team bucket instead.", with `details.itemId`. A file that was already
encrypted is judged by the page and data file encrypting wrote. An album's refusal names no other
destination; **Edit album** chooses where it goes. When an upload's outcome isn't known, Retry
starts anyway and reconciles it first. Whatever it would then send meets the rules, and a refused
file sends nothing: it fails, or stays unknown with this code when put.gd can't tell whether its
first copy arrived (a destination that names its own files, or an unfinished multipart upload put.gd recorded).

### Uploads an image host doesn't take

A destination that takes only some file types, such as Imgur or a custom uploader
set to take **Images** only, can send everything else to another saved destination: its
**Other uploads** setting in **Destinations → Imgur** (`profiles[].otherUploads`, default
**Don't upload**). This works the same from every place an upload starts: a capture hotkey,
**Upload clipboard**, **Upload files…**, **Upload with put.gd**, a recording's **Upload**,
`putgd-cli` and agents.

- **With a destination chosen,** whatever the image host refuses for its type (copied text,
  other files, video recordings, and encrypted links or albums it can't make) goes to that
  destination without asking. A mixed selection splits, a copied file list too: the images go
  to the image host, the rest to the other destination. A copied folder that isn't uploaded as
  a .zip is the exception: the copied list is refused as a whole, as before, and nothing of it
  uploads. A file that is too large for the image
  host never goes elsewhere. When the other destination refuses something itself (its type, its
  size, an encrypted link or an album), the whole request doesn't start, and the notice gives
  that destination's own reason.
- **With Don't upload,** a request holding anything the image host refuses, or copied text,
  uploads nothing. It is refused as a whole before anything is sent.

These are **rule refusals**, not failures: the notification has normal urgency and no
**Save diagnostics**, the tray shows no failure badge, and the request isn't listed under
**Failed uploads**. Its title is **Upload didn't start**, and there is one notice per request.
Where choosing another destination can fix it, the notice has a **Choose what happens** button
(clicking the notice does the same). It opens **Destinations → Imgur** with its Other uploads
**Go to** box focused, or Destinations alone if Imgur has been removed since. It never uploads
or repeats the request. The body ends with the same step, for desktops that show no buttons:

| What happened | Body |
| --- | --- |
| Don't upload, every file refused, one type | "Imgur doesn't accept .txt files. Choose where other uploads go in Destinations → Imgur, then upload again." ("files without an extension" when they have none) |
| Don't upload, copied text | "Imgur doesn't accept copied text. Choose where …" |
| Don't upload, Imgur takes some of the files | "Imgur doesn't accept 1 of these 5 files (payload.txt). Choose where …" (two names, then "and 1 more") |
| Don't upload, every file refused, several types | "Imgur doesn't accept these 2 files (payload.txt and notes.zip). Choose where …" |
| Don't upload, encrypted link or album | "Imgur can't make encrypted links." or "Imgur can't show albums.", then the step |
| The other destination refuses the type | "Neither Imgur nor Files accepts .zip files." (or "copied text", "2 of these 5 files (…)"), then the step |
| The other destination refuses the size | "notes.zip is 230 MB and Files accepts files up to 100 MB." or "2 of these 5 files are too large for Files (up to 100 MB).", then the step |
| The other destination can't make it | "Neither Imgur nor Files can make encrypted links." or "… can show albums.", then the step |
| The other destination can't take uploads | "Files can't take uploads right now. Check it in Destinations → Files." ("… Check it in Destinations." when it has no name) |

A file too large for the image host itself keeps its usual explanation ("This file is 30 MB.
Imgur accepts files up to 20 MB."), under the same title, with no button: choosing another
destination for other uploads wouldn't help it. When no notification server answers, put.gd
shows the same words in a dialog, "Upload didn't start — put.gd", with **Choose what happens**
and **Close**. The main window's **Upload files…** always uses that dialog.

A private upload to an image host that can't upload privately goes to the other destination
when that one can, and otherwise doesn't start: "Imgur doesn't support private uploads. Change
Sharing or Destination in Settings → Save & share." (`unsupported_capability`), or "Neither Imgur
nor Files supports private uploads. …". Other uploads can't fix a Sharing choice, so this notice
has no button.

When the request did start, one notification covers every part of it, after the last part ends:

| What happened | Title and body |
| --- | --- |
| Split, all uploaded | **Upload complete**: "3 files uploaded to Imgur and 1 to Files. 4 links copied to clipboard." |
| Everything went to the other destination | **Upload complete**: "Uploaded to Files because Imgur doesn't accept .txt files. Link copied to clipboard. Click to open in browser." Several files: "2 files uploaded to Files because Imgur doesn't accept them." Encrypted: "Uploaded to Files because Imgur can't make encrypted links." Album: "Album uploaded to Files because Imgur can't show albums." |
| A part was refused by a rule, cancelled or skipped | **N of M uploaded**, M counting files across the whole request (when every part was refused: **Upload didn't start** with **Choose what happens**), with normal urgency and no **Save diagnostics**: "1 file uploaded to Files. photo.png: This file is 30 MB. Pics accepts files up to 20 MB. Link copied to clipboard." A cancelled part says "1 file for Pics was cancelled." or "3 files for Pics were cancelled.", and a skipped one "1 file for Files was skipped because its name already exists there." or "3 files for Files were skipped because their names already exist there." |
| A part failed, its outcome is unknown, it was interrupted, or it lost its share link or local copy | **Finished with errors**: each part in its own words, such as "3 files uploaded to Imgur. payload.txt couldn't upload to Files (access denied).", "Upload status unknown for payload.txt on Files. Check History before retrying." or "The upload to Files was interrupted." After what a part uploaded: "Its share link couldn't be created or confirmed. Check it in History." ("3 share links couldn't be created or confirmed. Check them in History.") or "Its local copy couldn't be saved." ("3 local copies couldn't be saved."). A part that uploaded nothing names its destination: "The local copy for Files couldn't be saved." ("3 local copies for Files couldn't be saved."). Then the copy sentence. **Save diagnostics for this upload** is offered for a real failure |

The copy sentence follows what was copied. Each part's links join one clipboard copy, so
**Copy all links as a list** holds them all. When each link was copied as it finished, the
notice says so: "1 file uploaded to Pics and 1 to Files. 2 links copied to clipboard. Each link
was copied as it finished; the clipboard has the last one." When only some were: "2 of 4 links
copied to clipboard one at a time. Copy the rest from History." The same words are used for any
upload with more than one link copied as it finished, with "copied as Markdown" or "copied as
HTML" for those link formats and "Send the passphrase separately." after encrypted links.

In History, what went to the other destination is an ordinary row on that destination, and its
details say why: "Destination changed to Files because Imgur doesn't accept .txt files." ("these
files" for several types, "copied text", "can't make encrypted links", "can't show albums",
"doesn't support private uploads"). The row's own state says whether the upload worked. A
refused **Upload clipboard** request leaves a row titled "Copied text", "Copied file" or
"Copied files" with the state "Didn't start" and the cause ("Imgur doesn't accept copied
text."). It isn't a failure: it has no **Retry** and no **Save diagnostics**, and while the
image host is still saved its details offer **Choose what happens**. A refused **Upload files…**
or **Upload with put.gd** selection leaves the same kind of row, titled "Selected file" or
"Selected files" ([refusals before sending](#refusals-before-sending)).

For agents the codes stay the same: `destination_type_unsupported`,
`destination_object_too_large`, `files_rejected` when the refusals differ, the
[encrypted link](#encrypted-links) codes for an encrypted link, `page_unavailable` for an album,
`unsupported_capability` for private sharing and `destination_unavailable` for a destination
that can't take uploads. `error.message` is the notification's body. A rule refusal's `details`
has `ruleRefusal` `true`, `fixIn` `"otherUploads"` where Other uploads can fix it, `profileId`
(the image host), `otherUploads` (the other destination's ID, or `null`), `refusedBy` (the
destination whose rule refused), `cause` (the body without the last step), and optionally `files` and `alternatives`. A
refusal that covers several files lists each in `files` as `{name, code, refusedBy}`, at most
200. A single file's refusal keeps that file's own details instead, and a private-sharing
refusal has neither. `alternatives` lists the saved destinations that would take every refused
file, as data only; the notice doesn't name them. A refused
**Upload clipboard** request also has `copied` `{kind, count}`. A split request answers with
every part's ID in `operations`, and each part that went to the other destination has the
History note. Follow each one with `operation.inspect`.

### Refusals before sending

The same calm treatment covers every upload refused before anything was sent because of what
you chose or a limit, on any destination. It doesn't count as a failure: the title is **Upload
didn't start**, with normal urgency, no **Save diagnostics**, no tray failure badge and nothing
in **Failed uploads**:

- **Upload clipboard** with a copied file that was moved or deleted since you copied it
  (`source_missing`): "deleted-report.txt was moved or deleted after it was copied. Copy it
  again from where it is now."
- An empty clipboard, or one holding nothing put.gd uploads (`source_unsupported`), and empty
  copied text (`source_empty`).
- Copied text, an image or a file over a limit (`input_excessive`). The message usually names
  the limit, such as **Clipboard text limit**, **Largest file** or **Files in a batch**, though
  some read only "Clipboard text exceeds the size limit." or "Too many files". These limits are
  under Settings → Advanced → Resource limits.
- A file the destination's own rules refuse (`destination_object_too_large`,
  `destination_type_unsupported`), and too little disk space to queue it
  (`disk_space_insufficient`).
- An **Upload files…** or **Upload with put.gd** selection refused for any of these, or for a
  selected file that's gone: "old-invoice.pdf was moved or deleted. Select it again from where it
  is now." A file on a network share whose connection is gone keeps the file manager entry's own
  notice, which says to reconnect the share.

A screen capture over the image size limits, a file that can't be read and anything that
failed after the upload started are still failures.

History keeps every such request as a muted row whose state is **Didn't start**, with the
reason and no **Retry**: "Copied text", "Copied file", "Copied files" or "Copied image" for
**Upload clipboard** when put.gd read the clipboard successfully and then refused what it held
("Clipboard capture" when reading the clipboard itself was refused: an empty clipboard, one it
couldn't read, or one over a limit it checks while reading, such as too many copied files),
"Selected file" or "Selected files" for a selection. These rows count
toward **All items** and the day's count like every other row. For agents the error keeps its
code, with `details.ruleRefusal` `true` and `details.cause`; a refused selection's error also
names its History row in `details.operationId` once that row is saved.

## Encrypted links

These come from [encrypted links](../design/encrypted-links.md). When an upload was to be encrypted and
can't be, the file is never uploaded unencrypted. Most of these fail the item before anything is
sent. `encrypt_name_taken` can also come after the data file's upload was sent, when the
destination refuses it because the name is taken. **Retry upload** tries again once the cause
is fixed. **Retry upload** keeps the upload
encrypted, so a file too large to encrypt fails the same way again. To upload it as an ordinary
link, turn off **Encrypt** and upload it again.

| Code | `details` | Message and user action |
|---|---|---|
| `encrypt_check_required` | none | The destination hasn't passed Test upload and link's encrypted-page check for the settings this upload used, and the message names the destination and what to do. Never checked: "Team bucket needs one passed Test upload and link before it can encrypt. It checks that encrypted pages open over https (or over http on this computer). Select it in Destinations → Team bucket." That includes every destination set up before put.gd had encrypted links. Changed since the check: "Team bucket changed after its encrypted-page check. Select Test upload and link in Destinations → Team bucket again." Failed: "Team bucket didn't pass the encrypted-page check: … Fix that, then select Test upload and link in Destinations → Team bucket.", with the check's reason in place of …, such as "The destination serves .html files as text/plain, so browsers won't open put.gd's encrypted links or albums.", "The destination makes browsers download .html files instead of opening them.", "The test page's link answered HTTP 403.", "The destination changed the test page's bytes, so put.gd's encrypted links and albums can't open there.", "The link address isn't https. On plain http anyone on the network path could replace the page." or "The link ends on a plain http address. On plain http anyone on the network path could replace the page." (the link redirected to a page that isn't https). An upload's message ends "Or turn off Encrypt to upload it as an ordinary link."; `putgd-cli upload --encrypt` and `encrypt: true` from MCP, when only the encrypted-page check stands in the way (the request is otherwise valid and the destination can encrypt), are refused before anything is captured or sent, ending "Or upload it without encryption." Fix the web server or bucket settings and select **Test upload and link**, or upload without encryption. New credentials stored for the destination clear a passed check, so select **Test upload and link** again after changing them |
| `encrypt_unavailable` | `profileId` for the up-front refusals, none per item | This destination type can't serve an encrypted page, and the message says why: Nextcloud share links download HTML files, Proton Drive already encrypts files end to end, an SFTP destination has no **Link address**. A capture that asks to encrypt (the **Capture region (encrypted)** hotkey, or `putgd-cli`/MCP `action.invoke` with `encrypt: true`) on such a destination is refused before anything is captured (#2464): no selector opens, nothing is added to History, and the notice is "Upload didn't start" with the reason, then "Or upload it without encryption." A destination whose provider this build doesn't have gets the same refusal, with "This destination is unavailable." A destination that takes only some types, such as Imgur, isn't refused this way: its encrypted capture goes to its **Other uploads** destination when that one can encrypt, and otherwise gets the image host's own refusal (see [Uploads an image host doesn't take](#uploads-an-image-host-doesnt-take)). Otherwise, on an upload of a capture or a retry, each item is refused before it is encrypted, ending "Turn off Encrypt to upload it." An `upload.files` request that asks to encrypt (**Upload encrypted with put.gd**, `putgd-cli upload --encrypt` or MCP `upload_files` with `encrypt`) is refused before anything is accepted instead, with the destination in `details.profileId`. That includes a destination whose provider this build doesn't have: "This destination is unavailable." (a capture that doesn't ask to encrypt, or a retry, gets `provider_unavailable` for that instead). From the file manager entry, the reason ends "Select Upload with put.gd instead.", or "Turn off Encrypted links for this destination." when that setting would make **Upload with put.gd** encrypt too, and from putgd-cli or MCP it ends "Or upload it without encryption." The file manager entry hides where it can. Turn off **Encrypt** to upload it, or choose another destination |
| `encrypt_needs_link` | `profileId` for the up-front `upload.files` refusal, none per item | "Encrypted files open only from their link, and Sharing is set to Private upload. Change Sharing in Settings → Save & share, or turn off Encrypt to upload it privately." A private upload gets no link, so nobody could open an encrypted file, and put.gd refuses it before encrypting anything. For a capture, this is a guard for a destination that offers both private uploads and encrypted links, and no current destination does: Proton Drive answers `encrypt_unavailable` first, and every other destination refuses the Private upload with `unsupported_capability` before encryption is checked, Nextcloud and SFTP included. Before the upload, the editor's and review's **Encrypt** toggle gives a destination's own reason first where it has one, such as Nextcloud's. An `upload.files` request that asks to encrypt meets this refusal first, before anything is accepted and before the destination's own `unsupported_capability`, with `details.profileId`. A destination that can't encrypt at all gets `encrypt_unavailable` with its own reason instead. From **Upload encrypted with put.gd** it reads "Encrypted files open only from their link, and Sharing is set to Private upload. Change Sharing in Settings → Save & share, or select Upload with put.gd instead." while the destination's **Encrypted links** is off, and "Encrypted files open only from their link, and Sharing is set to Private upload. Change Sharing in Settings → Save & share, or turn off Encrypted links for this destination." while it is on. putgd-cli and MCP get the message above. If you see it, change **Sharing** for that capture in **Settings → Save & share**, or turn off **Encrypt** |
| `page_link_insecure` | none | The upload worked, but the destination answered with a link that isn't https (or http on this computer), so put.gd didn't give out the link. On plain http anyone on the network path could replace the page. For an encrypted link the key is forgotten at once, so what was uploaded can't be opened: "The destination answered with a plain http link, so put.gd didn't give out this encrypted link: on plain http anyone on the network path could replace the page. Its key was forgotten, so what was uploaded can't be opened; Delete removes it. Check the destination's link address, then select Test upload and link in Destinations → Team bucket." An encrypted album gets the same message. A plain album's message says "album" and has no key sentence: it has no key, so its page still opens for anyone who has the address. History shows the item as uploaded with "Link not given out (plain http)", and **Delete from destination** removes it where the destination can delete. A link that an older put.gd recorded this way has its key forgotten when put.gd starts, with "The destination's saved link uses plain http, so put.gd forgot this encrypted link's key: …". A renewed link that isn't safe is refused with this code too, and the saved link stays. Fix the destination's link address (for a custom uploader, the URL in its response) so it is https, then select **Test upload and link** |
| `encrypt_too_large` | none | "This file is too large to encrypt (2 GB limit). Turn off Encrypt to upload it as an ordinary link." Encrypted links hold files up to 2 GB. Nothing was sent. Turn off **Encrypt** and upload the file again |
| `encrypt_split_unavailable` | none for an item's failure; `profileId` from `recording.review` `destination`; `itemId` and optional `alternatives` when Retry is refused before it starts | "Files over 64 MB are encrypted as a page and a data file beside it, which this destination's links can't serve. Turn off Encrypt to upload it as an ordinary link." S3 and R2 with expiring links, B2 with authorized links, Google Cloud Storage with V4 signed links and custom uploaders encrypt files up to 64 MB. Nothing was sent. A Retry gets it too, before it sends the data file, and the recording review's and editor's **Upload to** switchers don't offer such a destination for an encrypted upload over 64 MB: `recording.review` `destination` naming one answers this code with "Encrypted, this recording uploads as a page with a data file beside it, which Backup's links can't serve. Turn off Encrypt or choose another destination." (`editor.destination` says the same of "this image", as `destination_unavailable`). Turn off **Encrypt** and upload the file again, or use a destination with public links |
| `encrypt_passphrase_missing` | none | "This upload's passphrase came with the request and isn't kept, so it can't be encrypted now. Upload the file again with its passphrase." **Retry upload** of an upload whose passphrase came only with its request, such as `putgd-cli upload --passphrase-file`, when a file in it still has to be encrypted. put.gd never stores that passphrase. Files that were already encrypted are sent again as they are. Upload the file again with `--passphrase-file` |
| `encrypt_passphrase_locked` | none | "The Encrypted links passphrase isn't loaded. Unlock it in Destinations, then select Retry upload." The destination is set to **On with a passphrase** and its saved passphrase wasn't read, for example because the keyring was locked at startup. Uploads never unlock the keychain |
| `encrypt_failed` | none | Encryption didn't finish, so the upload didn't start: `putgd-cli` is missing from this installation or didn't start (reinstall put.gd), encryption took over 30 minutes, the encrypted file didn't match what `putgd-cli` reported, or put.gd couldn't make the encrypted file's working copy in its private folder ("Couldn't create the encrypted file's working copy.", or from `putgd-cli` "Couldn't open the file for the encrypted page." or "Couldn't open the file for the encrypted data file."). put.gd only ever deletes working files it made itself. **Cancel** while a file is encrypted ends it `cancelled` with "Upload cancelled before it started. Select Retry upload to try again." Select **Retry upload**, and send a [diagnostics package](../design/diagnostics.md) if it repeats |
| `encrypt_viewer_changed` | none | "This build's encrypted-link viewer doesn't match its pinned hash." This build of put.gd is damaged or was changed. Reinstall it |
| `encrypt_name_taken` | none | "The encrypted link's random data file name is already taken at the destination, so the upload didn't finish." The page names its data file, so put.gd never renames it. Upload the file again, which picks new names |
| `encrypt_data_left` | `dataStatus`, `dataError` | "The encrypted page was deleted, but its data file beside it wasn't. It holds only encrypted data. Select Retry deletion." **Delete from destination** removed the page, but the `.bin` file beside it is still there (`dataStatus` `failed`). The item stays in History until the data file goes, and **Retry deletion** tries it again. When put.gd can't tell whether the `.bin` file was deleted (`dataStatus` `unknown`), the message is "The encrypted page was deleted, but put.gd couldn't confirm whether its data file was deleted. Select Retry deletion to check again.", or "The encrypted page was deleted, but put.gd quit before confirming whether its data file was deleted. Select Retry deletion to check again." when put.gd quit during that delete (`dataError` is then `delete_unknown`). When put.gd quit before it started deleting the `.bin` file, the message is "The encrypted page was deleted, but put.gd quit before it could delete its data file. Select Retry deletion.", or the "quit before confirming" message above when an earlier attempt's result was already unknown. `dataStatus` gives the `.bin` file's recorded status. This failure covers only a `.bin` file put.gd could have deleted. When the destination can't delete the `.bin` file safely, such as a WebDAV file over 256 MB on a server that returns no ETag, the file stays without this failure, and the deletion's confirmation says so first. When the file beside the page changed at the destination, the message is "The encrypted page was deleted. The file beside it changed at the destination, so put.gd left it." (`dataStatus` `changed`), and put.gd doesn't try again. That file may no longer be put.gd's data file: someone may have replaced it. Check what it is before you delete it at the destination |
| `encrypt_passphrase_unset` | none | "Choose On with a passphrase for Encrypted links on this destination first." `setup.storeEncryptPassphrase` or `setup.unlockEncryptPassphrase` for a destination that has no passphrase entry |
| `history_not_encrypted` | none | "This item isn't an encrypted link." Forget key works only on encrypted links |
| `history_busy` | none | "This upload is running, or History is already changing it. Wait a moment, then select Forget key again." Forget key is refused while the upload runs, a **Retry upload** included, or while another History change to it is being written |
| `operation_not_started` | none | **Upload files…** or **Upload with put.gd** split the files between a destination and the one it names for other uploads, and put.gd couldn't record the second part, so neither part started and nothing was uploaded. Upload the files again |
| `operation_busy` (Forget key) | none | "History is changing this upload. Try again in a moment." **Retry upload**, **Retry local save** or copying the result while Forget key writes that upload's record |
| `encrypt_too_late` | `operationId` | "This upload has already started, so Encrypt can't change now." `operation.encrypt` after the edit was submitted or the upload began. Turn **Encrypt** on or off before you select **Upload** |
| `operation_not_found` (`operation.encrypt`) | none | "That operation has finished, or there is none with this ID." The operation has ended, so its Encrypt choice can't change any more, or no operation has that ID, such as a mistyped one |
| `encrypt_unavailable` (`operation.encrypt`) | `operationId` | "Encrypt can change once the editor is open. Select Open in editor, or start the capture with Encrypt on." The sensitive text prompt is still showing. Select **Open in editor** first, or pass `encrypt` with `action.invoke` or `upload.files` to encrypt from the start |
| `recording_state` (`operation.encrypt`) | `operationId` | "Encrypt can change once the recording is in review." while the recording runs, and "Encrypt can't change while an export runs." during an export. Wait for the review window, or for the export to finish. Turning **Encrypt** on where this recording's destination can't encrypt answers `encrypt_unavailable` with the reason first, during an export too |
| `encrypt_unavailable` (recording upload) | none | The destination's reason, then "Upload it without encryption." (or "Encrypted links aren't available for this upload. Upload it without encryption."). **Upload** in recording review with **Encrypt** on, `recording.upload` with `encrypt: true`, or **Try again** of an encrypted recording upload, where this destination can't encrypt it. put.gd refuses it before exporting, so nothing was exported or sent, and the window offers **Upload** again rather than **Try again**. Turn off **Encrypt** and select **Upload** |
| `encrypt_check_required` (recording upload) | none | The destination can encrypt but hasn't passed Test upload and link's encrypted-page check: the destination-named message (see `encrypt_check_required` above), then "Or upload it without encryption." **Upload** in recording review with **Encrypt** on, `recording.upload` with `encrypt: true`, or **Try again** of an encrypted recording upload, where only the encrypted-page check stands in the way. put.gd refuses it before exporting, so nothing was exported or sent, and the window offers **Upload** again rather than **Try again**. Select **Test upload and link** for the destination, then **Upload**, or turn off **Encrypt** and select **Upload** |
| `encrypt_passphrase_locked` (recording upload) | none | "The Encrypted links passphrase isn't loaded. Unlock it in Destinations, then upload again." The same uploads, where the destination asks for its saved passphrase and it isn't loaded. put.gd refuses it before exporting, so nothing was exported or sent, and the window offers **Upload** again. Unlock the passphrase in **Destinations**, then select **Upload** |

`putgd-cli open` answers these on its own, without the resident:

| Code | `details` | Message and user action |
|---|---|---|
| `encrypt_key_missing` | none | "This link is missing its key. Use the full link, including everything after #." |
| `encrypt_passphrase_file` | none | "Couldn't read the passphrase file." or "The passphrase file must hold one line of at most 1 KB." The file given to `--passphrase-file` can't be read, or isn't exactly one line of at most 1 KB after NFC normalization (one final line ending is allowed). `putgd-cli upload` answers it too |
| `encrypt_download_failed` | `httpStatus` and `network`; for the link itself also `url` without its query or fragment | "Couldn't download the link." (with `url`) or "Couldn't download the encrypted file beside the page." (without it) Check the link and your connection. A page whose data file is gone answers this too |
| `encrypt_page_changed` | none | "This page isn't put.gd's encrypted-link viewer, or it was changed." The page differs from put.gd's pinned viewer in any byte outside its data, or is larger than any encrypted page. Nothing was decrypted. Don't open the link in a browser either: someone may have replaced the page |
| `encrypt_damaged` | none | "This link is incomplete or damaged." The key doesn't match, or the encrypted data was changed, cut short or reordered. Nothing is written |
| `encrypt_passphrase_required` | none | "This link needs its passphrase." Run it again with `--passphrase-file` |
| `encrypt_passphrase` | none | "That passphrase doesn't open this link." Check the passphrase with whoever sent the link |
| `encrypt_version` | none | "This encrypted link needs a newer put.gd." The link was encrypted with a newer format. Update put.gd |
| `encrypt_write_failed` | `path` where there is one | A temporary file or the opened file couldn't be written. Check the folder and free space |
| `encrypt_output_exists` | `path` | "A file with that name is already there. Choose another with -o." put.gd never overwrites a file. For an [album](#albums), which opens into a new folder: "Something with that name is already there. Choose a new folder with -o." |

## Albums

These come from [albums](../design/share-as-one-page.md): several History items or images from this
computer shared behind one link ([user guide](user-guide.md#make-an-album)). The session methods, codes
and fields still say `page`. An album is built on this computer before anything is sent, so a refusal
or a build failure sends nothing new. It doesn't prove the destination is empty: an earlier attempt of
the same album, or an upload whose outcome was unknown, may still have left a copy there. A failed
album keeps its items: **Edit album** on its History row opens it again. **Retry upload** sends the
album it already built (the same bytes, but the link is the destination's, so an expiring link or a
custom uploader's address can differ, and a custom uploader may keep a second copy), or builds an
album that was never built when its sensitive text check had finished. `details.index` is 0-based;
the messages count items from 1.

### Sharing an album

`page.share` (the composer's **Share**, `putgd-cli page share`, MCP `share_page`) refuses these
before anything is built or sent. In the composer the window stays open with everything in it, and
the refusal shows above **Share**.

| Code | `details` | Message and user action |
|---|---|---|
| `page_item_unavailable` | `index`, `reason`, `historyId` | An item has no copy left on this computer. "Item 2 (menu.png) has no copy left on this computer. put.gd keeps uploaded files for a limited time unless Keep a local copy is on, and can't download them back." (`reason` `cleaned_up`), "…has no copy left: its local copy moved." (`local_moved`), "…its local copy changed." (`local_changed`), "Item 2 (menu.png) is no longer in History." (`history_removed`), "…has no copy left: the redacted copy the album held is gone." (`covered_gone`), "…has no copy left: its covered copy couldn't be saved, so it can't go in an album. Remove it, or add the item again to cover it again." (`covered_lost`), or, for an image added from this computer, "…has no copy left: put.gd's copy of this image is gone. Add the image again." (`copy_gone`). put.gd never downloads an item back from its destination. Remove the item from the album. To share older items later, turn on **Keep a local copy** |
| `page_item_ineligible` | `index`, `reason`, `historyId` | The item can never go in an album: "Item 2 (Reset a destination) is an album. Albums can't go in an album." (`page`), "…is still uploading. Wait for it to finish." (`running`), or "…has no file." (`no_file`, such as a failed capture). Remove it, or wait for its upload to finish |
| `page_unavailable` | `profileId` | The destination type can never show an album, and the message says why: "Nextcloud share links download HTML files instead of opening them, so an album can't open there.", "Proton Drive share links open in Proton's own viewer, which can't show a put.gd album.", "Albums need a Link address for this destination." (SFTP), or "This destination type can't show put.gd albums." Choose another destination. From `ui.page destination`: "That destination can't show albums, or isn't saved." |
| `page_check_required` | `profileId`, `state` | The destination hasn't passed **Test upload and link**'s check for encrypted links and albums: "Team bucket needs a passed Test upload and link before it can show an album.", or when the check failed, "Team bucket can't show an album: " and the check's reason (see `encrypt_check_required` above for the reasons). Select **Test upload and link** on its page in **Destinations**. A **Retry upload** that meets it says "Team bucket needs a passed Test upload and link before it can show an album. Select Test upload and link in Destinations → Team bucket, then select Retry upload." |
| `page_too_large` | `contentBytes`, `limitBytes`, `over` | "This album holds 71.2 MB, 7.2 MB over the 64 MB limit. Remove an item, or share it on its own." An album holds at most 64 MB, counting its items, captions and the list of names and captions put.gd adds, so a single 64 MB file doesn't fit. `details.over` lists `{index, name, bytes}` of the items that push it over, largest first. Remove items, or share a large one on its own. With `manifestBytes` instead of `over`: "The captions and names are too long for one album. Shorten some captions." (the album's list of names and captions is over 256 KB) |
| `page_draft_conflict` | `revision`, `current` | "The unfinished album changed since it was read. Check it, then share again." From `page.draft set` and `discard`: "The unfinished album changed since it was read. Read it again, then make the change." The unfinished album (the draft) changed after the window or agent read it (another window, History or an agent added, removed or reordered items), or its destination's settings changed. Nothing was shared. `details.current` is the whole current draft, as `page.draft get` answers it. Look at the draft, then select **Share** again. The window says what changed: "The album's destination changed before it was shared. Check it, then select Share again." |
| `page_item_unavailable` (earlier album's copy) | `index`, `reason` (`cleaned_up`) | "Item 3 (clip.webm) has no copy left: the album's copy of it couldn't be read." A row from **Edit as new album** or **Edit album** whose copy in the earlier album's file couldn't be copied, or isn't the bytes that album held. `page.share` refuses it before the share is accepted and before the new album is saved, so there is no failed History row: the window stays open. Remove the item, or add it again from History |
| `page_draft_empty` | none | "The album has no items. Add images, or items from History, first." |
| `operation_busy` (album, adding) | none | From `ui.page` `share` or `discard` while images from this computer are still being copied in: "Images are still being added to the album. Wait for them, then try again." The window keeps Share album and Discard album off meanwhile |
| `operation_busy` (album) | none | "This album is already being shared. Wait a moment, then check it." Two shares of the same draft were sent at once; only the first goes ahead. Read the draft and History before you share again |
| `cleanup_busy` | none | "Temporary files are being cleared. Wait a moment, then select Share again." A manual **Clear temporary files** is running. An automatic cleanup is stopped instead, and the share waits for it |
| `page_unavailable` (resident) | none | "This resident can't share albums." The running put.gd has no page service, such as a resident started without one in a test. Restart put.gd |
| `history_io` (unfinished album) | none | "Couldn't save the unfinished album. Check free disk space and try again." A change to the unfinished album (set, add or discard) that couldn't be written; it is as it was before. A shared album's draft that couldn't be emptied stays as it is, without this error. Free some disk space, then try again; the window offers **Try again** |
| `destination_required` | none | "Choose a destination for the album, or add one in Destinations." |
| `encrypt_unavailable` (page) | `profileId` | The destination's reason it can't encrypt, then "Turn off Encrypt to share the album." |
| `encrypt_passphrase_locked` (page) | `profileId` | "The Encrypted links passphrase isn't loaded. Unlock it in Destinations." Select **Open Destinations to unlock** in the composer |
| `page_damaged` (sharing) | `rule` | A name, type or caption breaks the album format after put.gd cleaned it. This shouldn't happen; send a [diagnostics package](../design/diagnostics.md) |

### Building and uploading an album

These end the album's operation `failed` before anything is sent, except a failed upload, which is
the destination's ordinary upload error. History labels an album that was never built **Album not
shared** and offers **Edit album**. An album that failed before this naming may still say "Select
Edit page" in its stored message; the button reads **Edit album**.

| Code | `details` | Message and user action |
|---|---|---|
| `page_item_changed` | `index` | "Item 3 (clip.webm) changed after you selected Share, so the upload didn't start. Select Edit album to fix it." An item's file isn't the same bytes as when you shared it. This also comes from the sensitive text check, which compares each item before it checks it. Select **Edit album**, then remove the item or add it again |
| `page_item_unavailable` (building) | `index` | "Item 3 (clip.webm) has no copy left on this computer, so the upload didn't start. Select Edit album to fix it." Select **Edit album** and remove it |
| `page_too_large` (after redacting) | `contentBytes`, `limitBytes` | "The redacted items made this album 66.1 MB, over the 64 MB limit, so nothing was shared. Select Edit album to remove an item." A covered picture can be larger than the original |
| `page_build_failed` | none | "Couldn't write the album. Check free disk space and try again.", "Couldn't keep the redacted copy for the album. Check free disk space and try again." or "Couldn't read the redacted copy for the album." Free some disk space. For "Couldn't write the album", select **Retry upload** or **Edit album**. For the redacted-copy messages, select **Edit album**: the item the check covered now has no copy (`covered_lost` below), so remove it or add it again from History and select **Redact and continue** when the check asks. **Retry upload** answers `page_not_checked` there |
| `page_cleaned_up` | none | "The album's file was cleaned up. Select Edit album to build it again." **Retry upload** can't send the album it built after cleanup removed it from this computer, and answers this. **Edit album** builds it again from its items. This says nothing about the destination: an earlier attempt whose outcome was unknown may have left the album there |
| `page_not_checked` | `operationId` | "This album wasn't checked for sensitive text, so it can't be retried. Select Edit album to share it again." The sensitive text check didn't finish for every item, so **Retry upload** can't build it |
| `encrypt_passphrase_missing` (page) | none | "This album's passphrase came with its request and isn't kept, so it can't be built again. Select Edit album to share it again." |
| `encrypt_passphrase_locked` (page) | none | "The Encrypted links passphrase isn't loaded. Unlock it in Destinations, then select Retry upload." |
| `cancelled` (page) | none | "Sharing was cancelled before the album was uploaded. Select Edit album to share it." |
| `sensitive_check_failed` (page) | `cause` | "Couldn't check for sensitive text, so the upload didn't start." and the cause. For an album shared from its window, it comes back there as the unfinished album when there is no other unfinished album; otherwise it stays behind **Edit album**. Images added from this computer come back on the copies the album kept |
| `image_job_io` (page) | none | "Couldn't save the redacted image for upload. Check free disk space and try again." The check covered an item but couldn't save the covered picture. That item now reads `covered_lost` (below), and nothing was shared. Free some disk space, then select **Edit album** and add the item again |

### Covered items in an album

When **Check for sensitive text** covers an item in an album, the covered copy is the only copy of
that item the album ever uses again, so a rebuild never brings the original back. A row in the
composer (and `page.draft get`'s `rows[].reason`) can then read:

| Reason | What the row says, and what to do |
|---|---|
| `covered_lost` | "The covered copy of menu.png couldn't be saved, so it can't go in an album. Remove it, or add the item again to cover it again." Covering worked, but saving the covered picture failed (usually a full disk). Free some disk space, then remove it or add the item again and select **Redact and continue** when the check offers it |
| `covered_gone` | "The redacted copy made for this album was cleaned up, and put.gd never uses the original instead." Remove it, or add the item again from History and select **Redact and continue** when the check offers it; **Continue without redacting** would put the original in the album |

### Adding to an album

`page.addToDraft` (History's **Make an album**, **Make an album from images…**, **Add images…**, files
dropped on **Make an album** or the album window, `ui.page add`, MCP `page_draft` and
`drive_page_composer`) never fails for one item. It adds what it can and lists the rest in `leftOut`,
each with its `name`, its `historyId` or `path`, and a `reason`; the window names them as
"2 left out: notes.txt (not an image), Holiday (a folder)."

| `reason` | Shown as | When |
|---|---|---|
| `not_image` | not an image | A file from this computer whose content isn't a PNG, JPEG, GIF, WebP, AVIF, BMP or SVG image, whatever its name says |
| `folder` | a folder | A folder was chosen or dropped; albums take files only |
| `unreadable` | can't be read | The file is missing, isn't a regular file, or reading it failed |
| `empty` | empty | The file has no bytes |
| `not_saved` | couldn't be copied | put.gd couldn't write its own copy, usually because the disk is full |
| `too_large` | too large for an album | One file larger than the 64 MB album limit on its own. A file this large added to an album that already holds items usually gets `over_size_limit` instead; [Share as one album](../design/share-as-one-page.md) has the exact rule. `limitBytes` is that limit |
| `over_size_limit` | over the 64 MB album limit | Adding the file would push the whole album (History items and images together, counted as **Share** counts them) over the 64 MB limit. `limitBytes` is that general limit: adding never checks a destination's own smaller one. A custom uploader that takes smaller albums is checked by the album window when you share ("This uploader takes albums up to 12 MB."). It doesn't say the file would fit on its own: a file over 64 MB added to an album that already holds something usually gets this reason rather than `too_large`. One file that doesn't fit doesn't stop the rest: a smaller one after it can still go in |
| `page` | an album | A History item that is itself an album |
| `running`, `no_file`, `cleaned_up`, `local_moved`, `local_changed`, `history_removed`, `covered_gone`, `covered_lost` | still uploading, no file, no copy left, local copy moved or changed, removed from History, redacted copy gone, covered copy not saved | A History item that can't go in an album now (see `page_item_unavailable` and `page_item_ineligible` above) |

`overLimit` is only for the count: the items past the album's 50 that weren't added, said as "Albums
hold 50 items. 3 weren't added: …". It never carries a size limit. Images from this computer past the album's free places as the add started aren't
copied at all; one that something else's change crowded out while it was copying is in `overLimit` too,
and its copy is deleted. When nothing is added, the album is unchanged.

| Code | `details` | Message and user action |
|---|---|---|
| `invalid_request` (album image copy) | `index` | "An album row names an image copy put.gd doesn't have. Add the image again." A `page.draft set` named a `copyId` that this put.gd didn't make, or with another SHA-256. An image row can only name a copy put.gd made when the image was added, never a file path. Read the album again with `page.draft get` and keep its rows as they are |

### Upload files… and Make an album from images…

| Code | `details` | Message and user action |
|---|---|---|
| `destination_required` and the file manager's other route errors | as for **Upload with put.gd** | `ui.show uploadFiles` and the bar's or tray's **Upload files…** check the route the file manager's entry uses before any chooser opens, and refuse with that route's error. No chooser opens and nothing uploads. With no destination (`destination_required`), the Destinations tab opens, as for **Upload with put.gd**. Choose a capture destination there |
| The settings save error | as the save reported it | **Upload files…** from put.gd's window waits for a pending settings save first, as every action does; a save that fails refuses it with that error, and no chooser opens. Fix or retry the setting, then choose **Upload files…** again |
| `encrypt_check_required` | `profileId` | **Upload encrypted files…** while the destination still needs **Test upload and link**: the destination's **Encrypted links** card opens in place of the chooser, as for the file manager's encrypted entry (see `encrypt_check_required` above). Nothing uploads unencrypted |
| `encrypt_unavailable`, `encrypt_needs_link` | `profileId` | **Upload encrypted files…** chosen where the destination can't make encrypted links, or where **Sharing** is **Private upload**: the file manager's encrypted entry's reasons. Nothing opens |
| `file_dialog_open` | the chooser's state | `ui.fileDialog open` while that chooser is already open: "Upload files is already open." or "Make an album from images is already open." `ui.show uploadFiles` or `albumImages` (and the bar's or tray's entries) while that picker is open: "A file chooser is already open." Finish or cancel it first |

### The album window and History, from agents

| Code | When |
|---|---|
| `control_unavailable` | A `ui.page` action the window can't take now: "The album is being shared. Wait for it to finish.", "The album is being discarded. Wait for it to finish.", "The album hasn't been read yet. Wait a moment, then try again.", "This item can't move: it has no copy left, or that place isn't in the album.", or Share's own reason when it is disabled |
| `ui_command_timeout` | `details.outcomeUnknown: true`. "The window did not answer in time. Check it before retrying." The window didn't answer within its 10-second deadline, so the command may still have happened, and a **Share** may still go ahead. Nothing proves it didn't: an album may have been admitted and may be uploading. Read `page.draft get` and History before you try again |
| `ui_show_timeout` | `ui.page open` or `editPage` couldn't show the window in time. Nothing was done |
| `history_not_page` | `page.inspect` of an item that isn't an album: "This History entry isn't an album." |
| `history_busy` (album) | `ui.history sharePage` while an earlier add is still running: "Wait for the items to be added to the album." |
| `history_page_unavailable` | `ui.history sharePage` with nothing addable selected; the message is the reason History shows, such as "None of the selected items can go in an album." |
| `history_action_unavailable` | `ui.history` album actions that aren't offered: "Select an album with more than five items first.", "This album was shared again as a new album.", "This album can't be edited while it's being shared." or "This album can't be edited." `openPageDraft` no longer refuses: with no unfinished album it opens the empty window |

### Opening a page with `putgd-cli open`

| Code | `details` | Message and user action |
|---|---|---|
| `page_insecure_link` | `url` | "This page came over plain http, where anyone on the network path could replace it. Ask for an https link." A plain page asked for over `http`, other than on this computer, or one that ended on a plain `http` address after redirects from this computer. A redirect from `https` to `http` is refused earlier, as `encrypt_download_failed`. Nothing was written |
| `page_damaged` | `rule` where known | "This album is damaged." The album's list of items doesn't match its contents. Nothing was written. Ask the sender for the link again |
