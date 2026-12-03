# Share as one page

Status: **shipped** (#2179, built in #2217, merged into nightly on 2026-12-02). This document
describes what the code does. The design reviews and the build's review rounds are on the issue and
on #2217, #2255, #2263, #2272 and #2276.

Share as one page turns several History items into **one link**. The user picks the items, puts them
in order, adds a caption to any of them and an optional title, and put.gd uploads one page that shows
them all, in that order, with their captions. The link is plain or encrypted, like any other upload.
The page is put.gd's own recipient viewer ([encrypted links](encrypted-links.md#the-viewer-page)), so
there is still no put.gd server and no account. A titled, captioned page is also a step guide
("1. Open Settings", "2. Choose Destinations", …).

```
https://files.example.com/Q7mz2PaX0bLk.html#v1.Rk2c8w…   encrypted page
https://files.example.com/Q7mz2PaX0bLk.html              plain page
└── always exactly one object at the destination ──┘
```

![The Share as one page window with three captioned items, a title, the destination and Encrypt](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/08674cce5e909e37ca713a4f1f779de6a5d55714/records/2026-12-01-share-as-one-page-2217/pictures/02-composer.png)

The pictures in this document are from the
[#2217 pictures record](https://github.com/patrick-hudson/put.gd-evidence/blob/08674cce5e909e37ca713a4f1f779de6a5d55714/records/2026-12-01-share-as-one-page-2217/README.md),
taken on m74 (Cinnamon, X11) with the PR's package.

## The two decisions

**1. A page carries its own copy of every item.** put.gd writes the items' bytes into the page and
uploads that page as **one ordinary upload item**. It never links to the items' earlier uploads.

**2. A page is always one file, with at most 64 MB of content.** The page is the viewer's one-page
form ([forms and limits](encrypted-links.md#forms-and-limits)). Pages never use the two-file form
(page plus `NAME.bin`), plain or encrypted.

Together they mean a page that uploads is one object at the destination, whatever the destination.
The only exceptions are the ones a single upload already has there, and put.gd tracks them: a failed
SFTP upload whose cleanup the server didn't confirm may leave part of the page, and a custom uploader's
Retry after an unknown outcome may leave a second copy ([where it works](#where-it-works)).

- **One item can't fail at the destination**, because items are never sent on their own. An item
  fails only on this computer, while the page is built, and then **nothing is sent**
  ([when something fails](#when-something-fails)).
- **The page upload has the outcomes of one file upload on that destination.** There is no data
  file that could stay behind when the page didn't go.
- **Deleting the page** is the existing **Delete from destination** of one upload, with that
  provider's own effects and limits ([deleting](#deleting)).
- **Changes to the original items don't change a shared page.** Deleting an item, its link expiring,
  its destination being removed or its key being forgotten leaves the page as shared.
- **Items don't need to have been uploaded.** A local-only capture can go on a page.

What this costs:

- **64 MB of content per page.** Content means the items, the captions and the manifest; it is the
  size put.gd shows everywhere for a page. The uploaded `.html` is about a third larger, because it
  holds the content as base64. The composer's total says the upload size in its tooltip, and
  History's details show it too.
- **Storage twice.** An item that was already uploaded is stored again inside the page.
- **Only recent items, by default** ([where the bytes come from](#where-the-bytes-come-from)).
- **Deleting an item doesn't take it off a page.** put.gd says so wherever an item's upload is deleted
  or its link revoked, for the pages it still knows about ([deleting](#deleting)).

Rejected alternatives: a page that links to each item's own upload (it would put plain links inside
an encrypted page, can't work where links expire or open in another viewer, and multiplies partial
failure and deletion per destination), and pages over 64 MB in the two-file form (a data file that
uploaded while its page didn't would hold a plain page's items in the clear).

## The page format

### Inside the container: a bundle

The encrypted container format stays **version 1, unchanged**
([format version 1](encrypted-links.md#format-version-1)). A page is a "file" of the type
`application/vnd.putgd.page` that the viewer knows how to show (`src/encrypt/PageBundle.h`):

- The plaintext metadata is `{"name":"<title, or 'put.gd album'>","size":N,"type":"application/vnd.putgd.page"}`.
- The file's bytes are a **bundle**: a u32 big-endian length, a manifest JSON of at most 256 KiB,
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
| `title` | 0 to 120 UTF-16 units, no control characters. put.gd turns control characters and line breaks into spaces before it builds |
| `items` | 1 to 50 entries, in display order |
| `name` | The name the page shows and its Download saves under. For an uploaded item: the name it was uploaded under, except that a name put.gd made unique because it was already taken at the destination (`NAME-<UUID>.EXT`) is shown as `NAME.EXT` when that is exactly the name **File names** gives the item now, which is the item's own name History shows (#2288). Under **Random names** the stored name stays; History continues to show the item's own name. Either way the item's stored object and its link don't change. For an item never uploaded, or one uploaded encrypted (whose upload had a random name), the name its upload would get now under **File names**, so **Random names** stays random. 1 to 200 UTF-16 units, with `/`, `\` and control characters replaced with `_` |
| `type` | The item's MIME type as History records it, at most 255 units |
| `size` | Bytes; the sizes add up to the bundle length after the manifest exactly |
| `caption` | 0 to 1,000 UTF-16 units, plain text; line breaks kept, shown as text, never as HTML or Markdown |

The keys are exactly these, in this order, in the compact encoding `encodePageManifest` writes, so one
manifest has one byte form. The whole bundle (4 + manifest + items) must fit `pageLimit`
(64 MiB, the one-page form's limit), and the composer counts it exactly that way, the manifest
included. A bundle whose sizes don't add up, or whose manifest breaks any rule, opens nothing:
`page_damaged` (`details.rule` names the rule) in put.gd, and "This album is damaged." in put.gd and the viewer.
AES-GCM chunks already refuse any change, cut or reordering of an encrypted page.

### The plain page

A plain page is the same viewer with the same bundle, not encrypted, in one more form of the one
data element:

| Form | Data element |
| --- | --- |
| Plain, one page | `<script id="putgd-sealed" type="application/octet-stream" data-form="plain">` + base64 of the plaintext stream (u32 metadata length, metadata, bundle) + `</script>` |

The viewer accepts the plain form **only** when the metadata's `type` is `application/vnd.putgd.page`,
so a single plain file never becomes a page. A plain page needs no WebCrypto, so the viewer's
secure-page refusal and its key handling apply to encrypted forms only; a `#…` fragment on a plain
page is ignored. The CSP, blob-only images and media, and "anything not shown only downloads" stay
as they are.

Plain means what an ordinary upload means: anyone who can read the bucket can read the page, its
captions and its file names. Its object name is random, as for encrypted pages (12 letters and
digits), except on a custom uploader, whose server names what it stores.

**Plain pages need https too.** The destination's Test check refuses a link that isn't https
(loopback excepted) for plain pages as well: on plain http anyone on the network path could replace
the page with another one, which the recipient would take as the sender's. The check's reasons say
"put.gd page" so they read right for both ([the Test check](encrypted-links.md#the-test-check)):
"The link address isn't https. On plain http anyone on the network path could replace the page.",
"The link ends on a plain http address. On plain http anyone on the network path could replace the
page.", "The destination serves .html files as text/plain, so browsers won't open a put.gd page." and
"The destination changed the test page's bytes, so a put.gd page can't open there."

### The viewer, and links already shared

`viewer.html` changed for pages (`46f18173…`), and again for the album redesign (#2298, `e50c62a8…`; see
[the viewer page](encrypted-links.md#the-viewer-page)). Pages already shared carry their own copy of
the viewer they were made with and keep opening in browsers. `putgd-cli open` verifies a page against a pinned viewer
byte for byte, so it keeps accepting the old one: `tools/encrypt/pin_viewer.py` keeps each earlier
viewer as `src/encrypt/viewers/<sha256>.html` and appends its pin to the earlier pins,
`cmake/Encrypt.cmake` compiles every one of them in, and `parsePage` tries each with that viewer's
own prefix, suffix and CSP. The plain form and pages are accepted only with a viewer that shows pages
(`viewerShowsPages`: the current one and every earlier one released since pages, so `46f18173…` too); a
page inside an encrypted container from the first viewer, `3f271e73…`, opens as an ordinary file.

What the viewer does for pages:

- The static `<title>` and heading read "put.gd"; the script sets them to the page title, or
  "put.gd album" without one. It never shows the metadata's own name before the manifest is read. A `<noscript>` says "This page needs JavaScript". The static status
  line reads "This page didn't load completely. Ask the sender for the link again." until the script
  replaces it, so a page cut short (its script comes after the data) says so. The footer reads
  "Shared with put.gd." for plain pages, and "Encrypted with put.gd." then "Encrypted with put.gd.
  Decrypted in this browser." for encrypted ones.
- The header shows "N items · size" (content size) once the manifest is read.
- [The recipient](#the-recipient) below describes the items.

### `putgd-cli open` on a page

`putgd-cli open LINK -o PATH` fetches and parses the page first and asks for a key, and reads
`--passphrase-file`, only for an encrypted form. For a page:

- A plain page asked for over plain http, or whose final address after redirects is plain http, is
  refused with `page_insecure_link` (loopback addresses excepted). A redirect from https to http
  never gets that far: the fetch refuses it and answers `encrypt_download_failed`.
- `PATH` (default: the page's title, cleaned of path separators and control characters, in the
  current folder) must not exist. put.gd creates it as an owner-only folder and writes each item
  as `NN-name` (fitted to 255 bytes, keeping the extension) and `page.json`
  (`{title, items:[{name, type, size, caption, file}]}`), every file owner-only and created new. A
  write that fails removes what it wrote.
- The result is `{path, page: true, title, items, bytes, form, encrypted, viewerSha256}`, with
  `form` `plain` or `inline`.
- A bundle that breaks the format is `page_damaged` and writes nothing.

### Building the page: the page job

The resident never reads the items' bytes into its own memory ([memory strategy](memory-strategy.md)).
The `putgd-cli --encrypt-job` child takes a page request: the manifest, each item's path with its
exact size and SHA-256, `encrypt` true or false, the output folder and the passphrase when there is
one. It reads up to 512 KiB of request; once parsed, a request that isn't a page keeps its earlier
64 KiB limit. The bundle itself is limited to 64 MiB. It streams the items into **two outputs**:

- the **bundle**, plaintext, which becomes the page operation's own private artifact, as an encrypted
  item keeps its own file as its artifact; and
- the **page** (encrypted container, or plain stream, inside the viewer) under a random `.html` name,
  which is the item's upload artifact.

It hashes each item as it reads and refuses one whose size or SHA-256 differs (`page_item_changed`,
with `details.index`; `EncryptJob` passes the details through). It answers with the key (encrypted
only; a plain job makes none) and each output's size and SHA-256. Everything in
[process boundaries](encrypted-links.md#process-boundaries) holds: cleanup by device and inode,
30-minute deadline, cancel, no secrets on a command line.

The page is built in `OperationService::run` before naming, and only when the item has no built page
yet, so Retry sends the built page and never builds again. While it builds, the operation's phase is
`building_page` or `encrypting_page`, and History says "Building page…" or "Encrypting page…". A page's
item records `page`: the manifest, each item's embedded size and SHA-256 with its source History ID,
operation or covered copy, `encrypted`, `contentBytes` and, once built, `pageBytes`. A plain page is
never recorded as encrypted. The private paths (bundle, built page, covered copies) are left out of
`publicJson` and `publicRecord`. The History record of a page is one item of the type
`application/vnd.putgd.page`, category `other`, named by its title or "Page · N items", with the
content size as its size.

A page's own upload is never copied to the local archive, and none of the archive paths runs for a
page. Its items already have their own local copies when that setting is on. A page's operation uses
the `rename` collision rule whatever **When a name exists** says, because its name is random.

### Where the bytes come from

Each item is a History file record. Its bytes come from, in order:

1. the retained artifact under `artifacts/<operationId>/`, at the record's size and SHA-256; else
2. the local copy (`local.path` with `status` `saved`) when its size equals the record's size; the page
   job checks its SHA-256 while it reads.

Whether an item can go on a page at all is answered cheaply, by size only and without hashing, as
`pageAddable` `{ok, reason?}` on every `history.list` and `history.detail` record
(`HistoryService::pageAddable`). The reasons are exact, and History shows them:

| Reason | When |
| --- | --- |
| "Pages can't go on a page." | The record is a page |
| "This upload is still running." | Its operation is active or uploading |
| "This entry has no file." | It never had a file, such as a failed capture |
| "The local copy moved or changed, so it can't go on a page." | Only a local copy is left, at another size or missing |
| "put.gd's copy was cleaned up, so this can't go on a page. Turn on Keep a local copy to keep future uploads." | Neither copy is left |

This is the design's main limit: put.gd keeps an uploaded file's original only until artifact cleanup
retires it, `retention.failedArtifactDays` after the capture (7 days by default) or at **Clear
temporary files**, and keeps a local copy only with **Keep a local copy** on (off by default). So by
default a page can hold captures from the last week. put.gd never downloads an item back from its
destination to build a page.

**Cleanup can't take a draft's sources.** Each distinct source operation of the draft is held in a
counted pin set that artifact cleanup skips. The pins last from the moment an item is added until it
is removed, the draft is discarded, or the page job ends; a rebuild pins its sources again. From
before a draft change is written until its pins are taken, and while a pin lookup fails, cleanup
removes no operation folder at all (a failed lookup is retried from 0.5 s, doubling to a minute). A
draft read back at startup holds cleanup off the same way until its pins are taken. A pin is not a
hold: Retry, Delete and Forget key on a source go on working. A page that starts while automatic
cleanup runs stops it and waits, as Retry does. During a manual **Clear temporary files**, Share is
refused at admission with `cleanup_busy`.

### Covered items

When the sensitive text check covers an item ([when something fails](#when-something-fails)), the
covered PNG is kept in the page operation's own folder, recorded with its size and SHA-256 as that
item's only source, and named `.png`. The 64 MB limit is counted again, and a page that covering made
too large fails with `page_too_large` ("The redacted items made this page 66.1 MB, over the 64 MB limit,
so nothing was shared. Select Edit page to remove an item."). Retry, Edit page and Edit as new page use
only that covered copy for that item. They never fall back to the original, so a redaction can't be
undone by a rebuild:

- Every covered item is first journaled as covered with no copy, before anything else can fail. A
  failure or a quit after that leaves it with its covered copy or with none, never pointing at its
  original.
- A covered copy that couldn't be saved at all is journaled with a marker in place of its SHA-256 that
  matches no bytes. Its row reads `covered_lost`: "The covered copy of NAME couldn't be saved, so it
  can't go on a page. Remove it, or add the item again to cover it again."
- A covered copy that was saved and later cleaned up reads `covered_gone`: "The redacted copy made for
  this page was cleaned up, and put.gd never uses the original instead."
- A row with either reason never shows the original's preview; the composer draws a placeholder.

## Where it works

A page needs a destination whose links open an HTML page in a browser over https. The Test check
already proves exactly that and runs on every passed **Test upload and link**, whatever the
Encrypted links mode is. So a page, plain or encrypted, needs a passed check, and there is no new
setting and no new check. The Encrypted links card speaks of put.gd pages: "Test upload and link
showed this destination opens put.gd pages in a browser over https.", "Needs one passed Test upload
and link first. The test checks that this destination opens put.gd pages in a browser over https."
A passed check can't promise that a larger page uploads, so a provider's refusal of a large page is
reported as that provider's upload error.

Providers have one capability, `pageUnavailable`: one sentence saying why that destination type can
never show a page, empty when it can. `capabilities` reports it per provider as `pages` and
`pageUnavailable`.

| Destination | Pages | The page upload fails | Delete the page |
| --- | --- | --- | --- |
| **S3 / R2, public links** | Yes, after a passed check | One object: failed, or unknown and reconciled before any resend; an unfinished multipart upload is aborted as today | Existing S3 or R2 delete, with its effects |
| **S3 / R2, expiring links** | Yes. The link expires like any presigned link; **Refresh and copy link** keeps an encrypted page's key | as above | as above |
| **Backblaze B2, public or authorized** | Yes. Authorized links expire as today | as above; an unfinished large file is cancelled as today | Existing B2 delete of the exact version |
| **WebDAV** | Yes, when the server serves `.html` as `text/html` over https | as above | Existing WebDAV delete, which needs a strong ETag; without one History shows no Delete, only the reason |
| **SFTP with a Link address** | Yes, when the web server serves `.html` as `text/html` over https | One file written in place. A failed upload whose cleanup the server didn't confirm may leave part of the page at its path; the worker marks the error `details.cleanup` `unconfirmed`, and the page counts as live (`partial`) for its items' warnings | Existing SFTP delete |
| **Custom uploader (HTTP)** | Yes, after a passed check. An uploader that sends the file as text takes pages up to its 16 MB request limit, and the composer counts that limit (`textOnlyLimitBytes`) | One request. An unknown outcome stays unknown, and a Retry may leave a second copy put.gd can't find or delete; the page records `secondCopy` and keeps counting as live | Only through a deletion URL the upload returned. The composer says before sharing when the uploader has none |
| **Nextcloud** | **No.** "Nextcloud share links download HTML files instead of opening them, so a page can't open there." | — | — |
| **SFTP without a Link address** | **No.** "Pages need a Link address for this destination." | — | — |
| **Proton Drive** | **No.** "Proton Drive share links open in Proton's own viewer, which can't show a put.gd page." | — | — |

A destination type that says nothing says "This destination type can't show put.gd pages." Retry sends
the same page bytes, and an encrypted page keeps its key. A destination type that can never show a
page doesn't appear in the composer's **To** list. One that can but whose check hasn't passed does
appear, with what it needs.

## When something fails

No confirmation dialogs for the upload, no "uploading…" notice and no undo
([interface wording](voice.md#rules)), so failure has to be honest and recoverable on its own. The
draft is never lost on any of these paths. The failure codes and their messages are in
[failure codes](../user/errors.md#share-as-one-page).

| Where | What happens | Recovery |
| --- | --- | --- |
| **Composing**: a row has no copy, the page is over 64 MB, the destination's check hasn't passed or failed, the passphrase is locked | **Share** is disabled. The reason shows above the band and is also Share's tooltip and accessible description. The composer follows the destination's check and the passphrase live | Remove the row, test or pick a destination, unlock the passphrase. Nothing was sent |
| **Share refused at admission** | The composer stays open with everything in it and the refusal in its status area (`code · message`, or the plain sentence for `cleanup_busy`) | Fix it, then select Share again |
| **Sensitive text check**, when the setting is on | Every PNG and JPEG item is checked, uploaded before or not: a page is a new disclosure. Each item is first copied privately and compared with the size and SHA-256 the page recorded; only that verified copy is checked and covered (a mismatch is `page_item_changed`). The panel's page mode is titled "Sensitive text found — put.gd", names "Item 2 of 5: NAME", and offers **Redact and continue**, **Continue without redacting** (or **Continue with automatic redactions only**) and **Cancel**, never **Open in editor**. Its note: "Your choice applies to this item. Cancel shares nothing. Your page draft stays." | **Cancel**, or a check that fails, ends the page `cancelled` or `failed` before anything is built. A page shared from the composer comes back into an empty draft, and the composer reopens raised with "Nothing was shared."; if the draft has items or typed text by then, the draft stays on the page's History row behind **Edit page**, and the note says so. A `page.share` with `items` (`putgd-cli page share`, MCP `share_page` with items) never touches the composer's draft |
| **Building**: an item changed or vanished after Share, covering pushed it past 64 MB, the helper failed | The page fails before anything is sent, named by position: "Item 3 (clip.webm) changed after you selected Share, so the upload didn't start. Select Edit page to fix it." History labels it **Page not shared** | The row's recovery button is **Edit page**. **Retry upload** stays in the menu and, when the page's sensitive text check finished, builds it again from the same sources (otherwise it answers `page_not_checked`) |
| **Uploading** | An ordinary failed upload of one item | **Retry upload** sends the same page bytes; the link is the destination's, so an expiring link or a custom uploader's server-chosen address can differ, and a custom uploader's unknown first attempt may have left a second copy. Once cleanup retired the built page, Retry fails with `page_cleaned_up` and the recovery is **Edit page**; that says nothing about the destination, where an earlier attempt's page may still be |
| **Unknown**: put.gd quit or the reply was lost mid-upload | An ordinary unknown upload | As that destination's row says |

A page whose sensitive check never finished for every item isn't marked checked, so its Retry is
refused with `page_not_checked` and only Edit page shares it. A page whose passphrase came only with its
request can't be built again (`encrypt_passphrase_missing`). Cancel while the page builds ends it
`cancelled` with "Sharing was cancelled before the page was uploaded. Select Edit page to share it."

A partial page is never uploaded. The page has every item it was given or the upload doesn't start.
put.gd never drops a missing item on its own, because a step guide missing step 3 is wrong in a way
the sender wouldn't notice.

## Deleting

A **live page** is a page whose bytes may still be at its destination: its upload is `uploaded` or
`unknown`; or it failed on SFTP with cleanup the server didn't confirm; or it has a second copy
(custom uploader Retry) or partial copies put.gd can't account for, even after its known copy was
removed. `HistoryService::livePages` scans the pages by keyset, so a record removed during the scan
never hides another. Each live page has `state` (`uploaded`, `unknown` or `partial`), `deletable` (its
upload is `uploaded`, its destination is still in Settings, no deletion of it is running or saved for
Retry deletion, and its receipt can be deleted safely), its destination's label, and `note`
`secondCopy` when there may be a copy put.gd can't delete.

| Action | Effect | What put.gd says |
| --- | --- | --- |
| **Delete from destination** on a page | Deletes the page, one object, with that provider's existing effects. The items' own History entries, files and uploads are untouched | The provider's confirmation, its button reading **Delete page** (**Delete N items** in a batch), plus "The items on it keep their own History entries and uploads." In a batch that also deletes some of its items: "Items … that you didn't select keep their own History entries and uploads." |
| **Delete from destination** or **Revoke link…** on items that are on live pages | Deletes or revokes those items' own uploads only | One paragraph naming up to three pages (a titled page by its title, an untitled one as "an untitled page (3 items)") and what can be done about each: "It's also on the page “Reset a destination”, which keeps its own copy. Delete that page to take it down."; for a page put.gd can't delete, "put.gd can't delete that page from Team uploader."; for an unknown one, "That page's upload status is unknown. Check Team bucket."; for a second or partial copy, "…and may have a second copy put.gd can't delete. Delete that page to take down the copy put.gd knows about." A page in the same deletion gets its own sentence: "If “Reset a destination” can't be deleted, the selected item stays visible on it." |
| Removing an item from History (Clear history records, Remove from History only) | Nothing changes on any page | Nothing new |
| **Forget key** on an encrypted page | As for any encrypted link | As today |

`delete.prepare` adds each target's `onPages` (part of what the acknowledgement confirms, not kept in
the deletion's journal), and marks a page target `page: true`, with `secondCopy` and `partialCopy`
when they apply. `history.detail` gives an item's `onPages` fresh, so **Revoke link…**, which has no
preparation step, reads it before its confirmation opens; Revoke is disabled while that read runs, and
a failed read reports its error instead of opening a confirmation without the line. put.gd knows only
the pages still in its History.

![Deleting an item that is also on a live page: the confirmation names the page](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/08674cce5e909e37ca713a4f1f779de6a5d55714/records/2026-12-01-share-as-one-page-2217/pictures/05-delete-item-on-live-page.png)

## The recipient

One link. A plain page opens at once; an encrypted page decrypts first, asking for the passphrase when
there is one, exactly as today. The recipient sees an **album**. The viewer's labels and messages are in
one `WORDS` table at the top of its script, so a rename is one line. The static fallbacks in the
HTML (the `<noscript>` text, the first status line and the "put.gd" title and heading) and the size
units (KB, MB, GB) stay outside it.

- **Header:** the title, or "put.gd album", and "N items · size" (content size), over a rule.
- **Items, one after another in one column**, an ordered list of figures. Each step's number sits in
  a left rail in the accent colour, about one and a half times the caption's size, on the caption's
  first line, so numbers, captions and pictures share one left edge; on phones the number sits
  before the caption. The caption is **above** the item, so a step guide reads instruction then
  picture. An image's `alt` is empty when it has a caption and its file name when not. An item
  without a caption shows only its number.
  - **Pictures keep their shape.** Each fits the column and at most 78 % of the screen height in its
    natural aspect ratio. A PNG reserves that box from its header before its bytes arrive and keeps it
    until it has decoded, so a long album doesn't jump while it loads.
  - **A tall capture** (at least 2.6 times taller than wide and over 1600 pixels) shows at full column
    width, cropped to a preview window of at most 600 px, with **View full length**.
  - Videos and audio get the browser's player, with no autoplay.
  - Text up to 4 MB shows as text in a box that scrolls.
  - Anything else is a file card with its name, size and its own **Download**.
- **One row under each shown item** holds a quiet "Download NAME" on the right; a long name is cut
  in the middle and keeps its extension. A picture larger than its frame also gets **Zoom in** (or
  **View full length** for a tall capture) on the left. A small picture has no button: the picture
  itself is the control, reached with Tab and opened with a click, Enter or Space.
- **Desktop:** a column at most 1000 px wide, centered. **Phone:** full width with 12 px gutters.
- Each item is its own Blob sliced from the decrypted parts (no second 64 MB copy), with its own
  read-back check. An item a browser can't read back gets its own **Save to file**, writing that item's
  byte range, or "This browser can't show this item. Open the link in Firefox, or use putgd-cli open."
  The other items still show. Pictures and media start loading as they come near the screen, or at
  once when their Download is focused or selected; once the first screen has loaded, the rest start
  one at a time in idle time.
- **Light and dark** follow the browser's colour scheme, in put.gd's own colours (neutral greys with
  the gold accent). Fonts are the system's: the page's CSP allows no web fonts.

### The picture viewer

Every picture opens a full-window viewer: a click on the picture, its **Zoom in** (**View full length**
for a tall capture), or Enter or Space on
a small picture that has no button. It has three bands: **Item N of M** (the album's own numbering)
with **Previous item** and **Next item** (hidden when the album has one picture), Download and Close;
the picture; and the caption with − / % / + / **Fit** / **Fit width** (for tall captures, and for portrait pictures more than 1.4 times taller than wide when
filling the width enlarges them at least 20% beyond Fit) /
**1:1**.

- **1:1** is one image pixel per physical screen pixel, so a 2x capture isn't shown at twice its
  size. **Fit** shows the whole picture: on a high-DPI screen it stops at 1:1 when the picture at
  1:1 already fills the window's width or height, and otherwise can enlarge a small picture up to
  one image pixel per CSS pixel (200% of physical pixels on a 2x screen). **Fit width** fills the
  window's width, up to one image pixel per CSS pixel. The percentage is of physical pixels.
- **A tall capture opens in Fit width at the place clicked** in its preview. Switching between Fit,
  Fit width and 1:1, and resizing the window, keep the centre of what's in view.
- **Mouse and trackpad:** Ctrl+wheel and pinch zoom at the pointer, as in put.gd's image editor. A
  wheel pans along whichever axis the picture overflows: vertical scrolling moves it up and down,
  horizontal scrolling (or Shift+wheel, when it overflows only sideways) moves it left and right.
  Drag pans; double-click zooms to a readable size at that point.
- **Touch:** pinch zooms about the fingers, drag pans and double-tap zooms. While the picture
  doesn't overflow the window, a sideways swipe steps to the next or previous picture and a
  downward swipe closes the viewer. A cancelled gesture never steps or closes.
- **Keyboard:** Esc closes. Left and Right pan while the picture overflows sideways and step to the
  previous or next picture otherwise; Up, Down, PageUp, PageDown, Home and End move through a picture
  that overflows vertically. + and − zoom, 1 goes to 1:1, and 0 fits (on a tall capture it switches
  between Fit width and Fit). Keys with Ctrl, ⌘ or Alt stay the
  browser's. Tab stays inside the viewer, and on close the page scrolls to the item last viewed and
  focus returns to its trigger.
- Stepping visits pictures only and stops at the first and last (an album is an ordered guide). The
  viewer never touches the address: the `#` fragment is the key.
- Reduced motion turns the open, close and zoom transitions off.

**Printing** gives the step guide: every item with its number and caption, no controls and no
viewer. When the browser starts to print, the page fills every text item not yet read and starts
loading every picture not yet loaded; the idle loading usually has them all by then. A number stays
with its picture, and a tall capture prints at column width across pages. With the browser's
"Headers and footers" option on, the printout shows the page's address, key included
([known limits](encrypted-links.md#known-limits)).

![A shared album at desktop width: title, step numbers in the left rail, captions, Zoom in and Download](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/a48cad781dc01bdaeee0f2abb022765896188b67/records/2026-12-03-album-page-2298/chromium-1440-after-top.png)

![The picture viewer zoomed into a tall capture: Item 3 of 6, Previous and Next, the caption and Fit, Fit width and 1:1](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/a48cad781dc01bdaeee0f2abb022765896188b67/records/2026-12-03-album-page-2298/chromium-1440-after-zoom.png)

The pictures are from the [#2298 live acceptance record](https://github.com/patrick-hudson/put.gd-evidence/blob/a48cad781dc01bdaeee0f2abb022765896188b67/records/2026-12-03-album-page-2298/README.md), an S3 album opened in Chromium.

## The draft

There is **one draft**. The resident's `PageService` is its only writer: the composer window, History
and agents change it through session methods. It is saved as `page-draft.json` in put.gd's data
folder, owner-only and written atomically, as `{revision, draft, nextRowId}`. A change that couldn't be
saved changes nothing and answers `history_io` ("Couldn't save the page draft. Check free disk space
and try again."). The draft holds no file bytes and no passphrase:

```json
{"title":"", "profileId":"", "encrypt":null,
 "rows":[{"rowId":"r7","historyId":"…","caption":"","name":"…","type":"…","bytes":123,"sha256":"…","pageSource":"<page History ID, for a row from Edit page>"}],
 "fromPage":"", "editKind":""}
```

`encrypt` is `null` until the user chooses, then true or false. `editKind` is empty, `edit` or
`editAsNew`.

**Revision.** Every change raises the draft's `revision` by one, and it never goes back. `page.draft
set` must name the revision it read; `discard` and a share of the draft may name one, and when they
do, a draft that moved on is refused with `page_draft_conflict`, whose `details.current` is the whole
current draft answer, so the caller can rebase on it without another read. `page.addToDraft` takes no
revision: it appends to whatever the draft is. A change that was saved (a `set`, a `discard` or an
add) answers with the revision it committed, and a `set` or an add also with the draft it made, even
when another writer changed the draft before it was answered. That writer's change is a newer revision and reaches callers as a draft
change, never as a conflict on the earlier one, so a caller never repeats a change that was already
made.

**Row identity.** Every row carries a `rowId`, the resident's own name for it, taken from a counter
kept with the draft (`r1`, `r2`, …) that never gives a number out twice, across restarts too. A row
keeps the `rowId` it carries only when the current draft holds that `rowId` for the same source (its
History ID, or for a row with no History ID its page, and its SHA-256). Any other `rowId` (a removed
row's, an earlier page's, one now on another source) is replaced by a new one. **Edit page** and
**Edit as new page** rebuild the draft with rows that carry no `rowId`, so they get fresh IDs. The one
exception is opening the same page again while the draft already holds its rows (`fromPage` is that
page): the draft is left as it is, rows and IDs included. The window keys rows, captions, order and removals
by `rowId`.

**Sharing the draft is a compare-and-swap.** A share of the draft (`fromDraft: true`) may name the
revision it saw (`expectRevision`) and the fingerprint of the destination it showed
(`destinationFingerprint`); both are optional. The composer sends both; MCP's `share_page` sends only
`expectRevision`; a raw `page.share` may send neither. The fingerprint is a hash of where the
destination uploads: its connection as the destination check fingerprints it, and its Encrypted links
setting. A named revision must be the current one when the share starts. While the items are looked up
the draft is never held: set, add and discard go on. Then, on the resident's thread where every draft
write commits, admission checks that the draft is still exactly what it was when the share started
(the same revision, the same rows by `rowId` and source, in the same order) and, when a fingerprint was
named, that the destination's is unchanged, and admits the page from an **immutable snapshot** of those
rows, title, destination and Encrypt choice. `title`, `profileId` and `encrypt` given with the share
override the draft's own. Anything else is `page_draft_conflict` and nothing is admitted. Only one share of a revision runs at a
time; a second is `operation_busy`. **Discard** names the revision it confirmed the same way. A shared
draft is emptied once the page is admitted, unless it changed meanwhile or the emptied draft couldn't
be saved; the answer carries `draftRevision` only when it was emptied, which lets the window adopt the
empty draft by its revision.

The draft comes back into the composer only when the composer's draft is empty (no rows and no typed
title or caption): after a sensitive-check Cancel, the page's draft returns there and the window
reopens. Otherwise it stays on the page's History row behind **Edit page**.

## The composer

**Share as one page** is a sovereign window, `Share as one page — put.gd` (`src/ui/PageComposer.cpp`).
Like History, the editor and Review, it draws put.gd's own frame, with a compact header that reads
"Share as one page" (#2288); where the desktop draws the frame (`PUTGD_SYSTEM_DECORATIONS=1`) its
title bar names the window instead.
Under the title a quiet line says "The page keeps its own copies of these items." Closing the window,
Esc or a restart never loses the draft, and a row whose History record goes keeps its name and
caption.

**Size (#2288).** The window opens as tall as its items need and as wide as its content (the widest
row with its name whole, the band in one row), normally up to 85% of the screen's free height
(History's 880 px of a 1080p screen's 1,040) and 90% of its width; its minimum size wins over both.
On a 1080p screen at the default text size, one item with an ordinary name and caption opens a small
window, six show without scrolling, and twenty fill the 85% with a scrolling list.
History's **Share as one page** and **Add to page draft** give the window its rows before it shows,
so the desktop places it at that size. **Edit page** shows it when its request answers (the page's rows
in the draft, or a refusal) or after 300 ms, whichever comes first (late rows size it when they arrive); while a screen capture has
put.gd's windows hidden, it waits and comes back with them if the capture doesn't go ahead.
Once that first sizing has settled (the first read of the draft, and one second measurement of lines
that wrap), the window only grows while it's open: when items are added, or a note arrives after it
was sized. Typing a caption or removing a row never moves the band. A size the person sets by
dragging an edge stays the next time the window opens; maximizing or full screen is a state, not a
chosen size: restored, the window keeps sizing itself, unless the person had already set a size. `ui.page` state reports it as `window`
(`width`, `height`, `sizeChosen`, `listScrolls`).

### How it stays in step with the resident

The window holds no draft of its own beyond edits on their way to the resident:

- **One entry point.** Every answer that carries a draft (reads, Edit page, adds, saves, conflicts,
  Share and Discard) reaches the window through one function, `adopt()`.
- **The revision never goes back.** An answer older than the revision the window shows is ignored.
  Reads go one at a time and are numbered, so a repeated or older read never puts older facts (which
  items have copies, destination checks) back.
- **A full overlay of edits, a generation per field.** The person's unsaved changes (the title, each
  row's caption, the order, each removal, the destination and Encrypt) each carry a generation that
  every change raises, even a change back to an earlier value. A save records the generations it
  carried, and a field is clean only once a save carrying its latest generation is answered. When a
  newer draft arrives, the edits are laid over it and saved again. A typed caption whose row another
  writer removed is named: "The caption for NAME couldn't be kept; that item was removed."
- **Locked while Share or Discard is outstanding.** The draft's controls are read-only, and every
  `ui.page` edit is refused with `control_unavailable` ("The page is being shared. Wait for it to
  finish." or "The draft is being discarded. Wait for it to finish.").
- **Nothing before the first read.** Until the window has read the draft, agent edits that would only
  change the window's state are refused ("The page draft hasn't been read yet. Wait a moment, then try
  again."). `add` and `editPage` go to the resident themselves and work then. Share and Discard wait
  for the read too.
- **Share checks what the person saw.** Share flushes the edits, then refuses with
  `page_draft_conflict` when the saves brought another writer's change to the content, destination,
  Encrypt choice or items: "The draft's destination changed before it was shared. Check it, then
  select Share again."

### Getting there

- Select rows in History. **Share as one page** joins the selection bar, the batch menu, a single
  row's menu and the inspector's ⋯. Its tooltip is "Put the selected items on one page with one link",
  or "Start a page with this item" for one.
- While a draft exists (rows, or a typed title or caption), the action reads **Add to page draft**
  ("Adds to your page draft. Discard the draft in its window to start a new page."), and History's
  header shows **Page draft (N)**, which opens the composer.
- The action is disabled while an earlier add is still running, and when nothing selected can go on a
  page, then with the `pageAddable` reason as its tooltip and accessible description ("None of the
  selected items can go on a page." when the reasons differ). A single item's details show its reason as a quiet line under its actions only while
  a draft exists or after an add left it out.
- Items go in **capture order, oldest first**, files within a row in their own order. The same item
  can be added twice (a before and after). At most 500 History IDs go in one add.
- Rows that can't go on a page are left out and named: "2 left out: Reset a destination (a page),
  clip.webm (still uploading)." Past 50 items: "Pages hold 50 items. 3 weren't added: …". When nothing
  is added, the composer doesn't open and History's status says "Nothing to add." with the reasons.
- After an add, the new rows are marked for a moment and the status says "Added 3 items (7 total)."
  with **Replace the earlier 4**, which removes the rows that were there before the add.

![History: three selected items with Share as one page in the selection's actions](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/08674cce5e909e37ca713a4f1f779de6a5d55714/records/2026-12-01-share-as-one-page-2217/pictures/01-after-history-selection.png)

### The window, top to bottom

1. **Title** field, placeholder "Title (optional)", accessible name "Page title", at most 120
   characters.
2. **Item list**: each row has its step number, a 64 px thumbnail (the History preview of the file
   that will be used), the file name and size, and a caption field (placeholder "Caption (optional)",
   accessible name "Caption for item 2, NAME", growing to three lines then scrolling; a count appears
   past 850 characters). In fixed slots: **Move up** and **Move down** (Alt+Up and Alt+Down, also from
   inside the caption; focus stays on the moved row), the drag handle ("Drag to reorder") and
   **Remove**. The row's context menu adds **Move to top** and **Move to bottom**. The wheel over a
   caption scrolls the list unless the caption is focused and has more to scroll.
   A row with no copy keeps its caption, read-only, reads "No copy left", and its tooltip says why:
   "put.gd keeps uploaded files for 7 days unless Keep a local copy is on, and can't download them
   back." (the days are `retention.failedArtifactDays`), "The local copy moved, so it can't go on a
   page.", "The local copy changed since it was captured, so it can't go on a page.", or the covered
   reasons [above](#covered-items). Only **Remove** works on it.
   An empty list says "No items yet. Select items in History, then select Share as one page." (or
   "…then select Add to page draft." once the draft has a title) with **Open History**.
3. **Blocking reasons** sit right above the band. Each says what stops Share, and one **Open
   Destinations** serves every reason about the destination ("Open Destinations to test", "Open
   Destinations to unlock").
4. **Bottom band**: **Discard draft** (it reads **Discard draft…** when it will ask), **To** (a
   `Ui::choiceBox()` of every destination whose type can show pages; in its list one whose check hasn't
   passed reads "Team bucket (S3) (not checked)" or "(check failed)"), the **Encrypt** toggle (reading
   **Encrypt (passphrase)** on a passphrase destination), the content total ("5 items · 12.4 MB", its
   tooltip "Upload size: 16.6 MB (pages store content as text)"), and **Share** (tooltip "Share page
   (Ctrl+Enter)"). Share is never the default button, so Enter in the title never shares. On narrow
   windows the band wraps into two rows.
5. **Notes** under the band, one line per fact, only while true.

| Line | When | Share |
| --- | --- | --- |
| "Run Test upload and link for Team bucket (S3). It must pass before you can share a page." | The destination's check is untested or changed | Disabled |
| "Team bucket (S3) can't show a page. " + the check's reason | The check failed | Disabled |
| "The Encrypted links passphrase isn't loaded. Unlock it in Destinations." | Encrypt is on and the passphrase is locked | Disabled |
| The toggle's reason | Encrypt is on and the destination can't encrypt pages any more | Disabled |
| "This page holds 71.2 MB. Pages hold up to 64 MB. Removing clip.webm (12 MB) is enough." (plus " Or share the recording on its own." when an item is a recording) + **Remove clip.webm** | Over the limit: the one smallest item whose removal fits, preferring one without a caption, else the largest few, each checked against the whole bundle without it | Disabled |
| "clip.webm (80 MB) is over the 64 MB page limit, so it can't go on a page. Share it on its own." | An item over the limit by itself; Remove is offered only when the rest fits | Disabled |
| "This uploader takes pages up to 12 MB." in place of "Pages hold up to 64 MB." | A custom uploader that sends files as text | Disabled |
| "1 item has no copy left." + **Remove it** / "5 items have no copy left." + **Remove those** | Any row with no copy | Disabled |
| "The captions and names are too long for one page. Shorten some captions." | The manifest is over 256 KiB | Disabled |
| "None of your destinations can show a page. Pages need an S3, Cloudflare R2, Backblaze B2, WebDAV or custom uploader destination, or SFTP with a Link address." | No destination type can | Disabled |
| "The destination this draft was going to is gone. Choose another destination." / "Team bucket can't show a page any more. Choose another destination." | The draft's own destination was removed or can't take pages now; put.gd never switches it | Disabled |
| "Couldn't save the draft. …" + **Try again** | The last save failed | Disabled |
| "Anyone with the link can open this page." / "Encrypted. Only someone with the full link can open it." / "Encrypted. It also needs the passphrase." | Always, first | — |
| "This page isn't encrypted. Anyone with the link can open it. 2 items were uploaded encrypted (a.png and b.png)." (or "to Proton Drive"), with the warning glyph | Encrypt is off and an item's own upload was encrypted or went to Proton Drive | — |
| "Proton Drive can't show a page, so this page goes to Team bucket (S3)." | The default destination can never take pages, so the first that can is chosen | — |
| "This uploader has no deletion URL, so put.gd can't delete the page later." | Custom uploader without one | — |
| "Sharing makes a new link. The earlier page stays until you delete it." | The draft came from **Edit as new page** | — |
| "Added 3 items (7 total)." + **Replace the earlier 4** / "2 left out: …" / "Pages hold 50 items. …" | After an add, until the next change | — |

**Open Destinations** opens Settings at that destination's **Encrypted links** card, focused on
**Test upload and link** or the passphrase; with no destination that can show a page it opens
Settings → Destinations. The composer follows the check and the passphrase live.

**Destination and Encrypt defaults.** **To** starts on the draft's own destination when it has one,
else on the capture default when its type can show pages, even when its check hasn't passed (Share
then waits; put.gd never switches to another bucket on its own). Only when the default can never show
a page does it start on the first destination that can. **Encrypt** starts at the draft's own choice
when the user made one, else at the destination's mode, or on when an item was uploaded encrypted or
to Proton Drive and the destination can encrypt. **Edit as new page** of an encrypted page starts with
Encrypt on. A choice that can't be honoured disables Share with the toggle's reason; it is never
quietly weakened.

**Share** is accepted by the resident first; only then does the composer close. The page is then an
ordinary operation: the tray shows it, the link goes to the clipboard as configured, and the finished
notification says "Page link copied" or "Encrypted page link copied" ("Page link copied to
clipboard.", plus "Send the passphrase separately." with a passphrase), or "Upload complete" when the
link wasn't copied.

**Discard draft…** asks only when the title or a caption has text ("Discard this draft? Its title and
captions are lost." **Discard** / **Cancel**). **Remove** on a captioned row, **Remove those** and
**Replace the earlier 4** ask the same way ("Remove this item? Its caption is lost."). Esc closes the
window and keeps the draft.

**Edit page** (a page that failed before it was shared) and **Edit as new page** (a shared page) open
the composer with the page's title, items, captions, destination and Encrypt choice, rebuilt from the
page's own manifest (`page.inspect`), so no row goes missing. Each row's bytes come from the page's
retained bundle, sliced by the manifest's sizes (no key or decryption needed), else from a copy the
page kept in its own folder, else from the item's own sources **only when** they match the SHA-256 the
page recorded. A redacted item never comes back as its original. When the draft already holds this page's
rows, both open it as it is. With another draft holding items or typed text, both change nothing and
the status says "Share or discard this draft first, then select Edit as new page again." (or Edit
page). Pages are never changed in place. History's **Edit as new page** says "Some items have
no copy left." in its tooltip when put.gd already knows (`page.missingCopies`). Once a failed page's
draft is shared again, its row loses its recovery button and says "Shared again as a new page".

## History

- A page is one History entry in **Other files**: the first image item's preview with a `page-stack`
  badge, or the type glyph; its title or "Page · 5 items" as its name; the lock glyph when encrypted;
  and its content size.
- Details reuse the inspector: the link bar, then **Open**, **QR code**, **Edit as new page** and ⋯
  (**Forget key…** when encrypted), then the first five items in order with their captions clamped to
  two lines and **Show all N items**, then the summary ("Stored at the destination: 5.7 MB (pages store
  content as text)"), and **Delete from destination…**. Image actions and the local-copy hint aren't
  shown for a page.
- A failed page's row is labelled **Page not shared** when it was never built, and the inspector names
  its failure code after the headline. A narrow gallery tile gives a short cause ("Item 3 changed",
  "Item 3 has no copy left", "Over the page limit"). Its recovery button is **Edit page** when it
  failed before its upload started or its built file was cleaned up, and **Retry upload** when its
  built page failed to upload and is still there.
- **A page row drags its link, never a file**: `text/uri-list` and `text/plain` carrying the full link,
  an encrypted page's key included. The page's private bundle is not the page, and a page keeps no
  local copy.
- History's pager says "Items 51–100 of 236", because "Page 2 of 5" would read like a put.gd page.

![A shared page in History, with its items and captions in the details](https://raw.githubusercontent.com/patrick-hudson/put.gd-evidence/08674cce5e909e37ca713a4f1f779de6a5d55714/records/2026-12-01-share-as-one-page-2217/pictures/04-history-page-details.png)

## Agents: session methods, CLI and MCP

One validated command model serves the window, the session methods, `putgd-cli` and the MCP helper.
The method contracts are in the [CLI reference](../automation/cli.md#share-as-one-page) and the tools in
the [MCP helper](../automation/mcp.md#share-as-one-page); this is the summary.

| Session method | What it does |
| --- | --- |
| `page.share` | Shares `items` (1–50 `{historyId, caption?}`) or the saved draft (`fromDraft: true` with `expectRevision` and `destinationFingerprint`), with optional `title`, `profileId`, `encrypt` `{enabled, passphrase?}` and `sensitiveText`. Answers `{operationId}` or refuses before anything is built |
| `page.inspect` | A page's title, items, `encrypted`, `encryptRequested`, `contentBytes` and `pageBytes`, from put.gd's own record |
| `page.draft` | `get`, `set` (with the `revision` it read) or `discard` (optionally with the revision it confirmed) |
| `page.addToDraft` | Appends History items oldest first; answers the draft plus `added`, `leftOut` and `overLimit` |
| `ui.page` | Drives the composer as a person does and answers its state |
| `ui.history` | Adds `sharePage`, `editPage`, `openPageDraft` and `showAllPageItems` |

`ui.snapshot` carries `pageDraft` `{revision, rows, typed}`, which History's **Page draft (N)** and
an open composer follow. A `ui.page` command the window doesn't answer within its 10-second deadline
ends `ui_command_timeout` with `details.outcomeUnknown: true`: the draft may have changed, and a
share may still go ahead, so the caller checks `page.draft get` and History before trying again.
`putgd-cli page share` and `putgd-cli page inspect` wrap the first two; MCP has `share_page`,
`inspect_page`, `page_draft` and `drive_page_composer`.

## Out of scope

- Pages over 64 MB of content, and the two-file form for pages.
- Changing a shared page in place, or adding to it later.
- Pages that link to items' existing uploads; downloading items back from destinations.
- Download all as a zip.
- Click-recorded step guides (KDE and Budgie give no press position).
- Pages on Nextcloud, Proton Drive and SFTP without a Link address, and pages over plain http.
- Markdown or HTML in captions. A Pages value in History's File type filter.

## Testing

The suites keep only tests whose failure would be silent and costly:

- `encrypt_format_contract`: page vectors (encrypted and plain) build to fixed bytes and open; bad
  sizes, a too-large manifest, a plain form whose type isn't a page and an over-64 MB bundle are
  refused; every earlier viewer pin still parses, and with `putgd-cli open` a plain or encrypted album
  made with an earlier viewer that shows albums still opens as an album.
- `tests/encrypt/browser_vectors.py`: both page forms open in headless Firefox and Chromium, every item
  renders in order with its caption as text, an item that fails read-back leaves the others shown, and
  the page fetches nothing but itself.
- Integration through the real helper and pipeline: an item that changed after Share uploads nothing
  and names the item; Retry sends the same page bytes and never rebuilds; cleanup keeps pinned sources;
  a covered item goes into the page and no rebuild brings back its original, also when its covered copy
  couldn't be saved; pages refuse on Nextcloud and Proton; Keep a local copy doesn't archive the page; a
  plain page isn't recorded as encrypted; a share of a draft that moved on, or to a destination that
  changed, is refused.
- GUI: the draft's sync rules under concurrent writers, Share's disabled reasons, and a dragged page row
  carrying only its link.
- Live: one page per destination type that can show pages, opened in browsers and deleted, recorded on
  #2217.
