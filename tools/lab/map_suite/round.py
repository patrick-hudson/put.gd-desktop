#!/usr/bin/env python3
"""One round of the map's checks: the newest published nightly, on every desktop that is free.

  round.py run [--machines k72,aurora-amd] [--tag TAG] [--now]    start a round, or carry on with a broken one
  round.py status                                                 the last round, and what is switched off
  round.py pause [REASON]  |  round.py unpause                    a running round stops cleanly within a minute or so
  round.py on MACHINE                                             use a machine again that was switched off
  round.py publish [--really]                                     by hand; a dry run without --really

`run` is safe to start as often as you like: with nothing to do it says so and ends. It starts one worker
per machine over SSH, in a clone of its own, and each worker runs suite.py in turns of a few minutes. After
every turn the desktop is free for a minute and a half, and whoever takes it is waited for. guard.py decides
whether a check may start.

A round runs every check that has no pass on this build yet: first those that never ran, then the one whose last result is the
oldest. A check that failed on this build is left alone until somebody has looked at it, and so is one that had two tries there and got
nowhere; the summary lists them. On the next build they run again. Right after a check passes it runs with the thing broken on purpose. surface_map/proven.py decides what `publish` may send; the rest is listed in
STATE/kept/held.json with its run and its pictures. What does not fit in --hours is left for the next round, which
starts with the next nightly or a day later. While somebody else has a desktop, its machine waits, at most until --hours are over, and goes on once
the desktop is free; the other machines do not wait for it. A machine that is off or broken is skipped, with the reason. After two such
rounds in a row it is switched off until somebody runs `on`; a desktop that was only in use does not count.

Nothing starts from 11:45Z until the Tier 1 service on d69 has ended that day, nor while it runs at any
other hour, and a running round makes way for it. A worker also stops when it no longer hears from here.
The next `run` then carries on without repeating finished checks. Results are information only.
"""
import argparse
from collections import Counter
import contextlib
import datetime as dt
import fcntl
import functools
import hashlib
import http.client
import io
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import urllib.request
import zlib

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab import desktop_lock, nightly_desktops as nightly  # noqa: E402
from tools.lab.map_suite import guard  # noqa: E402

MACHINES = {'m74': 'mint-cinnamon-x11', 'd69': 'debian-kde-wayland', 'k72': 'kubuntu-kde-wayland',
            'f44': 'fedora-gnome-wayland', 'aurora-amd': 'aurora-kde-wayland', 'nixos66': 'nixos-hyprland-wayland'}
THERE = 'work/map-suite/schedule'                # on a builder, from its home folder: everything a round makes
REPOSITORY = 'https://github.com/putgd/put.gd-desktop'
CLONE = ('mkdir -p {0} && exec 9>>{0}/round.lock && flock -n 9 && {{ [ -d {1}/.git ] || git init -q {1}; }} && cd {1} && '
         '{{ [ "$(git rev-parse -q --verify HEAD)" = {2} ] || {{ git fetch -q --depth 1 --no-tags {3} {2} && '
         'git checkout -q --detach {2}; }}; }}')     # our own clone there, at one commit, unless a round uses it
TIER1_HOST, TIER1_OWNER = 'd69', 'nightly-desktops'
FREEZE, TIER1_STARTS = dt.time(11, 45), dt.time(12, 30)
STOPPING = 420      # seconds before 11:45Z at which a round stops, so that the desktops are free by then
LEAST = 600         # with less than this left before that, a round doesn't start
BEAT, SILENCE = 30, 180
TURN, GAP = 8, 90   # minutes of checks, then seconds in which the desktop is free
IN_A_ROW = 5        # checks that can't run for one reason: the machine is at fault
INDEXERS = 'localsearch', 'tracker', 'baloo'     # the desktops' file search comes and goes by itself
KEEP_DAYS = 14      # of evidence on a builder


def say(text):
    print(dt.datetime.now(dt.timezone.utc).strftime('%H:%M:%SZ ') + text, flush=True)


def load(path, default):
    try:
        return json.loads(Path(path).read_text(encoding='utf-8'))
    except FileNotFoundError:
        return default


# ------------------------------------------------------------------ on a builder

def wanted(recipes, rows, desktop, tag, agreements=()):
    """What to run on TAG, as (name, whether it could not run the last time): every check without a pass on this build, and one that
    passed there without its failures on purpose. What never ran comes first, then the oldest result. Then the names that need a look
    first: nobody repeats until green. They failed on this build, or had two tries there without a proven pass. What somebody has
    explained as ours counts for neither, and a confirmed fault needs no look."""
    from tools.lab.surface_map import proven
    mine = [row for row in rows if (row.get('desktop'), row.get('package'), row.get('scale', 100), row.get('placement')) == (
        desktop, 'appimage', 100, 'physical') and (row['result'] == 'passed' or row.get('red') or proven.unexplained(row, agreements))
        and not (row['result'] == 'passed' and proven.void(row))]
    commit = lambda row: (row.get('source') or {}).get('commit')
    failed = {(row.get('recipe'), commit(row)) for row in mine if row.get('red') and row['build'] == tag and row['result'] == 'failed'}
    done = {row.get('recipe') for row in mine if row['result'] == 'passed' and row['build'] == tag
            and (not recipes.get(row.get('recipe'), {}).get('breaks') or (row['recipe'], commit(row)) in failed)}
    last = {row.get('recipe'): row for row in sorted(mine, key=lambda r: r['at']) if not row.get('red')}
    here = [row for row in mine if row['build'] == tag and not row.get('red')]
    faults = {row.get('recipe') for row in here if proven.failed(row) and proven.fault(row, agreements)}
    # A check has a row for each of its names, so a try is a time.
    tries = Counter(recipe for recipe, _ in {(row.get('recipe'), row['at']) for row in here})
    look = {row.get('recipe') for row in here if proven.failed(row)} | {name for name in tries if tries[name] > 1 and name not in done}
    return [(name, name in last and last[name]['result'] == 'couldnt-run')
            for name in sorted(set(recipes) - done - look, key=lambda n: (last.get(n, {}).get('at', ''), list(recipes).index(n)))
            ], sorted((look - faults) & set(recipes))


SETTINGS = ('.config/kglobalshortcutsrc', '.config/kwinrc', '.config/kdeglobals', '.config/mimeapps.list',
            '.config/hypr/*', '.config/autostart/*', '.config/systemd/user/*', '.local/share/applications/*',
            '.local/share/dbus-1/services/*')
OURS = ('.config/putgd', '.local/share/putgd')   # names, sizes and times only: never read


def desktop_state(home=None):
    """What a check could leave behind, as {thing: value}: what the desktop lock looks for, open programs,
    and the desktop's settings."""
    home = Path(home or Path.home())
    items, _ = desktop_lock.collect_inventory(home)
    state = {i['key']: i['detail'] for i in items}
    for pattern in SETTINGS:
        for path in home.glob(pattern):
            if path.is_file():
                state['file:%s' % path] = hashlib.sha256(path.read_bytes()).hexdigest()[:12]
    for folder in OURS:
        for path in (home / folder).rglob('*'):
            with contextlib.suppress(FileNotFoundError):
                state['file:%s' % path] = '%d %d' % (path.lstat().st_size, path.lstat().st_mtime_ns)
    if shutil.which('dconf'):
        section = ''
        for line in subprocess.run(['dconf', 'dump', '/'], capture_output=True, text=True, timeout=20).stdout.splitlines():
            if line.startswith('['):
                section = line.strip('[]')
            elif '=' in line:
                key, value = line.split('=', 1)
                state['setting:%s/%s' % (section, key)] = hashlib.sha256(value.encode()).hexdigest()[:12]
    programs = Counter()
    for pid in guard.processes():
        names = {word.partition(b'=')[0] for word in guard.read_proc(pid, 'environ')}
        if names & {b'WAYLAND_DISPLAY', b'DISPLAY'} and b'SSH_CONNECTION' not in names:   # those are other sessions' work
            with contextlib.suppress(OSError):
                programs[Path('/proc/%d/comm' % pid).read_text().strip()] += 1
    return {**state, **{'program:' + name: str(count) for name, count in programs.items() if not name.startswith(INDEXERS)}}


def differences(before, after):
    return (['new ' + k for k in sorted(set(after) - set(before))] + ['gone ' + k for k in sorted(set(before) - set(after))]
            + ['changed ' + k for k in sorted(set(before) & set(after)) if before[k] != after[k]])


def prune(base, keep):
    """Delete this folder's own old builds and runs, by exact name: nobody else writes here."""
    old = time.time() - KEEP_DAYS * 86400
    builds = sorted((p for p in (base / 'builds').glob('v*') if p.name != keep), key=lambda p: p.stat().st_mtime)
    for path in (base / 'kept').glob('[0-9a-f]*'):
        if path.is_file() and path.stat().st_mtime < old:
            path.unlink()
    for path in builds[:-1] + [p for p in (base / 'runs').glob('2*') if p.stat().st_mtime < old]:
        if path.is_dir() and not path.is_symlink():
            subprocess.run(['find', str(path), '-xdev', '-depth', '-delete'], check=True)


class Worker:
    """One machine's part of a round. It runs there, and stops when the round goes silent."""

    def __init__(self, job, lines):
        from tools.lab.map_suite import suite
        self.suite, self.job, self.base = suite, job, suite.BASE
        self.host, self.began, self.heard = guard.machine(), time.monotonic(), time.monotonic()
        self.stopped = threading.Event()
        self.why = self.stop_seconds = None
        self.busy = False    # somebody else had the desktop at the last look
        self.file = self.base / 'open.json'
        kept = load(self.file, {})
        self.kept = kept if kept.get('round') == job['round'] else dict(round=job['round'], run=None, seconds=0, turns=0, left_behind=[])
        threading.Thread(target=self.listen, args=(lines,), daemon=True).start()
        threading.Thread(target=self.watch, daemon=True).start()

    def listen(self, lines):
        for line in lines:
            self.heard = time.monotonic()
            if line.strip():
                self.stop(line.strip())
        self.stop('the round ended or the connection was lost')

    def watch(self):
        while not self.stopped.wait(5):
            if time.monotonic() - self.heard > SILENCE:
                self.stop('the round went silent')
            if time.monotonic() - self.began > self.job['seconds']:
                self.stop('the desktops must be free for Tier 1')

    def stop(self, why):
        if not self.stopped.is_set():
            self.why = why
            self.stopped.set()

    def used(self):
        return self.kept['seconds'] + time.monotonic() - self.began

    def over(self):
        return self.used() > self.job['hours'] * 3600

    def plan(self):
        """The run of this round: the one that was broken off, or a new one."""
        from tools.lab.surface_map import proven
        suite, job = self.suite, self.job
        if self.kept['run']:
            return suite.Run(self.kept['run'])
        prune(self.base, job['tag'])
        plan = suite.plan_run(argparse.Namespace(tag=job['tag'], desktop=MACHINES[self.host], package='appimage', recipes=job['recipes'],
                                                 missing_since=None, red=False, parked=False))
        by_name = {r['name']: r for r in plan['recipes'] if not suite.parked(r['name'], plan['desktop'], plan['mode'], plan.get('package'))}
        files = [load(path, {}) for folder in (suite.COVERAGE, self.base / 'results') for path in Path(folder).glob('[0-9]*.json')]
        # The public files have only the fact of a failure that nobody has explained.
        rows = [row for file in files for row in (*file.get('checks', []), *(dict(f, result='failed') for f in file.get('unexplained', [])))]
        names, self.kept['look'] = wanted(by_name, rows, plan['desktop'], job['tag'], proven.agreed())
        # A pass goes out only with its failures on the same build, so a check that can be broken fails every time.
        plan['recipes'] = [dict(by_name[name], again=again, prove=bool(by_name[name]['breaks']))
                           for name, again in names]
        run = suite.Run.create(plan)
        self.kept['run'] = str(run.folder)
        self.save()
        return run

    def save(self):
        nightly.save(self.file, self.kept)

    def blocked(self):
        """Why no check may start here right now, or None."""
        holder = guard.desktop_holder(self.host)
        self.busy = bool(holder)
        if holder == TIER1_OWNER:
            self.stop('Tier 1 has the desktop')
        if holder:
            return 'the desktop is in use by %s' % holder
        with guard.mutex():
            seen = guard.look(self.base)
        why = guard.refusal(seen, 1, 2, TURN * 60, False)
        if why and why.startswith('the nightly desktop check'):
            self.stop(why)
        return why

    def wait(self):
        """Wait until the desktop is free and the machine has room; the reason if the time runs out first."""
        until, told = None if self.job['wait'] is None else self.used() + self.job['wait'] * 60, None
        while (why := self.blocked()) and not self.stopped.is_set():
            if why != told:
                print('waiting: ' + why, flush=True)
                told = why
            if self.over() or until is not None and self.used() > until:
                return why
            self.stopped.wait(20)
        return None

    def turn(self, run):
        """A few minutes of checks with the desktop's lock held; returns the runner's last words."""
        minutes = min(TURN, max(1, self.job['hours'] * 60 - self.used() / 60))
        before = desktop_state()
        process = subprocess.Popen(
            [sys.executable, str(ROOT / 'tools/lab/map_suite/suite.py'), 'run', '--resume', str(run.folder), '--minutes', str(minutes),
             '--in-a-row', str(IN_A_ROW)], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        last = ['it said nothing']
        def show():
            for line in process.stdout:
                last[0] = line.strip() or last[0]
                with contextlib.suppress(OSError):   # nobody listens any more
                    print(line, end='', flush=True)
        reader = threading.Thread(target=show, daemon=True)
        reader.start()
        while process.poll() is None:
            if self.stopped.wait(.5):
                asked = time.monotonic()
                process.terminate()
                try:
                    process.wait(STOPPING)
                except subprocess.TimeoutExpired:   # the guard's own watcher then clears up after it
                    process.kill()
                    process.wait()
                self.stop_seconds = round(time.monotonic() - asked, 1)
        reader.join(10)
        self.kept['turns'] += 1
        self.kept['left_behind'] += [d for d in differences(before, desktop_state()) if d not in self.kept['left_behind']]
        return 'done' if process.returncode == 0 else last[0]

    def go(self):
        """(outcome, reason): finished, time, gave-up or skipped; or interrupted, which the next `run` carries on."""
        run, idle = self.plan(), 0
        while run.left():
            if self.kept['turns'] and not self.over():
                self.stopped.wait(GAP)
            why = None if self.stopped.is_set() or self.over() else self.wait()
            if self.stopped.is_set():
                return 'interrupted', self.why
            if self.over():
                return 'time', 'its %g hours are over' % self.job['hours'] + (', and at the end ' + why if why else '')
            if why:
                return 'skipped', why
            done = len(run.results)
            last = self.turn(run)
            run = self.suite.Run(run.folder)
            if self.stopped.is_set():
                return 'interrupted', self.why
            if last.startswith('gave up'):
                return 'gave-up', last
            idle = 0 if len(run.results) > done else idle + 1
            if idle == 3:
                return 'skipped', last
        return 'finished', None

    def report(self, outcome, reason):
        found, document, refused = [], None, []
        if self.kept['run']:
            from tools.lab.map_suite import results
            run = self.suite.Run(self.kept['run'])
            found = run.results
            if found:
                output = self.base / 'collected' / (self.job['file'] % MACHINES[self.host])
                output.parent.mkdir(exist_ok=True)
                if results.write([run.folder], output, refused):
                    document = output.read_text(encoding='utf-8')
        self.kept['seconds'] = round(self.used())
        self.save()
        return dict(outcome=outcome, reason=reason, busy=self.busy, document=document, seconds=self.kept['seconds'], turns=self.kept['turns'],
                    left=len(run.left()) if self.kept['run'] else None, left_behind=self.kept['left_behind'], look=self.kept.get('look', []), stop_seconds=self.stop_seconds, refused=refused, commit=subprocess.run(
                        ['git', '-C', str(ROOT), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip(),
                    results=[{k: r.get(k) for k in ('recipe', 'result', 'reason', 'seconds', 'red')} for r in found])


def work():
    job = json.loads(sys.stdin.readline())
    base = Path(os.environ.setdefault('PUTGD_MAP_SUITE_BASE', str(Path.home().resolve() / THERE)))
    with (base / 'round.lock').open('a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            report = dict(outcome='interrupted', reason='another round is still using this machine')
        else:
            worker = Worker(job, sys.stdin)
            signal.signal(signal.SIGTERM, lambda *_: worker.stop('told to stop'))
            try:
                outcome = worker.go()
            except guard.CouldntRun as error:
                outcome = 'skipped', str(error)
            report = worker.report(*outcome)
    print('@round ' + json.dumps(report), flush=True)
    return 0


# ------------------------------------------------------------------ the round

class Round:
    def __init__(self, args):
        self.args, self.state = args, args.state
        self.offset = args.at - dt.datetime.now(dt.timezone.utc) if args.at else dt.timedelta(0)
        try:
            self.here = guard.machine()
        except guard.CouldntRun:
            self.here = None
        self.told = threading.Event()
        self.blind = 0

    def now(self):
        return dt.datetime.now(dt.timezone.utc) + self.offset

    # --- the other machines

    def command(self, host, script):
        if host == self.here:
            return ['sh', '-c', script]
        options = dict(BatchMode='yes', IdentitiesOnly='yes', StrictHostKeyChecking='yes', UpdateHostKeys='no', ForwardAgent='no',
                       AddKeysToAgent='no', UserKnownHostsFile=self.pins(host), GlobalKnownHostsFile='/dev/null',
                       ConnectTimeout=8, ServerAliveInterval=15, ServerAliveCountMax=4)
        return ['ssh', '-F', '/dev/null', '-i', self.args.ssh_key, *(word for pair in options.items() for word in ('-o', '%s=%s' % pair)),
                '%s@%s' % (desktop_lock.USER, desktop_lock.HOSTS[host][0]), script]

    def pins(self, host):
        return self.args.known_hosts.replace('MACHINE', host)

    def plain(self, host, text):
        """What ssh says about a wrong pin names the files; a log needs only the machine."""
        return text.replace(self.pins(host), 'its pinned host key').replace(self.args.ssh_key, 'the key')

    def ask(self, host, script, timeout=600, **more):
        return subprocess.run(self.command(host, script), check=True, capture_output=True, timeout=timeout, **more).stdout

    def send(self, host, folders, target):
        """Unpack these folders' files into one folder there, which is complete or not there at all."""
        with tempfile.TemporaryFile() as archive:
            with tarfile.open(fileobj=archive, mode='w') as stream:
                for folder in folders:
                    for path in sorted(Path(folder).rglob('*')):
                        if path.is_file():
                            stream.add(path, str(path.relative_to(folder)))
            archive.seek(0)
            self.ask(host, 'cd %s && mkdir -p %s.part && tar -xf - -C %s.part && mkdir -p %s && cp -r %s.part/. %s/ && '
                     'find %s.part -depth -delete' % ((THERE,) + (shlex.quote(target),) * 6), stdin=archive)

    # --- Tier 1

    def tier1(self):
        """Why nothing may run now, or None: from the state of the Tier 1 service on d69."""
        now = self.now()
        try:
            shown = self.ask(TIER1_HOST, 'systemctl --user show %s --timestamp=unix -p LoadState,ActiveState,ExecMainExitTimestamp'
                             % guard.NIGHTLY_UNIT, timeout=25, stdin=subprocess.DEVNULL).decode()
            state = dict(line.split('=', 1) for line in shown.splitlines() if '=' in line)
            if state['LoadState'] != 'loaded':
                raise ValueError
        except (subprocess.SubprocessError, OSError, ValueError, KeyError):
            self.blind += 1
            return "the Tier 1 service can't be seen"
        self.blind = 0
        if state['ActiveState'] not in ('inactive', 'failed'):
            return 'Tier 1 is running'
        ended = re.fullmatch(r'@(\d+)', state.get('ExecMainExitTimestamp', ''))
        today = now.replace(hour=TIER1_STARTS.hour, minute=TIER1_STARTS.minute, second=0, microsecond=0)
        if now.time() >= FREEZE and not (ended and int(ended[1]) >= today.timestamp()):
            return 'the desktops are kept free from 11:45Z until Tier 1 has ended, and it has not yet today'
        return None

    def seconds_left(self):
        """Until a round has to stop for the next Tier 1."""
        now = self.now()
        freeze = now.replace(hour=FREEZE.hour, minute=FREEZE.minute, second=0, microsecond=0)
        if now >= freeze:
            freeze += dt.timedelta(days=1)
        return (freeze - now).total_seconds() - STOPPING

    def must_stop(self):
        if self.told.is_set():
            return 'the round was told to stop'
        if (self.state / 'paused').exists():
            return 'the round was paused'
        if self.seconds_left() <= 0:
            return 'the desktops must be free for Tier 1'
        why = self.tier1()
        return None if self.blind and self.blind < 3 else why

    # --- what to run

    def catalog(self, tag):
        """The build's UI catalog on this machine, or None: a build artifact that needs a GitHub sign-in."""
        home = Path.home()
        for found in (*home.glob('putgd-lab/nightly/%s-*/artifacts/catalog/manifest.json' % tag),
                      home / 'work/map-suite/builds' / tag / 'catalog/manifest.json'):
            if found.is_file() and load(found, {})['build']['dirty'] is False:
                return found.parent
        if self.here is None:
            from tools.lab.map_suite import suite
            with contextlib.suppress(RuntimeError):   # GitHub no longer has it; a failed connection is another error
                return suite.fetch_catalog(tag)
        return None

    def newest(self):
        """(tag, catalog) of the newest published nightly that can be tested here."""
        url = 'https://api.github.com/repos/putgd/put.gd-desktop/releases?per_page=60'
        with urllib.request.urlopen(url, timeout=60) as reply:
            releases = [r for r in json.load(reply) if not r['draft'] and nightly.TAG.fullmatch(r['tag_name'])]
        for release in sorted(releases, key=lambda r: r['published_at'], reverse=True):
            if self.args.tag in (None, release['tag_name']) and (found := self.catalog(release['tag_name'])):
                return release['tag_name'], found
        raise SystemExit('no published nightly whose UI catalog is here')

    def current(self, tag):
        """The round to carry on with or to start, or None."""
        kept = load(self.state / 'round.json', None)
        if kept and not kept['closed'] and kept['tag'] != tag and all(kept['machines'].values()):
            say('a newer nightly is out, so the broken round on %s ends here' % kept['tag'])
            self.close(kept)
            print(summary(kept))
        elif kept and not kept['closed']:
            say('carrying on with the round of %s on %s' % (kept['started'], kept['tag']))   # its results are still out there
            return kept
        elif kept and kept['tag'] == tag and not self.args.now:
            age = self.now() - dt.datetime.fromisoformat(kept['started'])
            if age < dt.timedelta(days=1):
                return None
        off = load(self.state / 'machines.json', {})
        chosen = [m for m in self.args.machines if not off.get(m, {}).get('off')]
        started = self.now()
        # The driver is this checkout's own commit, as for Tier 1: every machine runs the same checks.
        driver = subprocess.run(['git', '-C', str(ROOT), 'rev-parse', 'HEAD'], check=True, capture_output=True, text=True).stdout.strip()
        return dict(id=started.strftime('%Y%m%dT%H%M%SZ'), started=started.isoformat(timespec='seconds'), tag=tag, driver=driver,
                    closed=False, machines={m: None for m in chosen})

    def known_results(self):
        """The results published so far, beside the ones of our own rounds."""
        from tools.lab.surface_map import automated, evidence_results
        folder = self.state / 'public'
        try:
            _, names = evidence_results.fetch(folder)
        except (subprocess.SubprocessError, OSError) as error:
            say('the published results could not be fetched (%s); older copies are used' % type(error).__name__)
            return
        for name in names:
            try:
                evidence_results.parse((folder / name).read_bytes())
            except automated.ResultError:
                (folder / name).unlink()

    def prepare(self, host, round_, catalog):
        repo, driver = THERE + '/repo', shlex.quote(round_['driver'])
        self.ask(host, CLONE.format(THERE, repo, driver, REPOSITORY), stdin=subprocess.DEVNULL)
        target = 'builds/%s/catalog' % round_['tag']
        if self.ask(host, 'test -f %s/%s/manifest.json && echo yes || true' % (THERE, target), stdin=subprocess.DEVNULL).strip() != b'yes':
            self.send(host, [catalog], target)
        self.send(host, [self.state / 'public', self.state / 'results'], 'results')

    def machine(self, host, round_, catalog, processes):
        """One machine's part, from its preparation to its report. Whatever goes wrong here costs only this machine."""
        report = None
        try:
            self.prepare(host, round_, catalog)
            job = dict(round=round_['id'], tag=round_['tag'], hours=self.args.hours, wait=self.args.wait,
                       recipes=self.args.recipes, seconds=max(0, self.seconds_left()), file=file_name(round_))
            process = subprocess.Popen(self.command(host, 'cd %s/repo && exec python3 tools/lab/map_suite/round.py work' % THERE),
                                       stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            process.stdin.write(json.dumps(job) + '\n')
            process.stdin.flush()
            processes[host] = process
            for line in process.stdout:
                if line.startswith('@round '):
                    report = json.loads(line[7:])
                elif line.strip():
                    say('%s: %s' % (host, self.plain(host, line.rstrip())))
            process.wait()
            with contextlib.suppress(OSError):   # a last beat that nobody read
                process.stdin.close()
            report = report or dict(outcome='skipped', reason='the connection was lost, or its worker broke (exit %d)' % process.returncode)
        except subprocess.TimeoutExpired:
            report = dict(outcome='skipped', reason='it did not answer in time')
        except subprocess.CalledProcessError as error:
            words = (error.stderr or b'').decode(errors='replace').strip().splitlines()
            report = (dict(outcome='skipped', reason='it could not be reached or prepared: ' + words[-1]) if words else
                      dict(outcome='interrupted', reason='another round is still using this machine'))
        except Exception as error:
            report = dict(outcome='skipped', reason='it could not be used: %s: %s' % (type(error).__name__, error))
        if document := report.pop('document', None):
            (self.state / 'results' / (file_name(round_) % MACHINES[host])).write_text(document, encoding='utf-8')
            try:
                self.fetch_kept(host, json.loads(document)['checks'])
            except (subprocess.SubprocessError, OSError, tarfile.TarError) as error:
                say('%s: the files that prove its results could not be fetched (%s), so they stay here' % (host, type(error).__name__))
        round_['machines'][host] = report
        report['reason'] = report['reason'] and self.plain(host, report['reason'])
        say('%s: %s%s' % (host, report['outcome'], ': ' + report['reason'] if report['reason'] else ''))

    def fetch_kept(self, host, rows):
        """Copy the files that prove these results from there. Only one whose content has the hash in its name is taken."""
        folder = self.state / 'kept'
        folder.mkdir(exist_ok=True)
        wanted = sorted({part['sha256'] for row in rows for part in row.get('proof', ()) if re.fullmatch('[0-9a-f]{64}', part.get('sha256', ''))}
                        - {path.stem for path in folder.iterdir()})
        for first in range(0, len(wanted), 20):
            # One that is gone there costs only itself.
            data = self.ask(host, 'cd %s/kept && for f in %s; do [ ! -f "$f" ] || echo "$f"; done | tar -cf - -T -'
                            % (THERE, ' '.join(digest + '*' for digest in wanted[first:first + 20])),
                            stdin=subprocess.DEVNULL)
            with tarfile.open(fileobj=io.BytesIO(data)) as archive:
                for member in archive:
                    if member.isfile() and re.fullmatch(r'[0-9a-f]{64}(\.[a-z0-9]{1,8})?', member.name):
                        content = archive.extractfile(member).read()
                        if hashlib.sha256(content).hexdigest() == member.name[:64]:
                            (folder / member.name).write_bytes(content)

    def run(self):
        if (self.state / 'paused').exists():
            say('paused: ' + (self.state / 'paused').read_text().strip())
            return 0
        why = self.tier1()
        if why or self.seconds_left() < LEAST:
            say('nothing starts: ' + (why or 'the desktops must be free for Tier 1 soon'))
            return 0
        tag, catalog = self.newest()
        round_ = self.current(tag)
        if round_ and round_['tag'] != tag and not (catalog := self.catalog(round_['tag'])):
            say('the UI catalog of %s is no longer here, so the broken round on it ends here' % round_['tag'])
            self.close(round_)
            print(summary(round_))
            catalog, round_ = self.catalog(tag), self.current(tag)
        if round_ is None:
            say('nothing to do: %s had its round, and the next is a day after it or with the next nightly' % tag)
            return 0
        for name in ('results', 'public'):
            (self.state / name).mkdir(exist_ok=True)
        self.known_results()
        nightly.save(self.state / 'round.json', round_)
        left = [host for host, report in round_['machines'].items() if not report or report['outcome'] == 'interrupted']
        say('%s on %s' % (round_['tag'], ', '.join(left) or 'no machine'))
        processes = {}
        threads = [threading.Thread(target=self.machine, args=(host, round_, catalog, processes)) for host in left]
        for thread in threads:
            thread.start()
        stopping = None
        while any(thread.is_alive() for thread in threads):
            if not stopping and (stopping := self.must_stop()):
                say('stopping: ' + stopping)
            for process in list(processes.values()):
                with contextlib.suppress(OSError, ValueError):
                    process.stdin.write((stopping or '') + '\n')
                    process.stdin.flush()
            if stopping:
                time.sleep(2)
            else:
                self.told.wait(BEAT)
        nightly.save(self.state / 'round.json', round_)
        if all(report['outcome'] != 'interrupted' for report in round_['machines'].values()):
            self.close(round_)
        print(summary(round_))
        return 0

    def close(self, round_):
        """The round is over: switch off what couldn't run twice in a row, and keep the summary."""
        machines = load(self.state / 'machines.json', {})
        for host, report in round_['machines'].items():
            if not report or report['outcome'] == 'interrupted':
                continue
            entry = machines.setdefault(host, {})
            real = report['outcome'] == 'finished' or any(r['result'] != 'couldnt-run' for r in report.get('results', []))
            if report.get('busy') and not real:
                continue        # somebody else had the desktop: that says nothing about the machine
            entry['misses'] = 0 if real else entry.get('misses', 0) + 1
            if entry['misses'] >= 2:
                entry['off'] = report['reason']
                report['switched_off'] = True
        nightly.save(self.state / 'machines.json', machines)
        round_['closed'] = True
        nightly.save(self.state / 'round.json', round_)
        (self.state / 'summaries').mkdir(exist_ok=True)
        (self.state / 'summaries' / (round_['id'] + '.txt')).write_text(summary(round_), encoding='utf-8')


def file_name(round_):
    return '%s-round-%s-%%s.json' % (round_['started'][:10], round_['id'][9:15])


def summary(round_):
    lines = ['Map checks of %s, started %s: %s' % (round_['tag'], round_['started'][:16].replace('T', ' ') + 'Z',
                                                   'finished' if round_['closed'] else 'not finished, the next run carries on')]
    for host, report in round_['machines'].items():
        for row in (report or {}).get('results', []):
            if row.get('red') and row['result'] == 'passed':
                lines.append('PASSED ALTHOUGH THE THING WAS BROKEN ON PURPOSE, so its pass says nothing: %s on %s' % (row['recipe'], MACHINES[host]))
    for host, report in round_['machines'].items():
        lines.append('')
        if not report:
            lines.append('%s (%s): not started' % (MACHINES[host], host))
            continue
        rows, broken = ([r for r in report.get('results', []) if bool(r.get('red')) == red] for red in (False, True))
        count = Counter(r['result'] for r in rows)
        lines.append('%s (%s): %d ran, %d passed, %d failed, %d couldn\'t run; %d min in %d turns; %s' % (
            MACHINES[host], host, len(rows), count['passed'], count['failed'], count['couldnt-run'], report.get('seconds', 0) // 60,
            report.get('turns', 0), {'finished': 'nothing left', 'time': 'time over', 'gave-up': 'gave up', 'skipped': 'could not go on',
                                     'interrupted': 'stopped'}[report['outcome']]
            + (', %d left' % report['left'] if report.get('left') else '') + (' (%s)' % report['reason'] if report['reason'] else '')))
        if report.get('commit'):
            lines.append('  code of the checks: ' + report['commit'][:12])
        if broken:
            lines.append('  broken on purpose right after it passed, %d: %d failed as they must' % (
                len(broken), sum(r['result'] == 'failed' for r in broken)))
        for row in rows:
            if row['result'] == 'failed':
                lines.append('  failed: %s: %s' % (row['recipe'], row['reason']))
        if report.get('look'):
            lines.append('  needs a look before it runs again on this build: ' + ', '.join(report['look']))
        for reason, times in Counter(r['reason'] for r in rows + broken if r['result'] == 'couldnt-run').most_common():
            lines.append("  couldn't run, %d: %s" % (times, reason))
        if report.get('refused'):
            lines.append('  kept on the machine, because the text looks private: ' + ', '.join(report['refused']))
        if report.get('stop_seconds') is not None:
            lines.append('  stopped and freed the desktop in %s s' % report['stop_seconds'])
        if rows:
            lines += ['  desktop: ' + d for d in report['left_behind']] or ['  desktop: the same before and after every turn']
        if report.get('switched_off'):
            lines.append('  switched off: two rounds in a row could not run here. `round.py on %s` uses it again.' % host)
    return '\n'.join(lines) + '\n'


# ------------------------------------------------------------------ publishing

DEPLOY = Path.home() / '.config/putgd-map-suite'     # on the machine that publishes, d69: a key for put.gd-evidence alone
REFUSED = 3                                          # exit code: something in a batch must not be published
FOUND = 77                                           # gitleaks's exit code for a finding; its own errors are 1


def deploy_environment(state):
    """What makes evidence.py push with the deploy key: by its path, never by its content."""
    key, pins = DEPLOY / 'evidence_deploy_key', DEPLOY / 'github_known_hosts'
    if not key.is_file():
        return {}
    options = ('BatchMode=yes', 'IdentitiesOnly=yes', 'StrictHostKeyChecking=yes', 'UpdateHostKeys=no', 'ForwardAgent=no',
               'AddKeysToAgent=no', 'ConnectTimeout=15', 'UserKnownHostsFile=%s' % pins, 'GlobalKnownHostsFile=/dev/null')
    return dict(PUTGD_EVIDENCE_REMOTE='git@github.com:putgd/put.gd-evidence.git', PUTGD_EVIDENCE_DIR=str(state / 'evidence'),
                GIT_SSH_COMMAND=shlex.join(['ssh', '-F', '/dev/null', '-i', str(key), *(w for o in options for w in ('-o', o))]))


def own_clone():
    """Our clone on this machine, with a name for commits in its own settings: d69 has none, and gets none."""
    clone = Path.home() / THERE / 'repo'
    if not (clone / '.git').is_dir():
        head = subprocess.run(['git', '-C', str(ROOT), 'rev-parse', 'HEAD'], check=True, capture_output=True, text=True).stdout.strip()
        subprocess.run(['sh', '-c', CLONE.format(THERE, clone, head, REPOSITORY)], cwd=Path.home(), check=True, capture_output=True, timeout=600)
    for key, value in (('user.name', 'put.gd map suite'), ('user.email', 'noreply@put.gd')):
        subprocess.run(['git', 'config', '--local', key, value], cwd=clone, check=True)
    return clone


def scanner(state):
    """gitleaks as CI uses it, in our own folder: the git hooks' code fetches it and checks its pinned SHA-256."""
    os.environ['XDG_CACHE_HOME'] = str(state / 'cache')
    sys.path.insert(0, str(ROOT / 'tools/git-hooks'))
    import hooklib
    try:
        return hooklib.fetch(stream=sys.stderr)
    except (SystemExit, Exception) as error:
        raise OSError('gitleaks could not be fetched: %s' % error) from None


READER = """import json, sys
sys.path.insert(0, '.')
from tools.lab.surface_map import automated, evidence_results
def reads(document):
    try:
        evidence_results.parse(json.dumps(document).encode())
        return True
    except automated.ResultError:
        return False
print(json.dumps([reads(document) for document in json.load(sys.stdin)]))"""


def newest_nightly():
    """The tag of the newest published nightly, found as the redraw finds it: the map is drawn with that code."""
    from tools.lab.surface_map import redraw

    def get(path):
        with urllib.request.urlopen('https://api.github.com/' + path, timeout=60) as reply:
            return json.load(reply)
    try:
        tag = redraw.newest(get)
    except (ValueError, TypeError, KeyError, http.client.HTTPException):
        raise OSError('GitHub gave no list of the releases') from None
    if not tag:
        raise OSError('there is no published nightly to read the results')
    return tag


def code_of(tag, folder):
    """Unpack GitHub's archive of TAG into FOLDER; returns where. Not with git, which could reach another checkout."""
    archive = Path(folder) / 'archive'
    try:
        with urllib.request.urlopen('%s/archive/refs/tags/%s.tar.gz' % (REPOSITORY, tag), timeout=60) as reply, archive.open('wb') as out:
            shutil.copyfileobj(reply, out)
        with tarfile.open(archive) as tar:
            tar.extractall(folder, filter='data')
        where, = (path for path in Path(folder).iterdir() if path.is_dir())
    except (http.client.HTTPException, tarfile.TarError, EOFError, zlib.error, ValueError) as error:
        raise OSError('the code of %s could not be fetched: %s' % (tag, error)) from None
    return where


def readable(documents, code):
    """For each document, whether the code in the folder CODE accepts it. -I: nothing of another checkout may help it."""
    return json.loads(subprocess.run([sys.executable, '-I', '-B', '-c', READER], input=json.dumps(documents), cwd=code, check=True,
                                     capture_output=True, text=True, timeout=300).stdout)


def usable(files, folder, code, numbers, told):
    """Copy to FOLDER what may go out of these files: not the results that name what this map doesn't have, nor those that
    the nightly whose code CODE() gives would refuse a whole file for, nor those that proven.py holds back.
    Of a file in NUMBERS only the results listed there are looked at. Of a failure that nobody has explained only the fact goes out,
    once: those in TOLD are known.
    Returns the unknown names, one per result, and by file the numbers of the results that wait for a newer nightly, and
    those that are held back and may still go out; then how many can't any more, and
    everything that is held back with the reason."""
    from tools.lab.surface_map import automated, evidence_results, proven
    model, rules, names, known, everything = automated.read('model.json'), automated.read('release/checks.json')['checks'], [], [], []
    for path in files:
        try:
            rows = evidence_results.parse(path.read_bytes())
        except automated.ResultError as error:
            raise automated.ResultError('%s: %s' % (path.name, error)) from None
        everything += rows
        for number in numbers.get(path.name, range(len(rows))):
            if found := automated.unknown(rows[number], model, rules):
                names.append(', '.join(found))
            else:
                known.append((path, number, rows[number]))
    if wrong := proven.left_out(everything):
        raise automated.ResultError(wrong)
    agreements = proven.agreed()
    known = [(path, number, evidence_results.about_its_issue(row, agreements)) for path, number, row in known]
    documents, failed = {path: json.loads(path.read_text(encoding='utf-8')) for path, _, _ in known}, proven.failed
    answers = readable([dict(documents[path], checks=[proven.public(row)], **({'unexplained': [proven.fact(row)]} if failed(row) else {}))
                        for path, _, row in known], code()) if known else []
    late, held, kept, facts, gone, oldest = {}, {}, {}, {}, 0, evidence_results.oldest()
    for (path, number, _), reads in zip(known, answers):
        if not reads:
            late.setdefault(path.name, []).append(number)
    read = [(path, number, row) for (path, number, row), reads in zip(known, answers) if reads]
    out, back = proven.sift([row for _, _, row in read], None, agreements, everything)
    out = {id(row) for row in out}
    for path, number, row in read:
        if id(row) in out:
            kept.setdefault(path, []).append(row)      # evidence_results.publish takes out what is only for us
        elif proven.unexplained(row, agreements) if failed(row) else not proven.undated(row) and row['at'] >= oldest:
            held.setdefault(path.name, []).append(number)
            if failed(row) and number not in told.get(path.name, ()):
                facts.setdefault(path, []).append(proven.fact(row))
        else:
            gone += 1
    for path in {**kept, **facts}:
        nightly.save(Path(folder) / path.name, dict(documents[path], checks=kept.get(path, []), **({'unexplained': facts[path]} if path in facts else {})))
    return names, late, held, gone, back


def publish(state, really):
    """(exit code, what happened). One record in put.gd-evidence for the results files of the rounds that ended since
    the last time, or nothing at all: a file the checks refuse switches publishing off until somebody has looked at it."""
    from tools.lab.surface_map import automated, evidence_results, proven
    os.environ['PUTGD_MAP_KEPT'] = str(state / 'kept')      # evidence.py looks at the proofs once more, by itself
    kept, off = state / 'published.json', state / 'publishing-off'
    if off.exists():
        return REFUSED, 'PUBLISHING IS SWITCHED OFF: ' + off.read_text(encoding='utf-8').strip()
    done, latest = load(kept, {}), load(state / 'round.json', None)
    still = file_name(latest) % '' if latest and not latest['closed'] else None
    files, waiting, refuser = {}, done.pop('waiting', {}), done.pop('refuser', None)   # results that REFUSER's code refuses
    unproven = done.pop('unproven', {})     # results that proven.py holds back
    for path in sorted((state / 'results').glob('[0-9]*.json')):
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        if done.get(path.name) != digest:
            waiting.pop(path.name, None)
            unproven.pop(path.name, None)
        if still and path.name.startswith(still[:-5]):   # that one may still grow
            continue
        if done.get(path.name) != digest or path.name in waiting or path.name in unproven:
            files[path] = digest
    if not files:
        return 0, 'Nothing new to publish.'
    try:
        with tempfile.TemporaryDirectory(dir=state) as folder, tempfile.TemporaryDirectory(dir=state) as unpacked:
            tag = newest_nightly()
            same = {path.name: waiting[path.name] for path in files if path.name in waiting and tag == refuser}
            numbers = {name: ([] if same else waiting.get(name, [])) + unproven.get(name, []) for name in {*waiting, *unproven}}
            names, held, unproven, gone, back = usable(files, folder, functools.cache(lambda: code_of(tag, unpacked)), numbers, unproven)
            held = {name: same.get(name, []) + held.get(name, []) for name in {*same, *held}}
            text = '%d results are left out, because the map has no such name: %s\n' % (
                len(names), '; '.join(sorted(set(names)))) if names else ''
            if held:
                text += '%d results wait for a nightly newer than %s, which draws the map and would refuse them\n' % (
                    sum(map(len, held.values())), tag)
            batch = sorted(Path(folder).iterdir())
            if said := proven.hold(back, None, not really):
                text += said + '\n'
            if gone:
                text += '%d of them are not looked at again: they are too old, or nobody can say which commit made them, or the failure was ours\n' % gone
            kept_back = {'waiting': held, 'refuser': tag, 'unproven': unproven}
            if not batch:
                if really:   # so that the same results aren't looked at and counted every time
                    nightly.save(kept, {**done, **{path.name: digest for path, digest in files.items()}, **kept_back})
                return 0, text + 'Nothing is left to publish.'
            gitleaks = scanner(state)
            for path in batch:
                code = subprocess.run([str(gitleaks), 'dir', str(path), '--config', str(ROOT / '.gitleaks.toml'), '--redact', '--no-banner',
                                       '--exit-code', str(FOUND)], stdin=subprocess.DEVNULL, capture_output=True, timeout=120).returncode
                if code == FOUND:
                    raise automated.ResultError('%s: gitleaks found what looks like a secret' % path.name)
                if code:
                    raise OSError('gitleaks could not read %s (exit %d)' % (path.name, code))
            os.environ['GITLEAKS_BIN'] = str(gitleaks)   # evidence.py scans once more, by the rules of its repository
            if deploy := deploy_environment(state):
                for name in ('GH_TOKEN', 'GITHUB_TOKEN'):
                    os.environ.pop(name, None)
                os.environ.update(deploy)
                os.chdir(own_clone())
            code = evidence_results.publish(batch, dry_run=not really, redraw=False, listed=True)   # the map is drawn again once a day
    except automated.ResultError as error:
        off.write_text('%s\n' % error, encoding='utf-8')
        return REFUSED, ('NOTHING WAS PUBLISHED, AND PUBLISHING IS NOW SWITCHED OFF: %s\n'
                         'Look at that file, then run `round.py publishing-on`.' % error)
    except (OSError, subprocess.SubprocessError) as error:
        return 1, 'Not published, and kept for the next time: %s' % error
    if code:
        return code, text + 'Not published: put.gd-evidence could not be reached or refused it. The batch is kept for the next time.'
    if not really:
        return 0, text + 'Dry run: %d files would be published with --really.' % len(batch)
    nightly.save(kept, {**done, **{path.name: digest for path, digest in files.items()}, **kept_back})
    return 0, text + 'Published %d files.' % len(batch)


def main(argv=None):
    os.environ['SSH_ASKPASS_REQUIRE'] = 'never'   # no ssh of ours, or of git, may put a password box on somebody's screen
    os.environ.pop('SSH_ASKPASS', None)
    if (sys.argv[1:] if argv is None else argv) == ['work']:
        return work()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--state', type=Path, help='where rounds are kept; default: %s/state on a builder, work/map-round elsewhere' % THERE)
    parser.add_argument('--ssh-key', default=os.environ.get('MAP_ROUND_SSH_KEY', str(desktop_lock.IDENTITY)), metavar='FILE',
                        help='or MAP_ROUND_SSH_KEY in the environment')
    parser.add_argument('--known-hosts', default=os.environ.get('MAP_ROUND_KNOWN_HOSTS', str(desktop_lock.PINS / 'MACHINE/known_hosts')),
                        metavar='FILE', help="a machine's pinned host keys, with MACHINE for its name; or MAP_ROUND_KNOWN_HOSTS")
    actions = parser.add_subparsers(dest='action', required=True)
    running = actions.add_parser('run')
    running.add_argument('--machines', type=lambda text: text.split(','), default=list(MACHINES))
    running.add_argument('--tag', help='this published nightly instead of the newest')
    running.add_argument('--now', action='store_true', help='a new round although this nightly just had one')
    running.add_argument('--hours', type=float, default=3, help='the most one round takes on a machine (default 3)')
    running.add_argument('--wait', type=float, help='minutes to wait for a busy machine (default: as long as --hours lasts)')
    running.add_argument('--recipes', default='*', help='only these, as for suite.py')
    running.add_argument('--publish', action='store_true', help='publish the results of every round that has ended, as `publish --really` does')
    running.add_argument('--at', type=dt.datetime.fromisoformat, metavar='TIME',
                         help='pretend that it is TIME, such as 2026-12-22T11:50:00+00:00, to see what the schedule would do')
    actions.add_parser('status')
    actions.add_parser('pause').add_argument('reason', nargs='?', default='no reason given')
    actions.add_parser('unpause')
    actions.add_parser('on').add_argument('machine', choices=list(MACHINES))
    actions.add_parser('publishing-on', help='after a refused batch, once somebody has looked at it')
    publishing = actions.add_parser('publish')
    publishing.add_argument('--really', action='store_true', help='publish; without it this is a dry run')
    args = parser.parse_args(argv)
    if unknown := set(getattr(args, 'machines', ())) - set(MACHINES):
        parser.error('unknown machine: ' + ', '.join(sorted(unknown)))
    args.at = getattr(args, 'at', None)
    round_ = Round(args)
    args.state = round_.state = args.state or (Path.home() / THERE / 'state' if round_.here else ROOT / 'work/map-round')
    args.state = round_.state = args.state.resolve()
    args.state.mkdir(parents=True, exist_ok=True)
    if args.action == 'run':
        with (args.state / 'lock').open('a') as lock:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                say('a round is running already')
                return 0
            for number in (signal.SIGTERM, signal.SIGINT):
                signal.signal(number, lambda *_: round_.told.set())
            code = round_.run()
            if args.publish and not round_.told.is_set() and not (args.state / 'paused').exists():
                code, text = publish(args.state, really=True)
                print(text)
                latest = load(args.state / 'round.json', None)
                if latest and latest['closed']:
                    with (args.state / 'summaries' / (latest['id'] + '.txt')).open('a', encoding='utf-8') as stream:
                        stream.write(text + '\n')
            return code
    if args.action == 'publish':
        code, text = publish(args.state, args.really)
        print(text)
        return code
    if args.action == 'pause':
        (args.state / 'paused').write_text(args.reason + '\n', encoding='utf-8')
    elif args.action == 'unpause':
        (args.state / 'paused').unlink(missing_ok=True)
    elif args.action == 'publishing-on':
        (args.state / 'publishing-off').unlink(missing_ok=True)
    elif args.action == 'on':
        machines = load(args.state / 'machines.json', {})
        machines.pop(args.machine, None)
        nightly.save(args.state / 'machines.json', machines)
    kept = load(args.state / 'round.json', None)
    print(summary(kept) if kept else 'no round yet')
    for host, entry in load(args.state / 'machines.json', {}).items():
        if entry.get('off'):
            print('%s is switched off: %s' % (host, entry['off']))
    for name in ('paused', 'publishing-off'):
        if (args.state / name).exists():
            print('%s: %s' % (name, (args.state / name).read_text(encoding='utf-8').strip()))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
