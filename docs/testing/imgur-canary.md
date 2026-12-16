# Imgur checks: the Live Imgur cell and the daily canary

put.gd's Imgur destination has no API. It uploads through imgur.com's own upload page, in the
user's browser ([imgur.md](../user/imgur.md)). Imgur can change that page on any day, so two
checks watch it:

- **Live Imgur**, a Tier 1 cell, runs with every new nightly on two rows that cover both browser paths.
- **The daily canary** runs once a day on d69, whether or not a new nightly was published.

Neither check ever answers an Imgur check (CAPTCHA). Neither keeps or prints an uploaded link
or a delete key, and both delete every image they upload.

## Live Imgur (Tier 1)

`outcomes_live.imgur_region_upload` runs on the `imgur` live destination, only on the rows in
`IMGUR_ROWS` in `tools/lab/nightly_desktops.py`:

- Mint Cinnamon on m74 drives the distribution's own Firefox (native).
- Kubuntu on k72 drives the Snap Firefox.

That keeps each night to two anonymous uploads. The cell:

1. Adds an anonymous Imgur destination set to Firefox. It needs no account and no credential.
2. Runs **Check browser** (`setup.inspectAccount`). Imgur's page must offer its file input, no
   check may be showing, and the browser must be the guest's own Firefox of the expected kind
   (`IMGUR_BROWSER` in `fixtures/live_outcomes.py`). The kind is recorded as `imgur_browser=…`.
3. Makes a real region capture of the drawn pattern. The upload runs while the guest's
   processes are watched. A visible browser on the request's profile is put.gd's window for a
   person check, so the operation is cancelled at once.
4. Checks the result:
   - The saved pixels equal the pattern.
   - The auto-copied link is one `https://i.imgur.com/<id>.<ext>`.
   - The builder fetches the link without a browser: it answers 200 with an image type, and
     its pixels equal the saved file's. Imgur recompresses PNGs losslessly, so pixels are
     compared, not bytes.
5. Deletes the image from History (**Delete from destination…**). The cell then asks the link
   for up to 90 s until Imgur says it is gone: 404, or a redirect to its removed image.

Each failure names one reason:

| Reason in the cell | Colour |
| --- | --- |
| Imgur page changed or a selector put.gd relies on is missing (`imgur_layout_changed`, `imgur_protocol`, or Check browser found no file input) | 🔴 |
| Any other upload, link or delete failure, with its code | 🔴 |
| Imgur asked for a person check (CAPTCHA); automation never answers one | ⚪, not retried |
| Imgur rate-limited this network (`imgur_rate_limited`, or the link answered 429) | ⚪, not retried |
| Network failure: the guest could not reach imgur.com | ⚪ |

### Recovery and rechecks

The live cleanup marker is written before the upload. Once the receipt names the image, its key
becomes `imgur/<id>.<ext>`. A guest kept for live cleanup is checked the usual way
([remote-builders.md](../lab/remote-builders.md#a-nightly-guest-kept-for-live-cleanup)):
`--check-live-cleanup` pauses the guest, then asks that image's link whether Imgur removed it
(`imageGone`). Only the guest's History holds the delete keys, so an image still there is
deleted from that History.

To recheck one cell of a row on its builder, without running the rest of it, a worker takes
`--flow` (hidden, worker only). For example, from a checkout at the driver commit, with
artifacts prepared as the controller prepares them:

```sh
python3 tools/lab/nightly_desktops.py --worker m74 --config ~/.config/putgd-nightly/config.json \
  --artifacts ARTIFACTS --output OUT --row 'Cinnamon (Mint)' --flow imgur_region_upload vYY.MDD.N-nightly
```

## The daily canary

`tools/lab/imgur_canary.py` runs from d69's `putgd-imgur-canary.timer` at 15:20 UTC. That is
clear of the 12:30 UTC Tier 1 run and of the nightly build. Each run:

1. Picks the newest published nightly. It downloads that release's Debian 13 package, checks it
   against `SHA256SUMS`, and unpacks only `putgd-imgur-worker`. The worker must report the
   release's clean commit. The last two releases' workers are kept under
   `~/putgd-lab/imgur-canary/releases/`.
2. Asks that worker for **Test upload and link** (`testUpload`) on an anonymous destination,
   through d69's own Firefox ESR. The worker uploads a 32×32 random PNG, fetches it by its link
   (200, a PNG of that size), deletes it and its album, and checks that the link is gone.
3. Allows one real upload per UTC day (`uploads.json`). `--allow-second-upload` overrides it.

The worker is given a small wrapper named `firefox` as its browser. The wrapper starts the real
Firefox only with `--headless`. A visible start is the worker opening its window for a person
check, so the wrapper records it and starts nothing. The run then reports `challenge`. No
window ever appears on d69's desktop.

A failure gets one category: `page_changed`, `challenge`, `rate_limited`, `network`, `refused`,
`left_behind` (the image or its album may still be on Imgur), `browser`, `canary` or `other`.
A person check (`challenge`) or a rate limit (`rate_limited`) on one day is grey: it is
recorded (`grey` in `result.json`) and reported nowhere, because Imgur may simply have been
cautious that day. When the previous unforced run, on an earlier UTC date, also ended in one of
the two, it is reported like any failure, marked "a second day running": if Imgur challenges
every lab upload, the destination is effectively broken for us. Every other failure is reported
the first time. It is reported on one issue, **Daily Imgur canary: anonymous upload through imgur.com fails**.
The first failure opens that issue, or reopens it when it was closed. Later failures comment
on it. The next pass comments and closes it. Each post starts with the bot header and gives the
release, the time in UTC and US Central, the category and the worker's checks, with no link.

Runs are kept under `~/putgd-lab/imgur-canary/runs/<time>/` (`result.json`, `worker.log`), and
the latest is in `last-run.json`. The configuration is the Tier 1 controller's
(`~/.config/putgd-nightly/config.json` and `github-token`).

```sh
python3 tools/lab/imgur_canary.py --force-failure page-changed   # proves the alarm, uploads nothing
python3 tools/lab/imgur_canary.py --no-report                    # runs without touching GitHub
```

`--force-failure page-changed` points the worker at a loopback page with no file input, so the
run fails as `page_changed` and posts the same report, marked as forced.

Install, from d69's `~/nd`:

```sh
ln -sf ~/nd/tools/lab/putgd-imgur-canary.service ~/nd/tools/lab/putgd-imgur-canary.timer \
  ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user enable --now putgd-imgur-canary.timer
```
