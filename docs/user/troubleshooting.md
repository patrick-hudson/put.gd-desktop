# Troubleshooting

Most problems have a fix in the app. Start with these:

1. Open **Settings → Error log**. Select an error to read its full message and use any next-step buttons it offers.
2. For a failed upload, select it in History and use the action it offers, such as **Retry upload** or **Finish share link**. To sign in to a cloud drive again, open it in **Destinations**.
3. Find the symptom in the table below. Capture and upload problems come first.

To diagnose from a terminal, see [Diagnose with the CLI](#diagnose-with-the-cli).

## Common problems

| Symptom | Production diagnosis | Recovery |
| --- | --- | --- |
| Capture/backend/helper unavailable | Capabilities report each target, hotkey and clipboard import/result type separately. A compiled adapter is not proof of a usable session. | Use the declared native session. On GNOME, check `desktop.setup` (`capabilities.source.helper.setup`) and follow the recovery for the state it reports ([states](errors.md#gnome-setup-states)). After an update, compatible actions keep working. Log out and back in once when a feature you need asks for it. On Plasma use current LayerShellQt for region selection; Qt 6.4 builds report it unavailable. Restore missing distro runtime packages. Never substitute another capture target or claim Xwayland as native Wayland. |
| Hotkey does nothing or conflicts | Inspect returned bindings in capabilities; saved settings alone do not prove a grab. | Choose an available hotkey in Settings and inspect the actual result. Leave clipboard sharing unbound until explicitly assigned. Restore helper/session services and verify rebinding; never steal a foreign binding. |
| "Region selection couldn't start because an open menu or another app is holding the keyboard or mouse. Close it, then try again." (`capture_unavailable`, check `input_grab`) | Live region selection (#341) waited about 3 s for another client's grab to end. | Close the menu and capture again. To capture the open menu itself, set Settings → Capture → Region selection to **Screenshot first** (`preferences.regionSelectionMode` `screenshot_first`, #629): the screen is captured first and the selector appears once the menu closes. |
| Notification says "Link not copied because your clipboard changed. Copy it from History.", Activity says "Link not copied (clipboard changed)" (`copyStatus=suppressed`) | Something took the clipboard, or a newer copy or action came first, between the hotkey and the link. The `putgd.clipboard` record `Automatic copy finished` names which in `suppression.guard`, with the clipboard revisions it compared (see [diagnostics.md](../design/diagnostics.md#records)); a diagnostics package includes such uploads. | Use **Copy link** in Activity, **Copy result** or `operation.copy`. This is deliberate clipboard preservation: put.gd does not overwrite what you copied meanwhile, and it needs no second upload. |
| Notification says "Uploaded, but the share link couldn't be confirmed" or "…couldn't be created" | The file is on the storage; only its link step did not finish. History shows **Share link not finished** (the link is still wanted), **Share link status unknown**, **Share link changed** or **Sharing failed** for it, and the tray does not count it under Failed uploads. | Use the action the notification names: **Finish share link** on the History row checks the file and makes the link in one click; **Inspect link** reads a changed or uncertain link; **Create share link** makes a failed one; **Retry upload** when another file of the upload still needs its upload, which finishes the links too. Agents use `operation.retry` with `"scope":"sharing"`. Do not upload the file again. |
| S3 `s3_upload_interrupted` | Each attempt stopped before S3 received the whole file; the message gives the last attempt's error (a stall below **Minimum transfer speed** for the **Low-speed window**, a dropped connection, a server error). Nothing was stored. | Check the network, then select **Retry upload**. A slow connection alone doesn't cause it: the low-speed limit cuts an upload only when it moves less than **Minimum transfer speed** over a **Low-speed window**. |
| S3 `AccessDenied` / `s3_permission_denied` | Inspect the item error's redacted HTTP status/service code and effective non-secret profile. A 403 HEAD is inconclusive, not proof that an object is absent. | Check the explicit credential reference and intended destination with its owner. This adapter needs `s3:GetObject` for HEAD and `s3:PutObject` for publication. Without `s3:ListBucket`, a missing key can return 403 instead of 404; selected public-read also needs `s3:PutObjectAcl`. Retain the artifact and retry only after access is corrected. Never disable existence/conditional-write checks or change bucket policy to make a test pass. |
| `s3_acl_incompatible` | `AccessControlListNotSupported` rejects the selected ACL. | Deliberately choose `omit` only if appropriate for the intended destination's existing access model; validate the profile. No automatic ACL change occurs. Successful PUT still does not prove public URL reachability. |
| Copy text is unavailable, or fails (`engine_unavailable`, `text_helper_missing`, `helper_sandbox_unavailable`, `text_incompatible`, `language_unavailable`) | Read `capabilities.result.text`: `available`, `error` with the install hint, `landlockAbi`, `languages` and `sources`, which names each source's own reason. It starts no helper. On GNOME a Copy text hotkey that says `helper_outdated` means the loaded Shell extension is older than version 23, and the region selector needs version 25 or later with compatible capture and preview protocols. | Follow the code in [errors](errors.md#text-recognition-and-qr-codes). Install the missing English data or `putgd-ocr`, update to a kernel with Landlock ABI 3 (Linux 6.2) or newer, or restart put.gd after an update. On GNOME, follow the setup step for the unavailable feature. Other sources for `text.recognize` such as a window, monitor, desktop, the clipboard, a file or History still work. |
| Copy text copied the wrong, partial or no text, or Quick redact missed something | Check `truncated` and `banded` in `text.inspect`: a cut result says "The text was cut at a size or time limit". Read `languagesUsed`, `languagesSkipped` and `detection`. Recognition reads pixels, so type that is small, blurred, unusual, on a busy background or in another language can be misread. | Select a smaller region, so the text is bigger and the job is shorter. Install the language and choose it in Settings → Text & redaction → Text recognition: it is then used from the start. With nothing chosen (Automatic), put.gd may read lines in another script again in their language when that language's data is installed; `detection.outcome` `language_missing` names the language to install. Check what you paste. Quick redact only suggests: look at the image, and use Redact for anything private. If it missed your own name or a word you listed, check that it is spelled the way the screen shows it (a short name read with one wrong letter is missed), that the word is in Settings → Text & redaction → My redaction list, and that **My username and name** or **My redaction list** was chosen. A slow pattern is skipped and named in the result. A word or code under a Redact mark is never copied. |
| Show QR code, or Copy text in History, is off | The tooltip gives the reason. `history.detail` has the link's state, and `link_unavailable` has a `reason`. | Copy text needs the item's local copy, so turn on Keep a local copy before capturing. A private, removed or revoked link has no QR code, and an expired link needs its credentials unlocked so it can be refreshed. A link over 2,331 bytes is too long. |
| Scrolling capture is unavailable, or the image is not the whole page | Read `capabilities.result.scroll` (or `scroll.capabilities`: `available`, `reason`, `injector`, `frames`, `selection`); a finished capture's `scroll.inspect` gives `endReason`, `truncated`, `scrolledBy`, `framesPlaced`, `framesSkipped` and `endedLost`, and `result.note` says why. | Follow the `scroll_unavailable` reason in [errors](errors.md#scrolling-capture). A capture waits for you to scroll: nothing happens until you scroll the page or press **Auto-scroll**. `done` is a capture you finished, whole as far as you scrolled; `end_of_content` is auto-scroll at the end of the page. **Lost the page** on the bar means put.gd cannot place what is on screen: scroll back a little to a part you already captured, or select **Done** to keep the image so far. At 125%, 150% or 175% display scale, scrolling back may not find the page again. A blank stretch taller than the region shows nothing that moves and looks like the end to auto-scroll; scroll past it yourself or press Done. On Wayland there is no Esc: press **Done**, or bind a hotkey to **Capture scrolling region** and press it again. On Plasma 6.7 or earlier a development build of `putgd-record` needs its own desktop entry ([Plasma](../desktops/kde.md#scrolling-capture)). On GNOME, scrolling capture needs extension 22 or later and recording protocol 1, 2 or 3. Below version 22, the capture and its assigned hotkey report `helper_outdated`. Follow the setup guidance for that feature. With no region selector in the build (the Ubuntu 24.04 package on KDE Wayland) scrolling capture is unavailable for every caller: the Scroll button and every `scroll.prepare`, with or without a rectangle through `putgd-cli` or MCP, report `region_unavailable`; use the AppImage. `display_changed` means the captured area changed size during the capture; `notification_close_failed` means a put.gd notification could not be closed before the capture: dismiss it and try again. |
| `capture_permission` on Plasma | Check backend diagnostics and the installed desktop entry against the actual resident executable. | Install the correct entry and restart put.gd. Keep compositor permission checks enabled. GNOME helper absence requires helper setup, not a screenshot permission bypass. |
| Proton `destination_file_too_large_for_plan` | Proton refused the file under the account plan's per-file size limit (service error 200003); the message names the file's size. The drive is not full. | Upload a smaller file, or upgrade the Proton plan, then select **Retry upload**. When the file's name was still free afterwards, nothing was created and the item is failed, so **Retry upload** uploads again; otherwise it is unknown and **Retry upload** checks first. |
| Proton says the system keychain is locked (`keychain_unavailable`, `details.locked: true`) | The default Secret Service collection is locked, for example oo7-daemon's `login` after an automatic login on Fedora 45. The saved session is still there. | Unlock the keychain (a password login unlocks `login`), then select **Retry upload** or **Check account and folder**. Reconnect only if Proton still asks you to sign in. |
| Clean artifacts reports incomplete uploads it could not remove | The cleanup result's `incompleteUploads` and the item error's `abortError` give S3's refusal of `AbortMultipartUpload` (stage `upload_abort`, request IDs). The parts of that failed multipart upload keep using storage. | Grant `s3:AbortMultipartUpload` (or unlock the destination's credentials) and run **Clean artifacts** again; each cleanup retries until the abort succeeds. A bucket lifecycle rule that aborts incomplete multipart uploads also removes them. |
| Double-clicking the AppImage does nothing on Ubuntu 26.04, or a terminal shows `libOpenGL.so.0: cannot open shared object file` | `dpkg -s libopengl0` says the package isn't installed. put.gd releases up to 26.1221.9027 and nightly builds up to 26.1222.9898 need it, and a fresh Ubuntu 26.04 doesn't have it. | Run `sudo apt install libopengl0`, then start the AppImage again. |
| `putgd-cli` or an S3, R2 or Google Cloud Storage upload fails with `libcrypto.so.4: cannot open shared object file` (Arch package, Omarchy) | `pacman -Q openssl` and `pacman -T libcrypto.so=4-64`. The package was built against OpenSSL 4 and this system, which follows Arch with a delay, still has OpenSSL 3. | Switch to the AppImage, removing the package only after that install succeeded: `curl -fsSL https://app.put.gd/install -o /tmp/putgd-install && sh /tmp/putgd-install --appimage && sudo pacman -R putgd`. New installs on such a system get the AppImage from the install script. The native package works again once the system has OpenSSL 4. |
| Qt cannot load a platform plugin or history has no SQLite driver | The app may fail before its CLI endpoint exists. Inspect installed distro dependencies and Qt/backend versions rather than assuming a service failure. | Restore matching distro `qt6-qpa-plugins`, `qt6-wayland` and `libqt6sql6-sqlite` packages with normal dependency resolution. Build packages on the target distro. Remove accidental plugin-path overrides; do not bundle a substitute Qt or force offscreen/Xwayland for acceptance. |
| Login startup error | GUI startup diagnostics distinguish `autostart_conflict` from `autostart_io`; the managed entry lives in the user's XDG autostart directory. | Preserve an unmanaged existing entry and resolve its ownership deliberately. Correct directory access for I/O errors, then toggle the preference and prove a real logout/login. Package installation alone does not enable startup. |

These S3 permission distinctions follow the official [HeadObject](https://docs.aws.amazon.com/AmazonS3/latest/API/API_HeadObject.html) and [PutObject](https://docs.aws.amazon.com/AmazonS3/latest/API/API_PutObject.html) references.

## Diagnose with the CLI

Use the production CLI in the same user session as the resident:

```sh
putgd-cli capabilities
putgd-cli settings.get
putgd-cli diagnostics
```

For an uninstalled build, use `./build/dev/putgd-cli` instead. These inspect local
metadata without capture, clipboard-content reads or provider requests. Read
`schemaVersion`, `requestId`, `ok`, `result` and `error` for every response. Exit 0
does not mean an accepted upload finished. Preserve operation IDs and inspect them:

```sh
putgd-cli operation.inspect '{"id":"RETURNED-OPERATION-ID"}'
```

The optional MCP `inspect` result nests separate envelopes under
`result.capabilities`, `result.diagnostics` and `result.configuration`; check each
nested `ok`. See [cli.md](../automation/cli.md) and [mcp.md](../automation/mcp.md) for exact interfaces.

| Symptom | Production diagnosis | Recovery |
| --- | --- | --- |
| `session_unavailable` | CLI cannot connect to the resident's same-user Unix socket. | Start `putgd` in the actual graphical user session, then inspect again. Use the documented `--socket PATH` only for a known alternate endpoint. Do not delete a live resident's socket or launch another user's process. |
| Transport failure, MCP timeout or missing action reply | Inspect `operation.recent` and retained IDs; a sent action may already exist. | Recover the existing operation before considering another invocation. A client deadline does not cancel or roll back the resident operation. |
| Configuration appears unchanged or reload returns `config_invalid` | `settings.get` returns accepted `result.document`, plus file `result.metadata.path`, `acceptedRevision`, `observedRevision` and `validation`. Outer `ok: true` can coexist with `validation.ok: false`. | Correct the reported JSON path in the complete file, save atomically under the documented cooperative lock, call `settings.reload`, then inspect validation/revisions again. Invalid edits preserve accepted settings. |
| Your destinations and hotkeys are gone after you installed an older version, or after you came back from one | The older version couldn't load your settings file and saved its defaults over it. Look in `~/.config/putgd` for `config.before-older-version-<date>-<time>.json` or `config.unreadable-<date>-<time>.json`. Settings → General → Updates names the first kind | [Put the copy back](../design/configuration.md#get-your-old-settings-back). 26.1220.8990-nightly and earlier make no copy. Before you go back from one of those, or install an older version outside put.gd, [copy `config.json` yourself](../design/configuration.md#before-a-switch-to-an-older-version) |
| `config_conflict` or GUI reports an external edit | Compare the current observed file revision with the patch's `expectedRevision`; GUI dirty drafts can also conflict with accepted external changes. | Reread, rebase the intended change and patch with the new `observedRevision`. Retain dirty GUI values until deliberately reloading/rebasing. Never overwrite merely to clear the error. See [configuration.md](../design/configuration.md). |
| Clipboard import unavailable/changed or result copy fails | Check import and result MIME capabilities independently, operation acquisition/copy status, and native helper/data-control availability. | Restore the helper/native clipboard service and required consent, then invoke again only if acquisition did not publish. `clipboard_changed` requires a new source invocation. For an uploaded receipt, use `operation.copy` after restoring result copying. Do not focus/paste through a shell as a replacement for native background acceptance. |
| `copy_not_attempted` (`copyStatus=failed`) after a successful upload | A link was available and nothing refused or failed its copy, yet no automatic copy was queued; the `putgd.operation` warning `Automatic copy not attempted` carries the operation, action, behavior and link count. | Copy the link from Activity. Report it with a diagnostics bundle: put.gd failed to queue an automatic copy, which is a defect, not a clipboard change (#478). |
| Uploaded object but public link fails | Inspect the confirmed receipt and public URL configuration; the signing endpoint and custom public base are distinct. | Correct later profile settings deliberately and perform a new isolated synthetic reachability check. Existing receipts retain their original URL/destination. Do not infer missing publication from a failed unauthenticated GET or rewrite remote access controls. |
| `publication_unknown` / interrupted upload | Inspect the persisted item key, publication state and error; a lost reply may follow a successful PUT. | Use `operation.retry` on the same ID to reconcile retained identity. Never rename, create a second upload or clear retained state to evade uncertainty. Completed uploads use copy retry; missing/expired retained artifacts cannot be reconstructed safely from the clipboard. |
| Local archive fails while upload succeeds | Inspect independent local-save and upload states and the effective absolute archive folder. | Restore folder access/free space and use `operation.retryLocalSave`; do not reupload. Existing local copies remain user-owned through failures and cancellation. |
| History deletion rejected, changed, failed or unknown | Inspect `history.detail`; prepare the exact selected IDs with `delete.prepare` and review original destinations/effects. | Confirm only identical ordered IDs and the exact returned acknowledgement for authorized objects. Retain the separate deletion-operation ID and inspect/retry it. Changed objects are not retargeted; lost marker replies stay unknown; `hidden_version_retained` does not mean all bytes were removed. Permission/retention failures may prevent cleanup. Local files/history survive. See [s3.md](s3.md). |
| History/cache clear did not remove a public object | History/cache clearing is local; deletion has a separate prepared effect and operation. | Inspect the retained receipt and use explicit selected-object deletion if authorized. Do not derive a deletion target from a share URL or current profile. Origin deletion also does not invalidate browser/CDN caches. |

## VM display failures

A blank guest/session and fragmented VNC updates need different evidence. Inspect
the same display head through the existing runner while keeping VNC visible:

```sh
python3 tools/lab/lab.py screenshot --run work/lab-runs/EXISTING-RUN --head 0
python3 tools/lab/lab.py cli --run work/lab-runs/EXISTING-RUN --method capabilities
```

If the direct QMP framebuffer is also blank or locked, restore the logged-in
native session through its visible console before testing. SSH readiness does
not prove desktop readiness. Do not modify or boot the golden disk directly.

If direct framebuffer witnesses are clean while the VNC wall shows fragmented
incremental updates, retain simultaneous same-head witnesses and viewer/session
identity. This difference was observed on KDE; its exact viewer/codec cause remains
unconfirmed and the investigation is parked at the user's request. It does not
prove a Qt paint defect or authorize a display workaround. Keep the guest's
localhost VNC output active and distinguish display observation from capture/paste
acceptance. See [vm-lab.md](../lab/vm-lab.md) and [verification.md](../testing/verification.md).

## Redacted support records

Collect request/operation/deletion IDs, structured error codes and safe details,
app/package hashes, distro/Qt/compositor/helper versions, actual backend and
bindings, display geometry/scales, stage timings and configuration validation
status/revisions. Use `diagnostics` for its redacted backend metadata; separately
extract only necessary validation metadata from `settings.get`. Full settings,
history detail and operation results can include destination names, paths, URLs
or filenames, so review and minimize them before sharing.

For an existing lab run, `python3 tools/lab/lab.py collect --run
work/lab-runs/EXISTING-RUN` collects the whitelisted versions and production
sanitized diagnostics. Export curated per-attempt evidence, not the whole VM run
directory. Retain synthetic witness hashes/results and label fixture versus real
service evidence. Do not collect clipboard contents, source pixels/files, secrets,
authorization headers, keyrings, VM passwords/private keys or shell input traces.
Never read, copy, log or commit `credentials.txt` into a support record.

Use the documented [sanitizer setup](../testing/thread-sanitizer.md) for native-code failures
and preserve its instrumentation limits; broad suppressions do not resolve a race.
[release.md](../release/release.md) lists performance failures and remaining acceptance gates.
