# Rounds of the map's checks

A round runs the automated checks behind [map.put.gd](https://map.put.gd) on the lab's six physical
desktops, one worker per machine, with the AppImage of a published nightly. The command is
`tools/lab/map_suite/round.py`; its docstring lists every option. Results are information only: no
release, CI job or Tier 1 run waits for them.

**Nothing starts a round by itself yet.** The timer units are in the repository and are not installed.
Until then a round is started by hand from the workstation, which only sends commands.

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
- A worker holds the desktop lock for turns of about 8 minutes, or longer when one check takes longer.
  Then the desktop is free for 90 seconds, and whoever takes it is waited for, up to 30 minutes
  (`--wait`). After that the machine is skipped.
- A round that breaks off is carried on by the next `run`, without repeating finished checks.
- After two rounds in a row without one real result, a machine is switched off, and the summary says so
  once. `round.py on MACHINE` uses it again.

## Pause and stop

```sh
python3 tools/lab/map_suite/round.py pause "why"     # a running round stops cleanly, and none starts
python3 tools/lab/map_suite/round.py unpause
```

Ctrl+C on a round does the same once. Don't kill a worker: when it no longer hears from the round, it
stops its check, clears up and frees the desktop by itself.

## Publish

From the workstation, which is signed in to GitHub. Builders have no sign-in for this.

```sh
python3 tools/lab/map_suite/round.py publish             # dry run: checks every new file
python3 tools/lab/map_suite/round.py publish --really    # one record in put.gd-evidence, one redraw
```

Failed checks are published like the others. A file that was published isn't sent again unless it grew.

The switch for the timer and the place of its logs are in
[remote builders](../lab/remote-builders.md#rounds-of-the-maps-checks).
