# Testing has moved

See [test-harness](https://github.com/putgd/test-harness/blob/trunk/docs/testing/README.md)
for test instructions and [verification](verification.md) for the results index.

For the SFTP integration test, use the harness’s
[storage servers](https://github.com/putgd/test-harness/tree/trunk/tools/lab/storage_servers).
The [HTTP receivers](https://github.com/putgd/test-harness/tree/trunk/tools/lab/http_receivers),
[S3 checks](https://github.com/putgd/test-harness/blob/trunk/tools/lab/s3_differential.py),
[redaction cases](https://github.com/putgd/test-harness/tree/trunk/tools/lab/redact_fuzz),
[site checks](https://github.com/putgd/test-harness/tree/trunk/tools/lab/redact_sites)
and [text corpus](https://github.com/putgd/test-harness/tree/trunk/tools/lab/text_corpus)
also live in the harness.

## Desktop drivers and fixtures

In a [disposable Kubernetes job](https://github.com/putgd/lab/blob/main/docs/bug-checks.md),
use a private checkout of `putgd/test-harness`. Keep the drivers with their
helpers in [tools/lab](https://github.com/putgd/test-harness/tree/trunk/tools/lab).
The Cinnamon notification and GNOME tray samples live in
[tests/desktop/fixtures](https://github.com/putgd/test-harness/tree/trunk/tests/desktop/fixtures).

For [action fuzzing](https://github.com/putgd/test-harness/blob/trunk/docs/testing/action-fuzzing.md)
and [race checks](https://github.com/putgd/test-harness/blob/trunk/docs/testing/race-hunting.md),
set `APP` to the absolute path of the matching app checkout and run the drivers
from the harness root. For ThreadSanitizer, copy the app’s
`tests/sanitizer/tsan.supp` to the same path in the private harness copy.

## Pinned contracts

Run these commands from the app root in the job. Each group stages a separate
copy of the pinned harness with inputs from the app’s current Git commit.
Leave `$work/pin` untouched. Even ignored files there fail verification.

```sh
work=$(mktemp -d /tmp/pg.XXXXXX) &&
python3 tools/maintenance/harness.py "$work/pin" &&
python3 tools/ci/contracts.py lab --harness "$work/pin" &&
python3 tools/ci/contracts.py surface --harness "$work/pin"
```

For an offline job, add `--local "$HARNESS"` after `"$work/pin"` on the `harness.py` line,
where `HARNESS` points to a local repository containing the pinned commit.
