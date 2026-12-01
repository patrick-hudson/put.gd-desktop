# Share as one page

Status: **draft design for review** (#2179). Nothing here is built yet.

Share as one page turns several History items into **one link**. The user picks the items,
puts them in order, adds a caption to any of them and an optional title, and put.gd uploads
one page that shows them all, in that order, with their captions. The link is plain or
encrypted, like any other upload. The page is put.gd's existing recipient viewer
([encrypted links](encrypted-links.md#the-viewer-page)), so there is still no put.gd server and
no account. A titled, captioned page is also a step guide: "1. Open Settings", "2. Choose
Destinations", and so on. It is one feature with one name.

```
https://files.example.com/Q7mz2PaX0bLk.html#v1.Rk2c8w…   encrypted page
https://files.example.com/Q7mz2PaX0bLk.html              plain page
└── one object at the destination (two above 64 MB) ┘
```

## The decision that answers the hard questions

**A page carries its own copy of every item.** put.gd writes the items' bytes into the page
(or, above 64 MB, into one data file beside it) and uploads that page as **one ordinary upload
item**. It never links to the items' earlier uploads.

The council's kill rule asks what happens when one item fails and what deleting the page does,
for every destination. With per-item objects, each destination would need its own answer for a
page that points at N objects, some missing, some expired, some on another destination, some
deleted later. With a self-contained page there are no N objects:

- **One item can't fail at the destination**, because items are never sent on their own. An
  item fails only locally, while the page is built, and then **nothing is sent** (see
  [failure](#when-something-fails)).
- **Deleting the page** is the existing **Delete from destination** of one upload: the page, then
  its data file when there is one. Every destination already has an honest, journaled answer
  for that, including the data file's own checkpoint and `encrypt_data_left`
  ([encrypted links, History](encrypted-links.md#history)).
- **The page never breaks later.** Deleting an item, its expiring link running out, its
  destination being removed or its key being forgotten doesn't change a page already shared.
- **Items don't need to have been uploaded.** A local-only capture can go on a page.

What this costs, stated plainly:

- **Storage twice.** An item that was already uploaded is stored again inside the page. Pages
  are usually a few screenshots, so this is small; a page with recordings in it can be large.
- **A size limit.** A page holds at most 2 GB in total, the limit of the container format.
  Above 64 MB it needs the two-file form, which only some destinations serve
  ([where it works](#where-it-works)).
- **Deleting an item doesn't take it off a page.** put.gd says so where it matters
  ([deleting](#deleting)).

The alternative, a page that links to each item's own upload, was rejected: it would leak the
items' plain links into an encrypted page, it can't work where links expire (presigned S3/R2,
authorized B2) or where put.gd can't host a page next to them (Proton Drive), every item would
need CORS or a same-origin fetch, and partial failure and deletion would be N separate
journaled outcomes per destination.

## The page format

### Inside the container: a bundle

The encrypted container format stays **version 1, unchanged**
([format version 1](encrypted-links.md#format-version-1)). A page is simply a "file" of a new
type that the viewer knows how to show:

- The plaintext metadata is `{"name":"<title or 'put.gd page'>.putgd-page","size":N,"type":"application/vnd.putgd.page"}`.
- The file's bytes are a **bundle**: a u32 big-endian length, a manifest JSON of at most
  256 KB, then each item's bytes one after another, in order, with nothing between them.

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
| `name` | The item's file name as History shows it, 1 to 200 characters, `/`, `\` and control characters replaced with `_` |
| `type` | The item's MIME type as History records it |
| `size` | Bytes, whole number; the sizes add up to the bundle length after the manifest exactly |
| `caption` | 0 to 1,000 characters, plain text; line breaks kept, shown as text, never as HTML or Markdown |

A bundle whose sizes don't add up, or whose manifest breaks any rule, opens nothing: the viewer
says "This page is damaged." The bundle, like any encrypted file, opens only whole. AES-GCM
chunks already refuse any change, cut or reordering.

### The plain page

A plain page is the same pinned viewer with the same bundle, **not encrypted**. It needs two new
forms of the one data element (the viewer gets its new SHA-256 pin through
`tools/encrypt/pin_viewer.py` as a reviewed change):

| Form | Data element |
| --- | --- |
| Plain, one page | `<script id="putgd-sealed" type="application/octet-stream" data-form="plain-inline">` + base64 of the plaintext stream (u32 metadata length, metadata, bundle) + `</script>` |
| Plain, page and data file | `data-form="plain-split" data-bin="NAME.bin"`, `connect-src 'self'`, and `NAME.bin` holds the same plaintext stream |

The viewer accepts the plain forms **only** when the metadata's `type` is
`application/vnd.putgd.page`. A single plain file never becomes a page: an ordinary upload of one
file stays the file itself. A plain page whose link carries a `#v1.` fragment, or an encrypted
page opened without one, says "This link is incomplete." as today. The CSP, the blob-only
images and media, and "anything not shown only downloads" stay exactly as they are.

Plain means what an ordinary upload means: anyone who can read the bucket can read the page, its
captions and its file names. It gets the same random 12-character name as an encrypted page, so
the object name says nothing about the content.

### Building the page: the page job

The resident never reads the items' bytes into its own memory ([memory strategy](memory-strategy.md)).
The existing `putgd-cli --encrypt-job` child gains a page request: the resident sends the
manifest, the list of item paths with their exact sizes, `encrypt` true or false, the form, the
outputs it created (as for an encrypted file, `O_CREAT|O_EXCL|O_NOFOLLOW`, mode 0600) and the
passphrase when there is one. The child streams the items into the container (or the plain
stream), reads exactly each stated size, and answers with the key (encrypted only) and each
output's size and SHA-256. Everything in [process boundaries](encrypted-links.md#process-boundaries)
holds: cleanup by device and inode, 30-minute deadline, cancel, no secrets on a command line.
The resident links nothing new, and the plain path needs no OpenSSL at all, but one job keeps one
set of rules.

Each item is a History file record (History rows group the files of one operation; a row's files
all count). Its bytes come from the same source History uses for **Save as** and previews: the
retained original under `artifacts/<operationId>/`, or else an unchanged local copy (`local.path`,
its recorded size and modification time still matching). An item with neither can't be added
([the composer](#the-composer)).

This is the design's main limit, and it is honest about it: put.gd keeps an uploaded file's
original only until artifact cleanup retires it, `retention.failedArtifactDays` after the capture
(7 days by default) or at **Clear temporary files**, and keeps a local copy only with **Keep a
local copy** on (off by default). So by default a page can hold captures from the last week. put.gd
never downloads an item back from its destination to build a page; History doesn't download cloud
files, and a download path for every provider (Proton and encrypted items included) is a second
feature.

## Where it works

A page needs a destination whose links open an HTML page in a browser. That is exactly what the
encrypted-link Test check already proves (HTTP 200, `text/html`, no attachment disposition, the
uploaded bytes unchanged, https) ([the Test check](encrypted-links.md#the-test-check)), so a page
uses the same provider capabilities and the same check, **plain or encrypted**. No new Settings,
no new check. The check runs on every passed **Test upload and link** whatever the Encrypted links
mode is, so a destination that has passed a Test since #2079 is ready.

| Destination | Pages | Above 64 MB (page and data file) | One item fails | Delete the page |
| --- | --- | --- | --- | --- |
| **S3 / R2, public links** (Link domain, public bucket, r2.dev) | Yes, after a passed check | Yes, up to 2 GB | Can't happen remotely. A local item failure stops the page before anything is sent | Page, then data file, each with its checkpoint, conditional delete and `encrypt_data_left` when the second didn't go |
| **S3 / R2, expiring links** | Yes, up to 64 MB. The page's link expires like any presigned link; **Refresh and copy link** works, and an encrypted page keeps its `#` key across the refresh | No: `page_split_unavailable` before anything is sent | As above | One object, deleted like any upload |
| **Backblaze B2, public** | Yes | Yes | As above | As S3 public |
| **Backblaze B2, authorized links** | Yes, up to 64 MB, link expires as today | No: `page_split_unavailable` | As above | One object |
| **WebDAV with a Link address** | Yes, when the server serves `.html` as `text/html` (the check proves it) | Yes. A data file over 256 MB on a server without strong ETags (Apache mod_dav) can't be deleted safely; the deletion says so **before it starts** and leaves only that file, as for encrypted links | As above | Page, then data file; `encryptDataKept` where it can't be deleted safely |
| **Nextcloud** | **No.** "Nextcloud share links download HTML files instead of opening them, so a page can't open there." | — | — | — |
| **SFTP with a Link address** | Yes, when the web server serves `.html` as `text/html` | Yes | As above | Page, then data file, via the SFTP delete path |
| **SFTP without a Link address** | **No.** "Pages need a Link address for this destination." | — | — | — |
| **Custom uploader (HTTP)** | Yes, up to 64 MB, only after the check passes. The server names what it stores | No: the page must name its data file, and the server names objects | As above. An unknown upload stays unknown, and a Retry may leave a second copy, as for any custom upload | Only when the upload returned a deletion URL. Without one the page reports **Safe removal unavailable** and **Remove from History only**, as any custom upload does. The composer says this before sharing (see below) |
| **Proton Drive** | **No.** Proton share links open Proton's own viewer, which doesn't run a page. "Proton Drive can't open a put.gd page." | — | — | — |

Where pages aren't offered there is no half-feature: the destination doesn't appear in the
composer's list, and when no destination can take a page the composer says so (below).

**The custom uploader deletion line.** A custom uploader may return no deletion URL. When the
destination's last Test reported no deletion URL (`deletionOffered: false`), the composer shows
under the destination: "This destination can't delete pages from put.gd. Delete them on the
server." That is a stated fact, not a confirmation. Share still works with one click.

## When something fails

There are no confirmation dialogs, no "uploading…" notice and no undo, so failure has to be
honest and recoverable on its own ([no consent machinery](voice.md#rules)). A page fails in one
of four places.

| Where | What happens | What the user sees | Recovery |
| --- | --- | --- | --- |
| **Composing** (an item's file is gone, a destination can't take pages) | The **Share** button stays available; the problem shows on the row or under the destination before a press | Row: "No copy left on this computer. Remove it to share the rest." Destination line: the provider's reason | Remove the row, or pick another destination. Nothing was sent |
| **Building** (an item changed or vanished after Share, the total passed 2 GB, 64 MB where no split, the helper failed) | The item fails before anything is sent, with its code. Its operation keeps the full manifest | History row **Upload failed**, the reason naming the item by position and name: "`page_item_changed` Item 3 (clip.webm) changed after you shared, so the upload didn't start. Select Edit page to fix it." | **Edit page** reopens the composer with the same items and captions. **Retry upload** builds again from the same files; it fails the same way until the file is back or the row is removed |
| **Uploading** (network, permissions, the destination refused) | Ordinary upload failure of one item | The usual failed upload, `Upload failed`, with the provider's reason | **Retry upload** sends the **same** page bytes, so the link is the same and an encrypted page keeps its key. Nothing is built again |
| **Unknown** (put.gd quit or the reply was lost mid-upload) | Ordinary unknown upload | **Upload status unknown** | Reconciled before any resend as today; a custom uploader may leave a second copy and says so |

In the two-file form the data file uploads first, under its own name with a conditional
create, then the page; a failure between the two is the existing encrypted-link journal
(`encrypt.data`), now used by plain pages as well.

A partial page is never uploaded. The page lists every item it was given or the upload doesn't
start. There is no "skip the missing item and share the rest" automatically, because a step
guide missing step 3 is wrong in a way the sender would not notice. The user removes it
themselves in one click.

## Deleting

| Action | Effect | What put.gd says |
| --- | --- | --- |
| **Delete from destination** on the page | Deletes the page, then its data file, exactly as an upload of one file. The items' own History entries, files and uploads are untouched | The existing confirmation names the page and its destination. For a page: "Deletes this page. The items on it keep their own History entries and uploads." |
| **Delete from destination** on an item that is on a shared page | Deletes that item's own upload only | The confirmation adds one line, once per page: "It's also on the page "Reset a destination", which keeps its own copy. Delete that page too to take it down." with that page's title (or "1 page" counts) |
| Removing an item from History (Clear history records, Remove from History only) | Nothing changes on any page | Nothing new |
| **Forget key** on an encrypted page | As for any encrypted link: put.gd forgets the key, the page stays at the destination until deleted | As today |
| A page's own History entry removed by retention | As for any upload whose deletion progress doesn't matter | As today |

The page's operation records the History IDs of its items, so the second row can be shown. It
records them only for that line and for **Edit page**; nothing else depends on them, and an item
that no longer exists is skipped.

## The recipient

The recipient opens one link. Plain pages open at once; encrypted pages decrypt first, asking for
the passphrase if there is one, exactly as today.

- **Header:** the title, or "put.gd page" when there is none, and "N items · size".
- **Items, one after another in a single column**, each with its step number ("1", "2", …) and
  caption **above** the item, so a step guide reads instruction-then-picture:
  - images fit the column width and at most 80 % of the screen height; a click switches that
    image between fit and actual size, as the viewer does now;
  - videos and audio get the browser's player, with no autoplay;
  - text up to 4 MB shows as text;
  - anything else shows a file card with its name, size and **Download**.
- **Download** for each item, beside its number. No "Download all" (a zip in the browser is
  more code than it earns).
- **Desktop:** the column is at most 960 px wide, centered.
- **Phone:** the same column at full width with 12 px gutters, captions wrap, images fit the
  width, and actual-size scrolls sideways inside the item only.
- Images and media get their blob URL only as they come near the screen
  (`IntersectionObserver`), so a 40-item page doesn't decode everything at once.
- **Too large for the browser:** the existing read-back check runs on the whole bundle. When it
  fails the page offers **Save to file** for the bundle as now, and says "This page is too large
  for this browser. Open the link in Firefox, or use putgd-cli open."

`putgd-cli open LINK --output DIR` opens a page by writing each item as `NN-name` into `DIR` (a
new, empty folder it creates) and `page.json` with the title and captions. It verifies the pinned
viewer byte for byte first, for plain pages too.

## The composer

**Share as one page** is a sovereign window (`Share as one page — put.gd`) opened from History.
It holds one draft at a time. Wireframes: [wireframes](share-as-one-page-wireframes.png).

How to get there:

- In History, select two or more rows (History already allows extended selection). The batch menu
  ("N selected", `HistoryWindow::showRowMenu`) and the selection strip beside **Copy links** gain
  **Share as one page**. A single row's menu gains it too: a row of one file makes a captioned page
  of one picture, a row of several files (a folder or batch upload) starts with all of them. Items
  go in the order History shows them, newest first, ready to reorder.
- With the composer open, the same History action reads **Add to page** and appends the
  selection to the end. That is the only mode, and it shows in the label. Closing the composer
  ends it.

The window, top to bottom:

1. **Title** field, placeholder "Title (optional)".
2. **Item list**, in page order. Each row: the step number, a 64 px thumbnail (the History
   preview), the file name and size on one line, a caption field (placeholder "Caption
   (optional)", grows to three lines then scrolls), and at the right a drag handle, **Move up**,
   **Move down** and **Remove** icon buttons. Rows reorder by dragging the handle, by the buttons,
   or with Alt+Up and Alt+Down on the focused row. A row whose source is gone shows the reason in
   its place and is the only state with error colour: "No copy left on this computer. Remove it to
   share the rest." Its tooltip names why (cleanup after 7 days, or the local copy moved).
3. **Bottom band**: the destination (a `Ui::choiceBox()` listing only destinations that take pages,
   preselected on the default destination when it does, else the first that does; a plain label
   when there is just one), the **Encrypt** toggle with the same rules as the editor's
   (On only where the destination passed the check; hidden where it can never encrypt), the total
   size ("5 items · 12.4 MB"), and **Share**, the default button (Ctrl+Enter).

Under the band, at most one line, only when true:

- "2 of these items were shared as encrypted links. This page isn't encrypted." when Encrypt is
  off and any item's own upload was encrypted. The toggle starts **on** in that case when the
  destination can encrypt; the line explains the state if the user turns it off. No dialog.
- The custom uploader deletion line above.
- "Over 64 MB. %1 can't take a page this large." when the total needs the two-file form and the
  destination can't serve it, with Share disabled and the reason as its tooltip.
- When no destination can take a page: "None of your destinations can show a page. Pages need an
  S3, R2, B2, WebDAV or SFTP destination with links, or a custom uploader, that passed Test upload
  and link." with **Open Destinations**. Share is disabled.

**Share** closes the composer at once and the page becomes an ordinary operation: the tray shows
the upload, the link goes to the clipboard as configured, and the finished notification says
"Page link copied" ("Encrypted page link copied", plus "Send the passphrase separately." with a
passphrase). The draft is held in the operation from the moment Share is pressed, so a failure
never loses captions.

**Closing** the composer with items in it keeps the draft for the rest of the session: reopening
**Share as one page** with nothing selected brings it back. A quit loses an unshared draft;
that is stated in the user guide, not on screen.

Limits: 50 items, 2 GB total. **Add to page** past 50 adds the first ones that fit and the status
line says "Pages hold 50 items. 3 weren't added."

## History

- A page is one History entry: the thumbnail of its first image (or the first item's type glyph)
  with a small stacked-pages badge from IconArt (new glyph `page-stack`), the title or "Page · 5
  items" as its name, and the usual lock glyph when encrypted.
- Its details pane lists the items in order with their captions, read from the operation's
  manifest, and offers what any upload offers (**Copy link**, **Open in browser**, **Show QR
  code**, **Delete from destination**, **Forget key**, **Retry upload**) plus **Edit page**.
- **Edit page** opens the composer with the same title, items and captions. Sharing it makes a
  **new** page with a new link; the old page stays until the user deletes it. Pages are never
  changed in place, because a shared link must never start showing something else.
- A **Pages** filter value is added to the file-type filter, not a new sidebar category.

## Agents: session methods, CLI and MCP

One validated command model serves the window, the session methods, `putgd-cli` and the MCP
helper ([MCP must drive new features](../automation/mcp.md)).

| Session method | Parameters | Answer |
| --- | --- | --- |
| `page.share` | `items` (1–50 `{historyId, caption?}`), optional `title`, `profileId`, `encrypt` `{enabled, passphrase?}` | `{operationId}`, or a refusal before anything is built: `page_item_unavailable` (with `details.index`), `page_unavailable`, `page_check_required`, `page_split_unavailable`, `page_too_large`, any `encrypt_*` refusal |
| `page.inspect` | history `id` of a page | `title`, `items` (`historyId` when known, `name`, `type`, `size`, `caption`), `form`, `encrypted` |
| `ui.page` | `action`: `open` (optional `historyIds`), `inspect`, `add`, `move` (`from`, `to`), `remove`, `caption` (`index`, `text`), `title`, `destination`, `encrypt`, `share`, `close` | The composer's state: rows, per-row problem, destination, toggle `shown`/`available`, status line, `shareEnabled` and its reason |

`putgd-cli page share ID[:CAPTION]… [--title T] [--profile ID] [--encrypt [--passphrase-file F]]`,
`putgd-cli page inspect ID`, and `putgd-cli open` as above. The MCP helper gets `share_page`,
`inspect_page` and `drive_page_composer`, strict like its other tools. `history.detail` of a page
carries `page: {title, itemCount, form}`.

Error codes go into [failure codes](../user/errors.md) in the documentation PR:
`page_item_unavailable`, `page_item_changed`, `page_unavailable`, `page_check_required`,
`page_split_unavailable`, `page_too_large`, `page_damaged` (CLI open).

## Out of scope (final, not follow-ups)

- Changing a shared page in place, or adding to it later.
- Pages that link to items' existing uploads.
- Download all as a zip.
- Click-recorded step guides (dropped by the council: KDE and Budgie give no press position).
- Pages on Nextcloud, Proton Drive and SFTP without a Link address.
- Markdown or HTML in captions.

## Testing

- `encrypt_format_contract`: a page vector (encrypted and plain, one-page and two-file) builds to
  fixed bytes, opens, and refuses bad sizes, a too-large manifest, a plain form whose type isn't
  a page, and a plain page with a key.
- `tests/encrypt/browser_vectors.py`: the four page forms open in headless Firefox and Chromium,
  every item renders in order with its caption as text (a caption holding `<img onerror>` stays
  text), and the page fetches nothing but itself and its one `.bin`.
- Integration through the real helper and pipeline: an item that vanished after Share uploads
  nothing and names the item; Retry sends the same page bytes; two-file page delete leaves
  `encrypt_data_left` when the data file stays; a page refuses on Nextcloud and Proton.
- GUI: the composer's reorder by keyboard, the status lines, the encrypted-item nudge, and
  `ui.page` driving every action.
- Live: one page per destination type that takes pages, opened in Firefox, Chrome and a phone
  browser, then deleted, recorded on the code PR.
