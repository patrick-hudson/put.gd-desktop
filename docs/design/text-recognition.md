# Text recognition and QR codes

put.gd can copy the text out of a screen capture, emoji included, and read QR codes in it.
It can also show a QR code for an uploaded file's link. This is
[#1428](https://github.com/putgd/put.gd-desktop/issues/1428), with emoji from
[#1748](https://github.com/putgd/put.gd-desktop/issues/1748) and the
PaddleOCR engine (`PP-OCRv6 Tiny`) from
[#2364](https://github.com/putgd/put.gd-desktop/issues/2364). The user's view
is in the [user guide](../user/user-guide.md#copy-text-from-the-screen). This page is the
contract.

Recognition happens only when someone asks for it, and nothing recognized is ever stored.
It runs in one temporary helper, `putgd-ocr`, that is confined to a sandbox, takes
pixels in sealed memory and gives text back in memory. PaddleOCR uses the bundled PP-OCRv6 Tiny
model and CPU-only ONNX Runtime by default. Tesseract remains available. The
resident and `putgd-ui` never link or load Tesseract, Leptonica, ZXing-cpp or ONNX Runtime.

## What it does

| Where | What | Starts from |
| --- | --- | --- |
| The Copy text action | Select a region, copy its text and QR code contents to the clipboard, and say how much in a notification | The command band, the tray, a hotkey, `action.invoke {"action":"text"}` |
| The editor's Copy text tool | Select recognized words on the canvas and copy them. List the codes found. Quick redact adds Redact marks over text of five kinds, the account's own name and the user's saved list | The tool (G) at the end of the toolbar, `editor.recognize` |
| History's Copy text | The same as the action, read from an image's retained local copy | An image item's inspector and menu, `history.copyText` |
| History's Show QR code | A QR code of the item's link, with Copy image and Save | A link item's inspector and menu, `history.qr` |
| `text.recognize` | Recognition for an agent from a region, a window, a monitor, the desktop, the clipboard, a file or a History item | The session methods, `putgd-cli` and MCP |

What it does not do:

- It does not search History by the text inside captures.
- It does not recognize anything on its own, in the background or ahead of time.
- It does not auto-download models in the background, download Tesseract language data,
  translate, describe images, read handwriting, read linear barcodes or PDF417, or open a
  link from the action or from a notification. (A separate user copy of the PaddleOCR `PP-OCRv6 Tiny`
  model pack is downloaded only on explicit user or agent request, with SHA-256 verification,
  via `putgd-cli`.)
- It has no rectangle parameter for a region. An agent that knows an area captures a
  monitor, window or desktop and filters the returned words by their boxes.

## The Copy text action

1. **Start.** The tray's **Copy text from region**, the main window's **Copy text**
   button, the `text` hotkey (unassigned by default) or `action.invoke {"action":"text"}`
   with an optional `delaySeconds`. A screen that is locked refuses it as it refuses every
   capture.
2. **Select.** The region selector of **Capture region** on that desktop, live or
   screenshot-first as configured. Escape cancels. The selector's visible hint is the generic
   one that every action gets, so it does not say that the capture copies text. The capture delay, the "Also delay captures started by a
   hotkey" preference and their ordering work as they do for a region. A text capture never
   changes the rectangle that **Repeat last region** remembers.
3. **Recognize.** The pixels go to `putgd-ocr`. It reads codes first. Then, at the same time, it
   names the emoji it finds in the colour plane, leaving out any inside a decoded code (see
   [emoji](#emoji)), and recognizes the text in grey copies with the codes' areas filled with the
   background. Last, it puts each emoji in place of what it read there.
4. **Copy.** One plain-text clipboard write, then one desktop notification:

   | Found | Clipboard | Notification |
   | --- | --- | --- |
   | Text | The text | "Copied 214 characters" |
   | Text and codes | The text with each code's content on a line of its own | "Copied 214 characters and 1 code" |
   | Only codes | The content, one per line | "Copied 1 code" |
   | Nothing | Unchanged | "No text found" |
   | Nothing, because the time ran out | Unchanged | "Couldn't read any text in time. Try a smaller area." |
   | The user changed the clipboard first | Unchanged | "Text not copied: the clipboard changed" |
   | The write failed | Unchanged | "Text could not be copied" |

   When an agent asks for the copy, a code put.gd recognises as holding a secret is copied as a
   placeholder such as `[2FA QR code withheld]` (see [the editor](#the-editor)'s Quick redact QR codes,
   #1941 and #1962).

   One character reads "1 character" and one code "1 code". Characters are counted as a person
   counts them (grapheme clusters): an emoji with a skin tone, a flag or a family is one. When the result was cut but holds something, the
   message adds a second line, "The text was cut at a size or time limit.". When a language
   from Settings had no data, it adds "(German data is missing)" or "(German and French data
   are missing)". So does Copy text of a page whose script was detected but whose language has no
   data (see [pages in another script](#pages-in-another-script)). The notification is titled "Copy text", never contains recognized text, a
   host name or code content, and has no action buttons. A failed operation is titled "Text
   recognition failed" and carries the error's fixed message. A second press while one runs
   notifies "Text recognition is still running" and changes nothing else. With notifications
   off the copy still happens.

   A code's line goes before the first text line whose top edge is below the code's centre. When the
   text gives one column after the other, the code goes among the lines of its own column (#3026): the
   lines above and below it that share some of its width show which column that is.
5. **Nothing recognized is stored.** See [operations, journal and clipboard](#operations-journal-and-clipboard).

The action never opens a link.

## Sources of `text.recognize`

| Source | How the pixels are acquired |
| --- | --- |
| `region` | The native selector, as the action does it |
| `window`, `monitor`, `desktop` | The adapter's `prepareAcquisition` for that source. Identity is frozen and pixels are read at the same points as for a capture on that adapter. Recognition changes no adapter's acquisition timing. A source an adapter cannot capture reports that adapter's own error |
| `clipboard` | An image on the clipboard, or exactly one copied local PNG or JPEG file, reserved as a clipboard import is. Anything else is `source_unsupported` |
| `file` | An absolute path to a local regular PNG or JPEG file, opened once and never through a link. A PNG is decoded in the resident with image-format detection off. A JPEG is decoded by the [image worker](image-worker.md) |
| `history` | The item's retained local copy, checked against its recorded size and SHA-256. Nothing is downloaded |

The screen sources hold the one interactive-acquisition slot (`busy_selecting`) until their
pixels are delivered. Every source counts against the pending-operation limit. The resident
runs one text operation at a time, counted from acceptance. A second request is refused with
`text_busy`, so a job never waits behind another one's selection.

## The `putgd-ocr` helper

`putgd-ocr` is a temporary helper that follows the [image worker](image-worker.md)'s
control protocol: a framed control pipe, a nonce, the build identity, an authenticated
checkpoint and a deadline fixed by the parent. It differs in how data moves and how it is
confined.

| Part | Source | Role |
| --- | --- | --- |
| `textjob` protocol | `src/core/TextJobProtocol.*` | The messages, bounds, error vocabularies, the filters for untrusted text, the language table and `paddleAutomaticLanguages()` |
| `TextJob` | `src/core/TextJob.*` | The parent side, used by the resident and by the editor. Starts one helper (passing `--engine` and, only for a separate user pack, `--model-dir`), reaps it, reads its result |
| `SpellingLines` | `src/core/SpellingLine.*` | Takes red spelling lines out of the copy that `TextJob` hands to the helper for PaddleOCR ([below](#red-spelling-lines-3220)). Qt Gui only |
| `paddleModel` | `src/core/PaddleModel.*`, `src/core/PaddleModelManifest.h` | Pinned PP-OCRv6 Tiny manifest, retired-pack upgrade/removal support, path/ownership validation, cross-process locking (`.putgd-mut-<leaf>.lock` and `.putgd-rd-<leaf>.lock`), SHA-256 inspection, safe removal and non-spawning ORT library probe. Qt Core only |
| `OcrModelService` | `src/app/OcrModelService.*` | Resident manager for the bundled pack and optional user download: startup staging cleanup, async `putgd-ocr --ort-probe`, explicit download/cancel/delete via `putgd-cli --download-ocr-model`, and off-thread SHA-256 verification |
| `OcrModelDownload` | `src/cli/OcrModelDownload.*` | Short-lived `putgd-cli --download-ocr-model [--model-dir <path>]` child: HTTPS-only download, SHA-256 and exact-size verification, and atomic publication (`renameat2` `RENAME_EXCHANGE`) |
| `TextService` | `src/app/TextService.*` | The resident's interface that the action, `text.recognize` and History call. Owns a text operation from acceptance to its end and reports `capabilities.text` |
| `TextBackend` | `src/app/TextBackend.h` | The seam the service sees. Tests inject a fake |
| `putgd-ocr` | `src/ocr/` | The helper: confinement, `RecognitionBackend` seam (`src/ocr/RecognitionBackend.h`), Tesseract backend, `PaddleEngine` (`src/ocr/PaddleEngine.*`) and lazy `OrtRuntime` (`src/ocr/OrtLoader.*`), ZXing codes, emoji templates, copy filter |
| `textjob::runChild` | `src/ocr/TextJobChild.*` | The helper's half of the protocol, which maps the input and writes the result |

The helper links a Qt Core only protocol library, not `putgd_core`, which brings Qt GUI and
Qt SQL. The package audits refuse a `putgd-ocr` that needs QtGui, QtSql, QtNetwork,
QtDBus or `libonnxruntime` (`libonnxruntime` is loaded strictly via `dlopen` on demand). It
has no display, session socket, configuration or credentials. `putgd-ocr --version-json`
prints the build identity before it reads any input or confines itself, so a package audit
can identify it without a control pipe or any data. `putgd-ocr --ort-probe` probes for a
compatible ONNX Runtime shared library (requesting ONNX Runtime C API v21 via
`putgd::ocr::kOrtApiVersion`), prints compact JSON
`{bundled, available, version, library, error}` and exits `0` when found or `1` otherwise.
The `bundled` flag records whether all four embedded files verified. The separate
`putgd-ocr --verify-model` audit prints `ppocrv6-tiny` and exits 0 on success, or exits 1
on failure, without loading ONNX Runtime. The helper defaults to bundled PaddleOCR.
`--engine tesseract|paddle` and optional `--model-dir <path>` select the backend before confinement
(never in the bootstrap frame). Development/test builds (`BUILD_TESTING=ON` with an empty
`PUTGD_RELEASE_TAG`) also accept `--unverified-test-model` so confinement tests can exercise
synthetic tiny ONNX models; release builds compile it out and the release audit rejects it.
`--version` is not supported.

### How data moves

| Step | Rule |
| --- | --- |
| Input | A sealed memfd. The parent decodes the image and applies the crop and every Redact mark. In strips of 256 rows it flattens alpha onto white, at the image's own pixels whatever its device pixel ratio (a scaled screen's capture has one), and writes each strip twice: as 8-bit grey and as 8-bit RGB, the colour that finds emoji. The memfd holds a 32-byte header (the bytes `PGTJ`, version 2, width, height, stride, colour stride and two zero words, little-endian), the grey plane, then the colour plane. Rows are packed: the header is refused unless the stride is the width and the colour stride three times it. The parent writes the header, then starts the child, so the child loads its libraries and confines itself while the strips are written (#1929). The child's input descriptor is the memfd opened again read-only, so the child can't change what it is about to read. The parent lets the image go once the strips are written, adds the seals `F_SEAL_WRITE`, `F_SEAL_SHRINK`, `F_SEAL_GROW` and `F_SEAL_SEAL`, closes its own copies, and only then sends the bootstrap; the child opens the input once activated after it. If writing or sealing fails, or the job is cancelled first, the parent ends the child without a bootstrap. The mapping never counts in the parent again. The child maps it read-only, and checks the seals and the exact size first. It reads the colour plane row by row and lets each run of rows go as it passes them. It reads rows again only inside a large coloured region (a chat bubble) and around each colour glyph it examines (to find its background, grow its box and match it), and lets those go too, so the colour plane never sits whole in its resident set |
| Descriptors | The child gets the input at descriptor 3 and the output at descriptor 4, set by `dup2` in the child-process modifier. Every other descriptor is closed on `exec`, and the helper closes the rest itself before it does anything. Descriptor 2 stays a capped pipe that the parent discards |
| Environment | Cleared. The child gets only `PUTGD_TEXT_DATA` (the language data directories, in lookup order), `OMP_THREAD_LIMIT=1` and `LC_ALL=C.UTF-8`, plus `PUTGD_TEXT_UNHINGED=1` when [Unhinged mode](#unhinged-mode) is on |
| Output | A second memfd the parent opened. The helper writes JSON of at most 8 MiB only through that inherited descriptor, never by a path. The parent reads it only after the authenticated checkpoint (its byte count and SHA-256 must match) and a zero exit, through its own descriptor |
| Staging | None. Recognized text never reaches a disk, and neither do pixels from the screen, from the clipboard image or from a PNG file. A JPEG from the `file`, `clipboard` or `history` source is decoded by the image worker, which stages a copy of that file under `/tmp` as it does for every import |
| Lifetime | One job, then exit. `PR_SET_PDEATHSIG` ends the helper with its parent. The parent starts and waits for the helper on one thread that outlives it, because the signal follows the starting thread |
| One at a time | A second job in the same process is refused at once with `text_busy`. Nothing queues |

### Red spelling lines (#3220)

A red wavy line under a misspelt word runs through the feet of the letters, and both engines misread
them: LibreOffice Calc underlines every email address in a column. For PaddleOCR, `TextJob` therefore takes
such lines out of the copy in the memfd before it seals it. The picture itself, what the editor shows and what
is saved or uploaded never change. All uses of text recognition with PaddleOCR read the cleaned copy.

Tesseract reads the picture with its lines. In small monospaced or narrow type a line holds the letters of a
word together, and without it Tesseract reads the word in pieces (`dovecote@hol Lowoak .de`, #3669): on 2,812
made-up addresses it left 120 readable with the lines and 122 without.

- **Why this works.** Applications draw the line half transparent, and it repeats every few pixels. So its
  color and its strength at each place can be learnt from the gaps between letters, and the pixel under it
  computed back, colored edges of smoothed letters included. Where the line is nearly solid (over 86 %)
  nothing shows through, and the pixel becomes a mean of the nearest ones above and below.
- **What counts as a line.** Red over grey, white or black paper, 10 pixels wide or more and at most 10
  rows high, whose middle goes up and down by at least 0.7 pixels and never pauses. A pattern of 4 to 32
  pixels has to repeat at least three times and explain the pixels that show only paper with a mean error
  of 5 % or less. Shorter lines, and long ones made of several words, count only when they fit a pattern
  learnt on the same page. The paper's color must show in two thirds of the rows. Anything else
  stays as it is, to the pixel: red text, straight or dashed lines, borders, charts and pictures.
- **Limits.** Green or blue lines (grammar) and dotted ones stay. A strip of the page with more than
  60,000 runs of red pixels is taken for a picture and skipped; the other strips are still searched.
  All lines of a page together hold at most 3 million pixels; lines past that stay.
- **Cost.** The rows are searched while they are written, when the helper is still starting. The job's deadline
  and its cancellation stop the search too.

### Confinement

The helper confines itself at the top of `main`, before it reads any input. If any part
cannot be installed, the job fails with `helper_sandbox_unavailable`. That failure is the
authority. The resident's capabilities report only the known prerequisite in advance, the
kernel's Landlock version, and nothing stronger.

- `PR_SET_NO_NEW_PRIVS` and `PR_SET_DUMPABLE 0`.
- Resource limits: no core file. `RLIMIT_DATA` at 576 MiB, lowered to 480 MiB when the job
  reads English only, or 528 MiB when that job may also [detect a script](#pages-in-another-script). `RLIMIT_CPU`, which covers the whole process, at 21 seconds times the engine ceiling counted
  before confinement, with the hard limit one second higher. Both are capped at any hard limit the
  helper inherits, so they can be equal. `RLIMIT_FSIZE` at
  8 MiB, which is also the output cap. `RLIMIT_NOFILE` at 32. There is no `RLIMIT_AS`, because
  mapped libraries and glibc's reservations would trip it.
- **Landlock** through system calls, ABI 3 or later so that truncation by path is covered.
  The helper may read `/usr/lib`, `/usr/lib64`, `/lib`, `/lib64`, `/proc/self`,
  `/proc/cpuinfo` (read-only file for ONNX Runtime CPU feature/topology detection; `/dev/dri`
  and `/dev/kfd` are never granted, so the helper has zero GPU or device access),
  `/sys/devices/system/cpu`, the language data directories (for Tesseract) or the validated
  model directory descriptor (only for a separate PaddleOCR pack), and under its own installation prefix only
  `lib`, `lib64` and `share/putgd` (the AppImage's bundled engines, bundled
  `libonnxruntime.so.1` where shipped, and English data). It may write nowhere. TCP is denied
  from ABI 4. The signal and abstract-socket scopes are set from ABI 6. This is what stops a
  compromised helper from writing `~/.bashrc` or reading `~/.aws/credentials`.
  - **The rules are symlink-safe.** Landlock grants the directory a path resolves to, so every
    path is resolved first. A prefix that is `/`, a home directory or anything above one grants
    nothing, and a `lib` that is a symlink into a home directory grants nothing. A user language
    directory is granted only when it reaches the home directory without a symlink below it. A
    prefix such as `/home/alice/bin` therefore never exposes `/home/alice`.
  - **PaddleOCR `--model-dir` confinement (#2364).** Before confining itself, `putgd-ocr
    --engine paddle --model-dir <path>` validates the model directory with
    `openSafeModelDirectory()`: it walks every path component with `O_DIRECTORY | O_NOFOLLOW`
    (preserving Atomic Linux's home-directory alias such as `/home/user` → `/var/home/user`
    while rejecting symlinks elsewhere), checks that both the parent and leaf directories are
    owned by the effective user and not writable by others or a shared group (standard Linux
    user-private groups are allowed), opens `<parent>/.putgd-rd-<leaf>.lock` read-only with
    `O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC` (so a FIFO cannot block startup and the confined
    helper holds zero writable filesystem descriptors), acquires a blocking shared `flock`
    (`LOCK_SH`) on it before opening `<leaf>` so concurrent atomic pack replacement never
    unlinks files out from under a reader, verifies `/proc/self/fd/<fd>` never covers `/`
    or the home directory, and passes the open descriptor directly into Landlock
    (`readableFds`). `PaddleEngine` then reads every file strictly via `openat()` on that
    descriptor without re-resolving `--model-dir` by pathname, and production `putgd-ocr`
    enforces the pinned manifest's exact filenames, byte sizes and SHA-256 digests on the exact
    bytes handed to inference.
- **seccomp** on every thread (`SECCOMP_FILTER_FLAG_TSYNC`), a hand-written x86_64 deny list
  with the architecture checked and x32 numbers refused. Landlock does not cover everything, so
  the filter also denies what changes something outside the process:
  - **Killed, the whole process:** `execve`, `execveat`, `ptrace`, `process_vm_readv`,
    `process_vm_writev`, `pidfd_getfd`, the three `io_uring` calls, `bpf`, `perf_event_open`,
    `userfaultfd`, `keyctl`, `unshare`, `setns`, `mount`, `pivot_root`, `chroot`, `fork`, `vfork`,
    and any `clone` that is not a thread or that asks for a new namespace. The helper can start
    threads but no process, and nothing can outlive it.
  - **Fail with `EPERM`:** `socket` and `connect`. The `chmod` and `chown` families, extended
    attributes, file times, `mknod`, `link`, `symlink`, `rename`, `unlink`, `rmdir`, `mkdir` and
    `truncate`. `setpriority`, `ioprio_set`, `kcmp`, `process_madvise` and `process_mrelease`.
    System V IPC and POSIX message queues. `add_key` and `request_key`. The new mount API.
    `tkill` and `pidfd_send_signal`. `clone3` fails with `ENOSYS`, so glibc falls back to `clone`.
  - **Allowed only for the helper itself (pid 0 or its own pid):** `prlimit64`, the `sched_set*`
    calls, `migrate_pages` and `move_pages`. A helper therefore cannot change another process's
    resource limits, such as setting the parent's hard CPU limit to zero.
  - **Signals only to itself:** `kill`, `tgkill`, `rt_sigqueueinfo` and `rt_tgsigqueueinfo` are
    allowed with the helper's own pid as the target and nothing else. Below Landlock ABI 6 nothing
    else would stop a helper from killing its parent.
- Sanitizer builds skip the memory limit, the dumpable setting and the `ptrace` kill, which
  the sanitizers need. Confinement is tested on builds without a sanitizer only.

The architecture is x86_64, the only packaged one. The Landlock ABI of each host the engine
was tried on: Mint 22.3 on m74 (kernel 6.14) 6, Debian 13 on d69 (6.12) 6, Kubuntu 26.04 on
k72 (7.0) 8, Fedora 44 on f44 (7.2) 10, and GitHub's runners 8. The confinement test passes on
m74, d69, k72 and f44 and in CI's `ubuntu:24.04` container as an unprivileged user. It tries a
socket, an `exec`, a child process, a write in the home directory, a read outside the allowed
directories, a read beside a symlinked prefix, a signal to its parent, a `chmod` in the home
directory, a change to its parent's limits and a read of another process's memory, after a
banded, parallel recognition, and all of them fail.

### Bounds and budgets

| Bound | Value |
| --- | --- |
| Input | At most 24 megapixels and at most 32,768 pixels on a side. More is refused with `input_excessive`, which is the editor's own limit. As 8-bit grey and 8-bit RGB that is a memfd of at most 96,000,032 bytes: the 32-byte header, 24,000,000 bytes of grey and 72,000,000 of colour. For a PNG the resident also applies the configured image limits |
| Deadline | Fixed by the parent before it prepares the input, 20 seconds at most. At the deadline the parent ends the exact child, with terminate and then kill, and the job is `text_job_timeout`. Cancellation is checked between waits |
| Result | Text at most 1 MiB. At most 20,000 words of at most 256 bytes each. At most 64 codes of at most 8 KiB each. Over a bound the result is cut there and `truncated` is true. The 8 MiB output cap governs all of them together, and the helper cuts candidates first, then words, then codes, then text |
| Emoji | At most 512 candidate glyphs are matched. Over all its passes the scan stops taking runs of colour pixels after the row that reaches or exceeds 1,048,576. It stops once 3 seconds have passed since the helper began recognition. That clock starts before the codes are read, and the scan itself starts after them. The limit is checked while it reads rows, groups and matches. What it found stays. A cut scan does not mark the text `truncated` |
| Languages | At most three per job and at most 64 MiB of data files in all. A language that a data file pulls in by itself counts toward both. Over either limit the job fails with `language_unavailable`. The [script check](#pages-in-another-script) may read two files more, `osd` and one language, within the same 64 MiB; one of those that doesn't fit ends the check, never the job |
| Memory | One budget: peak resident size of the whole job of 320 MiB with the shipped English data, which is a 4 MB file. Other languages add the trimmed size of their data beyond English, 384 MiB at most. The budget is the threshold the helper checks before it starts another engine. `RLIMIT_DATA`, about one and a half times the budget, is 576 MiB from the start and is lowered to 480 MiB when the job asks for English alone (528 MiB when that job may detect a script). The script check's `osd` and language data grow the budget like any language beyond English. The resident set size is what acceptance measures |

With Tesseract, the helper recognizes on up to eight engines at once and starts another engine
only while its resident set stays under the budget, so the budget decides how many cores a job
can use. A worker that has read one task reserves only the working memory its next task needs
beyond the largest it has read, and an extra engine is counted without the language data it
shares. (With PaddleOCR, the helper overlaps post-confinement ONNX Runtime and DBNet
initialization with input transfer, preloads the recognizer session during detection when the
model fits the compact size cap, and runs concurrent `SHARED_SESSION` crop workers — or `1×N`
for large models — using a separately computed physical-core count capped at 6; see
[PaddleOCR engine](#paddleocr-engine-2364).) There is no smaller memory
figure for small regions. The helper is transient, and the memory buys speed.

### Unhinged mode

`preferences.unhingedMode` (Settings → Advanced → Performance, off by default, [#1937](https://github.com/putgd/put.gd-desktop/issues/1937)) raises the concurrency limits put.gd sets on four kinds of work: text recognition, live recording's colour conversion and software encoders, History's poster frames for videos, and History's thumbnails. Each keeps its deadline and output bounds; the memory and CPU-time limits that follow the thread count grow with it, as below. With the switch off, the engine, faster-core, memory and second-read figures elsewhere in this document are the ones that apply. (For Tesseract, those limits govern multi-engine concurrency and second reads; for PaddleOCR, `intra_op` threads remain capped at 6 physical cores and no Tesseract second-read passes run.)

| Limit | Off | On |
| --- | --- | --- |
| Recognition engines (Tesseract) | At most eight, one per CPU the process may use | At most one per CPU the process may use. Affinity and the cgroup `cpu.max` quota still apply. As with the switch off, fewer start when the tasks, the time left or the memory budget allow fewer |
| Faster cores (#1929) | On a mixed machine, the engines keep to the faster CPUs when those hold at least four physical cores and slower CPUs are allowed too | Not applied: every allowed CPU |
| Memory budget | 320 MiB, 384 MiB at most with other languages; `RLIMIT_DATA` 1.5 times the ceiling, lowered to 1.5 times the budget for English-only jobs | 128 MiB plus 64 MiB for each engine the job may start (whether or not it starts them all), never under 320 MiB. Above that floor, the ceiling (the budget plus 64 MiB for other languages) stays within half of `MemAvailable`, and 1.5 times the ceiling within any inherited hard `RLIMIT_DATA`. Both are read before confinement. If `MemAvailable` can't be read, the 320/384 MiB defaults apply. `RLIMIT_DATA` is set and lowered as with the switch off |
| Second-read cap (Tesseract) | 25% of the first pass, at least 0.4 s and at most 1 s, ending 1 s before the job's own budget | The same share, floor and margin, with the 1 s cap multiplied by the larger of 1 and the engines the job may start ÷ 4. As with the switch off, the time left can shorten second reads or leave none. Second reads run only for Tesseract jobs that ask for candidates (the editor's text recognition, Quick redact and the check before uploading), so only those get the extra time |
| Live recording | `x264enc` threads two thirds of the CPUs within 2–8, `openh264enc`, `videoconvert` and (on GPU-converted PipeWire window streams) `videoscale` within 2–4 | Those elements use every logical CPU, at least two threads |

What stays, and why:
- `OMP_THREAD_LIMIT=1`. Every engine already runs on its own thread, so Tesseract's OpenMP inside each engine oversubscribes the CPUs. On a four-core i5 it more than doubled a dense 4K screen's time and cut every run short at the budget.
- Bands and strips are cut as for at most four engines, so with four or more engines the tasks are the same at any count.
- The emoji scan's 3 s and Quick redact's 2 s matcher bound. They decide how thorough the scan is and stop a runaway pattern; they don't limit CPUs.

The posters and thumbnails are in [History poster frames](recording/history-posters.md#history-poster-frames): posters decode on more threads without the extra nice +10, and History decodes stored thumbnails in parallel, up to one a logical CPU and as many as half of `MemAvailable` holds at 128 MiB each, but always at least one (one when it can't be read).

The parent passes the switch in the helper's cleared environment as `PUTGD_TEXT_UNHINGED=1`, because the engines, the memory budget and the limits are fixed before confinement. On aurora-amd (12 threads), a dense 4K screen took 1.69 s with the switch on against 1.98 s off, with peak resident memory of 371 MiB against 271. On a four-core i5 the times were the same. The copied text was identical on all 277 measured inputs ([#1948](https://github.com/putgd/put.gd-desktop/pull/1948)).

**Why 320 MiB (#1808).** The budget was 128 MiB until 2026-11-21. A whole screen's first task
already used that up, so a GNOME 4K screen ran all 43 of its tasks on one engine and a 1080p
screen on two of four. The #1805 research measured the corpus in the in-process benchmark with
the memory gate turned off and everything else as shipped. On k72 the screens of 4 megapixels
or more took 2.75 s on average instead of 5.18 s (four screens), and the 1080p screens 0.94 s
instead of 1.15 s (median of 22). In those runs the text was byte-identical to the gated
helper's on all 176 captures on aurora-amd and 50 on k72, and the largest peak, a dense
24-megapixel page with four engines, was 258 MiB. That page also ran normally with
`RLIMIT_DATA` at 320 MiB. Through the packaged helper of #1809, which first spends about a second
of a 4K job on one thread for the emoji scan and page analysis, the gain is smaller. On k72 the
CI DEB ran through its own resident and packaged helper. The baseline was today's helper built
from the #1805 research tree, linked to the same distro Tesseract and driven by `test_ocr_run`. The screens of 4 megapixels or more went from
4.07 s on average to 3.14 s and 3.06 s in two runs. The dense page read 66,138 to 70,602
characters before the time budget instead of 48,546, and the highest peak was 172 MiB. On
aurora-amd the candidate AppImage was compared with the nightly AppImage. Its bundled engine
peaked at about 90 MiB on the corpus, so the old budget never held it back there, and only the
dense page got faster: 15.35 s to 12.8 s. The text was
byte-identical on all 176 captures on both hosts
([evidence](https://github.com/putgd/put.gd-evidence/tree/0e6051e3c427dd671ea776b25aae7dde215b1805/records/2026-11-21-issue-1808-ocr-memory-budget)). Patrick allowed the larger figure
because the helper is short-lived: it holds the memory only while it recognizes and exits after
the job, never living in the resident, and `RLIMIT_DATA` still bounds a runaway.

**Language data is trimmed in memory.** Some distributions ship a larger model than English
needs. Arch's `tesseract-data-eng` is 23,466,654 bytes, because it also holds the legacy
engine's dictionaries and tables. The helper reads the file and hands Tesseract only the
entries that the LSTM engine reads (the configuration, the ambiguities and parameters, the LSTM
model with its three dictionaries, the unicharset, the recoder and the version), with the
offset table rewritten. The output is identical on all 178 captures, on Arch's model and on the
small LSTM-only English model. A model with no LSTM entry is refused as `language_unavailable`,
not run on the legacy engine at about five times the memory. The memory budget grows by the
trimmed size of an extra language, not the file's size. The receipts still record each data
file's own size and SHA-256.

### Time budget

Recognition has a time budget inside the deadline. It stops 16 seconds after the job starts
and returns what it has recognized so far, in reading order, with `truncated` true. The
notification and the editor then say the text was cut. If the time ran out before anything was
read, they say "Couldn't read any text in time. Try a smaller area." instead of "No text found" (#3116).
A job that has text to give never fails for time. This was decided because recognition time follows the number of characters,
not the number of pixels. It costs roughly a millisecond a character on each core. On m74 one
engine costs 0.77 ms a character and on k72 0.53 ms. A 24-megapixel page of dense text, with
100,000 characters or more, therefore cannot be read on one engine inside the deadline, and no
pixel limit changes that. Four engines still leave the densest test page cut.

The figure of a millisecond a character is for one engine. The helper can use up to eight, as
many as the memory budget lets it start, so how much of a dense page it reads before the time
budget depends on that budget too. Under the old 128 MiB budget a 4K screen ran on one engine
and took as long as `--threads 1`. In the #1805 benchmark on aurora-amd, the dense 24-megapixel
page gave 88,112 characters in 16 seconds with the 128 MiB gate and 180,776 with the gate
turned off (#1808).

- A task is not started when the slowest task so far says it cannot finish.
- Every pass gets Tesseract's own monitor deadline.
- Most of a dense page's time is in Tesseract's layout and line finding, which the monitor
  cannot interrupt.
- Quick redact's second reads have an allowance of their own inside this budget, ending at
  least a second before it, and wait at most 250 ms for a read ending on its monitor deadline
  (see "One budget for every second read").
- The budget is a guarantee. At the deadline, plus one second of first-pass grace for a pass that ends on
  its monitor deadline, the main thread closes the hand-over of results under a lock and waits
  only for band copies already in progress. A thread still in an engine's start or in a
  recognition that overran is detached. Everything a worker touches is one heap object that is
  not freed while such a thread lives, and the helper leaves with `_exit` once the result and
  the checkpoint are accepted. A job therefore never waits on a slow engine start past its
  budget. This was shown by injecting a 40 second sleep into an extra engine's start: a region
  finished in 1.02 seconds, a 4K screen in 6.08 seconds, and a dense 24-megapixel page in 15.25
  seconds, truncated, all with exit 0 and a result.

Patrick decided that a result cut at the time budget is returned and marked, rather than
failing (2026-11-13).

### Scale, panels, single pass and bands

This section describes the built-in Tesseract pipeline (for PaddleOCR's tiled DBNet and SVTR
pipeline, see [PaddleOCR engine](#paddleocr-engine-2364)). The method is Tesseract with page segmentation 6 (the region read as one block of lines),
Otsu thresholding, the dictionary on, no border, and put.gd's own polarity (a dark page, light
text on a dark background, is inverted by put.gd's estimate before Tesseract sees it). Page
segmentation 3, which was the first choice, takes monospaced, aligned lines for table columns.
On the corpus it lost whole terminal and plain-page regions.

Otsu's threshold is one for the whole region, so a line of faint ink (comment grey on a dark
editor) disappears whenever brighter text pulls the threshold above it (#1894). The page profile
also counts faint edge ink per row: pixels at least 12 levels from the background and 8 from the
pixel before them on the background's side of the threshold. A run of such rows with no ink at
the threshold, half to three line heights tall (at most eight runs), is read once more with its
band's contrast stretched, darkest pixel to black and paper to white. Only a job that asks for
candidates (Quick redact and the check before uploading) does this, as one of the second reads
described below, inside their budget; the words join the candidates after the copied text is made, so Copy text is
unchanged, and a word where one was already read is left out. When neither this test nor the
unread-rows test below finds a band, these tests add no extra read.

On a whole screen of 4 MP or more, read in panels, a panel is trimmed to its text, and a faint
line has no grey step of 32 levels, so it can sit outside its panel (#1912). For the faint lines,
each panel first grows outward one row or column at a time. A side moves out while at least a
quarter of the new row or column, across the current span, is within 6 grey levels of the panel's
background. On a span of 8 px or more, each quarter of it must also hold such pixels, at least
1/32 of the span. The new row or column must also meet no other panel and no area already grown.
A desktop clearly darker than a dark editor fails the test, so growth usually stops at the
window's edge, but it is judged from pixel values: it crosses a window boundary wherever the new
row or column passes the same checks, as a neighbouring area within 6 levels of the shade does.
A faint line below a window's last bright line, or running past its text, can then fall inside
the grown area and go through the faint-row test above. Over a whole window, Otsu's threshold can
fall below a long faint line beside short bright text, which then counts as ink, not as faint; so
in a grown area, rows outside the rows its panel was read in whose ink and faint-ink pixels
together number at least four (or one per 256 pixels of width, when that is more) form runs, and a
run half a line to three lines tall is read again the same way. Its band adds up to two rows on
each side, never into the rows the panel was read in, and is skipped only when one faint band
covers the whole padded band. Faint and unread runs together are at most eight an area; the rest
are not read, and the result is not marked truncated for them (#1929: on a grainy dark corpus image
that took 6.4 s of faint reads and then sent the check before uploading to "couldn't finish").
When the image is
split, a window that holds only faint text may have no panel of its own to grow from: panels come
from grey steps of 32 levels, which other content in the window can supply. A large image whose layout gives no split
is one panel, the whole image, as is anything under 4 MP.

One misread character breaks a key or token for Quick redact. A job that asks for candidates
also reads a second time the lines holding an **uncertain token** (#1911): a word that Tesseract
scored below 70, with letters and digits both, of at least 12 characters once quotes (including the
backtick), brackets and `, ; : .` are trimmed from both ends. Each such line is read from a
contrast copy built on 16 px tiles: each tile's background is the median grey level of all pixels
in the window of tiles around it (up to 5 by 5, fewer at an edge), every pixel is replaced by its
distance from that background, and the distances are stretched so the local 98th percentile (at
least 32 levels) is black, on white. One copy reads dark and light pages, low contrast and coloured backgrounds alike. Bands
are at most four times the height of their tallest uncertain word. A band is read only across its
words' run of text: their columns grown by four times the tallest word's height, then outward,
whole columns at a time, to the first gap of blank columns at least 0.6 times that height wide
(rounded down, at least two). A blank column has no pixel 12 or more grey levels from the
panel's background in the band's rows. With no such gap the band runs to the panel's edge. So a
full-width row of a 4K terminal is not read across the blank screen beside it. A main read cut
short skips it. Its words join the candidates after the copied text is made; Copy text is
unchanged, and a page with no uncertain token does no extra work.

**One budget for every second read (#1929).** The faint-line, unread-row and uncertain-token reads
go in one queue: the faint and unread bands first, then the token bands least confident first
across all panels.
- **Engines.** The first engine takes from it, and so does every extra engine that started and
  whose first-pass thread is done with it (one still starting or overrunning sits out), as many
  as there are bands queued. While time and the memory budget allow, more start, up to the job's
  threads or the bands queued, whichever is fewer. The memory check counts
  each first-pass engine still starting as one engine's cost, and reserves each new engine its
  cost and 20 bytes a scaled pixel of the largest second-read band. Each engine reads on a thread
  of its own, the first one too, so the job's wait bounds them all.
- **Time.** The allowance is a quarter of the first pass's time, at least 400 ms and at most
  1 s, less whatever would bring it within 1 s of the job's own budget (it can be removed). It is
  worked out once the second-read bands are queued, from the time since the first pass began
  (building the queue included), and its clock starts once each band's size has been counted. A read whose band would not finish at the slowest pace seen so far is not
  started, and one cut short adds nothing. After the allowance, the job waits at most 250 ms more
  for a read ending on its monitor deadline, then closes the handover. A reader still running is
  left as the first pass's late workers are.
- **Never truncated by them.** A second read that is skipped, cut short or left out never sets
  `truncated`. Their words follow the first read's candidates and are left out, not cut, where
  the result's bounds would cut them: a word over 256 bytes, the 20,000-word cap, or the 8 MiB
  output. They join only a result those bounds left whole.

`truncated` means that the first pass did not finish, that its own result was cut at a size bound, or
that the search for codes ran out of its time (#2876). Until #1929 the token read ran on one engine for as long as the first pass
took, which doubled a dense 4K check on a 4-core i5 (5.2 s to 10.3 s). On the 978-image corpus
test split the one budget covered 1,351 secrets against 1,347 and flagged 642 decoys against
652, with the copied text identical.

How this was chosen, on Patrick's 10k secret corpus (test split, 978 images):
- Recognition misses were not specific to dark themes (27% of secrets on dark themes, 28% on
  light). No preprocessing beat the first pass when it replaced it: local inversion, the local
  contrast copy above, colour-channel distance and 2x upscaling covered 62 to 64% of secrets,
  against 64% for the first pass, and Sauvola thresholds 50%.
- A second read **added** to the first is what helps: a second, different reading is a second
  chance at a long random string. Keeping only the more confident reading of a line gained
  nothing. Rereading only the token's own area, not its line, gave half the gain.
- With the matcher as merged, secrets fully covered went from 64.9% to 69.7% and decoys covered
  from 34.7% to 39.6%; on the x3 PDF, 285 to 293 of 359 items at 96 dpi and 297 to 299 at
  144 dpi, with decoys unchanged. A filter dropping second-read matches unlike the first read
  removed secrets and decoys at about the same rate, so there is none: a missed secret is the
  worse failure.
- Cost, one job at a time on aurora: none measurable on the 176 ordinary captures (the test held
  on 9); on a 98-image sample of the corpus, where it ran on 91, 7 ms at p50 and 303 ms at p95;
  on a 4K dark terminal whose every line held tokens, 2.06 s became 4.06 s, held by the cap.

- **Screen or region.** An input of at least 4,000,000 pixels is a screen. A screen is cut into
  panels, and its job has a cap of 16,000,000 scaled pixels. Anything smaller is one panel, the
  whole image, with a cap of 8,000,000. The caps were measured on m74: a larger one sent
  24-megapixel inputs into the CPU limit.
- **Panels.** A whole screen is read panel by panel, each at its own scale, in reading order.
  An XY cut over a 4 by 4 pixel grid of text-like activity (grey steps of at least 32 levels)
  separates windows, columns and bars. Long straight runs (window borders, rules, underlines) are
  ignored, so they do not hide a gutter. A cut down the page needs a gutter of at least three
  line heights with activity on both sides, and a gutter that a text line runs straight across is
  not a gutter. A cut across the page is kept only when one of its parts is then cut down. Each
  panel is trimmed to its content and gets its own profile, polarity and scale. Panels are joined
  top to bottom, then left to right, with a new block for each. A region under 4 megapixels is
  never cut into panels, because on a chat window cutting the message list read 2.0 to 2.2 percent
  against 0.4.
- **Preferred scale.** Each panel asks for 24 divided by its text height, rounded up, from 1 to 3
  times. The text height is the median height of its ink row runs, and 2 when unknown.
- **The cap.** When the panels' scaled pixels together (width times height times scale squared,
  summed) exceed the job's cap, every panel's scale is multiplied by the square root of the cap
  over that sum, never below 1. Scaling is done one band at a time from the unscaled input, so the
  whole scaled image never exists.
- **Single pass.** A panel is read in one pass up to 8,000,000 scaled pixels, and Tesseract's own
  layout gives the reading order. A single pass of at least 500,000 scaled pixels is cut into about
  two strips for each engine (at most four counted) when more than one engine may run. The cuts go
  between text lines, the strips can be read in parallel, and a panel with no usable cut stays
  whole.
  - A cut goes in the quietest rows of a blank run (a row counts as blank with up to a 256th of
    its width in ink pixels, so cutting through a descender would read "sample" as "samnle").
  - Where no row is blank, such as a border down a window or lines set without leading, the cut
    is the least-inked row within one line pitch of its share, taken only when that row holds at
    most a quarter of the ink around it. Otherwise that cut is skipped.
  - Strips are at least four line heights, and are joined in page order.
  - Strips are not quite the whole block, because Tesseract judges line statistics per strip. On
    editor code the median error was 1.270 percent for the whole block and 1.481 percent in two
    strips for each engine (m74, Tesseract 5.3.4). Dense terminals read exactly the same.
- **Bands.** A panel above 8,000,000 scaled pixels is cut into horizontal bands of the scaled
  image over twice the number of engines (at most four counted), between 1 and 2 megapixels and
  at least eight line heights, never more than 8 megapixels with overlap included.
  - Each cut goes at the last blank row gap in the final quarter of the band.
  - With no gap there, the cut is made at the limit and the next band starts earlier by
    twice the estimated line height, and by no more than a quarter of the band. Every band
    starts strictly below the one before. A word found in both bands is merged by box overlap and
    keeps the higher confidence, and the seam keeps the engine's logical order, so a right-to-left
    line joins correctly. A band boundary is not a paragraph break.
  - When a band would be shorter than four text lines, which happens for a very wide image, the
    scale drops to 1 times. If it still would be, the input is refused with `input_excessive`.
  - The result says `banded: true` when any band was cut.
- **Two columns.** A tall two-column page of 4 megapixels or more is two panels: the whole left
  column, then the whole right column, each banded within. Below 4 megapixels a two-column page is
  one panel, read as page segmentation 6 reads it. There is no global multi-column order across
  bands.
  PaddleOCR puts its copied text in the same order: see
  [Columns and windows](#columns-and-windows-2852).
- **Threads.** Recognition may run up to eight engines. Fewer start when the memory budget, the
  number of tasks or the time left allows fewer.
  - The ceiling is the CPUs the process may use: its affinity, or a container's cpuset, not the
    machine's online count. If the affinity can't be read, it is the online count. That is
    lowered to the tightest cgroup v2 `cpu.max` quota readable on the process's cgroup or a
    visible parent, rounded up.
  - The helper counts before confinement, because Landlock then hides `/sys/fs/cgroup`.
  - Bands and strips are cut as for at most four engines. So with four to eight engines a job's
    tasks are the same, and so is its text, unless the time budget cuts the job short. More
    engines share the same tasks. When strips followed the engine count, six engines read 47 of
    the 176 corpus captures differently.
  - A task's memory growth is not measured while an extra engine is starting. With eight engines
    on a GNOME 4K screen, a task measured beside seven engine starts showed 79 MiB, and every
    extra worker then found no room and quit.
  - On aurora-amd (Ryzen 5 PRO 8500GE, 6 cores and 12 threads), the AppImage's own resident and
    helper, with eight engines against the four of #1809's CI AppImage:

    | | 4 engines | 8 engines |
    | --- | --- | --- |
    | 176-capture corpus | 86.1 s | 78.5 s |
    | 4 MP+ screens, mean | 1.31 s | 1.16 s |
    | Dense 24 MP page | 12.8 s | 9.0 s |
    | Peak, dense page | 139 MiB | 204 MiB |

    The text was identical on all 176 captures. On k72's four cores nothing changed. The record
    is [put.gd-evidence `records/2026-11-22-issue-1812-ocr-engine-count`](https://github.com/putgd/put.gd-evidence/tree/03ec9a20f11f719e5ddac17014e32073bf79c6dd/records/2026-11-22-issue-1812-ocr-engine-count).
  - The bands and strips of every panel go into one pool. Results join in task order, never in
    the order the tasks finish. Extra engines start at once, and only while the time left covers
    twice an engine's start plus the slowest task. A banded page or a screen of panels reserves
    each one its cost and 20 bytes a scaled pixel of its largest task (a dense band grew by 15
    to 20; the second reads' new engines are reserved the same way for their largest band),
    and once its first task is done starts more as that task's cost allows. Until #1929 such a
    page read its first task alone first, which left three of four cores idle for 1.4 s of a
    dense 4K terminal's 4.6 s first pass on k72.
  - The first engine starts on a thread of its own while the codes are read and the page is
    analysed. Its cost is the rise of the process's private pages over its start, never under
    16 MiB: the code and emoji scans beside it fault in the input's mapping, and counting those
    took a dense 4K terminal on m74 from 5.1 s to 6.2 s.
  - **Faster cores.** On a machine of mixed cores the helper keeps its engines to the faster
    CPUs among those it may use. Their count becomes a further ceiling on the engines; the
    eight-engine cap, the cgroup quota and the job's other limits still apply. This happens only
    when those faster CPUs hold at least four physical cores (distinct package and core ids from
    sysfs topology) and slower CPUs are allowed too. Otherwise, including when topology is
    missing, the helper keeps the affinity it was given, as on a uniform machine. It reads sysfs
    before confinement:
    - Intel's `cpu_core` CPUs, when `cpu_atom` lists CPUs too.
    - Otherwise each CPU's `acpi_cppc/highest_perf`. Groups are cut at a step of a sixth or
      more, and every CPU above the slowest group counts as faster. A complete set of values
      with no such step means a uniform machine. AMD's ranking of alike cores differs by
      smaller steps.
    - `cpufreq/cpuinfo_max_freq`, the same way, only when `highest_perf` is missing or invalid
      for some CPU.

    aurora-amd's Ryzen 5 PRO 8500GE is a mixed machine whose faster kind is only two physical
    cores. By `highest_perf`, its two Zen 4 cores (four logical CPUs) read 196 and its four
    Zen 4c cores 144, all with the same maximum frequency. With two faster physical cores it keeps
    every CPU, as measured on a dense 4K terminal: 2.18 s on the four Zen 4 CPUs, 2.06 s on four Zen 4c cores,
    1.94 to 2.05 s on any four CPUs, and 1.88 s on eight.
- **Codes first.** ZXing-cpp reads the full grey image. From 2.5 megapixels it gets the image in
  tiles of 1280 pixels that overlap by 320, then the image at half the size in the same tiles, and
  so on until one tile holds it all, so that a code larger than the overlap is whole in some tile.
  Two reads of one format with the same bytes are one code when the boxes around them share at least
  half of the smaller box.
  ZXing works a code's corners out and can put one just outside the image. put.gd refuses a result
  with such a corner, text and all, so the helper moves it to the image's edge. ZXing compares every
  three finder-like marks of an image, and dense small print has thousands: until #2876 one 4K page
  took 5.5 seconds and a page of 24 megapixels over a minute, longer than the deadline. In tiles they
  take about half a second and 2 seconds on one core of aurora-amd. The search gets at most half of
  the [time budget](#time-budget). Tiles not begun by then are left out and the result is marked
  `truncated`. Then each decoded code's area is
  filled with the background in every band's copy, so a band never needs a code, and code
  modules never leak into the text. Formats read are QR Code, Micro QR Code, Data Matrix and
  Aztec. The helper uses only `ReadBarcodes(ImageView, ReaderOptions)`, which exists in ZXing-cpp
  2.2.1, 2.3.0 and 3.1.1, and maps the formats by name across versions. Its options are the most
  ZXing offers: try harder, try rotated, try inverted, try downscaled, and up to 255 symbols.

Two limits of the code reader were measured and stay. A rotated Micro QR code at 3 pixels a
module is not read, on ZXing-cpp 2.2.1 or 3.1.1. The same code unrotated at 3 pixels, or rotated
at 5 pixels, is read. A dark code with no quiet zone, such as one that a white page touches, is
not read either, and the same code with a 14 pixel dark frame is. Neither a larger scale, a
different binarizer, an inverted pass nor a pass with the found codes masked reads them.

### PaddleOCR engine (#2364)

When `preferences.textRecognitionEngine` is absent, put.gd prefers PaddleOCR and uses
Tesseract if PaddleOCR is unavailable. Explicit `"paddle"` and `"tesseract"` selections
never switch engines. The effective engine appears in `text.status.engine`, alongside
`preferredEngine`. Uncovered languages still trigger the incomplete-check protections.

- **Engine-agnostic seam (`RecognitionBackend`).** Both backends implement
  `putgd::ocr::RecognitionBackend` (`src/ocr/RecognitionBackend.h`) and return standard
  `Recognition` (`Word` + `Symbol` + `Line`) plus optional Quick-redact-only reread groups
  (`BackendRereadGroup`) and an optional copied-text confidence floor (`minCopyConfidence`).
  `recognizeImage()` owns input validation, CPU affinity, ZXing code reading, colour-plane
  emoji scanning and placement, URL and unspaced-script joining, `CopyFilter`,
  `copiedText()` and `toTextResult()`. QR decoding and emoji matching work identically
  under both engines.
- **Unified engine selection.** `preferences.textRecognitionEngine` governs all five
  recognition surfaces: Copy text from region, the editor's Copy text tool and Quick redact,
  the pre-upload sensitive-text check, History's Copy text, and agent `text.recognize`. The
  selected engine is pinned onto the operation's settings snapshot at acceptance so changing
  Settings during an interactive or delayed capture cannot swap engines mid-operation.
- **Lazy CPU-only ONNX Runtime loader (`OrtRuntime`).** `putgd-ocr` vendors the MIT ONNX
  Runtime v1.23.2 C API headers (`src/ocr/ort/`, whose header defines `ORT_API_VERSION` as 23)
  and explicitly requests ONNX Runtime C API v21 (`putgd::ocr::kOrtApiVersion = 21`)
  exclusively through `dlopen(..., RTLD_NOW | RTLD_LOCAL)` (`src/ocr/OrtLoader.*`). No
  binary in put.gd — including `putgd-ocr` — has a `DT_NEEDED` dependency on
  `libonnxruntime`, so Tesseract jobs never touch or map it. Execution is strictly CPU-only
  (no CUDA, ROCm, DirectML or other GPU execution providers; `/dev/dri` and `/dev/kfd` are
  denied by Landlock). Probe order:
  1. Bundled private and AppImage libraries under the helper's resolved installation prefix
     (checking the configured `PUTGD_INSTALL_LIBDIR` first, such as
     `lib/x86_64-linux-gnu/putgd/libonnxruntime.so.1`, then standard `lib`/`lib64`
     `putgd/` and top-level locations; symlinks escaping the prefix are rejected).
  2. Standard system SONAME `libonnxruntime.so.1` (Fedora, Arch, or explicit
     `LD_LIBRARY_PATH`).
  3. Versioned distro SONAMEs `libonnxruntime.so.1.<minor>` (`minor >= 21`, highest minor
     first) in `/usr/lib/x86_64-linux-gnu`, `/usr/lib64` and `/usr/lib` (Debian 13's `.1.21`,
     Ubuntu 26.04's `.1.23`).
  Once a compatible library loads, it stays mapped for the short helper process's lifetime so
  reloading never triggers duplicate protobuf descriptor registration.
- **Pure-C++ `PaddleEngine` inference (`src/ocr/PaddleEngine.*`, zero OpenCV).**
  - **Post-confinement cold-start overlap & single shared `OrtEnv`.** Before confinement,
    `src/ocr/main.cpp` computes the PaddleOCR thread count as the minimum of physical CPU
    cores (falling back to allowed logical CPUs when topology cannot be read, or hardware
    concurrency when CPU affinity cannot be obtained), the cgroup-quota-aware worker count,
    and any preferred hybrid-CPU count, capped at 6 (independently of Tesseract's normal
    8-engine ceiling and `jobOpts.threads`), and sets `RLIMIT_CPU` to 21 seconds multiplied
    by that count. Immediately **after** `confine()`
    succeeds (and after applying any preferred hybrid-CPU affinity mask), `putgd-ocr` starts
    `PaddleEngine::preWarm()` on a background thread — overlapping `dlopen(libonnxruntime)`,
    strict YAML dictionary parsing (`ppocrv6_rec.yml`, 6,904 entries), and `det` model
    verification / session creation with the parent's pixel transfer and ZXing QR decoding
    while keeping Landlock/seccomp boundaries unchanged. `Recognize.cpp` skips Tesseract's
    unused `measure()` pass when `RecognitionBackend::needsProfile()` returns `false`. When
    `preloadRec` is enabled, the budget has not expired, and `rec.onnx` fits within
    `sharedRecMaxModelBytes` (5 MiB, checked consistently for single-tile and multi-tile
    jobs), a background thread preloads `recSession` under the same shared `OrtEnv` during
    `det` inference (with synchronous fallback otherwise, and cooperative cancellation across
    stages on early return or timeout); `detSession` is destroyed once the last tiles have been
    through `det`, which is before any `rec` run on a picture below 10 megapixels, while
    the shared `OrtEnv` and its allocator stay alive for `recSession` (preventing ORT 1.21
    concurrent `CreateEnv` schema-registry stderr noise).
  - **DBNet detection at full size, in tiles (#2851).** Detection reads the picture at its own
    size. A picture with a side over 960 pixels is split into uniform overlapping tiles
    (`tileMaxSide = 960`, `tileOverlap = 128`), each rounded to multiples of 32, so every tile
    shares one input shape and the tile bounds detection's memory. There is one setting for every
    picture and for every use: Copy text, Quick redact and the check before an upload. Never shrink
    a large picture to fit instead. Until #2851 a screenshot was read from a copy 768 pixels wide,
    small text disappeared from it, and Quick redact and the check left private items readable
    without saying so. Pure-C++ 4-connected component labelling
    (`detThreshold = 0.3`, `detBoxThreshold = 0.5`, clamped perimeter
    `min(exposedEdges, 2 * (bw + bh))`, `detUnclipRatio = 1.5`, `detMinBoxSize = 3`, capped
    at `detMaxBoxes = 4096`) extracts boxes in source pixels, stitches seam-crossing
    fragments across tiles and sorts into visual reading order. Two pieces of a line join when a
    tile edge cut either of them and they overlap, or when it cut both and the gap is small. After
    sorting, boxes on the same row, of about the same height and no more than a space apart, are
    joined too: detection sometimes breaks a line at its spaces, and a short word read alone gives
    the wrong case ("RoW" for "Row", #3122). A box is
    dropped as a duplicate only when at least 65% of it lies inside a larger one, so the longer piece
    of a line always stays. Each box is then widened by two
    box heights on both sides (`detWiden = 2.0`, less where another box or the picture's edge is
    nearer), because a tight box cuts the first and last characters of small text. The wider box is
    only for reading: words are put together into lines and blocks from the boxes as detected.
    Decoded QR/code areas are masked with background colour during preprocessing.
  - **From the top (#3116).** The crops are read in reading order, and a result cut at the time
    budget ends at the first piece that wasn't read, so it is the text from the top of the page
    without holes. A picture of 10 megapixels or more (`byRowsPixels`) also goes through detection
    and recognition one row of tiles at a time, because finding all its lines first can take a slow
    computer the whole budget. A line that reaches into the next row of tiles waits for that row.
    The heap is trimmed between the two stages; without that, a page of 24 megapixels peaked 30 MiB
    higher than in one pass. A 4K screen is below the limit: in rows it needed about 18 MiB more.
  - **Concurrent `SHARED_SESSION` recognition and SIMD-friendly CTC decoding.** Each box
    is cropped and aspect-preserving resized to height 48 (`bs = 1`, `recMinWidth = 32`,
    `recMaxWidth = 2048`; ultra-wide lines are chunked with overlap and midpoint-stitched).
    For compact recognizers (`<= 5 MiB` weights, such as `PP-OCRv6 Tiny`'s 4,462,639-byte /
    ~4.26 MiB `rec.onnx`) on multi-core CPUs (`workerCount > 1`), `PaddleEngine` configures
    **one shared `OrtSession`** with `intra_op = 1`, `inter_op = 1`, `DisableMemPattern`,
    `EnableCpuMemArena`, and `session.use_env_allocators = 0`, and runs up to 6 worker threads
    pulling crops in reading order, each with its
    own `OrtValue` input/output tensors and `OrtRunOptions`, reassembling words in
    deterministic reading order (`1×N` single-session fallback when `workerCount <= 1` or for
    models `> 5 MiB`). A scoped RAII `DeadlineWatchdog` actively requests `RunOptionsSetTerminate`
    when the internal recognition budget expires across `det`, blank-image probe, single-worker
    `rec`, and multi-worker `rec` (while the parent still retains its hard deadline, and
    tensor/shape validation errors always fail closed with `engine_unavailable`). Greedy CTC
    decoding scans all 6,906 classes with a branchless SIMD-friendly max/min reduction, O(1)
    blank check, and exact IEEE-754 NaN/Inf scalar fallback, then slices CTC timestep spans
    into tight source-pixel `Word` and `Symbol` boxes with whitespace and inter-word gap
    splitting so Quick redact, `TextLayer` selection and emoji placement operate at word and
    character granularity. All recognized words stay in unfiltered Quick redact candidates;
    copied text applies a 15% mean CTC confidence floor (`recMinConfidence = 0.15`,
    `minCopyConfidence = 15.0`). A capital O and a zero have nearly the same shape. In a word with a
    digit whose other characters are digits and marks, an O that the model found at most twice as likely as a 0 is
    read as a 0 (#3098). An O it was sure of stays, as in `O365`. On a line with no East-Asian
    script characters (CJK, Kana, Hangul, Bopomofo or CJK punctuation), non-alphanumeric fullwidth
    ASCII punctuation and symbols (`U+FF01..U+FF5E`, such as `：`, `，`, `（`, `）` and `＄`) fold to
    plain ASCII unless paired directly beside their ASCII counterpart (as in `[:：]`), leaving
    fullwidth digits and letters, fullwidth signs outside that range (`￥`, `￡`) and East-Asian
    lines untouched (#3783).
  - **Fail-closed model checks and metadata.** Production `putgd-ocr` verifies every file's
    exact byte size and SHA-256 against `src/core/PaddleModelManifest.h`, validates tensor
    input/output shapes (probing the recognizer even when detection finds no boxes so corrupt
    models fail closed on blank images), and reports `engine.version` as
    `PaddleOCR/ORT <version>` (sanitized to printable ASCII, at most 64 characters).
- **Pinned model pack, storage and on-demand download (`paddleModel`, `OcrModelService`,
  `putgd-cli --download-ocr-model`).**
  - The hardcoded Apache-2.0 `ppocrv6-tiny` pack (`PP-OCRv6 Tiny`,
    6,310,176 bytes / 6.02 MB total) consists of four commit-immutable HTTPS files in
    `src/core/PaddleModelManifest.h`: `det.onnx` (1,780,590 bytes, `PaddlePaddle/PP-OCRv6_tiny_det_onnx`),
    `rec.onnx` (4,462,639 bytes, `PaddlePaddle/PP-OCRv6_tiny_rec_onnx`), `ppocrv6_rec.yml`
    (55,571 bytes, upstream `inference.yml` holding `PostProcess.character_dict` with 6,904
    characters) and `LICENSE` (11,376 bytes).
  - CMake checks the pinned sizes and hashes and embeds the four files from
    `src/ocr/ppocrv6-tiny` as read-only Qt resources in `putgd-ocr`. The helper verifies
    them during the runtime probe and before using them under confinement. It needs no
    model-directory grant for this path. Package audits verify the embedded bytes.
  - `paddle.bundled` identifies the included pack. It takes precedence over any separate
    user download under `$XDG_DATA_HOME/putgd/models/paddleocr`. Only the user copy is
    represented by `paddle.model` or affected by download and deletion. Settings offers
    **Delete downloaded copy** for a removable copy. With no included pack, a user can
    request **Download model**. Changing engines never downloads anything. Retired packs
    (such as `ppocrv5-mobile-en` with `ppocrv5_en_dict.txt`) are recognized as owned packs
    **only** when the directory carries a validated retired-pack `.putgd-pack-owner` sentinel:
    `paddleModel::inspect()` reports `state: "corrupt"` with `error: "outdated_pack"` rather
    than failing safety checks. For user downloads,
    **Download model** atomically replaces the old pack (via `renameat2` `RENAME_EXCHANGE`),
    and **Delete model** safely unlinks the validated pack files under the mutation and reader
    locks before removing the directory, while still refusing retired filenames in directories
    without a retired-pack sentinel or any arbitrary unrelated files.
  - Explicit download (`text.downloadModel`, Settings **Download model**, or MCP
    `download_text_model`) runs a short-lived `putgd-cli --download-ocr-model [--model-dir
    <path>]` child process so the resident never links QtNetwork, OpenSSL or ONNX Runtime.
    The child enforces HTTPS-only transfers (`NoLessSafeRedirectPolicy`, 60 s stall timeout,
    15 min total timeout), writes into a private `.putgd-stage-*` sibling directory with a
    `.putgd-pack-owner` marker, checks exact byte counts and SHA-256 digests, and publishes
    atomically (`rename` on first install; `renameat2` with `RENAME_EXCHANGE` on replacement,
    refusing non-atomic fallbacks) under an exclusive cross-process mutation lock
    (`<parent>/.putgd-mut-<leaf>.lock`) and exclusive reader fence
    (`<parent>/.putgd-rd-<leaf>.lock`). `OcrModelService` then runs an off-thread
    post-install SHA-256 verification pass. Cancellation (`text.cancelModelDownload`) stops an
    active downloader and removes temporary staging, but cannot undo an atomic installation
    that has already committed (including during post-install verification while
    `download.running` is still `true`); callers inspect the returned status (`model.installed`,
    `download.state`, `download.running`).
  - On startup `OcrModelService` cleans abandoned put.gd staging directories under the
    mutation lock and runs one async `putgd-ocr --ort-probe` in the same cleared environment
    `TextJob` uses. Calling `text.status` (or opening Settings → Text & redaction after a
    missing-ORT probe) triggers a bounded re-probe so installing `libonnxruntime` takes
    effect without restarting put.gd. `OcrModelService` caches per-file `(dev, ino, size,
    mtime, ctime)` stat stamps for verified and known-corrupt files so modifications clear
    stale `verified: true` flags and inconclusive busy inspections preserve known corruption
    evidence. Deletion (`text.deleteModel`) immediately refuses with `ocr_model_busy` while a
    download or post-install verification is running, `text_busy` while a text recognition job,
    editor, or sensitive-text check is active, or `ocr_model_unsafe` if the directory contains
    unexpected user files or unsafe ownership/symlinks.
- **Preliminary availability vs verified integrity, and honest failure behavior.**
  - For a separate user copy, normal capability inspection (`capabilities.text`, and `text.status` with `verify: false`)
    checks file type, `O_NOFOLLOW`, ownership, exact byte sizes and cached per-file corruption
    stamps without hashing files, so it reports preliminary availability rather than verified
    integrity. Same-size corruption may therefore only be detected when full SHA-256 hashing
    runs — either explicitly via `text.status {"verify":true}` (where callers must check
    `paddle.model.verified` and `paddle.model.state`, since lock contention or a concurrent
    generation change can return an unverified or inconclusive status without a session error,
    while resident shutdown returns `cancelled`) or inside confined `putgd-ocr` at recognition
    time.
  - When `preferences.textRecognitionEngine` is `"paddle"` and ONNX Runtime is missing or no
    usable pack is available, recognition never silently falls back to
    Tesseract and the pre-upload sensitive-text check never silently reports clean:
    `capabilities.text` reports `engine_unavailable` for `ort_missing`, `model_missing`,
    `model_unsafe`, `model_outdated` (an older put.gd pack, `model.error: "outdated_pack"`),
    and `model_corrupt` (incomplete packs, per-file validation failures, or
    corruption already recorded by verification), and recognition itself fails explicitly with `engine_unavailable`
    (`details.engine: "paddle"`, with optional `details.reason`: `ort_missing`,
    `model_missing`, `model_outdated`, `model_corrupt`, or `model_unsafe`; `TextJob` omits `details.reason`
    when model verification passes or is inconclusive yet engine/ORT initialization still fails).
    The pre-upload check maps the recognition error to its `reason`: an `engine_unavailable`
    error from PaddleOCR whose `details.reason` is `model_missing`, `model_outdated`,
    `model_corrupt` or `model_unsafe` prompts with that reason, so the panel says what to do,
    for example "The PaddleOCR model isn't downloaded yet. Download it in Settings → Text &
    redaction, or switch to Tesseract." Any other `engine_unavailable` (missing ONNX Runtime, a
    failed engine start, a model check that was inconclusive), `text_helper_missing` and
    `helper_sandbox_unavailable` prompt with `reason: "unavailable"` ("Text recognition is not
    available."). Messages about an unsafe folder name it without resolving it:
    `~/.local/share/putgd/models/paddleocr`, `$XDG_DATA_HOME/putgd/models/paddleocr` when an
    absolute `XDG_DATA_HOME` moves it, or "the PaddleOCR model folder" for any other folder.
  - Because `ppocrv6-tiny`'s 6,904-character dictionary covers English (`eng`), Simplified
    Chinese (`chi_sim`), and 32 additional Latin-script languages (34 identifiers listed in
    `paddleManifest::supportedLanguages`), automatic script detection (`detectScript`) is
    disabled for PaddleOCR, and scripts or orthographies absent or incompletely represented in
    the dictionary (Cyrillic, Arabic, Hebrew, Japanese kana, Korean Hangul, Greek prose with
    tonos, Indic/SE Asian, Traditional Chinese, Romanian comma-below, Azerbaijani, Uzbek,
    Vietnamese) are excluded. `textjob::systemLocaleName()` and `paddleAutomaticLanguages()`
    preserve ISO 15924 script subtags (such as `Hant`, `Hans`, `Cyrl`) and POSIX `@modifiers` (such as `@cyrillic`, `@arabic`)
    so script-bearing non-Latin or Traditional-Chinese locales are never misclassified as
    covered. An explicit uncovered `languages` parameter fails with `language_unavailable`
    (`details.engine: "paddle"`). A saved Settings language list with no covered language fails
    with `language_unavailable`; alongside a covered language, uncovered languages are reported
    in `languagesSkipped`. In Automatic mode on an uncovered desktop locale,
    `textjob::paddleAutomaticLanguages()` requests `{uncoveredId, "eng"}` so `PaddleEngine`
    reports the uncovered locale language in `languagesSkipped`, Settings displays a language
    coverage note, and the pre-upload sensitive-text check reports `complete: false` with
    `reason: "language_missing"` instead of a false-clean pass.
  - **Recorded Release `-O3` measurements before #2851 (2026-12-07, `aurora-amd`, Aurora Fedora 45,
    ORT 1.26.0, quiet lease):**
    On the 150-scene `redact_fuzz` corpus (`seed=paddle2026`, serial `--jobs 1`), confined
    `putgd-ocr --engine paddle` completed 150/150 scenes with end-to-end `totalMs` p50
    `156.0 ms` / p95 `361.0 ms` (`recognizeMs` p50 `92.0 ms` / p95 `293.0 ms`), Peak RSS
    `180.8 MiB`, and `97.31%` OCR full-cover recall (`1,374/1,412` non-gap secrets). On
    24 MP (`6000×4000`, banded) inputs, normal-density text (18 lines, 843 chars) ran in
    `740 ms` at `213.4 MiB` Peak RSS and high-density text (126 lines, 9,910 chars) ran in
    `1,335 ms` at `257.1 MiB` Peak RSS — both below the `320 MiB` OCR memory budget
    ([evidence `e8caefc`](https://github.com/putgd/put.gd-evidence/commit/e8caefc1f3fb05525301c69a6ef60993861d4762)).

  - **Full-size detection measured (#2851, 2026-12-22).** On an idle Core i5-6500T (2015, four
    cores), with PaddleOCR reading a 768-pixel copy before and full-size tiles after:

    | Page | Before | After | Tesseract | Peak memory before | Peak memory after |
    | --- | ---: | ---: | ---: | ---: | ---: |
    | 1366×768 | 0.9 s | 1.4 s | not measured | 127 MiB | 195 MiB |
    | 1920×1080 | 1.1 s | 2.0 s | 2.1 s | 131 MiB | 176 MiB |
    | 2560×1440 | 1.1 s | 3.9 s | not measured | 132 MiB | 245 MiB |
    | 3840×2160, 23,000 characters | 0.4 s | 6.7 s | 5.4 s | 126 MiB | 233 MiB |
    | 3840×2160, 14 px text wall to wall | 0.5 s | 13.8 s | 11.5 s | 114 MiB | 233 MiB |
    | 3840×2160, 10 px text wall to wall | 0.5 s | cut at 16.4 s | cut at 15.4 s | 121 MiB | 233 MiB |

    The old 4K times are short because it read 341 of the 23,000 characters, and none of the
    wall-to-wall text. Coverage on 2,663 private items in made-up screens went from 1,186 to 2,598
    (Tesseract 2,406). The check before an upload stopped letting pages with one private item go up
    without a question (9 of 40 before, none after). When reading is cut at its budget, the
    check asks with `reason: "truncated"`, and Quick redact keeps the marks it found
    ([evidence](https://github.com/putgd/put.gd-evidence/tree/df5cda7bb626451820529fb460f186e3edc9bc6b/records/2026-12-22-issue-2851-full-size-reading)).

    The wait in the whole app on the same computer, middle of three runs. "Held" is how much longer
    an upload takes with the check on; the check is off on a new install.

    | Capture | Upload held, before | Upload held, after | Quick redact, before | Quick redact, after |
    | --- | ---: | ---: | ---: | ---: |
    | 800×600, a web page | 0.7 s | 0.8 s | 0.6 s | 0.6 s |
    | 1920×1080, a web page | 1.0 s | 1.7 s | 0.8 s | 1.3 s |
    | 1920×1080, a page of links | 0.8 s | 1.6 s | 0.6 s | 1.3 s |
    | 2560×1440, a web page | 1.1 s | 2.2 s | 0.8 s | 1.7 s |
    | 2560×1440, full of 14 px text | 1.3 s | 3.5 s | 1.2 s | 3.1 s |

    On a Ryzen 5 PRO 8500GE the 1920×1080 web page holds an upload for 0.6 s and the 800×600 one for
    0.3 s
    ([evidence](https://github.com/putgd/put.gd-evidence/tree/923fb6058c758d441a582283981e3c36d89585f7/records/2026-12-22-issue-2851-ordinary-capture-waits)).

    The 2026-12-07 figures in the item above, for the 150 scenes and for the 24 MP pictures, were
    measured before #2851 and don't describe full-size reading.

#### Columns and windows (#2852)

`PaddleEngine` reads the whole picture as one panel and sorts its lines into rows from edge to edge.
On a tall page with two columns, or a screen of windows side by side, that order mixes them. So for a
picture of 4 megapixels or more, `inPanelOrder()` puts a copy of the words in panel order just before
the copied text is made:

- The panels come from the same `panels()` cut that Tesseract's pages use, with the median height of
  the recognized lines. With one panel nothing changes.
- A word goes to the panel that holds its centre, or to the nearest one, so none is lost. Inside a
  panel the engine's order stays. Each panel starts after a blank line, and a paragraph gap is
  measured between the lines of the same panel.
- A table with wide gaps looks like columns to that cut, but people read it across. Two panels stay
  together, row by row, when three in four lines of the shorter one share a row with the other and
  one of them typically holds one or two words a line, such as a size, a date or a name. They stay
  apart when a panel between them has rows of its own, as an article with a list on each side does.

The copied text, its line positions and its `words` follow this order. The editor's Copy text tool
selects from `words`, so a selection goes down one column at a time (#3025). `candidates` and codes
keep the engine's order, which is why the change is not made in `PaddleEngine`: Quick redact and the
check before uploading work from `candidates`, as before.

A table with wide gaps whose every column holds three or more words a line looks, by the positions of
its words, the same as text set in columns. The picture decides (#3020, #3715):

- **Ruled, grid and shaded-row tables.** Adjacent panels join when lines or sharp shade steps run
  across the gap between them on at least three row dividers and most bands hold compact cells on
  both sides. Stacked sub-panels inside one column of a grid table are absorbed back into that
  column. Words are then ordered band by band and column by column inside each band, keeping wrapped
  cells (including vertically centred cells and row-spanning merged cells whose own adjacent gap has
  no rule across their middle) whole instead of interleaving lines across columns. Inside a band of
  unruled rows under a section header or midrule, rows that pair one to one keep row-by-row order
  when a column holds one or two words per line or when the gaps between lines match the table's own
  cross-divider gaps.
- **Booktabs and shaded-header tables.** Aligned single-line panels with no rules inside the body
  still join when either a shaded header band or top, header and bottom rules run unbroken across the
  gap (zero outlier pixels, so a 1 px window border keeps touching windows apart) and stop before at
  least one outer image edge (so borderless tiled windows with matching tab bars stay apart too).
- **Plain unruled tables.** A table with no rules, row shading or framed header stays column by
  column on a picture of 4 megapixels or more: two terminals or newspaper columns side by side look
  the same, and those have to stay apart.

Known limits of this picture check:

- **Edge-cropped tables and screen-edge docks.** If a capture is cropped so tightly that a booktabs
  rule or shaded header runs all the way to both outer image edges, it falls back to column order.
  Conversely, a dock or panel at a screen edge can make the edge pixels differ and let borderless
  tiled windows beside it pass the edge guard (though window controls in the bars still block most
  real cases).
- **Mixed wrapped items inside an unruled section.** Inside a band of unruled rows under a section
  header or midrule, if one item wraps while its neighbour stays one line, the band no longer pairs
  one to one and falls back to cell-by-cell order for that band.
- **Heavily padded section headers.** On a wide grouped table (three or more words in every column)
  whose section headers carry much more vertical padding than the unruled item rows between them,
  the cross-divider gap can dwarf the gap between item rows and flip the band to cell-by-cell order.
  Lists with one or two words in a column stay row by row.

### What the copy keeps

One job can give two outputs:

- **Text for copying.** Line breaks are kept and a blank line separates layout blocks.
  Words are dropped when a person would not want them or could not read them:
  - a word of one or two characters needs a confidence of 40 or more
  - a lone symbol must be a code symbol (as in `&&`, `+=` or `{`), a Unicode currency sign (`€`, `£`, `¥`, `₹`, …), `§`, `°` or `‰`, with a confidence of 85 or more (#3778)
  - a word of symbols alone may hold only code symbols, or those currency and amount signs with code punctuation (`(€)`, `€.`, `€,`) at a confidence of 85 or more, never a dash, quote or sign that an icon produced
  - a line under 5 pixels tall is dropped, and so is one whose Latin letters or digits are (#2940). Their ink is measured
    in the picture, because PaddleOCR's box around letters 3 pixels high is 6 to 11 pixels high. Only boxes up to 15
    pixels high are measured, and when in doubt the line is kept
  - a word whose glyphs are within 32 grey levels of its own background is dropped, so near-white text on white is not copied while the dimmest real interface text stays

  Tesseract splits URLs after the scheme and at dots ("https: //example. test"). The filter
  joins them back into one, and does the same for an email address split at its domain dot.
  Tesseract's word confidence does not separate icons from text on put.gd's own captures: real
  words scored 13 to 35 and every URL near 0, while icon noise scored 0 to 38. So the rules use
  shape, with the confidence floor only for short words.
- **Candidates.** Every recognized word with its box and confidence, unfiltered. Only the
  editor asks for them, for Quick redact. The resident never holds them. The `words` an agent
  reads are the filtered words of the copied text, not these. Only a candidate from the
  uncertain tokens' second read carries `"second": true`; faint-line candidates and the copied
  `words` never do.

### Emoji

Tesseract's language models hold no emoji, so it reads one as a stray symbol, a letter
glued to the word beside it, or nothing: "🎉" became `&`, "I ❤️" became `IW` and "😂😂"
became `6S` ([#1748](https://github.com/putgd/put.gd-desktop/issues/1748)). The
helper finds emoji in the colour plane and names them itself, from templates built into it.

- **The templates.** The fully-qualified emoji of Unicode Emoji 16.0 that a font draws as one
  glyph: all 3,781 as Noto Color Emoji 2.051 draws them, and 3,417 as Twemoji Mozilla 0.7.0
  does. Noto Color Emoji is the
  emoji font of every supported distribution, so it is what GTK, Qt, Chromium, terminals and the
  distributions' Firefox packages draw. Mozilla's own Firefox builds draw emoji with Twemoji
  Mozilla, the same file in Firefox ESR 153 and Firefox 158 and 159, and Discord shows Twemoji
  pictures. Noto redraws some emoji in each release, so the emoji that Noto 2.047 (Ubuntu 24.04,
  Linux Mint 22) and 2.057 (Fedora 44 and 45, Aurora) draw differently from 2.051 are templates
  too (445 and 291; 2.057 drew a new 🚀). Each later Noto set keeps only drawings that differ by
  more than 0.03 from every drawing of the same emoji kept in the Noto sets before it. Qt draws a COLRv1 font such as 2.057 itself and leaves
  out some of its shading (flags and 🍳 come out flat), so the 261 emoji Qt 6.11 draws
  differently are templates as well: a Plasma desktop on Fedora or Aurora shows those. Each
  template is the glyph's ink box stretched to 20 by 20 and to 10 by 10 pixels, premultiplied
  RGBA, with its aspect and its share of colour pixels.
  [`tools/text/emoji_templates.py`](../../tools/text/emoji_templates.py) makes them with Pango
  and cairo, from Qt's drawings by [`tools/text/emoji_draw_qt`](../../tools/text/emoji_draw_qt)
  for the Qt ones, and the file, its inputs and their checksums are in
  [`src/ocr/emoji/SOURCE.md`](../../src/ocr/emoji/SOURCE.md). The 8,195 templates' 16,576,768
  bytes are part of the helper's read-only data. Nothing is generated at build time and no font
  ships.
- **Plain shapes are never named.** Emoji that are plain shapes (coloured circles and squares,
  keycaps, arithmetic signs, arrows, letters or signs in a square) are templates too, 315 of
  them, but a glyph they fit best is left as Tesseract read it. On a screen those shapes are status
  dots, record buttons, badges and coloured letters far more often than emoji, and matching
  them still keeps a red dot from passing for a stop sign.
- **Finding a glyph.** A pixel whose red, green and blue differ by 32 levels or more is colour.
  It belongs to a colour core only inside a 2 by 2 block of colour pixels, so the one-pixel
  colour fringes of subpixel-rendered text never do. Cores are joined row by row, and cores
  inside one glyph (a face and its tears, a cone and its confetti) become one: a smaller core
  joins a larger one whose box, grown by 15 percent of its side, holds it. A glyph's background
  is the commonest colour, to 4 bits a channel, within its own size around it. When that colour
  is under 35 percent of those pixels the glyph is not on a flat background (a photo, a
  gradient) and is skipped. A core larger than 160 pixels is a coloured region, not a glyph:
  when three quarters of it is one colour (a chat bubble, a coloured panel), it is read again
  with colour meaning colour that is not the region's own, so the emoji in a blue or green
  bubble are found. The box then grows to the ink touching it, on each edge by at most 30
  percent of the core's larger side (whole pixels) plus 2, so the parts with no colour
  (outlines, white eyes) join it. The grown box's larger side must be 10 to 160 pixels and its
  shorter side at least 4.
- **Naming it.** Templates whose share of colour pixels is within 0.35 of the glyph's are
  compared with the glyph stretched to 10 by 10, each laid on the glyph's background, by summed
  byte differences. A template's share is counted as it shows on that background, among the
  pixels that differ from it, so a white field on a white page does not count (England's flag
  is its red cross there, as the glyph is). Glyphs are matched grouped by background, so the
  templates are laid on each background once. The closest 64 are compared at 20 by 20, and the closest 24 are drawn at the
  glyph's own size and compared pixel by pixel: the mean colour difference over the pixels
  either of them inks; a glyph larger than the templates' 20 pixels is compared at their size
  instead, since drawing a 20-pixel template larger only blurs it. Each is tried in the box the
  glyph grew to, when that box has about the
  template's shape, and in the boxes the template's own shape gives from the box's height or
  width, anchored at either side or centred. A part of a glyph across a blank row or column
  (confetti, tears) widens the glyph's box when it joins it. That trims a letter glued to the glyph and restores
  a white part on a white page. The closest four are then tried one pixel wider and narrower on
  each edge. A box much wider than tall is also shortlisted as a square at each end, and what is
  left on either side of a named emoji is matched again when it could hold another, for emoji
  that touch, up to four in one glyph.
- **When it is named.** The best template's difference must be at most 0.09, and at most a
  quarter of that template's contrast with the background, its mean colour distance from the
  background over its opaque pixels. A dark template on a dark page, or a pale one on white,
  stands out too little to tell from a faint coloured letter: without this rule, on the corpus,
  every glyph that was named but was no emoji was such a fit, a new moon or a dark-skinned face matched to a dim
  coloured letter of code. A glyph whose closest template is more than 0.18 away even
  stretched is not drawn at its own size, which spares most coloured letters the costly step.
- **Where it goes.** After recognition, the characters the glyph covers (at least 40 percent of
  each, by Tesseract's character boxes) leave their words. A word left empty goes, and one cut
  in two becomes two, each as sure as its own characters were read. The emoji becomes a word of the nearest line that shares 40 percent of its
  height, within three glyph widths, in that line's own order (right to left when Tesseract read
  the paragraph that way), or of a line of its own after the last line above it. With a gap of
  under a quarter of its height to a neighbour it joins that neighbour with no space
  ("Hello👋"): a glued emoji's gap was a median 0.15 of its height, and one after a space 0.25 or
  more for 247 of 248. A join counts only while that neighbour is copied too. A line qualifies
  when its height and the glyph's overlap by 40 percent of the shorter of the two. Its height is
  the one recognition gave it (for a line of emoji alone, its first emoji's), so an emoji placed on a line does not stretch it towards
  the line below. Across, a line of text is first measured by its recognized box, and a line of
  emoji alone by its emoji, so a row of them stays one line; only when no line qualifies that
  way is a line of text measured with its emoji too. A colour glyph inside a decoded code (a logo in a
  QR code) is not named: the code is copied as its own line. An
  emoji is always copied, whatever the copy filter would make of its pixels. Agents get it as a
  word with its glyph's box, the editor shows and selects it as a word, and Quick redact sees
  it. The editor's Copy selection joins words with spaces, so a glued emoji gets one there;
  Copy all text keeps the join, unless it is [rebuilt from its words](#the-editor).
- **When it runs.** On its own thread, from just after the codes are read, alongside page
  analysis, the engines' start and recognition (#1815). The job joins it before the emoji are
  placed.
  - Before #1815 it ran first, on one core. Overlapping it made the 176-capture corpus 11% faster
    and 4 MP+ screens 15% faster on aurora-amd (6 cores), and the corpus 8% faster on k72 (4
    cores). The text was identical on all 176 captures and on the 26 #1748 emoji crops. The
    record is [put.gd-evidence `records/2026-11-22-issue-1815-emoji-scan-overlap`](https://github.com/putgd/put.gd-evidence/tree/1d1dc859d798c1a16789475e4fc1f7cec9a4e659/records/2026-11-22-issue-1815-emoji-scan-overlap).
  - The colour rows the scan has passed, and the rows read again around each glyph once it is
    done, are given back as it goes. The template pages it read are given back when the scan
    ends. Its large working buffers come
    straight from the kernel, so a freed one does not raise glibc's mmap threshold for
    Tesseract's buffers.
  - No growth sample is taken from a task that overlaps the scan, so the scan's pages never count
    as a task's growth. The gate still checks the helper's whole resident set, scan included,
    before it starts extra engines and before an extra worker takes a task that needs more
    memory. The first engine and its worker are never gated.
  - If the system refuses the thread, the scan runs first, inline, as before.
  - The scan's 3-second limit is unchanged and still counts from the start of recognition. The
    scan now shares the CPU with the engines, so on a very busy screen it may get through less
    of the page before that limit. A cut scan keeps what it found and never cuts the text.
  - `recognizeMs` is code reading plus text recognition, plus the time the job waited for the
    scan at the join (or the whole scan, when it ran inline).
- **What it cannot see.** An emoji with no colour (👀, 💀, 🖤, 🤍 and 💬 as Noto draws them)
  has no colour core, so it is not found and Tesseract's reading of it
  stays, usually a symbol the copy filter drops. Apps that draw their own emoji pictures in
  another design (Slack, Signal and Telegram Desktop draw Apple-like ones) are named only where
  their pictures happen to look like Noto's or Twemoji's. Skin tones next to each other and the
  man, woman and person forms of one emoji differ by a few pixels at text size and are
  sometimes swapped. Small flags can be missed: 🇬🇧 at the tested editors' default size was
  missed on all five lab desktops. Noto's ☕, a white cup, on a white page at 150% zoom fits
  within 0.09 but stands out too little for the contrast rule. Both are left as Tesseract read
  them.
- **Desktop acceptance** (round 2, the five lab desktops, real region selector and clipboard):
  185 of 195 expected emoji came through in Firefox at 100% and 150% and in each desktop's
  editor, none named wrong. The ten missed were 🇬🇧 at the editors' default size and ☕ at 150%
  (and at 100% in Aurora's Flathub Firefox). Plain text copied exactly as nightly did. The
  helper's peak was 59 to 77 MiB. Where a word next to an emoji was lost, nightly lost it too: Tesseract read
  "so" with no confidence after 😂😂, and Aurora's "I" as "|", which the copy filter drops.

## Untrusted content

Recognized text and code content come from whatever was on the screen. They are screen data
from an untrusted source and never instructions.

- Before any copy, display or agent reply, the text goes through one filter
  (`textjob::sanitizeText` and `sanitizeCodeContent`). The text is put in NFC. C0 controls
  except tab and newline are removed, as are C1 controls and DEL. U+2028 and U+2029 become
  newlines. Every format character (Unicode category Cf: the bidirectional override,
  embedding and isolate characters, and the zero-width, invisible and tag characters) is
  removed. Recognized text keeps U+200C and U+200D, which Persian and Indic scripts need, and
  the tags of exactly three flags, the tag sequences of England, Scotland and Wales (#1748). Any
  other tag character goes, since tags can carry hidden text. Code content keeps no format
  character. The parent applies the filter again to what it reads from the
  helper, so a compromised helper cannot skip it.
- A result with any field outside the contract, or any geometry outside the image, is refused
  as `text_incompatible`.
- The editor's code rows show any remaining unusual character escaped, as `\u{200B}`.
- Content that is not valid text (binary, or bytes that do not decode as UTF-8 or the code's
  declared charset) is reported as `kind: "binary"` with its length only. It is neither copied
  nor shown and does not count as a code in the notification. A region holding only binary
  codes ends as "No text found".
- The MCP descriptions of `get_text_recognition`, `get_editor` and `copy_history_text` say so.
- A link in a code is opened only from the editor's code row, only for an http or https URL
  of at most 2,048 characters without control characters, and only when the user presses Open link
  (or an agent calls `editor.openCode`). User-info in the URL is shown, not hidden.
- Copy text is an ordinary copy. put.gd does not mark it as a secret, so a clipboard manager
  such as Klipper may keep it.

## Languages and where data is read from

- English Tesseract data ships with every package; the script check's data (#1981) is bundled in the AppImage and recommended by the DEB and RPM. Other Tesseract languages come from the distribution's
  Tesseract language packages, or from `.traineddata` files in `~/.local/share/putgd/tessdata/`,
  which every package kind reads. put.gd does not download Tesseract language data. See [PaddleOCR engine](#paddleocr-engine-2364) for its bundled dictionary.
- The directories, in lookup order:

  | Directory | Holds |
  | --- | --- |
  | `~/.local/share/putgd/tessdata` | The user's files |
  | `<bin>/../share/putgd/tessdata` | The AppImage's own data: English, and `osd` with the nine script languages (#1981) |
  | `/usr/share/tesseract-ocr/5/tessdata` | Debian, Ubuntu and Mint |
  | `/usr/share/tesseract/tessdata` | Fedora |
  | `/usr/share/tessdata` | Arch |

- Each language resolves on its own, in that order. A user file that fails to load falls back
  to the system copy of that language when there is one.
- Identifiers are validated by the pattern `^[a-z]{3,4}(_[a-z0-9]+){0,2}$`, with `osd` and
  `equ` refused because they are not languages. No engine configuration, variable or path is
  accepted from a caller. A saved preference is validated for the pattern, the count (1 to 3)
  and uniqueness only. Whether the data is installed is checked when a job starts. A removed
  language package therefore never makes a saved configuration invalid.
- The list of installed languages comes from the resident reading the names and sizes of
  `*.traineddata` files in those directories. That loads no engine and starts no helper.
  The helper validates a file when a job loads it.
- The default, when a job names none and Settings has no preference, is the desktop locale's
  language when its data is installed (a fixed ISO 639-1 to Tesseract table), then English.
- A language named in a `languages` parameter that cannot load fails the job with
  `language_unavailable` naming it. A language from Settings that cannot load is skipped when
  another loads. The result lists `languagesUsed` and `languagesSkipped`, and the notification adds
  "(German data is missing)".
- The editor's helper reads the same saved preference. The resident hands it over in the
  editor's bootstrap, and without one the editor uses the locale's language and then English.
- Settings has the **Recognition engine** choice (**PaddleOCR (default)**, **PaddleOCR only** or **Tesseract**), the PaddleOCR **Model** status/download/delete row (shown when PaddleOCR is selected or a download is active), and three language choices — **Language**, **Second language** and **Third language** — under **Settings → Text & redaction → Text recognition**. For Tesseract, the dropdown lists installed Tesseract `.traineddata` languages, the first choice reads "Automatic" with the languages that resolves to, and a saved language whose data went away stays chosen and says "(not installed)". For PaddleOCR, the dropdown lists the languages covered by `paddle.pack.languages` independently of Tesseract data, "Automatic" lists the covered desktop locale language followed by English (`eng`) — or English alone when the desktop locale isn't covered — and a saved uncovered language stays chosen as "(not covered)" with a warning note (as does Automatic mode on an uncovered desktop locale).

### Pages in another script

When nobody chose the languages ([#1981](https://github.com/putgd/put.gd-desktop/issues/1981)),
a page in a script those languages can't read, such as Chinese or Russian on an English desktop,
comes out of the first pass as Latin garbage. The helper then may find the garbled lines, detect their
script, and read them again in that script's language. Any choice turns this off: a language saved
in Settings, a `languages` parameter, or the editor's saved preference. The parent then sends no
`detectScript`, and the helper refuses it beside `languagesRequired`. The check is also skipped when
the first pass was cut short or already uses three languages.

1. **Trigger.** The first pass's words are cut into segments: runs of words on one line, split where
   the gap to the next word is three times the taller of the two words or more. A segment is garbled
   when its words' mean confidence is under 50 and at least three of them hold an ASCII letter. A job
   triggers when its garbled segments hold at least 25% of its words and there are at least two. This
   costs a walk over the words and nothing else.
2. **Detect.** Tesseract's orientation and script detection (OSD, `osd.traineddata`, which runs on the
   legacy engine) reads a composite of up to 60 of the widest garbled segments, as many as fit in 4
   megapixels. Each is grown by a third of its height (at least 4 pixels) within its panel, dark panels are inverted, code areas are
   filled, and they are stacked on white at their own pixels. In the research, OSD on a whole screen
   was wrong (ynet's Hebrew came back as Thai) or found nothing (BBC Arabic). On the composite, the final
   sweep detected and kept Chinese, Japanese, Korean, Russian, Hebrew, Arabic and Hindi pages; Thai gave
   no script (see [known limits](#known-limits)).
3. **Map.** One language a script: Han to `chi_sim`; Japanese, Hiragana and Katakana to `jpn`;
   Hangul and Korean to `kor`; Cyrillic to `rus`; Arabic to `ara`; Hebrew to `heb`; Devanagari to
   `hin`; Thai to `tha`; Greek to `ell`. Latin, no script, or any other script ends the check.
4. **Reread.** Only when that language's data is installed (or bundled) and isn't already one of the
   job's languages. The garbled segments are read with `[language, eng]` from composites at their
   panels' scale, in groups of about 1.5 megapixels and 16 megapixels in all, on as many engines as
   the job's threads and the memory budget allow.
5. **Keep.** The mean confidence is compared over the garbled segments that gave words in both
   readings. The new reading replaces theirs only when it is at least 15 points higher. In the
   research, rereads in the right language rose 29 to 56 points and rereads in a wrong one at most 12.
6. **The rest of the page.** Once the language is kept, the page's other segments are read in it too,
   on the same engines and threads, as time and memory allow. A segment whose second reading is mostly
   Latin (at least half its letters are Latin script) takes it when its mean confidence is higher. Any
   other second reading, one with no letters too, takes over only when its mean confidence rises by 15
   points, as the garbled segments' did. A line the trigger passed over, such as a few characters of the
   script beside English, can be garbled as well.
7. **Quick redact.** A garbled segment's English reading is gone: that is what clears the false
   prompts. A replaced segment that didn't meet the garbled test keeps its first words as second-read
   candidates, matched apart from the rest, within the candidates' usual limits. The page's script can
   rewrite a Latin key, password or cookie on a mixed line into look-alikes with a large rise in
   confidence, and a secret the check misses costs more than a prompt (Sr Manager, 2026-11-24). The
   copied text never holds both.

Chinese, Japanese and Thai words that touch, or nearly (a gap under a character's height), are joined
without a space in the copied text, since Tesseract splits such text into words of a character or a few.
Fullwidth Latin letters and digits keep their spaces. The check is not counted as a second read: Quick
redact's second reads keep their own share of the first pass's time, and a token line read in the
detected language is not read again as an English token.

A completed operation that attempted the check carries `detection` `{script, language, outcome}`: in the
helper's result, in `text.inspect`'s record (also through `putgd-cli` and the MCP inspect tool) and in
`editor.inspect`'s `text` member. `script` and `language` are empty when the check stopped before it knew
them. `outcome` is one of these:

| Outcome | Meaning |
| --- | --- |
| `kept` | The garbled segments' second reading was kept. Some segments may still hold their first reading: those that gave no words, and others the rest-of-page pass didn't replace or had no time or memory for. The language is listed in `languagesUsed` |
| `discarded` | The language is already one of the job's, or its data didn't load, or the garbled segments were read again and the rise was under 15 points or there were no words to compare. When no garbled group finished it is `discarded` only if every reader had returned |
| `language_missing` | That language's data isn't installed. When Copy text copies the text, its notification names it |
| `detector_missing` | No `osd` data |
| `unknown_script` | OSD found no script, Latin, or one without a language here |
| `no_time` | Too little of the time budget was left to start, OSD's thread couldn't start or didn't finish, or no garbled group finished and a reader was still running at the deadline, after its quarter-second grace |
| `no_memory` | The memory budget had no room for OSD, the first reread engine or its composites, or an allocation failed while the readers ran |

For every outcome in the table the job goes on with the first reading wherever nothing was kept.

**Measured on the #1975 sweep** (`tools/lab/redact_sites`, 265 public pages, 1,701 captures, all on
aurora-amd with the same helper, the check off and then on). The check ran on 136 captures and kept a
reread on 79. The pages with a false prompt from the default kinds fell from 15 to 12: sina.com.cn,
kakaku.com and the Japanese Wikipedia cleared, and no page gained one. The prompts from non-Latin text
read in English fell from 16 to 7 (see [known limits](#known-limits)). With every kind on, the pages fell
from 54 to 53; one Hindi page gained a phone match on two years, which a default check doesn't ask about.
No capture failed. The 10,000-record matcher corpus and the x3 scan pages scored exactly as before. On
the 4,000 fuzz scenes the true-word matches were unchanged, and with recognition the check's missed keys
fell from 291 to 273 and from 234 to 225, and its false keys from 1,423 to 1,399 and from 1,553 to
1,544. Those scenes include passwords in Chinese, Japanese, Russian, Hebrew, Arabic and Greek.

**Memory and time.** The OSD composite is at most 4 megapixels and the rereads' composites at most
16 in all, in groups of about 1.5. OSD is counted at 48 MiB before it starts. Each new reread engine is
counted at its cost and 20 bytes a pixel of its largest group, and the first batch's composites are
counted too. An engine that reads the rest of the page counts only 12 bytes a pixel beyond the largest
group it has read itself, as first-pass workers do, since it keeps its own thread across both batches;
one that read none counts 20. When the budget has room for fewer engines, fewer read; when it has none
for the rest of the page, that pass is skipped and `kept` stands. The check starts only with 1.5 s of
the job's time budget left. It waits for OSD and the rereads until 1 s before the budget (the rereads
get a quarter of a second's grace for a read ending on its deadline) and then uses what is done: groups
read in time count, and a reader still running publishes nothing more. A thread still running is left,
as the first pass leaves its engines, and the helper exits after the job.

OSD and the languages are read like any language: from the same directories, through the same
resolver and Landlock rules, counted against the 64 MiB data limit, with two more files allowed than
the job's own three. A script file that would cross the limit doesn't load, and the check ends there
without failing the job. The memory budget grows by their size as for any language beyond English.
Measured costs are under [performance and memory](#performance-and-memory).

## Operations, journal and clipboard

- **A route-free action.** `text` is in `Settings::invocableActionNames()` and in
  `shortcutOrder()`. It has a hotkey and nothing else: no destination, archive or naming, no
  place under Different output for some actions, and it is exempt from `output_required`. The config schema
  accepts `actions.text` with only a `shortcut`. Schema 1 normalization adds it with an empty
  hotkey. As with every action added before it, a configuration written by this build is not
  accepted by an older build.
- **States.** `accepted`, `acquiring`, `recognizing`, then `completed`, `cancelled` or
  `failed`. Acceptance is journaled as for a capture on that adapter: operation ID, action,
  configuration revision and the two durable checkpoints. Recognition never starts before both
  are written, and `recognizing` is written before the helper starts. The journal holds states
  and the terminal outcome (character and code counts, or an error code) and nothing recognized.
  A text operation shows as current work like any accepted operation.
- **Recovery.** `HistoryStore::recover` marks an operation found in `recognizing` as
  `interrupted` with `text_interrupted` ("Text recognition was interrupted; nothing was
  copied"). One found in `accepted` or `acquiring` gets `source_interrupted`, as any capture
  does. Neither is rerun.
- **No upload path.** A text operation has no items. It does not go through the upload
  completion path (`performCopy`, posters, upload copies). It has its own completion.
- **Journal size.** A completed or cancelled text operation's row is deleted when it reaches
  that state, and only a row whose action is `text` and that has no items. A failed or
  interrupted one stays.
- **History.** A completed or cancelled text operation is not listed. A failed or interrupted
  one is listed as "Text recognition failed" with its reason and no retry, like Capture failed.
- **Never recorded.** Recognized text, code content and source pixels are never written to the
  journal, the History database, logs, UI checkpoints, notifications or diagnostics. The logs say
  only that an operation began, its state, its copy outcome and its error. Diagnostics carry a
  `text` block with `active` and `resultCacheBytes`, and nothing recognized.
- **The clipboard.** The write goes through `deliverCopy` as an explicit copy, the way Copy
  link does. At acceptance it takes the explicit-copy ticket and the expected clipboard
  revision, and advances the upload-copy epoch, which also moves past any pending link copy. It
  is suppressed if the user changed the clipboard after acceptance, or a later explicit copy took
  the ticket. The outcome is `copied`, `suppressed` or `failed`, in the reply and the
  notification. `copy: false` takes no ticket, skips the write and the notification, and leaves the
  clipboard and every pending copy alone. The editor's text and code copies, History's Copy text
  and the QR image copy follow the same rule. PRIMARY is never touched.
- **Result retention for an agent.** The interactive action and History's own Copy text ask
  the helper for text and codes only, and keep nothing but counts. An operation started by
  `text.recognize`, or by `history.copyText` with `keepResult` true, keeps its result in the
  resident's memory, at most 4 MiB in all: the text first, then codes, then as many words as
  fit, with `truncated` true when anything was cut. It is one compact byte array, never a
  parsed tree, so freeing it returns the memory, and the resident asks for heap reclamation when
  it goes. It is kept until the next recognition is accepted, 120 seconds pass or the resident
  exits. It is never persisted. After that, `text.inspect` answers with `resultExpired: true`.
- **Terminal record.** The resident keeps an in-memory record of the last 32 text operations
  (state, source, counts, `copyStatus`, timings, error code). `text.inspect` answers from it once
  an operation ends. An older or unknown ID is `operation_not_found`. It holds nothing
  recognized.

## The editor

The Copy text tool (G) is the last tool of the toolbar, after Blur, behind its own separator.
Choosing it starts recognition for the current revision. Nothing is recognized before that. While
it is the active tool, a new recognition revision starts recognition again by itself. With any
other tool active it does not. The user's side is in the
[user guide](../user/user-guide.md#copy-text-in-the-editor). The rest of the editor is in
[image editor](image-editor.md).

- **Where it runs.** `putgd-ui --edit-image` starts `putgd-ocr` as its own child through the
  same `TextJob` class the resident uses, on a worker thread that outlives it. The class lives in
  `src/ui`, because `src/editor` may not include `core`. The pure parts, `TextLayer` and
  `QuickRedact`, stay in `src/editor`. A restart waits for the cancelled child to be reaped.
  Copies go to the resident as a `copyText` frame and through `deliverCopy`, so they survive the
  editor closing.
- **What recognition reads.** The source pixels inside the current crop, with every Redact
  mark painted opaque black. Other marks (arrows, text, blur, highlight) are not part of the
  input, and Blur does not hide text from it.
- **The recognition revision** changes only when a Redact mark changes (add, move, resize,
  remove) or the crop does, by any route including undo and redo. Arrows, text and other marks
  do not change it. A new revision cancels a running job and discards its result, clears any text
  selection and the code list, and rejects a result that arrives late.
- **Redacted text can never be copied.** Besides blacking the pixels, any word box or code
  quadrilateral that touches a Redact mark (sharing an edge counts) is dropped from the result
  before anything is shown, selected, copied or returned. A code that still decodes through its
  error correction is therefore not reported. **Copy all text** gives the result's own text, as
  Copy text from region does. When a word was dropped, or the word list was cut at a limit before
  the text, it is rebuilt from the words that are left. They keep the lines they had in the text,
  so two columns never share a line, but every two words of a line get a space between them and the
  blank lines between blocks are gone.
- **Selection.** Like text in a document. A press on a word and a drag to another selects
  every word between them in reading order. Shift+click extends, double-click takes the line,
  Ctrl+A takes everything, Ctrl+C copies while the canvas has focus (a text field keeps its own
  Ctrl+C). Escape clears the selection, and a second Escape returns to Select.
- **Panel.** The state ("Recognizing…", "214 words", "No text found",
  "Couldn't read any text in time. Try a smaller area.", or a failure's message), Copy selection, Copy all text (codes included, as in the action), the note "Reads the
  original image. Marks you added are not included, and Blur does not hide text from it.", and
  "The text was cut at a size or time limit." for a truncated result that holds something.
- **Codes.** One row each, with its kind (QR code, Micro QR code, Data Matrix or Aztec code),
  its content on one elided line with unusual characters escaped, and Copy. A valid http or https
  URL's row shows the whole URL wrapped, with the host in its ASCII form, so it is in view before
  Open link is pressed. Open link then opens it at once through the desktop portal, with no
  dialog. A binary code's row shows its kind and length only, with Copy and Open link disabled.
- **Quick redact** is a menu in the Redact tool's panel (Email addresses, Phone numbers, IP
  addresses, Card numbers, Keys and tokens, My username and name, My redaction list, All of
  these, and Remove suggestions) with "Check the image before uploading. Detection can miss text." always
  beside it.
  - The second read of uncertain tokens is matched apart from the first. Quick redact matches
    the first read, then a page where each second-read word replaces the first-read words whose
    columns it overlaps and whose vertical centre lies within its height. Only matches holding a
    second-read word are added, and one already covered by a same-kind first-read match, each of
    its words inside one of that match's words within 2 px, counts once. Side by side on one row,
    the two readings of a line would be read as one; read alone, a PEM public key's line loses its
    header and was taken for a key. A mark's margins look only at the words its match was found
    among.
  - Matching runs over the unfiltered candidates, on lines as they appear (words grouped by
    height and ordered left to right), after whitespace and Unicode digits are normalized. Emails,
    phone numbers, card numbers and addresses match across adjacent words and wrapped lines. A
    line fragment joins the line before it only with evidence for that category: a boundary
    character (`@ . - _ +` for an email, `. :` for an address, the numeric separators for a phone or
    card number, a token alphabet run on both sides for a key), or, geometrically, a wrapped column
    whose lines end within 1.5 average character widths of its widest right edge. A preceding word,
    such as "Please email", is not taken in. In a multi-column layout where another column stands
    between the two halves of a wrapped cell, emails, card numbers and phone numbers also join
    non-adjacent aligned chunks in the same column when the split shows wrap evidence, skipping
    stacked complete entries (#3830). Recognition can split an address in its local part
    (`jane.` or `jane`, then `doe@example.com`; also `jane+`, or more than two pieces). Words of
    address characters join the next word on their visual line when their boxes overlap
    horizontally, as a run that goes on to the "@", or to a word whose "@" was cut off into the next word on
    the line (`jane.ro` `e29` `@mail.example.net`, #3240), and whose first word starts with a letter or
    digit (a middle piece may be punctuation alone, such as `+`), so the whole address is one
    match. Boxes that only touch, or have any gap between them, are not joined, so "us." after
    a sentence stays out, and so does a split the recognizer left a gap in, except at an underscore
    (#2988, below) or at the "@" itself. A word that a key, card,
    IP or phone match also wants stays with that match. Names and list entries are matched after
    addresses and don't take a word the address has joined (#1840).
  - Recognition returns a long token as several words on one line, with gaps no wider than a word
    space and misread characters, so keys and tokens are matched per line on the words of the
    token alphabet joined without spaces (one misread character allowed in eight, and one in any shorter word; quotes around a
    word don't count when they enclose 8 characters or more with a digit or a capital, #1820). A segment is
    marked when it holds a known prefix at the start of a word, or right after one of `=`, `:`, `/`,
    `@`, a quote (straight or curly), a guillemet, `(`, `[` or a backtick inside one when its body
    has both a digit and a capital (`KEY_ID=AKIA…`, `"AKIA…"`, `https://ghp_…@host`; an ordinary
    lowercase URL slug has no capital, but a slug that does have both can still match, #1820), tolerant of the usual confusions (for the prefix patterns other than a JSON web token's, a `/` between two letters or digits counts as a letter, as recognition reads a `J` at small sizes, while the separator check reads the text as recognized, #1839) and of a lost or doubled separator, a JSON web token, a hex run (with `l`, `i`, `O`, `S` and `t`
    confusions) or a base64 run with the shape of random data. A PEM block is everything from a
    BEGIN line to an END line, with dashes read as `~` or a long dash; with its END line found within
    100 lines, every line between is taken whatever recognition made of it (#1894). A segment ends
    at a gap of more than three characters between two words, so a table's label cell is not part
    of its value (#1895). A line that starts a new assignment (`NAME=` or `name:`, after an
    editor's line number or not) is no token's wrapped remainder (#1894). Shape guards keep ordinary
    interface text from looking like base64: at least 20 percent capitals, at most 40 percent
    digits, under 30 percent of the letters in lowercase runs of five or more, and at most one dot,
    colon or comma in 80 characters, without the ones that end the run (#2877). A prefix never fires inside a word otherwise ("ghosts", "they"). A JSON web token is
    also found when a text caret garbles its start (#1875). A caret just left of it reads as `l`, `I`, `|`,
    `1`, `!`, `j`, `J`, `[` or `{` joined before a whole `eyJ` (`leyJ…` in xed), or merges with the `e`
    into `kyJ` (a Firefox text field) or `byJ` (Kate); such a reading counts only when the word holding it
    has at least two more characters of the token and the body has a digit and a capital. When the header
    itself is misread, the payload finds the token: an `eyJ` (with its `J` misread as usual) right after a
    dot, or a comma read for one: inside a word, again with a digit and a capital in its body, or starting
    the word after one that ends in that dot or comma. Both readings, like any JWT, need a body of at least 24
    characters with a dot or comma in it, and their part up to the next dot or comma must look like base64
    of JSON: 12 characters or more, at least a fifth capitals, and at most 30 percent in lowercase runs of
    five or more. That rejects a dotted file name such as `archive.eyJanuary2026.pdf` or prose such as
    `leyJanuary 2026.`. When the first mark in a run of token words is a token found by its payload and the first word
    kept does not itself start with a head, up to three short words just before it are kept when they join
    (at most nine characters) into a head as read: `ley` `Jhb`, `ky`, `Jew`, `ley)`. A JWT wrapped over
    lines follows the usual wrap checks; besides a next line that starts right after one of its dots or
    commas while it has read at most two, a next line whose own match is a token found by its payload continues a JWT that has read fewer
    than two dots or commas on its first line, counted from its prefix and including the header's dot of a
    token found by its payload (a wrap inside the header), or a token-shaped run above. A token
    collapsed into repeated letters is a token shape too: a segment of 24 or more letters or digits whose
    three commonest characters, ignoring case, are at least 85 percent of them and the commonest alone four
    in five. A segment that otherwise qualifies (24 or more letters or digits, nine in ten of its
    characters, past the noise and mask checks below) and holds 16 `A` in a row needs no share at all:
    a Twitter bearer token's start, even cut short beside a button (`AAAAAAAAAAAAAAAAA… Regenerate`).
    Prose never repeats one letter for so long. Until #1975 the commonest had to be only half,
    which took a status page's uptime bars (read as `TEREEERERE…` or `PULUUUUURU CURR`) and drawn
    charts for tokens. A run whose commonest character is `x` or `0`
    is a placeholder, not a token (#1895).
  - Developer secrets with no prefix of their own (#1894), matched on the line's words joined as
    above but allowing one misread character in four, since passwords use symbols freely:
    - a URL of a known scheme (database, cache, queue, mail, file transfer, LDAP, HTTP and others)
      whose user is followed by a password rather than a port, `postgres://user:password@…`, also
      with the `@` lost; from its scheme to the end of the segment;
    - the value of a secret-named setting: a name whose parts (split at anything but a letter or
      digit and at a lowercase-to-capital change) include TOKEN, SECRET, PASSWORD, PASSWD, PWD,
      PASS, PASSPHRASE, CREDENTIAL(S), DSN or APIKEY, or API, ACCESS, SECRET, PRIVATE, SIGNING,
      ENCRYPTION, MASTER, ACCOUNT or APP before KEY, CLIENT or APP before SECRET, or AUTH before
      TOKEN, or AUTHORIZATION, unless its last part names a setting about the secret (TTL, LENGTH,
      MIN, MAX, TIMEOUT, FILE, PATH, URL and the like) or a part is PUBLIC or PUBLISHABLE. Small type
      can read a letter of the name as a capital (`wifi_pasSword`, #2957), so parts that spell token,
      secret, password, passwd, passphrase or credential together are that word, and so are the parts
      between two separators that spell a short one (`api_kEy`). In those long words `0`, `1` and `5`
      stand for `o`, `l` and `s` (`API_T0KEN`), and `i`, `l` and `1` for each other. The same goes for the
      short ones, for the words before KEY (`AP1_KEY`, `APl_KEY`, `PR1VATE_KEY`, #2991), for PUBLIC and
      PUBLISHABLE, whose keys are no secret (`PUBL1C_KEY`), and for the settings above
      (`AP1_KEY_EXP1RY`), only when a whole part between separators is one of them; `1D`
      does not become ID. A name read in two at its underscore (`api_ key=`) is one name when the two
      stand on one row, at most 0.2 of the line's height apart, and no quote or diff sign starts the
      second half. In one
      word (`DB_PASSWORD=…`, JSON, CSV or a query string) the word is covered; with the value in
      the next word (`password:` `…`, or a lone `=`) only the value, and only when it ends the
      segment. Authorization's scheme word (Bearer, Basic) stays visible. A value is no secret when
      it is shorter than four characters, digits alone, a reference (`${…}`, `$(…)`, `{{…}}`,
      `<…>`, `%…%`, `$NAME`, `process.env.`, `os.environ`, `ENV[`, `getenv(`, `op://`, `vault:`,
      `arn:aws:`), a plain URL, a placeholder word (`your`, `here`, `example`, `changeme`, `dummy`,
      `fake`, `redacted` and the like), masked (four of one of `X`, `x`, `*`, `•` in a row), a
      publishable key, or a known prefix with a body under 24 characters;
    - a webhook URL its holder can post with (Slack, Discord, Microsoft Teams, Zapier, Google Chat,
      Azure Logic Apps) and a Telegram bot token. A webhook URL that wraps across several aligned
      lines in the same column (up to nine lines and 320 characters) is joined and covered whole,
      while masked or incomplete URLs stay visible (#3805).
  - Secrets in other forms (#1941), read on each visual row's words with their boxes:
    - **Flags.** A flag that names a secret on any command (`--password=…`, `--token …`, `-D…password=…`),
      but not one about it (`--password-stdin`, `--token-ttl`), and short flags only after the program that
      reads them: `-p…` after the MySQL and MariaDB clients, `-p` after `sshpass` and a registry `login`
      (docker, podman and the like), `-a` after `redis-cli`, `-P` after `sqlcmd`, `-w` after the LDAP tools,
      `-U user%password` after `smbclient`, `-u user:password` after `curl` and `wget`. A password flag
      says what its argument is, so its value needs no secret's shape (`--password 7654`,
      `--password OrchardLantern`); a very short value, a placeholder, a reference, one public by its
      shape (below) and masks stay visible. A value whose argument opens with a quote runs to its closing
      quote, up to eight words on, and so does one right after the user's `:` or `%` after `curl -u`
      and `smbclient -U` (`alice:'orchard lantern'`, #1964). A token or secret flag's value
      in the next word also has the shape of a secret: it reads as a password (below), is quoted, or has a
      digit and eight characters or more.
    - **Names glued to their program:** one part ending in a secret word (`PGPASSWORD`, `SSHPASS`,
      `VAULTTOKEN`), not a word that only ends in `pass` (`BYPASS`, `COMPASS`). Also `psk`, `sessionid`,
      `csrftoken`, `PHPSESSID`, `JSESSIONID`, and WPA, PRE-SHARED, NETWORK, WIRELESS, SECURITY, SETUP,
      RECOVERY, SDK, LICENSE, LICENCE, PRODUCT and ACTIVATION before KEY (#3780).
    - **Labels.** One to four words that name a secret (by the setting-name rule, `Secret Key`,
      `Client secret`, `Wi-Fi Password`, `Product License Key`), a 2FA code (`Recovery code`, `Setup key`) or a password in one
      of about 30 languages (`Passwort`, `Mot de passe`, `Пароль`, `密码`, `パスワード`, `Hasło`, `كلمة المرور`,
      `סיסמה`…), including compound Wi-Fi or WLAN password and network-key labels, hyphenated or with
      a colon joined to the value (#3824), their words a word space apart. Then:
      - `Label: value` (or ` :`, ` =`): the value ends the row, or the row's part before a gap of six
        characters, or reads as a password, or is quoted. After `is` or `was` (`The password is …`) the
        value must read as a password. A quoted value runs to its closing quote, up to
        eight words on; a quote after an odd run of backslashes (`\"`) closes nothing. Straight, curly,
        German (`„…“`) and French (`«…»`) quotes count: a straight double quote may close curly (`"…”`),
        and a straight single quote closes only itself; an apostrophe between letters in one recognized word
        doesn't end it (`'it’s Red7 fox'`), one ending a word does (`'rockin' blue jay'`; #1964). So
        "Password: must be at least 8 characters" stays visible and "Temporary password: Wel2024! (please
        change it)" does not. A value up to 16 characters away belongs to the label; one up to 80 away only
        in a form's row, which the label starts and the value ends. A hyphen-wrapped value continues
        onto aligned lines below in the same column (up to three wrapped lines), leaving wrapped prose,
        next labels, dates, IP addresses, URLs, masked placeholders and trailing notes out (#3830).
      - `Label     value` with no colon, the label starting its row and the value three to 80 characters
        away ending it (a router or settings page): the value has a digit or reads as a password, or
        under a Wi-Fi passphrase label is eight characters or more; a password or Wi-Fi passphrase
        runs on over the words after it to the row's or window's end, 80 characters in all.
      - A password word straight before a quoted value or one that reads as a password (`.netrc`'s
        `password …`, nmcli's `password …`, SQL's `PASSWORD '…'`).
      - A label alone on its row, made of words (not a sentence naming a setting), or an assignment with
        nothing after its `=`, and the value alone on the row below, starting under it (a password
        manager's field): it reads as a password, or has a digit and eight characters or more, or is a
        long token-shaped word, or under a Wi-Fi passphrase label is eight characters or more. A prompt or
        a command below is no value.
      - Right-to-left labels read their value on their left.
      - Authorization's scheme word stays visible; its credential is covered when it is 16 characters or
        more with a digit, or reads as a password.
      - A Wi-Fi passphrase assigned in one word runs on through the words after it to the row's end
        (`wpa_passphrase=correct horse battery staple`).
      A row of windows side by side is read whole and also window by window (parts six characters or
      more apart), each part with the part of the row below that starts under it.
    - A value **reads as a password** with six characters or more, a letter, a digit, and a capital or a
      symbol, or ten or more mixing cases irregularly with a symbol and no digit; never a URL, a path, an
      address, a version, a time or a call (`varchar(255)`).
    - A value **shows no secret by its shape**, each matcher checking its own: under a label of this
      section and after a password flag, an SSH, age or PEM public key, a publishable key, a `data:` URI,
      a password hash (`$2b$…`, `$argon2id$…`), a digest (`sha256:…`), a version (`19.1.4+build.107`),
      `TODO`, and the shapes `publicRun` names. After a token or secret flag with its value in the next
      word, a Bearer scheme of a label or in a cookie, also an analytics ID (`G-…`, `UA-…`), a cloud
      region, a colour and a code identifier of three words or more run together; under a label they
      are covered (`Mot de passe : us-east-1`). A `--token=…` value and the older setting rules above
      (which can also cover a Bearer credential at the end of its segment) use the setting rules' own
      value checks.
      Code that reads a secret from elsewhere (`std::env::var("DB_PASSWORD")`) is none either, but a
      reference followed by a quoted literal of four characters or more as its fallback
      (`os.Getenv("DB_PASSWORD")+"…"`, `process.env.KEY||"…"`) shows that literal and is covered.
    - **Cookies:** each value of a `Cookie:` or `Set-Cookie:` header of 16 characters or more, nine in ten
      of them letters and digits, with a letter, and with a digit or with both capitals and small
      letters.
    - **Diff signs:** a key or a setting behind `+`, `-`, `{+` or `[-` at a word's start
      (`-AKIA…`, `+DB_PASSWORD=…`, `{+AKIA…+}`). A wrapped token's next line ends at a diff's setting
      line (`+PORT=3000`) and at a line starting with a shell or SQL prompt.
    - **Token shapes:** a Discord bot token (the bot's id as base64 of 17 to 20 digits, then 6 and 27 to
      40 characters after dots), an age secret key (`AGE-SECRET-KEY-1` and upper-case bech32), a Tailscale
      key (`tskey-auth-`, `tskey-client-`…), and a kubeadm bootstrap token (six and sixteen lowercase
      letters and digits) on a line that names kubeadm or a token.
    - **2FA and wallets:**
      - a TOTP setup key: base32 of 16 characters or more with eight letters or more, as one word or
        groups, after a key, secret, setup, authenticator, 2FA, OTP or scan word on its row or the two rows
        above. It has two digits, or one in six groups or more, or, in capitals as one word or groups of
        one length, none beside words that name a setup key ("Setup key", "Enter this key"). Lowercase
        words fit the alphabet too, so a lowercase run needs two digits, and only digits inside a group
        that also holds letters count, unless every group shares one width of three to eight
        characters, `=` padding left out, the last allowed to be shorter (`jbsw 2345 hpkp xpab`), #1975: a number of its own between lowercase words ("A blank key, or
        one longer than 255 characters") makes no key. Its rest on the row just below is
        covered when that row holds only base32 groups of the same case, four characters or more in all,
        and so are two such rows of groups that make a key only together;
      - recovery and backup codes under a heading that says so (recovery, backup, emergency, one-time or
        single-use codes or keys, on one row or wrapped across two consecutive rows in the same column,
        #3836), on the heading's own row after it up to the first other word, and on
        the rows below in the heading's column, at most 24 rows, until a row there holds no codes or more
        other words than codes, or more than three rows in a row have nothing there. A
        grouped code with one character misread as `/`, `|` or `!` is still a code. The column starts at
        the words right before the heading, up to three ("Your backup codes"), but not at a path's
        ("Settings / Recovery codes"). On the rows below the heading, a long recovery key counts as a
        code: five to ten groups of four to eight letters or digits, with a digit in it or all in capitals. Up to
        six rows of sentences may stand between the heading and the codes ("Each code works once. Keep
        them in a safe place."), #2987. A sentence's row has two words or more and ends in a mark, has
        three or more of which two or more go on in lowercase or with a number, or goes on from the row
        above, in lowercase or to its full stop; an unpunctuated sentence on the heading's own row
        continues the same way so a one-word trailing line still counts, and list or border markers are
        skipped (#3836); a button, a heading or a table's head ends the search.
        The codes then start within twelve heights of the heading and have to look like a list by
        themselves: four rows or more that hold only pairs of four-digit groups, or three codes or more,
        of which more than half have groups of the same lengths and three in four mix letters and digits,
        are in capitals or have six digits or more. A list whose rows all start with a year is none. One
        or two codes are enough when each has a dash and a group that mixes letters and digits
        (`e2qz-swey`), or is a long key;
      - a seed phrase written as numbered words, 1 to 12 (or up to 24), each a lowercase word of three
        to eight letters as BIP39's are, with list numbers ("1.") or several to a row, at least eight of
        the numbers there, in the label's column (from its words' left edge to where its row goes on in
        another window), one word a number (the one nearest the label's column), never a `0.` or a
        number past 24, and only under a label within six rows above: a recovery, seed, secret, backup or
        wallet phrase or words, a mnemonic, "write down", or a 12- to 24-word phrase. A two-digit entry
        within two characters left of the next window's edge (`10.` starts left of `9.`) is that window's
        when a one-digit entry starts at or right of that edge, within two characters of the two-digit one.
        A shopping, ingredient or spelling list of short words looks the same, and with no such label this
        rule leaves it alone. The BIP39 word list itself is not used.
    - **QR codes.** Quick redact classifies each decoded code in the matcher against all chosen
      categories in specificity order (`key`, `email`, `card`, `ip`, `phone`, `name`, `list`, #3833).
      Under `key`, a code starting with `otpauth://` or `otpauth-migration://`, a `WIFI:` code with a
      nonempty password (`P:`, whatever its `T:` says), or content the key rules match gets kind
      `otp`, `wifi` or `key`. Under `card`, a SEPA payment QR code (EPC / GiroCode) gets kind
      `payment`. Contact QR codes (vCard, MECARD, `mailto:` and `tel:`) match under `email` or `phone`
      (and `name` or `list` when chosen), and any other decoded code whose text matches a chosen
      category is covered under that category. Ordinary codes stay uncovered when nothing in them
      matches: numeric IDs in a web link's path or query are never read as phone or card numbers,
      and open Wi-Fi codes are checked only by their network name. Each matched code gets one solid
      suggested Redact mark over the whole symbol, finder patterns and all, and a fifth of its side
      around it (at least 4 px): a code decodes through damage to part of it. Recognition reads the
      image with every Redact mark applied, so a code a mark already touches is found, and covered,
      only if it still decodes. A code that decodes but holds no matching shape (an unlabelled
      password, say) is an ordinary code: it is not covered and its content is not withheld. Like
      any suggestion, a covered code's mark can be dismissed, remembered per category. The editor
      keeps code content in memory with the rest of the recognition result for its panel and Copy
      text, and put.gd saves it nowhere on disk: Quick redact's answer gives the created marks and
      the code counts per kind (`codes`: `otp`, `wifi`, `key`, `payment`, `card`, `email`, `phone`,
      `ip`, `name`, `list`); the sensitive text prompt names 2FA, Wi-Fi, key and payment codes ("a
      2FA QR code", "a Wi-Fi QR code", "a QR code with a key", "a payment QR code"); the resident
      and the post-upload notification (`coveredSentence`) count `otp`, `wifi` and `key` codes under
      `key` and `payment` codes under `card` ("1 card number", matching how key codes are counted).
      Only `otp`, `wifi` and `key` codes are withheld from agents (`codeSecret()`). `editor.inspect`
      and `text.inspect` list such a code as `kind: "withheld"` with `withheld` naming its kind, and
      no `text`. A copy an agent asks for (`text.recognize` with `copy`, `editor.copyText`,
      `history.copyText`, `action.invoke` with `text`) puts a placeholder such as `[2FA QR code
      withheld]` in its place, and `editor.copyCode` refuses it (`code_withheld`). The codes the
      person sees in the editor's panel, the person's own Copy text (the editor's, History's and the
      dashboard's) and History's Show QR code are unchanged. History's and the dashboard's Copy text
      are the person's when the request carries the token the resident gave its own putgd-ui on the
      private bootstrap pipe (#1962). Any other request is an agent's, and the token is in no reply or
      log. It needs no kernel feature.
    - **Threat model.** put.gd's agent-facing interfaces (putgd-cli, the MCP helper, session replies and
      the copies they ask for) never hand an agent the content of a code put.gd recognises as holding a
      secret (the shapes above); a code whose secret it doesn't recognise is ordinary content. A malicious
      same-user process with access to the socket or to `/proc` is out of scope: it can capture the screen and
      decode the code itself.
    Key matches that share a word are one match.
  - Limits (#1941): short-lived sign-in codes from an authenticator app or a text message (any six
    digits look alike; a list under a one-time or single-use codes heading is read as recovery codes),
    unlabelled licence keys (labelled license, product and activation keys are covered under **Labels** above, #3780),
    a card's CVC and share-link paths are not looked for. Three plain numbers or more of one
    length, six to ten digits, right after a sentence under a recovery codes heading are read as codes.
    A value with no digit far from its
    label, a password whose label recognition reads too far from it, and a seed phrase with no label above
    it can stay visible. A secret shaped like a public key, a password hash, a digest or a version can
    stay visible under a label of this section; after a token or secret flag with its value in the next
    word, a Bearer scheme or in a cookie, so can one shaped like a cloud region, a colour or a code
    identifier of three words run together. The older setting rules check values their own way and may
    still cover such a value. Under `key`, a QR code is covered only when it decodes and its content
    has one of the shapes above (other categories cover codes as described under QR codes). With nothing beside a seed
    phrase's label, a numbered entry 13 to 24 of a list in the window beside it can be covered with the
    phrase: telling it from the phrase's own second column would uncover that column. A command
    separator glued to a word (`host&&`) doesn't end a quoted flag value's command, and a flag's password
    opened straight and closed curly past an operator inside it (`"red & lantern”`) can stay visible
    whole (#1964). A connection string's password that holds an `@` and after it a `/`, `?` or `#` (read as
    the URL's path, query or fragment) can stay visible (`:@jEC?…@cache`), and so can one that starts with
    up to five digits and a `?` (`:1234?lantern@db`), the digits read as a port (#1965).
  - Limits: a secret with no shape of its own (Twilio auth tokens, Datadog, Algolia, Postmark, Snyk,
    Heroku, Mistral, Vercel and Segment keys: hex, UUID or plain alphanumeric strings) is found only
    through the secret-named setting it belongs to; alone it looks like a hash or an ID. AWS's
    documentation example keys are matched like real keys.
  - Recognition confusions inside IP addresses (#1913): `@` reads as `0` between digits or dots, and
    in IPv6 groups `@` and `i` read as `0` and `1`, only where every group stays four characters or
    fewer. A wrapped token's next line ends at a bare `#` or `//` word (#1914), and a quoted value runs
    across words to its closing quote (#1915). A hash whose label recognition reads too far from it can
    still be covered.
  - Not secrets (#1894, #1895): a prefixed token whose body is mask characters; a hex run with a
    hash word beside it (`sha`, `sha1` to `sha512`, `md5`, `commit`, `digest`, `checksum`, `hash`,
    `etag`, `integrity`, `blake2b`, `blake3`, the checksum tools' names such as `sha256sum` and
    `MD5sum`, a label cell or `sha256:` included; where it may sit is below) and no secret word on
    its row (`secret`, `key`, `token`, `password`, `signing`, `private`, `hmac`, `auth`,
    `credential`, `api` and the like): that secret word vetoes this hash-word rule only, not the
    public-data rules below; publishable keys (`pk_live_`, `pk_test_`, `pk.ey…`, `sb_publishable_`;
    Stripe's `pk_` is not a key prefix); the base64 of an SSH public key line; certificate and
    public-key blocks; data URIs; JSON web tokens signed with `alg: none`; subresource integrity
    digests (`sha512-…`); Ethereum addresses (`0x` and 40 hex); and Twilio account
    SIDs.
  - Public data by what is around it (#1940, from the #1931 fuzz report's groups 3, 6, 9, 17, 19 and
    21). These words are skipped by the hex, base64 and repeated-run rules; a word holding a known
    prefix's token or a JSON web token is never skipped, and secret-named settings, password URLs and
    PEM blocks are matched over every word as before:
    - a hex dump's row: an offset (four to ten hex characters, one of them may be misread) and six
      byte or word groups or more, or twelve byte groups or more without one; the groups (and the
      offset) are skipped, while the text column after them is only evidence for the fallback below
      and is still matched. A fingerprint of exactly ten groups of four hex is skipped;
    - a digest: up to six words joined, 130 characters at most, whose length is within two of 32,
      40, 56, 64, 96 or 128 and that hold a digit once the confusions are mapped. Each word is hex
      as read: at most one character in eight outside hex once the confusions are mapped (the same
      test for the glued label's value below). Each word joins
      within one and a half characters of the furthest right edge so far, and, once the words so far
      already make a digest, within 0.95 of a character or less (under a space: two digests or a
      digest and a hex secret printed side by side stay apart); the longest join that reaches a
      digest's length counts (#2084: a SHA-256
      split after 42 characters is not a SHA-1 and a remainder). It is skipped when it starts its row
      (after a line number) before a ref (`refs/…`, `HEAD`) or a file name in its own column (within
      four characters of it, not in a pane beside it, #1958), the rest of that column at most a word in
      brackets. #2084: the file name may also be read as recognition reads one, filling the rest of
      the column, up to five words once its split pieces are joined back (below):
      - after sha256sum's binary-mode `*` read as one or two of `*`, `=`, `|`, `~`, `+` and `§`, as a
        word of its own or stuck to the name's start;
      - with pieces less than three quarters of a character apart joined back, and an extension
        split off after the dot in one or two pieces within one and a half characters
        (`IMG_20261117_082356.` `jpg`, `.` `j` `pg`; a letter, then up to eleven letters or digits);
      - with spaces (`Screenshot From 2026-11-10 01-21-08.png`) only after a gap of one and a half
        characters or more from the digest, or after the binary mark as a word of its own (on the
        rows after any of the commands below, whatever the gap): a digit somewhere in the name, no
        word naming a secret, and no word of eight letters and digits or more with both before its
        extension. The last word is the file name.
      Here and in the rules below, a word names a secret when a part of it, split at anything but an
      ASCII letter, at a lowercase-to-capital change and before the last capital of a run of
      capitals when a lowercase letter follows it (`apiKey`, `APISecret`, `my-secret`, `TOKEN2`), is,
      ignoring case, a secret word:
      `secret`, `key`, `token`, `password`, `passwd`, `pwd`, `signing`, `private`, `hmac`, `auth`,
      `credential`, `credentials`, `apikey` or `api`.
    - a checksum listing whose command scrolled away (#2084): a row with a digest at its start and
      more words in its column, right below or above a row skipped by the rule before for its own file
      name or ref (its digest starting within four characters of that one's, within two and a half
      heights), when its name's words run together have a digit and after it end in `.`, `-`, `«` or
      `,` (a space may follow) and a common file extension, in any case: `png`, `jpg`, `jpeg`, `gif`,
      `webp`, `heic`, `svg`, `pdf`, `txt`, `csv`, `md`, `log`, `json`, `xml`, `yml`, `yaml`, `gz`, `xz`,
      `bz`, `bz2`, `zst`, `zip`, `tar`, `tgz`, `7z`, `iso`, `img`, `deb`, `rpm`, `AppImage`, `mp4`,
      `webm`, `mkv`, `mov`, `mp3`, `wav`, `sql`, `sh`, `py`, `exe`, `bin` or `dmg`
      (`Sc` `reen-Capture-2026-10-26-00-49-08` `-png`). One of its words is shaped like a file's stem:
      after at most two marks, it starts with two letters or more, and after letters and digits
      alone comes a `-` or `_`, followed by a digit, with only letters, digits, `-` or `_` allowed in
      between
      (so `rotated 2026-01-01 - log` and `2026-01-01-utc` are no name), its words
      hold no `=` but the binary mark, and they name no secret. A row found this way vouches for no other.
    - git log's abbreviated hash before its full one (`--format='%h %H …'`, #2084): the row's first
      word (after a line number or a lone mark) of 6 to 12 characters with a digit, hex after the confusions but for one character, then within
      four characters a digest of 40 or 64 characters (within two). Compared without case, after the
      confusions and with `¢` read as `c`, the abbreviation is at most two edits (one for six
      characters) from the start of the full hash, and no word on the row names a secret. Such a row
      is skipped only when the row right above or below is one too, its abbreviation within four
      characters of this one's and within two and a half heights.
    - a lockfile's `sha256:` stuck to its value as read (#2084): a word that starts, after an
      optional `"`, `'`, `(` or `[`, with `sha` and `1`, `224`, `256`, `384`, `512`, or a misreading of
      `256` (`25` or `2S` then `6` or `e`) or of `512` (`5` or `S`, then `1`, `l` or `I`, then `2`),
      then up to three of `:`, `;`, `l`, `I`, `i`, `J`, `j`, `f`, `t`, `|`, `!`, `[`, `]` and `(`, then
      six characters of hex or `o`, `O`, `l`, `I`. Its value is the rest of the word, hex as read, and
      the hex words after it, six words at most with the label's, each within one and a half
      characters of the word before (0.95 or less once the value is a digest's length), to 32, 40,
      64, 96 or 128 characters within two; the word and
      those words are skipped, nothing else on the row. A label read right (`sha256:`, `sha512-`)
      takes the hash-word rule instead, and a misread one is not skipped on a row with a secret word
      or right after an authorization scheme (`Bearer`, `Basic`, `token`, `bot`, `digest`,
      `negotiate`).
    - a digest on the rows after a checksum tool (`md5sum`, `sha*sum`, `b2sum`,
      `b3sum`, `cksum`, as read too: `mdSsum`), a git plumbing command (`rev-parse`, `show-ref`,
      `ls-remote`, `rev-list`, `cat-file`, `submodule` and the like) or `podman`/`docker` with
      `--no-trunc`, `inspect` or `--digests`. The row is cut into columns at gaps of more than four
      characters; the first column whose words (after a line number) hold the whole command anchors
      the rows. Each later row needs a column starting within four characters of the anchor (after a
      line number only when the command's row has one), right below the row before (within two and a
      half heights), a digest there followed by nothing, one more word, or a file name as recognition
      reads one (above, #2084), the first row's form, and no `=` anywhere on the row but the binary
      mark at the name's start; anything else, or 200 rows, ends them;
    - the value of a label that names an identifier, a public key or a signature, from these
      families: request, trace and event identifiers in hex and dashes (`ID`, `Event ID`, `trace_id`,
      `span_id`, `request_id`, `req`, `correlation_id`, `Boot ID`, `Machine ID`,
      `x-amz-request-id`, `traceparent`, `Change-Id` and their spellings); git's `tree`, `parent` and
      `object` at a row's start; and in base64 `x-amz-id-2`, `X-Amz-Cf-Id`, `PublicKey` and
      `public key`, go.sum's `h1:`, `Message-ID`, `X-Google-Smtp-Source`, and a DKIM signature's `b=`
      and `bh=` when `DKIM-Signature`, `ARC-` or `bh=` appears on its row or the six above. No
      certificate field is one. The value is the label's alphabet up to its usual length, at most 15
      percent and two characters more. A word counts as in the alphabet after quotes and a trailing
      comma or semicolon are trimmed, with at most one character in eight outside it and no colon; the
      hex alphabet takes dashes and needs a digit after recognition's confusions are mapped, and the
      base64 one takes `+`, `/`, `_`, `-` and `=` padding at the end. A
      label of no fixed length (`b=`, `X-Google-Smtp-Source`) runs on over the rows below whose every
      word is in its alphabet that way, each right below the one before, starting
      within four characters of the label's row or the value's start, while each row it leaves
      reaches the block's right edge. `ID` and `Key` take the word before them as part of the label
      when it is letters alone, 16 or fewer, within one and a half characters; a qualifier not in the
      families (`Secret ID:`, `Access Key:`) makes no label. Recognition's usual misreads of the label
      count: a doubled `x` (`xX-amz-id-2`), and `i` read as `t`, `1` or `l` before the final `d`
      (`x-amz-td-2`, `tracelId`, `traceld`, `requestiId`);
    - a W3C `traceparent` value as a word of its own; and a word starting with a subresource
      integrity prefix (`sha256-`, `sha384-`, `sha512-`, the number as read too: `shaS12-`,
      `sha51i2-`) with the base64 words joined after it while their total stays within the digest's
      length plus four (the first word itself has no cap). Separately, a run that holds an exact
      `sha256-`, `sha384-` or `sha512-` and one base64 character after it, at the run's start or after
      any character that is not an ASCII letter or digit, is public as a whole, as before #1940: the
      rest of the run is not checked, so it may hold more than the digest; so is one that does after up to two short label words (`4` `integrity`).
    Fallback, failing closed: a segment of the line as it would be without skipping, holding a
    skipped word, is matched as if nothing in it were skipped when it also holds a word that is not
    skipped, not a label or evidence for one, and looks like a secret of its own (eight letters and
    digits or more with both, after any label in the word; a timestamp, a date, a `0x` address of up
    to 16 hex and a word containing an algorithm's name, `sha2`, `md5`, `rsa`, `ed25519`, `x86_64` or
    `aarch64`, are not such words), or when the segment joined holds a known prefix's token or a JSON
    web token. The same holds for a segment that ends its row when the next row's first segment
    starts at that row's first word and holds such a word, unless the row is a digest's row (before a
    file name or ref, or after a checksum command) whose last word alone passes the file-name test
    (no space, `=` or `:` in it, and either a name ending in a letter, digit, `_`, `)` or `-`, a
    dot and an extension of a letter and up to eleven letters or digits, or a path with a slash and
    something after it, `refs/…` included; #2084): a token's head would end its row, so the next row is matched
    as its own. This restores the ordinary matching of
    those words; it doesn't by itself guarantee a mark.
  - Not keys either (#1940):
    - the repeated-run rule (above) skips a run whose commonest letters as read (up to four, making
      85 percent of its letters, when letters are four in five of its letters and digits) are all
      from a meter's bars (`I l L i T | E F t f j J`, htop and btop) or all from a receipt's dotted
      leaders in lowercase (`c e o s n m r u v w t`); a run whose letters and digits are 85 percent
      `0` and `1`, or 60 percent with `0b` followed by at least 16 binary digits in it; and a run
      whose letters and digits, lowercased and with everything else removed, have eight in ten,
      after the first two, repeating the character two before them and differing from the one before
      (`hahaha`);
    - a hex run needs one character in eight to map to a digit (the digits themselves and the hex
      confusions above, such as `l`, `I`, `i`, `|`, `!` for `1` and `S` for `5`), not counting an `o`
      or `O` read for zero, so a receipt's leaders
      (`ccooecoo`) and a page's ornament read as `EOEOEOOOOO` (#1975) are no hex;
    - a hex run takes in no word that is a clock time of its own (one or two digits, a colon, two
      digits, and optionally a colon and two more, then at most a comma or a dot) when the part of
      the segment being matched also holds, as a word of its own, an English weekday or month in
      three letters with a capital (`Mon` to `Sun`, and `Jan` to `Nov` but for `Feb`, which like `Dec`
      is all hex letters; a comma or dot after it allowed), which no hex word is, and `ps` always
      shows the weekday; so `ps`'s start time (`625799 625287 Sat Oct 24 01:26:36 2026`, hex only
      through `Sat` and `Oct` misread) is no hex (#2084). A run beside the time is still tried without
      it; a colon misread inside one hex word, or a clock-shaped piece with no such date word beside
      it, does not count;
    - a hash word names a digest only in the run's own segment or in up to three words and 32
      characters on each side of it, stopping at a word with seven hex characters in a row or a gap
      wider than 30 characters, so a `commit <sha>` in another window on the same row leaves a hex
      secret on the far side covered, while a hash word in another window within those limits still
      counts;
    - a secret-named setting's value (never a URL's password) shows no secret when it is a whole call
      that reads the secret by its quoted name, `std::env::var("…")`, `std::env::var_os("…")`,
      `os.Getenv("…")`, `os.LookupEnv("…")`, `Environment.GetEnvironmentVariable("…")`,
      `ENV.fetch("…")` or `Deno.env.get("…")`, then at most `.unwrap()` or `.expect("…")` and `?`,
      `;`, `,` or `)`, or `import.meta.env.NAME`; this is apart from the older reference prefixes
      (`os.getenv` and the like, above), which accept anything after them. It shows none when it is a
      type after `:` and unquoted (`api_key: Option<String>`; `API_KEY=Bytes` and `"Bytes"` are
      values), or, for a model's token count (`total_tokens`, `prompt_tokens`, `max_tokens` and the
      like) and a name that isn't a password's, an unquoted number with thousands commas
      (`total_tokens: 12,450`);
    - an AWS key ID's prefix read across two words (`AK` `IA…`) is a key, except a card receipt's:
      its first word exactly `AID`, the next word `A` and 9 to 31 digits (`O`, `Q` and `D` read for
      `0`), and at least half of the body's first 16 characters `0`, `1`, `8` or `9`
      (`AID A0000000031010`);
    - a Telegram bot ID can't start with `0`, so an `xxd` row whose offset starts with zeros is no bot
      token.
  - Limits (#1940): these get no special exemption, so ordinary matching decides them (they are
    usually covered, since their shape is a secret's too): bcrypt hashes, `0x` and 64 hex (a
    transaction hash and a private key look the same), sample passwords in `.env.example`, bare
    base64 or hex with no label, kubeconfig and Kubernetes certificate data (the same field can hold a
    private key), mangled C++ symbols, and base64 of plain text (a decoded sentence can be a
    passphrase). A label or a hex dump's groups that recognition misreads past these rules get no
    exemption either.
  - Interface words run together are no key (#1971, #1972):
    - the base64 rule skips a stretch of a segment that it searches when the stretch holds two or
      more recognized words and reads as interface text. Each word is cut into parts at every
      character that is neither a letter nor a digit; those characters count for neither side. A
      part is ordinary when it is a lowercase, capitalized or upper-case word, a product's camel case
      of up to two humps (`SanDisk`, `SKHynix`, `NVMe`), a number of up to four digits, or such a
      number with a unit of up to three letters (`90s`, `16K`, `512GB`). A part of four letters or
      more must also read as a word: a vowel (`y` counts) and no four consonants in a row, so random
      letters split from a token (`CupHsmkc`, `QZKRMNXW`) are not ordinary. The stretch is interface
      text when its other parts hold fewer than 20 characters, its ordinary parts at least as many,
      one ordinary part is a word of five letters or more, no word holds `=`, and no part is, ignoring
      case, one of `secret`, `secrets`, `key`, `keys`, `apikey`, `token`, `tokens`, `password`,
      `passwd`, `pwd`, `pass`, `passphrase`, `auth`, `private`, `credential`, `credentials`,
      `bearer`, `session`, `cookie` or `signature`. The test is made once on the whole stretch, and
      when it holds, no base64 run is taken anywhere in it, including one inside a single word of
      that stretch; a window inside it can't leave out the words that show what it is. A stretch of
      one recognized word, and the hex and repeated-run rules, are unchanged. So a video title and a
      drive's model between its size and name (`NVMe SSD 512 GB SKHynix HFS512GD9TNI-L2B0B`) stay
      visible, while a split token keeps most of its 32 or more characters in other parts;
    - an AWS key ID's prefix is skipped when the first 16 characters of its body (or fewer, when the
      match is shorter) hold no digit and touch three or more recognized words, and each whole word
      they touch, with anything attached to it such as the prefix or text after the body, has only
      ordinary parts (`US ASIA EUR BONDS OIL GOLD`, a market page's tabs). A body in one or two
      words goes through the usual key ID checks. Since #1975 the same holds for every known prefix
      whose separator recognition lost (`npm` then words): npm's own banner, "npm tokens that bypass
      2FA are being restricted…", is no npm token, while `npm_` then the same words still is one.
  - Limits (#1971, #1972): when recognition splits a token into pieces that happen to pass these
    tests, the base64 or AWS key ID rule skips it, and so does a known prefix's rule when recognition
    also lost the prefix's separator (#1975); another rule can still suggest it. We measured the
    base64 test alone on random base64 tokens split at random points into pieces: it skipped about
    1 in 3,000 of 32-character tokens in four pieces, 1 in 700 in six and 1 in 175 in eight, and
    fewer of longer tokens. A stretch whose other parts hold 20 characters or more is checked as
    before, so a drive's model with a firmware version beside it
    (`SKHynix HFS512GD9TNI-L2B0B FW 1.3.0A1`) can still be taken for a key.
  - Real websites (#1975): a sweep of 265 public pages, 1,701 captures in Chrome at 100, 125 and
    150 % (light and dark) and Firefox at 100 and 125 % through the packaged helper
    ([real-website sweep](https://github.com/putgd/put.gd-desktop/blob/211c70f1a377b04497d966e2dff934080a62185d/docs/lab/redact-sites.md)), found a false prompt on 21 pages at the upload
    check's default kinds and on 66 with every kind on. After #1975's rules, 15 and 54. Known limits
    that stay:
    - a page in another script (Chinese, Japanese, Korean, Russian, Hebrew) read with English only
      comes back as random-looking Latin words, which can look like a split token. This was the
      baseline, read in English only. Since #1981, with no language chosen, garbled lines may be read
      again in their script's language when the check finds a supported script and can load its data ([pages in another script](#pages-in-another-script)), and the
      default-kind pages fell from 15 to 12. We tried skipping key candidates made of many short,
      low-confidence words with no prefix, label or secret word: it cleared none of the six such
      pages fully and dropped three true covers in the fuzz scenes, so it was not kept;
    - a row of navigation words run together in mixed case (`GrandTheftAutoVI`, `BAskeTBALL`,
      `ForMULA1`: news trending chips, a sports site's tabs) can be taken for a split token. Counting
      such words as ordinary would loosen the split-token guard of #1971;
    - a token collapsed by recognition into two or three mixed letters with its prefix lost
      (`APC CCEEEECEEEEC…`) may no longer be a key, or be covered only where the ordinary repeated-run
      rule finds one letter four in five of a stretch (16 `A` in a row need no share, as above); a run
      of one repeated character still is, unless the noise or mask checks take it;
    - a bit diagram read as long runs of `0` and `1` (Wikipedia's IPv6 page), a search result's
      breadcrumb URL, and a card-shaped registration or table number (a Chinese ICP filing number,
      a country population table) can still be taken for a key or card;
    - with every kind on, numbers joined from tables, charts, prices and long IDs (a populations
      column, eBay item numbers, an axis) can still read as phones, a Bluesky display name beside its
      handle as an email, and a version number after a breadcrumb arrow (`rails > 8.1.4.1`) as an IP
      address.
  - Small text has its own misreads (#2851), and the rules allow these:
    - A list bullet read into a phone number (`-020 7946 0958`). The number starts after the hyphen
      only before a `+`, a leading 0 or a whole 3-3-4 number, so a negative amount is not one.
    - A label read into the IPv6 address after it (`Contact:2001:db8::42`), and an address split in
      two at a colon whose second piece ends in a comma, semicolon, full stop or `)`.
    - `::` read as `:` (`2001:db8:42`), only in an address that opens as a public, private or
      link-local one, has three groups or more and holds a letter after the first, so a time or a
      ratio is not one.
    - In an AWS key ID, small letters that look like their capitals (`w` for `W`, `l` for `I`), and the
      `I` of `AKIA` read as `T` or as `TI` (`AKTA…`, `AKTIA…`, #2825). Words start with `AKTA` too, so the
      word has to be as long as a key ID; one character more or less is allowed only in a word with a digit.
      `AKIA` read as `AKITA` counts the same way, and without a digit only when four different letters at most
      follow it, since long names in capitals begin with `AKITA`.
      Tesseract can also cut such a key ID into several words (#3328). They count when together they have
      the key ID's length within one character (#2825), hold only capitals and digits (punctuation may follow the last one) with at
      least one digit, and each gap is at most half as wide as the lower of its two words is tall. At least one of
      the words has to hold a part that is no word or number, so `AKTA 14B 2026 PLANERING` is no key ID however
      close its words stand.
    - A key ID read with too few characters (`AKIAAADAA`): a word of `AKIA` and 4 to 15 capitals or digits,
      with nothing after them, that is at least twelve times as wide as it is tall. That takes more
      characters than were read. A placeholder stays readable: only `X`, `0` and `O` after `AKIA`, at any
      length, or one of the placeholders and masks that apply to a whole key ID.
    - The `@` of an address read as `G`, `Q`, `W`, `®` or `©` (`corpusGexample.invalid`), in a word with a
      confidence below 90. A lowercase letter or a digit has to stand before it, and a lowercase domain with
      one of the known endings (`signAsAt` lists them) after it. `G`, `Q` and `W` count only before `example.` or
      one of ten mail providers (`gmail.`, `proton.` and so on, also after `mail.`): names in mixed case
      (`myQuery.net`, `docs.openGraph.org`) have the same shape.
    - A 16-digit number in one word with the border between two long runs of a digit moved by one
      (`9999999000000006` for `9999990000000006`). It counts when the word is nothing but the digits, both runs
      have three or more as read, the corrected number is a card's and the confidence is below 80. The numbers
      read right on the measured pages of small type were at 89 or more.
    - A Slack token's first `x` read as `X` or twice (`xXOxb-…`) or its `o`/`0` doubled (`X0Oxb-…`, `xo0xb-…`), and a GitLab token's `l` read as
      `|` (`g|pat-…`), as `i` (`gipat-…`) or as two letters (`glipat-…`, #2825). Only `glpat` (and its `alpat` misreading below) gets the
      last two: `gift-` and `girt-` are words.
    - A GitLab token whose `l` is lost or read into the `g` (`gpat-…`, `dpat-…`), in one word or in several
      (`gp` `at-3kQ…`): small serif type stands so unevenly that PaddleOCR takes its gaps for spaces (#3339).
      Its hyphen has to be read as one (or as `--`, #2825), and a dot may be read into the body. Ordinary text begins like that too
      (`the gp at-risk register lists 214 Patients`, `gpat-2026-question-paper-with-Answers`), so the 20
      characters after the hyphen have to look random. At least 15 of them are letters and digits, with a
      capital, a small letter and a digit among them, and change between those at least six times. And at least
      twice as many of them stand in parts that are no word or number as in parts that are. Without a digit it
      takes eight changes and a word with a confidence below 60 among them, since a `5` can be read as `S`.
    - More beginnings that small type and monospace fonts spoil (#2825). Each needs something after it that ordinary text doesn't have:
      - an `AKIA` or `ASIA` key ID with a dot read into it (`AKIA.JFE3…`): a word of the key ID's length and that dot,
        with a digit and at least four different letters or digits after the beginning;
      - a Slack `xoxb-` token whose `o` is read as `a` or as a letter no token has, or whose second `x` is read as
        `r` or `t` (`xaxb-`, `xarb-`): a single hyphen, a number of nine digits or more and another hyphen have to follow;
        for an upper-case type letter, with or without `b` before it (`X0XD-`, `XOXD-`, `XOXbD-`, `xX0XbD-`), `-` or `--`
        before that nine-digit number and another hyphen have to follow;
      - a GitLab `glpat-` token whose `g` is read as `a` (`alpat-`, `aLpat-`, with `-` or `--`): gated on the same random-body check as `gpat-` and `dpat-`;
      - an OpenAI or Anthropic `sk-…` token whose `api03` is read with `1`, `l`, `I`, `|` or a doubled letter for `i` (`ap103`, `api103`), or with `d` for `0` (`apid3`, `apid03`), or with doubled hyphens (`--`);
      - a Google `AIza` key whose `I` is read as `l`, `1`, `|` or two of them (`Alza…`, `AlIza…`): gated on the same random-body check as `gpat-`, so prose such as "Alza Corporation reported 2023 earnings" stays readable; a five-character head (`AlIza…`) grows the key's nominal length from 39 to 40;
      - an en-dash (`–`), em-dash (`—`) or minus (`−`) read for `-` (`sk—ant—…`, `sk—proj—…`, `g Lpat—…`, `alpat—…`, `XOXD—…`): for non-dotted prefixes, a dash view that reads every such dash in the segment as `-` is searched alongside the default body view (the earlier match wins), so a dash read inside a non-dashed key's body (`AKIAJFE3—MJA2BDBFDONL`) stays covered, and those dashes are not counted as noise in words opening with a `sk-…`, GitLab (`glpat`/`alpat`) or Slack prefix (`sk-…` prefix words also allow up to a third misread characters rounded up, for dotted-zero readings such as `sk—proj—SKV8®@x`);
      - a Stripe key whose `l` in `live` is lost or read twice (`sk_ive_`, `sk_lLive_`), and a dot in a live key's body, unless it
        ends a word and an ordinary word follows (`sk_live_test. Otherwise`);
      - a `/` between the `-` or `_` of a GitLab, GitHub, Slack or Stripe beginning and a letter or digit, which counts as a
        letter there;
      - `glpat` with its hyphen lost, when the 20 characters after it look random as above;
      - a word of 2 to 12 letters joined to the token (`usexoxb-…`): only a Slack token that goes on with two numbers of
        nine digits or more, or a `glpat-` token whose body looks random as above and has a digit.
    - A capitalized word read into the token after it (`Refxoxb-…`), only when the prefix's own
      separator was read and the rest of that word changes between capitals, small letters and digits
      six times or more, so `Frisk_test_Case12345` is no key.
    - A label read into a base64 secret's word (`private:3wTb…`). A digest's label (`SHA256:…`, an SSH
      key's fingerprint) rules the run out, and a label that is a word of its own stays visible. A URL's
      scheme, a host before its port (`localhost:3000/…`) and the start of a `data:` URI are no labels.
      A label or ending punctuation is left out only when key characters alone are left.
    - A space after a phone number's first group read as `~` (`020~7946 0958`), and a capitalized word
      read into that group (`Ref020 7946 0958`, `Ref+1 202 555 0142`). The group starts with a 0 or a
      `+`, and the groups after it on the line, up to one that ends in punctuation, have to make a whole
      number. Two groups of one length around the `~` are a range (`0900~1800`).
  - Tesseract can skip some of a long token's characters or give its pieces wrong boxes (#2825):
    - the gap to a token's next piece is measured from the right edge that its pieces reach so far, since
      the box of an early piece can run on under the later ones;
    - a hole between two words of one key on a row is covered with the key when the picture shows text
      across it: no blank stretch in it is as wide as the shorter of the two words is tall. A hole wider
      than ten times the height of the taller word, or one that holds a recognized word outside the match, stays
      readable;
    - a token of a kind with one length, its separator read as written and at least eight characters of
      its body read with a digit among them, runs on over a hole no wider than the characters it still
      misses. The next piece must not look like a word (`ghp_koft7JctiSv28K`, a hole, `kyypOpVaZQ…`).
      Without such a beginning, a token cut in two by a hole is covered only where a part still looks like
      a key;
    - an AWS key ID, or a GitHub, GitLab (`glpat-`/`alpat-`), Slack (including the uppercase misreads), Stripe,
      OpenAI/Anthropic (`sk-proj`, `sk-ant-…`), Google (`AIza`/`Alza`) or Hugging Face (`hf_`) token with its separator
      as read, that has begun (ten characters, with a digit or with both a capital and a small letter after the
      beginning; a prefix split across words within 16 characters such as `sk` `-proj-…` counts too) is followed the same
      way. The next piece may also hold characters that no token has, a third of it rounded up (not counting en-dash,
      em-dash or minus when the piece holds a letter or digit, so pure dash noise `=——-———` stays out), when it is at
      most two characters longer than what the token still misses, stands no farther than the taller of the two words is
      tall and looks more random than like a word. Right after a standalone `sk-proj` or `sk-ant-…` prefix word, a
      dash-starting next piece (`-usOm@7wx@WC`) needs only an odd part and no spoken word of five letters or more. For
      variable-length `sk-proj`/`sk-ant-…` keys, a hole across missing characters is capped at 12 characters (measured by
      the wider of the two pieces' glyph widths) and requires a next piece of at least six characters so short column
      labels (`S3`) stay readable;
    - a JSON web token that breaks off in its second part (`eyJ….eyJ…`, no dot after it yet) runs on over a hole
      at most five times as wide as the taller word beside it is tall, to a piece of ten characters or more that
      doesn't look like a word;
    - a JSON web token that has begun (twelve characters from its `eyJ` on, three of them capitals) is read more
      loosely than other text (#3329). A third of a piece's characters, rounded up, may be ones that no token has
      (`ey|zdW1i0i]`, `In®@.`), when the gap before it is no wider than the taller of the two words is tall. It
      has to hold a part that is no word or number, or fewer than three letters and digits, so `[copy]` stays out.
      A piece whose box is less than three quarters as wide as its letters need reaches as far as they do
      elsewhere in the token, so the next piece isn't taken for another column. And when the second part's
      own `eyJ` shows, characters that no token has don't end the token (PaddleOCR reads a zero with a stroke
      as `θ`);
    - a known beginning that stands as a word of its own right before a covered hex, base64 or
      repeated-letter run is covered with it.
  - Where a kind's shape fixes the alphabet, the usual confusions are allowed: `O` for `0`, `l` and
    `I` for `1`, `S` for `5` and `B` for `8` inside numbers, and a misread character or two inside
    a token (lowercase `i` reads as `1` too). The digit view applies only to a word that holds a digit
    and no letter outside `O`, `l`, `I`, `i`, `S` and `B`; any other word is read as written. For the
    phone kind only (#2085), within such a word the run of letters that opens an ID is its prefix, not
    misread digits (`SO-202690544`, the SKU `B673-4266`):
    - The run starts the word, after any leading punctuation except a dialling form's `+`
      (`(SO-202618505`). Or, when the word starts with a digit or a `+`, the run starts at the first
      letter that follows a character no number is written with: not a digit, a space, or one of
      `+ - . ( ) /` (`13_|SO-202657843`, a row number and a cell border before it).
    - The run stays letters when it holds an `S` or a `B` and has two letters or more (`SO-`,
      `SO0-`, `Bi57-`). A run of one `S` or `B` stays a letter when, within its word (or the split-off
      tail it reads on into, below), zero to four digits or look-alikes and then a hyphen and a digit
      follow it (`S0-202690544`, `B673-4266`).
    - A run of only `O`, `l`, `I` and `i` is still a misread digit (`O20 7946 0958`,
      `l-800-555-0199`), and so is a single-letter run of `S` or `B` with no hyphen after it
      (`555 S1B 4567`).
    - A single hyphen-joined `S` or `B` is read as a digit again in two places. One is after a
      phone's own group: the word before it, in the same column, is one to four digits, optionally
      with `(`, `)` or a leading `+` (`Tel 555 S12-3456`). The other is after a phone label (below).
      Runs of two letters or more stay a prefix after a label (`Tel SO-202690544` is no phone).
    - A phone label here is a calling word on its own, ignoring case and with any number of trailing
      `.`, `:` or `#`: `tel`, `tele`, `telefon`, `telefone`, `telephone`, `telefono`, `tlf`, `phone`, `ph`,
      `mobile`, `mobil`, `mob`, `movil`, `cell`, `cel`, `celular`, `handy`, `fax`, `msisdn`,
      `whatsapp`, `contact` or `kontakt`. `number`, `num`, `no` and `nr` count only right after one in
      the same column (`Phone No:`). This is narrower than the phone-word test for settings below:
      `call`, a phone word inside a longer word (`Hotel`, `Cancelled`) and `Order No:` are no labels.
      The label is the nearest word before on the line, back past words that are only punctuation
      within the column. A word of punctuation holding a colon counts after a label in the same column,
      a calling word or a `Phone No` pair (`Tel` `:` `B6 73-4266`). A label that ends in a colon may stand one column before
      (`Phone:` and a column gap, then `B6 73-4266`); the walk stops at a second column gap.

    Cards, addresses and every other kind keep the plain digit view. A number separated by dots alone is a phone number only as 3-3-4 or in pairs, so a
    version such as 26.1112.4660 is not suggested. A group of more than ten unbroken digits counts as a
    phone number only with a leading `+`, or as an 11-digit mobile written whole (below), so the
    tail of a UUID is not taken for one. A number
    grouped as a card is printed (4-4-4-4 with an optional fifth group of one to three digits, or
    4-6-5, with one separator and a first digit from 1 to 9) is never a phone number, so a card
    number that fails the Luhn check is not suggested as one. A phone candidate of more than 15
    digits is retried as shorter numbers, except an evenly spaced card-grouped one, or (#1939) an
    evenly spaced run of three groups or more, each but the last of four digits, with no hyphen;
    the retry tries the widest gap between its words first (two phone numbers in table columns)
    and can fall back to another word boundary (#1820). A card number doesn't start right after a
    digit and a dot (`198.51.100.7 5555-…` reads the card from `5555`), but may after a label such
    as `No.`, or after a `+` or `{+` (as before), or after a diff's `-` at the start of its word when
    three digits or more follow. Between
    two digits a hyphen-like dash or a minus sign reads as a hyphen (`4111–1111–1111–1111`); an em dash, and dashes anywhere else, stay as read.
  - Number columns (#1939). Phone and card numbers stop at a gap of more than two and a half
    characters (the wider glyph of the two words) between two words of a line, so table and log
    columns, calendar cells and year headers are not read as one number. A word space, and two
    spaces in a monospace font, still join. A card grouped as printed (4-4-4-4, 4-6-5, a fifth group
    of one to three) is still found across wider gaps when they are even (within a quarter of the
    narrowest plus 2 px) or no wider than four characters.
  - A card candidate that fails as one span (a reference or line number before it, the expiry
    after it, a phone in the next cell) is tried again from each word start inside the span, over
    spans of 15 to 19 digits in the run of digit groups it sits in (the run crosses a separator less than
    48 characters past the span and reads the group after it to its end), longest
    first; spans stay on one
    line except across a wrap the wrapped view accepted. The other words in the run must be other
    fields: a group of four right before it or any group right after it, on the same line and
    spaced like the card's own groups (no closer than its narrowest gap less a quarter and 2 px, no
    wider than its widest gap plus a quarter and 2 px), makes one longer number of it (a tracking number such as
    `9362 0664 7516 8861 60`), unless the card is a large issuer's (#3667, below), a slash follows (an
    expiry) or
    the group of four ends a phone whose group before it has one to three digits
    (`+39 380 719 1173`). A box that overlaps the card or sits closer than its own groups is another
    cell. When no span is a card, matching goes on after the failed span, as before.
  - A card of a large issuer is covered whatever number stands beside it (#3667), even one spaced like its
    own groups: its security code (`4111 1111 1111 1111 123`), a price, a group of four before it. It starts
    as a card of Visa, Mastercard, Discover, JCB or UnionPay with 16 digits or of American Express with 15,
    is written whole or grouped as a card is printed, and passes the card check. So a longer number
    printed in groups of four is sometimes covered in part: in made-up ones of 20 to 24 digits, 2 to 4
    in 100 more than before.
    When the number before it and its first groups pass the card check together (`1111 4111 1111 1111 1111`),
    all of them are covered.
  - Narrow cells beside each other can be read as one word: a card number's end and the IP address after it
    (`4111 1111 1111 1111203.0.113.250:8443`, #3667). When such a card stands there, written whole or grouped
    with spaces or dashes, Card numbers covers all of it, whatever the address. IP addresses covers the word
    that holds the address, if it covers that address by itself (not `127.0.0.1`).
  - A card read across several words is grouped as a card is printed, or close to it: groups of
    four or more with a shorter last group, plus at most one group of two or three digits where
    recognition moved a digit across a space (three when it is the first: `4111 11 111111 1111`,
    `411 11111 1111 1111`). A run of more than eight digits is the end of a card after groups of
    four or more (`4111 111111111111`), or the start of one with a tail of up to three digits, or four
    after twelve, split off (`25285945833551 94`, `411111111111 1111`); a phone's `273` before a
    16-digit number and an EAN-13 before a date are no card. A number read as one word keeps the
    earlier rule. A card number is never all zeros, nor a date with its time as the phone kind reads
    one (`2026-11-24-21-54-26-123`), nor 14 digits that are a whole date and time, or 17 with its
    milliseconds (`20261124215421`, `20261124215421009`: no card issuer's numbers start 19 or 20)
    (#2076). A card label before it still lets the earlier card check take it (below).
  - Small type can also be cut anywhere (`999` `9998905176763`, #3240; `9999993961` `601945`, #2921). When every
    gap between pieces of a card number is at most a tenth as wide as the shorter of its two words is tall — or,
    for a span with no hyphens and no leading `+`, at most 0.24 of the taller word's height, counting that height as
    no more than twice the shorter's — its pieces are judged as one number without spaces, too.
  - Small type can be read with a digit too many (`6011 00009 9013 9424`, #3028). A number of up to 17 digits
    is a card when it has two equal digits side by side, and without one of them it is grouped as a card is
    printed, passes the card check and starts as a payment card does (3 to 6, or 22 to 27). All of it is
    covered, also with wide, even gaps between its groups. A row of years or round numbers
    (`2000 2500 3000 35000`) is none.
  - A counted row is no card or phone number:
    - three groups or more of up to nine digits, stepping up or down by the same one or multiple
      of five, all of them, or four in a row (calendar days after a week number, `2023 2024 2025
      2026`, axis ticks `0 20 40 60 80`);
    - days (1 to 31, one or two digits each) that start with three or more in a row, then at most
      one smaller day (a month grid beside another, whose rows read as wrapped: `16 17 18 17`), or
      after one week number (1 to 53, in four groups or more) run to the end (`48 28 29 30`).

    A phone number that starts with `+` and a country code of one to three digits set apart from
    the next digits is never a counted row (`+44 20 21 22 23 24`; a diff's `+2023 2024 2025`
    still is, and so is a country code glued to its area code, `+4420 70 71 72 73`). A step of
    zero (`5555 5555`), other steps (`01 23 45 67 89`) and a phone in pairs with a run
    inside it (`06 12 13 14 78`, `06 42 43 44 36`, `06 12 13 14 08`) stay numbers. The check runs on the match's text and, when the match
    has three words or more, on those whole words in their digit view joined by spaces, since the wrapped view glues a row's last cell to the next row's first (`18` and `17`
    as `1817`). A number only a card label lets through is exempt.
  - After a card label up to two words before it on its line (`Card:`, `Visa`, `Mastercard`,
    `Amex`, `CC`, `PAN`, `Credit`, `Debit` and their kin), a number needs only the earlier card
    check (13 to 19 digits, Luhn, no ISBN, not all zeros), so its grouping and a counted look don't
    count against it (`Card: 4110 4111 4112 4113`).
  - Under `card`, Quick redact also covers ISO 13616 IBAN bank account numbers validated by country
    length, check digits and mod-97 checksum: compact, spaced, four-character hyphen-grouped,
    attached to punctuation (`IBAN:…`), or wrapped once within the same column or bordered cell,
    tolerating `O`/`0` and `I`/`l`/`1` misreads only where the checksum still holds (#3838).
  - A UPS tracking number whose `1Z` recognition read as `12` is no card: a number of 18 digits,
    counted whatever spaces or dashes lie between them, that starts with `12` (`128505239413052898`)
    is left out by the card kind's own check, since about one in ten
    of them passes Luhn (#2076). A card label before it still lets the earlier card check take it, the card check
    Keys and tokens uses to find cards inside a token's run is unchanged, and cards numbered from 1 with other lengths (UATP's 15 digits, Indonesia's GPN `1946…` with 16) stay
    cards.
  - A phone number is also not:
    - a number immediately after a currency sign (`€ $ £ ¥ ₹`, touching it), or with a currency sign or code
      (`EUR`, `USD`, `GBP`, `CHF`, `JPY`, `kr`, `zł`, `₽`) as the next word on its line (`1 234 567 €`);
    - an unbroken number immediately after `#` (touching it, or with the `#` read as its own word
      on the same line) after another word on that line, unless that word names a number to call or
      an account (`Phone #`, `Tel #`, `Telefon #`, `Celular #`, `Fax #`, `Mobile #`, `Account #`,
      `No #` and the like keep the rule). Since #1975 that covers a run's or an order's number after
      any such word (`helpers #1714797062` on GitHub Actions, `Delivered #523878536`); a `#` number
      with nothing before it on its line stays a phone number. An order-type word (`Order #10234567`,
      `Invoice`, `Ticket`, past a colon read as its own word) or a time (a receipt line,
      `19:54:46 #4091291`) make one too;
    - a span of years from 1900 to 2099, the second no earlier than the first, in brackets or not
      (`1995-2026`, `(1952-2001)`, #1975). Korea's service numbers (`1899-1995`, `1588-…`) are not
      years and stay phone numbers;
    - a number of digits right after `~` (about, or a Wikipedia temporary account,
      `~2026-61798-25`, #1975); a dialling form with `+` after it (`~+1-202-555-0143`) stays one;
    - a browser's build date in a user agent: an unbroken number in a word that starts with
      `Gecko/` and a digit, optionally after `(` or `[` (`Gecko/20100101`, `Gecko/20100101)`);
    - a date with its time (#2076), in the ways file names and logs print one: put.gd's own capture
      names (`Text-2026-11-24-21-54-26.txt`), a GNOME screenshot name (`2026-11-22 14-03-57`), ISO
      and log dates with a dashed, dotted or spaced time (`2026-11-24 21.54.26`), day or month first
      (`24/11/2026 21-54-26`, `11-24-2026 21-54`) and compact (`20261124-215426`). The date uses one
      separator throughout (`-`, `.`, `/` or a space) and must exist (a year 1900 to 2099); the time
      must exist too (hours to 23, minutes and seconds to 59). After the seconds, three or six digits
      of a second may follow a `-` or `.` (`…-26-123`). Only an ISO date may carry its hour alone
      (`2026-11-22 14`); a day- or month-first date needs its minutes. A date spaced like a phone's
      groups counts only with its hours and minutes spaced the same way and no fraction
      (`2026 11 24 21 54`), and a compact date only with its time, so `Tel 20261124`,
      `Tel 1960 11 24 21` and `Tel 2026 11 24 2154` stay phone numbers, as does a number that starts
      with `+`.

      The number must end with the timestamp. A group after it set apart the way its time's last
      group is continues the number (`2026-11-24 06 12 34`, then ` 56 78`); a group set apart some
      other way is another field (`2026-11-24-21-54-26 1234`). When the number goes on and starts
      with a year-first date whose parts are set apart by `-`, `.` or `/` and that is followed by a
      space, the date is set aside and matching starts again after it
      (`Updated 2026-11-24 06 12 34 56 78` finds `06 12 34 56 78`). A run of more than 15 digits
      that starts with a timestamp ending at a space is set aside up to the longest such timestamp,
      and matching starts again after it (`20261124 215426 555-0123` finds `555-0123`). The phone
      pattern starts no number at a slashed date's left, so after a slash or a space the date
      before it is read back and judged with the number. Known limits: a two-digit year
      (`24-11-26 21-54-26`) is not taken as a date, and a phone whose groups change separator right
      after an ISO date (`2026-11-24 06-12-34 56 78`) reads as a dashed time followed by another
      field, so it is missed;
    - an EAN-13 as printed under its bar code (1-6-6);
    - three groups of at most three digits up to 255, with no leading `+` and no `(` (colour
      channels);
    - a count with spaced thousands (`1 912 615`, one or two digits then two or three groups of
      three);
    - an unbroken size in an `ls -l` row (the row starts with a file mode, a month and day follow, or,
      with `--time-style=long-iso`, a real ISO date with a year from 1900 to 2099: `2461343 2026-10-27`,
      the size read apart or with the date, as the row's fourth or fifth word; #2076). A number before a date in a file name, or
      outside such a row, stays a phone number (`Tel 5550123 2026-10-27`);
    - a process's ID in a log line: unbroken digits in brackets right after a word that names no
      phone, with a colon after them (`kwin_wayland_wrapper[1445660]:`, #2076). A bracketed phone with
      separators (`Call[202-555-0143]`) or after a phone word (`Call[2025550143]:`, `Tlf[…]:`) stays one;
    - the value of a setting that names a count, before `=` (#2076): the setting's last `.`-separated
      part, ignoring case, is one of `pid`, `ppid`, `tid`, `tgid`, `pgid`, `uid`, `gid`, `euid`,
      `egid`, `auid`, `ses`, `inode`, `ino`, `seq`, `size`, `bytes`, `len`, `length`, `count`,
      `max-age`, `maxage`, `ttl`, `expires`, `timeout`, `offset`, `timestamp`, `epoch`, `nonce`, `rss`
      or `vsz` (`pid=3945093`, `max-age=31536000`). Only an unbroken value up to a space is set aside,
      before the long-span retry, and matching goes on after it (`pid=123456 2025550143` finds
      `2025550143`). A value with separators (`count=202-555-0143`), a `+` dialling form, any other
      setting (`tel=`, `ph=`, `handy=`, `port=`, `code=`, `mobileNo=`) and a name with a phone word in
      any part (`phone.pid=`, `ph.pid=`) keep their number.

      A name's parts are split at `.`, `_`, `=`, `:`, `#` and `-`, ignoring case. A part is a phone
      word when it is one of `tel`, `tele`, `telefon`, `telefone`, `telephone`, `telefono`, `tlf`,
      `phone`, `ph`, `mobile`, `mobil`, `mob`, `movil`, `cell`, `cel`, `celular`, `handy`, `fax`,
      `msisdn`, `whatsapp`, `call`, `contact`, `kontakt`, `number`, `num`, `no` or `nr`, or when it
      holds `tel`, `phone`, `mobil`, `msisdn`, `whatsapp`, `handy`, `contact`, `call`, `cell`, `fax`
      or `number` (`mobileNo`, `emergencyContact`). The same test applies to a log line's bracket name
      and to a label before a version;
    - a number with a version in it: two dots or more, a first group of one or two digits and a later
      group of four or more, when fewer than 7 other digits remain (`67598 26.0909.7058`, a ZIP code
      beside a build number; #2076). A `+` dialling form (`+44.20.7946.0958`), a phone word among the
      two words before it or stuck to it (`Tel 44 20.7946.0958`, `Tel=44 20.7946.0958`), a phone beside
      the version (`5550123 26.10.7058`) and the phone groupings `202.555.0143` and `06.12.34.56.78`
      stay phone numbers;
    - an unbroken number in a `free` row: the row starts with `Mem`, `Swap` or `Total` (with its
      colon attached, read as its own word, or missing) or `-/+`, only counts lie between, the row holds three counts or more, and free's header (`used`,
      `free`) is within three lines above;
    - a longer evenly spaced run of four-digit groups (a tracking number), which is not split into
      shorter numbers;
    - the tail of an ID whose prefix recognition read as a word of its own (#2085), for a candidate
      that doesn't start with `+`. The candidate starts right after a space that follows the prefix
      word on the same recognized line, with the next box starting at or to the right of the prefix
      word's left edge and no more than one and a half of the prefix word's characters past its right
      edge, and in one of two forms:
      - The prefix word is any leading characters other than ASCII letters, digits, `_` and `+`, then
        an ASCII letter, then one or more ASCII letters or digits, then a hyphen (`S0-` `202673556,`). A word that names a phone, as the
        settings rule below reads names, keeps its number (`Tel- 555 0143`).
      - The prefix word is the same kind of leading characters, then `S` or `B`, then one to three
        digits or `O`, `l`, `I` or `i`. Its next word, in the digit view, is one to three digits, a hyphen and
        two to four digits (optionally ending or followed by a field separator `,`, `;`, `|`, `¦`, `│`, `┃`,
        `║`, `/`, `[` or `]` and more text), fewer than seven digits in all
        (`B6` `73-4266`, `B6` `73-4266|alice@example.com`). And reading on into that next word must be what
        keeps the `S` or `B` a letter (no phone label or phone group before it, as above).

      Only that next word's own digits are set aside, so a phone after it is matched
      (`SO- 202673556 555-201-3344`, `SO- 202673556,555-201-3344`). A phone of its own after a short
      `S` or `B` word is no tail and stays one (`Suite B6 555-0143`);
    - an amount with its cents after a space, a spreadsheet cell of its own (`446.41 16406.68`,
      `889 2601.65 12.50`; #2085). For a candidate that doesn't start with `+` and isn't written
      wholly in pairs (`Tel 06.12.34 56.78` keeps its last pair), every ` digits.dd` cell at the
      span's end is cut off. If the last cell cut is a dotted pair (` dd.dd`) and what is left is a
      phone, that pair is put back, so no group of a phone is left uncovered (`Tel 020 7946 09.58`;
      `Tel 555 0143 12.50` takes the price too). The span is then judged as usual: the long-span
      retry and the checks below run on it as cut.

    An 11-digit mobile number written whole is a phone number (`1[3-9]` and 9 digits for China,
    `0[1-9]` and 9 digits for the trunk-0 countries such as `07700…`, `090…` and `010…`), and so is
    a German area code that ends at a slash (`+49 30 / 813854`, `030 / 813854`).
  - An IPv4 address is not taken after a standalone package epoch of one or two digits
    (`1:8.17.4.28`; the IPv4 tail of an IPv6 address stays one), before a release suffix of a dash,
    digits, an optional `.`, `~` or `+`, and a letter (`8.17.4.28-3.fc45`, `-1ubuntu2`), or right after a section or version
    label on its line (`Section 1.2.3.4`, `Version 2.11.7.54`), or right after a version requirement's
    operator as its own word (`'>=`, `~>`, `<=`, `^`, `~=`: `gem 'rails', '>= 8.1.4.1'`, #1975; not
    `==` or `!=`, which filters compare addresses with, `ip.addr == 192.168.0.1`); a range (`10.0.0.1-10.0.0.255`) stays two addresses. A loopback or unspecified address
    names no host and is not taken (#1975): `127.` and anything after it (`127.0.0.1:8000`,
    `127.0.0.0/8`), `0.0.0.0`, and an IPv6 address whose groups are all zero but a last `1` or `0`
    (`0:0:0:0:0:0:0:1`; the short forms `::1` and `::` were never taken). An address that ends in
    `::` ends in a zero group (`0:0:1::` stays one). Private ranges
    (`10.`, `172.16.`, `192.168.`) still are. An address recognition split at a dot on one line (`148`
    `.98.250.123:443`, `148.98.250.` `123:443`) is joined when the boxes are no more than one and a
    half characters apart and the two make one whole address.
  - An email address whose last dot recognition lost (`kenji@gmail` `com`) gets it back when the
    next word is on the same recognized line, within a line height, the `@` word is more than 1.1
    times as wide as it is tall, and the next word is two to 24 letters that make an ending: any two
    letters in one case (not checked against assigned country codes), a common top-level name in any
    case (`com`, `CoM`, `net`, `org`, `io`, `dev`, `co`, `info`, `invalid`, `example` and others), or
    a name that is also a word (`live`, `page`, `home`, `test`, `local`, `mail` and others) in one
    case only; a logo's word after an icon read as `@`
    (`cri@Duzz` `Live`, `WViIg@tio` `lieve`) makes no address (#1975). A two-letter word common
    in a sentence (`to`, `is`, `in`, `on` and the like in a few languages, but not `de`) or a name that is also a
    word gets no dot when another word follows on its line (`mei@thinkpad` `to` `restart`, #3002),
    unless it stands closer to the `@` word than to that next word by more than 0.3 of the height of
    the `@` word or its own, whichever is taller. An address on a rarer top-level name whose dot was lost
    (`ops@example` `systems`) is a limit.
  - In a CSV or table row one word can hold the end of one field and the start of the next
    (`alice@example.com,+1` then `202 555 0143`, `4111 1111 1111 1111|alice@example.com`, #3678). A
    later match keeps its other words instead of being dropped when at least one of them is unclaimed
    and every word it shares with earlier matches either:
    - belongs to a key match (for a card or phone, or for an IP address when the shared word holds a
      field bar `,`, `;`, `|`, `¦`, `│`, `┃` or `║`);
    - is the first word of a card and holds an `@` (`alice@example.com|4111` then `1111 1111 1111`,
      #3667); or
    - for any kind but email, holds the earlier and later matches on opposite sides of a separator:
      any field bar (`,`, `;`, `|`, `¦`, `│`, `┃`, `║`), a direct `/` with no letter or digit between
      them, or a single `]` or `[` alone where recognition misread a glued `|`. A direct `/` or a
      lone `]`/`[` after an earlier IP match stays blocked, so a CIDR prefix (`2001:db8::1/64 8080 443`)
      is not taken as a phone; so do overlapping matches (`host|192.168.10.20 200`), `:` and paths
      with text between the matches (`alice@example.com/users/2026 1234`). When either match has no
      exact character spans in that word (such as a column address or a view that changed its length),
      any field bar in the word suffices.

    These apply together, so a phone between a glued address and a key keeps its middle.
  - In small type an address can lose its last dot inside the word (`petra@mailexample`), or have its
    `@` read as `(@` (#2954): 28 and 23 of 3,300 made-up addresses in inbox lists, 10 to 15 px.
    `name@word` counts as an address when the word ends in `com` (but not `telecom` or `intercom`),
    `org`, `edu`, `gov`, `couk`, `example` or `invalid` after at least three characters, or in `net`
    when the name has a dot. A
    shorter ending (`net`, `de`, `io`, `eu`, `test` but not `latest`, and others) counts only with two whole addresses in the
    same column, at most seven line heights away; systemd units and image files are no addresses here.
    A shell prompt never counts: the word after it starts with `~`, `:` or `/`, or one of the next
    three words close by is `%`, `$`, `#`, `>`, `❯` or `➜`. Neither do `git@…`, `react@canary` or
    `root@web01`. A host whose name ends that way (`root@intranet`) can be covered in a list beside
    addresses, and `ssh deploy@buildcom` anywhere. The repair of `(@` also takes a
    domain whose dot was read as a comma (`ada(@mail,example`, #3220) and leaves calls such as
    `require(@app.js)` alone. The key rules, which stop at an address, use the text without these
    repairs.
  - A line drawn under the text spoils the end of an address (#3001). A red spelling line is
    [taken out](#red-spelling-lines-3220) before PaddleOCR reads the text, but other lines and what is left of small
    type still do. PaddleOCR also reads the dot and the `i` of an ending as `j` or `ji` (`ada@mailjnvalid`,
    `ada@mossmailjit`), which the second and third rule below read as `.i` in `invalid`, `info`, `it` and
    `io`, but not in a name such as `codingdojo` or, with fewer than eight letters
    and no dot, `navajo` (#3220). Three rules cover part of these addresses:
    - It hides the domain's dot, which is then read as a comma (`noor@mail,example`). A comma right
      before `com`, `net`, `org`, `edu`, `gov`, `example` or `invalid` at the end of an address is read
      as the dot, on any page. Earlier commas in that domain become dots too (`kai@north,post,com`),
      and so do the commas `，` and `、`. A list such as `a,com` has no `@` and stays as read.
    - It garbles the domain's end (`mlarkspur@mail.example` read as `markspu@ualexauple`). Such a word
      counts as an address only in a column of addresses: at least two whole ones start at the same
      left edge, at most half a line height off and seven line heights away. An address repaired
      by the first rule counts as whole; one whose lost dot was put back does not. In case an underscore
      in the name was read as a space, the edge may also be that of the word just before on the line,
      when that word has no `@` and ends at most half a line height away.
      - With a dot or comma in the domain, what follows the last one must be a known ending (those
        above, `test`, `info`, `dev`, `app` and the common country endings, `ada@web,de`) or the ending of an
        address in that column, near or far. In a domain of at least eight letters or digits
        it may also differ from the column's ending by one letter in three, unless it holds a hyphen.
      - Without one, the domain needs eight letters or digits. What follows its last hyphen must end like
        a column ending of three letters or more, in the same loose way, with at least three characters
        before that ending.
      - Whatever its ending looks like, the whole domain may instead be nearly that of a whole address at
        that left edge (`gladwell@saltmarshinvl` in a column with `ada@saltmarsh.invalid`, #3220). It needs eight
        letters or digits, more of them than that domain has without its ending, and no more hyphens than that
        domain. One letter in four may differ. When the word starts with exactly that domain without its
        ending, what follows must also have at least half of the ending right. So this rule leaves other
        hosts with the company's name as read (`ada@saltmarsh`, `ada@saltmarsh1`, `ada@saltmarsh-nas`), and
        image files (`logo@saltmarsh.png`) and systemd units too. The third rule can still cover such a host
        when three different names stand at nearly that domain. With PaddleOCR, when one of those words shows the
        ending after a dot or comma, that takes a host with more letters than the company's name
        (`ada@saltmarshnas`).
      - The domain may be read in pieces (`emil@papermeon exauple.orq`, #2921). The word with the `@` is then
        joined with up to three words after it on its line, each at most 0.7 line heights from the one before.
        Joined, their domain must be nearly that of a whole address at that left edge as above, but with only one
        letter in six wrong. A known ending after its last dot or comma must be that domain's own. The added
        words must also bring it nearer to a domain at that edge than the word is alone, so `1` stays readable in
        `emil@papermoonexampleorg 1`. Of several ways to join them the nearest counts
        (`emil@papermoon example.or g`), and the shortest of equals. An address in pieces takes the place of a shorter one that the email
        rule found in the same words (`emil@papermoon example` of `emil@papermoon example org`).

      This rule runs after the key rules and the other email rules. It takes no word that a key rule holds, and
      none that another email rule holds, except when an address in pieces replaces a shorter one as above.
      Hosts (`mei@laptop`, `mei@web-de`), mentions and versions in such a column stay as
      read unless they end almost like an address there. It never takes a shell prompt or `git@…`.
    - It takes the last dot on every row alike, so no address of the column is whole (`hugo74@windmerefr`,
      #3220). Rows at one left edge then count as addresses when at least three different names stand at
      nearly the same domain, with the same number of hyphens, where one letter in four may differ, and that domain
      shows its ending:
      - on one row, after a dot or comma (`leif@windmere,fr`), as one of the endings the second rule
        knows. Three names must have that row's domain with at most one letter wrong. Of the rows at
        this domain with a comma, or with a dot before a known ending, more than half must show the same
        one, so `mei@workstation,de` and `ada@workstation,us` in a list of hosts and country codes stay as
        read; or
      - on at least half the rows, as `com`, `net`, `org`, `edu`, `gov`, `example`, `invalid`, `test` or
        `info` right after at least four other characters, with no dot or comma before it
        (`liv@mossmailnet`) or in a whole address.

      Rows at that left edge with one of these nine endings also count on their own, even at different
      domains, when at least three names there share that ending, with or without a dot or comma before it.
      The message identifiers of a mail header are left out. A domain with fewer than eight letters never
      counts, nor do words that only end like that (`intranet`, `ethernet`, `telecom`, `latest`) or an ending
      right after a hyphen (`build-test`). So a list of logins at one host (`mei@greentemple`,
      `ada@greentemple`) stays readable.

      On a page read without its spelling lines (PaddleOCR), a login at the company's own host stays readable
      too, even among addresses there (`mei@ironwell` beside
      `ada@ironwell.fr`): its domain has no dot or comma, is nearer to the company's name than to the whole
      domain, and has no more letters than that name. One letter more is what is left of an ending
      (`rosa@windueret`). When the ending stands right after it as its own word (`ada@ironwell fr`), it counts
      as an address. With Tesseract such a login is covered: a line through the letters can take a whole ending
      with it, and the rest looks just like a login.

    A number of the cell before can be read as part of the address (`268emil@larkmailtest`, #3181). The word
    then starts too far left for its column. So for up to six digits right before a letter, the second
    rule also looks at the place where the address itself should start: the digits' share of the word's
    width, by its average letter. The third rule doesn't: in a column with no whole address, a row whose
    number moves it away from the other rows' left edge stays readable. The mark covers the number too, because it is part of the same word.

    With the first two rules, the mostly readable addresses on 40 made-up Calc sheets with 1,221 of them went
    from 202 to 97 with PaddleOCR and from 166 to 113 with Tesseract. What stays readable:
    - an address whose ending is too garbled to compare;
    - a column with no whole address where no ending shows (garbled on every row, or a country ending without
      its dot on all of them, `ada@windmerefr`), or where fewer than three names share the domain or one of
      the nine endings (#3220).

    Covered by mistake: a host with a comma and one of the first rule's seven endings in the same word
    (`mei@laptop,net`), a host in a column of `.example` addresses that ends almost like that
    (`mei@greentemple`), and logins of three or more people in one column at a host that ends like a domain
    (`mei@localnet`).
  - The `@` itself may be read with spaces beside it or as a letter (#3180). The second rule above also
    takes these readings, under all its conditions:
    - An address in two or three words around its `@` (`ashgrove @ wexley,example`) counts as one when
      the gaps are too narrow for two real spaces: together at most 1.25 times the page's usual space,
      which is the middle one of the gaps between two ordinary words, and at most 0.35 of the line
      height. On a page with fewer than five such gaps the limit is 0.25 of the line height.
      `lunch @ mail.example` has two real spaces and stays as read. When the name has a dot, digit,
      hyphen or underscore after a letter, the limit is half as wide again. A domain ending
      may stand alone too (`ada @tidewater example`) when an address on the page has that ending; its gap
      is added to the others, and together they must fit in the limit. A split address with a known ending
      also counts as a whole one for the column.
    - A letter or digit that looks like an `@` (`Q`, `C`, `G`, `A`, `D`, `E`, `F` or `O` in either case, or
      `0`) counts as one when the domain of a whole address at the same left edge follows it
      (`corinQmail.example`). The part before it has at least three letters and ends in a letter or digit.
      One letter in six of that domain may be misread. `mail.example`, `docs.mail.example`,
      `mymail.example` and every word that starts with `www.` stay as read. Only the first 64 different
      domains at an edge are compared, so a tall page stays quick.

    On 120 made-up Calc sheets with 3,405 addresses, the mostly readable ones went from 301 to 251 with
    Tesseract and from 191 to 173 with PaddleOCR. Limits: an `@` read as a letter before a domain that no
    other address at that edge has stays readable, because the word looks like a website's name. The
    other way round, a website is covered by mistake when its name ends in such a letter and another
    address's whole domain (`officemail.example` beside `ada@mail.example`), and so is
    `lunch @ mail.example` when the text engine reads its spaces as very narrow.
  - Tesseract can read the border of a table cell as `_`, `—` or `|` in front of an address
    (`_lena.moss@mail.example`, `—_kai@mail.example`, #3225). An address may start right after a `—` or `|`,
    and also right after one or two `_` that stand at the start of the line or after a space, `—`, `|`, `(`,
    `<`, `"`, `'` or `“`. After any other character a `_` starts no address, nor do three in a row. A lost
    dot and a comma in the domain are put back behind the same characters. The rules that compare a word
    that has its `@` with its column allow any number of `_`, `—` and `|` in front of the name.
    What follows must still be an address, so `_lena@intranet`, `__init__` and `_invoice.py` stay as read.
    Two `_` at the start of a line are no sign that it goes on from the line above, while one may be the rest
    of a name. The mark covers the whole word, border included; when recognition read that border over several
    rows, the mark also covers cells beside it in those rows.
  - Small type can also be read with the part after the `@` in pieces (`nadia@examp` `le.org`, #2921).
    While that part has no known ending, the next words of the line go on with it, up to eight, each at
    most 0.28 line heights away (a hyphen of its own at most 0.15). After a known ending only the rest of
    a longer one still joins: a country (`.co` `.uk`, `.co.` `uk`) or the letters that complete another
    known ending (`.co` `m`, `.in` `fo`). The pieces join only when they end
    in a known ending (`.com`, `.org`, `.de` and 76 more), so a host or a mention before ordinary
    words stays as read (`ask mei@laptop about it`). In small type a real space can be as narrow as a
    gap inside a word, so these keep the two apart: a word or a version between the host and a whole
    domain of three letters or more (`deploy@planet for studio.dev`), a common short word before any
    domain (`for go.dev`), an abbreviation (`e.g.`), and a full stop before a capital or before an ending
    that is a word (`first.` `it`). An address wholly in capitals may go on after its own full stop.
    Limits: an address in three pieces that looks like a host, a word and a domain (`nadia@har` `bor`
    `post.example`) stays as read, a host right before a domain name with only such a narrow space
    between them is joined, and pieces left of the `@` are not joined unless their boxes overlap or an
    underscore stands at the split.
  - An underscore can be read as a space (`agnes_wexley@…` as `agnes` and `wexley@…`, #2988). When an
    underscore ends or starts one of the two words, they join by the text, at most 0.2 line heights
    apart. When it is lost, the picture decides, for the word left of an address only: between the two
    there has to be a level stroke in the address's own color, 0.22 to 0.75 of the line's height long
    and at most 0.3 below the letters' feet, with nothing over or under its middle half. An underlined
    link, a border, a spelling line in another color or a letter of the next line is none.
  - The rows of a mail list all end at the same right edge, like wrapped text (#2964). A time at the
    end of a line (`14:56`, `2:56 PM`, `2:56 p.m.`) is never the start of an address that goes on in the
    next line. After a date, an English weekday or a number of up to four digits in a column of its own,
    the shared right edge doesn't join the lines. An address that wraps at one of its own marks
    (`jan` / `@example.com`) still joins there.
  - In a web server's log line, the status and size right after the request
    (`"GET / HTTP/1.1" 200 39653`) are not a phone number (#2955). They have to be two bare numbers
    on one line, close to the request, and the request has to show its method or its closing quote. The two read as
    one number (`20039653`), or together with the status of a nearby row, are no phone number either.
    When ten to twelve digits follow the status and size of a request in quotes
    (`"GET / HTTP/1.1" 200 39653 415 555 0143`), matching starts again after the size, so the phone number is
    covered to its end and the status and size stay readable (#2989). Those digits stand in one to five groups
    with single spaces between them, and every group after the first has at least two. An IP address, a date
    or a value with a unit after the number (`192.0.2.7`, `2026-12-23`, `120ms`) doesn't count. When fewer than
    ten digits are left after the size, as when the number's first group was read together with it
    (`200 39653415 555 0143`), matching still starts at the status. It does so too when the size has three
    digits and a group of four follows (`202 555 0143`, or `404 512 0415 555 0142`), because that can be a
    phone number itself.
  - Known limits of these rules (#1939):
    - A card number whose matched text has spaces (a wrap can join two words without one) with more
      than one short group, a one-digit group, or a
      two-digit first group (its last group aside) isn't recognised unless a card label precedes
      it or its gaps are too narrow for a space (#3240, #2921, above). Card numbers aren't printed that way; calendars and tables are.
    - A card whose grouping recognition shifted and that also has a gap wider than four characters
      inside it (`4111 111 11111 1111` with a wide gap) can be missed, even after a card label,
      since looser groupings across columns are what tables of numbers look like.
    - A phone number in a tiled window that lines up exactly with a `free -t` Total row beside it
      is taken for a count.
    - A cropped calendar row with a week number and the next month's first day
      (`05 29 30 31 01`) can be suggested as a phone; the same shape is a mobile number in pairs
      (`06 12 13 14 08`).
    - Eight two-digit groups with `ff:fe` in the middle (an EUI-64) are still covered as an IPv6
      address.
    - A garbled address (`219..31.175.7`) next to other numbers in `ss` output is no longer covered
      by chance as part of a phone number.
  - Categories: `email`, `phone` (international and national forms, at least 7 digits), `ip`
    (IPv4 and IPv6), `card` (13 to 19 digits with spaces or dashes, Luhn-valid, and ISO 13616 IBAN
    bank account numbers), `key`, `name` and
    `list`. Keys and tokens means these shapes, listed in the tool's help: AWS access key IDs;
    GitHub, GitLab, Slack and Stripe secret tokens; OpenAI, Anthropic, Google, Hugging Face, npm,
    PyPI, SendGrid, DigitalOcean, Shopify, Twilio, Mailgun, Square, Docker Hub, Grafana, Vault,
    Postman, New Relic, Linear, Atlassian and Sentry tokens (shapes as in gitleaks' default rules);
    passwords in connection strings; values of secret-named settings; webhook URLs and Telegram bot
    tokens; JWTs; PEM private-key blocks; unbroken hex or base64 runs of 32 characters or more,
    except digests beside a hash word; Discord bot tokens, age secret keys, Tailscale keys and kubeadm
    tokens; passwords in command-line flags and cookies; values beside or below a password, key or
    Wi-Fi label, in several languages; 2FA setup keys, recovery codes and numbered seed phrases; and QR
    codes holding a 2FA secret, a Wi-Fi password or a key. Other categories also cover decoded QR codes
    that match them, including contact codes under `email` or `phone` and SEPA payment codes under
    `card`. `name` and `list` are described below.
  - Speed (#1897): each segment is scanned once with one pattern of every prefix's head, and a
    prefix's own pattern runs only where its head occurs; the run search looks only as far as 256
    characters reach from each word and rules a window out from running counts before reading it.
    After each run it finds, the search goes on in the rest of the segment; whether that part is
    interface text, or holds a clock time beside a date, comes from running counts by word, so
    those checks don't read the rest of the line again for each run (#2112).
    A line of thousands of token-shaped words takes well under a second.
  - A word belongs to one match at most. Where kinds overlap the more specific wins, in the order
    key, email, card, ip, phone, name, list. A login inside an email address stays part of the
    email match. Where `name` or `list` would take a word that an earlier match already has,
    the hit keeps the words the earlier match left, so a name is not left bare because a
    neighbouring word was taken.
  - **Names and your own words (#1618).** `name` and `list` match literal text, not shapes, and
    words and names work on the same unfiltered candidates, lines and wrapped lines as the other
    kinds. Patterns see lines as described under Patterns.
    - **Where the name comes from.** `name` reads the account of the process that runs the editor
      (`putgd-ui --edit-image`): the login name from `getpwuid_r(getuid())`, and the real name
      from the text before the first comma of its GECOS field, split on spaces into parts. It
      does not read `$USER`, which `sudo -E` or a changed environment can make wrong. If the
      GECOS name is empty it asks AccountsService for `RealName` on the system bus, without
      starting the service, with 250 ms for each of two calls; any failure leaves the real name
      empty and the login still matches. The lookup runs on a thread of its own, once at a time for the
      whole process, and only when `name` is chosen, so it never waits on the interface thread
      (`getpwuid_r` retries with a buffer doubled up to 1 MiB when the entry is larger than
      expected, and a directory service can be slow). The other categories wait for it at most 1
      second. Without an answer by then they run on without `name`, the lookup goes on in the
      background, and the result says so: `nameUnchecked: true`, and the line "My username and
      name was not checked: the account lookup did not answer in time." A later run that starts
      while a lookup is still going waits for that one rather than starting another. Checked on
      2026-11-18: GECOS is filled on f44, d69, k72 and m74, and empty on aurora-amd, where
      AccountsService has no name either, so there only the login is matched. The editor keeps
      the lookup result in memory only and sends no separate account-name field to the matcher.
      The recognized text, which may contain the name, does go to the pattern child as a subject
      when the user has patterns. Nothing about the account is stored or logged.
    - **Where the list comes from.** `list` matches the saved words and patterns
      (`preferences.quickRedactTerms` and `preferences.quickRedactPatterns`, see
      [configuration](configuration.md)), plus the `terms` and `patterns` of one `redactText`
      command. The saved ones reach the editor in the bootstrap frame as `redactTerms` and
      `redactPatterns`, each sent only when it is not empty. An agent's own `terms` and `patterns`
      stay in that request. They are never written to a log or a diagnostics bundle (the bundle drops both
      keys wherever they appear, keeping only a count). The operation journal's copy of the settings
      snapshot holds them, as local state with the same trust as `config.json`.
    - **How a word or phrase is compared.** Both the entry and the recognized text go through
      NFKC, case folding and one apostrophe for curly and straight. Case folding is the default
      one, so `kır` and `kir` stay apart, plus `ß` and `ẞ` as `ss` (`Straße` matches `STRASSE`). Accents are stripped only from Latin, Greek and Cyrillic letters; in other
      scripts, such as an Indic vowel sign, a combining mark is a letter of its own and stays.
      Lengths and edges count Unicode code points, and a combining mark belongs to its word. Text
      is never compared with a regular expression, so `*`, `?` and brackets are only characters. An
      entry splits into parts at spaces, `-`, `_`, `.` and lower-to-upper case changes between its
      letters and digits, so `PatrickHudson` has the parts `patrick` and `hudson`, and `srv.data`
      also matches `srvdata`, `srv_data`, `srv-data` and `srv data`. Punctuation
      before the first letter or after the last stays part of the entry, so `.env` is not `env`
      and does not mark it; a space inside that edge punctuation is a join, so `# 42` matches
      `# 42` and `#42`. In the text the parts must come in order, joined by nothing, by up to
      two characters from space, `-`, `_` and `.`, or by a space, one of `-`, `_`, `.` and a
      space. A gap between two recognized words counts as a space, and a wrapped line joins
      where the wrap evidence above joins lines (a line that ends or starts with `-`, `_` or `.`,
      or a wrapped column). So `Patrick Hudson` matches `Patrick Hudson`, `patrick-hudson`,
      `patrick_hudson`, `patrick__hudson`, `PatrickHudson`, `Patrick - Hudson` and the part of
      `patrick.hudson@x.io` before the `@`, but not `Patrick -- Hudson` or `Patrick - - Hudson`.
      "Last, first" takes a comma with an optional space on either side.
      Every occurrence is found, overlapping ones too, and a word belongs to one match.
    - **Edges.** A term starts and ends at a word edge or beside a character that is not a letter
      or digit. `patrick` matches `/home/patrick/x`, `patrick@d69:~$`, `Patrick's` and
      `Patrick,`, but not `patricks` or `pattern`.
    - **Misreads.** A term with 6 letters or more also reads `I`, `l`, `1` and `|` as one
      character, `O` and `0` as one, and `rn` as `m`, on both sides. A shorter term must match
      exactly, since folding it hits ordinary words. There is no edit-distance matching outside a home
      folder's path (next item), so a misread beyond these folds is missed.
    - **Home folders (#3283).** What follows `/home/` or `/Users/` is a login, so there the user's own
      counts with one character changed, lost or added, and `rn` read as `m`: `/home/lvates/notes` for
      `lyates`. It also counts when the slash was read as a letter or `|` (`/homeMwillem`), or when the name
      was read in two words at most half a line height apart (`/home/kwhit` `lock`). In these two cases the rest
      has to be right. A login shorter than 4 characters is left out. A folder that differs from yours in one
      character (`/home/alec` beside `alex`) is covered too, though it may be somebody else's.
    - **A list entry matches only whole.** `Patrick Hudson` in the list does not match `Patrick`
      alone; the user adds `Patrick` as its own line for that.
    - **`name` knows which part is which.** It matches the whole real name as an entry would,
      "last, first" (`Hudson, Patrick`, with the first name only: a middle name is ignored), the
      first initial and the last name (`phudson`, `p.hudson`, `P. Hudson`, `p-hudson`), each part of
      3 characters or more on its own (`Patrick`, `Hudson`), and the login name. The login follows
      the same part rules as an entry, so a login `jane.doe` also matches `jane-doe` and
      `janedoe2`. A form made of one part needs 3 characters. A first name of one letter makes no
      initial form of its own, since the whole name covers it. The login and the initial-plus-last
      forms may end in up to 4 digits, so `phudson2` matches. The longest form is tried first, so
      a whole name is one match and not one per part.
    - **Never matched.** A part shorter than 3 characters on its own (`Li`, `Al`), though it
      still counts inside a whole-name match; a single initial; and, outside a home folder's path,
      anything that needs edit-distance fuzziness. With the name `Patrick Hudson`, `Patricks`, `pattern`, `pat` and
      `hudsonia` get no mark. `Hudson` in `Hudson Bay` does, since it is the user's surname.
    - **Patterns.** A pattern is ordinary PCRE2 search (`QRegularExpression`) with Unicode
      properties on. Case is as written, and `(?i)` turns it off, which is the usual regex
      expectation and unlike a word, which always ignores case. At run time the matcher puts
      `(*LIMIT_MATCH=10000)(*LIMIT_DEPTH=10000)` in front of it, which can stop a search but never
      change a match, and the child's kill supplies the wall-clock bound (below); the save-time
      check compiles the pattern as written. A pattern sees the OCR word text as shown, with no
      NFKC, digit or case folding (those are for words and names only). Its subjects are each
      visual line on its own, its words joined by one space, and each pair of consecutive visual
      lines in reading order joined with `\n`. A pair's hit counts only if its matched span
      includes the joining newline; a hit inside one line is found in that line, once. A use of
      the break that is not part of the match, such as `foo(?=\nbar)`, matches the pair but adds no
      mark. So `quick\sredact` matches across a
      wrapped line, a literal space does not, and nothing spans three lines. A line in which
      recognition split a dotted name is one more subject, and so is one with a likely misreading: the next two items describe them. Each subject is
      searched once, from its start, as global matching does. Examples: `\bJIRA-\d+\b` and
      `(?i)\b[a-z0-9-]+\.corp\.example\b`. A hit marks every word box it touches. An empty hit
      marks nothing. A pattern that matches everything (`.+`) is allowed, and the result says
      how many marks it added.
    - **A name split at a dot (#2941).** PaddleOCR can read `node17.corp.invalid` as
      `node17.corp. invalid`, most often in a monospaced font: 44 of 1,452 made-up hostnames in 11
      fonts from 11 to 24 px. Each line with such a gap is also a subject with its gaps closed. A gap
      counts when it is at most 0.32 line heights wide (the widest false one measured was 0.29) and a
      small letter or a digit follows the dot, so "Done. Next" is never joined. Tesseract leaves wider gaps.
      Between two words of three characters or more with equally wide letters (within 7 %), as in a monospaced
      font, a gap also counts when it is at most 0.7 of a letter and half a line height wide; a real space there
      takes a whole letter or more. A real space in a
      proportional font can be as narrow, so width alone doesn't decide. A hit in a closed line counts
      only if it crosses a closed gap. At each gap it crosses, one of these has to hold:
      - the text before the gap is a longer name already (`node17.corp.`), and not only a version
        number;
      - the text after it is one (`.wayne.example`, `lab.example.org`);
      - the name is split again at its next dot (`node17. corp .invalid`);
      - the pattern itself contains the whole word on one side (`printer\.lan`). Letters of its
        syntax, such as a group's name or `[[:lower:]]`, don't count, and neither do words it must not
        match.

      So a pattern for any dotted name doesn't cover "ok. thanks". Hits that reach no closed gap are
      left out in the pattern child, so they don't count toward its limit of 200,000 a pattern. Closed lines
      come first, so a name found whole is one mark. With a pattern for each name, 1,298 of the 1,452
      names were covered whole before and 1,342 after. The rest were misread or had lost the space
      beside the name. A pattern that contains an ordinary word can still join a sentence end in
      narrow type: `\.service` covers "validation. service". List words and the account's name already
      allow a space and a dot between their parts. A shell prompt with a split host or login
      (`user@node17.corp. invalid:~$`) is joined the same way before the login is looked for. Copy
      text still copies the space.
    - **A host or number read wrong (#3230).** A pattern is typed for the text as it is, so one misread
      character hides its match: `nodeI7.corp.invalid` for `node17.corp.invalid`. Two more kinds of
      subject are made of a visual line, each from the line as shown:
      - with every `l` and `I` beside a digit as `1`, and every `O` beside a digit as `0`. An `@` stays, since
        `urllib3@21.1.1` would become a host.
      - for each pattern, with a space at most 0.6 line heights wide as a dot, only between two words that have a
        literal dot (`\.` or `[.]`) between them in the pattern (`lab-3.office invalid` for
        `lab-[0-9]+\.office\.invalid`), or between a label with a digit or a hyphen and two such words
        (`web34 intra.test`). So "welcome to corp.example" keeps its "to", and `\.(?:dev|test)` makes no
        host of "dev test". The words may be choices, as in `corp\.(?:invalid|test)`. These lines together
        hold at most as much text as the lines and line pairs as shown, or 100,000 characters if that is
        more; the later patterns do without them after that.

      A hit counts only if it holds a character that was put back; every other match comes from the line as
      shown. The two do not combine, neither with each other nor with a closed gap or a pair of lines, so
      `nodeI7.corp invalid` is missed. Other misread letters still hide a match.
    - **Limits and the save-time check.** Up to 200 words and up to 50 patterns. A word is 1 to
      100 code points after trimming. A pattern is up to 500 code points as written: it is not
      trimmed when it runs, so its spaces can matter, and trimming only decides whether it is
      blank. A word or pattern may not hold a line feed, a carriage return, U+2028 or U+2029.
      Trimming is exactly Qt's (`QChar::isSpace`), so U+001C to U+001F are kept. A word needs a
      letter or digit. A pattern must not be blank, must compile, and must not match empty text.
      That is all: the shape of a pattern is not judged, so `(*` verbs, `\C`, lookarounds, back
      references and nested repeats are allowed. All of it is checked when the setting is saved
      and when an agent sends it, with the same rules in Settings, the editor and the MCP helper
      (a shared table in `tests/fixtures/text/redact-validation.json`). The MCP helper checks the
      line break, trim, length and letter rules and leaves compiling and the empty-match test to
      the editor, whose answer is authoritative. The schemas keep only the line-break rule, a
      minimum length of 1, and 500 characters for a pattern; they have no length cap for a word.
    - **The pattern child.** Nothing bounds a regular expression's time inside a process, so user
      patterns run in a child, `putgd-ui --match-patterns`, started only when there are patterns,
      and the editor kills it at the deadline (2 s by default, counted from the start of the
      matching worker, which includes the account lookup's wait). The editor is already
      `putgd-ui`, so no new binary or package change is needed. The child gets the subject
      texts, the offsets of the line breaks in the pair subjects, of the closed gaps in the closed lines
      and of the characters put back in the repaired lines, and the patterns as JSON on stdin and
      writes one line per pattern as each ends: the pattern's index, whether it finished, and
      (subject, start, length) ranges. Word ownership and the one-match-per-word rule stay in
      the editor. Patterns that finished, the saved words and every other category still land. A
      pattern the child did not finish, that did not compile, or that stopped on PCRE2's own
      match or depth limits (`(a+)+$` stops in about 1 ms, before the deadline, so the next
      pattern still runs) is named as skipped: "Pattern 3 didn't finish and was skipped." (the
      first pattern is number 1). The result never says the page was fully checked. A missing
      `putgd-ui` skips only the patterns.
    - **Confinement of the child.** Before it reads its input from stdin it has no new
      privileges and is not dumpable, `RLIMIT_FSIZE` 0 (no file it can write), 16 file
      descriptors, no core dump and a 30 s CPU limit, and a best-effort Landlock ruleset denies
      all file access (an older kernel keeps the other limits). Descriptors above 2 are marked
      close-on-exec where the kernel has `close_range`. Its environment is replaced, not
      inherited: it holds only `LC_ALL=C.UTF-8`. It never logs, and the text crosses only the
      pipe. It dies with the editor (`PR_SET_PDEATHSIG`).
    - **Timing.** Measured on m74 (i5-6500T, Qt 6.4.2, Debug build): starting the child takes
      about 20 to 30 ms (the slowest of five runs 30 to 40 ms with one pattern, against 10 ms
      without patterns), and killing it at the deadline about 10 ms to kill and reap. The matcher
      answers within its budget plus 1 second: the editor takes the worker's answer when the
      worker ends, or at that moment, whichever is first, with what it had by then. Applying
      the marks then waits separately for an active drag (see Applying the marks).
      `(?:(?=.*+)){3000}\w{12}`, `(?:(?=.*+).)+\d` and `(a+)+$` on a long line were killed or
      stopped and named, and the email, the word and the `JIRA-\d` pattern before them still
      landed.
    - **Exit.** Closing the editor kills the child: `QApplication`'s destructor (a post routine)
      cancels every worker and waits at most 1 second, then lets a stuck worker end on its own.
      A worker reads the cancel every 50 ms while the child runs and kills it, and while it
      waits for the account lookup. The lookup is told the process is exiting after the password
      entry and before the AccountsService call, so a lookup that gets that far never contacts
      the system bus; one stuck in the directory service is left behind. Measured with the child
      running: a wait of 6 ms; with the lookup stuck past the limit, the process ends 960 ms
      after quitting.
    - **Geometry.** A hit marks the whole word box it touches, as every kind does.
      `/home/patrick/project` is covered entirely, not only `patrick`. A sub-box estimated from
      character counts could leave part of a name visible in a proportional font, so none is made.
    - **No list saved.** "My redaction list" is disabled in the menu with the tooltip "Add words
      or patterns in Settings → Text & redaction → My redaction list" when the saved words and patterns are
      both empty. A `redactText` whose `categories` is `list` alone with nothing to match (no
      saved list, no `terms`, no `patterns`) answers `created: []` and `counts: {list: 0}`
      at once, without starting recognition, so it cannot fail for lack of a recognizer. The
      result line says "Your redaction list is empty. Add words in Settings → Text & redaction → My
      redaction list." With other categories chosen, recognition runs as usual.
  - A match becomes Redact marks over its word boxes, one box per line (or per run of a line, below), padded by a quarter of the
    line height above and below and by one and a half characters on each side, clamped to the
    image. A line's matched words are taken left to right, and a new box starts where the gap from
    the right edge of the run so far is more than three times the median height of the line's
    matched words, as between two windows side by side or the columns of a table. Each run gets its
    own box, as tall as the line's, with the usual margins. The shortening towards a neighbouring
    word described below applies only on a side that doesn't face another run: a box there can
    stop short of a matched glyph, so that margin stays whole and can reach into a label beside
    the column, or into the gap when a recognized box runs wide. The runs get separate boxes, though
    their margins, sized from the edge words, can still cover a narrow gap (#1846). Matching is unchanged: when a line already forms one key
    match, as `Card 4111 1111 1111 1111 Card 5555 5555 5555 4444` does (test card numbers of
    repeated digits), its box covers the labels between the numbers, such as "Card", and a
    misread number stays covered as long as it is part of that key match. A character's width comes from the edge word's own box, not from the line's span with
    its spaces. Recognition boxes can stop a whole glyph short, which the side padding covers.
    Towards the nearest other recognized word on the same line, when the padding plus one
    character could reach it, the padding ends at the far side of the blank space before that
    word, leaving the space's last column uncovered, so the word stays readable (#1838). The
    space can only shorten the padding. Boxes can be off by about a glyph either way, so the
    space is found in the pixels of every row the mark covers, up to a character past the
    neighbour's box edge. A column is blank when every pixel in it is within 8% of the text's
    contrast of the background (4 to 24 levels in any colour channel). The background is the
    median colour of the line spacing above and below the mark. The neighbour's box edge counts
    only where ink starts right after a blank column within a pixel of it, and that blank is at
    least as wide as the next one after the ink, because a word space is usually wider than a
    gap between glyphs. Otherwise the mark goes past what lies at that edge and the ink after
    it, to the next blank run. This is a heuristic: it keeps matched glyphs covered on the
    measured fonts and sizes. A matched glyph outside its recognized box can still show when the
    gap before it is wider than the space after it. The whole padding stays in five cases: there
    is no blank run in reach; there is no line spacing to sample (a mark as tall as the image);
    more than a quarter of the line-spacing pixels differ from the background by over 24 levels;
    any pixel looked at is not fully opaque; or the image ends before the matched box's edge. A
    covered neighbour is better than a matched glyph showing. A cover can take the last letter of
    a short word right before a match, as the "t" of "at" before an address, when that word's box
    ends inside the letter: from the pixels alone it looks the same as a neighbour's box that
    starts on a matched glyph (#1849). A neighbouring word joined to the match by dropped punctuation
    is covered with it (#1854): `jane` and `doe@example.com`, read from `jane.doe@example.com` with
    the dot left out and a word space's gap between the boxes. Quick redact checks the nearest
    unmatched word on that side of the row whose box lies wholly beyond the words covered so far and
    that the padding plus one character could reach. It is joined when,
    between the two boxes, there is a separate piece of ink: pixels connected edge to edge that stay
    strictly between the two boxes' columns and are at most half the row's height, such as a dot,
    comma, hyphen or underscore. The pieces are looked for at half and at a quarter of the text's
    contrast; at half, a piece needs at least two pixels. No blank run from the matched ink to the
    word's box may be wider than a quarter of the edge word's average character width (rounded
    down, at least one pixel), where a word space would be. The background is found as for the
    padding above, and nothing is joined without the picture or where those background checks fail.
    The check repeats from each word it joins, and the padding then goes on from the last one. It
    never applies on a side that faces another run, and it only adds to a mark, which grows to take
    in each joined word's whole box. A dot of a single pixel at half contrast is missed when, at a
    quarter, its fainter edge links it to ink that reaches either box's columns; with no other piece
    that qualifies, the word is not joined, though the padding can still reach part of it. A mark never shrinks inside the
    matched words' own boxes. A mark can also take in an ordinary word joined to a token, such
    as a label with digits ("sha256"), or the rest of a PEM BEGIN or END line. A prefixed token of a
    kind whose length varies (JSON web tokens, Slack `xox…` and `xapp-`, Stripe API keys, GitLab
    tokens) takes the token pieces of its run (the adjacent words that count as token pieces under the
    key rules above, misread characters and quotes allowed as described there, measured in their
    text joined without spaces) that start within half again
    its usual length of the first piece it matched, and anything further its prefix pattern's body
    ran through. A kind with
    one length (an AWS key ID, a classic GitHub token, a fine-grained `github_pat_` token, a
    Stripe `whsec_` secret) ends at that length counted from its prefix: it takes the pieces of
    its run that start before the length is reached, and a piece of one or two characters just past it, which a
    doubled character leaves. Words after that are treated like any words at the end of a run of
    token pieces: a run of ordinary words at the end (under 12 letters or digits, no digit, no
    capital after the first letter, as "was leaked today") is left out, and the rest stay covered
    (#1839). A token that runs to the end of its line goes on
    over each following line that starts with the rest of it (a JWT soft-wrapped in an editor),
    but only where a wrap leaves one (#1856, #1859). The position check uses both lines' boxes;
    the checks on what the remainder holds look at the next line's first run of token pieces, the
    run that would continue the token, not the rest of that line:
    - The next line sits right below: its top is below the top of the line above by at most three
      times the taller of the two lines' boxes (recognized boxes are shorter than the line pitch).
      It starts no further right than the line above, plus four and a half characters for an
      editor's wrap indent; a character's width is the line above's word-box widths over its
      characters, so the gaps between its words don't count. Nothing limits how far left it
      starts. A line far down the page, or in a column to the right, is not taken.
    - A prefixed kind of bounded length (an AWS key ID, a GitHub, GitLab, Slack or Stripe token)
      takes remainders only while the token's run, counted from its prefix, plus every remainder
      taken stays within half again its usual length. A JSON web token has no such bound. Each
      remainder also stays within the token's own run's length plus two, as before.
    - The run is not taken when it holds a card number or an email address as the card and email
      rules read them (for an address, with a dot recognition lost restored, but without the
      gap-based joins of split addresses or the message-header checks of the email kind; for a
      card, the card pattern, including a diff's `-` at the start of a word before three digits or more,
      with the basic card check: 13 to 19 digits, Luhn, no ISBN, not all zeros, without the
      grouping and counted-row checks of the card kind), or a prefixed
      token. This only stops the token taking that line: the card rule decides on its own whether
      the line is a card (a counted row such as `4110 4111 4112 4113` without a label is not one).
      Finding an address or a prefixed token there likewise stops the token taking that run; what
      covers it is left to the kinds chosen. A hex or base64 run there has no prefix and can be taken. One
      exception is a heuristic for a JWT wrapped just after one of its dots: when the part taken
      so far ends with a dot (or a comma read for one), a JWT-shaped match on the next line, such
      as an `eyJ` payload, is taken as the same token's next part.
    - Card lines that recognition reads as one unprefixed match (a hex, base64 or repeated-character
      run), as `Card 4111 1111 1111 1111 Card 5555 5555 5555 4444` can be, follow by another rule:
      when the match holds a valid card and the text after its last card is not itself a hex or
      base64 run, the next line's run is taken only when it holds 13 digits or more (after the card
      rule's digit misreadings, Luhn not checked), so a misread card number below stays covered
      and a line such as `SIGNING_HEX =` stays out. When that text after the last card is a hex
      fragment (after any opening quote, read with the usual hex misreadings), a remainder of
      ASCII hex digits with at least one digit, followed by any number of closing quotes,
      brackets or separators, is taken too.
    The short closing-quote tail below (#1850) is checked before all of these but the first, and
    ends the follow.
    A remainder of 8 characters or more counts by its shape; a shorter one (3 to 7 characters)
    counts only as a single recognized word with a digit, no run of four lowercase letters, and
    a closing quote, bracket or separator at its end, so `08edc"` is taken and a bare `08edc` is
    not (#1820). When the token's words leave a quote open (`"6311…343`), the next line's first
    recognized word is the token's tail too when it is 1 to 7 ASCII letters, digits or `+/=_-`, then
    a closing quote, then only `)`, `]`, `}`, `;` or `,`: letters alone included, as in `edc"`,
    `edc",` or `edc”` (recognition often reads the closing quote curly). A quote is open when its
    family appears an odd number of times in the token's words, the first such family counting:
    straight and curly double quotes, then straight and curly single quotes with the prime, then
    the backtick. The quote is the evidence, so a word such as `add` under a digest with no open
    quote is not taken (#1850).
    Recall wins over that precision. One invocation is one undo step. The result says "Added 3
    suggested redactions" or "No matches found. Check the image manually.", with a line for each
    skipped pattern. When recognition or matching stopped at its limit, it says "No matches found in
    the part that was checked." in place of the second, and always adds "Quick redact stopped before
    checking every line. Check the whole picture by hand." (#2880). It doesn't give a reason: a large
    picture full of small text can run out of time, and so can an ordinary one on a slow or busy
    computer. PaddleOCR reads from the top, so the lines it left out are the last ones, but the search
    for codes and the matching stop at limits of their own. There is no "safe" verdict and no upload
    confirmation.
  - **Each mark remembers why it was added.** A mark Quick redact adds carries its category
    (`name`, `list`, `email`, and so on), never the recognized text, and the box it was suggested
    at. Moving or resizing it keeps both. A selected suggested mark shows "Suggested: My username
    and name" (or the label of its category) in the Redact panel, and `editor.inspect` shows
    `suggested` on the shape. A mark drawn by hand, or added with `editor.apply add`, has no such
    field, and `update` keeps it.
  - **Applying the marks.** Starting Quick redact while a mark is being dragged answers
    `editor_busy` at once. If the matcher's result lands while a drag is in progress, the marks
    wait for the drag to end and then join the document as an undo step of their own, so Undo
    removes the suggestions and the drag separately. The wait is up to 20 seconds counted from the
    start of Quick redact (the longest recognition deadline). If the drag is still active then,
    the command returns `editor_busy` ("A mark was still being dragged while Quick redact
    waited"), says "A mark was still being dragged, so nothing was added. Try again." and adds
    nothing. Staleness uses a counter that rises with every Redact mark or crop change, so a
    change that was then undone is still a change, and the result adds nothing (`edit_stale`).
    Switching tools, or a middle-button or space pan, while a mark is being drawn, moved or
    resized abandons that drag and its document gesture together, and the half-drawn mark is
    dropped. While a pointer gesture is open, a document-changing agent command answers
    `editor_busy` and changes nothing: every `editor.apply` op (`add`, `update`, `remove`,
    `crop`, `resetCrop`, `undo`, `redo` and `redactText`) and the editing and selection
    `editor.view` actions (`removeMark`, `removeSuggestions`, `place`, `geometry`, `applyCrop`,
    `blurStyle`, `stepNumber`, and selection changes). Views that change nothing still answer.
  - **Deleting a suggestion.** Deleting a suggested mark, with the Select tool and Delete or
    `remove {shapeId}`, records the category and the unpadded box of the recognized words it was
    built from in the document's history. Running Quick redact again on the same edit does not
    add a mark of the same category whose unpadded box overlaps that one by at least half of
    their union, since a later run reads the page with the other marks blacked out and its
    boxes move a few pixels. A different category, or an OCR box that differs enough, can give a
    new mark. Two neighbouring one-character words are not taken for one suggestion. Undoing the
    delete forgets it. It is kept in memory only, for that edit, and `counts` counts only matches
    that added a mark.
  - **Remove suggestions** removes every suggested mark that is still there as one undo step, and
    leaves marks drawn by hand alone. Agents have it as `editor.view` `removeSuggestions`, which
    answers `edit_shape_missing` when there are none and `editor_busy` mid-drag. It is off when there are none, and it does not record
    anything as deleted. It says "Removed 3 suggested redactions". Removing a mark gives its
    pixels back to the export through the same redaction path as any other mark.
  - Choosing a category with no result for the current revision starts recognition and waits for
    it, or joins the job already running, under that job's deadline. If a Redact mark or the crop
    changes while it waits, or while the matcher runs afterwards, it ends with `edit_stale` and
    adds nothing.
  - A match is a suggestion. Redact is what removes pixels. If the edit was already submitted or
    discarded when it finishes, it adds nothing, says "Quick redact added nothing: the edit was
    already submitted." and returns `editor_finalizing`.
  - Known limit: recognition damage that matching cannot repair. A 16-digit card number of repeated
    digits, such as `9999990000000006` at 13 px in a monospaced dark font, is counted wrong by
    Tesseract at every scale tried. A card number read with one digit too many fails the Luhn check. Only
    a number printed in groups whose extra digit repeats the one beside it is repaired (#3028, above):
    dropping any digit would make almost any number pass.
  - Measured through the real editor and helper on k72 (Tesseract 5.5.0, offscreen, not a desktop):
    all 17 items on each of the 24 synthetic pages and 30 of 30 on the hashes page were covered, the
    two clean pages got no mark, and a held-out set (12, 13, 16 and 24 px, 16 pages) covered 303 of 304
    items with 2 extra marks. Quick redact still suggests only. The key and token shapes rest on
    measured thresholds with real but not wide margins, and should stay behind that line.

## Checking captures before uploading

[#1804](https://github.com/putgd/put.gd-desktop/issues/1804) adds **Check captures for
sensitive text before uploading** to Settings → Text & redaction → Sensitive text, with the kinds it looks
for. It is off by default. With it on, put.gd recognizes the text of an image that is about to upload.
Kinds set to `redact` are covered automatically. It asks when `warn` matches are left, or when the
check couldn't finish. An image with nothing found uploads as it does with the option off, with the
check's time added. Automatic covering acts only on what recognition detected, and recognition can
miss text.

The feature adds no confirmation step before an ordinary upload. An explicit upload is consent. The
panel is a targeted warning that the user turns on, and it opens only for a finding or a check that
couldn't finish. Don't extend it into a general "are you sure?".

| Part | Rule |
| --- | --- |
| Setting | `preferences.sensitiveTextCheck` `{enabled, kinds}`, see [configuration](configuration.md). The kinds are Quick redact's categories: `card`, `key`, `list`, `email`, `phone`, `ip`, `name`. Each is `off`, `warn` or `redact` ([#1820](https://github.com/putgd/put.gd-desktop/issues/1820)). The default is `card`, `key` and `list` on `warn`. #1804's `categories` list still reads, each listed kind as `warn`. Settings' **Apply to all kinds** is a shortcut that sets all seven; "redact everything" is every kind on `redact`, not a separate mode. Email addresses, phone numbers, IP addresses and the user's own name appear on most ordinary chat and terminal screenshots, so they are offered but off by default. `list` matches nothing until the user saves words or patterns. Settings won't turn the option on while text recognition is unavailable |
| What is checked | Only uploads: an action whose output is a destination. Region, window, monitor, desktop, Repeat last region and scrolling captures; the clipboard action with an image, or with copied files; and the file manager's **Upload with put.gd**. Among files, those whose signature is PNG or JPEG are checked, one after another, including files expanded from a folder when folders upload file by file. The contents of a folder uploaded as a .zip are not checked |
| Not checked | Capture region & edit (the user reviews that image before Upload), recordings, files that are not PNG or JPEG, a folder's .zip, clipboard text, diagnostics packages, captures going only to the local archive, and retries. A retry, including one after a failed upload, sends the stored artifact without checking it again. A new capture or file selection is checked |
| Where it runs | In the editor helper, `putgd-ui --edit-image`, in check mode. The resident stages the image as it does for Edit & upload, and keeps its own copy for the upload. The helper runs the editor's recognition (`putgd-ocr`) and Quick redact, including the account name lookup and the pattern child, on a document it does not show. No editor or matching code is in the resident. Recognition, its deadline, its limits and its confinement are exactly the editor's |
| One at a time | Checks run one after another. A capture that needs a check, taken while a prompt is open, waits in the `checking` phase. So does every file-manager or clipboard file selection, because which of its files are PNG or JPEG is read only when its turn comes; a selection with none then goes on unchecked. Other captures go on as usual |
| Nothing found | The helper ends at once, and the capture goes to the upload queue unchanged: same format, name, copy and history |
| With capture style | The check reads the capture as it was taken, never a backdrop. A covered or unchanged capture is then styled like any capture ([capture style](capture-style.md#captures-the-image-job-style-task)); the original kept with Keep a local copy is the one from before covering. After Redact and upload, the editor opens with the style on and its export is not styled again |
| Overlaps | `redact` kinds are matched first, together, then each `warn` kind alone, on the same recognized words, so no `warn` kind's match hides another's. A word both find is covered. A `warn` match whose words the covers took entirely asks nothing; one they took only part of still asks. A QR code covered by a `redact` kind asks nothing for `warn` kinds either, and any remaining matched QR code goes to the first `warn` kind, in specificity order, that matches it. With no `redact` kind, matching is #1804's single pass |
| Only `redact` kinds found | The helper's Quick redact marks for those kinds are the covers. It exports the document as a sanitized PNG and hands it off as an edit's PNG, with a `covered` count per kind and no prompt. The operation uploads that PNG, and `sensitive` holds `{found: {}, covered: {card: 1}, complete: true}`. The notification adds "Covered 1 card number." |
| Found | `warn` kinds found: the operation's phase becomes `sensitive_text_found`, and its `sensitive` member holds `{found: {key: 1}, covered: {card: 1}, complete: true, prompt: 1}`, kinds and counts only. `found` lists the `warn` kinds left to decide; `covered` the `redact` kinds already covered. A person sees the panel. An agent decides with `operation.decide` |
| Couldn't finish | Checking that couldn't finish asks too, and never passes silently. That covers: recognition failing or timing out; a result cut at its time or size limit (second reads never cause this); an image over 24 megapixels; an image the helper can't decode; text recognition being unavailable (including explicit PaddleOCR without ONNX Runtime or a usable bundled or downloaded model); a pattern from the list that didn't finish; an account lookup that didn't answer; matching cut at its deadline; and a language chosen in Settings with no data installed or not covered by PaddleOCR's `PP-OCRv6 Tiny` pack (including an uncovered desktop locale in Automatic mode when PaddleOCR is selected). `sensitive` then has `complete: false` and a `reason`: `recognition_failed`, `truncated`, `too_large`, `unavailable`, `patterns_skipped`, `name_unchecked`, `matching_unfinished`, `language_missing`, or for PaddleOCR's model `model_missing`, `model_outdated`, `model_corrupt` or `model_unsafe`. It also lists whatever was found. This holds with every kind on `redact`: what was found is covered first and the panel opens, focused on **Redact and upload** when a `warn` kind was found (`sensitive.found` not empty) and on **Cancel** otherwise; in report mode an unanswered decision times out to Cancel. **Upload anyway** then keeps the covers |
| No decision possible | A check that fails before it can find anything or ask uploads nothing. That happens when the image can't be staged (over the staging size limit, or a failed disk write), or when the helper is missing, crashes or gives no result within 40 seconds of starting. With **Keep a local copy** on, put.gd then tries to save the capture locally, as Cancel does, and its History item says "Not uploaded: put.gd couldn't check it for sensitive text."; if that save fails too (a full disk), the operation fails. Otherwise the operation fails with `sensitive_check_failed`, whose `details.cause` names what failed. If the helper fails after **Open in editor** opened the editor, the operation also fails with `sensitive_check_failed`, `details.cause` holding the editor's error, and there is no local-copy fallback |
| Covered export fails | When the helper can't export or stage the covered PNG (an encoding failure, an image over the output limit, a failed disk write), including after **Upload anyway** or **Redact and upload**, the original is never sent in its place: the operation ends as under "No decision possible", saved locally as the original with **Keep a local copy** on, otherwise failed with `sensitive_check_failed` |
| Local copy | Only a covered upload, with no prompt, after **Upload anyway** or after **Redact and upload**, keeps two copies. With **Keep a local copy** on, its History item and archive copy are the covered PNG. The original is saved to the archive too, beside it, with `-original` added to its name, and `sensitive.original` holds `{status, paths}`. It goes straight to the archive, outside the artifact store and its Waiting uploads budget, and is never uploaded. For a file-manager selection, the original is the user's file, copied only while its device, inode, size and modification time still match the check; a changed file isn't copied. A change in the moment between that comparison and the copy is not caught, and affects only the local copy. A failed save of the original is logged, `status` is `failed`, the notification adds "The original before covering couldn't be saved locally.", and the upload goes on |
| File selections | Each file is checked and covered on its own. A covered file uploads as its covered PNG (named after the file, with `.png`), staged privately under the resident's `covered/` directory until its upload has copied it, then removed. A file still on `warn` asks as before |
| Files that change | A file-manager upload is checked, then copied from its path for the upload. put.gd records each checked file's device, inode, size and modification time when it checks it, and compares them again just before the files are copied into put.gd's artifact store for the upload. A file covered at check time (automatically, after **Upload anyway** with covers, or with **Redact and upload**) is not compared: its covered PNG, made at check time, is what uploads, and a change to the file only keeps its optional local original from being saved. A file chosen more than once is compared if any of its places still uploads the file itself, whatever another place chose; if it changed between two of its checks, that comparison fails. If any other checked file differs, the whole upload fails with `sensitive_check_failed` (`details.cause` `file_changed`), and nothing is uploaded or archived. A change in the moment between that comparison and the copy is not caught |

### The prompt

The prompt is put.gd's own frameless panel, drawn by the helper from the theme tokens: the raised
surface, a strong border, a gold accent edge, the `alert` glyph and the `putgd::Ui` roles. It has no
desktop title bar or frame, and it moves by dragging its body, through the desktop's own move. It is an
ordinary window: it opens raised and focused, and another window can cover it. On Wayland a window
can't ask to stay on top, and put.gd keeps it an ordinary window everywhere rather than an overlay that
can't be moved. While a capture waits, the tray and History say "Waiting for your decision", and a click
on the tray icon brings the panel back instead of opening History, where the tray host sends put.gd the
click. Ubuntu's AppIndicator tray opens put.gd's menu on a click instead. The tray menu's **Open
put.gd** still opens History. On every desktop put.gd also sends one notification for each prompt a
person is shown, "A capture is waiting for your decision", while notifications are on ([#1829](https://github.com/putgd/put.gd-desktop/issues/1829)).
It has **Show**, which brings the panel back, where the desktop's notifications support buttons. Where Qt
shows a tray balloon instead (no notification server, on the Qt tray), clicking it does the same. During a scrolling capture the
notification waits until the capture ends, and goes out then only if the prompt still waits. Its size is fixed, so tiling compositors (Hyprland, Budgie's labwc)
float it. Where the desktop lets a window choose (X11), it opens centred on the screen with the pointer.
Its four buttons sit in one row, **Cancel** and **Open in editor** on the left, **Upload anyway** and
**Redact and upload** on the right ([#1898](https://github.com/putgd/put.gd-desktop/issues/1898)). Where that row is wider than 90% of the screen (large text on a
small display), **Upload anyway** and **Redact and upload** move to a second row under the other two;
where even a pair doesn't fit, each button takes a row of its own, **Redact and upload** last. The panel
is never wider than that 90%: the preview shrinks to fit, and a long file or destination name is
shortened in the middle.
Focus starts on **Redact and upload**, or on **Cancel** when it isn't offered.

- The title is "Sensitive text found", or "Couldn't finish checking this capture". The body
  names what was found by kind and count: "This capture shows a card number and a key or token. It
  hasn't been uploaded." It never shows the text, except as pixels in the preview.
- A preview shows the image with every suggested Redact and automatic cover applied, when the helper could decode it.
  Then come "Check the image before uploading. Detection can miss text." and the destination.
- **Redact and upload** (the default button) keeps every suggestion, the `warn` kinds found and the
  automatic covers, exactly as the preview shows them. The helper exports and hands off that PNG as an
  automatic cover does, marked as redacted, with no editor step. The resident accepts it only when its
  `covered` counts equal the prompt's `covered` plus its `found`; the operation records them in
  `sensitive.covered`; once every check finished and the upload completed, the notification says
  "Covered …", and **Keep a local copy** keeps the original. It is offered when a `warn` kind was found
  (`sensitive.found` not empty), for each file of a selection too. A check that couldn't finish and found
  only automatic covers, or nothing, doesn't offer it.
- **Not sensitive** is a quiet button on the "Check the image before uploading. Detection can
  miss text." line. It is offered when the check found or covered something on an image it could
  read. It saves a [false-alarm report](diagnostics.md#false-alarm-reports) and shows one line
  under it: "Saving a report for diagnostics…", then "Report saved for diagnostics." (the button
  goes away) or "Couldn't save the report. <why>" (the button works again). The panel stays open
  with its existing choices, and nothing uploads or changes. There is no dialog, and one report per
  prompt. The editor that **Open in editor** opens shows the same button next to **Quick redact**
  in the Redact tool's panel, with the same line. Its report uses what the check found and the
  covered image as the check left it, not later edits. A check that finished and found only kinds
  set to **Redact automatically** uploads with no panel, so no report can be made for it. A check
  that couldn't finish opens the panel even then, and offers **Not sensitive** when it covered
  something. Ordinary Capture region & edit, recordings and Quick redact you run yourself in the
  editor are not covered.
- **Open in editor** opens the editor on the same document, with the
  suggested marks already placed and the Redact tool chosen. Nothing is recognized a second time.
  From there it is an ordinary edit: its Upload sends the edited PNG, and its Cancel stores and uploads
  nothing. It gets Edit & upload's upload choices too (#2407): the warning with the size and the
  limit, **Upload to … instead** and the **Upload to** switcher, a file-manager image included,
  and a choice that can no longer be used keeps the edit on this computer
  ([destination limits](image-editor.md#destination-limits-before-upload)). It is offered for one decodable image within the editor's 24 megapixels. It is not offered
  for an image too large to edit, one the helper couldn't decode, or a selection of several files.
- **Upload anyway** uploads the capture without covering the `warn` kinds. When `redact` kinds were covered, it keeps those covers: the helper takes off the `warn` suggestions, exports and hands off the covered PNG. Otherwise it uploads the original.
- The body adds "put.gd already covered a card number." when `redact` kinds were covered, and the preview shows those covers with the `warn` suggestions.
- **Cancel**, Escape or closing the panel uploads nothing. With **Keep a local copy** on, the capture is
  saved to the archive and History as a local item. Otherwise nothing is kept.
- For a file-manager selection, the panel names the file ("File 2 of 3: receipt.png", counted among
  the PNG and JPEG files of the selection) and offers **Redact and upload**, **Upload anyway** and
  **Cancel**, without **Open in editor**. Redact and upload covers that file; Upload anyway keeps its
  automatic covers and leaves the `warn` suggestions off. Either goes on checking the rest, which can ask
  again. Cancel uploads none of the files. A file chosen twice is checked at each place, and a place that
  asks keeps its own answer. If it changed between those
  two checks and a place stays uncovered, the upload fails as a changed file (`file_changed`). A selection
  of one decodable image within 24 megapixels offers all four; one that is too large or couldn't be
  read offers only Upload anyway and Cancel.

### Agents

`action.invoke` and `upload.files` take `sensitiveText`: `prompt` or `report`. The tray, hotkeys,
the main window and the file manager's menu entry (which names its installation) ask a person, with
`prompt`. Any other request defaults to `report`, which covers `putgd-cli`, MCP and scripts. In report
mode no panel opens: the operation waits in `sensitive_text_found` for `operation.decide {id, choice,
prompt?}`, where `choice` is `redact_upload`, `edit`, `upload` or `cancel` (MCP `decide_upload`). The earlier
`redact` is refused with `invalid_request`. The same method also
settles a panel that a person is looking at.

- **Waiting.** Each prompt waits up to 5 minutes in report mode, then is taken as Cancel. With **Keep a
  local copy** on, put.gd saves the capture locally: the operation ends `completed` with `local_only`
  items, or `failed` if that save fails. Otherwise it ends `cancelled`. `cancel` from `operation.decide`
  does the same. `operation.cancel` on a waiting capture is different: it cancels the operation and
  saves nothing.
- **The reply.** `operation.decide` acknowledges the choice (`{decided: choice}`); poll
  `operation.inspect` for what follows. After `redact_upload`, `upload` or `cancel` the phase leaves
  `sensitive_text_found`, to `checking` while more files are checked (its `sensitive` can still show
  the last prompt's findings for a moment) and then on to the upload or the end. After `edit` the
  phase becomes `editing`, the `editor.*` methods drive the editor by the same ID, and `editor.submit`
  (MCP `submit_editor`) sends the edited image.
- **Not sensitive.** `operation.reportFalseAlarm {id}` (MCP `report_false_alarm`) does what the
  button does for that capture, while its check's prompt waits (panel or report mode, phase
  `sensitive_text_found`) or in the editor that check opened. It replies `{saved: true, name, path,
  bytes, operationId}` and waits up to 90 s (the CLI 105 s). Nothing else changes: at a waiting
  prompt, answer it with `operation.decide` as usual; in the check's editor, the editor's own
  `editor.submit` or `editor.cancel` ends it. `operation.inspect` shows the report in
  `sensitive.falseAlarm`: `{state: saving}`, then `{state: saved, name, bytes}` or `{state: failed,
  code}`, for the panel and in report mode alike. `editor.inspect` of the check's editor has
  `falseAlarm` with `offered` and `state` (`none`, `saving`, `saved` or `failed`), `message` while a
  line is shown and `name` once saved. There is one report per prompt: a
  request while one is saving answers `editor_busy`, and one after it was saved answers
  `false_alarm_already_saved` (or, from a helper that stopped waiting, that report again). The report
  is prepared off the GUI thread from what the check left; a decision taken meanwhile wins, and the
  report is then dropped with `editor_finalizing`. A capture cancelled or decided while its report is
  prepared closes at once: the helper never waits for the preparation, and that report isn't saved.
  A report that timed out in the helper stays outstanding; if it saves after all, that is the report,
  and a retry sent meanwhile is answered with it. Refusals of availability and timing: `false_alarm_unavailable` (nothing flagged on a readable image, no prompt or check editor open, or the capture was decided; or, on saving, the reports folder isn't usable, no name could be found or the report's private folder couldn't be made), `false_alarm_already_saved`, `sensitive_check_running`, `editor_busy` (a report is still being saved) and `editor_finalizing` (the capture was decided while the report was prepared). Failures saving it: `false_alarm_write_failed` (the folder couldn't be written, such as a full disk), `edit_output_invalid` (the editor's report wasn't in the expected form), `editor_io` and `image_job_io` (staging), `edit_export_failed` (the covered image couldn't be encoded) and `editor_timeout` (no answer in time; a report that saves later still counts) and `editor_closed` (put.gd was closing).
- **File selections.** A selection can ask once per file. `sensitive.prompt` numbers each prompt. Pass
  it as `prompt` when answering, so a decision never reaches a later file's prompt.
- **Refusals.**
  - `sensitive_check_running` (`details.operationId`) while the check runs.
  - `sensitive_decision_unavailable` when nothing waits. It has `details.operationId` when the resident
    answers, and no details when the decision named another prompt.
  - `editor_finalizing` for a second decision that reached the panel after the first.
  - `editor_busy` in report mode for a decision sent while another is still being answered: the
    resident forwards one at a time, and accepts only the outcome of the decision it forwarded. Wait for
    the first reply, inspect the operation, then answer its current prompt.
  - `sensitive_choice_unavailable` for `edit` where Open in editor isn't offered, or `redact_upload`
    where no `warn` kind was found (`sensitive.found` is empty).

No method waits on the decision, so nothing hangs.

### Privacy

The automatic check keeps recognized text inside its helper processes: the editor helper, and the
pattern child, which gets the text over a private pipe when there are patterns. It doesn't store, log
or upload the text as text. The image itself is what uploads or is saved locally, depending on the
choice. The resident gets findings only: kinds with counts, whether the check finished and why not, and
the prompt number. It logs the check's start, outcome, findings and duration. The journal,
observations, `operation.inspect` and diagnostics carry the same findings and nothing more, up to
the decision, apart from a false-alarm report's state and name (`sensitive.falseAlarm`) once **Not
sensitive** was selected; `operation.decide` answers only `decided` and `operationId`. The panel shows kinds and counts. After **Open in editor** the
check's document becomes an ordinary editor. When the check placed no marks (it couldn't finish, and
found nothing), the editor still holds the check's recognition result, and `editor.inspect` can return
those words to the same-user caller that asks, without another recognition run. Placing any suggested
mark starts a new recognition revision, which clears the result. The notification says only that a capture is waiting.
Tests and evidence use only test values.

A [false-alarm report](diagnostics.md#false-alarm-reports) is the one place put.gd keeps the image
and the recognized text. It is saved only when the user selects **Not sensitive** (or an agent calls
`operation.reportFalseAlarm`), it stays on disk under the log retention rules, and
[diagnostics.md](diagnostics.md#an-exception-to-the-diagnostics-rules) records the exception and its
bounds. A finished check that found only **Redact automatically** kinds uploads with no panel and
keeps no original, so it has no report.
The report's original image and recognized text are unredacted and show whatever the capture held;
only `covered.png` has the suggested covers over it.

### Cost

Each checked capture adds the time to stage it, start the helper, recognize it and match it,
before its upload starts. The table gives the time this added to an uploaded link with today's
engine, measured on the five lab desktops on 2026-11-21 with #1806's final candidate builds. Region
times are medians of five warm runs; full screen is one run each.

| Desktop | Region | Extra time | Full screen | Extra time |
| --- | --- | --- | --- | --- |
| Mint 22.3 Cinnamon, X11 (m74) | 676 × 138 | +0.38 s | 1920 × 1080 | +0.50 s |
| Kubuntu 26.04 Plasma, Wayland (k72) | 676 × 138 | +0.34 s | 1920 × 1080 | +0.42 s |
| Fedora 44 GNOME, Wayland (f44) | 676 × 178 | +0.23 s | 1920 × 1080 | +0.46 s |
| Omarchy Hyprland guest (d69) | 676 × 178 | +0.29 s | 1280 × 800 | +0.31 s |
| Fedora 45 Budgie labwc guest (d69) | 676 × 178 | +0.25 s | 1280 × 800 | +0.33 s |

A screen full of dense text takes longer, as recognition does ([time budget](#time-budget)). The work on
a faster recognizer, [#1808](https://github.com/putgd/put.gd-desktop/issues/1808) and
[#1812](https://github.com/putgd/put.gd-desktop/issues/1812), will shorten it. A capture that is
not checked (the option off, Edit & upload, a local-only capture) costs nothing.

## History

- **Copy text** is on an image item's inspector and menu, beside Edit, including when a batch has
  several images. It is for PNG and JPEG items and reads the retained local copy, the same rule as Edit again. With no local copy it is
  disabled with "Copy text needs the local copy. Turn on Keep a local copy in Settings → Save & share
  for future captures.". put.gd never downloads an upload to read it. It calls `history.copyText`
  and reports counts in the status line.
- **Show QR code** is on an uploaded item whose link Copy link would copy. See
  [QR codes](#qr-codes).
- History search stays name-only.

## QR codes

- **Writing** uses Nayuki's QR Code generator (MIT), `qrcodegen.cpp` and `qrcodegen.hpp`,
  vendored unmodified from tag v1.8.0 in `src/core/qrcodegen/`. It compiles into the core
  library, so the resident (Copy image and Save through `history.qr`) and `putgd-ui` (the window)
  share it. It needs no helper and loads no image plugin. ZXing's writer is not used, because the
  distributions ship versions whose writer APIs differ.
- **The link** is exactly what Copy link would copy now, after the same receipt refresh. An
  expired link that can be refreshed is refreshed first, as **Refresh and copy link** does.
- **The code.** Byte mode at error correction level M exactly (`boostEcl` off), a 4-module quiet
  zone, whole pixels per module, black on white in both themes. A link over 2,331 bytes, the
  capacity of version 40 at level M, is refused with `qr_too_long`.
- **The window** draws the code at the largest whole number of device pixels per module that fits
  its code area (560 pixels square by default, growing with the window), never under 3. The
  largest code, 185 modules with its quiet zone, is then 555 pixels. It shows the full link
  under the code, so it can be checked before scanning, and offers Copy image and Save…, both
  through `history.qr`, so the window touches neither the clipboard nor a file.
- **Copy image and Save** produce a 1-bit PNG at the smallest whole scale that reaches 1,024
  pixels, whatever the window shows. The PNG holds only IHDR, IDAT and IEND and is written with
  zlib by hand. Save needs an absolute `.png` path and fails on an existing file or a dangling symlink
  unless `overwrite` is true, as the editor's Save a copy does. Without `overwrite` the file is made
  complete in a private file in the same directory and published with `link()`, which fails if the
  destination appeared meanwhile. The window's Save asks again before it replaces a file. A PNG that
  could not be encoded is `save_failed` with "The QR code could not be encoded". The clipboard
  revision is taken before the receipt refresh and checked with the copy ticket, so a newer user copy
  made while the refresh runs is not overwritten.
- **When it is offered.** Show QR code is disabled, with the reason in its tooltip, for a
  private, revoked or removed link and for an expired one that cannot be refreshed. The reasons
  are `details.reason` of `link_unavailable`: `private`, `revoked`, `removed`, `expired` or `none`.

## Agent contract

Every interactive capability has a session method, a `putgd-cli` form (the CLI forwards any
method as it is) and an MCP tool with strict validation, `additionalProperties: false`.
`schemas/text-recognition.schema.json` states every
helper message and session method as data, with examples under `tests/fixtures/text/`.
`tests/integration/test_config_schema.py` checks the helper protocol's examples
(`helper-protocol.json`) against it. The helper's output carries an
optional `engine` member, `{version, scale, bands}` (#2134): the engine's version string
(Tesseract's own version string, or `PaddleOCR/ORT <version>` for PaddleOCR), the
largest scale a panel was read at and the number of bands/tiles, which a false-alarm report records (alongside `engine.name`, `"tesseract"` or `"paddle"`, and `settings.textRecognitionEngine`). A
parameter that names an operation is spelled `id`. The recognition methods reply at once and are
followed through `inspect`, as for scrolling capture and recording.

| Method | Parameters | Returns |
| --- | --- | --- |
| `action.invoke` | `action: "text"`, `delaySeconds?` (0, 3, 5 or 10) | `operationId` and `state`. Copies |
| `text.recognize` | `source` (region, window, monitor, desktop, clipboard, file or history), `path` for `file` only, `historyId` for `history` only, `languages?` (1 to 3 identifiers supported by the selected engine; PaddleOCR accepts languages listed in `paddle.pack.languages`), `copy?` (default false), `delaySeconds?` for the screen sources | `operationId`, `state`. Keeps its result for `text.inspect` |
| `text.inspect` | `id` | `state`, `source`. Once ended: `characterCount`, `codeCount`, `copyStatus`, `truncated`, `banded`, `languagesUsed`, `languagesSkipped`, `timings` (`spawnMs`, `engineStartMs`, `recognizeMs`, `copyMs`, `totalMs`), `error`, and `detection` `{script, language, outcome}` when the [script check](#pages-in-another-script) ran. While the result is kept also `text`, `words` `[{text, rect: [x,y,w,h], confidence}]` and `codes` `[{format, kind: "text", "binary" or "withheld", text, length, quad}]` in source pixels (a withheld code, #1941, names its secret's kind in `withheld` and has no `text`; `schemas/text-recognition.schema.json` gives it as `withheldCode`, which only session replies carry). Afterwards `resultExpired: true` |
| `text.cancel` | `id` | The terminal record. Answers once the running job has stopped, up to 35 s. Nothing is copied |
| `text.status` | `verify?` (boolean, default false) | The `capabilities.text` object, including `preferredEngine`, `engine`, `tesseract`, and `paddle` (`bundled`, `pack`, `ort`, `model`, `download`). Triggers a bounded ORT re-probe when ORT was previously missing or `verify: true`; with `verify: true`, also requests an off-thread SHA-256 check of installed PaddleOCR model files. Check `paddle.model.verified` and `paddle.model.state` rather than assuming an `ok: true` reply proves integrity (lock contention or a concurrent generation change can return an unverified or inconclusive status without a session error; resident shutdown returns `cancelled`) |
| `text.downloadModel` | empty object `{}` | Starts an explicit on-demand download of the pinned PP-OCRv6 Tiny model pack in `putgd-cli --download-ocr-model` (cleanly replacing a validated put.gd-managed retired v5 pack) and returns the `paddle` status object (`download.running: true`). Follow progress with `text.status` |
| `text.cancelModelDownload` | empty object `{}` | Requests cancellation of an active PaddleOCR model download, cleans temporary staging if stopped before publication, and returns the `paddle` status object. Cannot undo an atomic installation that has already committed (including during post-install verification while `download.running` is `true`); inspect the returned status |
| `text.deleteModel` | empty object `{}` | Deletes the downloaded PaddleOCR model folder after ownership and pack-only checks and returns the `paddle` status object with `removed` (boolean). Refused while a download, text recognition job, editor, or sensitive-text check is active |
| `capabilities` | none | A `text` block: `available`, `preferredEngine`, `engine` (`"tesseract"` or `"paddle"`), `error` with the install hint or the missing confinement, `engines`, `tesseract` (`{available, error?}`), `paddle` (`{engine, available, error?, bundled, pack, ort, model, download}`), `landlockAbi`, `languages` `[{id, bytes, kind}]`, and `sources` with `available` and `error` for each source. It starts no helper |
| `editor.recognize` | `id` | `state` and `result`. Starts recognition for the current revision. `editor.inspect` gains a `text` block |
| `editor.selectText` | `id`, `result`, and `from` with `to` (word indexes in reading order), or `all`, or `none` | The selection |
| `editor.copyText` | `id`, `result`, `all?` (default false, the current selection) | `copyStatus` and the character count |
| `editor.copyCode`, `editor.openCode` | `id`, `result`, `index` | `copyStatus`, or the launch result. Open is refused for anything but a valid http or https URL |
| `editor.apply` command `redactText` | `categories` (1 to 7 of email, phone, ip, card, key, name, list); optional `terms` (1 to 200 words or phrases of 1 to 100 code points on one line, each with a letter or digit) and `patterns` (1 to 50 regular expressions of up to 500 code points on one line), both only with `list` in `categories` | Created shape IDs and counts per category, and `skippedPatterns` (the 0-based indexes in the combined saved and given patterns of any that did not finish at the deadline, did not compile or hit PCRE2's limits) and `nameUnchecked: true` when `name` was chosen and the account lookup did not answer within 1 second when there are any. It also has `truncated: true` when recognition stopped at its time or size limit, and `unfinished: true` when matching stopped at its own time limit: either way part of the image was not checked. `terms` and `patterns` add to the saved list for this command only. A term or pattern that is empty, too long or has a line break, or a pattern that is blank, does not compile or matches empty text, refuses the whole command with `edit_command_invalid` naming the entry's index, never its text (through MCP, an invalid field or value is refused first as `invalid_request`, and only a pattern that does not compile or matches empty text reaches the editor's indexed error). It must be the only command in its batch, or the batch is refused with `edit_command_invalid` before any recognition. It answers when it is done, not at once, within the recognition deadline plus a margin |
| `history.copyText` | `id`, `keepResult?` (default false) | `operationId` and `state`. Follows `text.inspect` |
| `history.qr` | `id`, `mode` (`copy`, `save` or `show`), `path` (absolute, `save` only), `overwrite?` (`save` only) | Once the receipt refresh and the copy or write are done, under Copy link's deadline: `copyStatus`, the saved `path`, or the window state. `show` needs the History window open |

`editor.inspect`'s `text` block has `state` (`idle`, `recognizing`, `completed` or `failed`),
`result` (a positive integer that identifies one recognition result and changes with every new
one, or null), `words`, `codes`, `truncated`, `selection` (`{from, to}` or null) and, for a
failure, `error`. Every indexed editor method checks `result` against the current identity and
refuses a stale one with `edit_stale` before anything is copied.

The MCP tools are `recognize_text`, `get_text_recognition`, `cancel_text_recognition`,
`get_text_status`, `download_text_model`, `cancel_text_model_download`, `delete_text_model`,
`recognize_editor_text`, `select_editor_text`, `copy_editor_text`, `copy_editor_code`,
`open_editor_code`, `copy_history_text` and `history_qr_code`, and `perform_action` takes `text`.
See [the MCP helper](../automation/mcp.md#text-recognition-and-qr-codes).

### Failure codes

Recognition-job failures (`putgd-ocr` / `TextJob`) carry fixed messages with no
user-specific resolved paths or recognized text/payloads (using only static troubleshooting
guidance such as the `~/.local/share/putgd/models/paddleocr` or
`$XDG_DATA_HOME/putgd/models/paddleocr` folder name, never the resolved folder). PaddleOCR
model-management errors (`ocr_model_*`) may carry diagnostic details such as an unexpected
entry name (`details.entry`), the downloader executable path (`details.program`) or network
error text. The user's side is in
[errors](../user/errors.md#text-recognition-and-qr-codes).

| Code | From | Meaning |
| --- | --- | --- |
| `input_excessive` | Helper, parent | Over 24 megapixels, over the edge limit, or a wide image that bands cannot cut |
| `text_job_io` | Helper | The helper could not read its input or write its result |
| `language_unavailable` | Helper, resident | A language's data is not installed, is unsupported by PaddleOCR's model pack (`details.engine: "paddle"`), or a job named more than three, or more than 64 MiB. Names the language |
| `engine_unavailable` | Helper, resident | Tesseract English data is missing or failed to start; or for PaddleOCR (`details.engine: "paddle"`, optional `details.reason`), ONNX Runtime is missing (`ort_missing`), the model pack is missing (`model_missing`), an older put.gd pack (`model_outdated`), corrupt (`model_corrupt`) or unsafe (`model_unsafe`), or engine/ORT initialization failed after model checks (`reason` omitted) |
| `helper_sandbox_unavailable` | Helper, resident | The confinement could not be installed, or the kernel's Landlock is older than ABI 3 |
| `text_job_timeout` | Parent | The 20 second deadline passed |
| `text_job_failed` | Parent | The helper crashed, was killed, hit a resource limit, exited nonzero, or answered out of protocol |
| `text_incompatible` | Parent | The build, the protocol or the result did not match |
| `text_busy` | Parent, resident | Another text operation is running (also refuses `text.deleteModel` while recognition, the editor or a sensitive-text check is active) |
| `text_helper_missing` | Parent, resident | `putgd-ocr` is not installed next to the resident |
| `text_interrupted` | Journal | The resident stopped during recognition |
| `ocr_model_busy` | Resident, CLI | Another PaddleOCR model download/operation is running or a reader holds the model lock |
| `ocr_model_unsafe` | Resident, CLI | The PaddleOCR model path, parent or folder contains a symlink, unsafe ownership/permissions or unexpected files |
| `ocr_model_download_failed` | Resident, CLI | The PaddleOCR model download failed (network, HTTP status, timeout or downloader startup failure) |
| `ocr_model_verification_failed` | Resident, CLI | A downloaded or installed PaddleOCR model file failed exact byte-size or SHA-256 verification |
| `ocr_model_io` | Resident, CLI | Filesystem I/O error or unsupported atomic `RENAME_EXCHANGE` during PaddleOCR model install or deletion |
| `ocr_model_unavailable` | Resident | This resident does not expose `OcrModelService` |
| `edit_stale` | Editor | A Redact mark or the crop changed, so the result or the Quick redact is no longer current |
| `qr_too_long` | History | The link is over 2,331 bytes |

Others that these methods use are `source_unsupported`, `source_unavailable`,
`image_unavailable`, `artifact_missing` and `history_not_found` (a source that is not an image,
cannot be read or has no retained copy), `session_locked`, `busy_selecting`, `queue_full`, `link_unavailable` and
`qr_empty` (History), `file_exists` and `save_failed` (QR save), and `ui_unavailable` and
`ui_view_closed` (`history.qr` with `show`). The editor methods also answer `editor_finalizing` (the edit
was submitted or discarded), `editor_busy` (a Quick redact is already waiting), `text_unavailable`
(nothing recognized to copy), `code_binary`, `link_unsupported` and `link_not_opened`.

## Desktops

`text` acquires exactly as `region` does. Each adapter's early paths, which name `region` and
`edit`, learn it. Copy text from a region works on Cinnamon X11, GNOME, Plasma, Budgie and
Hyprland, and on generic graphical X11 sessions (GNOME on X11 and Plasma on X11).

| Desktop | What treats `text` as a region |
| --- | --- |
| Cinnamon X11 | The early crosshair in `X11CoreSourceAdapter`, live and screenshot-first |
| Generic X11 (GNOME on X11, Plasma on X11) | `X11SourceAdapter` reports `capture.text` and maps it to the region path before it freezes the target, with the same live and screenshot-first selection. A text capture does not replace Repeat's rectangle |
| Plasma | The `putgd-region` selector, its cleanup and the transparent-frame fence before ScreenShot2 |
| GNOME | The extension's map from an action to its region preparation, and the adapter's prepared hotkey tickets, which are indexed by action |
| Budgie | As Plasma, with Budgie's presentation-based lock witness |
| Hyprland | The early press catcher in `HyprlandSourceAdapter`, and the bind `putgd:text` |

An adapter that can select a region for text reports `text` in its `capture` capabilities,
and the capabilities `text.sources.region` folds the desktop's region source and the engine's
availability together. The generic Wayland data-control adapter has no region capture, so it reports
`text` unavailable with `region`, and the other sources work. The selector's visible hint is the
generic one for every action. It does not say "Copies text".

**GNOME's extension version.** The `text` hotkey needs extension 23. Region
selection uses the same [compatibility check](../desktops/gnome.md) as Capture
region. A session running version 25 can use both after installing version 28.
On version 22, region selection and the assigned text hotkey report
`helper_outdated`. Other sources, editor tools and History keep working. A
saved hotkey the extension cannot bind does not count as a failed restore.

## Where the controls are

| Surface | Control |
| --- | --- |
| Command band | **Copy text**, the band's Copy group on its own, between Record screen and Upload clipboard (council 2026-12-02), a split button whose ▾ holds **Copy image from region**; its label never shortens. The glyph `copy-text` is a letter T inside selection corners. Its tooltip says "Select a screen region and copy the text in it". It shows no output line, and its unavailable badge follows `text.sources.region` |
| Tray, both implementations | **Copy text from region**, first in the Copy group with Copy image from region, before the Upload/Make group's separator. Native menu ID 41, with no output row |
| Settings, Hotkeys | A row **Copy text from region** in the Copy group, before Copy image from region |
| Settings, Text & redaction | Text recognition: Recognition engine (**PaddleOCR (default)**, **PaddleOCR only** or **Tesseract**), Model status and separate user-copy controls (when PaddleOCR is selected or downloading), and Language, Second language and Third language |
| Capture output summaries | Never list it |
| History | **Copy text** beside Edit, **QR code** beside Open and **Show QR code** in the item's menu |
| Editor | The Copy text tool (G), and Quick redact in the Redact panel |

## Packaging

These are hard dependencies, because the helper links the libraries and one complete package is
the house rule.

| Package kind | Runtime and English data | Build |
| --- | --- | --- |
| DEB (Ubuntu 24.04, Mint 22, Ubuntu 26.04, Debian 13) | `tesseract-ocr-eng`, with `libtesseract5` and `libzxing3` found by the ELF scan. Recommends `tesseract-ocr-osd` and `tesseract-ocr-chi-sim`, `-jpn`, `-kor`, `-rus`, `-ara`, `-heb`, `-hin`, `-tha`, `-ell` (#1981). For PaddleOCR (#2364): Debian 13 requires `libonnxruntime1.21`, Ubuntu 26.04 requires `libonnxruntime1.23`, and Ubuntu 24.04/Mint 22.3 bundles pinned CPU-only `libonnxruntime.so.1` under `${CMAKE_INSTALL_LIBDIR}/putgd` | `libtesseract-dev`, `libleptonica-dev`, `libzxing-dev` |
| RPM (Fedora 44 and 45) | `tesseract-langpack-eng`, with `tesseract-libs` and `zxing-cpp` found by the ELF scan. Recommends `tesseract-osd`, `tesseract-langpack-chi_sim`, `-jpn`, `-kor`, `-rus`, `-ara`, `-heb`, `-hin`, `-tha`, `-ell` (#1981). Requires `onnxruntime` (#2601) | `tesseract-devel`, `leptonica-devel`, `zxing-cpp-devel` |
| pacman | `tesseract-data-eng`, `tesseract`, `zxing-cpp`, the data first so that pacman does not ask for a `tessdata` provider ([release](../release/release.md#text-recognition-dependencies-1428)). Optional: `tesseract-data-osd`, the same nine languages. Requires the shared `onnxruntime` dependency (default provider `onnxruntime-cpu`) (#2601) | The same |

- `PUTGD_OCR` is `AUTO` for developer builds, like `PUTGD_RECORDING`, and `ON` in every package
  build. A package build without the libraries fails. At run time a missing helper or
  missing English data reports `text_helper_missing` or `engine_unavailable` with what to
  install, and the actions stay visible and say why they are off. Recording's Recommends are
  unchanged.
- The distributions ship ZXing-cpp 2.2.1 (Ubuntu 24.04, Mint 22 and Fedora), 2.3.0 (Ubuntu
  26.04 and Debian 13) and 3.1.1 (Arch). The helper is built and tested against both ends,
  Tesseract 5.3.4 with ZXing-cpp 2.2.1 on m74 and Tesseract 5.5.4 with Leptonica 1.87.0 and
  ZXing-cpp 3.1.1 built from source on k72.
- **Arch** ships a larger English model, 23,466,654 bytes, than Debian, Ubuntu and Fedora, which
  ship the 4,113,088-byte LSTM-only `eng.traineddata` that the AppImage carries. put.gd loads
  only the part the LSTM engine uses (see [bounds and budgets](#bounds-and-budgets)), so a job's
  memory is the same order on every distribution. Arch's installed OCR packages are 35,214,737 bytes,
  most of it that model, and the roughly 12 MB native estimate does not hold there.
- **Script data (#1981).** The script check needs `osd` and one language per script. They are
  weak dependencies of the DEB and RPM, which apt and dnf install by default, and optional on Arch;
  without them a page in another script is read with the job's own languages, as before. When the
  check finds a script whose language is missing and Copy text copies the text, its notification names
  it; without `osd` it can't find one. The native audit refuses a DEB or RPM that does
  not recommend all ten. The AppImage carries them.
- **AppImage.** It builds Leptonica (no image-format libraries at all), Tesseract (with its legacy
  engine, which only OSD uses: recognition stays LSTM only; no curl, no archive, no OpenMP, no
  training tools) and ZXing-cpp (readers only) from pinned sources, and carries English
  `tessdata_fast` plus `osd` and the nine script languages from the same commit, each pinned by
  SHA-256 (#1981). The engines go in
  `usr/lib` and the data in `usr/share/putgd/tessdata`. Tesseract is built with the run path
  `$ORIGIN`, because the helper's own run path does not cover transitive dependencies. Without it,
  a host that has Leptonica installed would bring back every image-format library. The helper
  gets `$ORIGIN/../lib` after deployment, and the audits check every resolved library path from an
  empty environment, so a host copy cannot satisfy an image-owned library name. The pins, recipes
  and commits are in [release](../release/release.md#text-recognition-dependencies-1428).
- **Emoji templates** (#1748) are built into `putgd-ocr` from
  `src/ocr/emoji/templates.bin` (16,576,768 bytes), so no package installs a separate file and
  the helper opens none. Every package carries their notices under
  `/usr/share/doc/putgd/emoji/`: `OFL.txt` for Noto Color Emoji, `CC-BY-4.0.txt` for Twemoji
  Mozilla, `UNICODE-LICENSE.txt` for the emoji sequences of Unicode's `emoji-test.txt`, and
  `SOURCE.md`. The AppImage's notices list them as parts of put.gd.
- **ONNX Runtime for PaddleOCR (#2364).** `putgd-ocr` vendors the MIT ONNX Runtime v1.23.2 C API
  headers and loads `libonnxruntime` strictly via `dlopen` (requesting ONNX Runtime C API v21). No product
  binary — including `putgd-ocr` — has a `DT_NEEDED` entry on `libonnxruntime`. Debian 13
  requires `libonnxruntime1.21`, Ubuntu 26.04 requires `libonnxruntime1.23`, Fedora 44/45
  requires `onnxruntime`, and Arch/AUR requires `onnxruntime` so an installed CUDA or ROCm provider can stay in place. Because Ubuntu
  24.04 has no distro package, the Ubuntu 24.04/Mint 22.3 DEB (`PUTGD_BUNDLE_ORT=ON`) and the
  AppImage bundle a pinned CPU-only `libonnxruntime.so.1` (see `cmake/dependency-lock.json` for the runtime pin)
  with MIT `LICENSE`, `ThirdPartyNotices.txt`, and full CycloneDX SBOM coverage for all 12
  statically linked embedded libraries. Package audits verify extracted discovery with
  `putgd-ocr --ort-probe` under an empty environment; details are in
  [release](../release/release.md#text-recognition-dependencies-1428).
- The audits (`tools/releases/audit_native.py` and the AppImage audit) require `putgd-ocr`,
  refuse Tesseract, Leptonica, ZXing-cpp or `libonnxruntime` in any other product binary, and
  refuse QtGui, QtSql, QtNetwork, QtDBus and `DT_NEEDED` `libonnxruntime` in the helper.
  `libgomp` is allowed: Qt Core already brings it into every resident through `libb2` on Debian
  13, Ubuntu 26.04, Mint 22 and Fedora 44.
- The engines and the data join `bundled-components.json` with SBOM identities, complete-source
  collection, configure recipes and notices, and the exact-asset audit. They do not bypass the
  CVE gate. The QR generator is a component of every package, with its MIT notice. The
  AppImage also carries ZXing-cpp's embedded `libzueci` 1.0.1 (BSD-3-Clause), with its notice.
- Measured on the integration branch at bcb868f9a (CI run 43380438975): the AppImage grew from
  158,030,328 bytes to 164,518,392 bytes, which is 6,488,064 bytes, against a target of under 12 MB.
  A no-Recommends DEB adds 13,537,280 bytes (13,220 KiB, including putgd's own 2,388 KiB) over the
  nightly head. The named OCR engine and data packages install at 11,283,456 bytes on Ubuntu 24.04,
  12,387,251 on Fedora 44 and 35,214,737 on Arch (23,466,654 of it the English model). Fresh-container
  installs of a DEB, an RPM and a pacman package with no optional dependencies each had the engine
  and English data. The stable CVE policy, rehearsed on d69 against all six SBOMs, passed with zero
  flagged findings, and no finding named Tesseract, Leptonica, ZXing-cpp, `libzueci`, `tessdata_fast`
  or `qrcodegen`.

## Performance and memory

| Rule | Check |
| --- | --- |
| No binary but `putgd-ocr` needs libtesseract, libleptonica or libZXing | The audit rule, on every package build |
| The resident never loads them, or libcurl or libarchive, at run time | After a workload of 20 `text.recognize` monitor jobs and 5 driven region actions and a 180 second wait, the resident's `/proc/<pid>/maps` against the idle forbidden-library list plus these names. `libgomp` is not on the list |
| Idle resident RSS and PSS stay under 40 MiB after that workload, with every helper's exit recorded | Gate C on the same resident |
| The agent result cache is bounded | Resident RSS 60 seconds after a `text.recognize` of the largest result, against the same point without it: growth under 8 MiB, and gone after 120 seconds |
| `putgd-ui` startup and its mapped libraries are unchanged | An A/B of main-window and `--edit-image` open time and library list against the nightly head |
| Helper peak RSS within the budget | Measured in every cell, including a dense 24-megapixel input, and with three languages |
| No recognition without an explicit action, and no warm daemon | By design. The helper exits after one job |
| AppImage growth under the size target | Compared with the nightly head |

Spawn, engine start, recognition and copy are timed separately in every receipt, so the time of a
capture shows where it went. **There is no speed bar.** The 1 second bar for a region up to 1
megapixel and the 3 second bar for a full 4K screen are withdrawn. Patrick decided on 2026-11-13 that the
times are recorded, not gated, and that very long text is returned cut at the time budget.

**Memory after the workload, measured on candidate 357210d2f** (CI run 43448444706) on m74, with the
workload of 20 monitor jobs and 5 driven region jobs and a 180 second wait. All 25 helpers exited 0 and
none remained, and the lists of forbidden libraries were empty in the resident's maps (`libgomp` is
allowed). Both packages passed the unchanged frozen Gate C evaluator:

| Package on m74 | Resident RSS | Resident PSS |
| --- | --- | --- |
| Native DEB | 10,112 KiB | 6,990 KiB |
| AppImage | 10,804 KiB | 8,973 KiB |

The same workload on nine other cells, run on the earlier candidate 8a3294c3c (CI run 43423721988) and
carried forward, also saw 25 of 25 helpers exit 0, none of `libtesseract`, `libleptonica`, `libZXing`,
`libcurl` or `libarchive` mapped in the resident, and passed the same evaluator. Their resident RSS ranged
from 8,980 to 11,580 KiB and PSS from 4,703 to 7,751 KiB (f44 RPM and AppImage, k72 DEB and AppImage,
Aurora AppImage, an Ubuntu GNOME DEB and AppImage, and d69 DEB and AppImage). They are not a new
180 second run on the final build.

**Helper peak.** Every peak recorded on these candidates, in the table below, was below 131,072 KiB (128 MiB, the budget then), before the allowance for extra
languages, with English and with three languages, on every engine build. The highest corpus peak was
126,064 KiB (Ubuntu 26.04). Arch's original 23 MB model is measured separately, and its corpus value is a
conservative upper bound from a fresh child's rusage. Everything else is the kernel's VmHWM after exec.
Peaks in KiB:

| Engine build | Corpus | Dense 24 MP, English | Dense 24 MP, three languages | Editor output, English | Editor output, three languages |
| --- | --- | --- | --- | --- | --- |
| Mint 22 and Ubuntu 24.04 | 123,404 | 104,776 | 102,756 | 105,272 | 102,836 |
| Ubuntu 26.04 | 126,064 | 106,680 | 105,552 | 108,108 | 105,180 |
| Debian 13 | 125,304 | 106,200 | 104,740 | 106,824 | 104,644 |
| Fedora 44 | 106,812 | 91,240 | 105,512 | 91,148 | 105,008 |
| Arch, original model | 113,552 | 102,432 | 111,456 | 101,640 | 111,600 |
| AppImage | 81,740 | 89,364 | 111,512 | 95,988 | 112,228 |

**Latency, recorded and not gated.** On m74, each batch is 30 runs with separate spawn, engine-start,
recognition and copy clocks. A region run starts at the release of the selection and a file run at its
dispatch. The host was a quiet four-CPU machine (95.74 to 99.25 percent idle before timing). p95 in
milliseconds:

| m74 batch | Native package | AppImage |
| --- | --- | --- |
| Paragraph | 658.8 | 520.2 |
| Dense region (8,739 characters) | 3,167.5 | 2,033.3 |
| 4K capture, light | 6,383.2 | 4,128.7 |
| 4K capture, dark | 7,939.2 | 2,749.5 |

The desktop pass recorded five runs of the dense region (994,976 pixels) and of a paragraph on each
cell, as end of selection to the observed clipboard acknowledgement, which includes the client's
polling. The range of the five runs in milliseconds, with the host and the candidate:

| Cell | Candidate | Dense region | Paragraph |
| --- | --- | --- | --- |
| f44 GNOME, RPM | 357210d2f | 2,441.8 to 2,525.6 | 368.5 to 372.8 |
| f44 GNOME, AppImage | 8a3294c3c | 2,926.9 to 3,464.0 | 296.5 to 300.4 |
| k72 Plasma, DEB | 8a3294c3c | 4,814.4 to 6,175.2 | 496.5 to 543.9 |
| k72 Plasma, AppImage | 8a3294c3c | 4,203.9 to 4,842.1 | 458.5 to 528.2 |
| Aurora Plasma, AppImage | 357210d2f | 856.6 to 941.8 | 141.2 to 147.5 |
| Ubuntu GNOME, DEB | 357210d2f | 5,481.5 to 5,588.7 | 496.6 to 552.2 |
| Ubuntu GNOME, AppImage | 8a3294c3c | 4,612.2 to 4,776.0 | 390.8 to 428.1 |
| d69 Plasma, DEB | 357210d2f | 3,038.6 to 3,258.6 | 398.7 to 454.5 |
| d69 Plasma, AppImage | 357210d2f | 1,829.4 to 1,910.7 | 292.0 to 296.7 |

The k72 AppImage rows ran beside another worker's four-CPU build and are qualified. Those hosts differ
in processor and core count, so the rows do not compare packages across hosts.

**Other captures' hotkey-to-selector time.** An A/B of the nightly code baseline (466449a4c) against the
candidate on m74, native, with the frozen probe unchanged, gave two results. The first run, 30 presses
each, measured an on-screen p50 of 181.01 ms against 179.27 ms and a p95 of 199.35 ms against
215.17 ms, which is 15.82 ms (7.94 percent) more. The larger study (A and B in alternating blocks, each
a fresh resident, five warmups, 3 seconds between presses) measured:

| Condition and build | Presses | p50 | p95 | p99 (ms) |
| --- | --- | --- | --- | --- |
| Warm, baseline | 180 | 142.08 | 158.09 | 175.54 |
| Warm, candidate | 180 | 142.01 | 157.87 | 176.97 |
| After 40 s of quiet, baseline | 30 | 137.16 | 158.84 | 168.76 |
| After 40 s of quiet, candidate | 30 | 144.95 | 165.49 | 166.14 |

The difference at p95, candidate minus baseline, is -0.21 ms warm (95 percent bootstrap interval -11.46
to +5.56 ms) and +6.65 ms after quiet (interval -13.66 to +15.46 ms). Both intervals include zero. The study
does not reproduce the first run's +15.82 ms, and it does not show the two builds are equal. After quiet the
candidate's resident took five more minor faults at the median, with no major faults, and its executable is 567,184
bytes larger (11,827,296 against 11,260,112). The study did not resolve a tail shift to one stage. It used an owned
override-redirect X11 window as the canvas because the managed one failed pixel admission, so its absolute times
are not comparable with the first run's.

### Measurements

Recognition costs roughly a millisecond a character on each core. A paragraph takes about half a
second. A region packed with text or a whole 4K screen takes several seconds. These are
measurements of the helper alone, taken on the engine round four code (#1462), not acceptance of a
put.gd build. Times are `TextJob`'s `totalMs` (spawn to the result read back), so they leave out
the parent's grey conversion and the clipboard. Release builds, up to four engines (the cap before
#1812), peak is the helper's VmHWM. m74 is an i5-6500T on Mint 22.3 with distribution Tesseract 5.3.4. k72 uses
Tesseract 5.5.4 built from source.

| Input | m74 time and peak | k72 time and peak |
| --- | --- | --- |
| Paragraph (540 by 80) | 0.29 s, 46 MiB | 0.16 s, 36 MiB |
| 1 MP dense region | 0.64 s, 82 MiB | 0.34 s, 73 MiB |
| Dense terminal, 8,739 characters, 1001 by 990 | 2.55 s, 120 MiB | 1.32 s, 79 MiB |
| 4K tiled UI | 6.08 s, 72 MiB | 4.26 s, 58 MiB |
| Dense 4K text | 10.7 s, complete, 101 MiB | 5.7 s, 80 MiB |
| 24 MP tiled UI | 6.3 s, 111 MiB | 3.2 s, 102 MiB |
| Dense 24 MP text | 15.8 s, cut, 116 MiB | 13.1 s, 87 MiB |
| GNOME 4K screen, light | 5.5 s, 89 MiB | 3.4 s, 79 MiB |
| GNOME 4K screen, dark | 6.9 s, 90 MiB | 2.0 s, 81 MiB |

- Every input in this table stays inside the 128 MiB budget it was measured under. The 320 MiB
  budget of #1808 gives large screens more engines and higher peaks; see Bounds and budgets.
- The dense terminal with a different number of engines on m74: 1 engine 6.72 s (86 MiB), 2
  3.51 s (87 MiB), 3 2.52 s (104 MiB) and 4 2.55 s (120 MiB). Four take no less time than three
  because 8 strips do not divide evenly. With four engines about 3,400 characters are read a
  second on m74 and 6,600 on k72.
- End to end on m74 on the final candidate: see the latency table above.
- Engine start takes 115 to 153 milliseconds on m74 and d69, which is the model load.
- With three languages (eng, deu and fra, 2.6 MB beyond English) the final peaks are in the table above.
  English alone peaked at 106 MiB of `RLIMIT_DATA`'s data against its then 192 MiB limit (m74, measured on the code of #1452; the limit is 480 MiB since #1808).
- On Arch's model, before and after the trim, on m74: English 112 to 54 MiB for a paragraph and 137 to
  120 MiB for a dense 24 MP page, and three languages (53,117,539 bytes) 155 to 81 MiB and 180 to 115
  MiB.

### Script check cost (#1981)

Measured on 2026-11-24 with the CI packages of #1986 at head `4aad3e35c` (CI run 45320004396; each
host's own Tesseract, aurora-amd the AppImage), one job per driver, the check off and on in turn, median
of 5. Each image here is a whole window or screen; a region of a few lines costs less. The later commits
of #1986 change only which confident lines the rest-of-page pass replaces and what Quick redact keeps.
The raw rows are in the evidence record's
[timing](https://github.com/putgd/put.gd-evidence/tree/3f2fd18f3b17fab7d2df5ce4b6fc288827b58991/records/2026-11-24-issue-1981-script-detection/timing).

| Median, off → on (ms) | aurora-amd | m74 (i5-6500T) | f44 | k72 | d69 |
| --- | --- | --- | --- | --- | --- |
| Latin page (bbc.com) | 414 → 410 | 1,069 → 1,069 | 882 → 937 | 1,052 → 1,051 | 1,044 → 1,046 |
| Latin 4K screen | 1,291 → 1,293 | 3,586 → 3,607 | 2,921 → 2,895 | 3,463 → 3,459 | 3,570 → 3,548 |
| Russian page (ria.ru) | 344 → 981 | 988 → 2,818 | 745 → 2,087 | 892 → 2,520 | 879 → 2,497 |
| Chinese page (sina.com.cn) | 524 → 2,142 | 1,514 → 6,303 | 1,185 → 4,786 | 1,298 → 5,166 | 1,296 → 5,241 |
| Russian 4K screen | 839 → 1,866 | 2,249 → 5,000 | 1,768 → 4,043 | 2,181 → 4,875 | 2,233 → 4,953 |
| Chinese 4K screen | 1,385 → 4,566 | 3,776 → 8,243 | 3,012 → 9,095 | 3,879 → 11,211 | 3,955 → 11,419 |

- **Latin pages pay nothing measurable.** On the 176 ordinary captures of #1428, none triggered on any
  host. The whole set took 0.997× as long with the check on as off on aurora-amd (at `4aad3e35c`), and
  1.0007× on m74, 1.0005× on f44, 0.996× on k72 and 1.004× on d69 (at `78d7987e2`, whose Latin path is
  the same), with a median paired ratio of 1.000. A Latin capture that does trigger (53 of the final
  sweep's 1,611) pays for OSD, about 0.25 to 1 s in the research, and, when OSD names a supported script
  whose data is installed, it can pay for a reread as well.
- **Non-Latin pages** read every Russian and Chinese repetition again in its language (`kept`), inside
  the 16 s budget everywhere, never truncated. The slowest median was a 4K Chinese screen on d69, at
  11.4 s.
- **Memory.** Peak resident memory on a Chinese page reached 313 to 324 MiB (aurora-amd 4K 331,468 KiB,
  d69 327,848 KiB, m74 326,276 KiB, k72 320,356 KiB) against 126 to 146 MiB with the check off. That is inside the
  budget of 320 MiB plus the data beyond English, `osd` and `chi_sim` (about 332 MiB). Russian pages
  peaked under 180 MiB. Latin pages' peaks were unchanged.
- Raw rows and the five-desktop acceptance are in the evidence record
  [2026-11-24-issue-1981-script-detection](https://github.com/putgd/put.gd-evidence/tree/0b96d3c677abc293a5781329027f8a70b426d4e3/records/2026-11-24-issue-1981-script-detection).

### Quality

Quality is scored per engine build and per target class, never pooled. The fixed corpus is 178 images:
174 real Capture region images from published nightly 26.1112.4660 on six desktops (m74 Mint
Cinnamon X11, d69 Debian Plasma, f44 Fedora GNOME, k72 Kubuntu Plasma, Budgie on labwc and
Hyprland on Omarchy), seven classes each, light and dark, at 100 and 125 percent, with two real GNOME 4K
screens and two 24 px pages. Each image has a transcript. The scorer is
`tests/performance/text/score.py`, and `helper_score.py` runs the real helper. Scores use
Unicode NFC, collapsed whitespace and a case-sensitive Levenshtein distance. The bars are a median
character error rate of at most 2 percent for body text of 11 pixels and larger and at most 5 percent
for smaller interface text, and an exact match for at least 90 percent of URLs and email addresses
of 11 pixels and larger. A second language (German) must meet the body bar on one engine build.

Final result: candidate 357210d2f (CI run 43448444706), all 178 images through the real `putgd-ocr` of each
packaged engine build, in containers and on the native Mint package and the AppImage on m74. Median character
error rate per class, with the bar in brackets:

| Class and size (bar) | Captures | Mint 22, Ubuntu 24.04 | Ubuntu 26.04 | Debian 13 | Fedora 44 | Arch, 23 MB model | AppImage |
| --- | --- | --- | --- | --- | --- | --- | --- |
| browser-github, body (2%) | 24 | 0.147% | 0.147% | 0.147% | 0.147% | 0.147% | 0.147% |
| browser-local, body (2%) | 24 | 0.000% | 0.000% | 0.000% | 0.000% | 0.000% | 0.000% |
| browser-wikipedia, body (2%) | 24 | 1.874% | 1.874% | 1.874% | 1.874% | 1.533% | 1.874% |
| editor-code, body (2%) | 24 | 1.481% | 1.374% | 1.374% | 1.545% | 1.270% | 1.182% |
| monitor, body (2%) | 26 | 0.000% | 0.000% | 0.000% | 0.000% | 0.000% | 0.000% |
| small-ui, body (2%) | 8 | 0.421% | 0.443% | 0.443% | 0.417% | 0.088% | 0.399% |
| small-ui, small (5%) | 16 | 0.089% | 0.089% | 0.089% | 0.067% | 0.067% | 0.067% |
| 24 px pages (2%) | 2 | 0.000% | 0.000% | 0.000% | 0.000% | 0.000% | 0.000% |
| terminal, body (2%) | 30 | 0.000% | 0.000% | 0.000% | 0.000% | 0.262% | 0.000% |
| URLs exact (90%) | | 52 of 52 | 52 of 52 | 52 of 52 | 52 of 52 | 50 of 52 (96.15%) | 52 of 52 |
| Emails exact (90%) | | 52 of 52 | 52 of 52 | 52 of 52 | 52 of 52 | 52 of 52 | 52 of 52 |

Aurora uses the AppImage. Fedora 45's own RPM ([#1509](https://github.com/putgd/put.gd-desktop/pull/1509)) was not measured separately. Every class median is within its bar on every engine build.

- **Wikipedia.** All 24 Wikipedia transcripts said "squares in a square grid" where the captured pixels
  say "squares within a square grid". The transcripts were corrected before this scoring, and the
  citation markers are not the cause. Against the old transcripts the class scored 2.573%.
- **Whole 4K screens.** The two GNOME 4K captures went from 63 to 64 percent error to about 9.2 to 9.3
  percent once screens were read panel by panel. What remains is words run together in small
  navigation text, a dropped `#` and the order of panels inside the Wikipedia window. The monitor
  class median hides these two, which are 2 of its 26 captures.
- **Before the method changed.** Page segmentation 3 with layout blocks, the first method, scored
  terminal 54.4%, browser-local 31.0%, editor-code 13.6% and Wikipedia 2.6%, and read 24 of 48 URLs and
  34 of 48 emails exactly, on the 174 real captures.
- **German.** On 12 captures (816 words), with Mint's distribution model, the median error was 0%. An
  earlier run of 12 synthetic pages (14, 16 and 20 px, DejaVu Sans and Serif, light and dark, with
  umlauts and ß) scored `deu` 0.00%, `eng+deu` 0.43% and English alone 5.7%.
- **Hidden and hostile content.** Near-white text and 3 px text each returned zero characters, hostile
  prose had no forbidden code points, and eighteen hostile code fixtures returned only a binary format
  and a 41-byte length.
- **A tall two-column page** read with all 90 lines intact, no truncation and the accepted column order.
- **English models.** `tessdata_best` meets every bar at about 3.3 times the time and 15.4 MB, and
  put.gd ships `tessdata_fast`.

Quick redact was scored separately. On candidate 357210d2f it covered 431 of 439 acceptance items: all
eight 14 px pages covered 16 of 17, missing the synthetic GitHub token. The hashes page covered 30 of 30, the
clean pages got no marks, and all 736 marks across the acceptance and held-out pages were opaque black in the
exported PNG. Pull request #1465, which came after that candidate, makes a long run of two or three repeated
characters count as a token and requires a leading "+" for a group of more than ten unbroken digits to count as
a phone number. With it, through the real editor and helper on k72 (Tesseract 5.5.0, offscreen, not a
desktop), every one of the 24 item pages covered 17 of 17, the hashes page 30 of 30, the clean pages and the
24 negative pages got 0 marks, the realistic random tokens 456 of 456, and the held-out pages 303 of 304.

### Emoji quality and cost

Measured for [#1748](https://github.com/putgd/put.gd-desktop/issues/1748) through the
whole pipeline (release build, Tesseract 5.5.0, d69) on PR #1751's build at `648946bf3`. The
commits after it keep a scaled capture's pixels, leave emoji inside decoded codes out, give a
line joined at a band seam its later band's direction, and change where emoji go in edge cases;
at `a1f63c3fc` the named emoji are the same on these sets. "Common" is a fixed
list of 200 emoji people use most; the rest were drawn at random from all 3,781.

| Set | Emoji | Common named right | Common wrong | Others right | Named where there was none |
| --- | --- | --- | --- | --- | --- |
| 60 pages drawn by Pango, Noto 2.051 and Twemoji, 11 to 32 px, light and dark, grey and subpixel antialiasing | 579 | 361 of 413 | 9 | 105 of 166 | 0 |
| 40 Firefox pages (Twemoji), five themes, five fonts, 12 to 32 px | 444 | 270 of 330 | 4 | 77 of 114 | 0 |
| 20 Firefox pages on saturated chat-bubble colours (blue, green, purple) | 224 | 138 of 169 | 3 | 39 of 55 | 0 |
| The 179 corpus captures, which hold no emoji | 0 | | | | 0 |

The emoji scan alone, on 181 common emoji in "Ab 😂 cd" lines at 13, 16, 20 and 26 px, light
and dark (1,448 emoji per set), as each desktop draws them:

| Drawn by | Named right | Wrong |
| --- | --- | --- |
| Qt 6.11 from Noto 2.057 (Plasma on Fedora 44 and Aurora) | 1,289 | 17 |
| Pango from Noto 2.057 (GNOME on Fedora 44) | 1,290 | 20 |
| Pango from Noto 2.047 (Linux Mint 22) | 1,282 | 24 |

With only the Noto 2.051 and Twemoji templates, the first two sets had 1,195 and 1,199 right
and 54 and 56 wrong, and the third 1,268 right.

- On the Pango pages the character error of the copied text fell from 20.0% (median) to 4.6%.
- What is missed is mostly emoji with no colour (👀, 💀, 🖤, 🤍, 💬), plain shapes (🔴), small
  flags, and some rare ones. What is named wrong is mostly a neighbouring skin tone, the man,
  woman or person form of the same emoji, ❣️ read as ❤️, and 🇺🇸 as 🇺🇲, which Noto draws alike.
- The limit of 0.09 named 16 more emoji right than 0.08 on the three page sets, and 4 more
  wrong; 0.10 named a 🌐 on three corpus captures.
- The scan took a median 26 to 38 milliseconds on these sets, at most 0.15 seconds on an emoji
  page, and a median 40 milliseconds and at most 0.8 seconds on the corpus (a dense coloured
  terminal and full screens). The corpus's copied text was the same with emoji on and off.
- **The helper's peak.** On k72 (Kubuntu 26.04, Tesseract 5.5.0, release builds, the median of
  three runs each), the peak resident size against the nightly head, in MiB: a paragraph with
  emoji 48.4 against 48.2, a Firefox page 78.5 against 78.4, coloured code 102.3 against 102.2,
  the dense terminal 123.0 against 122.7, a GNOME 4K screen 93.3 against 92.0, a 4K page of about
  600 emoji 91.5 against 89.1, 24 megapixels of colour noise 111.8 against 124.0, and a dense
  24-megapixel page of text 134.9 against 134.3 (127.5 to 134.9 run to run). The largest increase
  among these medians is 2.4 MiB. The time added is 34 ms on a
  paragraph, 0.3 seconds on coloured code, 0.5 seconds on the dense terminal, 0.6 seconds on a
  4K screen and 1.4 seconds on the 4K emoji page. The dense 24-megapixel page is above the 128
  MiB budget on the nightly head too.

## Known limits

- On #2076's sweep of 206 real desktop captures, #2085 took false phone matches from 1,127 to 590
  with recall unchanged. What remains is mostly bare IDs in table columns (process IDs in `ps` and
  `pstree`, inode numbers in `stat`, bare order numbers). Without column context they look exactly like
  local phone numbers, and a contacts table's phone column gives the same signal, so they stay a
  limit. An SKU whose letter recognition dropped or read as a digit or `(` (`229-6868`, `(520-7452`) is
  a local number's shape and stays one too.
- On the same sweep, two small groups of false matches remain by design.
  An IP address is suggested for a few misread fragments that still read as an address (`0.6.0.6`
  for a listening socket's `0.0.0.0`; 14 matches). An email address is suggested where `ip addr`'s
  interface name (`vethbd22d30@if33`) runs into the text after it so that the whole reads as an
  address (2 matches).
- Recognition can misread. Small, unusual or low-contrast type, superscripts and a busy background
  produce errors. Check what you paste.
- A capture with a lot of text is returned cut at the 16 second budget and marked as cut.
- A rotated Micro QR code at 3 pixels a module is not read. The same code unrotated at 3 pixels, or rotated at
  5 pixels, is read.
- A code with no quiet zone, such as a dark one that a white page touches, is not read. The same
  code with a black frame is. On the busy multi-code page the original read 3 of 4 codes and the framed
  page 4 of 4. Of 183 contract-safe code fixtures, 182 decoded.
- Quick redact suggests only. `name` and `list` find only the spellings described above, so a
  nickname or, outside a home folder's path, a misread beyond the folds is missed. A hit covers the whole
  word box, so more than the name is covered. A pattern that
  backtracks too long is skipped and named. A number made of repeated digits is miscounted by recognition (a
  16-digit card number of repeated digits at 13 px was counted wrong at every scale tried), and a card
  number read with one digit too many is found only when it is printed in groups and the extra digit
  repeats the one beside it (#3028), so those can be missed. Held-out pages
  covered 303 of 304 items.
- On d69's real-recognition corpus (660 pages with a token ending a line above two card lines,
  in 12 fonts, 11 sizes and 5 backgrounds), 139 more second card lines were left uncovered after
  #1863 (#1856) than before. Recognition had misread those card numbers so they fail the Luhn check, and the
  token's match used to take them in. The same misread card elsewhere on a page was missed
  before too. In that corpus, the pages where one match spanned two kinds fell from 660 to 41,
  and the items not found as their own kind from 1,360 to 285.
- A mark's padding, about a quarter of the matched row's recognized box height above and below,
  can touch ink of a tightly set line below. In the #1863 terminal fixture on m74 and k72 it
  touched 8 ink pixels at the top of "later", and "later" stayed readable on both hosts.
- A tall two-column page below 4 megapixels is read as one block, and a banded image has no global
  multi-column order.
- One extra timing run of the AppImage on k72 had a selector that did not finish within 40 seconds before
  any helper started. No frame was kept and the cause is unresolved, product or selector readiness. It did
  not recur in a repeat of five paragraph runs with selector frames kept, which completed in 273.7 to 440.2
  ms.
- The hotkey-to-selector time of the other captures was measured twice with different results (see
  [performance and memory](#performance-and-memory)), and the larger study does not resolve a difference.
- On d69, Copy text from the first KDE session after installing the package returned `capture_permission`
  until the session was set up again: a fresh login and a refresh of the KDE application menu cache in the
  session's own environment (`XDG_MENU_PREFIX=plasma-`), and a restart of the KDE portal services. The driver
  had omitted that variable and generated the wrong `applications.menu` cache. Which of the steps was needed
  was not isolated.
- **Pages in another script (#1981).** The sensitive-text check on everyday non-Latin pages still
  asks on some captures. ria.ru's and qq.com's menus, read confidently in English and then correctly
  in Russian or Chinese, keep their English reading for Quick redact, because the second reading
  can't tell a credential on a mixed line from garbage. On one ynet capture OSD named the Hebrew page
  Cyrillic, so its reread was discarded, and Thai (thairath.co.th) gave OSD no script. On 4 of the
  sweep's 1,611 Latin captures (YouTube, Walmart, Steam, Home Depot), garbled lines, most likely
  pictures or ornaments read as letters, were read again in another script and kept, against the
  research's finding that a wrong script rises at most 12 points; none of their prompts changed.
  Choosing the page's language in Settings → Text & redaction → Text recognition reads such a page in it from
  the first pass, with no check and no prompt from English garbage.
- Forced delivery of an obsolete editor result, one that arrives after the revision changed, was not
  driven on a live desktop. A test in CI covers it.
- `history.qr` with `show` has no agent close for the window. A second show replaces it, and
  closing History closes it.
- With the matching kind chosen, Quick redact and the upload check can leave these visible. Each was found by
  the [sensitive-text fuzz harness](https://github.com/putgd/lab/blob/main/docs/fixture-checks.md#quick-redact) (#1931) and kept as a limit:
  - An IP address that recognition misreads: a comma read for a dot (`192.168,36.135`), a digit
    inserted (`192.168.408.230`), or a character inserted into an IPv6 group so that it is longer than four
    (`fdOO0::2efb` for `fd00::2efb`). In 6,500 rendered scenes this left 270 addresses visible, mostly in 11 to
    13 px monospace logs.
  - Text that recognition doesn't find at all. Grey text on light grey at about 2.6:1 contrast is often not
    read, though people can read it (it is below the WCAG minimum), so nothing in it is checked.
  - A phone number in a right-to-left paragraph with no direction marks. It is shown with its digit groups in
    reverse order (`5388 555 (210) 1+` for `+1 (210) 555 5388`), and only part of it is covered.
  - One-time codes, unlabelled licence and product keys, a card's CVC, and the path of a share link. No built-in rule
    looks for them, since none has a shape of its own (labelled license, product and activation keys are covered
    under **Labels**, #3780); a word or pattern in the user's redaction list can still find an unlabelled one.
- Emoji with no colour (👀, 💀, 🖤, 🤍 and 💬 as Noto draws them) are not found. In desktop
  acceptance, 🇬🇧 at the tested editors' default size and Noto's ☕ on white at 150% zoom were
  missed too. Plain-shape emoji (🔴, 🟩, keycaps, ➡️) are never named, and emoji that an app
  draws in its own design are named only where they look like Noto's or Twemoji's. Neighbouring
  skin tones, and the man, woman and person forms of one emoji, are sometimes swapped at text
  size. See [emoji](#emoji).
- Searching History by recognized text, recognition in the background, automatic background
  model downloads, in-app Tesseract language downloads, translation, handwriting, linear barcodes
  and PDF417 are out of scope as final decisions. (A separate copy of PP-OCRv6 Tiny is downloaded only on explicit user or agent request.)
