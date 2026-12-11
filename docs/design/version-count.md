# Anonymous version count

Once a day put.gd tells app.put.gd which version it is, so the public page
[app.put.gd/versions](https://app.put.gd/versions) can show how many installs run each version,
how fast people update, and how many keep using it. It sends no identifier of any kind and
nothing about the computer, and app.put.gd keeps no request and no IP address. It is on by
default and turns off in one place, with no consent dialog: it carries no personal data.

## What is sent

The resident stops for the UTC day once it gets a successful (2xx) answer. A request that fails,
or whose answer is lost, is sent again at the next hourly look. The server can't tell a retry
from a new count, so a lost answer after the server counted adds that install twice that day
(see [Known gaps](#known-gaps-in-the-numbers)). The request:

```
POST https://app.put.gd/api/v1/version-count
User-Agent: put.gd-version-count/1
Content-Type: application/json
Accept: */*
Accept-Language: en
x-amz-content-sha256: <SHA-256 of the body>

{"kept":false,"month":false,"new":false,"updated":true,"version":"26.1209.8533","week":false}
```

The body always has exactly these six keys:

| Key | Meaning |
| --- | --- |
| `version` | This build's release version, `YY.MDD.N` or `YY.MDD.N-nightly`. |
| `week` | The first count this ISO week (UTC). |
| `month` | The first count this calendar month (UTC). |
| `new` | The first count ever, and put.gd's settings did not exist before this run. |
| `updated` | The version differs from the one in the last count. |
| `kept` | The first count this month, and the last count was in the previous month. |

The booleans come from `version-count.json` in the state folder (`~/.local/state/putgd/`), which
holds only the UTC day, ISO week and month of the last accepted count and its version. That file
is never sent.

The rules the server also enforces: `new` comes only with `week` and `month` and never with
`updated` or `kept`; `kept` comes only with `month`; `month` does not imply `week`, because a
month can start in the middle of a week.

put.gd sets the headers above itself, so they are the same on every computer: Qt would otherwise
add `Accept-Language` from the system locale. Qt adds only transport headers on its own: `Host`,
`Content-Length`, `Accept-Encoding`, `Connection`, and `Cache-Control` and `Pragma` (no-cache,
because the request never uses a cache). None of them describes the computer.
`x-amz-content-sha256` is required by CloudFront's origin access control for a POST to a Lambda
function URL; it is derived from the body and carries nothing else. `version_count_request`
(`tests/integration/test_version_count_send.cpp`) captures the request on loopback, checks the
request line and the body byte for byte, checks the value of `User-Agent`, `Accept-Language`,
`Content-Type` and `x-amz-content-sha256` where they appear, and fails on any header whose name
isn't one of the ones listed above or the transport headers.

What is **not** sent, ever: an install, machine, user or random ID (persistent, rotating or
hashed), the operating system, distribution, desktop, package type, hardware, locale, time zone,
settings, destinations, or anything about captures.

## When it is sent

`VersionCountService` in the resident schedules it; `putgd-cli --send-version-count BODY` sends it,
as the update check does, so the resident never loads Qt Network or TLS.

- The first attempt waits a random 5 to 45 minutes after the resident starts, so the time of a
  count doesn't show when someone logged in. After that, an hourly look sends when the UTC day has
  changed since the last accepted count.
- The child has a 10 s transfer limit and no retry. Only a 2xx answer is recorded. A failed count
  is tried again at the next hourly look, never in a loop, and never shown to the user; the log
  has one line with the error code.
- Only the resident sends it, and only one resident runs per session.
- A clock moved back to the day of the last count, or up to 31 days before it, sends nothing
  until that day has passed. A record further ahead came from a wrong clock and is ignored.
- The child also ends the whole request after 10 s, not only a silent connection.

## Switches

The resident sends nothing on its own when any of these says no, whatever the others say. The
child `putgd-cli --send-version-count BODY` sends whatever valid body it is given; it checks only
the build, `PUTGD_VERSION_COUNT` and the machine-wide file, not the setting or the daily record,
which are the resident's. It runs only when the resident starts it, or when someone runs it by
hand.

| Switch | Who uses it |
| --- | --- |
| Settings → General → Updates → **Send an anonymous version count** (`preferences.updates.versionCount`, default `true`) | Each user. Also set with the CLI's and MCP's `settings.patch`. |
| `PUTGD_VERSION_COUNT=0` (also `off`, `false`, `no`) in the resident's environment | A session, a script, CI. |
| The file `/etc/putgd/version-count-off` | An administrator, for every user and session of a computer (a fleet switch). The lab's builders and guests have it. |
| `-DPUTGD_VERSION_COUNT=OFF`, or `-DPUTGD_UPDATE_CHECK=OFF` | A distribution's own package. |
| A build without a package channel (development and source builds) | Never sends. |

`update.status` reports the state as `versionCount`: `setting`, `enabled`, `reason`
(`disabled_in_settings`, `disabled_by_environment`, `disabled_on_this_computer`,
`settings_unavailable`, `disabled_at_build`, `no_package`, `development_build`) and `lastSentDay`.
`settings_unavailable` means no configuration has been accepted yet or the file currently fails
validation: the defaults in memory may not be the user's choice, so nothing is sent.

Turning the count off stops future counts. It can't remove earlier ones from the totals, because
nothing in them leads back to an install. Turning it on again doesn't count the install as new:
the record stays while the count is off.

## The lab and CI

No lab, CI or Tier 1 run may add to the public numbers.

- CI and `ctest` build without a package target, so their builds never send.
- Every builder (f44, d69, k72, m74, aurora-amd) has `/etc/putgd/version-count-off`. Tier 1's
  `preflight` refuses a row on a builder without it.
- The golden bootstrap scripts create the file in new goldens. `nightly_desktop_guest.py` creates
  it in older ones where a root path allows (a broad `sudo`, or the apt goldens' Pre-Invoke hook)
  and records how in `version-count-switch.json`.
- Every lab launcher starts put.gd with `PUTGD_VERSION_COUNT=0` (`lab.py`'s `guest_session`, the
  surface driver's start and relaunch, `lab_resident.start_resident`), and the surface driver
  seeds `versionCount: false`.
- In test builds (`PUTGD_TESTING_HOOKS`, `BUILD_TESTING=ON` with an empty `PUTGD_RELEASE_TAG`),
  `PUTGD_VERSION_COUNT_URL` replaces the `https://app.put.gd/api/v1/` prefix for local tests
  (`https`, or `http` on loopback); release builds compile it out.

## The server

The server side lives in put.gd-site (`api/version_count.py`, `infra/version-count.tf`):
CloudFront's `/api/v1/*` behavior on the app.put.gd distribution, through origin access control,
to a Lambda function URL with IAM auth, and DynamoDB counters.

- POST checks the body as above, and that the version is plausible: dated no later than tomorrow
  and no newer than the newest version in its channel's feed (`app.put.gd/update/v1/<channel>.json`,
  read at most every 10 minutes; a failed read keeps the last version read). It doesn't check that
  an older version was ever released. A version newer than the feed gets 422, for example a
  nightly the feed doesn't list yet, and a function that has never read the feed answers 503;
  either way the install tries again within the hour and is counted once it can be.
- Each flag is a separate counter, so the combination of flags in one request is never stored. All
  the counters one count touches are added in one DynamoDB transaction: a failed write adds
  nothing, and the install's retry counts it once.

| Key (`pk` / `sk`) | Counters | Kept |
| --- | --- | --- |
| `D#2026-12-09` / version | `active` (every count), `updated`, `new` | 90 days |
| `W#2026-W50` / `stable` or `nightly` | `active` (when `week`), `new` | 400 days |
| `M#2026-12` / `stable` or `nightly` | `active` (when `month`), `kept`, `new` | 400 days |

- `GET /api/v1/version-count` returns the current in-progress UTC day, ISO week and UTC month
  (`inProgress: true`) alongside recent completed periods (`inProgress: false`: 7 completed days,
  2 completed weeks and 3 completed months). Zero and non-positive counters are omitted, and rows
  with no positive counters are filtered out. CloudFront caches GET for 15 minutes
  (`Cache-Control: public, max-age=900`; `POST` stays `no-store`).

### No IP address is stored

- The app.put.gd distribution has no standard logs (legacy or v2 log delivery), no real-time logs
  and no WAF. There is no API Gateway or load balancer; function URLs have no access logs.
- The function's role can only `UpdateItem` and `Query` its table. It has no CloudWatch Logs
  permission and there is no log group, so nothing the runtime or the code writes is stored, not
  even the platform's START and REPORT lines or an error's traceback.
- The `/api/v1/*` behavior has no origin request policy, so no viewer header, cookie or query
  string is forwarded. Origin access control reads the app's `x-amz-content-sha256` itself to
  sign the POST; CloudFront refuses that header in an origin request policy (put.gd-site #49). CloudFront still adds `X-Forwarded-For` to every origin request, so the
  address is in the function's memory during the request. The function reads only the method and
  the body.
- `tools/test_version_count.py` in put.gd-site fails CI when any of this changes. Its checks are
  tested against broken copies too: a logs policy attached to the role, any other attachment, an
  origin request policy or a different cache policy on the behavior, and the event read whole or
  through a partial path.
- Checked live on 2026-12-10 after the apply: no log group exists for the function after real
  calls, CloudFront logging is off, there are no log deliveries, real-time logs or WAF, and the
  function URL refuses an unsigned call with 403.

## Known gaps in the numbers

They are lower bounds and approximate:

- Installs with the count off, and versions from before it existed, aren't counted.
- A session shorter than its random first delay sends nothing that day.
- The function's reserved concurrency of 2 caps cost and abuse; a count throttled by it is lost
  for that hour and tried again at the next.
- An answer lost after the server counted it is counted again at the next hourly look.
- `new` also counts a wiped home folder, a new user account or a new computer.
- Anyone can send counts by script: with no identifier and no address there is nothing to rate
  limit on. The version check and the concurrency cap bound the damage.
- With so few installs, anyone who posts their version publicly can be matched to a count of one
  on a given day, and comparing consecutive snapshots of an in-progress day (with `generatedAt`)
  can bracket when a rare version's count arrived — up to the 15-minute edge cache lifetime, or
  finer when separate CloudFront cache misses produce closer snapshots (on top of the app's
  random 5–45 minute startup delay). Beyond that arrival window, no identifier, IP address,
  arrival timestamp or combination of answers is stored.
