# Google Drive destination

put.gd uploads to Google Drive through the Google Drive API v3 (`google-drive`, #2346). Requests
run in a dedicated helper process, `putgd-gdrive-worker`, using browser OAuth2 sign-in with PKCE
(`S256`) and the limited `https://www.googleapis.com/auth/drive.file` scope, so put.gd can only
access files and folders that put.gd itself creates or opens.

## Setting it up

1. Open put.gd and go to **Destinations → Add destination → Cloud drives → Google Drive**.
2. **OAuth client:** official builds have one built in, so go straight to the next step.
   Development or source builds without one need your own; see
   [Advanced: your own OAuth client](#advanced-your-own-oauth-client).
3. Select **Sign in with Google…**. put.gd opens Google's sign-in page in your default browser with
   a one-time PKCE verifier and loopback callback (`http://127.0.0.1:<port>/callback`). After you
   approve the `drive.file` permission, put.gd stores your OAuth refresh/access tokens in the
   system keychain or session memory and reads your account name and accessible folders.
4. Under **Where files go**, choose **My Drive (root)**, pick an existing put.gd-accessible folder,
   or select **New folder…** to create a dedicated folder in My Drive.
5. Under **Links**, choose what happens after each upload:
   - **Create a share link** (default): creates an `anyone` (`reader`) Drive permission after the
     upload finishes and copies the `webViewLink` according to **Settings → Save & share → After
     uploading**.
   - **Keep private (upload only)**: uploads the file without creating a share permission and
     leaves the clipboard unchanged. Because Google Drive children inherit parent folder
     permissions, put.gd checks a non-root folder's permissions before private uploads and refuses
     to upload private files into a folder with an `anyone` or `domain` sharing permission (or
     when folder permissions cannot be verified).
6. Press **Test upload and link** (shown as **Test upload** when **Keep private** is selected).
   When **Create a share link** is selected, put.gd uploads a synthetic file, creates and verifies
   the `anyone`/`reader` share permission, checks anonymous reachability without signing in,
   revokes the test permission, verifies and deletes the test file, and probes resumable upload
   initiation and cancellation. When **Keep private** is selected, the test checks that a non-root
   folder is not shared publicly, skips creating a share link, and verifies private upload,
   cleanup, and resumable initiation/cancellation.

## Scope, accounts and signing out

- **Least-privilege scope:** put.gd requests only `https://www.googleapis.com/auth/drive.file`. It
  never requests broad `drive` or `drive.readonly` scopes and cannot see or touch unrelated files
  in your Google Drive. Shared Drives are out of scope.
- **Root folder handling:** Under `drive.file`, Google Drive returns HTTP 404 for
  `GET /drive/v3/files/root` because put.gd did not create `root`. Selecting **My Drive (root)**
  uploads directly with `parents: ["root"]` without calling `files.get("root")`.
- **Account isolation:** Each destination binds its stored session to the signed-in Google account
  (`about.user.permissionId`), OAuth client ID, and API origin. If you sign in again as a different
  Google account, put.gd clears the previous folder selection so uploads cannot land in the wrong
  account's folder.
- **Signing out, removal, and shared grants:** Google's OAuth revocation endpoint revokes the
  entire grant for a Google account and OAuth client across all destinations using that pair.
  - During ordinary **Sign out**, put.gd preserves any user-supplied OAuth client JSON so signing
    back in stays one click away (until you explicitly clear it). During **Remove destination**,
    put.gd requests `eraseAll: true` and erases both the stored session and any custom OAuth client
    JSON for that entry.
  - When another saved Google Drive destination shares the same `(accountId, clientId)` grant—or
    conservatively when another saved destination has the same `accountId` and its credentials are
    not loaded or cannot be parsed—put.gd skips remote revocation so the other destination stays
    connected. When another saved destination shares the exact same local keychain credential
    reference, put.gd also leaves that shared keychain entry intact locally.
  - If remote revocation fails (for example offline), local sign-out or removal still completes and
    put.gd tells you that you can remove access in your Google Account under
    **Security → Third-party apps & services**.

## Transfers, sharing and deletion

- **Uploads:** Files up to 5 MiB upload in one `uploadType=multipart` request; files over 5 MiB use
  Drive resumable uploads (`uploadType=resumable`) in 256 KiB-aligned chunks with a durable
  `uploadId` checkpoint before the first chunk, `308 Resume Incomplete` offset probing
  (`Content-Range: bytes */<total>`), and `DELETE` cancellation. Each uploaded file stores
  `appProperties.putgd_publication_id` and `appProperties.putgd_sha256` for reconciliation.
- **Two-step sharing:** Public links are created after upload (`POST /drive/v3/files/<id>/permissions`
  with `role: "reader"`, `type: "anyone"`), recording the returned `permissionId` and `webViewLink`.
  History lets you inspect, finish, or revoke that share link
  (`DELETE /drive/v3/files/<id>/permissions/<permissionId>`) without deleting the file. Put.gd
  acts on the recorded `permissionId` (with one recovery exception: after an interrupted
  `create_intent`, `inspect` may adopt a single existing `anyone`/`reader` permission when no other
  public permission exists). Both `inspect` and `revoke` refuse to report a file as `private` while
  any other `anyone` permission remains active on the file.
- **Deletion:** History deletion checkpoints `delete_intent` durably, re-checks the live file's
  `id`, `appProperties.putgd_publication_id`, `size`, `md5Checksum`, and `headRevisionId` (not
  Drive's `version` counter, which increments on permission mutations), refuses with `changed` if
  the file content was modified externally, and sends `DELETE /drive/v3/files/<id>`, which
  **permanently deletes the file and bypasses Google Drive Trash**. Google Drive has no atomic
  conditional-delete operation, so a file modified between verification and deletion can still be
  deleted. Because Google Drive returns HTTP 404 both for deleted files and for files no longer
  accessible under `drive.file`, HTTP 404 in `stat` or `remove` preserves `unknown` rather than
  reporting the file gone.
- **Removed and re-added destinations:** If you remove a Google Drive destination and later add a
  replacement for the same Google account, API endpoint, folder, and OAuth client, new History deletions,
  share-link actions (`inspect` and `revoke`), and **Unlock saved credentials** use that
  replacement destination without rewriting the stored receipt's recorded destination or credential
  reference (an interrupted deletion that already saved progress before the original destination
  was removed runs a read-only check through the replacement instead of resuming deletion: if the
  check establishes the file is gone or changed it returns `already_missing` or `changed`, and
  otherwise leaves the checkpoint intact and reports `destination_readded`; see
  [errors.md](errors.md)). Removed destinations with no matching
  replacement stay rejected and never fall back to removed keychain entries.
- **Encrypted links and albums:** Google Drive serves previews through Drive's viewer rather than
  raw static HTML/JS hosting, so [encrypted links](../design/encrypted-links.md) and albums are not
  available on Google Drive destinations.

## Advanced: your own OAuth client

Official builds use put.gd's built-in Desktop OAuth client, so most people never need this. Use
your own on a development or source build without a built-in client, or to sign in through your
own Google Cloud project.

- Official builds with a compiled-in Desktop OAuth client let you select **Sign in with Google…**
  directly. To use your own Google Cloud Console Desktop OAuth client instead, expand
  **Use your own OAuth client** in the Account card.
- Development or source builds without a built-in OAuth client ask for a Google Cloud Console
  **Desktop app** OAuth client JSON (`"installed"`) under **Credentials**: paste the JSON into
  the masked **OAuth client JSON** field or select **Import JSON file…**, then choose
  **Save to keychain** (default) or **Use for this session**. Web application and Service
  Account JSON files are rejected.

## Agents

`ui.gdriveDestination` (`putgd-cli`) and `drive_gdrive_destination` (MCP) inspect and edit the
Google Drive destination form, add a Google Drive destination, toggle **Create a share link** /
**Keep private**, trigger **Sign in with Google…**, **New folder…** (`createFolder`),
**Refresh folders**, **Sign out**, or **Test upload and link** / **Test upload**, and report
validation and file-chooser state without ever exposing OAuth client secrets, refresh tokens,
access tokens, or authorization codes. Opening or driving the OAuth client JSON chooser uses
`ui.fileDialog` (`dialog: "gdriveClient"`) or `drive_file_dialog` (`dialog: "gdriveClient"`),
which requires the OAuth client import control to be visible (on a built-in-client build, expand
**Use your own OAuth client** first). Settings changes can also go through `settings.patch`; a
`google-drive` profile's fields are described in [configuration.md](../design/configuration.md).
