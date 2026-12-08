# Uguu destination

put.gd uploads to your own [Uguu](https://github.com/nokonoko/Uguu) server as its own storage
service, `uguu`. Uguu is a small self-hosted file host: you post a file, it stores it under a
name it makes up and answers with the file's link. There is no public Uguu service to use, so
this destination is for an Uguu install you or someone you trust runs.

Every request runs in its own `putgd-uguu-worker` process; the resident and Settings link no
network code for it. Uguu takes no account and no credentials, so put.gd keeps none for it.

## What to know first

- **Links are public.** Anyone with a link can open the file.
- **put.gd can't delete a file.** Uguu has no deletion request. Your server removes files when
  they expire, if its `config.json` sets an expiry, or you delete them on the server. History
  says so instead of offering **Delete from destination**.
- **The server decides the limits.** The largest file, how long files stay, and which types it
  refuses (`max_upload_size`, `expireTime`, `FILTER_EXTENSIONS` and `FILTER_MIME` in its
  `config.json`, and the front web server's own body-size limit) are the server owner's choice.
  put.gd assumes none of them and shows the server's own answer when it refuses a file.
- **No encrypted links or albums.** Uguu refuses `.html` files by default and can't replace or
  delete a file, so put.gd offers neither on an Uguu destination.

## Setting it up

1. **Destinations → Add destination → Uguu** (under **File servers**).
2. Enter the **Server address**: the address you open your Uguu site at, such as
   `https://files.example.com`, or `https://example.com/uguu` for an install in a subfolder. A
   bare host gets `https://` in front, and a pasted upload address (`…/upload`, `…/upload.php`)
   or page address (`…/faq`, `…/api.html`) becomes the install's base address.
3. An `http://` address on another computer needs **Allow plain HTTP for this destination**,
   as it does for WebDAV and a custom uploader. Plain HTTP sends files unencrypted; use it only
   on a network you trust. A literal loopback address (`127.0.0.1`, `::1`, `localhost`) needs
   no switch.
4. Select **Test connection**.

An address put.gd can't use stays in the field with the reason under it, and the last usable
address stays saved. Turning **Allow plain HTTP** off while an `http://` address is saved leaves
that address unusable, so it isn't kept: the destination shows **Needs a server** until you enter
an `https://` address or turn the switch back on.

## Test connection

**Test connection** uploads nothing, because a file put on an Uguu server can't be taken back.
While the **Server address** field shows a problem, the test says so instead of testing the last
saved address.
It asks the server's `upload.php` with an empty `GET`. An Uguu install answers that with its own
refusal, `{"success":false,"errorcode":400,"description":"No input file(s)"}`, and that answer
is what the test looks for:

- That answer: the test passes, and the destination shows **Connected**.
- Another answer that isn't a redirect or a server error (a web page, `404`, another service's
  refusal): the address isn't
  an Uguu install, or something in front of it changed the answer. The test fails with
  `uguu_not_detected`.
- A server error (`5xx`): `uguu_server_error`; try again later.
- A redirect: put.gd never follows one. Enter the address uploads should go to, for example
  with `https://` (`uguu_redirected`). An upload answered with a redirect after the whole file was
  sent is unknown, because the server may have kept it.
- No answer: `uguu_connect_failed` with the reason (host not found, connection refused, a TLS
  certificate put.gd doesn't trust).

The test can't check limits or refused types, because the server keeps them to itself until a
file arrives.

## Uploads

put.gd posts each file to `<server>/upload.php` as `files[]`, the request Uguu's own upload page
sends. (Uguu's documentation names `/upload`, a rewrite to the same script that some installs,
Uguu's own Docker image among them, don't have.) The file name sent is the upload's name with
every character other than ASCII letters, digits, `.`, `-` and `_` replaced by `_`, shortened to
at most 200 characters in all; a shortened name keeps its extension when that is at most 32
characters after the dot. Uguu keeps only the extension.

The reply must be Uguu's JSON with `"success": true` and exactly one file, whose `size`, when
given, matches what was sent. Its `url` must be:

- `https`, or plain `http` only where the server address itself may use it;
- one address of printable ASCII without spaces, at most 1,024 characters;
- on the server's host or a subdomain of it (Uguu's `FILE_DOMAIN`, such as `files.example.com`
  for a server at `example.com`), and not a literal address of this computer (`localhost`, `127.x.x.x`, `::1`, the unspecified
address) unless the server address is one too. put.gd doesn't resolve the name to check further. A
  `FILE_DOMAIN` beside the server's host (`files.example.com` for `uguu.example.com`) isn't
  accepted, because put.gd can't tell a domain's owner from its registry (`example.co.uk` beside
  `other.co.uk`) without the public suffix list;
- a single stored file: no user, query or fragment; up to four folders of 1 to 64 letters,
  digits, `_` or `-` (a `FILE_DOMAIN` such as `example.com/files`); then a name of 1 to 255
  letters and digits with at most two extensions of 1 to 32 letters and digits (`.tar.gz`).

Anything else is never recorded, copied or shown as a link, and the upload is shown as unknown
(`uguu_response_unusable`), because the file may be on the server.

Uguu never says whether an earlier upload arrived. When a reply is lost after the whole file was
sent, the upload is unknown (`uguu_outcome_unknown`), and only an explicit **Retry upload** sends
it again, which may leave a second copy.

Links open the file itself, so **Link format → Markdown** and **HTML** write the picture form for
images.

## When the server refuses a file

The message names the server and quotes Uguu's own words where it gave them:

| Server answer | Code | What it means |
|---|---|---|
| `415` `Filetype not allowed` | `uguu_type_refused` | The extension or file type is in the server's `FILTER_EXTENSIONS` or `FILTER_MIME` (by default `.exe`, `.html`, `.svg`, `.jar`, `.apk` and a few others). Upload it elsewhere, or ask the server's owner |
| `413` | `uguu_too_large` | Over the server's size limit, usually its web server's `client_max_body_size` (Uguu's default is 128 MB) |
| `Rate limit, please wait …` (Uguu answers it with `500`) or `429` | `uguu_rate_limited` | The server limits uploads per visitor. Wait, then **Retry upload** |
| Another refusal | `uguu_request_refused`, `uguu_server_error` | The status and the server's words say why |

A refusal below `500` (`400`, `413`, `415`) means nothing was stored. A gateway timeout or
failure (`408`, `502`, `504`), or any other `5xx` after the whole file was sent, says nothing
about what was stored, even in Uguu's own JSON: Uguu answers some failures after it stored the
file ("Failed to change file permissions", `500`) the same way it answers refusals before. Those
uploads are unknown. Uguu's rate limit, checked before anything is stored, is the one `5xx`
treated as a refusal.

## Self-signed and private certificates

put.gd checks the server's certificate against the system's trust store, as every other
destination does. For a server with its own certificate authority, add that authority to the
system trust store (`update-ca-trust` on Fedora, `update-ca-certificates` on Debian and Ubuntu).

## Diagnostics packages

A diagnostics package can be uploaded to an Uguu destination. The package dialog warns that
anyone with the link can download it until the server removes it, and that put.gd can't delete
it.

## Agents

`ui.uguuDestination` (`putgd-cli`) and `drive_uguu_destination` (MCP) inspect the Uguu form, add an
Uguu destination, type the **Server address** (`set` with `field` `server`), switch **Allow plain
HTTP** (`field` `allowInsecureHttp`, `"true"` or `"false"`) and press **Test connection**
(`test`). Settings can also go through `settings.patch`; an `uguu` profile's fields are in
[configuration.md](../design/configuration.md).
