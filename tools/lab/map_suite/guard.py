#!/usr/bin/env python3
"""Keep automated test runs from filling or overloading a lab builder (stdlib only).

  guard.py run --need-disk-gib N --need-ram-gib N --timeout S --output DIR --max-output-gib N
               [--name NAME] [--guest] -- COMMAND...
  guard.py register PID [START]    from inside a job: stop this process too when the job ends
  guard.py stop JOB [REASON]       stop a job that can't succeed any more, by its id or name
  guard.py reap                    clean up after jobs whose guard process died
  guard.py status                  what runs here and what could start now

    with guard.job('capture', need_disk_gib=8, need_ram_gib=5, timeout=1800, output=folder,
                   max_output_gib=2, guest=True) as job:
        job.track(overlay)                       # its growth counts against need_disk_gib
        job.at_end(['python3', 'retire.py'])     # runs after the processes are gone, also after a crash
        job.run(['python3', 'launch.py'], timeout=min(600, job.remaining()))
        job.register(qemu_pid)
        if doomed:
            job.stop('the app never started')    # as a breach would; also from another thread
            job.check()                          # raises CouldntRun; so do job.run() and leaving the block

A start is refused, and a running job is stopped, when the machine would keep less than 30 GiB of disk
or 4 GiB of memory after what the job still has to use, or is losing it so fast that it would by the
next look. Both raise CouldntRun with a plain reason; the
command prints {"result": "couldnt-run", "reason": ...} and exits 75. A command that ran keeps its own
exit status.

A job's processes are the ones that carry its random id in their environment, the ones registered by
exact PID and start time, and those processes' own groups. Nothing is ever looked up by name to be
stopped. While a job is open the id is in os.environ, so what the job starts without job.run() carries
it too; a process that gets a clean environment (systemd, sudo, D-Bus activation) must be registered.
One process holds one job at a time.

Tier 1, the nightly desktop check, has every builder from 12:15Z until it ends, and only d69 can see its end. On a day
when the builders are handed back earlier, ~/work/map-suite/tier1-over.json on the builder says so:

  {"machine": "k72", "date": "2026-12-22", "from": "2026-12-22T12:04:00Z", "until": "2026-12-22T16:45:00Z",
   "said_by": "the Sr Manager", "run": {"tag": "v26.1222.9554-nightly", "started": "2026-12-22T11:37:00Z"}}

Only the lead of the map's checks writes it, on the Sr Manager's word. It counts on that machine and day, between `from`
and `until`, for jobs whose time limit ends by then. While Tier 1 runs or holds a lock here, it counts for nothing.

Tier 1's own check on this machine's desktop (nightly_own_desktop.py) is a job too. It says so in PUTGD_GUARD_FOR_TIER1, and
then its own run and hours don't keep it out. A lock or virtual machine Tier 1 left behind still does, like every other limit.
"""
import argparse
import contextlib
import datetime as dt
import fcntl
import json
import math
import os
from pathlib import Path
import re
import secrets
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from tools.lab import desktop_lock, storage_preflight  # noqa: E402

GIB = 2**30
DISK_FLOOR, RAM_FLOOR = 30, 4  # GiB that stay free; the variables below can only raise them
MAX_JOBS, MAX_JOBS_LOCKED = {'nixos66': 7}, {'nixos66': 7}  # every other builder: 4, and 2 while a session holds the desktop
MAX_GUESTS = {'nixos66': 5, 'd69': 3, 'f44': 3, 'k72': 3, 'm74': 3, 'aurora-amd': 3}  # every other builder: 1; disk and memory decide before that
EVERY = 5  # seconds between two looks at a running job
TERM_GRACE, KILL_GRACE, END_TIMEOUT, LOCK_WAIT = 20, 10, 300, 120
COULDNT_RUN = 75
VARIABLE = 'PUTGD_MAP_SUITE_JOB'
STATE = Path.home() / 'putgd-lab/map-suite'
NIGHTLY_UNIT = 'putgd-nightly-desktops.service'  # on d69 only; its timer fires at 12:30Z
NIGHTLY_OWNER, NIGHTLY_SLOT = 'nightly-desktops', 'tier1-guest.lock.d'  # what nightly_desktops.py holds while it uses a builder
TIER1_VARIABLE = 'PUTGD_GUARD_FOR_TIER1'  # set by nightly_own_desktop.py and by nobody else
NOTE = Path.home() / 'work/map-suite/tier1-over.json'
ONLY = 'only-guest'  # in STATE: which virtual machine has to be the only one
# As /proc names it, also NixOS's wrapped one. Not kwin_wayland_wrapper, which outlives KWin.
KWIN = re.compile(r'\.?kwin_(wayland|x11)(-w)?')
# KWin's three messages, by whose drawing caused the reset, and the kernel's own report.
RESET = (r'A graphics reset (not )?attributable to the current GL context|A graphics reset of an unknown cause'
         r'|GPU HANG: |context reset due to GPU hang')
QEMU = re.compile(r'\.?qemu-(system-|kvm)')


def kwin_started():
    """This user's newest KWin as (pid, its start in seconds since 1970), or None where none runs."""
    found = []
    for pid, (start, _group, state) in processes().items():
        try:
            # KWin's folder in /proc belongs to root, because it may set its own priority, so its owner is read here.
            said = dict(line.split(':\t', 1) for line in Path(f'/proc/{pid}/status').read_text(errors='replace').splitlines()[:12] if ':\t' in line)
        except OSError:  # gone
            continue
        if state not in 'ZX' and KWIN.fullmatch(said['Name']) and int(said['Uid'].split()[0]) == os.getuid():
            found.append((int(start), pid))
    if not found:
        return None
    ticks, pid = max(found)
    return pid, time.time() - time.clock_gettime(time.CLOCK_BOOTTIME) + ticks / os.sysconf('SC_CLK_TCK')


def graphics_reset():
    """Why nothing on this desktop's screen can be judged, or None. After a reset of the graphics chip Plasma draws wrong until KWin is
    started again (#3475). Only the kernel and that KWin are asked: any other program may write the same words."""
    kwin = kwin_started()
    if kwin is None:
        return None
    pid, since = kwin
    unread = "this desktop's log could not be read for a reset of the graphics chip"
    try:
        found = subprocess.run(['journalctl', '-b', '--since', '@%d' % math.ceil(since), '-q', '-o', 'short-unix', '--no-pager', '-n', '1',
                                '--grep', RESET, '_TRANSPORT=kernel', '+', '_PID=%d' % pid], capture_output=True, text=True, errors='replace', timeout=60)
    except (OSError, subprocess.SubprocessError) as error:
        raise CouldntRun(unread) from error
    # journalctl exits with 1 both when it finds nothing and when it fails, but then it says why; a killed one says nothing.
    if found.returncode not in (0, 1) or found.stderr.strip() and not found.stdout.strip():
        raise CouldntRun(unread)
    if not found.stdout.strip():
        return None
    when = dt.datetime.fromtimestamp(float(found.stdout.split()[0]), dt.timezone.utc)
    return f'the graphics chip was reset at {when:%Y-%m-%d %H:%MZ}, and KWin has not been started again since'


class CouldntRun(Exception):
    """The machine, not the app, is why this has no result."""


# --- processes

def processes():
    """{pid: (start time, process group, state)} of every process on the machine."""
    found = {}
    for entry in Path('/proc').glob('[0-9]*'):
        try:
            fields = (entry / 'stat').read_text(errors='replace').rpartition(')')[2].split()
            found[int(entry.name)] = (fields[19], int(fields[2]), fields[0])
        except (OSError, IndexError):
            pass
    return found


def alive(pid, start, table=None):
    """True while that very process runs: a killed one its parent hasn't collected is gone."""
    row = (processes() if table is None else table).get(pid)
    return bool(row) and row[0] == start and row[2] not in 'ZX'


def read_proc(pid, name):
    try:
        return Path(f'/proc/{pid}/{name}').read_bytes().split(b'\0')
    except OSError:  # gone, or another user's
        return []


def shared(pid):
    """Podman's own processes serve every container of this user, also other people's builds: never stop one,
    whoever started it."""
    try:
        return Path(f'/proc/{pid}/comm').read_text().strip() in ('catatonit', 'conmon', 'podman')
    except OSError:  # gone
        return False


def job_processes(job_id):
    """Exactly this job's live processes, as (pid, start time)."""
    table, mark = processes(), f'{VARIABLE}={job_id}'.encode()
    known = {pid for pid, start in registered(job_id) if pid in table and table[pid][0] == start}
    return [(pid, start) for pid, (start, group, state) in table.items() if state not in 'ZX' and pid != os.getpid()
            and (pid in known or group in known or mark in read_proc(pid, 'environ'))]


def stop(find):
    """TERM what find() returns, then KILL what is left. Returns the processes that survived both."""
    everything = find

    def find():
        return [(pid, start) for pid, start in everything() if not shared(pid)]

    for number, grace in ((signal.SIGTERM, TERM_GRACE), (signal.SIGKILL, KILL_GRACE)):
        told, end = set(), time.monotonic() + grace
        while left := find():
            for pid, start in left:
                if (pid, start) in told:
                    continue
                told.add((pid, start))
                with contextlib.suppress(OSError):
                    handle = os.pidfd_open(pid)  # pins the process, so a reused PID is never signalled
                    try:
                        if alive(pid, start):
                            signal.pidfd_send_signal(handle, number)
                    finally:
                        os.close(handle)
            if time.monotonic() > end:
                break
            time.sleep(0.1)
        else:
            return []
    return find()


def guests():
    """The PIDs of every QEMU machine here, whoever started it."""
    return {pid for pid, (_, _, state) in processes().items()
            if state not in 'ZX' and QEMU.match(os.path.basename(os.fsdecode((read_proc(pid, 'cmdline') or [b''])[0])))}


def using(text):
    """The PIDs of the other processes here that have TEXT in their command line."""
    mark = os.fsencode(str(text))
    return {pid for pid, (_, _, state) in processes().items()
            if state not in 'ZX' and pid != os.getpid() and mark in b'\0'.join(read_proc(pid, 'cmdline'))}


def only_guest():
    """True while a virtual machine is here that has to be the only one: its job is open, or anything still runs with its folder.
    So it also counts after a job that had to leave its machine up, and nobody needs to take the note away."""
    try:
        note = json.loads((STATE / ONLY).read_text())
    except FileNotFoundError:
        return False
    return (STATE / f'{note["job"]}.json').exists() or bool(using(note['run']))


# --- job records: ID.json, and beside it ID.pids (registered), ID.end (commands), ID.used (GiB so far)
# and ID.stop (why somebody stopped it)

def boot_id():
    return Path('/proc/sys/kernel/random/boot_id').read_text().strip()


def replace(path, value):
    temporary = path.with_name(f'.{path.name}.{os.getpid()}')
    temporary.write_text(json.dumps(value))
    os.replace(temporary, path)


def append(job_id, kind, value):
    with (STATE / f'{job_id}.{kind}').open('a') as stream:
        stream.write(json.dumps(value) + '\n')


def lines(job_id, kind):
    with contextlib.suppress(FileNotFoundError):
        return [json.loads(line) for line in (STATE / f'{job_id}.{kind}').read_text().splitlines()]
    return []


def registered(job_id):
    return [tuple(row) for row in lines(job_id, 'pids')]


def records():
    found = []
    for path in sorted(STATE.glob('*.json')):
        with contextlib.suppress(FileNotFoundError):  # that job just ended
            found.append(json.loads(path.read_text()))
    return found


def owned(record, table=None):
    return record['boot'] == boot_id() and alive(*record['owner'], table)


def still_to_use(record):
    used = (lines(record['id'], 'used') or [[0, 0]])[0]
    return [max(0, need - got) for need, got in zip((record['disk'], record['ram']), used)]


def register(pid, start=None, job_id=None):
    """Make stop and reap reach this process: for one started outside the job's own environment."""
    job_id = job_id or os.environ.get(VARIABLE)
    if not job_id or not (STATE / f'{job_id}.json').is_file():
        raise ValueError('not inside a guarded job')
    current = processes().get(pid)
    if not current or (start is not None and current[0] != str(start)):
        raise ValueError(f'process {pid} is not running, or is not the one that was started')
    if os.stat(f'/proc/{pid}').st_uid != os.getuid() or pid == json.loads((STATE / f'{job_id}.json').read_text())['owner'][0]:
        raise ValueError(f'process {pid} is not the job\'s to stop')
    append(job_id, 'pids', [pid, current[0]])


def finish(record):
    """Stop the job's processes, run its cleanup commands, forget it. Returns what went wrong, as text."""
    job_id, wrong = record['id'], []
    if record['boot'] == boot_id():
        left = stop(lambda: job_processes(job_id))
        if left:  # it still uses the machine, so its slot stays taken
            return [f'{len(left)} processes could not be stopped']
    for command in reversed(lines(job_id, 'end')):
        try:
            code = subprocess.Popen(command['argv'], cwd=command['cwd'], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                    stderr=subprocess.DEVNULL, start_new_session=True, env={**os.environ, VARIABLE: job_id}).wait(END_TIMEOUT)
        except subprocess.TimeoutExpired:
            code = 'no exit in time'
        except OSError as error:  # its program or folder is gone; that must not block later starts
            code = type(error).__name__
        if code:
            wrong.append(f'cleanup command {os.path.basename(command["argv"][0])} failed ({code})')
        stop(lambda: job_processes(job_id))
    for kind in ('pids', 'end', 'used', 'stop', 'json'):
        (STATE / f'{job_id}.{kind}').unlink(missing_ok=True)
    return wrong


@contextlib.contextmanager
def mutex():
    """One start or cleanup at a time on this builder; the kernel frees it when its holder dies."""
    STATE.mkdir(mode=0o700, parents=True, exist_ok=True)
    with (STATE / 'lock').open('a') as handle:
        end = time.monotonic() + LOCK_WAIT
        while True:
            try:
                fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except BlockingIOError:
                if time.monotonic() > end:
                    raise CouldntRun('another job is still starting or being cleaned up') from None
                time.sleep(0.1)
        yield


def reap_dead():
    """Finish every job whose owner is gone. The caller holds the mutex."""
    return [dict(job=record['name'], id=record['id'], problems=finish(record)) for record in records() if not owned(record)]


# --- the machine

def machine():
    """This builder's name. Its lab address must be one of its own, which no other machine can say."""
    if desktop_lock.in_container():
        return 'container'
    for name, (address, _) in desktop_lock.HOSTS.items():
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe, contextlib.suppress(OSError):
            probe.bind((address, 0))
            if Path(desktop_lock.LOCK_DIR).expanduser().is_dir():
                return name
    raise CouldntRun('this machine is not one of the six lab builders')


def floors():
    return (max(DISK_FLOOR, float(os.environ.get('PUTGD_GUARD_DISK_FLOOR_GIB', 0))),
            max(RAM_FLOOR, float(os.environ.get('PUTGD_GUARD_RAM_FLOOR_GIB', 0))))


def memory_available():
    return desktop_lock.mem_available() / GIB


def size(path):
    """GiB on disk under path."""
    total = 0
    for folder, _, files in os.walk(path):
        for name in [folder, *(os.path.join(folder, name) for name in files)]:
            with contextlib.suppress(FileNotFoundError):
                total += os.lstat(name).st_blocks * 512
    return total / GIB


def memory_used(pids):
    """GiB of memory these processes hold, shared pages counted once."""
    total = 0
    for pid in pids:
        with contextlib.suppress(OSError, AttributeError):
            total += int(re.search(r'\nPss:\s+(\d+) kB', Path(f'/proc/{pid}/smaps_rollup').read_text())[1]) * 1024
    return total / GIB


def desktop_holder(host):
    """Who else holds this builder's desktop lock, or None."""
    lock = desktop_lock.Desktop(Path(desktop_lock.LOCK_DIR).expanduser(), host)
    current = lock.state(desktop_lock.now_utc())
    # As for the quiet lease: a stale lock (no heartbeat) may still be in use, an expired one is not.
    if current['state'] in ('free', 'expired') or (current['state'] == 'invalid' and current['breakable']):
        return None
    record = current.get('lock', {})
    if record.get('session') and record['session'] == os.environ.get(desktop_lock.SESSION_VARIABLE):
        return None
    return record.get('owner', 'unreadable lock')


def nightly_running():
    """True while a Tier 1 worker or controller runs here."""
    commands = [read_proc(pid, 'cmdline') for pid in processes()]
    return any(b'python' in words[0] and any(os.path.basename(word) == b'nightly_desktops.py' for word in words[1:4])
               for words in commands if words)


def nightly_ended(host, now):
    """True once today's Tier 1 run is known to be over here: d69's service has exited since 12:30Z. No other
    builder can tell, so they stay Tier 1's until 18:00Z."""
    if host != 'd69':
        return False
    began = now.replace(hour=12, minute=30, second=0, microsecond=0)
    shown = subprocess.run(['systemctl', '--user', 'show', NIGHTLY_UNIT, '--timestamp=unix', '-p', 'ActiveState,ExecMainExitTimestamp'],
                           capture_output=True, text=True, timeout=10).stdout
    ended = re.search(r'ExecMainExitTimestamp=@(\d+)', shown)
    return bool(re.search('ActiveState=(inactive|failed)', shown)) and bool(ended) and int(ended[1]) >= began.timestamp()


def nightly_locked(host):
    """True while Tier 1 holds this builder: its desktop or Proton lock, or the place of its virtual machine, which stays
    after a run that needs a person. A lock nobody can read may be its."""
    folder = Path(desktop_lock.LOCK_DIR).expanduser()
    held = [desktop_lock.Desktop(folder, host, resource=name).state(desktop_lock.now_utc()) for name in ('desktop', 'proton')]
    return os.path.lexists(folder / NIGHTLY_SLOT) or any(
        not lock['breakable'] if lock['state'] == 'invalid' else
        lock['state'] not in ('free', 'expired') and lock['lock']['owner'] == NIGHTLY_OWNER for lock in held)


def handed_back(host, now):
    """(until when the note gives this machine back, or None; what the note says, or why it doesn't count)."""
    def when(text):
        return dt.datetime.strptime(text, '%Y-%m-%dT%H:%M:%SZ').replace(tzinfo=dt.timezone.utc)
    try:
        note = json.loads(NOTE.read_text(encoding='utf-8'))
        since, until, started = when(note['from']), when(note['until']), when(note['run']['started'])
        whole = started < since < until and all(isinstance(word, str) and word.strip() for word in (note['said_by'], note['run']['tag']))
        machine_, day = note['machine'], note['date']
    except FileNotFoundError:
        return None, 'is not there'
    except (OSError, ValueError, KeyError, TypeError):
        whole = False
    if not whole:
        return None, 'can\'t be read or is not complete'
    if machine_ != host:
        return None, 'is for another machine'
    if not day == since.strftime('%Y-%m-%d') == until.strftime('%Y-%m-%d') == now.strftime('%Y-%m-%d'):
        return None, 'is not for today'
    if not since <= now < until:
        return None, f'counts only from {since:%H:%M}Z to {until:%H:%M}Z'
    return until, f'gives this machine back until {until:%H:%M}Z, said by {note["said_by"]}, after {note["run"]["tag"]} of {started:%H:%M}Z'


def nightly_refusal(now, timeout, running, ended, locked=False, until=None, note='is not there'):
    """Tier 1 owns every builder from 12:15Z until its run ends. Until and note: what handed_back() found."""
    if running:
        return 'the nightly desktop check is running here'
    if locked:
        return 'the nightly desktop check still holds a lock here'
    if 12 <= now.hour < 18 and not ended:
        if not until:
            return ('the nightly desktop check has this machine from 12:00Z until it ends (18:00Z if that can\'t be seen here); '
                    f'the note {NOTE.name} {note}')
        if now + dt.timedelta(seconds=timeout) > until:
            return f'its time limit would run past {until:%H:%M}Z, until when the note {NOTE.name} gives this machine back'
    if now + dt.timedelta(seconds=timeout) > next_nightly(now):
        return 'its time limit would run past 12:15Z, when the nightly desktop check needs this machine'
    return None


def next_nightly(now):
    today = now.replace(hour=12, minute=15, second=0, microsecond=0)
    return today if now < today else today + dt.timedelta(days=1)


def free_until(host, now):
    """When a job that may start now has to be over because of Tier 1."""
    until = 12 <= now.hour < 18 and not nightly_ended(host, now) and handed_back(host, now)[0]
    return until or next_nightly(now)


def room(free, still, floor, what, before=None):
    """Why free space is not enough, or None. before: what was spare one look ago."""
    spare = free - still
    text = f'{what}: {free:.1f} GiB free, {still:.1f} GiB still to be used, and {floor:g} GiB must stay free'
    if spare < floor:
        return text
    if before is not None and spare - (before - spare) < floor:
        return text + f'; it fell by {before - spare:.1f} GiB in {EVERY} s'
    return None


def look(output):
    """What decides a start, read from this machine now. The caller holds the mutex."""
    host, now = machine(), dt.datetime.now(dt.timezone.utc)
    disk = storage_preflight.classify_filesystem(storage_preflight.measure_filesystem(output))
    running = nightly_running()
    open_jobs, virtual = records(), guests()
    until, note = handed_back(host, now)
    return dict(
        host=host, now=now, disk_free=disk['availableBytes'] / GIB, disk_usable=disk['inodeCheckPassed'] and disk['filesystemType'] != 'tmpfs',
        ram_free=memory_available(), load=os.getloadavg()[0], cpus=os.cpu_count(), jobs=len(open_jobs), desktop=desktop_holder(host),
        # A guest job that has no QEMU yet has taken its place all the same.
        guests=len(virtual) + sum(job['guest'] and not virtual & {pid for pid, _ in job_processes(job['id'])} for job in open_jobs),
        promised=[sum(column) for column in zip([0, 0], *map(still_to_use, open_jobs))],
        only_guest=only_guest(), quiet=bool(desktop_lock.quiet_holder()), nightly_running=running, nightly_locked=nightly_locked(host), until=until, note=note,
        nightly_ended=not running and 12 <= now.hour < 18 and nightly_ended(host, now))


def refusal(seen, disk, ram, timeout, guest):
    """Why a job with these needs may not start now, or None."""
    disk_floor, ram_floor = floors()
    slots = MAX_JOBS_LOCKED.get(seen['host'], 2) if seen['desktop'] else MAX_JOBS.get(seen['host'], 4)
    places = MAX_GUESTS.get(seen['host'], 1)
    container = seen['host'] == 'container'      # it has its machine's share from the cluster, and runs one check at a time
    if container:
        nightly = None
    elif TIER1_VARIABLE in os.environ:
        nightly = 'the nightly desktop check still holds a lock here' if seen['nightly_locked'] else None
    else:
        nightly = nightly_refusal(seen['now'], timeout, seen['nightly_running'], seen['nightly_ended'], seen['nightly_locked'], seen['until'], seen['note'])
    return (
        nightly
        or ('another session is timing something here (quiet lease)' if seen['quiet'] else None)
        or (f'jobs running here: {seen["jobs"]}, the limit is {slots}'
            + (' while another session has the desktop' if seen['desktop'] else '') if seen['jobs'] >= slots else None)
        or ('the virtual machine here has to stay the only one' if guest and seen['only_guest'] else None)
        or (f'virtual machines running here: {seen["guests"]}, the limit is {places}' if guest and seen['guests'] >= places else None)
        or (None if container else (f'the load is {seen["load"]:.1f} on {seen["cpus"]} CPUs' if seen['load'] >= seen['cpus'] else None))
        or (None if seen['disk_usable'] else 'the output folder is in memory, or its disk is out of file slots')
        or room(seen['disk_free'], seen['promised'][0] + disk, disk_floor, 'too little disk')
        or (None if container else room(seen['ram_free'], seen['promised'][1] + ram, ram_floor, 'too little memory')))


# --- a job

_unfinished = []  # jobs whose cleanup failed; kept, so that their locks and the pipe to the undertaker stay open


class Job:
    def __init__(self, name, need_disk_gib, need_ram_gib, timeout, output, max_output_gib, guest=False, only=None):
        """ONLY: the folder of a guest that starts only where no other one is, and keeps others from starting."""
        if not re.fullmatch(r'[\w.-]{1,60}', name) or min(need_disk_gib, need_ram_gib) < 0 or min(timeout, max_output_gib) <= 0:
            raise ValueError('a job needs a plain name, needs of 0 or more, and a time and output limit above 0')
        self.name, self.ram, self.timeout, self.guest, self.only = name, need_ram_gib, timeout, guest or only is not None, only
        self.disk = max(need_disk_gib, max_output_gib)  # what it may write, it may use
        self.output, self.max_output = Path(output).expanduser().absolute(), max_output_gib
        self.id, self.reason, self._outer, self._spare = secrets.token_hex(8), None, None, (None, None)
        self._over, self._watcher, self._undertaker, self._handlers = threading.Event(), None, None, {}
        self._holds = contextlib.ExitStack()

    def __enter__(self):
        if VARIABLE in os.environ and any(job['id'] == os.environ[VARIABLE] and job['owner'][0] == os.getpid() for job in records()):
            raise RuntimeError('this process already holds a guarded job')
        machine()  # before anything is written: elsewhere, not even a folder is made
        self.output.mkdir(mode=0o700, parents=True, exist_ok=True)
        me = os.getpid()
        with mutex():
            reap_dead()
            seen = look(self.output)
            reason = refusal(seen, self.disk, self.ram, self.timeout, self.guest)
            if self.only is not None and seen['guests']:
                reason = reason or 'another virtual machine is here, and this one has to be the only one'
            if reason:
                raise CouldntRun(reason)
            self._tracked = [(self.output, size(self.output))]
            self._deadline = time.monotonic() + self.timeout
            self.record = dict(id=self.id, name=self.name, owner=[me, processes()[me][0]], boot=boot_id(), guest=self.guest,
                               disk=self.disk, ram=self.ram, output=str(self.output), started=time.time(), timeout=self.timeout)
            if self.only is not None:
                replace(STATE / ONLY, dict(job=self.id, run=str(self.only)))
            replace(STATE / f'{self.id}.json', self.record)
        try:
            # It holds only the other end of a pipe: if this process dies without a word, it reaps.
            self._undertaker = subprocess.Popen([sys.executable, str(Path(__file__).resolve()), 'reap', '--after', *map(str, self.record['owner'])],
                                                stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True,
                                                env={key: value for key, value in os.environ.items() if key != VARIABLE})
            self._outer = os.environ.get(VARIABLE)
            os.environ[VARIABLE] = self.id
            if threading.current_thread() is threading.main_thread():
                for number in (signal.SIGTERM, signal.SIGHUP):
                    if signal.getsignal(number) is signal.SIG_DFL:
                        self._handlers[number] = signal.signal(number, self._told_to_stop)
            self._watcher = threading.Thread(target=self._watch, daemon=True)
            self._watcher.start()
        except BaseException:
            self.__exit__(None, None, None)
            raise
        return self

    def _told_to_stop(self, number, _frame):
        self.reason = self.reason or f'told to stop ({signal.Signals(number).name})'
        raise SystemExit(COULDNT_RUN)

    def __exit__(self, kind, error, _trace):
        for number in self._handlers:
            signal.signal(number, lambda *_: None)  # cleanup is not interrupted halfway
        self._over.set()
        if self._watcher:
            self._watcher.join()
        self.reason = self.reason or next(iter(lines(self.id, 'stop')), None)
        problems = []
        try:
            problems = finish(self.record)
        finally:
            if (STATE / f'{self.id}.json').exists():
                # Something may still run. Its slot and what the job holds stay taken until this process ends,
                # and the undertaker then clears up: it isn't told that all is done.
                _unfinished.append(self)
            else:
                try:
                    self._holds.close()     # not before the guest is gone
                except Exception as wrong:
                    problems.append(f'what the job held could not be let go ({type(wrong).__name__})')
                if self._undertaker:
                    with contextlib.suppress(OSError):
                        self._undertaker.communicate(b'done')
            if self._outer is None:
                os.environ.pop(VARIABLE, None)
            else:
                os.environ[VARIABLE] = self._outer
            for number, handler in self._handlers.items():
                signal.signal(number, handler)
            for problem in problems:
                print(f'guard: {self.name}: {problem}', file=sys.stderr)
        if self.reason and not isinstance(error, (SystemExit, KeyboardInterrupt)):
            raise CouldntRun(self.reason) from error

    def remaining(self):
        """Seconds left of the time limit."""
        return max(0.0, self._deadline - time.monotonic())

    def check(self):
        """Raise CouldntRun if the job was stopped. For a loop that doesn't call run()."""
        self.reason = self.reason or next(iter(lines(self.id, 'stop')), None)
        if self.reason:
            raise CouldntRun(self.reason)

    def stop(self, reason):
        """Stop the job's processes now, because it can't succeed any more. From any thread; check(), run() and
        the end of the with-block then raise CouldntRun(reason)."""
        self.reason = self.reason or f'stopped early: {reason}'
        stop(lambda: job_processes(self.id))

    def track(self, path):
        """Count this folder's growth against need_disk_gib too (a guest's overlay, say). It may not be there yet."""
        path = Path(path).absolute()
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        if (path if path.exists() else path.parent).stat().st_dev != self.output.stat().st_dev:
            raise ValueError('a tracked folder must be on the output folder\'s disk')
        self._tracked.append((path, size(path)))

    def register(self, pid, start=None):
        register(pid, start, self.id)

    def hold(self, context):
        """Leave this context (locks, say) once the job's processes are gone and what at_end() was told has run."""
        self._holds.push(context)

    def at_end(self, argv):
        """Run argv once the job's processes are gone: at the end, after a stop, or by reap after a crash.
        Last one first. It must be safe to run twice."""
        append(self.id, 'end', dict(argv=[str(word) for word in argv], cwd=os.getcwd()))

    def run(self, argv, timeout=None, input=None, lowered=True, **popen):  # noqa: A002 - subprocess.run's name for it
        """subprocess.run() in its own process group, under nice, and first in line if memory runs out.
        Its exit status is the caller's to judge. Processes it leaves running belong to the job.
        Not LOWERED: at the priority of this process, because put.gd is watched in it, and a person's put.gd is not under nice."""
        self.check()
        wrapped = ['sh', '-c', 'echo 800 >/proc/self/oom_score_adj 2>/dev/null || true; exec %s"$@"' % ('nice -n 10 ' if lowered else ''), 'job', *map(str, argv)]
        if input is not None:
            popen['stdin'] = subprocess.PIPE
        process = subprocess.Popen(wrapped, start_new_session=True, **popen)
        try:
            start = processes()[process.pid][0]  # not waited for yet, so this is it even if it has ended
            append(self.id, 'pids', [process.pid, start])
            self.check()  # a stop that came while this was starting has not seen it
            out, err = process.communicate(input, timeout)
        except BaseException as error:   # also a stop from outside: what the owner then clears up must not come back
            stop(lambda: [(pid, row[0]) for pid, row in processes().items() if row[1] == process.pid and row[2] not in 'ZX'])
            process.communicate()
            if isinstance(error, (subprocess.TimeoutExpired, CouldntRun)):
                self.check()
            raise
        self.check()
        return subprocess.CompletedProcess(argv, process.returncode, out, err)

    def _watch(self):
        while not self._over.wait(min(EVERY, self.remaining())):
            try:
                reason = self._breach()
            except Exception as error:  # an unwatched job is worse than a stopped one
                reason = f'the machine could not be checked ({type(error).__name__})'
            if reason:
                self.reason = self.reason or reason
                stop(lambda: job_processes(self.id))
                return

    def _breach(self):
        for reason in lines(self.id, 'stop'):
            return reason
        if not self.remaining():
            return f'the time limit of {self.timeout:g} s passed'
        grown = [size(path) - before for path, before in self._tracked]
        if grown[0] > self.max_output:
            return f'it wrote {grown[0]:.1f} GiB of output and {self.max_output:g} GiB is its limit'
        if sum(grown) > self.disk:
            return f'it used {sum(grown):.1f} GiB of disk and had asked for {self.disk:g} GiB'
        used = [sum(grown), memory_used(pid for pid, _ in job_processes(self.id))]
        replace(STATE / f'{self.id}.used', used)
        disk_floor, ram_floor = floors()
        disk_left, ram_left = still_to_use(self.record)
        disk, ram = shutil.disk_usage(self.output).free / GIB, memory_available()
        before, self._spare = self._spare, (disk - disk_left, ram - ram_left)
        return (room(disk, disk_left, disk_floor, 'too little disk', before[0])
                or (None if desktop_lock.in_container() else room(ram, ram_left, ram_floor, 'too little memory', before[1])))


job = Job


# --- commands

def reap(after=None):
    if after:
        if sys.stdin.buffer.read():
            return []  # the owner finished and said so
        end = time.monotonic() + 30  # the pipe closes a moment before the process is gone
        while alive(int(after[0]), after[1]) and time.monotonic() < end:
            time.sleep(0.1)
    machine()
    with mutex():
        return reap_dead()


def stop_job(which, reason):
    """Stop one job from outside its own process, which then reports the reason and cleans up."""
    machine()
    found = [record for record in records() if which in (record['id'], record['name'])]
    if len(found) != 1:
        raise ValueError(f'{len(found)} jobs are called {which}; guard.py status lists their ids')
    append(found[0]['id'], 'stop', f'stopped early: {reason}')
    stop(lambda: job_processes(found[0]['id']))
    if not owned(found[0]):
        reap()


def status():
    machine()
    with mutex():
        seen, table = look(Path.home()), processes()
        jobs = [dict(name=job['name'], id=job['id'], guest=job['guest'], left_s=round(job['started'] + job['timeout'] - time.time()),
                     **({} if owned(job, table) else {'dead': True})) for job in records()]
    until = (free_until(seen['host'], seen['now']) - seen['now']).total_seconds()
    blocked = refusal(seen, 0, 0, 1, False)
    guest_blocked = refusal(seen, 0, 0, 1, True)
    disk_floor, ram_floor = floors()
    return dict(machine=seen['host'], disk_free_gib=round(seen['disk_free'], 1), ram_free_gib=round(seen['ram_free'], 1),
                load=round(seen['load'], 2), cpus=seen['cpus'], jobs=jobs, guests=seen['guests'], desktop_lock=seen['desktop'],
                tier1_note=f'{NOTE.name} {seen["note"]}',
                can_start=dict(job=not blocked, guest=not guest_blocked, max_disk_gib=round(max(0, seen['disk_free'] - seen['promised'][0] - disk_floor), 1),
                               max_ram_gib=round(max(0, seen['ram_free'] - seen['promised'][1] - ram_floor), 1), max_seconds=int(until)),
                why_not=blocked or guest_blocked)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='action', required=True)
    run = commands.add_parser('run')
    run.add_argument('--name', default='job')
    run.add_argument('--need-disk-gib', type=float, required=True)
    run.add_argument('--need-ram-gib', type=float, required=True)
    run.add_argument('--timeout', type=float, required=True)
    run.add_argument('--output', type=Path, required=True)
    run.add_argument('--max-output-gib', type=float, required=True)
    run.add_argument('--guest', action='store_true')
    add = commands.add_parser('register')
    add.add_argument('pid', type=int)
    add.add_argument('start', nargs='?')
    end = commands.add_parser('stop')
    end.add_argument('job')
    end.add_argument('reason', nargs='?', default='no reason given')
    commands.add_parser('reap').add_argument('--after', nargs=2, help=argparse.SUPPRESS)
    commands.add_parser('status')
    argv = list(sys.argv[1:] if argv is None else argv)
    split = argv.index('--') if '--' in argv else len(argv)
    args, command = parser.parse_args(argv[:split]), argv[split + 1:]
    if (args.action == 'run') != bool(command):
        parser.error('run needs -- COMMAND, and nothing else takes one')
    held = None
    try:
        if args.action == 'run':
            held = Job(args.name, args.need_disk_gib, args.need_ram_gib, args.timeout, args.output, args.max_output_gib, args.guest)
            with held:
                code = held.run(command).returncode
            return code if code >= 0 else 128 - code
        if args.action == 'register':
            register(args.pid, args.start)
        elif args.action == 'stop':
            stop_job(args.job, args.reason)
        elif args.action == 'reap':
            print(json.dumps(dict(reaped=reap(args.after))))
        else:
            print(json.dumps(status()))
        return 0
    except ValueError as error:
        parser.error(str(error))
    except (CouldntRun, SystemExit) as error:
        reason = str(error) if isinstance(error, CouldntRun) else held and held.reason
        if not reason:
            raise
        print(json.dumps(dict(result='couldnt-run', reason=reason)), flush=True)
        return COULDNT_RUN


if __name__ == '__main__':
    sys.exit(main())
