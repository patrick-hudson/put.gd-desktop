# Logs and diagnostics

put.gd keeps a persistent log so a failed capture or upload can be worked out
afterwards (#74). This page covers where the log lives, what a record holds, what
is never written, how long files are kept, how unclean exits are reported, and the
diagnostics package a user sends to a maintainer. The `diagnostics` method
([cli.md](../automation/cli.md)) reports the log's current state.

## Location and permissions

The resident writes JSON Lines files to `$XDG_STATE_HOME/putgd/logs/`, which is
`~/.local/state/putgd/logs/` when `XDG_STATE_HOME` is unset or not absolute. Qt's
`QStandardPaths::StateLocation` needs Qt 6.7 and the minimum is 6.4.2, so put.gd
resolves the path itself. The `putgd` state folder and `logs/` are created owner-only
(0700) and must be directories owned by the user; each file is created 0600 with
`O_NOFOLLOW`.

Files are named `putgd-<UTC start, yyyyMMddTHHmmsszzz>Z-<pid>-<sequence>.jsonl`, so
name order is time order. The resident starts a new file when it starts and when the
current file reaches the rotation size. Other files in the folder are never touched.

A second folder, `$XDG_STATE_HOME/putgd/false-alarms/`, sits beside `logs/` and holds
false-alarm reports (see [False-alarm reports](#false-alarm-reports)). It is created
and checked the same way: owner-only (0700), a directory owned by the user.

Only the resident opens log files. Helpers (`putgd-ui`, `putgd-capture`,
`putgd-region`, `putgd-record`, `putgd-s3-worker`, and `putgd-ui --edit-image`)
keep their existing restrictions and write nothing to disk: the resident reads their
stderr and records it, bounded to 64 KiB per helper generation and 2 KiB per line,
then records how each one exited. The resident sets `QT_FORCE_STDERR_LOGGING=1` for
itself and its helpers, so their Qt warnings reach that pipe instead of the journal. The Backblaze B2 worker
(`putgd-b2-worker`, #282) also writes nothing to disk; its stderr is read and discarded,
and its outcome is recorded with the upload or deletion that started it. The custom
uploader worker (`putgd-http-worker`, #1361), the Nextcloud and WebDAV worker
(`putgd-webdav-worker`, #1872), the SFTP worker (`putgd-sftp-worker`, #1871) and
the Google Cloud Storage worker (`putgd-gcs-worker`, #2339) and the Google Drive worker
(`putgd-gdrive-worker`, #2346) follow the same
rule: no log files. The SFTP worker's files are put.gd's own `known_hosts` and its `known_hosts.lock`, written on
**Trust key** and kept, and private temporary known_hosts files and an askpass socket directory,
which it removes; its stderr goes to `/dev/null`. An SFTP destination's server, user, folder and SSH key path are redacted in a package, its profile shows
only whether each is set, and no SFTP error message carries ssh's own output or the server's
status text in the first place.

## Records

Each line is one JSON object:

| Field | Meaning |
| --- | --- |
| `v` | Record schema version, `1` |
| `time` | UTC timestamp with milliseconds |
| `level` | `debug`, `info`, `warning`, `error` or `fatal` |
| `category` | `putgd.app`, `putgd.operation`, `putgd.s3`, `putgd.proton`, `putgd.capture`, `putgd.ui`, `putgd.ipc`, `putgd.settings`, `putgd.history`, `putgd.recording`, `putgd.clipboard`, or a Qt category such as `default` or `qt.qpa.xcb` |
| `process`, `pid` | The process the record describes: `putgd` for the resident, or the helper whose stderr it carries |
| `message` | Text, at most 4096 characters |
| `operationId`, `itemId` | Present when the record belongs to an operation or one of its items |
| `fields` | Structured values, such as an error's `code`, `message` and `details` |

Records at the default level:

- **Startup and shutdown:** `Resident started` with the build manifest (version and
  channel), OS, kernel, architecture, desktop, session type, Qt runtime and compile-time
  versions, platform plugin (`none` for a Core-only resident), resident kind, tray
  availability, storage locations and source capabilities; then `Desktop portal
  availability`; `Resident stopping` and `Resident stopped` with the exit code.
- **Operations:** `Operation accepted` (action, local or upload, provider, profile),
  `Retry accepted`, `Artifacts acquired` (item count, bytes, MIME types),
  `Upload names chosen` (each item's name and naming status), `Upload attempt` (attempt
  number, name, bytes, MIME type), `Upload finished`, `Upload name collision` or
  `Upload failed` (status, elapsed time, whether the outcome is uncertain and the
  error), `Multipart upload completed` (part count, bytes, attempt, elapsed time and
  the completion's `requestId`/`extendedRequestId`), `Uncertain upload reconciled`,
  `Name check failed`, `Incomplete upload aborted` or `Incomplete upload kept` (an
  artifact cleanup's abort of a failed item's multipart upload, with the error when S3
  refused it), `Sharing finished`, and
  `Operation finished` (state, duration since acceptance, bytes, per-status item counts
  and every item error), and `Automatic copy not attempted` (warning: a link was
  available but no automatic copy of it was ever queued; `operationId`, `action`,
  `behavior` and `links`, see #478).
- **Clipboard** (`putgd.clipboard`, #473): one record per copy of an operation's
  result. `Automatic copy finished` follows an upload or local save that copies its
  result on its own; `Copy finished` follows an explicit copy (Activity's **Copy
  result**, `operation.copy`). Both carry `action`, `automatic`, the final
  `copyStatus` (`copied`, `partial`, `failed`, `suppressed` or `no_result`) and the
  copy's own `error` when it failed; an upload's record also has `behavior`
  (`each_link` or `list`), `links` (how many links it had, never the links) and
  `cancelled`. The level is warning when the copy failed, info otherwise. A
  suppressed copy, which the notification and Activity report as "Link not
  copied", adds `suppression`, naming the check that refused it in `guard`:
  - `clipboard_changed`: something else took the clipboard between the invocation
    and the link. `revisionAtInvocation` and `revisionAtDispatch` are the native
    clipboard's change counters at those two moments.
  - `superseded`: an explicit copy or another History action (sharing, a local
    copy) came first. `epochAtInvocation` and `epochAtDispatch` differ.
  - `newer_action`: another capture or share was invoked after this one.
  - `cancelled` or `stopping`: the operation was cancelled, or the resident was
    shutting down.
  - `native_clipboard`: the desktop's clipboard itself took ownership away before
    put.gd's copy was acknowledged; `code` and `message` are its answer.

  The clipboard text is never logged. `history.copyLink` (Activity's **Copy link**)
  writes no record of its own.
  Pictures of the notification and Activity: [evidence](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-23-suppressed-link-copy-473/README.md).
- **Provider errors:** the error's `code`, `message` and `details`. S3 details carry
  `httpStatus`, `serviceCode`, `requestStage`, `sdkRetryable`, `curlCode`, `elapsedMs`,
  and the S3 request IDs `requestId` (`x-amz-request-id`) and `extendedRequestId`
  (`x-amz-id-2`). The same IDs are stored with the item's error in history.
- **Capture failures:** `Capture failed` (warning, `putgd.capture`) with `code`,
  `reason` and `details`. The same reason and details are the operation's error.
  `details.stage` says where it failed (`prepare`, `select`, `acquire`, `cinnamon`,
  `encode`, `resident` or `resident_verify`) and `details.check` names the check, for
  example `png_size`, `png_trailer`, `png_depth`, `png_dimensions`, `service_call` or
  `deadline` for Cinnamon's frames and `sha256`, `png_signature`, `reader_size` or
  `helper_exit` in the resident. Helper failures also carry `action`, `layout` (each
  output's name, native and logical rectangle and density) and `selection`, and
  Cinnamon failures the frame, its output and its rectangle. Never pixels, paths or a
  service's own error text.
- **Helpers:** `Helper started` (pid, generation), each stderr line, `Helper output
  truncated` when a generation passes its bound, and `Helper exited` (exit code),
  `Helper crashed` (the signal Qt reports) or `Helper stopped by put.gd`. The S3
  worker's normal start and exit are debug records, since each request has one.
  Before put.gd kills a helper itself it writes `Killing helper` (warning) with
  `reason`, the deadline or error code: `ui_start_timeout`, `ui_show_timeout`,
  `ui_close_timeout`, `ui_stop_timeout`, `ui_protocol` and the other `ui_*` codes
  for `putgd-ui`, which also gets `phase`, `pendingViews`, `activations` and, for a
  deadline, `deadline` and `deadlineMs`; for `putgd-record`, `recording_stop_timeout`,
  `recording_probe_timeout` or the error that ended the session, with its
  `operationId`. The exit record is then `Helper killed by put.gd` with
  `supervisorKill` `true` and the same `reason`. A SIGKILL put.gd didn't send is
  `Helper killed from outside put.gd` (error, `supervisorKill` `false`): another
  process, such as an OOM killer or a window manager's force quit, ended it. A crash
  never ends in SIGKILL.
- **Encoder banners:** the settings and version lines x265, FFmpeg's encoders and
  OpenH264 print as `putgd-record` opens them (and every line those libraries print
  during the capability probe) are debug records, not warnings. A helper that printed
  any gets one `Encoder banner lines logged at debug level` record with the count.
- **Recordings:** `Recording step` (`from`, `state`, `elapsedMs` since the session was
  accepted), `Recording selector open` (`helper` or `shell`), `Recording helper
  command timed out` (`command`, `timeoutMs`), and `Recording failed` (warning) or
  `Recording cancelled` with the error, the `step` that ended it (a timeout names its
  own: `ready` for the helper's start, or the command), the state, any open selector
  and `elapsedMs`. A timeout's error `details` carry the same `step` and `timeoutMs`.
- **Notifications:** `Notification shown` (`putgd.ui`) for each toast, with a
  `notificationId` counted from 1 in each resident, a `summary` code (the error code
  for a failure, `operation_completed`, `operation_failed`, `recording_budget_stopped`,
  `scroll_height_cap`, `scroll_top_not_reached`, `scroll_blank_stretch`, `scroll_found_again`, `scroll_mismatch`, `scroll_wrong_order`,
  `diagnostics_saved` and so on), the `title` and the text as `notificationText`,
  which a package hashes unless `includeNames` is set. `Tray tooltip changed` is a
  debug record with the tooltip's `title` and `activity` lines.
- **Settings:** `Configuration rejected` with the stage (`load` or `save`), error
  code, JSON pointer and message. The rejected value is never written.
- **IPC:** `Session request rejected` with the method name and code for
  `invalid_request`, `invalid_json`, `request_too_large`, `unsupported_version`,
  `wrong_session` and `unknown_method`. Parameters are never written.
- **Unclean exits:** see below.

### AWS SDK records

The S3 worker installs an AWS SDK log system that writes each record to stderr as
`putgd-aws<TAB>E|W|I<TAB>tag<TAB>text`; the resident stores it with its level in
`putgd.s3`, with `fields.stream` `aws-sdk` and `fields.awsTag`. The level is Warn,
or Info while debug logging is on (`PUTGD_AWS_LOG_LEVEL` passed to the worker).
Debug and Trace log request headers, including authorization data, so no setting or
environment value selects them; anything other than `error` or `info` means Warn.

### Debug logging

`preferences.diagnostics.debugLogging` (see [configuration.md](configuration.md))
keeps debug records from put.gd's categories and `qDebug`. The resident records when
it was turned on in `$XDG_STATE_HOME/putgd/debug-logging.json` and turns it off
24 hours later, patching the setting back to `false`; a restart does not extend it.
`diagnostics.logging.debugLoggingExpiresAt` shows when it ends. `QT_LOGGING_RULES`
still overrides individual categories for developers.

With debug logging on, an S3 multipart upload adds one `Multipart part uploaded`
record per successful part request (`putgd.s3`): `partNumber`, `bytes`, `attempt`,
`elapsedMs`, the `lane` that sent it and how many `lanes` the upload had then, and
S3's `requestId` and `extendedRequestId`, so a slow or retried upload can be traced
part by part with AWS support. These records carry numbers and request IDs only:
never the file name, object key, bucket, endpoint, upload ID or a signed URL, so they
need no hashing in a diagnostics package. The worker sends them in batches of at most
64; past 256 queued records it counts them in an `Upload diagnostics dropped` record
rather than slowing the upload.

Each native clipboard write then also ends in a `Native copy finished` record
(`putgd.clipboard`) with the `writer` (`data-control` on Plasma Wayland and [other Wayland desktops](file-manager-upload.md#copying-the-link), `x11`,
`gnome-helper`), `ok` and the error `code`, nothing else.

## Redaction

Every record is redacted when it is written, whatever its source (structured records,
Qt messages, helper stderr, AWS SDK lines):

- `Authorization` and `Proxy-Authorization` values, to the end of the line.
- `X-Amz-Security-Token`, `X-Amz-Signature`, `X-Amz-Credential`, `Signature=` and
  `Credential=` values.
- Query strings and fragments of URLs (presigned URLs, and Proton share links, which
  carry the share password in the fragment). Scheme, host and path stay.
- Values after secret-like names: AWS secret and session-token names, `password`,
  `passphrase`, `token`, `secret`, `api_key`, `client_secret`, `cookie` and similar.
- `Bearer`/`Basic` credentials, PEM private keys, AWS access key IDs, 40-character
  mixed-case base64 values (the shape of an AWS secret key) and base64 runs of 120 or
  more characters.
- Structured fields named like secrets or content (`password`, `secretKey`, `token`,
  `credentials`, `clipboard`, `text`, `content`, `payload` and similar) lose their value.

No code path logs clipboard text, file or preview bytes, credentials or keychain data.
`tests/unit/test_logging.cpp` checks this with synthetic canaries the way
`test_cli.cpp` checks `synthetic-private` values: an upload of clipboard text that
fails like a denied S3 PUT, helper stderr carrying secrets, and each pattern above.
File names, local paths, buckets, object keys and public URLs are no more sensitive
than the history database, so local logs may contain them.

## A logging failure never blocks an operation

Callers only queue a record; one writer thread does all file IO. The queue holds at
most 4096 records. A full queue, an unusable folder or a failed write (a full disk,
for example) drops the record, counts it in `droppedRecords` and sets `degraded`, and a
write that fails part-way is truncated back so no half record is left. Operations,
helpers and session methods carry on. The next successful write clears `degraded`;
`droppedRecords` keeps counting.

## Retention

| Setting | Default | Limits |
| --- | --- | --- |
| `retention.logDays` | 14 | 1–365 days |
| `retention.logBytes` | 50 MiB (52428800) | 1 MiB–1 GiB |

The current file rotates at 5 MiB, or at a quarter of `logBytes` when that is
smaller (never under 64 KiB). Cleanup deletes files last written more than `logDays`
ago, then the oldest files until the folder fits `logBytes`; the file being written is
kept. It runs when the resident starts, after each rotation, when the settings change
and once a day.

The same two settings also bound the false-alarm reports folder, on its own: the
reports' size is not part of the log files' total (see
[Retention of reports](#retention-of-reports)).

**Clear logs** is the `logs.clear` session method (`putgd-cli logs.clear`, MCP
`clear_logs`) and the **Clear logs…** button in Settings → Advanced → Diagnostics,
which asks first. It deletes every log file, starts a new one with a `Logs cleared`
record and returns `removedFiles` and `removedBytes`. It also deletes every
false-alarm report, including folders a write left half-made, and adds `removedReports` and
`removedReportBytes` to its reply. It checks each removal: when a report folder is still there
afterwards (one holding a file put.gd didn't write), or the reports folder is a link or isn't the
user's own and so isn't touched, it fails with `false_alarm_clear_incomplete`. Its message says the
logs were cleared and the reports were not all removed, and its details carry the counts and
`reportsLeft`. The reports are deleted even when clearing the logs fails: that error
(`logging_unavailable` or `logging_busy`) then also carries `removedReports`,
`removedReportBytes` and, when any are left, `reportsLeft`, and its message says how the
reports went.

## Diagnostics fields

`diagnostics` (and MCP `inspect`) includes:

- `logging`: `available`, `directory`, `files`, `bytes`, `oldestRecord` (time of the
  oldest record kept), `degraded`, `degradedReason` (`unavailable`, `write_failed`,
  `disk_full` or `queue_full`), `droppedRecords`, `retention` (`days`, `bytes`),
  `rotationBytes`, `debugLogging` and `debugLoggingExpiresAt`.
- `loggingDegraded`: the same flag as `logging.degraded`.
- `uncleanExit`: see below.

The figures come from the writer's bookkeeping; `diagnostics` never reads the files.

## Unclean exits

At startup the resident writes `$XDG_STATE_HOME/putgd/running.json` (pid, start time,
version, boot ID) and removes it on a clean shutdown. SIGTERM, SIGHUP and SIGINT
write their number to `running.signal` beside it and then take their default action,
so behaviour on a logout is unchanged. If the next start finds the marker, and its
pid is not a running `putgd`, it records:

- `cause`: `crash` (with `signal` and the handler's `crash` record, logged as an
  error, "The previous resident crashed"), `signal` (with `signal`, logged at info,
  as a logout normally is) or `unknown` (SIGKILL, power loss or a crash the handler
  could not record, logged as a warning);
- `previousPid`, `previousStart`, `previousVersion`, `sameBoot` and `detectedAt`.

The last 10 records are kept in `unclean-exits.json`. `diagnostics.uncleanExit` holds
`detected` (this start found one), `last` and `recent` (newest first).

## Crash records

Every put.gd executable (`putgd`, `putgd-ui`, `putgd-capture`, `putgd-region`,
`putgd-record`, `putgd-s3-worker`, `putgd-b2-worker`, `putgd-http-worker`, `putgd-webdav-worker`, `putgd-sftp-worker`, `putgd-gcs-worker`, `putgd-gdrive-worker`, `putgd-dropbox-worker` and `putgd-catbox-worker`) links a small crash handler (#124,
`src/core/CrashHandler.cpp`) that installs itself before `main`, from the
executable's `.preinit_array`. ld.so runs that before any shared library's
constructor, so the handler is in place before any other code in the process
runs (#211). For SIGSEGV,
SIGBUS, SIGILL, SIGFPE and SIGABRT it runs on an alternate signal stack, walks the
crashing thread's stack with `_Unwind_Backtrace` (called once at startup, so
nothing is loaded or allocated while crashing) and writes, with `write(2)` only:

- the process, pid, thread, build version, signal, `si_code`, fault address and PC;
- each frame's raw address, the module it falls in and its offset in that module;
- for each module named by a frame: its load address, GNU build ID and file.

The module map comes from `dl_iterate_phdr`, collected at startup (and by the
resident again 15 seconds in, after the S3 module and Qt plugins have loaded). A
frame in a library loaded later is still resolved, from `/proc/self/maps` and the
ELF headers mapped in memory. Nothing else is recorded: no registers beyond the PC,
no memory and no variables, so a record holds no user data.

Afterwards the handler restores the signal's previous disposition and lets it
happen, so the process still dies by that signal: the exit status, a core dump,
systemd-coredump and any handler installed earlier behave as before. The handler
records only the first crashing thread; a crash on another thread meanwhile waits
up to two seconds for it.

`sigaltstack` is per thread, and a new thread starts without one. The crash library
therefore defines `pthread_create`, and each executable exports it
(`--export-dynamic-symbol`), so Qt, libstdc++, GStreamer, the AWS SDK and put.gd's
own code all start their threads through it (#156). It wraps the start routine: the
new thread maps a 64 KiB alternate stack with a guard page below it
(`MAP_NORESERVE`, untouched unless the thread crashes) before running the routine,
and unmaps it when the thread ends. A stack overflow on any thread is therefore
recorded, from that thread, including a thread a library starts from its own
constructor before `main` (#211). At that point libc may not have set up `getenv` or
`program_invocation_short_name` yet, so the handler reads `PUTGD_CRASH_HANDLER`,
`PUTGD_TEST_CRASH` and its process name from the arguments and environment that
ld.so passes to `.preinit_array` functions. With `PUTGD_CRASH_HANDLER=0`, or in
sanitizer builds, `pthread_create` passes straight through. The native package
audit rejects a crash-handled program that doesn't export it.

- **The resident** writes its record to `$XDG_STATE_HOME/putgd/running.crash`,
  opened (0600, `O_NOFOLLOW`) when it starts. The next start reads it beside the
  `running.json` marker, so the unclean-exit record gets `cause` `crash` and the
  parsed record, which reaches the log, `diagnostics.uncleanExit` and the next
  package. A clean shutdown removes the file.
- **Helpers** write to stderr, which the resident already collects. Their
  `putgd-crash` lines become one `Helper crash record` (level `error`, field
  `crash`), outside the 64 KiB per-generation output bound, before `Helper crashed`.
  The storage workers (`putgd-b2-worker`, `putgd-http-worker`, `putgd-webdav-worker`,
  `putgd-sftp-worker`, `putgd-gcs-worker`, `putgd-gdrive-worker`, `putgd-dropbox-worker`, `putgd-catbox-worker`) are the exception: their stderr isn't kept, so a worker's crash record
  is lost. The action it was running (an upload, deletion, destination test or setup job) still
  ends with an error, or with an unknown outcome when the worker stopped before answering.

The `crash` object has `recordVersion` (1), `process`, `pid`, `thread`, `version`,
`signal`, `signalName`, `code`, `faultAddress`, `pc`, `time`, `frames`
(`index`, `address`, `module`, `offset`), `modules` (`index`, `loadBias`,
`buildId`, `file`) and `complete` (false when the record was cut short). Offsets
are addresses in the module's own address space, which is what `eu-addr2line`
takes. The raw line format, which `tools/diagnostics/symbolize_crash.py` also
reads, is `putgd-crash<TAB>kind<TAB>...`:

```text
putgd-crash	begin	1	putgd-ui	4242	4242
putgd-crash	version	0.1.1-nightly.312
putgd-crash	signal	11	SIGSEGV	1	0x0
putgd-crash	time	1760918400
putgd-crash	pc	0x55d0c8e41a2b
putgd-crash	frame	0	0x55d0c8e41a2b	0	0x3fa2b
putgd-crash	frame	1	0x7f3a1c2d4e10	1	0x2d4e10
putgd-crash	module	0	0x55d0c8e02000	3c4f...e1	/usr/bin/putgd-ui
putgd-crash	module	1	0x7f3a1c000000	9b2a...07	/usr/lib/x86_64-linux-gnu/libQt6Core.so.6.8.2
putgd-crash	end	2
```

The handler is compiled out of ASan/TSan builds (`PUTGD_SANITIZER`), where the
sanitizers own these signals, and `PUTGD_CRASH_HANDLER=0` turns it off at run
time. It does not replace a handler something else installed first: that one runs
afterwards. Qt installs none outside its test library.

### Development crash trigger

Development builds (`PUTGD_CRASH_TRIGGER`, on unless the build type is a release
type or `PUTGD_RELEASE_TAG` is set) read
`PUTGD_TEST_CRASH=<process>:<segv|abort|ill|fpe|bus|overflow>[:<delay ms>[:worker]]`:
the executable of that name crashes after the delay, on its main thread or, with
`worker`, on a thread of its own. `overflow` recurses until the stack runs out.
Helpers inherit the resident's environment, so one variable crashes the resident
or a chosen helper:

```sh
PUTGD_TEST_CRASH=putgd:segv:5000 ./build/dev/putgd               # the resident, 5 s in
PUTGD_TEST_CRASH=putgd-ui:abort:2000 ./build/dev/putgd           # the UI helper, 2 s after it starts
PUTGD_TEST_CRASH=putgd-record:overflow:1000:worker ./build/dev/putgd   # a stack overflow on a recorder thread
```

Configuring a release build with the trigger fails (and tagged release builds refuse
`BUILD_TESTING=ON`), and the package audits (`tools/releases/audit_native.py`, also run for
AppImage via `validate_inventory`) reject any packaged executable, private runtime library
or ELF file that contains `PUTGD_TEST_CRASH` or any listed `BUILD_TESTING`-only or removed
test hook (`PUTGD_TESTING_HOOKS` / `PUTGD_ENABLE_UNVERIFIED_TEST_MODEL`:
`PUTGD_TEST_FALSE_ALARM_DELAY_MS`, `PUTGD_RECORD_REVIEW_DELAY_MS`, `PUTGD_UPDATE_SYSTEM_ROOT`,
`PUTGD_VERSION_COUNT_URL`, `--unverified-test-model`, as well as removed test/lab hooks). `tests/unit/test_crash_handler.cpp` crashes a child process
with each path (file, stderr, a library loaded later, the trigger) and symbolizes
its frames. It also overflows the main thread, a `std::thread`, a `QThread` and a
thread that a dlopen'd library starts, and checks that every thread gets its
64 KiB stack and gives it back. A linked fixture library
(`tests/fixtures/crash_early_library.cpp`) starts a thread from its constructor,
before the executable's own constructors; the test checks that the thread has its
stack and that overflowing it gives a complete record (#211):

![Before: with the handler installed from a constructor, the library constructor's thread has no alternate stack and its overflow leaves an empty record. After: installed from .preinit_array, the test passes and the record is complete, from that thread, symbolized to overflowInEarlyThread](https://raw.githubusercontent.com/putgd/put.gd-evidence/874703b35562c732268c6fe0bc9b42614ffda928/records/crash-early-threads-211/crash-early-thread-before-after.png)

### systemd-coredump (option B)

Where `coredumpctl` exists, a package also holds `coredumps.json`: for the newest
five crashes of put.gd executables in the package's window, the time, pid, signal,
executable, storage state and the text stack trace systemd-coredump already made
with elfutils, keeping only its `Module ... build-id` and frame lines. The command
line, environment, host name and unit are left out, and the core file itself is
never read or included, since it holds process memory. Fedora installs
systemd-coredump by default; Debian, Ubuntu and Mint usually do not, and then
`coredumps.json` says `available: false`.

## Kept debug symbols

Release builds compile with `-g` and, when each product binary links, move its
debug information to `<binary>.debug` (`objcopy --only-keep-debug`, then
`--strip-debug --add-gnu-debuglink`), before the install step hashes the S3 module
or the AppImage inventories its files (`PUTGD_SPLIT_DEBUG`: `AUTO` splits Release
builds, `ON` any build type, `OFF` none; see [build.md](../release/build.md)). Packages carry
only the stripped binaries, with their GNU build IDs.

Each package job then runs `tools/releases/debug_symbols.py stage`, which checks
every product binary's `.debug` file (same build ID, a debug link, debug sections
only in the `.debug` file) against the binary the package installs, and stages the
files by build ID. Each build uploads `debug-symbols-LABEL` as a separate Actions
artifact for 90 days, with `debug-symbols-LABEL.tar` and its JSON manifest.
The tar contains `.build-id/<2 hex>/<rest>.debug`; the manifest binds each file
to the installed binary, source identity and checksum. The release notes link
the exact producer run. These symbols are not copied into the public release or
downloaded by downstream package jobs.

Older releases retain their combined `putgd-VERSION-debug-x86_64.tar.zst` assets,
including their `.dwz` shared files. Keep those extracted trees together. New
per-build archives retain their compressed debug sections and need no cross-build
DWARF deduplication. Export symbols privately before the 90-day artifact expiry
when they need to be retained longer.

## Symbolizing a crash record (maintainers)

1. Get the records: the package itself, a log file, `running.crash`, or helper
   stderr all work.
2. Get the debug files for the build in the record (`version`, and each module's
   build ID): use the exact producer run linked in the release notes, selecting
   the package label (`appimage`, `ubuntu24.04`, `ubuntu26.04`, `debian13`, `fedora44`, `fedora45`, `archlinux`).

   ```sh
   gh run download RUN_ID --name debug-symbols-appimage --dir debug-artifact
   mkdir debug
   tar -xf debug-artifact/debug-symbols-appimage.tar -C debug
   ```

   Check the accompanying JSON manifest against the package/source identity.
   For older releases, download their `putgd-*-debug-x86_64.tar.zst` release asset
   and extract it with `tar --zstd -xf` instead.

   For a local build, the build tree itself holds `<binary>.debug` files
   (configure with `-DPUTGD_SPLIT_DEBUG=ON`, or use a Debug build's binaries).
3. Symbolize. The script finds each module's debug file by build ID in the
   extracted asset, then asks debuginfod for distro libraries such as Qt and glibc:
   `debuginfod-find` when it is installed, otherwise the servers in
   `DEBUGINFOD_URLS` (or `/etc/debuginfod/*.urls`) directly over HTTPS, cached in
   `~/.cache/putgd-debuginfod`. Fedora, Debian and Ubuntu run servers; use the one
   for the distro the record came from, such as `https://debuginfod.debian.net`,
   `https://debuginfod.ubuntu.com` or `https://debuginfod.fedoraproject.org`, or
   `https://debuginfod.elfutils.org`, which federates several:

   ```sh
   python3 tools/diagnostics/symbolize_crash.py putgd-diagnostics-20261020-101500Z.zip --debug-dir debug
   ```

   By hand, each frame is one lookup in the module's debug file, which finds the
   build's shared `.dwz` file by its relative link. Frame 0 is the faulting
   instruction; the others are return addresses, so look up `offset - 1`:

   ```sh
   eu-addr2line -f -C -i -e debug/.build-id/3c/4f...e1.debug 0x3fa2b
   llvm-symbolizer --obj=debug/.build-id/3c/4f...e1.debug 0x3fa2b
   debuginfod-find debuginfo 9b2a...07    # a distro library's debug file
   ```

   `eu-unstrip -n --core` is not needed: the record already names each module's
   build ID and offset.

## False-alarm reports

The sensitive text panel can be wrong. When it flags something that isn't sensitive,
**Not sensitive** saves a false-alarm report: the image as it was checked, the image
with the suggested covers, and a `report.json` with everything about the capture and
the check that a maintainer needs to see why it was flagged (#2134). The panel and
editor side is in [text recognition](text-recognition.md#the-prompt). This section
covers what is written, where, for how long and who can read it.

A report is saved only when the user selects **Not sensitive**, once for each prompt (a
file selection can ask once per file). Nothing else creates one. `putgd-cli` and MCP do the same through `operation.reportFalseAlarm`.

### Location and files

Reports are in `$XDG_STATE_HOME/putgd/false-alarms/`, which is
`~/.local/state/putgd/false-alarms/` when `XDG_STATE_HOME` is unset or not absolute,
beside `logs/`. Each report is one folder named
`putgd-false-alarm-<UTC yyyyMMddTHHmmsszzz>Z-<8 hex>/`, so name order is time order. The
folder is 0700 and its files are 0600. The resident writes it under a hidden name and
renames it whole, so a half-written report never shows up. The reports folder must be a
directory of the user's own and not a link; it is checked before it is made owner-only,
and a folder that fails the check is never followed for saving, retention, Clear logs,
listing or packaging. Only the resident writes
there. The editor helper hands the files over through its private staging, the way
**Copy image** does. The code is `src/app/FalseAlarmReports.*` and
`src/editor/FalseAlarmReport.*`.

| File | Contents |
| --- | --- |
| `original.png` | The image exactly as it was checked, byte for byte and lossless. A JPEG file from the file manager is `original.jpg`. |
| `covered.png` | The image with every suggested cover, as the panel's preview shows it. From the editor, the covered image as the check left it, not later edits. |
| `report.json` | The details below. |

### report.json

`schemaVersion` is 1 and `kind` is `false_alarm`. Boxes are `[x, y, w, h]` in the image's
own pixels.

| Field | Contents |
| --- | --- |
| `name`, `created`, `operationId` | The folder name, the UTC creation time and the capture's operation |
| `prompt`, `reportedFrom` | The prompt number, and `prompt` or `editor` for where **Not sensitive** was selected |
| `build` | put.gd's build manifest: version, channel and the rest |
| `environment` | `desktop` (each part of `XDG_CURRENT_DESKTOP` that is a known desktop name, `unknown` otherwise), `sessionType` (`x11`, `wayland`, `tty`, `mir` or `unknown`), the OS `ID` and `VERSION_ID` (`unknown` when not a plain token), kernel, architecture and `qtRuntime` |
| `capture` | `action` (`region`, `window`, `monitor`, `desktop`, `scroll`, `clipboard` or `files` for the file manager's **Upload with put.gd**), `source` (`capture`, `clipboard` or `file`), `mode` (`prompt` or `report`), `format` (`png` or `jpg`), `bytes`, `devicePixelRatio` when known and, for a selection with more than one checkable image, `file` such as `2 of 3`, counted among the selection's PNG and JPEG files only. Never a file name in this field |
| `image` | `width` and `height` |
| `settings` | `sensitiveTextCheck` (enabled, and each kind `off`, `warn` or `redact`), `textRecognitionEngine` (`tesseract` or `paddle`), `textRecognitionLanguages`, `unhingedMode`, `quickRedact` as `{terms: N, patterns: M}` counts only, `captureStyle` on or off, `keepLocalCopy`, and `destination` as `{provider}` only |
| `check` | `found`, `covered`, `complete`, `reason`, `codes`, `categories` and `automatic` |
| `recognition` | `engine` (`name` `tesseract` or `paddle`, `version`, `scale`, `bands`, `banded`), `languagesUsed`, `languagesSkipped`, `detection`, `truncated`, `engineStartMs`, `recognizeMs`, `totalMs`, `cropOffset`, and how many `candidates` and `codes` were read. `scale` is the largest scale a panel was read at, so 2 means read at twice the size. Boxes are already mapped back to the image's pixels |
| `findings[]` | Each match: `kind`, `automatic` (covered without asking), `rule`, `text` (the recognized text of the match), `words` (indexes into `words.list`), `lines`, `box`, `marks` (the cover rectangles placed), `covered` and `confidence` as `{lowest, mean}` |
| `words` | `total`, `listed`, `omitted` and `list[]` of `{text, box, confidence, line, second}`: every recognized word. Past 50,000 words, or when the helper's compact JSON would pass 8 MiB, only the words on each match's lines and two lines either side; if that is still over, only the matched words themselves, halved until it fits. 8 MiB is the helper's trimming target; the hard limit is the transport's 9 MiB (`EditorJob::maximumReportJsonBytes`), past which the resident refuses the report with `edit_output_invalid`. Findings are never cut, so one whose findings alone pass 8 MiB is saved if it stays under 9 MiB. A finding's `words` index points into `list`, or is `-1` for a word left out |
| `codes[]` | QR codes covered by Quick redact: `kind` (`otp`, `wifi`, `key`, `payment`, `card`, `email`, `phone`, `ip`, `name` or `list`) and `box`, never their content |
| `files[]` | `name`, `bytes` and `sha256` of each picture |

`rule` names what matched: `email`, `card`, `ip.v4`, `ip.v6`, `phone`, `name.account`,
`name.prompt`, `name.home`, `list.word`, `list.pattern.<n>` (the 1-based position of the saved
pattern, never the word or pattern itself), and for keys `key.<source>`, several
joined with commas: `key.pem`, `key.jwt`, `key.prefix.<n>` (the index of the known token
prefix), `key.run` (an unbroken hex or base64 run), `key.structural`, `key.labelled`,
`key.command` and `key.two_factor`.

The resident never stores the helper's JSON as it came: it rebuilds `report.json` field
by field from the schema above, each value of its type and within its length (a finding's
text 4,096 characters, a word's 512), and drops anything else. The check's `found`,
`covered`, `complete` and `reason` are the resident's own, as the check reported them, and
so are the counts its log records carry. It takes a report only from a check waiting at its
prompt, or in the editor that check opened, asked from that place, with something found or
covered. The original is the resident's own staged input, checked against its digest on the
bytes it saves.

The report's own configuration fields hold no destination label, bucket, address,
credentials, keys, tokens or links, no saved Quick redact word or pattern (counts only),
no QR code content and no file name. The pictures and the recognized text are another
matter. `original.*` holds the capture's pixels unredacted: whatever it showed (a
credential, a link, a name, a file name, a word from the redaction list) is in it, and a
PNG or JPEG file from the file manager keeps whatever metadata its bytes carry, since the
original is saved byte for byte. `covered.png` has the suggested covers over it. The
recognized text, in the words and in each finding's text, can hold secrets too, though
recognition can miss or misread text, so it isn't a full account of what the picture
shows.

### Retention of reports

Reports use the settings in [Retention](#retention) and apply them to the reports
folder on its own, apart from the log files' total. Reports created more than
`retention.logDays` ago (by the UTC time in their folder name) go, then the oldest until
the folder fits `retention.logBytes`.
The newest report always stays, even when it alone is over the limit. This runs after
each save, when the resident starts, when the settings change and once a day. A report
is saved even for a huge original. The package's allowance then decides whether it is
included. **Clear logs** deletes every report.

The log records the outcome and never the content: `False alarm report saved`
(`operationId`, the report name, `bytes`, `pruned`, and the found and covered kinds
with counts) or `False alarm report not saved` (the error), `False alarm reports removed
by retention` and `False alarm reports cleared`.

`diagnostics.falseAlarms` (MCP `list_false_alarm_reports`) lists the reports without
their pictures or text: `directory`, `reports` (newest first, each with `name`,
`created`, `bytes`, `operationId`, `reportedFrom`, `found` and `covered`), `count`,
`bytes` and `retention` (`days` and `bytes`).

In test builds (`PUTGD_TESTING_HOOKS`, `BUILD_TESTING=ON` with an empty `PUTGD_RELEASE_TAG`),
`PUTGD_TEST_FALSE_ALARM_DELAY_MS` (clamped to `0–60000` ms) delays false-alarm report
preparation in `putgd-ui` so integration tests can cancel a capture mid-report; release
builds compile it out.

### An exception to the diagnostics rules

Diagnostics never contain pixels or recognized text (see "Never included" under
[Contents](#contents)), and [text recognition](text-recognition.md#privacy) says the
check never stores recognized text. A false-alarm report breaks both rules on purpose.
Patrick approved it on #2134:

> I should be able to click a button that marks it as a false flag, and in that data it
> captures a snapshot to debug logs of the image itself (with the actual image saved, I
> know this violates one of our rules, but I need this info for debugging), it also
> captures the screenshot as it's redacted, and it captures all the relevant details
> around the capture into this debug file. That gets saved on disk where normal diag logs
> go, and then it's included in the diag logs that get exported from settings.

A report holds real screen content: the pictures, and the recognized text of each
finding and of the page's words. If the user marks a real secret as not sensitive, that
secret is in the report. The exception has these bounds:

- Only an explicit **Not sensitive** (or `operation.reportFalseAlarm`), once per prompt, creates a report. Nothing else
  does.
- Only the resident writes one, beside the logs, owner-only.
- Log retention applies, with the newest report always kept, and **Clear logs** removes
  every report.
- No saved list word or pattern, destination detail, credential, link, QR code content
  or file name is in a report's configuration fields. The pictures and recognized text are
  unredacted and show whatever was on screen, and an original file keeps its own metadata.
- A package holds reports only when asked for: Settings' dialog, which says so before
  saving and asks for the reports its preview named, or an explicit `falseAlarmReports`
  (CLI `--false-alarm-reports`, MCP `include_false_alarm_reports`). History's, the tray's
  and the error log's **Save diagnostics** hold none. Reports have their own 64 MiB
  allowance.

## Diagnostics package

One `.zip` a user can send to a maintainer, who can then work out what happened.
It is created through the session method `diagnostics.bundle` (CLI and MCP), the
**Create diagnostics package…** dialog in Settings, or **Save diagnostics for this
upload** on a failure notification or a failed History row (see
[Settings and notifications](#settings-and-notifications)). It is always saved
locally first; it can then be uploaded to a working destination (see "Uploading a
package" below).

```sh
putgd-cli diagnostics.bundle [--operation ID] [--since 7d] [--include-names] [--output PATH] [--false-alarm-reports] [--upload [--profile ID] [--copy-link]]
```

The flags map to the JSON parameters `operation`, `since`, `includeNames`,
`output`, `upload`, `profileId` and `copyLink`; MCP `create_diagnostics_bundle`
takes `operation_id`, `since`, `include_names`, `output`, `preview`, `notify`,
`upload`, `profile_id` and `copy_link`. Three more JSON parameters:

- **`preview`:** `true` returns what the package would hold and writes nothing:
  `files`, `redaction`, `scope` (`from`, `to`, and `operationId` or `since`),
  `operations` (a count) and `operationList` (each one's `id`, `action`, `state`,
  `created` and item count), `logRecords`, `droppedLogRecords`, `falseAlarmReports`, the `folder` it would
  be saved in and `defaultFolder`. The Settings dialog shows this before saving.
- **`notify`:** `true` makes the resident post a **diagnostics saved** notification
  with **Show in folder** after saving. Not together with `preview`.
- **`falseAlarmReports`:** `true` adds the [false-alarm reports](#false-alarm-reports).
  The default is `false`, so a package holds none unless asked: History's, the tray's and
  the error log's saves never hold reports. The CLI flag is `--false-alarm-reports` and the
  MCP parameter is `include_false_alarm_reports`. A list of report names instead holds at
  most those (of the ones the window or operation would take), and an empty list none: the
  Settings dialog's preview asks with `true`, and its save sends the names that preview
  counted, so the package holds no report its notice didn't count. It can hold fewer: each
  report is checked again when the package is saved. One no longer whole or no longer
  fitting is left out and counted (`invalid`, `omitted`); one deleted since the preview
  (by retention or Clear logs) is simply gone and isn't counted anywhere.

A preview writes nothing, so it takes none of `upload`, `profileId` and `copyLink`.

- **`operation`:** package that one operation, with the log records from ten minutes
  before it was accepted to ten minutes after its last record, and, when asked for, that
  operation's false-alarm reports. `since` is ignored.
- **`since`:** without `operation`, the failed, partial and interrupted operations
  created in this window, and, when asked for, the false-alarm reports created in it, together with completed uploads whose link did not reach
  the clipboard (`copyStatus` `suppressed`, `failed` or `partial`, or `no_result`
  while an item still has a link; #473), newest first, at most 50, and the window's
  log records. `1m` to
  `365d` with `m`, `h` or `d`; the default is `7d`.
- **`includeNames`:** keep file names, object keys, URLs, buckets, endpoints and
  labels. Without it they are hashed.
- **`output`:** an absolute `.zip` path, which must not exist yet (a package never
  replaces a file), or an existing folder. The CLI makes a relative path absolute.
  The default is `<archive root>/diagnostics/`, `~/Documents/put.gd/diagnostics/`
  unless the archive root was changed.

Packages are named `putgd-diagnostics-<UTC yyyyMMdd-HHmmss>Z.zip` and written 0600.
The reply gives `path`, `bytes`, `sha256`, `redaction` (`hashed` or `names`), `files`,
`operations`, `logRecords`, `droppedLogRecords`, `falseAlarmReports`, `defaultFolder` and `pruned`. One
package is built at a time (`diagnostics_busy`); other errors are
`operation_not_found`, `diagnostics_output_exists`, `diagnostics_output_unavailable`
and `invalid_request`.

### Contents

| File | Contents |
| --- | --- |
| `manifest.json` | Package `schemaVersion` 1, creation time, build manifest, `redaction`, `scope` (operation or window), every other file's path, size and SHA-256, log record counts (`records`, `eligibleRecords`, `droppedRecords`) and the size limit |
| `environment.json` | `/etc/os-release` `ID`, `ID_LIKE`, `VERSION_ID`, `VERSION_CODENAME`, `VARIANT_ID`; kernel; architecture; desktop and session type; Qt compile-time and runtime versions; platform plugin and resident kind; tray and portal availability; locale; screen count with each screen's device pixel ratio and logical DPI (no pixels); total RAM; free bytes under the data folder |
| `diagnostics.json` | The current `diagnostics` output, including each helper's `lastExit`, `logging` and `uncleanExit` |
| `config.redacted.json` | The accepted settings. Credential references are reduced to their `mode`, a Proton share-password reference likewise. Buckets, endpoints, public URL bases, labels, Proton folder names and IDs are hashed; region, storage class, ACL mode, timeouts and other options stay. Archive folders keep their shape below `<home>`. `preferences.quickRedactTerms` and `preferences.quickRedactPatterns` (the user's own Quick redact words and regular expressions) are always replaced by `{"count": N}`, with or without "include names", so no word or pattern is in the package |
| `coredumps.json` | systemd-coredump's text stack traces for put.gd executables in the window, or `available: false` (see "systemd-coredump" above); never a core file |
| `operations.json` | Each operation's ID, action, state, phase, creation time, cancellation, copy status, provider, profile and error, and per item its ID, MIME type, category, size, name, upload name, upload/share/remote status, phase, local-copy status, error (with HTTP status, provider code and S3 request IDs), object key, direct URL and the number of upload attempts in the log window |
| `logs/putgd.jsonl` | The log records in the window, oldest first, with the package redaction applied |
| `false-alarms/<name>/original.png` (or `original.jpg`), `covered.png`, `report.json` | Each [false-alarm report](#false-alarm-reports) in the window, or for `operation` that operation's reports. Every file is in the manifest with its size and SHA-256. Hashed mode doesn't sanitize reports: the pictures, the recognized text and the original's own metadata go in as saved |

The package is at most 20 MiB without false-alarm reports. The other files go first;
the log records fill the rest, newest first, so when it would go over, the oldest
records are dropped and counted in `droppedRecords`. False-alarm reports have their own
allowance of 64 MiB on top, so they never push out log records. Whole reports go in,
newest first. One that doesn't fit is counted as omitted, and an older, smaller one may
still fit. Only a whole report goes in: `report.json`, `covered.png` and exactly one
original, each picture with the size and SHA-256 `report.json` records; any other is
counted as `invalid` and left out. `manifest.json`, the reply and the preview carry
`falseAlarmReports`: `included`, `omitted`, `invalid`, `eligible`, `bytes`, `maximumBytes`,
`requested` and `names`. Reports are read and checked when the package is saved, not
when it is previewed, so a saved package can hold fewer than its preview counted; the
Settings dialog's result after saving says how many it holds when it holds any.

**Never included:** credentials, secrets or tokens, keychain data, signed URLs,
artifact or preview bytes, screenshots, clipboard content, recognized text, Quick redact's
saved words and patterns, and the raw `history.sqlite` and core dumps. The one exception
is a [false-alarm report](#an-exception-to-the-diagnostics-rules), in a package that asked
for reports, which holds the pictures and recognized text of a capture the user marked
**Not sensitive**.

### Redaction in packages

On top of the log's own redaction, which applies again:

- Known folders become placeholders in both modes: `<config>`, `<data>`, `<state>`,
  `<runtime>`, `<archive>` and `<home>`.
- Without `includeNames`, each file name, upload name, object key, URL, bucket,
  endpoint, label, notification text and Proton ID becomes `<kind:hash>` (names, keys and paths keep
  their extension, as in `<name:3f2a9c1b7d0e.png>`), and so does the rest of any path
  below `<home>` or `<archive>`. The hash is an HMAC with a key made for that package
  and never stored, so one value has the same token throughout a package, which lets
  a maintainer follow a file across records, but tokens can't be matched across
  packages or guessed from likely names. put.gd's own GitHub release links stay.

`tests/unit/test_diagnostics_bundle.cpp` checks the contents and hashes, the size
limit, the default-folder rules and that synthetic secrets, clipboard text, credential
references and names stay out of a hashed package.

### Uploading a package

With `upload` (#123), the saved package is then sent to a destination so the
user can pass on a link instead of a file. The local copy is never affected: a
skipped or failed upload still answers successfully with `path`, plus
`uploadError` saying why.

- **Which destination:** `profileId`, or the default capture destination (the
  region capture's upload destination, else the first action that uploads).
- **"Working" check:** the destination's most recent finished upload must not have
  failed with a credential or configuration error (a `credential_*` or `config_*`
  code, an authentication or permission denial, a missing or invalid bucket, a
  region mismatch, Proton setup or account errors) with the destination's current
  settings and credential reference, unless a Test connection has passed since
  (changing the settings, or entering new credentials and pressing Test connection,
  clears it), and its **Test connection**
  must pass now with the credentials already loaded. An S3 Test connection writes
  and removes a small test object, as on the destination's page. A passing check is reused for 10
  minutes while the settings revision stays the same, so the dialog's check and the
  upload test the destination once.
- **Upload:** through the normal operation pipeline as one item of an internal
  `diagnostics` operation, named `putgd-diagnostics-<uuid>.zip` (a random UUID, not
  the operation's) whatever the naming templates say. A name clash renames, never
  overwrites. The package is not archived a second time, and its link is copied
  only with `copyLink`.
- **Sharing:** on S3, R2, B2 and GCS in public mode the link is the object's public URL:
  on a public-read bucket anyone with the link can download the package. On S3/R2 presigned,
  B2 authorized and GCS V4 signed destinations the warning reflects the destination's
  `linkValidityDays` expiry (and the package should still be deleted from History when no
  longer needed). On Proton Drive the share link
  expires after 7 days: Proton reported a link created at 17:48:43Z expiring
  7 days later, and the link opened without a Proton session (checked live
  on 2026-10-20, [evidence](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-20-round10-proton/README.md)).
  On Catbox the warning says anyone with the link can download the package until it is deleted
  in History, and on Litterbox until Litterbox deletes it at the destination's expiry, which can't
  come sooner. An anonymous Catbox destination is refused, and nothing is uploaded
  (`diagnostics_destination_unsuitable`), because the package could never be deleted.
  `diagnostics.uploadTarget` answers `available: false` with that reason.
- **History:** the upload is an ordinary history entry (operation action
  `diagnostics`). On S3 it can be deleted from the destination like any upload.
  Proton refuses remote deletion (`unsupported_capability`), as for every
  Proton upload; use **Revoke link** to end URL access, and delete the file in
  Proton Drive if needed. Later packages
  leave a successfully uploaded package out, its operation and its log records;
  one whose upload failed stays in, like any failure.

The reply adds `upload` (`profileId`, `label`, `provider`, `publicLink`,
`warning`, `shareExpirationDays` for Proton, `operationId`, `historyId`, `name`,
`state`), and `link` (with `linkCopied` when asked), or `uploadError`:

| Code | Meaning |
| --- | --- |
| `diagnostics_no_destination` | No action uploads anywhere; the package is local only |
| `diagnostics_destination_failing` | The last upload to this destination failed with a credential or configuration error (`details.lastError`, `details.operationId`); fix it in Destinations first |
| `diagnostics_destination_unavailable` | Test connection failed (`details.error`) |
| `diagnostics_destination_unsuitable` | The destination is Catbox with anonymous uploads, whose files can't be deleted (`details.profileId`); choose another destination, or switch it to uploads with the userhash |
| `diagnostics_link_unavailable` | Uploaded, but the destination gives it no link (an S3 profile without a public URL) |
| a provider code | The upload itself failed, such as `s3_permission_denied`; `details.operationId` names the operation |

`diagnostics.uploadTarget` (`putgd-cli diagnostics.uploadTarget '{"profileId":"..."}'`,
MCP `get_diagnostics_upload_target`) runs the same check without a package and
answers `{available: true, profileId, label, provider, publicLink, warning,
shareExpirationDays?}` or `{available: false, reason, message}`. Settings' dialog
uses it to offer the upload (see below).

### The default folder

`<archive root>/diagnostics/` belongs to put.gd. After saving a package there, put.gd
deletes the packages beyond the newest 10 and any older than 30 days, matching only
its own `putgd-diagnostics-*.zip` names. A package saved anywhere else is never
deleted, and other files in the folder are left alone.

## Error log

Every error put.gd reports is also kept in an error log (#1753), so it can be looked
at later instead of only while a notice is on screen. **Settings → Error log** shows
it, and `errors.list` reads it ([cli.md](../automation/cli.md#error-log)).

### What it records

An entry is added for:

- an operation that ends failed, partial or interrupted: one entry for each file whose
  upload failed or whose outcome is unknown, one for a file that uploaded but whose share
  link wasn't made, one for a local copy that failed (also after Retry local save), and
  one for the operation itself when no file says more (a capture, recording, Copy text or
  diagnostics upload that failed before it had files); a link the upload couldn't copy,
  as one entry with the copy's own error. An explicit Copy result changes only that
  copy entry. Entries are taken from the operation's committed result, never read back
  later, so a newer attempt can't hide them;
- a deletion item that ends failed, unknown, changed, with a version left behind or
  not safely removable, and a share link change that fails;
- a Test connection, credential read or store, or Proton account step that fails;
- a refused session call that stands for a person's action: copying a link or image,
  a QR code or Copy text, sharing, unlocking credentials, preparing, confirming,
  retrying or cancelling a deletion, Retry, Retry local save, cancelling an upload,
  Upload with put.gd, recording commands, a diagnostics package, a false-alarm report, saving settings,
  clearing History or temporary files, and `action.invoke`. Malformed requests, busy
  or not-yet-ready answers and closed windows are left out. The reply's
  `details.errorLogId` names the entry;
- a refusal only the file manager's upload client knows of, such as no files selected,
  which the client hands to the running put.gd;
- the failure notifications nothing above covers: a refused capture or upload action
  (**Upload files…** and albums from the tray or a hotkey included), an Imgur hand-over
  whose image didn't reach the clipboard,
  a scrolling capture's warning, a recording stopped by its size budget, uploads a
  cleanup had to leave, History results that couldn't be saved, a diagnostics package
  that couldn't be saved or shown, a file manager menu problem and desktop setup
  notices;
- failures put.gd's own window finds without the resident (Save as, a browser or folder
  that won't open), through `errors.record`, which `putgd-cli` refuses.

Each entry has `id`, `time` (its latest occurrence), `firstTime`, `occurrences`,
`kind` (`upload`, `capture`, `recording`, `local_save`, `copy`, `deletion`,
`share_link`, `destination_test`, `destination_setup`, `credentials`,
`settings_save`, `text_recognition`, `diagnostics`, `history`, `desktop_setup` or
`other`), `action` (the operation's action or the step), `code`, `title` (the
message's first sentence), `message`, `details` (what put.gd already recorded: HTTP
status, S3 request IDs, stage, deletion or link status and so on), the IDs it is about
(`operationId`, `historyId` and `itemId`, `deletionId`, `sharingId`, `setupId`,
`profileId`), `itemName` and `destination` (looked up in the history database and
settings when it is recorded, not from what a window shows), `provider`,
`nextSteps`, and `resolved`. A list adds the item's current name, `previewPath` and
`itemPresent`.

The same problem again within 10 minutes (same kind, subject and code) updates its
entry and counts it in `occurrences` instead of adding a row.

### Resolved entries

An entry is about a subject, and the next success for that subject marks every open
entry about it resolved, with `resolvedAt` and `resolution`. The entry stays in the log.

| Subject | Resolved by |
| --- | --- |
| A file's upload | the file uploaded (a Retry that worked) |
| A file's local copy | the copy saved |
| A file's deletion | the file removed or already gone, or its record removed with Remove from History only |
| A file's link change, or its share link at upload | the link shared, made private or revoked |
| An operation | the operation completed |
| A Test connection or credential read | the next one that passed |
| A refused session call | the same call, for the same item or destination, answered without an error |

A refused settings save is kept per field and never resolved by itself: a later save
that works carries the whole document and says nothing about the field that was refused.

### Storage, limits and privacy

The log is the `error_log` table in `history.sqlite`, beside the journal whose items,
operations and deletions its entries name. It shares that file's owner-only folder and
permissions, moves with the data folder, and looks up an entry's file name from the
same transaction-safe store. The table is added without raising the history schema
version, so an older put.gd still opens the journal and ignores it. **Clear history
records** leaves it alone. One resident queue writes it, so an entry and the success
that resolves it keep their order.

The newest 500 entries recorded in the last 90 days are kept; each write removes the
rest. Writes wait while the journal is still recovering, up to 1,000 of them (later ones
are dropped and counted in the log record `Error log write dropped`), and the ones still
waiting at quit are written before the resident exits. Reads answer at once with the
journal's not-ready error while it recovers. **Clear…** in Settings and `errors.clear` remove all entries, the given ones or
only resolved ones. A message is redacted, and its details are redacted field by field,
as log records are (see [Redaction](#redaction)), before anything is stored, and so is
every other stored string: names, destination, code and IDs; details
over 16 KiB are replaced by `{"truncated": true}`. A diagnostics package never
includes `history.sqlite`, so it carries no error log; its log records already hold
the same errors.

### Settings → Error log

The page lists entries newest first, 50 at a time: when, the kind of action, the
item's name and thumbnail when it has one, the destination, the one-line message (with
how many times it happened) and **Open** or **Resolved**. Filter by kind of action,
search messages, names, destinations and codes, or show open problems only. The rail
shows how many problems are open.

Selecting a row shows the whole message, when it happened, the item and destination,
the error code, the recorded details (HTTP status, S3 request IDs, stage …), the
operation, item, deletion, link change or setup IDs, and its next steps as buttons:

| Button | Does |
| --- | --- |
| Unlock saved credentials | For a failed upload, `setup.unlockCredentials` for the destination, which Retry uses too. The same for an entry about a destination only, such as a failed test. For an item already uploaded, `history.unlockCredentials` for the destination its receipt names. The keyring may prompt. Offered only when the credentials aren't loaded (`credential_setup_required`, or the keyring didn't answer or refused access), never for a key the destination refused (`s3_permission_denied`, `credential_invalid` …), which offers Open destination settings |
| Open destination settings | opens Destinations on that destination |
| Retry deletion, Retry upload, Retry local copy, Copy again, Test connection again | `delete.retry`, `operation.retry`, `operation.retryLocalSave`, `operation.copy` or `setup.testDestination`; offered only for a failed outcome, never for a refused call, whose repeat could do something else (a refused share-only retry is not an upload retry) |
| Remove from History only | offered for `destination_removed` while the item is in History and can be forgotten (no unsettled deletion that may have reached the destination and no unfinished share-link change; offered again once a hold clears). Opens History's deletion dialog for the file from a new `delete.prepare`, so it says the same and refuses the same if a hold appears or the destination is in Destinations again (`destination_not_removed`). Its button runs `history.forget`; the file stays where it was uploaded |
| Show in History | opens History with the item selected |
| Save diagnostics for this operation | a local package for that operation |

A resolved entry keeps Show in History and Save diagnostics, not the steps that would
fix it. An entry whose destination was removed from Destinations (`destination_removed`)
offers neither Unlock, Open destination settings nor Retry, and offers Remove from
History only while the record is not retained. **Technical details** shows the entry as
recorded, with **Copy details**.

### History

History shows an error for 12 seconds in a notice at the bottom (hovering keeps it),
with **Open error log**, which opens Settings → Error log on that entry, and ×. The link
appears only for an error the log recorded; a read that failed (an item's details that
couldn't be loaded) shows without it. Leaving History dismisses the notice, and an error
that arrives while History is hidden is only in the log. Notes
about the selected item (a superseded link, a resend warning) and progress stay on the
status line. A deletion or link change shows its outcome once, when it is seen running in History
and then ends; reopening History never brings an old error back, and the deletion
says which file it was and where: "Couldn't delete “Screenshot 18:25:53.png” from
Work S3 · put-gd-shots: Credentials for this file's destination aren't loaded. …".
Failed rows, their inspector and the Failed uploads category are unchanged. When a
deletion stopped because its destination's saved credentials aren't loaded, the
inspector offers **Unlock saved credentials** beside Retry deletion (or **Open
destination settings** when they were for one session only).

## Settings and notifications

**Settings → Advanced → Diagnostics** (#122; on General until #238, now directly above Config file) shows:

- **Debug logging**, the `preferences.diagnostics.debugLogging` checkbox. Under it,
  when it turns itself off (`diagnostics.logging.debugLoggingExpiresAt`).
- **Logs**: the file count, folder size and oldest record from
  `diagnostics.logging`, with the retention limits, and **Clear logs…**. The row's help
  reads "Clear logs deletes all log files and false-alarm reports, and starts a fresh
  log." The confirmation reads "Delete every put.gd log file and false-alarm report?
  Uploads, history, settings and saved diagnostics packages stay." When at least one
  report was removed, the result line adds "1 false-alarm report removed." or "N
  false-alarm reports removed."
- A warning while `loggingDegraded` is true, with the reason and the dropped record
  count. Uploads and captures carry on regardless.
- **Last unclean exit**: `diagnostics.uncleanExit.last`, the version, when it started,
  and whether a signal (such as a logout) or an unknown cause (a crash, a forced kill
  or a power loss) ended it.
- **Create diagnostics package…**, a dialog that shows a `preview` first: what the
  package covers, its files with the upload and log record counts, the failed uploads
  and uploads whose link was not copied included, the redaction and the folder. When the
  preview includes false-alarm reports, the file list adds "false-alarms/: 2 false-alarm
  reports", and the **Never** line, in the warning style, says so before anything is
  saved: "This package includes 2 false-alarm reports, with pictures of your screen and
  the text read from them, which can show anything that was on screen. Apart from those,
  credentials, tokens, signed links, file contents, screenshots, and clipboard text are
  never included." Without reports it reads as before. **Save package** sends the names
  the preview counted, and the saved result says how many reports the package holds when it holds any. It
  has no checkbox and no confirmation. **Include file names** sets `includeNames`
  (off each time the dialog opens). **Choose folder…** saves the folder in
  `preferences.diagnostics.packageFolder`, so later packages go there; **Use default**
  clears it. **Save package** calls `diagnostics.bundle` with `notify`, then shows the
  file and **Show in folder**.
- **Also upload to <destination> and copy a link** (#158). Opening the dialog calls
  `diagnostics.uploadTarget` for the default destination in the background (it can
  take minutes: a Test connection); the preview and **Save package** don't wait for
  it. While it runs, a line under the options says it is checking. When the
  destination works, the checkbox appears, unticked, with the sharing `warning` under
  it; ticking it makes the button read **Save and upload**, and the save adds `upload`,
  `copyLink` and that `profileId`. A package that holds false-alarm reports then sends
  them to that destination too. Afterwards the dialog shows the link and whether it was
  copied, or why it wasn't uploaded, and the saved file stays either way. When the
  destination doesn't work, the checkbox stays hidden and the line says why: no
  upload destination, the last upload failed with a credential or configuration
  error, or Test connection failed (with the destination's own message).

A failed, partial or interrupted operation's notification has a **Save diagnostics
for this upload** button, and so do failed History rows (in the inspector and the row
menu). Each builds a package for that one operation, in the remembered folder or the
default one. The resident then posts **Diagnostics saved** with the file name,
size and folder, and a **Show in folder** button; after an upload from the dialog it
also says where the package went, or why it wasn't uploaded. Notification buttons
need the desktop's notification server to support actions (GNOME, Plasma and
Cinnamon do). Plain notifications ask for 10 seconds. On GNOME Shell and Plasma a
notification with buttons does too: both keep it, buttons and all, in their
notification lists after the popup. Elsewhere, including Cinnamon, it is sent with
the `resident` hint and `expire_timeout` 0 (#151): Cinnamon otherwise removes an
app's notifications as soon as one of its windows takes focus, and with them the
buttons. put.gd closes a resident notification itself once a button or its body is
clicked. The server is identified by `GetServerInformation`. The History row offers
the same action.

**Show in folder** is the session method `diagnostics.reveal` with an absolute `path`
(MCP `show_diagnostics_package`). It asks the file manager to select the package
through `org.freedesktop.FileManager1.ShowItems`; when nothing answers, it asks the XDG
portal's `OpenDirectory`, and only then opens the folder with `gio open` (see
[Opening links and folders on the host](#opening-links-and-folders-on-the-host)). It accepts put.gd's own `putgd-diagnostics-*.zip` names, and
any other path `diagnostics.bundle` saved a package to in this resident, such as an
`output` of `/tmp/out/my-report.zip` (#223); anything else is `invalid_request`. The file
must still exist (`diagnostics_package_missing`). The notification's button always
carries the path the resident just saved, so it works for every saved name. When the
reveal is refused, for example because the package was moved, the resident logs
`Show in folder refused` and posts **Show in folder failed** with the reason instead
of doing nothing.

Agents drive the same controls in an open window: `ui.diagnostics` (MCP
`settings_diagnostics`) and `ui.historySaveDiagnostics` (MCP
`history_save_diagnostics`); see [cli.md](../automation/cli.md) and [mcp.md](../automation/mcp.md).


## Opening links and folders on the host

put.gd opens links and folders over D-Bus first, so it starts no program itself (#326):

- The link-ready notification, History's **Open in browser**, the version link, the
  update links and Proton sign-in use `org.freedesktop.portal.OpenURI.OpenURI`. The
  portal picks the browser from the user's own `mimeapps.list`.
- **Show in folder** uses `org.freedesktop.FileManager1.ShowItems`, then the portal's
  `OpenDirectory`.
- Only when the portal is missing, refuses or reports a failure does put.gd run
  `gio open` (or `xdg-open` on a host without gio). A cancelled or unanswered portal
  request is not opened a second time.
- Settings → **Open in editor** runs `gio open` on the config file, since the portal's
  `OpenFile` can ask which application to use first.

Every host program put.gd starts gets the host's environment, not the one put.gd runs
with. That covers `gio`/`xdg-open`, the software updater, `gsettings` (Cinnamon's panel
tone) and `coredumpctl`. In the AppImage, AppRun puts the image's libraries and Qt plugins
first. Before #326, a host `gio` loaded the image's older GLib and exited 127, so the
notification's link never opened. AppRun saves the host's values as `PUTGD_HOST_<NAME>`,
listed in `PUTGD_HOST_ENVIRONMENT`. put.gd restores them, drops anything else under
`APPDIR`, and removes `APPDIR`, `APPIMAGE`, `ARGV0` and `OWD`. A DEB or RPM build passes
its environment on unchanged. The log records each open as `Opened on the host` or
`Could not open on the host`, with its `route` and `fallbackFrom`, never the link.

The AppImage's own TLS clients use the host's CA certificates too (#329). The image
bundles Ubuntu 24.04's OpenSSL and libcurl, plus Qt 6.12. Qt looks only for `*.pem` and `*.crt`
files in Debian-style directories, and libcurl only for `/etc/ssl/certs/ca-certificates.crt`.
Fedora 44 has neither: its `/etc/ssl/certs` holds only hash links. Before #329, Check now,
S3 and R2 uploads, and Backblaze B2 all failed TLS there. `SSL_CERT_FILE` didn't help,
because neither Qt nor libcurl's built-in default reads it.

AppRun now names the host's bundle in `PUTGD_CA_BUNDLE`. It's `SSL_CERT_FILE` when that is
a readable file, otherwise the first readable one of:

1. `/etc/ssl/certs/ca-certificates.crt` (Debian, Ubuntu, Mint, Arch; Fedora Atomic has a link)
2. `/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem` (Fedora, RHEL)
3. `/etc/pki/tls/certs/ca-bundle.crt`
4. `/etc/ssl/ca-bundle.pem` (openSUSE)
5. `/etc/ssl/cert.pem`

The update check and the B2 worker add that file's certificates to Qt's default CAs. The S3
worker passes it to the AWS SDK as `caFile`, for uploads and Test connection's link check.

- Verification stays on, and nothing is bundled or added to what the host trusts.
- A DEB or RPM build never sets the variable, so it uses its distribution's TLS
  setup unchanged.
- The Proton Drive helper (Bun) carries its own root certificates and wasn't affected.
- appimageupdatetool is a separate image with its own copy of libcurl. Its Fedora problem
  is [#297](https://github.com/putgd/put.gd-desktop/issues/297); see
  [Updates](updates.md#fedora).

Evidence: [AppImage TLS on Fedora](https://github.com/putgd/put.gd-evidence/blob/874703b35562c732268c6fe0bc9b42614ffda928/records/2026-10-21-appimage-ca-bundle-329/README.md).

A lab URL recorder set as the default browser must be in the user's real
`~/.config/mimeapps.list`: the portal does not read a test resident's private
`XDG_CONFIG_HOME`. `history.openLink` (MCP `open_history_link`) opens a stored link the
same way the notification does.
## Not yet available

Wiring the upload into the **Create diagnostics package…** dialog ("Also upload and
copy a link") is #158.
