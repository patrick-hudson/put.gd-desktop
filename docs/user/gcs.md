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
   `storage.objects.get`, `storage.objects.delete`, and optionally `storage.objects.list`).
   put.gd does **not** need `storage.buckets.get` or project-wide permissions.
3. Under the Service Account's **Keys** tab, create a JSON key (`.json` file with
   `"type": "service_account"`).
4. In put.gd, open **Destinations → Add destination → Google Cloud Storage**.
5. Enter the **Bucket** name. **Folder in bucket** is optional: uploads go under that prefix
   when set, and to the bucket root when empty.
6. Choose who can open files (see [Links](#links)).
7. Under **Credentials**, paste the Service Account JSON key into the masked **Service account
   key** field or choose **Import key file…** to select the `.json` file. Choose **Save to
   keychain** to store it in the system keychain, or **Use for this session** to keep it in
   memory until put.gd quits. The key never enters `config.json`, History, logs, or diagnostics.
8. Press **Test upload and link**. It checks bucket reachability without requiring
   `storage.buckets.get`, uploads a synthetic file, fetches the link anonymously, removes the
   test generation conditionally, and probes resumable upload initiation and cancellation.

## Links

- **Public bucket: links that never expire** (the default for a new GCS destination):
  - When **Link domain** is empty, put.gd builds default public HTTPS URLs using path-style
    addressing: `https://storage.googleapis.com/<bucket>/<object>` (which works for both plain
    and dotted bucket names).
  - When **Link domain** is set (for example `https://gcs.example.com`), put.gd builds
    `https://<customDomain>/<object>`.
  - Make sure the bucket (or its CloudFront / Cloud CDN / Load Balancer origin) allows public
    object reads (`allUsers` with `roles/storage.objectViewer` for direct
    `storage.googleapis.com` URLs). put.gd never changes bucket IAM policies or ACLs.
- **Private bucket: links that expire**:
  - put.gd signs V4 Signed URLs (`GOOG4-RSA-SHA256`) locally with the Service Account private
    key for 1–7 days (default 7 days, capped at GCS's 7-day maximum).
  - V4 Signed URLs always target `https://storage.googleapis.com/<bucket>/<object>`, ignoring
    **Link domain**.
  - **Copy link** in History generates a fresh V4 Signed URL (`refreshLink`) after verifying the
    recorded object generation and publication metadata still exist.

## Transfers, storage class and deletion

- **Uploads:** Small files upload in one `uploadType=multipart` request with `ifGenerationMatch=0`
  (HTTP 412 is reported as a collision, never silently overwritten). Larger files use GCS
  resumable uploads (`uploadType=resumable`) in 256 KiB-aligned chunks with durable resume
  checkpoints before the first chunk, `308 Resume Incomplete` offset probing, and clean
  cancellation (`DELETE` handling GCS's HTTP 499 response).
- **Storage class:** Under **Advanced connection settings**, **Storage class** defaults to
  **Bucket default** (omits `storageClass` so the bucket's configured default applies), or you
  can choose `STANDARD`, `NEARLINE`, `COLDLINE`, or `ARCHIVE`.
- **Deletion:** History deletion checkpoints intent durably, verifies the live object's
  `generation`, `metageneration`, and `putgd-publication-id` metadata, and sends an atomic
  conditional `DELETE` naming `generation`, `ifGenerationMatch`, and `ifMetagenerationMatch`.
  This deletes only the exact uploaded version on both versioned and non-versioned buckets
  without leaving noncurrent copies behind.
- **Encrypted links and albums:** Both public and V4 signed GCS destinations support
  [encrypted links](../design/encrypted-links.md) and albums once **Test upload and link** passes
  the HTML viewer check. Two-file encrypted uploads over 64 MB require public links; V4 signed
  links support single-file encrypted pages up to 64 MB.

## Agents

`ui.gcsDestination` (`putgd-cli`) and `drive_gcs_destination` (MCP) inspect and edit the
Google Cloud Storage destination form, add a GCS destination, open the key file chooser, and
inspect validation state without ever exposing the Service Account JSON key, `client_email`, or
`private_key`. Settings changes can also go through `settings.patch`; a `gcs` profile's fields
are described in [configuration.md](../design/configuration.md).
