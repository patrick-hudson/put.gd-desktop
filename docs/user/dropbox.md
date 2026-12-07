# Dropbox destination

put.gd uploads to Dropbox through the Dropbox API v2 (`dropbox`, #2359). Requests run in a
dedicated helper process, `putgd-dropbox-worker`, using public-client browser OAuth2 sign-in with
PKCE (`S256`, no app secret) scoped to put.gd's dedicated App folder (`/Apps/put.gd`), so put.gd
cannot access unrelated files anywhere else in your Dropbox.

## Setting it up

1. Open put.gd and go to **Destinations → Add destination → Cloud drives → Dropbox**.
2. **App key:**
   - Official builds with a compiled-in Dropbox App key let you select **Sign in with Dropbox…**
     directly. To use your own Dropbox App Console public-client App key instead, expand
     **Use your own App key** in the Account card.
   - Development or source builds without a built-in App key ask for a Dropbox App Console
     **App folder** App key under **Credentials**: enter the App key in the masked **App key**
     field, then choose **Save to keychain** (default) or **Use for this session**. No App secret
     is used or accepted.
3. Select **Sign in with Dropbox…**. put.gd opens Dropbox's authorization page in your default
   browser with a one-time PKCE verifier (`S256`), `token_access_type=offline`, and an exact-match
   loopback callback (`http://127.0.0.1:45821/callback` through `45824/callback`, choosing the
   first free port). After you approve the least-privilege App folder scopes, put.gd stores your
   OAuth refresh/access tokens in the system keychain or session memory and reads your account name
   and subfolders inside `/Apps/put.gd`.
4. Under **Where files go**, choose **App folder (/Apps/put.gd)** (the App folder root), pick an
   existing subfolder, or select **New folder…** to create a subfolder inside `/Apps/put.gd`.
5. Under **Links**, choose what happens after each upload:
   - **Create a share link** (default): creates a public Dropbox shared link after the upload
     finishes (`POST /2/sharing/create_shared_link_with_settings`, falling back to
     `POST /2/sharing/list_shared_links` if one already exists) and copies the link according to
     **Settings → Save & share → After uploading**.
   - **Keep private (upload only)**: uploads the file into your App folder without creating a share
     link and leaves the clipboard unchanged.
6. Press **Test upload and link** (shown as **Test upload** when **Keep private** is selected).
   When **Create a share link** is selected, put.gd uploads a synthetic file, creates and verifies
   a public share link, checks anonymous reachability without signing in, revokes the test share
   link, and conditionally deletes the test file using its `parent_rev`. When **Keep private** is
   selected, the test skips share-link creation and verifies private upload and conditional
   cleanup. Both modes leave zero test residue in Dropbox.

## Scope, accounts and signing out

- **Least-privilege App folder scopes:** put.gd requests only
  `account_info.read files.metadata.read files.content.write sharing.read sharing.write`. It never
  requests `files.content.read` or full-Dropbox access, and Dropbox restricts every file operation
  to `/Apps/put.gd`.
- **App folder root and subfolders:** Dropbox paths inside an App folder use `""` for the root
  (`/Apps/put.gd`) and `"/FolderName"` for subfolders (matched case-insensitively).
- **Account isolation:** Each destination binds its stored session to the signed-in Dropbox account
  (`account_id`), App key, and API origin. If you sign in again as a different Dropbox account,
  put.gd clears the previous folder selection so uploads cannot land in the wrong account's folder.
- **Signing out, removal, and shared grants:** Dropbox's `/2/auth/token/revoke` endpoint revokes
  both the access token and its linked refresh token for the signed-in grant.
  - Because `/2/auth/token/revoke` requires a live access token, put.gd refreshes an expired access
    token first before revoking (treating `invalid_grant` as already revoked).
  - During ordinary **Sign out**, put.gd preserves any user-supplied App key so signing back in
    stays one click away (until you explicitly clear it). During **Remove destination**, put.gd
    requests `eraseAll: true` and erases both the stored session and any custom App key for that
    entry.
  - When another saved Dropbox destination shares the same `(accountId, appKey)` grant—or
    conservatively when another saved destination has the same `accountId` and its credentials are
    not loaded or cannot be parsed—put.gd skips remote revocation so the other destination stays
    connected. When another saved destination shares the exact same local keychain credential
    reference, put.gd also leaves that shared keychain entry intact locally and detaches the
    signing-out destination onto its own unshared reference.
  - If remote revocation fails (for example offline), local sign-out or removal still completes and
    put.gd tells you that you can remove access in your Dropbox Account under
    **Settings → Connected apps**.

## Transfers, sharing and deletion

- **Uploads:** Files up to 150 MiB upload in one `POST /2/files/upload` request (with US-ASCII
  `\uXXXX`-escaped `Dropbox-API-Arg` headers); larger files use durable-checkpointed resumable
  upload sessions (`POST /2/files/upload_session/start`, `append_v2`, and `finish`) in 4 MiB-aligned
  chunks with 0-byte offset probing and `incorrect_offset` recovery. Each upload verifies Dropbox's
  4 MiB block-wise `content_hash` and records `rev`, `id`, `path_display`/`path_lower`, and
  `content_hash` in the receipt.
- **Two-step sharing:** Public links are created after upload via
  `POST /2/sharing/create_shared_link_with_settings` (`requested_visibility: "public"`), recovering
  gracefully from `shared_link_already_exists` via `POST /2/sharing/list_shared_links`
  (`direct_only: true`). History lets you inspect, finish, or revoke that share link
  (`POST /2/sharing/revoke_shared_link`) without deleting the file.
- **Atomic conditional deletion:** History deletion checkpoints `delete_intent` durably and sends
  `POST /2/files/delete_v2` with the receipt's `parent_rev`. Dropbox enforces `parent_rev`
  atomically on the server: if the file was modified externally, Dropbox rejects the delete and
  put.gd reports `changed` without deleting it; if the file is already gone
  (`path_lookup/not_found`), put.gd reports `already_missing`.
- **Removed and re-added destinations:** If you remove a Dropbox destination and later add a
  replacement for the same Dropbox account, API endpoint, and App folder path (including the empty
  `""` App folder root, matched case-insensitively), new History deletions, share-link actions
  (`inspect` and `revoke`), and **Unlock saved credentials** use that replacement destination
  without rewriting the stored receipt's recorded destination or credential reference. Removed
  destinations with no matching replacement stay rejected and never fall back to removed keychain
  entries.
- **Encrypted links and albums:** Dropbox serves shared links through Dropbox's viewer rather than
  raw static HTML/JS hosting, so [encrypted links](../design/encrypted-links.md) and albums are not
  available on Dropbox destinations.

## Agents

`ui.dropboxDestination` (`putgd-cli`) and `drive_dropbox_destination` (MCP) inspect and edit the
Dropbox destination form, add a Dropbox destination, toggle **Create a share link** /
**Keep private**, trigger **Sign in with Dropbox…**, **New folder…** (`createFolder`),
**Refresh folders**, **Sign out**, or **Test upload and link** / **Test upload**, and report
validation state without ever exposing App keys, refresh tokens, access tokens, or authorization
codes. Settings changes can also go through `settings.patch`; a `dropbox` profile's fields are
described in [configuration.md](../design/configuration.md).
