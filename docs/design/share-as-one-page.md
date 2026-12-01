# Share as one page

Status: **draft design for review** (#2179), revision 3 with the third council round's fixes. Nothing here is built yet.

Share as one page turns several History items into **one link**. The user picks the items,
puts them in order, adds a caption to any of them and an optional title, and put.gd uploads
one page that shows them all, in that order, with their captions. The link is plain or
encrypted, like any other upload. The page is put.gd's existing recipient viewer
([encrypted links](encrypted-links.md#the-viewer-page)), so there is still no put.gd server and
no account. A titled, captioned page is also a step guide ("1. Open Settings", "2. Choose
Destinations", …). It is one feature with one name.

```
https://files.example.com/Q7mz2PaX0bLk.html#v1.Rk2c8w…   encrypted page
https://files.example.com/Q7mz2PaX0bLk.html              plain page
└── always exactly one object at the destination ──┘
```

## The two decisions that answer the hard questions

**1. A page carries its own copy of every item.** put.gd writes the items' bytes into the page
and uploads that page as **one ordinary upload item**. It never links to the items' earlier
uploads.

**2. A page is always one file, with at most 64 MB of content.** The page is the viewer's one-page
form ([forms and limits](encrypted-links.md#forms-and-limits)). Pages never use the two-file form
(page plus `NAME.bin`), plain or encrypted.

Together they mean a page is one object at the destination, whatever the destination:

- **One item can't fail at the destination**, because items are never sent on their own. An
  item fails only on this computer, while the page is built, and then **nothing is sent**
  ([when something fails](#when-something-fails)).
- **The page upload has the outcomes of one file upload on that destination**, no more and no
  fewer ([where it works](#where-it-works) gives them per destination). There is no data file
  that could stay behind when the page didn't go, and none that a deletion could leave.
- **Deleting the page** is the existing **Delete from destination** of one upload, with that
  provider's own effects and limits ([deleting](#deleting)).
- **Changes to the original items don't change a shared page.** Deleting an item, its link
  expiring, its destination being removed or its key being forgotten leaves the page as shared.
- **Items don't need to have been uploaded.** A local-only capture can go on a page.

What this costs, stated plainly:

- **64 MB of content per page.** That holds dozens of screenshots or a short clip; it doesn't
  hold a long recording, which is shared on its own as today. Content means the items, the
  captions and the manifest, which is the size put.gd shows everywhere for a page. The uploaded
  `.html` is about a third larger, because it holds the content as base64
  ([forms and limits](encrypted-links.md#forms-and-limits)); History's details show that size too.
- **Storage twice.** An item that was already uploaded is stored again inside the page.
- **Only recent items, by default** ([where the bytes come from](#where-the-bytes-come-from)).
- **Deleting an item doesn't take it off a page.** put.gd says so wherever an item's upload is
  deleted or its link revoked ([deleting](#deleting)), for the pages it still knows about.

Rejected alternatives, for the record:

- *A page that links to each item's own upload.* It would put the items' plain links inside an
  encrypted page; it can't work where links expire (presigned S3/R2, authorized B2) or open in
  another viewer (Proton Drive, Nextcloud); every item would need a same-origin fetch; and
  partial failure and deletion would be N separate outcomes per destination.
- *Pages over 64 MB in the two-file form.* A data file that uploaded while its page didn't, or
  that a deletion couldn't remove, would hold every item of a plain page in the clear, and the
  data-file journal and its messages are written for ciphertext (`HistoryService.cpp:255-263`,
  `:550-557`). Not worth it for the few pages that big.

## The page format

### Inside the container: a bundle

The encrypted container format stays **version 1, unchanged**
([format version 1](encrypted-links.md#format-version-1)). A page is a "file" of a new type that
the viewer knows how to show:

- The plaintext metadata is `{"name":"<title, or 'put.gd page'>","size":N,"type":"application/vnd.putgd.page"}`.
- The file's bytes are a **bundle**: a u32 big-endian length, a manifest JSON of at most 256 KB,
  then each item's bytes one after another, in order, with nothing between them.

```json
{"v":1,"title":"Reset a destination","items":[
  {"name":"settings.png","type":"image/png","size":182311,"caption":"Open Settings → Destinations."},
  {"name":"menu.png","type":"image/png","size":90112,"caption":""},
  {"name":"clip.webm","type":"video/webm","size":4120331,"caption":"Then select Forget."}]}
```

| Manifest field | Rule |
| --- | --- |
| `v` | `1` |
| `title` | 0 to 120 characters, one line, plain text |
| `items` | 1 to 50 entries, in display order |
| `name` | The name the item was uploaded under, or for an item never uploaded the name its upload would get under the current **File names** setting (so **Random names** stays random), 1 to 200 characters, `/`, `\` and control characters replaced with `_`. The composer row shows exactly this name |
| `type` | The item's MIME type as History records it |
| `size` | Bytes; the sizes add up to the bundle length after the manifest exactly |
| `caption` | 0 to 1,000 characters, plain text; line breaks kept, shown as text, never as HTML or Markdown |

The whole bundle (4 + manifest + items) must fit the one-page limit (`inlineLimit`, 64 MiB), and
the composer counts it exactly that way, the manifest's own 256 KB included (long captions in a
script that takes several bytes per character can reach it). A bundle whose sizes don't add up, or whose manifest
breaks any rule, opens nothing: the viewer says "This page is damaged." AES-GCM chunks already
refuse any change, cut or reordering of an encrypted page.

### The plain page

A plain page is the same viewer with the same bundle, **not encrypted**, in one new form of the
one data element:

| Form | Data element |
| --- | --- |
| Plain, one page | `<script id="putgd-sealed" type="application/octet-stream" data-form="plain">` + base64 of the plaintext stream (u32 metadata length, metadata, bundle) + `</script>` |

The viewer accepts the plain form **only** when the metadata's `type` is
`application/vnd.putgd.page`, so a single plain file never becomes a page. A plain page needs no
WebCrypto, so the viewer's secure-page refusal and its key handling apply to encrypted forms only;
a `#…` fragment on a plain page is ignored. Its own minimum length replaces the encrypted form's
header-plus-tag minimum. The CSP, blob-only images and media, and "anything not shown only
downloads" stay as they are.

Plain means what an ordinary upload means: anyone who can read the bucket can read the page, its
captions and its file names. Its object name is random, as for encrypted pages (12 letters and
digits), except on a custom uploader, whose server names what it stores.

**Plain pages need https too.** The destination's check refuses a link that isn't https
(loopback excepted, `EncryptCheck.cpp:55`), for plain pages as well: on plain http anyone on the
network path could replace the page with another one, which the recipient would take as the
sender's. The check's reasons are reworded so they read right for both
([where it works](#where-it-works)). `putgd-cli open` refuses a plain page fetched over plain http
(loopback excepted), before and after redirects, as it refuses the key on one (`EncryptCommands.cpp:88`
accepts http today).

### The viewer changes, and links already shared

`viewer.html` changes for the first time since #2079, so it gets a new SHA-256 pin through
`tools/encrypt/pin_viewer.py`. Pages already shared carry their own copy of the old viewer and keep
opening in browsers. `putgd-cli open` verifies a page against the pinned viewer byte for byte
(`EncryptPage.cpp:23-33`, `:49-72`), so it must keep accepting the old one: `EncryptPage` compiles
in every released viewer (each a few KB; the old bytes move to `src/encrypt/viewers/`, and
`cmake/Encrypt.cmake` compiles them all) with its SHA-256, `parsePage` tries each with that
viewer's own prefix, suffix and CSP variants, and `pin_viewer.py` adds a new pin instead of
requiring exactly one. Plain and page forms are accepted only
with the new viewer. `putgd-cli open` fetches and parses the page before it asks for a key, and
asks for one only for an encrypted form (`EncryptCommands.cpp:89-90` asks first today).

What changes in the viewer:

- The static `<title>` and heading read "put.gd"; the script sets them to the page title or file
  name once known. A `<noscript>` says the page needs JavaScript, with its own heading. The static
  status line reads "This page didn't load completely. Ask the sender for the link again.", and
  the script's first statement replaces it with "Opening…"; so a page cut short (its script comes
  after the data) says so instead of showing an empty shell. The footer is set by the script:
  "Encrypted with put.gd." until decryption finishes, then "Encrypted with put.gd. Decrypted in
  this browser."; "Shared with put.gd." for plain pages. The static shell no longer says
  "Encrypted link".
- For a page, the header's size waits until the manifest is read, then shows "N items · size".
- The page renderer ([the recipient](#the-recipient)), the plain form, and per-item read-back.

### Building the page: the page job

The resident never reads the items' bytes into its own memory ([memory strategy](memory-strategy.md)).
The existing `putgd-cli --encrypt-job` child gains a page request: the manifest, each item's path
with its exact size and SHA-256, `encrypt` true or false, the two outputs the resident created
(`O_CREAT|O_EXCL|O_NOFOLLOW`, mode 0600) and the passphrase when there is one. It reads up to
512 KiB of request (`EncryptJobMain.cpp:51` stops at 64 KiB while reading) and, once parsed,
refuses a request that isn't a page over 64 KiB. Page requests get their own form and a
many-input size rule (`EncryptJobMain.cpp:62` knows one input today). The child streams
the items into **two outputs**:

- the **bundle**, plaintext, which becomes the page operation's own private artifact, as an
  encrypted item keeps its own file as its artifact (`encrypted-links.md` pipeline step 4); and
- the **page** (encrypted container, or plain stream, inside the viewer), which is the item's
  upload artifact (`OperationItem::uploadArtifact`).

It hashes each item as it reads and refuses one whose size or SHA-256 differs
(`page_item_changed`, with its index; `EncryptJob` passes the error's details through, which
`EncryptJob.cpp:73` drops today). It answers with the key (encrypted only; a plain job makes
no key, and `EncryptJob` doesn't require one for it), and each output's size and SHA-256.
Everything in [process boundaries](encrypted-links.md#process-boundaries) holds: cleanup by device
and inode, 30-minute deadline, cancel, no secrets on a command line.

The page is built in `OperationService::run` before naming, where `encryptItems` runs today, for
plain and encrypted pages alike, and only when the item has no built page yet; so Retry sends the
built page and never builds again. A page's item records `page`: the manifest, each item's
embedded size and SHA-256, its source History ID or covered copy, and `encrypted`. A plain page is
never recorded as encrypted. Everything that today reads `encrypt.page` only for encrypted items
reads the page's built file for plain pages too: `uploadArtifact` (`Operation.cpp:39`), the private
fields left out of `publicJson` and `publicRecord`, `HistoryStore::relocate`, and the random `.html`
name given before `UploadNaming::batch`.

### Where the bytes come from

Each item is a History file record. Its bytes come from, in order:

1. the retained artifact under `artifacts/<operationId>/`, checked against the artifact record's
   `bytes` and `sha256` (`ArtifactStore.h:9-11`), as previews already do;
2. else the local copy (`local.path` with `status` `saved`) when its size equals the artifact
   record's `bytes`; the page job then checks its SHA-256 against the record while it reads.

When the sensitive text check covers an item ([when something fails](#when-something-fails)), the
covered PNG is kept in the page operation's own folder (`artifacts/<pageOperationId>/`, not the
throw-away `covered/` copy, `OperationService.cpp:1654`) and recorded with its size and SHA-256 as
that item's source; the 64 MB limit is counted again. Retry, Edit page and Edit as new page use only
that covered copy for that item; when it's gone the row shows the no-copy state. They never fall
back to the original, so a redaction can't be undone by a rebuild.

The composer checks existence and size off the UI thread; hashing happens once, in the job.

**Cleanup can't take a draft's sources.** Each distinct source operation of the draft is held in
a counted pin set that artifact cleanup skips, next to the active operations
(`OperationService.cpp:2550`, `:2608` build the skip list from `active_` only today). The pins last
from the moment an item is added to the draft until it is removed, the draft is discarded, or the
page job ends; a rebuild (Retry or Edit page) pins its sources again. A draft holds at most 64 MB, so
this keeps the pictures of a step guide written over several days at a bounded cost. A pin is not a
hold: Retry, Delete and Forget key on a source go on working, since none of them changes its
artifact. The same item twice, or several files of one operation, pin it once. A page that starts
while automatic cleanup runs stops it and waits, as Retry does (`OperationService.cpp:2280`); during
a manual **Clear temporary files** Share is refused at admission with `cleanup_busy` (`:2281`), and
the composer stays open with "Temporary files are being cleared. Wait a moment, then select Share
again."

This is the design's main limit: put.gd keeps an uploaded file's original only until artifact
cleanup retires it, `retention.failedArtifactDays` after the capture (7 days by default) or at
**Clear temporary files**, and keeps a local copy only with **Keep a local copy** on (off by
default). So by default a page can hold captures from the last week. When a row has no bytes left,
its tooltip says which of the two applies. put.gd never downloads an item back from its destination
to build a page; History doesn't download cloud files, and a download path for every provider
(Proton and encrypted items included) would be a second feature.

A page's own upload is never copied to the local archive, and none of the archive paths runs for a
page: the upload loop (`OperationService.cpp:1713`), the originals kept beside covered images
(`:1715`), and the local-only fallback after a sensitive check (`:873-878`, `:894`). Its items
already have their own local copies when that setting is on.

## Where it works

A page needs a destination whose links open an HTML page in a browser over https. The
encrypted-link Test check already proves exactly that (HTTP 200, `text/html`, no attachment
disposition, the uploaded bytes unchanged, https) ([the Test check](encrypted-links.md#the-test-check)),
and it runs on every passed **Test upload and link** whatever the Encrypted links mode is
(`SetupService.cpp:261-262`). So a page, plain or encrypted, needs a passed check, and there is no
new setting and no new check. Its stored reasons are reworded so they are true for both
(`EncryptCheck.cpp:55`, `:73-77`), for example "The link address isn't https. On plain http anyone
on the network path could replace the page." and "The destination serves .html files as
text/plain, so browsers won't open a put.gd page.", and every check-state line of the Encrypted links card speaks of put.gd pages, plain or encrypted
(`EncryptedLinksPanel.cpp:101-108`), for example "The test checks that this destination opens
put.gd pages in a browser over https." A passed check shows that the destination serves pages
right; it can't promise that a larger page uploads, so a provider's refusal of a large page is
reported as that provider's upload error.

Providers gain one capability, `pageUnavailable`: one sentence saying why that destination type can
never show a page, empty when it can. It is separate from `encryptUnavailable`, whose sentences are
about encryption.

The table answers the kill rule's two questions for every destination. "Item" here means an
item's own upload, which a page never touches.

| Destination | Pages | One item fails | The page upload fails | Delete the page | Delete or revoke one item |
| --- | --- | --- | --- | --- | --- |
| **S3 / R2, public links** | Yes, after a passed check | On this computer only, before anything is sent | One object: failed, or unknown and reconciled before any resend; an unfinished multipart upload is aborted and reported as today | Existing S3 or R2 delete, with its effects (R2 ignores the delete condition, and its confirmation says so; a versioned bucket keeps an older version, reported as today) | **Delete from destination**: its own upload; the confirmation names the live pages that hold a copy |
| **S3 / R2, expiring links** | Yes. The page's link expires like any presigned link; **Refresh and copy link** keeps an encrypted page's key | as above | as above | as above | as above |
| **Backblaze B2, public or authorized** | Yes. Authorized links expire as today | as above | as above; an unfinished large file is cancelled as today | Existing B2 delete of the exact version | as above |
| **WebDAV** | Yes, when the server serves `.html` as `text/html` over https | as above | as above | Existing WebDAV delete, which needs the strong ETag the upload recorded. put.gd gets one for files up to 256 MB, reading it back where the server returns none (Apache mod_dav). A server that gives no strong ETag at all: History shows no Delete for the page, only the reason, as for any WebDAV upload there | as above |
| **SFTP with a Link address** | Yes, when the web server serves `.html` as `text/html` over https | as above | One file written in place. A failed or cancelled upload whose cleanup the server didn't confirm may leave part of the page at its path, and History names that path, as for any SFTP upload. The viewer shows that part as "This page didn't load completely.", but the file's own text still holds the start of a plain page (its title, names, captions and first items) readable at that path until it is deleted; an encrypted page's part holds only ciphertext. Such a page counts as live for its items' warnings until its cleanup is confirmed | Existing SFTP delete, with its non-atomic effect | as above |
| **Custom uploader (HTTP)** | Yes, after a passed check. The server names the object. An uploader that sends the file as text takes pages up to its 16 MB request limit (about 12 MB of content, `HttpCommon.h:22`), and the composer counts that limit | as above | One request. put.gd can't check an unknown outcome there, so it stays unknown and a Retry may leave a second copy, as for any custom upload. put.gd can't find or delete that first copy; the page's History entry keeps saying so after the Retry, and the page counts as live for its items' warnings | Only through a deletion URL the upload returned and History kept. Without one, History shows no Delete for the page, only the uploader's reason, as for any custom upload. The composer says before sharing when the uploader has no deletion URL configured (below) | as above |
| **Nextcloud** | **No.** "Nextcloud share links download HTML files instead of opening them, so a page can't open there." | — | — | — | **Delete from destination** (the file, into Nextcloud's trash) and **Revoke link…**: both name the live pages that hold a copy |
| **SFTP without a Link address** | **No.** "Pages need a Link address for this destination." | — | — | — | **Delete from destination**: names the live pages that hold a copy |
| **Proton Drive** | **No.** "Proton Drive share links open in Proton's own viewer, which can't show a put.gd page." | — | — | — | **Revoke link…** (Proton has no delete): names the live pages that hold a copy |

Retry sends the same page bytes, and an encrypted page keeps its key. The link itself is the
destination's: an expiring link or a custom uploader's server-chosen address can differ after a
Retry, as for any upload there.

A destination type that can never show a page doesn't appear in the composer at all. One that can
but whose check hasn't passed does appear, with what it needs ([the composer](#the-composer)).

**The custom uploader line.** When the destination has no deletion URL configured (its provider's
`remove` capability is false, `HttpProvider.cpp:30`), the composer says under the destination: "This
uploader has no deletion URL, so put.gd can't delete the page later." That is a stated fact, not a
confirmation. An uploader with a deletion URL that leaves it out of one reply is reported on that
page's History entry, as for any custom upload.

## When something fails

No confirmation dialogs for the upload, no "uploading…" notice and no undo
([interface wording](voice.md#rules)), so failure has to be honest and recoverable on its own. The
draft is never lost on any of these paths.

| Where | What happens | What the user sees | Recovery |
| --- | --- | --- | --- |
| **Composing**: a row has no bytes, the page is over 64 MB, the destination's check hasn't passed or failed, the passphrase is locked | **Share** is disabled. The reason is always visible (a row's own problem on the row, the rest in the status area) and is also Share's tooltip and accessible description. The composer follows the destination's check and the passphrase live, so a passed Test or an unlock in Destinations enables Share without reopening | [the status table](#the-window-top-to-bottom) | Remove the row, test or pick a destination, unlock the passphrase. Nothing was sent |
| **Share refused at admission** (the queue is full, manual cleanup running, settings changed, a request error) | The composer stays open with everything in it | The refusal's message in the status area | Fix it, then select Share again |
| **Sensitive text check**, when the setting is on | Every PNG and JPEG item is checked, uploaded before or not: a page is a new disclosure, and an earlier upload doesn't prove a check ran. The existing panel gains a page mode (a new caller: the page operation's resolved sources, before the build): it names "Item 2 of 5: name" where it says "File 2 of 5" today (`OperationService.cpp:739`) and offers **Redact and upload** (covers that item in the page), **Upload anyway** and **Cancel**, never **Open in editor**. Its note reads "Cancel shares nothing. Your page draft stays." and Cancel's tooltip "Cancel sharing this page. Your draft stays." (`SensitivePrompt.cpp:69`, `:90`). Report mode and `operation.decide` work as for `upload.files` | The panel, with page wording | **Cancel** or a check that fails ends the page `cancelled` or `failed` before anything is built. For a page shared from the composer, the composer reopens raised with the draft and the line "Nothing was shared."; if a newer draft has items, the draft stays on the History row behind **Edit page**, and the panel's note says so. A `page.share` from the CLI or MCP never touches the composer's draft |
| **Building**: an item changed or vanished after Share, covering an item pushed it past 64 MB, the helper failed | The page fails before anything is sent, with its code. Its operation keeps the full draft | History: **Upload failed**, naming the item by position and name: "`page_item_changed` Item 3 (clip.webm) changed after you selected Share, so the upload didn't start. Select Edit page to fix it." | The row's recovery button is **Edit page**. **Retry upload** stays in the menu and builds again from the same sources |
| **Uploading**: network, permissions, the destination refused | An ordinary failed upload of one item | **Upload failed** with the provider's reason | The row's recovery button is **Retry upload**, which sends the **same** page bytes. Once cleanup has retired the built page, Retry can't, and the row's recovery becomes **Edit page**: "The page file was cleaned up. Select Edit page to build it again." An encrypted page whose passphrase came only with its request fails a rebuild with `encrypt_passphrase_missing` and offers **Edit page** too |
| **Unknown**: put.gd quit or the reply was lost mid-upload | An ordinary unknown upload | **Upload status unknown** | As that destination's row says |

While a page builds, History shows its phase as "Building page…" (or "Encrypting page…"), not the
capture phase text (`HistoryModel.cpp:207-211`).

A page that never built keeps one placeholder item with the draft, so Retry and Edit page have
something to work from (`OperationService.cpp:2285`). A page's operation uses the `rename`
collision rule whatever **When a name exists** says, because its name is random, so the refusal at
`OperationService.cpp:1723` for destinations without conditional replace (SFTP, B2, WebDAV) never
applies to a page.

A partial page is never uploaded. The page has every item it was given or the upload doesn't start.
put.gd never drops a missing item on its own, because a step guide missing step 3 is wrong in a way
the sender wouldn't notice.

## Deleting

A **live page** is a page whose bytes may still be at its destination: its upload is `uploaded` or
`unknown`, or failed with cleanup the server didn't confirm (SFTP), and its remote state isn't
`removed` or `already_missing`. A page whose deletion failed, is unknown, kept a version or can't be
deleted safely is still live. Each live page carries `deletable`: its upload is `uploaded`, its
destination is still in Settings and its receipt can be deleted safely.

| Action | Effect | What put.gd says |
| --- | --- | --- |
| **Delete from destination** on a page | Deletes the page, one object, with that provider's existing effects. The items' own History entries, files and uploads are untouched | The provider's existing confirmation, its button reading **Delete page**, plus: "The items on it keep their own History entries and uploads." (in a batch that also deletes some of them: "Items on it that aren't in this deletion keep their own History entries and uploads.", and the button reads **Delete N items**) |
| **Delete from destination** or **Revoke link…** on items that are on live pages | Deletes or revokes those items' own uploads only | The existing confirmation plus one line. One item: "It's also on the page "Reset a destination", which keeps its own copy. Delete that page to take it down." A page that isn't `deletable`: "…which keeps its own copy. put.gd can't delete that page from Team uploader." (no deletion URL or strong ETag, or its destination was removed), or "…which keeps its own copy. That page's upload status is unknown. Check Team bucket.". A page whose earlier copy put.gd can't account for (custom uploader Retry): "…and may have a second copy put.gd can't delete." Several items, in a batch: "2 of these are also on pages ("Reset a destination" and an untitled page (3 items)), which keep their own copies." More than three pages: "…on 5 pages, including "A", "B" and "C"…". A page in the same batch is still named, with "(also being deleted)", because its deletion can fail on its own |
| Removing an item from History (Clear history records, Remove from History only) | Nothing changes on any page | Nothing new |
| **Forget key** on an encrypted page | As for any encrypted link | As today |

`delete.prepare` adds each target's live pages, and `history.detail` gives an item's `onPages`
(History ID, title, item count, whether put.gd can delete it), so the revoke confirmation, which
has no preparation step today (`HistoryWindow.cpp:1788-1799`), reads it fresh from the resident
before it opens. **Revoke link…** is disabled while that read runs, and a failed read reports its
error instead of opening a confirmation without the line. put.gd knows only the pages still in its History; the user guide says so.

## The recipient

One link. A plain page opens at once; an encrypted page decrypts first, asking for the passphrase
when there is one, exactly as today.

- **Header:** the title, or "put.gd page" when there is none, and "N items · size" (content size).
- **Items, one after another in one column** (an ordered list of figures, each caption a
  `figcaption`; an image's `alt` is empty when it has a caption and its file name when not), each with
  its step number and its caption **above** the item, so a step guide reads instruction then picture. An item without a caption shows only
  its number; its file name stays on its Download control and the saved file.
  - Images fit the column width and at most 80 % of the screen height. An image larger than that
    sits in a button with its own class (no border or padding, a 2 px accent focus outline only) that
    switches it between fit and actual size, named "View actual size" or "Fit image", for keyboard,
    touch and mouse, with a small visible "View actual size" / "Fit image" label under it and a
    zoom cursor on desktop; actual size scrolls sideways inside that item only. An image that already
    fits is a plain image; this is checked again when the column's width changes.
  - Videos and audio get the browser's player, with no autoplay.
  - Text up to 4 MB shows as text in a box at most 60 % of the screen high that scrolls.
  - Anything else is a file card with its name, size and its own **Download**, and no second one.
- **Download** for each shown item: a quiet text link named "Download NAME", beside the number on
  wide screens and under the item below 520 px.
- **Desktop:** a column at most 960 px wide, centered. **Phone:** full width with 12 px gutters.
- Each item is its own Blob sliced from the decrypted parts (`Blob.slice`, no second 64 MB copy),
  with its own read-back check. An item a browser can't read back gets the viewer's large file path
  reworked to work on one item's byte range inside that item's own block (`large()` saves the whole
  file through one global button today): **Save to file** through the browser's save dialog, or
  "This browser can't show this item. Open the link in Firefox, or use putgd-cli open." The other
  items still show. An image or video the browser can't decode keeps its Download. Images and media
  get their blob URL as they come near the screen, or at once when their Download is focused or
  selected.
- The footer: "Shared with put.gd." or "Encrypted with put.gd. Decrypted in this browser."

`putgd-cli open LINK -o PATH` opens a page too. For a page, `PATH` must not exist; put.gd creates
it as a folder and writes each item as `NN-name` and `page.json` with the title and captions. Its
usage line says so.

## The composer

**Share as one page** is a sovereign window, `Share as one page — put.gd`. There is one draft. It
is saved in put.gd's data folder by the resident, its only writer (the window and agents change it
through `ui.page`): each row's History ID, display name, type, size and SHA-256 (and its covered copy
when it came from a page), its caption, the title, the destination and the Encrypt choice once the
user made one; no file bytes and no passphrase. Closing the window, Esc or a restart never loses it,
and a row whose History record goes keeps its name and caption. Under the title a quiet line says
what the page is: "The page keeps its own copies of these items." Wireframes:
[share-as-one-page-wireframes.png](share-as-one-page-wireframes.png).

### Getting there

- Select rows in History. **Share as one page** joins the selection bar (`selectionBar_`, in the
  header with details closed and in the selection inspector with them open; it folds after
  **Delete from destination…** and before **Copy N links**), the batch menu ("N selected") and a
  single row's menu. When a selected row holds several files, the bar's note counts files.
- Items go in **capture order, oldest first**, files within a row in their own order.
- Rows that can't go on a page are left out, and the status area names them by file and reason
  ("2 left out: Reset a destination (a page), clip.webm (still uploading)."), until the next change. Pages, operations still running and rows with no file (a
  failed capture) can't be added. When nothing is left, the composer doesn't open and History's
  status line says why.
- **While a draft exists** the selection action reads **Add to page draft** (tooltip "Adds to your
  page draft. Discard the draft in its window to start a new page."), in the row menu and the
  inspector's ⋯ too, and History's header shows **Page draft (4)** (tooltip "Open the page draft")
  whenever the normal header shows (no selection or one row). On narrow windows it shrinks to the
  `page-stack` glyph and its count before **Filter** loses its label. Both raise the open composer (or
  open it) and scroll to the new rows. That button is the visible sign of the one mode.
- After an add, the new rows are marked for a moment and the status area says "Added 3 items (7
  total)." with **Replace the earlier 4**, which removes the older rows.
- The same History item can be added twice (a before and after).

### The window, top to bottom

1. **Title** field, placeholder "Title (optional)", accessible name "Page title", at most 120
   characters.
2. **Item list**: a scroll area of row widgets (the band below stays put). Each row: the step
   number, a 64 px thumbnail (the History preview of the file that will be used), the file name
   (elided in the middle) and content size, and a caption field (placeholder "Caption (optional)",
   accessible name "Caption for item 2, NAME", grows to three lines then scrolls; Tab leaves it; the
   wheel scrolls the list unless the field is focused and has more to scroll, marked with a
   `wheel-input:` comment; a quiet count appears past 850 characters). At the right, in fixed slots
   that never move the caption, on every row: **Move up** and **Move down** (muted icons that
   strengthen on hover and focus, tooltips "Move up (Alt+Up)" and "Move down (Alt+Down)"), the drag
   handle (drag starts only from it, so caption text selection stays native; a 2 px accent line shows
   the drop place and the list scrolls near its edges; it isn't in the Tab order) and **Remove**, set
   apart, each a 32 px target named for its item. Tab goes caption, Move up, Move down, Remove.
   **Move up** is disabled on the first row and **Move down** on the last. Alt+Up and
   Alt+Down move the focused row, also from inside its caption; focus stays on the moved row and
   every row's number and names update at once. The row's context menu adds **Move to top** and
   **Move to bottom**. A row with no bytes keeps its caption, read-only, with "No copy left on this computer." under
   it; its other tool slots stay empty and only Remove works. It is the only state in error colour,
   and its tooltip says why: "put.gd keeps uploaded files for 7 days unless Keep a local copy is on,
   and can't download them back." or that the local copy moved or changed.
   An empty list says "No items yet. Select items in History and choose Share as one page." with
   **Open History**.
3. **Blocking reasons** sit right above the band, next to Share: an alert glyph and error text per
   reason, each a row widget whose wrapped label and action button (such as **Open Destinations**)
   drop to two lines when narrow.
4. **Bottom band**: on the left **Discard draft** (quiet; it reads **Discard draft…** when it will
   ask; disabled only while there are no rows and no title); then
   **To** (a `Ui::choiceBox()` of every destination whose type can show pages; in its list one whose
   check hasn't passed reads "Team bucket (S3) (not checked)" or "(check failed)", and the closed
   box shows the name only); the **Encrypt** toggle (the editor's checkable quiet button with the
   lock icon and its checked fill, reading **Encrypt (passphrase)** when the destination encrypts
   with a passphrase; unlike the editor it can be turned on while the destination's check hasn't
   passed, since Share waits for the check anyway, so a passed Test never shares a page plain that
   was meant encrypted); the content total ("5 items · 12.4
   MB", its tooltip giving the upload size); and **Share** (primary, tooltip "Share page (Ctrl+Enter)"). **Share** is never the default
   button, so Enter in the title never shares; Ctrl+Enter does, as in the editor. **To** shrinks to
   about ten characters before anything else wraps. On narrow windows or large text the band wraps
   into two rows: To and Encrypt, then Discard, the total and Share. The window has native
   decorations and resizes.
5. **Notes** under the band, muted: one line per fact, only while true, wrapping; at least
   `Ui::scaled(120)` high before it scrolls. Sharing facts (where the page goes, encryption) come
   first.

The table lists blocking reasons (shown above the band) and notes (under it):

| Line | When | Share |
| --- | --- | --- |
| "Team bucket (S3) needs a passed Test upload and link before it can show a page." + **Open Destinations** | The chosen destination's check is untested or changed | Disabled |
| "Team bucket (S3) can't show a page: " + the check's reason + **Open Destinations** | The check failed | Disabled |
| "The Encrypted links passphrase isn't loaded. Unlock it in Destinations." + **Open Destinations** | Encrypt is on and the passphrase is locked | Disabled |
| "This page holds 71.2 MB. Pages hold up to 64 MB. Remove an item." (adds " or share the recording on its own" when an item is a recording) | Over 64 MB of content | Disabled |
| "1 item has no copy left." + **Remove it** / "5 items have no copy left." + **Remove those** | Any row with no bytes | Disabled |
| "The captions and names are too long for one page. Shorten some captions." | The manifest is over 256 KB | Disabled |
| "None of your destinations can show a page. Pages need an S3, Cloudflare R2, Backblaze B2, WebDAV or custom uploader destination, or SFTP with a Link address." + **Open Destinations** (Settings → Destinations) | No destination type can | Disabled |
| "Proton Drive can't show a page, so this page goes to Team bucket (S3)." (next to **To**) | The default can never take pages, so another is chosen | — |
| "2 of these items were uploaded encrypted or to Proton Drive. This page isn't encrypted." | Encrypt is off and any item's own upload was an encrypted link or went to Proton Drive | — |
| "This uploader has no deletion URL, so put.gd can't delete the page later." | Custom uploader without one | — |
| "Sharing makes a new link. The earlier page stays until you delete it." | The draft came from **Edit as new page** | — |
| "Added 3 items (7 total)." + **Replace the earlier 4** / "2 left out: …" / "Pages hold 50 items. 3 weren't added: …" | After an add, until the next change | — |

**Open Destinations** opens Settings at that destination's **Encrypted links** card (the existing
`encryptedLinks:<profileId>` view), focused on what the reason needs: **Test upload and link**, else
**Unlock passphrase**, else the passphrase field (`SettingsWindow::revealEncryptedLinks` learns the
last two). With no destination that can show a page it opens Settings → Destinations. The composer
follows the check and the passphrase live, so it updates as soon as either changes.

**Destination and Encrypt defaults.** **To** starts on the draft's own destination when it has one,
else on the capture default destination when its type can show pages, even when its check hasn't
passed (Share then waits; put.gd never switches to another bucket on its own). Only when the default
can never show a page does it start on the first destination that can, with the line above.
**Encrypt** starts at the draft's own choice when the user made one, else at the chosen
destination's mode, or on when any item was uploaded encrypted or to Proton Drive and the
destination can encrypt; until the user changes it, changing **To** or adding items applies that
rule again. **Edit as new page** of an encrypted page starts with Encrypt on. If a choice can't be
honoured (the destination can no longer encrypt), Share is disabled with the toggle's reason; the
choice is never quietly weakened. The toggle's own rules are the editor's
([pipeline](encrypted-links.md#the-pipeline)).

**Share** is accepted by the resident first; only then does the composer close and the draft move
into the page operation (cleared from the draft file). The page is then an ordinary operation: the
tray shows it, the link goes to the clipboard as configured, and the finished notification uses the
existing outcome wording with "page" in place of "link": "Page link copied" or "Encrypted page link
copied" (plus "Send the passphrase separately." with a passphrase), or the existing "not copied"
wording when the clipboard changed or copying is off.

**Discard draft…** asks first when the title or any caption has text ("Discard this draft? Its
title and captions are lost." **Discard** / **Cancel**, Cancel the default and Esc). That protects
typed work, not an upload. An untyped draft discards at once. **Remove** on a captioned row,
**Remove those** and **Replace the earlier 4** ask the same way when a row they remove has a
caption ("…Their captions are lost."). Esc closes the window and keeps the
draft, as the close button does.

**Edit page** (on a page that failed before it was shared) and **Edit as new page** (on a shared
page) open the composer with the page's title, items, captions, destination and Encrypt choice,
rebuilt from the page's own manifest, so no row ever goes missing. Each row's bytes come from the
page's retained bundle (sliced by the manifest's sizes, no key or decryption needed) while it
exists, else from the item's sources **only when** they match the SHA-256 the page recorded for that
item; so an item the page holds redacted never comes back as its unredacted original. A row with
neither shows the no-copy state. With another draft holding items, both open that draft instead
and its status says "Share or discard this draft first, then select Edit as new page again." Pages
are never changed in place: a shared link never starts showing something else. History shows
**Edit as new page** with "Some items have no copy left." in its tooltip when put.gd already knows
that. Once a failed page's draft is shared again, its row keeps its record, loses its recovery
button and says "Shared again as a new page".

## History

- A page is one History entry in **Other files**: the first image's preview with a small
  `page-stack` badge at the thumbnail's lower right (a new IconArt glyph; in the gallery too,
  opposite the lower-left recovery action), or the first item's type glyph; its title or "Page · 5
  items" as its name; the lock glyph when encrypted; and its content size. The preview is made from
  the page's bundle at Share and kept with the page's operation. **Clear temporary files** removes a
  shared page's bundle and the previews (`OperationService.cpp:2617`, `:2630`); after that the row
  shows the type glyph with the badge, and **Edit as new page** uses the items' sources.
- Details reuse the existing inspector: the link bar with **Copy link**, then **Open**, **QR code**,
  **Edit as new page** and ⋯ (holding **Forget key…** when encrypted), then the first five items in
  order with their captions elided to two lines (from the operation's manifest; an item without a
  caption shows only its name) and **Show all N items**, then the usual summary (Type "put.gd page",
  no "No preview for this file type", and "Stored at the destination: 5.7 MB (pages store content as
  text)"), and **Delete from
  destination…** at the bottom as for any upload. Image actions (Copy image, Save a copy, Edit,
  Copy text) and the local-copy hint and button aren't shown for a page.
- A page's recovery button is **Edit page** when it failed before its upload started or its built
  file was cleaned up, and **Retry upload** when its built page failed to upload and is still there.
- The finished notification has its own page branch in `TrayController` (plain uploads say "Upload
  complete" there today).

## Agents: session methods, CLI and MCP

One validated command model serves the window, the session methods, `putgd-cli` and the MCP helper
([MCP](../automation/mcp.md)).

| Session method | Parameters | Answer |
| --- | --- | --- |
| `page.share` | `items` (1–50 `{historyId, caption?}`), optional `title`, `profileId`, `encrypt` `{enabled, passphrase?}`, `sensitiveText` (`prompt` or `report`, as `upload.files`) | `{operationId}`, or a refusal before anything is built: `page_item_unavailable` (with `details.index`), `page_item_ineligible`, `page_unavailable`, `page_check_required`, `page_too_large`, any `encrypt_*` refusal, and the usual admission errors |
| `page.inspect` | history `id` of a page | `title`, `items` (`historyId` when known, `name`, `type`, `size`, `sha256`, `caption`), `encrypted`, `contentBytes`, `pageBytes` |
| `ui.page` | `action`: `open`, `inspect`, `add` (`historyIds`), `move` (`from`, `to`), `remove`, `removeUnavailable`, `replaceEarlier`, `caption` (`index`, `text`), `title`, `destination`, `encrypt`, `discard` (answers what the window asks, then `confirm: true` discards), `share`, `close`; `editPage` (history `id`) | The composer's state: rows with their problem, destination with its check state, the toggle's `shown`/`available`/`checked`, status lines, `shareEnabled` and its reason |

`putgd-cli page share ID[:CAPTION]… [--title T] [--profile ID] [--encrypt [--passphrase-file F]]`,
`putgd-cli page inspect ID`, and `putgd-cli open` as above. MCP gets `share_page`, `inspect_page` and
`drive_page_composer`, strict like its other tools. `history.detail` of a page carries `page:
{title, itemCount, contentBytes}`, and of an item `onPages`. Sensitive-text decisions use
`operation.decide` as today. `ui.page` `discard`, `remove`, `removeUnavailable` and `replaceEarlier`
answer what the window would ask, then act with `confirm: true`.

Failure codes go into [failure codes](../user/errors.md) in the documentation PR:
`page_item_unavailable`, `page_item_changed`, `page_item_ineligible`, `page_unavailable`,
`page_check_required`, `page_too_large`, `page_damaged` (CLI open).

## Out of scope (final, not follow-ups)

- Pages over 64 MB of content, and the two-file form for pages.
- Changing a shared page in place, or adding to it later.
- Pages that link to items' existing uploads; downloading items back from destinations.
- Download all as a zip.
- Click-recorded step guides (dropped by the council: KDE and Budgie give no press position).
- Pages on Nextcloud, Proton Drive and SFTP without a Link address, and pages over plain http.
- Markdown or HTML in captions. A Pages value in History's free-text File type filter.

## Testing

- `encrypt_format_contract`: page vectors (encrypted and plain) build to fixed bytes and open; bad
  sizes, a too-large manifest, a plain form whose type isn't a page and an over-64 MB bundle are
  refused; every earlier viewer pin still parses.
- `tests/encrypt/browser_vectors.py`: both page forms open in headless Firefox and Chromium, every
  item renders in order with its caption as text (a caption holding `<img onerror>` stays text), an
  item without a caption shows only its number, an item that fails read-back leaves the others
  shown, and the page fetches nothing but itself.
- Integration through the real helper and pipeline: an item that changed after Share uploads nothing
  and names the item; Retry sends the same page bytes and never rebuilds; artifact cleanup during a
  build keeps the pinned sources while Retry and Forget key on them still work; a covered item goes
  into the page and Edit as new page never brings back its original; a page refuses on Nextcloud and
  Proton with `page_unavailable`; Keep a local copy doesn't archive the page; a plain page isn't
  recorded as encrypted and still gets a random name.
- GUI: keyboard reorder from a caption, rows that don't move on hover, the status lines and Share's
  disabled reasons, Share enabling live after a passed Test, the Encrypt defaults, the draft
  surviving close and restart, Discard asking only with typed text, and `ui.page` driving every
  action.
- Live: one page per destination type that can show pages, opened in Firefox, Chrome and a phone
  browser, then deleted, recorded on the code PR.
