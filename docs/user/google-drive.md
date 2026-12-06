# Google Drive destination

put.gd uploads to Google Drive through the Google Drive API v3 (`google-drive`, #2346). Requests
run in a dedicated helper process, `putgd-gdrive-worker`, using browser OAuth2 sign-in with PKCE
(`S256`) and the limited `https://www.googleapis.com/auth/drive.file` scope, so put.gd can only
access files and folders that put.gd itself creates or opens.

## Setting it up

1. Open put.gd and go to **Destinations → Add destination → Cloud drives → Google Drive**.
2. **OAuth client:**
   - Official builds with a compiled-in Desktop OAuth client let you select **Sign in with Google…**
     directly. To use your own Google Cloud Console Desktop OAuth client instead, expand
     **Use your own OAuth client** in the Account card.
   - Development or source builds without a built-in OAuth client ask for a Google Cloud Console
     **Desktop app** OAuth client JSON (`"installed"`) under **Credentials**: paste the JSON into
     the masked **OAuth client JSON** field or select **Import JSON file…**, then choose
     **Save to keychain** (default) or **Use for this session**. Web application and Service
     Account JSON files are rejected.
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
     leaves the clipboard unchanged. Note that existing folder sharing permissions in Google Drive
     still apply to files uploaded into a shared folder.
6. Press **Test upload and link**. When **Create a share link** is selected, put.gd uploads a
   synthetic file, creates and verifies the `anyone`/`reader` share permission, checks anonymous
   reachability without signing in, revokes the test permission, conditionally deletes the test
   file, and probes resumable upload initiation and cancellation. When **Keep private** is
   selected, the test skips creating a share link and verifies private upload, conditional cleanup,
   and resumable initiation/cancellation.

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
- **Signing out and shared grants:** Google's OAuth revocation endpoint revokes the entire grant
  for a Google account and OAuth client across all destinations using that pair. When another
  saved Google Drive destination shares the same `(accountId, clientId)`, **Sign out** disconnects
  only this destination locally without revoking the shared grant remotely. Removing a destination
  clears its stored session and revokes remotely only when no other saved destination shares the
  grant. Custom OAuth client JSON stays stored until you explicitly clear it.

## Transfers, sharing and deletion

- **Uploads:** Files up to 5 MiB upload in one `uploadType=multipart` request; files over 5 MiB use
  Drive resumable uploads (`uploadType=resumable`) in 256 KiB-aligned chunks with a durable
  `uploadId` checkpoint before the first chunk, `308 Resume Incomplete` offset probing
  (`Content-Range: bytes */<total>`), and `DELETE` cancellation. Each uploaded file stores
  `appProperties.putgd_publication_id` and `appProperties.putgd_sha256` for reconciliation.
- **Two-step sharing:** Public links are created after upload (`POST /drive/v3/files/<id>/permissions`
  with `role: "reader"`, `type: "anyone"`). History lets you inspect, finish, or revoke put.gd's
  share link (`DELETE /drive/v3/files/<id>/permissions/<permissionId>`) without deleting the file.
  put.gd revokes only the permission it created.
- **Deletion:** History deletion checkpoints `delete_intent` durably, re-checks the live file's
  `id`, `appProperties.putgd_publication_id`, `size`, `md5Checksum`, and `headRevisionId` (not
  Drive's `version` counter, which increments on permission mutations), refuses with `changed` if
  the file content was modified externally, and sends `DELETE /drive/v3/files/<id>`.
- **Encrypted links and albums:** Google Drive serves previews through Drive's viewer rather than
  raw static HTML/JS hosting, so [encrypted links](../design/encrypted-links.md) and albums are not
  available on Google Drive destinations.

## Agents

`ui.gdriveDestination` (`putgd-cli`) and `drive_gdrive_destination` (MCP) inspect and edit the
Google Drive destination form, add a Google Drive destination, toggle **Create a share link** /
**Keep private**, trigger **Sign in with Google…**, **Create folder**, **Refresh folders**,
**Sign out**, or **Test upload and link**, and report validation and file-chooser state without
ever exposing OAuth client secrets, refresh tokens, access tokens, or authorization codes.
Opening or driving the OAuth client JSON chooser uses `ui.fileDialog` (`dialog: "gdriveClient"`)
or `drive_file_dialog` (`dialog: "gdriveClient"`). Settings changes can also go through
`settings.patch`; a `google-drive` profile's fields are described in
[configuration.md](../design/configuration.md).
