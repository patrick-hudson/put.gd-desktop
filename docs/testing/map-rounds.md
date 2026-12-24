# Rounds of the map's checks

A round runs the automated checks behind [map.put.gd](https://map.put.gd) on the lab's six physical
desktops, one worker per machine, with the AppImage of a published nightly. The command is
`tools/lab/map_suite/round.py`; its docstring lists every option. Results are information only: no
release, CI job or Tier 1 run waits for them.

**Nothing starts a round by itself yet.** The timer units are in the repository and are not installed.
Until then a round is started by hand from the workstation, which only sends commands. Such a round logs in to
d69 every 30 seconds to ask whether Tier 1 is running, so start none while d69 must be quiet.

## Start and read

```sh
python3 tools/lab/map_suite/round.py run                         # every desktop that is free
python3 tools/lab/map_suite/round.py run --machines k72,f44      # only these
python3 tools/lab/map_suite/round.py status                      # the last round's summary
```

The summary says for each machine what ran, passed, failed and couldn't run, why, how long it took, and
what differs on the desktop between the start and the end of a turn. Rounds are kept in `work/map-round/`
of the checkout: `round.json`, `summaries/`, and `results/`, one file per machine and round. Pictures and
logs of each check stay on the machine, under `~/work/map-suite/schedule/runs/`, for 14 days.

## What runs, and when it stops

- Checks that failed or couldn't run on an older build come first, then those that never ran, then
  results older than 7 days. A check that has a result on this build isn't run again.
- A round takes at most 3 hours per machine (`--hours`). The rest is left for the next round, which
  starts with the next nightly or a day later.
- Nothing starts from 11:45 UTC until the Tier 1 service on d69 has ended that day, or while that
  service runs at any other hour. A running round looks every 30 seconds and makes way.
- The other builders can't see when Tier 1 has ended, so from 12:00 to 18:00 UTC only d69 runs checks.
- Tier 1 runs one of these checks itself, the two-minute recording, on every desktop when its virtual machines are
  done. That one isn't kept waiting by Tier 1. See [What the nightly check runs](../lab/remote-builders.md#what-the-nightly-check-runs).
- A worker holds the desktop lock for turns of about 8 minutes, or longer when one check takes longer.
  Then the desktop is free for 90 seconds. If somebody takes it, that machine waits for as long as the
  round's hours last and then goes on where it stopped. The other machines don't wait for it.
  `--wait MINUTES` sets a shorter limit, after which the machine is skipped.
- On Fedora's GNOME desktop only checks that don't need a window's place can run, because GNOME doesn't tell
  programs where a window is. `tools/lab/map_suite/parked.json` lists them. The others need a virtual
  machine, which a round doesn't start.
- On a Plasma desktop nothing starts after a reset of the graphics chip until KWin has been started again,
  because KWin can draw windows black after one. The run says when the reset was. A check during which it
  happens gets the result "couldn't run".
- Kubuntu has no GNOME keyring, which the checks with a made-up destination need. The runner downloads
  Ubuntu's own signed package and unpacks it in its own folder. Nothing is installed on the desktop. On
  Aurora it does the same with Fedora's package.
- A round that breaks off is carried on by the next `run`, without repeating finished checks.
- After two rounds in a row without one real result, a machine is switched off, and the summary says so
  once. `round.py on MACHINE` uses it again. A round in which somebody else had the desktop doesn't count.

## Checks in a virtual machine

No lab machine has Ubuntu's GNOME or Budgie as its desktop. `--guest` runs the same checks in a virtual
machine of that desktop, on any builder with its image. A round doesn't do this; start it by hand on the
builder:

```sh
python3 tools/lab/map_suite/suite.py run TAG --desktop ubuntu-gnome-wayland --guest --recipes 'text.*'
```

- The builder lists its images in `~/work/map-suite/guests.json`: `desktop`, `profile`, `golden` (the image)
  and `knownHosts` (its public host key). Each run makes its own login key and removes it at the end.
- Budgie's image is on f44, d69, k72, aurora-amd and nixos66. Omarchy's checks run on nixos66, f44 and m74.
- The desktop's own package is installed: deb on Ubuntu, rpm on Fedora, the pacman package on Omarchy.
  `--package appimage` takes the AppImage instead, but not on Kubuntu or Debian.
- One virtual machine serves all checks of a run and takes about five minutes to prepare. It needs 4 GB of
  memory and 2 CPUs.
- At most five run at once on nixos66 and three on each of the other builders. `tools/lab/map_suite/guard.py`
  has these numbers and decides: it also refuses a start that would leave less than 30 GiB of disk or 4 GiB
  of memory free.
- After a check that didn't pass, the virtual machine goes back to its state after setup. If it dies, only
  the check it was running is lost.
- The run prints the VNC display of its screen. `suite.py`'s `--resume` carries on a run that stopped.

## Pause and stop

```sh
python3 tools/lab/map_suite/round.py pause "why"     # a running round stops cleanly, and none starts
python3 tools/lab/map_suite/round.py unpause
```

A stop takes about half a minute as a rule, and at most about 8 minutes. Ctrl+C on a round does the same once. Don't kill a worker: when it no longer hears from the round, it
stops its check, clears up and frees the desktop by itself.

## Publish

Results go to [put.gd-evidence](https://github.com/putgd/put.gd-evidence), where the map reads them. d69 has
a deploy key for that repository alone, so this runs there, in the checkout and state that ran the rounds:

```sh
python3 tools/lab/map_suite/round.py publish             # dry run: checks every new file
python3 tools/lab/map_suite/round.py publish --really    # one record for everything that is new
```

- Only rounds that have ended are published, failed checks like the others, and each file once.
- Every file is scanned with gitleaks first, at the version CI uses. The command fetches it into its own
  state folder and checks its SHA-256. Without a scan nothing is published, and the batch is kept.
- A result whose text looks private stays on the machine that made it. The summary names its check.
- If a file is refused, for a machine's name or a possible secret in it, nothing of that batch is published
  and publishing is switched off. The command then exits with 3 until somebody has looked at the file and
  run `round.py publishing-on`.
- A result that names a check or control the map doesn't have is left out. The command and the round's
  summary say how many were.
- The map is drawn with the newest published nightly's code. A result that this nightly would refuse waits on
  the publishing machine, the command says how many do, and it goes out once a newer nightly accepts it.
- After a network error the batch is kept, and the next `publish` sends it.
- `run --publish` does the same after a round.

Publishing doesn't redraw the map. [map-redraw.yml](../../.github/workflows/map-redraw.yml) looks once a day
for records the published page doesn't have, and draws it again.

The switch for the timer and the place of its logs are in
[remote builders](../lab/remote-builders.md#rounds-of-the-maps-checks).
