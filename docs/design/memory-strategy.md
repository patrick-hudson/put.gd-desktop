# Resident memory strategy

The idle target is **40 MiB RSS** for the resident and any surviving product
helpers after work drains. Cold idle and settled post-use memory are separate
workloads. Open windows, active encoders, in-flight uploads and an owned large
clipboard payload have different live resource needs. PSS, private memory, swap
and CPU accompany RSS so shared mappings and active work remain visible.

## Keep the event loop; release temporary processes

The resident owns hotkeys, clipboard ownership, tray/menu, shared operation and
history services, recovery and the private command endpoint. Cinnamon/X11,
GNOME Wayland and KDE Wayland use `QCoreApplication`, avoiding graphical platform
initialization simply to wait for an action. QtGui stays linked for images and
key sequences. Other session routes retain the graphical fallback described in
[architecture](architecture.md).

`putgd-ui` starts on demand for the main window and About. Closing its last
window releases the graphical address space after a bounded safe checkpoint;
accepted uploads and native clipboard service continue. Minimize retains the
window. Pausing the resident would retain its memory and stop callbacks needed
for hotkeys, clipboard transfers and operations, so the split uses process exit.

The resident keeps these costs in temporary helpers:

| Work | Owner |
| --- | --- |
| Main window, forms and bounded thumbnail cache | `putgd-ui` |
| Image editing and sanitized export | `putgd-ui --edit-image` |
| Generic image discovery, decode and previews | `putgd-ui --image-job`, offscreen |
| Cinnamon graphical acquisition | `putgd-capture` |
| KDE region surfaces | `putgd-region`; authorized KWin capture stays resident |
| Recording, review, GStreamer and FFmpeg | `putgd-record` |
| Text and QR code recognition: Tesseract, Leptonica and ZXing-cpp | `putgd-ocr`, one job then exit ([text recognition](text-recognition.md#bounds-and-budgets)) |
| AWS SDK/module and TLS | `putgd-s3-worker`, per Linux driver call; while any upload operation runs, kept per lane, and released as each lane goes idle after the last one ends |
| Native B2 HTTP; Google Cloud Storage JSON API and OpenSSL signing; Dropbox API v2 and OAuth2 PKCE; Google Drive API v3 and OAuth2 PKCE; Nextcloud and WebDAV HTTP | `putgd-b2-worker`; `putgd-gcs-worker`; `putgd-dropbox-worker`; `putgd-gdrive-worker`; `putgd-webdav-worker` (one-shot per call, or kept per destination until the upload operation ends, #2397) |
| Catbox and Litterbox HTTP; Imgur through the user's browser; custom uploader HTTP; SFTP over the user's ssh; Proton SDK/account work | `putgd-catbox-worker`; `putgd-imgur-worker` (with the browser's process group as its child, about 0.45–0.8 GB PSS for 4–8 s per upload, ended with the request); `putgd-http-worker`; `putgd-sftp-worker` (with `ssh` as its child); `putgd-proton-runtime` (kept 90 s after an upload, below) |
| Update network checks and AppImage installation | short-lived `putgd-cli` |

GNOME retains its authenticated Shell bridge. Native tray menus are rendered by
the desktop. File choosers run through the XDG portal. The split preserves Qt
input, accessibility, fonts and desktop integration; it does not replace Widgets.

## Bound live data and return freed pages

Known PNG readers verify the signature and disable automatic image-plugin
discovery. Other image formats and font-dependent decoding use the temporary
[image worker](image-worker.md). Qt's PNG writer remains in the resident.
History uses indexed pages and bounded previews rather than loading every row
or remote image. Uploads stream from private immutable artifacts; file size does
not require an equally sized heap buffer. Complete KDE output frames share
storage when composition needs no crop or conversion.

Finished rasters, previews and helper processes drain with their work. Clipboard
ownership is an intentional exception: local-only image bytes remain available
for independent paste, and bounded incremental transfers can retain earlier
versions until completion or deadline. Those bytes count in the measured workload.

A Proton Drive helper is the other exception. After an upload, the
`putgd-proton-runtime` process that served it stays signed in for 90 seconds
(`ProtonProvider::KeptHelperMs`) and then ends by itself; quitting ends it at
once. It is about 83 MiB PSS (Debian 13), kept because the next capture or
upload skips a start of about 1.2 seconds: on live Proton Drive a second
64 KiB upload linked in 2.36 s instead of 3.48 s (medians), with no gain shown
for 3 to 5 MB files. So Proton work has drained only when that helper has
ended, and an idle or settled window that follows Proton work starts after
[`wait_proton_helpers.py`](../../tests/performance/wait_proton_helpers.py)
passes (the P6 recipe in the
[relink replay](../../tools/proton/native_relink/README.md)). The rules are in
the [Proton runtime README](../../tools/proton/README.md).

On glibc, `applyResidentAllocatorPolicy` fixes `M_MMAP_THRESHOLD` at 128 KiB and
`M_ARENA_MAX` at one before application construction. The editor helper uses the
same policy. Large transient allocations can unmap on free; worker churn stays
in an arena whose free pages the idle cleanup can return. Other allocators retain
their own policy. After qualifying work drains, one two-second quiet gate calls
`malloc_trim(0)`. New work stops it. It preserves live clipboard data, fonts and
widgets and has no repeating idle timer.
Thirty quiet seconds after that trim the resident also unmaps the clean
read-only and code pages of its libraries (see [architecture](architecture.md)),
which lowers the reported RSS and PSS well below the idle target without
returning memory beyond the trim's; a press or query maps them back from the
page cache.

## Text recognition keeps its memory out of the resident

Recognition loads Tesseract and its language data, about 4 MiB for English alone, and
needs working memory in proportion to the image. All of that lives in `putgd-ocr`, which
exits after one job. The resident hands it pixels through a sealed memory file and
reads the result back through another. The resident's own cost is one grey copy of the
image for the length of the job, and an optional result for an agent. That result is one byte array of at most 4 MiB, never a parsed tree, kept at most
120 seconds, after which the resident asks for heap reclamation. No other binary may
need Tesseract, Leptonica or ZXing-cpp, and the package audits check it. The helper's
budget is 320 MiB of resident memory for the whole job with English data, plus the trimmed size of any other
language's data, 384 MiB at most. The
measurements are in [text recognition](text-recognition.md#performance-and-memory).

Measured on candidate fe838a950 on Mint after 20 monitor jobs, 5 region jobs and a 180 second wait, the
resident was back at 10,040 KiB RSS and 5,795 KiB PSS with the native package and 10,816 KiB and 8,967
KiB with the AppImage, none of the engine libraries was mapped, every helper had exited, and the frozen
Gate C evaluator was met.

## Measure the complete workload

Current tools and evaluators live under [tests/performance](../../tests/performance/);
[tray/progress testing](https://github.com/putgd/test-harness/blob/trunk/docs/testing/tray-progress.md) covers native functional workloads.
The [earlier memory record](../history/testing-memory.md) preserves superseded
experiments, including the old three-window workload.
Use production Release binaries, exact source/build identities, private synthetic
profiles and short preflighted socket paths. Preserve the frozen harness and its
parameters. Count the whole product family, including transient, escaped or
reparented children; record normal helper exit rather than inferring it from
process absence. Keep cold idle, open History, closed History and post-upload
settle intervals distinct. RSS, PSS and private bytes are distinct metrics.

The [acceptance matrix](https://github.com/putgd/test-harness/blob/trunk/docs/testing/acceptance-matrix.md) defines package/desktop-specific
memory gates, including quiet idle windows. Run Cinnamon, GNOME and KDE functional
and memory rows in parallel where capacity permits, on the same candidate.
Sample only in Kubernetes jobs on otherwise idle workers. Report any unavailable
measurement as a gap. Preserve
samples, saved visuals, failures, identities and cleanup receipts.

For a dated example, the [2026-10-31 physical native receipt](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-31-native-pass/README.md#b-379-physical-m74)
measures nightly `v26.1031.3384-nightly` on Mint 22.3 Cinnamon/X11 with a synthetic
10,000-row history and loopback destinations: cold RSS 31.18 MiB, History-closed
RSS 35.30 MiB, and post-burst settled RSS 32.56 MiB, each over a 300-second window.
These are that build's scoped memory results; the receipt separately records its
functional/performance failures and other desktops' outcomes. Acceptance always
uses evidence for the exact build and desktop being assessed.
