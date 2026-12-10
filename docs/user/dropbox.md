# Dropbox destination

put.gd uploads to Dropbox through the Dropbox API v2 (`dropbox`, #2359). Requests run in a
dedicated helper process, `putgd-dropbox-worker`, using public-client browser OAuth2 sign-in with
PKCE (`S256`, no app secret). Official builds use put.gd's App folder application (`/Apps/put.gd`),
so Dropbox restricts every file operation to that dedicated folder.
You can also use your own App key; see
[Advanced: your own App key](#advanced-your-own-app-key).

## Setting it up

1. Open put.gd and go to **Destinations → Add destination → Cloud drives → Dropbox**.
2. **App key:** official builds have one built in, so go straight to the next step. Development
   or source builds without one need your own; see
   [Advanced: your own App key](#advanced-your-own-app-key).
3. Select **Sign in with Dropbox…**. put.gd opens Dropbox's authorization page in your default
   browser with a one-time PKCE verifier (`S256`), `token_access_type=offline`, and an exact-match
   loopback callback (`http://127.0.0.1:45821/callback` through `45824/callback`, choosing the
   first free port). After you approve the least-privilege scopes, put.gd stores your OAuth
   refresh/access tokens in the system keychain or session memory and reads your account name and
   subfolders inside your App folder.
4. Under **Where files go**, choose **App folder (/Apps/put.gd)** (the App folder root — or the
   root of your custom app's App folder), pick an existing subfolder, or select **New folder…** to
   create a subfolder inside it.
5. Under **Links**, choose what happens after each upload:
   - **Create a share link** (default): creates a public Dropbox shared link after the upload
     finishes (`POST /2/sharing/create_shared_link_with_settings` addressed by immutable file ID,
     falling back to `POST /2/sharing/list_shared_links` if one already exists) and copies the
     link according to **Settings → Save & share → After uploading**.
   - **Keep private (upload only)**: uploads the file into your App folder without creating a share
     link and leaves the clipboard unchanged.
6. Press **Test upload and link** (shown as **Test upload** when **Keep private** is selected).
   It uploads a small test file and removes it, and with **Create a share link** it also checks and removes the link; [test results in detail](#test-results-in-detail) lists what it reports.

## Scope, accounts and signing out

- **Least-privilege scopes:** put.gd requests only
  `account_info.read files.metadata.read files.content.write sharing.read sharing.write`. It never
  requests `files.content.read`. When configured with an **App folder** application (as in
  official builds), Dropbox confines all file operations to that app's dedicated folder.
- **App folder root and subfolders:** Dropbox paths inside an App folder use `""` for the root
  and `"/FolderName"` for subfolders (matched case-insensitively).
- **Account and app isolation:** Each destination binds its stored session to the signed-in
  Dropbox account (`account_id`), App key, and API origin, and accepted upload destinations,
  receipts, and upload checkpoints record both the signed-in `accountId` and a non-secret
  `appNamespace` hash of the App key so switching to a different Dropbox account or app (which has
  a separate App folder) cannot redirect queued uploads, retries, or History actions to the wrong
  account or app.
  If you sign in again as a different Dropbox account, put.gd clears the previous folder selection
  so uploads cannot land in the wrong account's folder.
- **Signing out, removal, and shared grants:** Dropbox's `/2/auth/token/revoke` endpoint revokes
  both the access token and its linked refresh token for the signed-in grant.
  - Because `/2/auth/token/revoke` requires a live access token, put.gd refreshes an expired access
    token first using the session's bound App key before revoking (treating `invalid_grant` as
    already revoked).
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

- **Create-only uploads:** Dropbox uploads are create-only (`mode: "add"`, `strict_conflict: true`);
  overwriting an existing file by name is refused with `unsupported_capability`. Use **Add a unique
  suffix** or **Skip duplicate names** under **Settings → Save & share → When a name exists**.
  Confirmed name collisions are treated as foreign files. If an upload is interrupted before a
  receipt is confirmed, reconciliation checks Dropbox and treats a missing file as `missing` and a
  different file as `foreign`, but leaves an identically sized and hashed file `unknown` (never
  adopting it as put.gd's own) because Dropbox carries no publication-ownership metadata.
- **Single-shot and resumable transfers:** Files up to 150 MiB upload in one `POST /2/files/upload`
  request (streamed without full-file buffering, with US-ASCII `\uXXXX`-escaped `Dropbox-API-Arg`
  headers); larger files use durable-checkpointed resumable upload sessions
  (`POST /2/files/upload_session/start`, `append_v2`, and `finish`) in 4 MiB-aligned chunks with
  0-byte offset probing and `incorrect_offset` recovery. Each upload verifies Dropbox's 4 MiB
  block-wise `content_hash` and stores put.gd receipt metadata (`fileId`, `rev` /
  `concurrencyToken`, `pathDisplay`, `pathLower`, `accountId`, `appNamespace`, `size`,
  `contentHash`, and `sha256`).
- **Two-step sharing:** Public links are created after upload via
  `POST /2/sharing/create_shared_link_with_settings` (`requested_visibility: "public"`) addressed
  by the immutable `fileId`, verifying returned link metadata (`id`/`rev`) and recovering
  gracefully from `shared_link_already_exists` via `POST /2/sharing/list_shared_links`
  (`direct_only: true`). Ambiguous errors (such as HTTP 5xx or unconfirmed revocation of a
  policy-restricted non-public link) preserve `create_intent` and report `unknown` so explicit
  retry or inspection can reconcile. History lets you inspect, finish, or revoke that share link
  (`POST /2/sharing/revoke_shared_link`) without deleting the file.
- **Atomic conditional deletion:** History deletion checkpoints `delete_intent` durably and sends
  `POST /2/files/delete_v2` addressed by the immutable `fileId` with the receipt's `parent_rev`.
  Dropbox enforces `parent_rev` atomically on the server: if the file was modified externally,
  Dropbox rejects the delete and put.gd reports `changed` without deleting it; if the file is
  missing (`path_lookup/not_found`), the worker reports `already_missing` on an initial deletion
  or `removed` when retrying the same worker deletion attempt after a previously saved
  `delete_intent` checkpoint. (When History reconciles an interrupted deletion read-only through a
  replacement destination, a missing file may still be reported as `already_missing` even if an
  earlier checkpoint existed.)
- **Removed and re-added destinations:** If you remove a Dropbox destination and later add a
  replacement for the same Dropbox account, API endpoint, and App folder path (including the empty
  `""` App folder root, matched case-insensitively), new History deletions, share-link actions
  (`inspect` and `revoke`), and **Unlock saved credentials** use that replacement destination
  (provided it uses the same Dropbox App key namespace) without rewriting the stored receipt's
  recorded destination or credential reference. Removed destinations with no matching replacement
  stay rejected and never fall back to removed keychain entries.
- **Encrypted links and albums:** Dropbox serves shared links through Dropbox's viewer rather than
  raw static HTML/JS hosting, so [encrypted links](../design/encrypted-links.md) and albums are not
  available on Dropbox destinations.

## Advanced: your own App key

Official builds use put.gd's built-in App key, so most people never need this. Use your own on a
development or source build without a built-in App key, or to upload into your own Dropbox app's
App folder.

When you supply a custom App key, you must configure your Dropbox app with **App folder** access
(not Full Dropbox); put.gd validates App key syntax but does not query the app's Dropbox access
type, and files go into that custom app's own App folder.

- Official builds with a compiled-in Dropbox App key let you select **Sign in with Dropbox…**
  directly. To use your own Dropbox App Console public-client App key instead, expand
  **Use your own App key** in the Account card.
- Development or source builds without a built-in App key ask for a Dropbox App Console
  **App folder** App key under **Credentials**:
  - In the Dropbox App Console, create an app with **App folder** access, register all four
    exact redirect URIs (`http://127.0.0.1:45821/callback`, `http://127.0.0.1:45822/callback`,
    `http://127.0.0.1:45823/callback`, and `http://127.0.0.1:45824/callback`), and enable the
    five required permissions (`account_info.read`, `files.metadata.read`, `files.content.write`,
    `sharing.read`, and `sharing.write`).
  - Enter the App key in the masked **App key** field, then choose **Save to keychain**
    (default) or **Use for this session**. No App secret is used or accepted.

## Test results in detail

When **Create a share link** is selected, put.gd uploads a synthetic file, creates and verifies
a public share link, checks anonymous reachability without signing in, attempts to revoke the
test share link (only after positive link-identity verification), and attempts atomic
`parent_rev` deletion of the test file (returning `shareTested: true`, `shareVerified`,
`publicReachable`, and `cleanupStatus`, plus `shareCleanupStatus: "unconfirmed"` if link
identity could not be verified—including `shared_link_already_exists` recovery when no listed
link passes identity verification—if the share-revocation checkpoint failed, or if revoking the
test share link failed). When **Keep
private** is selected, the test skips share-link creation and anonymous link probing (returning
`shareTested: false`, `shareVerified: false`, `publicReachable: true` as a skipped-check
sentinel, and `cleanupStatus`), and Settings reports only that upload and cleanup passed.
A failure before the synthetic upload begins (such as an initial checkpoint failure) leaves no
remote file and omits `cleanupStatus` (as well as `shareTested` and `shareVerified`). An early
failure before cleanup returns `publicReachable: false` (omitting `shareTested` and
`shareVerified`) with `cleanupStatus: "unknown"` if the upload or receipt construction failed,
or `cleanupStatus: "unconfirmed"` if the post-upload checkpoint failed. Once the synthetic file
is uploaded and reaches cleanup, `cleanupStatus` reports `"removed"` or `"missing"` when
cleanup and its final durable checkpoint succeed (including when a sharing-policy failure still
cleans up the test file cleanly), or `"unconfirmed"` when the cleanup-intent checkpoint fails,
remote deletion fails, or the final durable checkpoint fails (even after a successful remote
delete)—in which case check your Dropbox App folder for any remaining `putgd-test-*` file.

## Agents

`ui.dropboxDestination` (`putgd-cli`) and `drive_dropbox_destination` (MCP) inspect and edit the
Dropbox destination form, add a Dropbox destination, toggle **Create a share link** /
**Keep private**, trigger **Sign in with Dropbox…**, **New folder…** (`createFolder`),
**Refresh folders**, **Sign out**, or **Test upload and link** / **Test upload**, and report
validation state without ever exposing refresh tokens, access tokens, authorization codes, or the
typed/stored App key field (note that while sign-in waits, `signInUrl` carries the public-client
App key in OAuth's `client_id` query parameter so a browser can open it). Settings changes can
also go through `settings.patch`; a `dropbox` profile's fields are described in
[configuration.md](../design/configuration.md).
