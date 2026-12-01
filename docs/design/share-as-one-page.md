# Share as one page

Status: **draft design for review** (#2179), revision 2. Nothing here is built yet.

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

**2. A page is always one file, at most 64 MB.** The page is the viewer's one-page form
([forms and limits](encrypted-links.md#forms-and-limits)). Pages never use the two-file form
(page plus `NAME.bin`), plain or encrypted.

Together they mean a page is one object at the destination, whatever the destination:

- **One item can't fail at the destination**, because items are never sent on their own. An
  item fails only on this computer, while the page is built, and then **nothing is sent**
  ([when something fails](#when-something-fails)).
- **The page upload fails or succeeds as one file.** A failed upload left nothing published; an
  unknown one is reconciled like any unknown upload. There is no data file that could stay
  behind when the page didn't go, and none that a deletion could leave.
- **Deleting the page** is the existing **Delete from destination** of one upload, with that
  provider's own effects and confirmation ([deleting](#deleting)).
- **Changes to the original items don't change a shared page.** Deleting an item, its link
  expiring, its destination being removed or its key being forgotten leaves the page as shared.
- **Items don't need to have been uploaded.** A local-only capture can go on a page.

What this costs, stated plainly:

- **64 MB per page.** That holds dozens of screenshots or a short clip; it doesn't hold a long
  recording. A recording too large for a page is shared on its own, as today. The 64 MB is the
  page's content as the viewer counts it: the items, the captions and the manifest.
- **Storage twice.** An item that was already uploaded is stored again inside the page.
- **Only recent items, by default** ([where the bytes come from](#where-the-bytes-come-from)).
- **Deleting an item doesn't take it off a page.** put.gd says so in the item's delete and
  revoke confirmations ([deleting](#deleting)).

Rejected alternatives, for the record:

- *A page that links to each item's own upload.* It would put the items' plain links inside an
  encrypted page; it can't work where links expire (presigned S3/R2, authorized B2) or open in
  another viewer (Proton Drive, Nextcloud); every item would need a same-origin fetch; and
  partial failure and deletion would be N separate journaled outcomes per destination.
- *Pages over 64 MB in the two-file form.* A data file that uploaded while its page didn't, or
  that a deletion couldn't remove, would hold every item of a plain page in the clear, and the
  existing data-file journal and its messages are written for ciphertext
  (`HistoryService.cpp:262`, `:550-557`). Not worth it for the few pages that big.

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
| `name` | The item's file name as History shows it, 1 to 200 characters, `/`, `\` and control characters replaced with `_` |
| `type` | The item's MIME type as History records it |
| `size` | Bytes; the sizes add up to the bundle length after the manifest exactly |
| `caption` | 0 to 1,000 characters, plain text; line breaks kept, shown as text, never as HTML or Markdown |

The whole bundle (4 + manifest + items) must fit the one-page limit (`inlineLimit`, 64 MiB), and
the composer counts it exactly that way. A bundle whose sizes don't add up, or whose manifest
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
WebCrypto, so the viewer's secure-page check and its key handling apply to encrypted forms only;
a `#…` fragment on a plain page is ignored. Its own minimum-length check replaces the
encrypted form's header-plus-tag minimum. The CSP, blob-only images and media, and "anything
not shown only downloads" stay as they are.

Plain means what an ordinary upload means: anyone who can read the bucket can read the page, its
captions and its file names. Its object name is random, as for encrypted pages (12 letters and
digits), except on a custom uploader, whose server names what it stores.

### The viewer changes, and links already shared

`viewer.html` changes for the first time since #2079, so it gets a new SHA-256 pin through
`tools/encrypt/pin_viewer.py`. Pages already shared carry their own copy of the old viewer and
keep opening in browsers. `putgd-cli open` verifies a page against the pinned viewer byte for byte
(`EncryptPage.cpp:24-27`, `:52`), so it must keep accepting the old one: `EncryptPage` keeps every
released viewer's pinned prefix, suffix and SHA-256, `parsePage` tries each, and `pin_viewer.py`
appends a new pin instead of replacing the last. Plain and page forms are accepted only with the
new viewer.

What changes in the viewer:

- The static shell no longer says "Encrypted link": the title and heading start empty, and the
  footer is set by the script, "Encrypted with put.gd. Decrypted in this browser." for
  encrypted forms and "Shared with put.gd." for plain pages. `<noscript>` says the page needs
  JavaScript, without claiming encryption.
- The page renderer (below), the plain form, and per-item read-back.

### Building the page: the page job

The resident never reads the items' bytes into its own memory ([memory strategy](memory-strategy.md)).
The existing `putgd-cli --encrypt-job` child gains a page request: the manifest, each item's path
with its exact size and SHA-256, `encrypt` true or false, the output path the resident created
(`O_CREAT|O_EXCL|O_NOFOLLOW`, mode 0600) and the passphrase when there is one. Its request limit
rises from 64 KiB to 512 KiB for page requests only (`EncryptJobMain.cpp:51`). The child streams
the items into the container, or into the plain stream, hashing each as it reads, and refuses
an item whose size or SHA-256 differs (`page_item_changed`, with its index). It answers with the
key (encrypted only; a plain job makes no key and `EncryptJob` doesn't ask for one) and the page's
size and SHA-256. Everything in [process boundaries](encrypted-links.md#process-boundaries) holds:
cleanup by device and inode, 30-minute deadline, cancel, no secrets on a command line.

### Where the bytes come from

Each item is a History file record. Its bytes come from, in order:

1. the retained artifact under `artifacts/<operationId>/`, checked against the artifact record's
   `bytes` and `sha256` (`ArtifactStore.h:9-11`), as previews already do;
2. else the local copy (`local.path` with `status` `saved`) when its size equals the artifact
   record's `bytes`; the page job then checks its SHA-256 against the record while it reads.

The composer checks existence and size off the UI thread; hashing happens once, in the job.
From **Share** until the job finishes, the page operation holds its source operations
(`OperationService::holdOperation`), so artifact cleanup can't retire a source mid-build
(`OperationService.cpp:2604`, `:2616-2618`).

This is the design's main limit: put.gd keeps an uploaded file's original only until artifact
cleanup retires it, `retention.failedArtifactDays` after the capture (7 days by default) or at
**Clear temporary files**, and keeps a local copy only with **Keep a local copy** on (off by
default). So by default a page can hold captures from the last week. put.gd never downloads an
item back from its destination to build a page; History doesn't download cloud files, and a
download path for every provider (Proton and encrypted items included) would be a second
feature.

A page's own upload is never copied to the local archive (`OperationService.cpp:1713`): its items
already have their own local copies when that setting is on.

## Where it works

A page needs a destination whose links open an HTML page in a browser. The encrypted-link Test
check already proves exactly that (HTTP 200, `text/html`, no attachment disposition, the uploaded
bytes unchanged, https) ([the Test check](encrypted-links.md#the-test-check)), and it runs on every
passed **Test upload and link** whatever the Encrypted links mode is (`SetupService.cpp:261-262`).
So a page, plain or encrypted, needs a passed check, and there is no new setting and no new
check.

Providers gain one capability, `pageUnavailable`: one sentence saying why that destination type
can never show a page, empty when it can. It is separate from `encryptUnavailable`, whose
sentences are about encryption.

| Destination | Pages | One item fails | The page upload fails | Delete the page | Delete or revoke one item |
| --- | --- | --- | --- | --- | --- |
| **S3 / R2, public links** | Yes, after a passed check | Locally only, before anything is sent | One object: failed (nothing published) or unknown (reconciled before a resend) | One object, with the existing S3 or R2 effects (R2 ignores the delete condition, as its confirmation already says) | Its own upload only; confirmation names the live pages that hold a copy |
| **S3 / R2, expiring links** | Yes. The page's link expires like any presigned link; **Refresh and copy link** keeps an encrypted page's key | as above | as above | as above | as above |
| **Backblaze B2, public or authorized** | Yes. Authorized links expire as today | as above | as above | One object, B2's exact-version delete | as above |
| **WebDAV** | Yes, when the server serves `.html` as `text/html` (the check proves it) | as above | as above | One object. On a server that returns no strong ETag the page can't be deleted safely, exactly like any WebDAV upload there: **Delete from destination** says so before it starts | as above |
| **SFTP with a Link address** | Yes, when the web server serves `.html` as `text/html` | as above | as above | One object, with SFTP's existing non-atomic delete effect | as above |
| **Custom uploader (HTTP)** | Yes, after a passed check. The server names the object | as above | One object. An unknown upload stays unknown and a Retry may leave a second copy, as for any custom upload | Only when the upload returned a deletion URL. Without one, History shows the uploader's `removeUnavailable` reason and no Delete, as for any custom upload. The composer says so before sharing when the uploader has no deletion URL configured (below) | as above |
| **Nextcloud** | **No.** "Nextcloud share links download HTML files instead of opening them, so a page can't open there." | — | — | — | Its share link only; **Revoke link…** names the live pages that hold a copy |
| **SFTP without a Link address** | **No.** "Pages need a Link address for this destination." | — | — | — | as above |
| **Proton Drive** | **No.** "Proton Drive share links open in Proton's own viewer, which can't show a put.gd page." | — | — | — | Its share link only; **Revoke link…** names the live pages that hold a copy |

A destination type that can never show a page doesn't appear in the composer at all. One that
can but hasn't passed the check does appear, with what it needs ([the composer](#the-composer)).

**The custom uploader line.** A custom uploader can delete only what returned a deletion URL. When
the destination has no deletion URL configured (its provider's `remove` capability is false,
`HttpProvider.cpp:30`), the composer says under the destination: "This uploader has no deletion
URL, so put.gd can't delete the page later." That is a stated fact, not a confirmation; Share
still works with one press. An uploader that has a deletion URL but leaves it out of one reply is
reported on that page's History entry, as for any custom upload.

## When something fails

No confirmation dialogs, no "uploading…" notice and no undo ([interface wording](voice.md#rules)),
so failure has to be honest and recoverable on its own.

| Where | What happens | What the user sees | Recovery |
| --- | --- | --- | --- |
| **Composing**: an item has no bytes left, the page is over 64 MB, the destination can't take it yet, the passphrase is locked | **Share** is disabled. The reason is always visible: on the row for a row's problem, in the status area otherwise, and also as Share's tooltip and accessible description | e.g. row: "No copy left on this computer. Remove it to share the rest." | Remove the row, pick or test a destination, unlock the passphrase. Nothing was sent |
| **Sensitive text check**, when it's on | Items that were never uploaded (local-only captures) haven't been checked, so the page checks its PNG and JPEG items of that kind before building, exactly as a file-manager selection does: the panel names "Item 2 of 5: name", with **Redact and upload** (covers that item in the page), **Upload anyway** and **Cancel**. Items that were uploaded already passed their own check and aren't checked again | The existing panel | Cancel shares nothing and the draft stays |
| **Building**: an item changed or vanished after Share, the helper failed | The page fails before anything is sent, with its code. Its operation keeps the full draft | History: **Upload failed**, naming the item by position and name: "`page_item_changed` Item 3 (clip.webm) changed after you selected Share, so the upload didn't start. Select Edit page to fix it." | The row's recovery button is **Edit page**: it reopens the composer with the same title, items and captions. **Retry upload** stays in the menu and builds again from the same sources |
| **Uploading**: network, permissions, the destination refused | An ordinary failed upload of one item | **Upload failed** with the provider's reason | **Retry upload** sends the **same** page bytes, so the link is the same and an encrypted page keeps its key. It is never built again |
| **Unknown**: put.gd quit or the reply was lost mid-upload | An ordinary unknown upload | **Upload status unknown** | Reconciled before any resend, as today |

A page whose build failed keeps one placeholder item with the draft, so Retry and Edit page have
something to work from (`OperationService.cpp:2285`). A page's operation uses the `rename`
collision rule whatever **When a name exists** says, because its name is random; the SFTP
overwrite refusal (`OperationService.cpp:1723`) never applies to it.

A partial page is never uploaded. The page has every item it was given or the upload doesn't
start. put.gd never skips a missing item on its own, because a step guide missing step 3 is wrong
in a way the sender wouldn't notice.

## Deleting

| Action | Effect | What put.gd says |
| --- | --- | --- |
| **Delete from destination** on a page | Deletes the page, one object, with that provider's existing effects. The items' own History entries, files and uploads are untouched | The existing confirmation for that provider, its button reading **Delete page**, plus: "The items on it keep their own History entries and uploads." |
| **Delete from destination** or **Revoke link…** on an item that is on a page | Deletes or revokes that item's own upload only | The existing confirmation plus one line for the **live** pages that hold a copy (uploaded or unknown, not deleted): "It's also on the page "Reset a destination", which keeps its own copy. Delete that page to take it down." An untitled page reads "an untitled page (3 items)"; more than three pages read "…on 5 pages, including "A", "B" and "C"…" |
| Removing an item from History (Clear history records, Remove from History only) | Nothing changes on any page | Nothing new |
| **Forget key** on an encrypted page | As for any encrypted link | As today |

A page's operation records the History IDs of its items for the line above. put.gd knows only the
pages still in its History; a page whose History entry was removed is no longer counted. The user
guide says so.

## The recipient

One link. A plain page opens at once; an encrypted page decrypts first, asking for the passphrase
when there is one, exactly as today.

- **Header:** the title, or "put.gd page" when there is none, and "N items · size".
- **Items, one after another in one column**, each with its step number and its caption **above**
  the item, so a step guide reads instruction then picture. An item without a caption shows only
  its number; its file name stays on its Download control and the saved file.
  - Images fit the column width and at most 80 % of the screen height. Each image sits in its own
    button that switches it between fit and actual size (keyboard, touch and mouse); actual size
    scrolls sideways inside that item only.
  - Videos and audio get the browser's player, with no autoplay.
  - Text up to 4 MB shows as text in a box at most 60 % of the screen high that scrolls.
  - Anything else shows a file card with its name, size and **Download**.
- **Download** for each item: a quiet text link (accessible name "Download NAME"), beside the
  number on wide screens and under the item below 520 px.
- **Desktop:** a column at most 960 px wide, centered. **Phone:** full width with 12 px gutters.
- Each item gets its own Blob, sliced from the bundle, and its own read-back check, so one item a
  browser can't hold doesn't stop the rest; that item says "This browser can't show this item.
  Select Download to save it." Images and media get their blob URL as they come near the screen.

`putgd-cli open LINK -o PATH` opens a page too. For a page, `PATH` must not exist; put.gd creates
it as a folder and writes each item as `NN-name` and `page.json` with the title and captions. Its
usage line says so.

## The composer

**Share as one page** is a sovereign window, `Share as one page — put.gd`. There is one draft. It
is saved in put.gd's data folder as History IDs, title and captions (no file bytes), so closing
the window, Esc or a restart never loses it. Wireframes:
[share-as-one-page-wireframes.png](share-as-one-page-wireframes.png).

### Getting there

- Select rows in History. **Share as one page** joins the selection bar (`selectionBar_`, in the
  header with details closed and in the selection inspector with them open), the batch menu
  ("N selected") and a single row's menu. In the narrow fold it folds after **Delete** and before
  **Copy links**. When a selected row holds several files, the bar's count says "9 files".
- Items go in **capture order, oldest first**, files within a row in their own order.
- Rows that can't go on a page are left out and the composer's status says "2 skipped": a page,
  an operation still running, and a row with no file (a failed capture).
- **While a draft exists**, the action reads **Add to page**: it opens the composer and appends.
  With nothing selected, History's header shows **Page draft (3)** to reopen it. That button is the
  visible sign of the one mode.
- The same History item can be added twice (a before and after).

### The window, top to bottom

1. **Title** field, placeholder "Title (optional)", accessible name "Page title", at most
   120 characters.
2. **Item list** (scrolls; the band below stays put). Each row: the step number, a 64 px
   thumbnail (the History preview of the file that will be used), the file name (elided in the
   middle) and size, and a caption field (placeholder "Caption (optional)", accessible name
   "Caption for item 2, NAME", grows to three lines then scrolls; Tab leaves it; the wheel scrolls
   the list unless the field is focused and overflowing; a quiet count appears past 850
   characters). At the right: a drag handle and **Remove**, with **Move up** and **Move down**
   shown on the hovered or focused row, each a 32 px target, Remove set apart. Alt+Up and Alt+Down
   move the focused row; the row's context menu adds **Move to top** and **Move to bottom**. A row
   with no bytes shows its reason in place of the caption and offers only Remove; it is the only
   state in error colour. Its tooltip says why (cleanup after 7 days, or the local copy moved or
   changed).
3. **Bottom band**: **To** (a `Ui::choiceBox()` of every destination whose type can show pages;
   one that hasn't passed the check is listed as "Team bucket (S3) — needs Test upload and link"),
   the **Encrypt** toggle (the editor's checkable quiet button with the lock icon, reading
   **Encrypt (passphrase)** when the destination encrypts with a passphrase), the total ("5
   items · 12.4 MB", counted as the page's bundle), **Start over** (quiet) and **Share**
   (primary). **Share** is never the default button, so Enter in the title never shares;
   Ctrl+Enter does, as in the editor.
4. **Status area** under the band, one line per fact, only while true, blocking reasons first:

| Line | When | Share |
| --- | --- | --- |
| "Team bucket (S3) needs a passed Test upload and link before it can show a page." + **Open Destinations** | The chosen destination hasn't passed the check | Disabled |
| "The Encrypted links passphrase isn't loaded. Unlock it in Destinations." + **Open Destinations** | Encrypt is on and the passphrase is locked | Disabled |
| "This page is 71.2 MB. Pages hold up to 64 MB. Remove an item or share a recording on its own." | Over 64 MB | Disabled |
| "Remove the item with no copy left to share the rest." | Any row with no bytes | Disabled |
| "None of your destinations can show a page. Pages need an S3, R2, B2, WebDAV or SFTP destination with links, or a custom uploader." + **Open Destinations** | No destination type can | Disabled |
| "Your default destination, Proton Drive, can't show a page." | The default can never take pages, so another is chosen | — |
| "2 of these items were shared encrypted. This page isn't encrypted." | Encrypt is off and any item's own upload was an encrypted link or went to Proton Drive | — |
| "This uploader has no deletion URL, so put.gd can't delete the page later." | Custom uploader without one | — |
| "Sharing makes a new link. The earlier page stays until you delete it." | The draft came from **Edit page** on a page that was shared | — |
| "Pages hold 50 items. 3 weren't added." / "2 skipped" | After an add | — |

**Destination and Encrypt defaults.** **To** starts on the capture default destination when its
type can show pages, even when it still needs the check (Share then waits for it). Only when the
default can never show a page does it start on the first destination that can, with the line
above. **Encrypt** starts at the chosen destination's own mode, or on when any item was shared
encrypted or went to Proton Drive and the destination can encrypt. Until the user changes it,
changing **To** or adding items applies that rule again; once changed, it stays. The toggle's
own rules are the editor's ([pipeline](encrypted-links.md#the-pipeline)).

**Share** closes the composer at once, clears the draft, and the page becomes an ordinary
operation: the tray shows the upload, the link goes to the clipboard as configured, and the
finished notification says "Page link copied" ("Encrypted page link copied", plus "Send the
passphrase separately." with a passphrase). The draft lives on in the operation, so a failure never
loses captions. **Start over** empties the draft and clears the title. Esc closes the window and
keeps the draft, as the close button does.

**Edit page** (on a page that failed to build) and **Edit as new page** (on a shared page) open the
composer with the page's title, items and captions, rebuilt from the page's own manifest, so no
row ever goes missing. Each row's bytes come from the page's own retained artifact while it exists,
else from the item's sources; a row with neither shows the no-copy reason. With another draft
holding items, both open that draft instead and its status says "Share or Start over this draft
first, then select Edit as new page again." Pages are never changed in place: a shared link never
starts showing something else.

## History

- A page is one History entry in **Other files**: the first image's preview (copied into the page's
  operation at Share), or the first item's type glyph, with a small `page-stack` badge (a new
  IconArt glyph), its title or "Page · 5 items" as its name, and the lock glyph when encrypted.
- Details: the existing link bar, then **Copy link** and **Open in browser**, ⋯ holding **Show QR
  code**, **Edit as new page**, **Forget key…** and **Delete from destination…**, then the items in
  order with their captions (read from the operation's manifest), then the usual summary. Image
  actions (Copy image, Save a copy, Edit, Copy text) aren't offered for a page.
- A page that failed to build shows **Edit page** as its recovery button.

## Agents: session methods, CLI and MCP

One validated command model serves the window, the session methods, `putgd-cli` and the MCP
helper ([MCP](../automation/mcp.md)).

| Session method | Parameters | Answer |
| --- | --- | --- |
| `page.share` | `items` (1–50 `{historyId, caption?}`), optional `title`, `profileId`, `encrypt` `{enabled, passphrase?}`, `sensitiveText` (`prompt` or `report`, as `upload.files`) | `{operationId}`, or a refusal before anything is built: `page_item_unavailable` (with `details.index`), `page_item_ineligible`, `page_unavailable`, `page_check_required`, `page_too_large`, any `encrypt_*` refusal |
| `page.inspect` | history `id` of a page | `title`, `items` (`historyId` when known, `name`, `type`, `size`, `caption`), `encrypted` |
| `ui.page` | `action`: `open`, `inspect`, `add` (`historyIds`), `move` (`from`, `to`), `remove`, `caption` (`index`, `text`), `title`, `destination`, `encrypt`, `startOver`, `share`, `close`; `editPage` (history `id`) | The composer's state: rows with their problem, destination with its check state, the toggle's `shown`/`available`/`checked`, status lines, `shareEnabled` and its reason |

`putgd-cli page share ID[:CAPTION]… [--title T] [--profile ID] [--encrypt [--passphrase-file F]]`,
`putgd-cli page inspect ID`, and `putgd-cli open` as above. MCP gets `share_page`, `inspect_page`
and `drive_page_composer`, strict like its other tools. `history.detail` of a page carries
`page: {title, itemCount}`. Sensitive-text decisions use `operation.decide` as today.

Failure codes go into [failure codes](../user/errors.md) in the documentation PR:
`page_item_unavailable`, `page_item_changed`, `page_item_ineligible`, `page_unavailable`,
`page_check_required`, `page_too_large`, `page_damaged` (CLI open).

## Out of scope (final, not follow-ups)

- Pages over 64 MB, and the two-file form for pages.
- Changing a shared page in place, or adding to it later.
- Pages that link to items' existing uploads; downloading items back from destinations.
- Download all as a zip.
- Click-recorded step guides (dropped by the council: KDE and Budgie give no press position).
- Pages on Nextcloud, Proton Drive and SFTP without a Link address.
- Markdown or HTML in captions. A Pages value in History's free-text File type filter.

## Testing

- `encrypt_format_contract`: page vectors (encrypted and plain) build to fixed bytes and open; bad
  sizes, a too-large manifest, a plain form whose type isn't a page and an over-64 MB bundle are
  refused; the old viewer pin still parses.
- `tests/encrypt/browser_vectors.py`: both page forms open in headless Firefox and Chromium, every
  item renders in order with its caption as text (a caption holding `<img onerror>` stays text),
  an item without a caption shows only its number, and the page fetches nothing but itself.
- Integration through the real helper and pipeline: an item that changed after Share uploads
  nothing and names the item; Retry sends the same page bytes; artifact cleanup during a build
  keeps the sources; a page refuses on Nextcloud and Proton with `page_unavailable`; Keep a local
  copy doesn't archive the page.
- GUI: keyboard reorder, the status lines and Share's disabled reasons, the encrypted-item default,
  the draft surviving close and restart, and `ui.page` driving every action.
- Live: one page per destination type that can show pages, opened in Firefox, Chrome and a phone
  browser, then deleted, recorded on the code PR.
