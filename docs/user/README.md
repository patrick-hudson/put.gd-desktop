# Using put.gd

Everyday use of the app, its failures and its storage destinations.

## Guarantees

- Every service and CLI failure has a `code`, a source-free `message` and bounded `details`. Ordinary diagnostics never contain source contents, filenames, history URLs, authorization values or credential references.
- Exit 0 from `putgd-cli` does not mean an accepted upload finished; inspect the operation ID.
- The S3 adapter never changes ACL selection, bucket policy, ownership, retention, versioning or DNS.
- S3 requests verify HTTPS certificates. Plain HTTP is accepted only for a literal loopback address.
- Backblaze B2 has its own destination on B2's native API; B2's S3-compatible API also works as an S3 destination.
- Google Cloud Storage uses the native GCS JSON API with OAuth2 Service Account JWT authentication, generation-guarded writes and deletion, and local V4 Signed URLs; the Service Account JSON key stays in the credential store and never enters settings, logs, or diagnostics.
- Dropbox uses public-client browser OAuth2 with PKCE (no app secret) inside `putgd-dropbox-worker`, targeting put.gd's App folder (`/Apps/put.gd`) in official builds (or your own App folder application when supplying a custom App key); custom App keys and OAuth tokens stay in the credential store and never enter settings, history, logs, or diagnostics.
- Google Drive uses browser OAuth2 with PKCE and the non-sensitive `drive.file` scope inside `putgd-gdrive-worker`; OAuth client JSON and tokens stay in the credential store and never enter settings, history, logs, or diagnostics.
- Imgur requests run in `putgd-imgur-worker`, which drives your installed Chromium-family browser or Firefox through imgur.com's own upload page and ends it with the request. The image's and album's delete keys stay in History's store and are redacted everywhere else; a signed-in profile keeps Imgur's cookie in a 0700 folder, never in settings, logs or diagnostics.
- Catbox and Litterbox requests run in `putgd-catbox-worker`. A Catbox userhash stays in the credential store and never enters settings, History, logs or diagnostics. Their Test connection uploads nothing, and a returned link is recorded only when it is a single address on the host's own file domain.
- A file over a destination's size limit, or of a type it refuses, is refused before anything is sent, on a Retry too. A refusal before the upload starts names the saved destinations that would take it (an album's names none). An encrypted file is judged by the page and data file it uploads as.
- A custom uploader's header, parameter, argument and body values are secrets unless a row says otherwise. An imported `.sxcu` token is held in the Settings window until it is stored in the keychain or the session cache; it never reaches `config.json`, a checkpoint, a log, History or a diagnostics package.
- An SFTP destination connects with the user's own OpenSSH client and never writes `~/.ssh` files; an unknown host key is trusted only by its exact fingerprint, into put.gd's own `known_hosts`.
- SFTP uploads create the final name only when it is free and never create folders; a deletion first checks the file is still the one uploaded.
- A custom uploader's server names each upload, so put.gd cannot check whether one arrived. A lost reply is shown as unknown, and only an explicit Retry sends the file again.
- An Uguu destination takes no credentials, never uploads a file to test the server, and records a link only from a reply that names one stored file on the server's own domain; put.gd can't delete Uguu files.

## Documents

- [User guide](user-guide.md): the main window, outputs, destinations, hotkeys and everyday use.
- [Annotation defaults](annotation-defaults.md) explains how to choose, copy and reset photo and video styles.
- [Troubleshooting](troubleshooting.md): start from the production CLI, then work through common problems.
- [Structured failures and recovery](errors.md): every failure code and what to do about it.
- [S3 adapter](s3.md): S3 and S3-compatible destinations, addressing, transfers and version safeguards.
- [Backblaze B2 destination](b2.md): setting up and using B2 through its native API.
- [Cloudflare R2 destination](r2.md): setting up R2 from its account ID or S3 API address, its links, and moving an S3 destination on R2 to it.
- [Google Cloud Storage destination](gcs.md): setting up GCS with a Service Account JSON key, public or V4 signed links, resumable uploads and generation-guarded deletion.
- [Dropbox destination](dropbox.md): signing in to Dropbox with OAuth2 PKCE (App folder `/Apps/put.gd`), picking or creating a subfolder, optional share links and atomic conditional History deletion.
- [Google Drive destination](google-drive.md): signing in to Google Drive with OAuth2 PKCE (`drive.file`), picking or creating a folder, optional share links and History deletion.
- [Nextcloud destination](nextcloud.md#nextcloud): signing in to Nextcloud through the browser, share links and chunked uploads.
- [Proton Drive](proton-drive.md) covers the provider, build checks, release gates and private provider checks.
- [SFTP destination](sftp.md): your own server over SFTP with your OpenSSH client, host keys, uploads without links and deletion.
- [WebDAV destination](nextcloud.md#webdav): plain WebDAV folders, links and deletion.
- [Uguu destination](uguu.md): your own self-hosted Uguu server, its public links, a Test connection that uploads nothing, and the server's own refusals.
- [Imgur destination](imgur.md): images only, through your own browser; anonymous or signed in, what happens when Imgur asks for a check, deleting from History, and where other uploads go.
- [Catbox and Litterbox destinations](catbox.md): public file hosts you don't control; anonymous or userhash Catbox uploads, Litterbox expiry, size and type limits, and what Test connection checks.
- [Custom uploader (HTTP) destination](custom-uploader.md): your own server or any service with a ShareX `.sxcu` file, its placeholders, secrets, deletion and limits.
