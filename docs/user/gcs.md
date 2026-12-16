# Google Cloud Storage destination

put.gd uploads to Google Cloud Storage through its native JSON API (`gcs`, #2339). Requests
run in a dedicated helper process, `putgd-gcs-worker`, using OAuth2 Service Account JWT
authentication (`RS256`) and atomic generation/metageneration preconditions for conditional
writes and deletion.

## Setting it up

1. In the Google Cloud Console, create or choose a bucket. Bucket names follow GCS rules:
   3–63 characters (up to 222 characters for dotted domain-verified names such as
   `gcs.example.com`), lowercase letters, digits, hyphens, underscores and dots, starting and
   ending with a letter or digit, and not starting with `goog` or containing `google` or `g00gle`.
2. Create a Service Account and grant it object-level permissions on that bucket (such as
   **Storage Object User** or **Storage Object Admin**: `storage.objects.create`,
   `storage.objects.get`, and `storage.objects.delete`). put.gd does **not** need
   `storage.buckets.get`, `storage.objects.list`, or project-wide permissions.
3. Under the Service Account's **Keys** tab, create a JSON key (`.json` file with
   `"type": "service_account"`).
4. In put.gd, open **Destinations → Add destination → Google Cloud Storage**.
5. Enter the **Bucket** name. **Folder in bucket** is optional (no leading `/`, `//`, `.` or `..`
   segments): uploads go under that prefix when set, and to the bucket root when empty.
6. Choose who can open files (see [Links](#links)).
7. Under **Credentials**, paste the Service Account JSON key into the masked **Service account
   key** field or choose **Import key file…** to select the `.json` file. Choose **Save to
   keychain** to store it in the system keychain, or **Use for this session** to keep it in
   memory until put.gd quits. The Service Account JSON key, private key and access tokens never
   enter `config.json`, History, logs, test journals, or diagnostics.
8. Press **Test upload and link**. It uploads a synthetic file with `ifGenerationMatch=0`,
   verifies anonymous link access with a fresh unauthenticated client (and in **Private bucket**
   mode also verifies that unsigned access is denied with HTTP 401/403), removes the test
   generation conditionally, and probes resumable upload initiation and cancellation.

## Links

- **Public bucket: links that never expire** (the default for a new GCS destination):
  - When **Link domain** is empty, put.gd builds default public HTTPS URLs from the API endpoint
    (`https://storage.googleapis.com/<bucket>/<object>` in production), using path-style
    addressing so both plain and dotted bucket names work cleanly.
  - When **Link domain** is set (for example `https://gcs.example.com`), put.gd builds
    `https://<customDomain>/<object>`.
  - Use a **dedicated public bucket** for public links. Granting `allUsers` **Storage Object
    Viewer** (`roles/storage.objectViewer`) on a bucket exposes both object contents and bucket
    object listings to anyone on the internet; never grant it on a bucket that holds private
    files. Alternatively, keep the bucket private to the public internet and serve public reads
    through your own CloudFront, Cloud CDN, or Load Balancer custom domain. put.gd never changes
    bucket IAM policies or ACLs.
- **Private bucket: links that expire**:
  - put.gd signs V4 Signed URLs (`GOOG4-RSA-SHA256`) locally with the Service Account private
    key for 1–7 days (default 7 days, capped at GCS's 7-day maximum).
  - V4 Signed URLs derive from the API endpoint (`https://storage.googleapis.com/<bucket>/<object>`
    in production), ignoring **Link domain**, and carry the Service Account's `client_email` in
    the `X-Goog-Credential` query parameter as required by the GCS V4 signing format.
  - Link expiry stops the signed URL from working; it does **not** delete the object from the
    bucket. Signed URLs address the object name rather than an immutable generation.
  - **Copy link** in History refreshes an **expired** V4 Signed URL (`refreshLink`) once the
    destination's saved credentials are loaded and `stat` confirms the recorded object generation
    and publication metadata still match.
  - **Test upload and link** fails in this mode if unsigned anonymous access to the synthetic test
    object is allowed (requiring HTTP 401/403), catching a bucket whose objects are publicly
    readable without proving the bucket's overall IAM policy for other objects.

## Transfers, storage class and deletion

- **Uploads:** Files up to 8 MiB upload in one `uploadType=multipart` request; files over 8 MiB
  use GCS resumable uploads (`uploadType=resumable`) in 256 KiB-aligned chunks with a durable
  resume checkpoint (`uploadId`) before the first chunk, `308 Resume Incomplete` confirmed-offset
  probing, and clean cancellation (`DELETE`, accepting GCS's HTTP 499 response). New uploads use
  `ifGenerationMatch=0` (HTTP 412 is reported as a collision); explicit conditional replacements
  send `ifGenerationMatch` and `ifMetagenerationMatch`. If resumable cancellation cannot be
  confirmed, the session URI stays recorded in the upload journal for retry or cleanup
  abandonment.
- **Storage class:** Under **Advanced connection settings**, **Storage class** defaults to
  **Bucket default** (omits `storageClass` so the bucket's configured default applies), or you
  can choose `STANDARD`, `NEARLINE`, `COLDLINE`, or `ARCHIVE`.
- **Deletion:** History deletion checkpoints intent durably, verifies the live object's
  `generation`, `metageneration`, and `putgd-publication-id` metadata (refusing with `changed` if
  the live object was replaced or modified), and sends an atomic conditional `DELETE` naming
  `generation`, `ifGenerationMatch`, and `ifMetagenerationMatch`. This targets only the exact
  uploaded generation without leaving noncurrent copies behind on versioned buckets; however,
  bucket soft-delete policies, retention policies, object holds, and browser or CDN caches can
  still affect when deleted bytes are permanently purged or stop being served.
- **Encrypted links and albums:** Both public and V4 signed GCS destinations support
  [encrypted links](../design/encrypted-links.md) and albums once **Test upload and link** passes
  the HTML viewer check. Two-file encrypted uploads over 64 MB require public links; V4 signed
  links support single-file encrypted pages up to 64 MB.

## Agents

`ui.gcsDestination` (`putgd-cli`) and `drive_gcs_destination` (MCP) inspect and edit the
Google Cloud Storage destination form, add a GCS destination, and report key-chooser and
validation state without ever exposing the Service Account JSON key, `client_email`, or
`private_key`. Opening or driving the key file chooser uses `ui.fileDialog` (`dialog: "gcsKey"`)
or `drive_file_dialog` (`dialog: "gcsKey"`). Settings changes can also go through
`settings.patch`; a `gcs` profile's fields are described in
[configuration.md](../design/configuration.md).
