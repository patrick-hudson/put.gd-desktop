# Catbox and Litterbox destinations

Catbox (`catbox`) and Litterbox (`litterbox`) are **public file hosts you don't control**. They
sit under **Destinations → Add destination → Public file hosts**, after your own storage, for
quick public links. Anyone who has a link can open the file. Neither host has private uploads,
albums or encrypted links.

| | Catbox | Litterbox |
| --- | --- | --- |
| Keeps files | Anonymous: until 2 years without views. With your userhash: permanently | 1, 12, 24 (default) or 72 hours, then deletes them |
| Delete from History | Only files uploaded with your userhash | Never. Files expire on their own |
| Largest file | 200 MB (20 MB for `.gif`) | 1 GB |
| Refused types | `.exe`, `.scr`, `.cpl`, `.doc*` (`.doc`, `.docx`, `.docm`…), `.jar` | Same |
| Account | Optional userhash | None |

Both hosts serve `.html` files as plain text, so an encrypted link or an album can't open there.
put.gd doesn't offer **Encrypt** or an **Encrypted links** card on these destinations. When every
destination you have is one that can't show albums, **Make an album** and **Album from images…**
are turned off and say why. An unfinished album still opens.

Every request runs in a small helper, `putgd-catbox-worker`, one process per request.

## Setting up Catbox

1. Go to **Destinations → Add destination → Public file hosts → Catbox**. The panel starts with a
   note on what Catbox does with your files.
2. Under **Uploads**, choose:
   - **Anonymous**: no account. Catbox keeps files until they go 2 years without views. put.gd
     can't delete them.
   - **With your Catbox userhash**: files are tied to your Catbox account and kept permanently.
     You can delete them from History. Copy the userhash from your Catbox account page, paste it
     into **Userhash** under **Credentials**, and select **Save to keychain** or **Use for this
     session**. **Clear** removes a stored userhash.
3. Select **Test connection**.

Your userhash is kept only in the system keychain or, with **Use for this session**, in memory.
It never goes into `config.json`, History, logs, diagnostics packages or a command line. If a
reply from Catbox repeats it, put.gd replaces it before the text reaches a message. A destination
set to **With your Catbox userhash** never falls back to anonymous uploads. While the userhash is
locked or missing, uploads fail with `credential_setup_required` until you unlock or enter it.

## Setting up Litterbox

1. Go to **Destinations → Add destination → Public file hosts → Litterbox (temporary)**.
2. Under **Expiry**, change **Delete after** to how long Litterbox keeps each file: **1 hour**,
   **12 hours**, **24 hours** (default) or **72 hours**.
3. Select **Test connection**.

Litterbox needs no account and stores no credentials. put.gd records when each upload expires,
counted from when Litterbox answered the upload. Litterbox stored the file before it answered,
so the file is gone by then at the latest. History shows when the link expires. After that it
stops offering the link, and there is no new link to fetch. History's Delete is unavailable and
says when the file expires.

## What Test connection checks

**Test connection** uploads nothing. An anonymous Catbox file can't be deleted, so a test file
would stay public. The test checks that the host's site answers. It doesn't check that uploads
work or that your account accepts the userhash. For Catbox with a userhash, it also checks that a
userhash is stored and has the right form. Catbox has no request that checks a userhash without
uploading or deleting, so your first real upload is what confirms it.

While it runs, Destinations shows "Checking that Catbox answers…" ("Checking that Litterbox
answers…" for Litterbox). When a Catbox test passes, it says "Connection successful. Catbox answers. A userhash is stored. Nothing was
uploaded." The sentence about the userhash appears only when the destination uploads with your
userhash and one is stored.

## Size and type limits

put.gd checks each file against the host's limits before it sends anything, and refuses a file
that's too large or of a refused type with `destination_object_too_large` or
`destination_type_unsupported`. The message gives the file's size and the destination's limit.
When another saved destination would take the file, the message names it ("You can upload it to
Backup S3 instead.").

- **Upload files…** and **Upload with put.gd** refuse such a file before the upload starts.
- A capture that goes straight to the destination fails with the same message, and nothing is
  sent.
- The recording review warns above **Upload** before you select it. Before the export, the size
  is an estimate ("may be about"), so **Upload** stays on and the exported file decides. If the
  exported file is refused, put.gd keeps it, the review opens again with the exact size, and
  **Upload** to that destination stays off. **Upload to … instead** chooses a destination that
  takes the clip and starts the upload there at once. The kept export is sent as it is, without
  exporting again. The **Upload to** list beside **Upload** shows the current destination and
  every one that would take the clip. Choosing there only changes where **Upload** goes.
- The image editor says at once when the destination never takes PNG files. It knows the size
  only once you select **Upload**: an image over the limit isn't sent, and the notice above
  **Upload** offers **Upload to … instead** beside **Keep editing** and **Save a copy…**. **Upload
  to … instead** uploads the image to that destination at once. The **Upload to** list beside
  **Upload** only changes where **Upload** goes.
- The review and the editor offer destinations as they were when the recording or capture
  started. Changing a destination in Destinations while they are open doesn't send this upload
  somewhere else. If the destination you chose in the editor can't take the image by the time
  you upload, put.gd keeps the image on this computer only, and History says why.

## Links

After an upload, put.gd records only the address the host returned: one
`https://files.catbox.moe/<name>` link (Litterbox: `https://litter.catbox.moe/<name>`). If the
host answers with success (HTTP 2xx) but not with such a link, the upload's status is unknown,
and nothing from the reply is copied or shown as a link. A clear refusal, such as HTTP 413 (too
large) or 429 (too many requests), fails the upload. The upload is also unknown when the reply
is lost or cut off after the file was sent, or when the host answers with a redirect, HTTP 408,
502 or 504, or another server error after the whole file was sent. **Retry upload** sends the
file again and may leave a second copy.

A link opens the file itself, so **Copy as Markdown** and **Copy as HTML** show a picture inline.

## Deleting

- **Catbox with a userhash:** **Delete** in History asks Catbox to delete the file with your
  userhash. Its link stops working once Catbox removes it. The userhash stored now must be the
  one the file was uploaded with. put.gd counts the file as deleted only when Catbox's whole
  reply is "Files successfully deleted." (ignoring case and spaces around it). Any other
  successful reply leaves the deletion unknown: the file may still be there, and **Retry
  deletion** asks again.
- **Anonymous Catbox and Litterbox:** History says why the file can't be deleted. Adding a
  userhash later doesn't make earlier anonymous uploads deletable.

put.gd doesn't send a diagnostics package to an anonymous Catbox destination
(`diagnostics_destination_unsuitable`), because the package couldn't be deleted afterwards.

## Agents

`ui.catboxDestination` (MCP `drive_catbox_destination`) drives both forms: `inspect`, `add`
(with `label` and an optional `provider` of `catbox` or `litterbox`), and `set` with `uploads`
(`anonymous` or `userhash`, Catbox) or `expiry` (`1h`, `12h`, `24h` or `72h`, Litterbox). It also
presses **Test connection** (`test`), stores a userhash typed in the window (`store`), and
handles `clearUserhash` and `unlock`. You type a userhash in the window only. It never travels
through these commands. [cli.md](../automation/cli.md) lists the fields `inspect` returns, and
[errors](errors.md#catbox-and-litterbox) lists the failure codes.
