#!/usr/bin/env python3
"""Run checks that need a signed-in Proton account, with the builder's own session on loan to the guest.

  proton.py run TAG --check proton.folder,proton.sharing --desktop kubuntu-kde-wayland --package deb
  proton.py bring-home RUNFOLDER       for a guest that was kept: one more try, and only then retire it

The loan is Tier 1's own: `proton_lab.py lend RUN ... -- COMMAND`, and COMMAND here is each check with all its deliberate failures.
Proton gives out a new token at every refresh, so while the loan lasts the guest may have the only session that still works. So:

- One run is one guest and one loan, also with several checks. The guest has no snapshots: nothing is ever loaded over it.
- The guest and `lend` don't belong to the guard's job, which can't stop them. It stops the check, and `lend` then takes the session back.
- COMMAND is not the check itself but what looks after it. However the check ends, COMMAND then takes the check's links back, and only
  after that does `lend` go on.
- What the guard runs at the end of every job, also of a stopped or killed one, waits for `lend`, and asks its receipt whether the
  session is home, by Tier 1's rule. Only then is the guest retired. The guard gives that only minutes, so this program then waits
  itself, without any limit; if it was killed, another process does. Nothing here ever ends proton_lab.py. If the session does not come
  home, the guest stays up, and RUNFOLDER/GUEST-KEPT.txt says where. The Proton lock is freed only when nothing of the run uses the session.
  One process at a time works on a loan: a second one changes nothing and says who does.
- The guest can't outgrow its place: its whole disk is taken from the free space at the start, and QEMU can't write past it.
- It is the only guest on this builder, and no other may start while it runs. It has 45 minutes from its start. The check is ended wherever
  it is while there is still time to take its links back in, and with too little time left nothing new starts.
- No name of a picture or a folder, no link and no address gets into a file that is kept, and no picture of the screen is: Settings shows
  the account. At the end every kept file is searched, the run says how many it found, and with any left it gives no results.
"""
import argparse
import contextlib
import datetime as dt
import fcntl
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab import lab, nightly_desktops as nightly, proton_lab  # noqa: E402
from tools.lab.map_suite import guard, guest, results  # noqa: E402
from tools.lab.map_suite.api import CouldntRun, PASSED, utc  # noqa: E402

BUILDER = 'd69'
OWNER = 'map-suite'
# On the lock during the loan. lab.py starts guests without asking the guard, so whoever does that has to read it.
PURPOSE = 'a check of the map suite has the Proton session in a guest: NOBODY MAY START A GUEST HERE, with lab.py either, until it is home'
ME, TOOL = Path(__file__).resolve(), ROOT / 'tools/lab/proton_lab.py'
BUSY = (dt.time(10, 0), dt.time(16, 0))       # UTC: Tier 1's own Proton rows need the session then, and nothing of ours is late for them
GUEST_DISK_GIB, OUTPUT_GIB, RESERVE_DISK_GIB, RESERVE_RAM_GIB = 10, 1, 3, 1.6
LIFE = 45 * 60                      # seconds, from the start of the guest to the end of the checks in it
TIDYING, SHORTEST = 6 * 60, 3 * 60  # what is kept free for taking links back, and what a check or a failure must have at its start
LAST_MEND = 45                      # and of that, for the network after the links and for the way to the guest
HANDING_BACK = 2 * 60               # and for `lend` to carry the session back
WAITING = 270                       # the guard gives each cleanup command 300 s
RETURNING = 5 * 300 + 900           # the five commands below, and Tier 1's own limit for its look at the session
SAFE = ('cleaned', 'recovered', 'recovered_nothing_lent', 'provision_failed_abandoned')     # as in nightly_desktops.py, recover_guest
LOAN, OVER, KEPT, OPEN, SEEN, SENT = 'loan.json', 'over', 'GUEST-KEPT.txt', 'LINK-OPEN.txt', 'seen.json', 'sent'
SLOWED, BIG = 'slowed', 'big-proton-upload.json'      # the second one stays on the builder, whatever becomes of the run
HELPER = 'putgd-proton-runtime'

# What no kept file may have: the folders that lab tools make at Proton, the pictures that proton_guest.py uploads, links, and addresses.
# `putgd@put.gd` is the name of put.gd's GNOME extension.
NAMES = re.compile('|'.join((*proton_lab.LAB_FOLDERS, r'putgd-picture-[0-9a-f]+(?:\.png)?',
                             r'(?:https?://)?[\w.-]*\bproton\.(?:me|ch)/[^\s"\'\\<>]*',
                             r'(?<![\w.+-])(?!putgd@put\.gd\b)[\w.+-]+@[\w-]+(?:\.[\w-]+)+')))


def clean(value):
    """The same without names, links and addresses; for a text, or what goes into a JSON file."""
    if isinstance(value, str):
        return NAMES.sub('[left out]', value)
    if isinstance(value, dict):
        return {clean(key): clean(more) for key, more in value.items()}
    return [clean(more) for more in value] if isinstance(value, (list, tuple)) else value


def search(*folders, lent=True):
    """(how many of them each kept file still has, how many files there are). Nobody can search a picture, so each one of a guest that was LENT the session counts."""
    files = [p for folder in folders for p in sorted(folder.rglob('*')) if p.is_file()]
    found = {p: int(lent) if p.suffix in ('.png', '.ppm', '.jpg') else len(NAMES.findall(p.name + '\n' + p.read_bytes().decode(errors='replace'))) for p in files}
    return {p: n for p, n in found.items() if n}, len(files)


# --- whether the session is home

def newest_receipt(run, session):
    """(folder, what it says) of this run's last loan, or None: what recover_guest reads, in the same way."""
    lends = []
    for path in (Path.home() / 'putgd-lab/proton/receipts').glob('*/lend.json'):
        lent = json.loads(nightly.private_file(path).read_text())
        if lent.get('run') == str(run) and lent.get('session') == session:
            lends.append((lent.get('updated', ''), path.parent, lent))
    if not lends and any((Path.home() / 'putgd-lab/proton/receipts').glob('*-' + run.name)):
        raise ValueError('a receipt of this run says nothing')      # proton_lab.py names the folder first and then writes in it
    return max(lends, key=lambda item: item[0])[1:] if lends else None


def tool(session, *actions):
    """The PIDs of every proton_lab.py that works for this run, or only of those that do one of these ACTIONS."""
    found = set()
    for pid in guard.using(session):
        words = [os.fsdecode(word) for word in guard.read_proc(pid, 'cmdline')]
        if any(Path(word).name == TOOL.name for word in words) and (not actions or set(actions) & set(words)):
            found.add(pid)
    return found


def lending(run, session):
    """Whether something still carries the session to the guest or back."""
    return nightly.guest_clients_live(run) or bool(tool(session, 'lend', 'recover'))


def home(run, session):
    """Whether nothing of the session is in the guest any more. What can't be read is not an answer, and raises."""
    if lending(run, session):
        return False
    receipt = newest_receipt(run, session)
    return receipt is None or receipt[1].get('step') in SAFE


# --- the way back: each a cleanup command of the job, in this order; all are safe to repeat
# SECONDS: how long to wait for what still runs, None for as long as it takes. What takes longer is left running, never ended.

def until(done, seconds):
    end = None if seconds is None else time.monotonic() + seconds
    while not done():
        if end is not None and time.monotonic() > end:
            return False
        time.sleep(.5)
    return True


@contextlib.contextmanager
def holding(path, wait=True):
    """A lock that the kernel frees when its holder dies. True, or False when somebody else has it and nobody wants to WAIT."""
    with path.open('a') as place:
        try:
            fcntl.flock(place, fcntl.LOCK_EX | (0 if wait else fcntl.LOCK_NB))
        except BlockingIOError:
            yield False
        else:
            yield True


def note(out, **more):
    """What the run keeps about its loan: yes, no and the guest's place, nothing of the session."""
    if not more:
        loan = json.loads((out / LOAN).read_text())
        return Path(loan['run']), loan
    with holding(out / 'note.lock'):
        loan, new = dict(note(out)[1], **more), out / ('loan.%d.new' % os.getpid())
        nightly.save(new, loan)
        os.replace(new, out / LOAN)
    return Path(loan['run']), loan


@contextlib.contextmanager
def working(out, who):
    """One at a time works on a loan: its runner for its whole life, or else one go-home or bring-home. None, or who does."""
    with holding(out / 'working', wait=False) as mine:
        if mine:
            (out / 'working').write_text('%s, PID %d, since %s' % (who, os.getpid(), utc()))
        yield None if mine else (out / 'working').read_text() or 'another process'


def unmarked():
    """The environment of what the job must not stop, with the home folder as Tier 1 gives it."""
    return dict({key: value for key, value in os.environ.items() if key != guard.VARIABLE}, HOME=str(Path.home().resolve()))


ALONE = dict(stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)     # and nothing it says is kept


def look(out, when, seconds):
    """Tier 1's look at the builder's own session, WHEN: before or after the loan. True, False, or None while it still runs.

    With its sweep of old links it may take 900 s, and nobody ends it: that would leave the lab's own put.gd open and the Proton lock taken."""
    _, loan = note(out)
    answer = out / ('looked-' + when)
    if when not in loan:    # or whoever started one died before it could note that
        if not until(lambda: not tool(loan['session'], 'check'), seconds):
            return None
    if when not in loan and not answer.exists():
        words = [sys.executable, str(TOOL), 'check', '--session', loan['session'], '--owner', OWNER]
        process = subprocess.Popen(['sh', '-c', '"$@"; echo $? > "$0.part"; mv "$0.part" "$0"', str(answer), *words], cwd=ROOT, env=unmarked(), **ALONE)
        _, loan = note(out, **{when: [process.pid, guard.processes()[process.pid][0]]})
    ended = when not in loan or until(lambda: not guard.alive(*loan[when]), seconds)
    return answer.read_text().strip() == '0' if answer.exists() else False if ended else None


def wait_for_lend(out, seconds):
    (out / OVER).touch()        # from now on the check, if there still is one, does nothing more
    run, loan = note(out)
    until(lambda: not lending(run, loan['session']), seconds)
    if 'before' in loan:        # the job was stopped during it
        look(out, 'before', seconds)


def recover(out, seconds, again=False):
    """Tier 1's one try when `lend` ended with the session still in the guest. It may be carrying the session at any moment, so it is
    waited for and never ended. AGAIN: a person wants another try."""
    run, loan = note(out)
    ended = lambda: not tool(loan['session'], 'recover')
    if until(ended, seconds) and not lending(run, loan['session']) and not home(run, loan['session']) and (again or not loan.get('recover_tried')):
        note(out, recover_tried=utc())
        words = [sys.executable, str(TOOL), 'recover', str(newest_receipt(run, loan['session'])[0]), '--session', loan['session'], '--owner', OWNER]
        subprocess.Popen(words, cwd=ROOT, env=unmarked(), **ALONE)
        until(ended, seconds)


def look_after(out, seconds):
    """Tier 1's look at the builder's own session. With the session still in the guest it would spoil that one: then there is none."""
    run, loan = note(out)
    if loan.get('began') and loan.get('works') is None and home(run, loan['session']):
        note(out, works=look(out, 'after', seconds))


def sweeping(lock):
    """Whether the Proton lock says that a sweep of old links was left running, and that one still does. Tier 1's rule."""
    blocked = lock.get('blocked') or ''
    found = re.search(r'PID (\d+)', blocked)
    return blocked.startswith(proton_lab.SWEEP_RUNNING) and (not found or Path('/proc/' + found[1]).exists())


def free_lock(out, seconds):
    """Let the Proton lock go if this run still has it and nothing uses the session any more.

    What this run started itself is waited for, and has its own end. A sweep that Tier 1's tool had to leave running may never end, and is
    not waited for: the lock stays held and blocked, and the guest still goes. Another session's lock is not looked at."""
    from tools.lab.desktop_lock import Desktop
    run, loan = note(out)
    lock = Desktop(Path.home() / 'putgd-lab/locks', guard.machine(), resource='proton')
    if not until(lambda: not tool(loan['session']), seconds):
        note(out, lock='a proton_lab.py of this run still works')      # it may be about to take the lock
        return
    now, why = lock.status(), None
    if (now.get('lock') or {}).get('session') == loan['session']:
        why = 'a sweep of old links still runs' if sweeping(now) else None if home(run, loan['session']) else 'the session is not home'
        if not why:
            lock.release(loan['session'], verified_clean=True)
    note(out, lock=why or 'free')


def starting(run):
    """Whether lab.py still starts this guest: it does so outside the job, and goes on when the job is stopped."""
    return any({b'launch', os.fsencode(str(run))} <= set(guard.read_proc(pid, 'cmdline')) for pid in guard.using(run))


def retire(out, seconds):
    """The only place where the guest is stopped and its disk deleted."""
    run, loan = note(out)
    try:
        why = None if home(run, loan['session']) else 'the Proton session is not back from it'
    except Exception as error:      # whatever it is, nobody knows where the session is
        why = 'it can not be told where the Proton session is (%s)' % type(error).__name__
    if not why and not until(lambda: not starting(run), seconds):
        why = 'it is still being started, without the session'
    if why:
        keep(out, why)
        return 1
    if (run / 'state.json').exists():
        state = lab.state(run)
        if 'pid' not in state and (run / 'qemu.pid').exists():      # the start was cut short, long before any loan
            lab.write_json(run / 'state.json', dict(state, pid=int((run / 'qemu.pid').read_text())))
        guest.retire(run, out)
    if guard.guests() & guard.using(run):
        keep(out, 'it did not stop, and has nothing of the session')
        return 1
    (out / KEPT).unlink(missing_ok=True)
    note(out, home=True)
    return 0


def keep(out, why):
    run, loan = note(out, home=False)
    words = ('THE GUEST STAYS UP, and nobody may load anything over it, stop it or delete its disk: %s.\nIts display: VNC %s\nIts disk: %s\n'
             'If it is paused, its disk has reached its limit. To wake it: prlimit --pid $(cat %s) --fsize=unlimited, and then `cont` through %s\n'
             'Once somebody has looked: %s bring-home %s\n' % (why, loan.get('display', '?'), run / 'disk.qcow2', run / 'qemu.pid', run / 'qmp.sock', ME, out))
    (out / KEPT).write_text(words)
    print(words, flush=True)


def step(out, name):
    """One step of the way back, as the guard's command."""
    with holding(out / 'step', wait=False) as mine:     # the last runner's own step may still end
        if mine and guard.alive(*note(out)[1]['runner']):
            return WAY_BACK[name](out, WAITING) or 0
    return go_on_alone(out)


def go_on_alone(out):
    """When the runner was killed, the guard runs the way back while it keeps every other job here from starting. So that takes no time then:
    one process of its own brings the session home, however long it takes. Never a second one: if it dies too, a person has to look."""
    with working(out, 'the start of go-home') as other:
        loan = note(out)[1]
        if other or 'alone' in loan or complete(loan):
            return 0
        if not loan.get('home'):    # first, so that whoever is killed after this has left word
            keep(out, 'its runner was killed, and go-home has to bring the session home. way-home.txt says how far that is')
        note(out, alone=utc())
    with (out / 'way-home.txt').open('a') as said:
        subprocess.Popen([sys.executable, str(ME), 'go-home', str(out)], cwd=ROOT, env=unmarked(), **dict(ALONE, stdout=said, stderr=said))
    return 0


def go_home(out, name):
    """The whole way back without its runner: go-home by itself, or bring-home for a person, who may also try `recover` again."""
    with working(out, name) as other:
        if other:
            print('Nothing was changed: %s works on this loan' % other, flush=True)
            return 1
        print('%s %s, PID %d, brings the session home. If it ends without a word on the guest and the lock: %s bring-home %s' % (
            utc(), name, os.getpid(), ME, out), flush=True)
        bring_home(out, name, again=name == 'bring-home')
        return finish(out, Path(note(out)[1]['red']))


WAY_BACK = {'wait': wait_for_lend, 'recover': recover, 'look-after': look_after, 'free-lock': free_lock, 'retire': retire}


def bring_home(out, name, again=False):
    """Every step once more, now for as long as each takes. Should this process die, the file says already where the guest is."""
    if not note(out)[1].get('home'):
        keep(out, '%s, PID %d, is bringing the session home' % (name, os.getpid()))
    with holding(out / 'step'):     # a step of a runner that was killed has its own end
        for do in WAY_BACK.values():
            try:
                code = do(out, None, **(dict(again=True) if again and do is recover else {}))
            except Exception as error:      # the last step looks for itself, and keeps the guest unless the session is home
                print('%s: %s' % (do.__name__, type(error).__name__), flush=True)
                code = 1
    return code


# --- the check, as the command of the loan

class Lent(guest.Guest):
    """The guest while it has the session: nothing is loaded over it or restarts it, and no picture shows the account's name."""

    def _never(self, *_, **__):
        raise CouldntRun('not while the Proton session is in the guest')
    machine = remember = reboot = sign_in_again = sign_in = sign_out = fetch = _never

    def log(self, script, done):
        super().log(clean(script), argparse.Namespace(returncode=done.returncode, stdout=clean(done.stdout), stderr=clean(done.stderr)))

    def keep(self, name, value):
        value = json.loads(json.dumps(value))
        if clean(value) != value:
            raise CouldntRun('what the check wanted to keep has a name in it')
        return super().keep(name, value)

    def ask(self, command, timeout=120, script='in_guest.py', **arguments):
        """Every answer goes into the log, so only those are asked for that can't have a link in them, or anything of the account."""
        if script == 'in_guest.py' and command not in ('spot', 'reached', 'start', 'processes', 'seed') and (
                command != 'call' or arguments['method'] not in ('ui.show', 'ui.page')):
            self._never()
        if script == 'proton_guest.py' and command == 'send':
            only_once(self.job.out)
        if script == 'proton_guest.py' and command in ('upload', 'send'):
            with (self.check_out / SENT).open('a') as sent:      # from here on there may be a link
                sent.write(utc() + '\n')
        return super().ask(command, timeout, script=script, **arguments)

    def screen(self):
        """A picture is even taken to learn how large the screen is. Settings shows the account's address, so that is known from before."""
        return argparse.Namespace(size=tuple(note(self.job.out)[1]['screen']))

    def go_back(self, name):
        """Between the check and its failures only put.gd's own files go."""
        if name != 'clean':
            self._never()
        if open_links(self.job.out):
            raise CouldntRun('a link of the one before may still be open, and only the History of put.gd as it is now knows it')
        left = note(self.job.out)[1]['until'] - time.time()
        if left < SHORTEST:
            raise CouldntRun('too little time was left of the loan to start this')
        self.end = min(self.end, time.monotonic() + left)
        tell(self, 'forget')

    def tidying(self, links):
        """The check is over, however it ended, also at the end of its time. Taking its links back has time of its own."""
        self.end = time.monotonic() + TIDYING
        return clean_up(self, links)

    def frame(self, name):
        if name != 'end':       # attempt() takes that one of whatever is on the screen
            self._never()


def big_upload(out):
    """Where it is noted that the one big upload was begun: on the builder, and for a rehearsal, which sends nothing to Proton, in its own folder."""
    return (out if 'rehearsal' in note(out)[1] else guard.STATE) / BIG


def refuse_a_second(place):
    if place.exists():
        raise CouldntRun('the one big upload to Proton was begun before, by %s. Another one needs a new yes' % place.read_text())


def only_once(out):
    """Before the big file goes out: on the disk stands who sends it, so that also after a crash or a restart nobody sends a second one."""
    place = big_upload(out)
    try:
        file = os.open(place, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    except FileExistsError:
        refuse_a_second(place)
        raise
    with os.fdopen(file, 'w') as said:
        said.write('%s at %s' % (out.name, utc()))
        said.flush()
        os.fsync(said.fileno())
    folder = os.open(place.parent, os.O_RDONLY)
    try:
        os.fsync(folder)
    finally:
        os.close(folder)


class Watched:
    """The job, as the check sees it from inside the loan."""

    def __init__(self, out):
        self.out = out

    def check(self):
        if (self.out / OVER).exists():
            raise CouldntRun('the run was stopped')


def whisper(g, name, text):
    """Write a private file in the guest: not on a command line, and not in the log."""
    lab.command(lab.ssh_args(g.run) + ['umask 077; cat > "$HOME/map-check/%s"' % name], timeout=60, input=text)


def open_links(out):
    """The folders of the checks that sent something to Proton, and of which nobody has seen yet that all their links are gone."""
    found = []
    for sent in [p for folder in (out, Path(note(out)[1]['red'])) for p in sorted(folder.glob('*/' + SENT))]:
        left = sent.with_name('links-left.json')
        if not left.exists() or json.loads(left.read_text())['left']:
            found.append(sent.parent)
    return found


def open_words(out):
    """Those folders, and what the result of each has to say first."""
    return {folder: 'A SHARE LINK MAY STILL BE OPEN, of an upload at %s' % (' or '.join((folder / SENT).read_text().split()) or 'a time nobody noted')
            for folder in open_links(out)}


def planned(out):
    plan = json.loads((out / 'run.json').read_text())
    return plan, dict(guest.rows()[plan['desktop']], package=plan['package'], asset=guest.ASSETS[plan['desktop']][plan['package']])


@contextlib.contextmanager
def no_pictures():
    """While the session is in the guest nothing takes a picture of its screen, on any way: Settings shows the account, and History the link."""
    def refuse(*_, **__):
        raise CouldntRun('no picture is taken while the Proton session is in the guest')
    takes, lab.screenshot = lab.screenshot, refuse
    try:
        yield
    finally:
        lab.screenshot = takes


@no_pictures()
def lent(out):
    """COMMAND. It doesn't carry the job's mark: the guard ends the checks, and not this, which then takes back what they left open."""
    for number in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(number, lambda *_: None)      # not SIG_IGN: the checks would inherit that and could not be stopped
    _, loan = note(out)
    left = int(loan['until'] - time.time())
    if left > 0:        # `timeout 0` would be no limit at all
        subprocess.run(['timeout', '--kill-after=20', str(left), 'env', '%s=%s' % (guard.VARIABLE, loan['job']),
                        sys.executable, str(ME), 'checks', str(out)], cwd=ROOT, **ALONE)
    os.environ.pop('PUTGD_LAB_PROTON_REFERENCE', None)
    take_back(out)
    return 0


def take_back(out):
    """The links of a check that was ended before it could do that itself, and the network of the guest."""
    from tools.lab.map_suite.app import start
    plan, row = planned(out)
    g = Lent(note(out)[0], row, plan['tag'], out, argparse.Namespace(out=out, check=lambda: None))     # also when the run was stopped
    g.check_out = out / 'afterwards'
    g.check_out.mkdir(exist_ok=True)
    end = time.monotonic() + TIDYING

    def links():
        for folder in open_links(out):
            if not g.ask('processes'):
                start(g)
            answer = tell(g, 'tidy', **time_for_links(g))
            nightly.save(folder / 'links-left.json', dict(taken=answer['taken'], left=answer['left']))
    while True:
        g.end = end
        clean_up(g, links)
        if not open_links(out) or end - time.monotonic() < LAST_MEND + 60:
            return
        time.sleep(5)       # and once more, while there is time for all of it


@no_pictures()
def checks(out):
    """Each check and then its deliberate failures, all in this one loan."""
    run, loan = note(out)
    reference = os.environ.pop('PUTGD_LAB_PROTON_REFERENCE')
    plan, row = planned(out)
    done = {out: [], Path(loan['red']): []}
    for check in chosen(plan['check'], plan['desktop'], plan['package']):
        for folder, seen in done.items():
            g = Lent(run, row, plan['tag'], folder, Watched(out))
            g.check_out = folder
            if not any(done.values()):
                whisper(g, 'proton-names.json', json.dumps({'session': reference}))
            if folder != out and not check.red:
                continue
            seen.append(clean(guest.attempt(g, check) if folder == out else guest.every_break(g, check, plan.get('break'))))
            nightly.save(folder / SEEN, {'results': seen})
            if folder == out and seen[-1]['result'] != PASSED:
                break       # its failures would show nothing
    return 0


def tell(g, command, timeout=240, **arguments):
    return g.ask(command, timeout, script='proton_guest.py', **arguments)


# With iptables, or on a system without it with nft. Whichever is there does both.
RULE, TABLE = 'OUTPUT ! -o lo -p tcp --dport 443 -j DROP', 'putgd_map_cut'
CUT = '''if command -v iptables >/dev/null; then
  for t in iptables ip6tables; do $t -w 5 -I %s || exit 1; done
else
  nft add table inet %s && nft add chain inet %s out "{ type filter hook output priority 0; }" &&
    nft add rule inet %s out oifname != "lo" tcp dport 443 drop || exit 1
fi''' % (RULE, TABLE, TABLE, TABLE)
# iptables -C ends with 1 only where there is no such rule. Without any of these programs nothing was cut.
MEND = '''if command -v iptables >/dev/null; then
  for t in iptables ip6tables; do
    command -v $t >/dev/null || continue
    while $t -w 5 -D %s 2>/dev/null; do :; done
    $t -w 5 -C %s 2>/dev/null; [ $? = 1 ] || { echo "the network may still be cut ($t)"; exit 1; }
  done
elif command -v nft >/dev/null; then
  nft delete table inet %s 2>/dev/null
  left=$(nft list tables) || { echo "the network may still be cut (nft)"; exit 1; }
  case "$left" in *%s*) echo "the network is still cut (nft)"; exit 1;; esac
fi''' % (RULE, RULE, TABLE, TABLE)


@contextlib.contextmanager
def offline(g):
    """Proton is out of reach: what the guest sends to any secure web server is lost on the way, as in a bad network."""
    try:
        g.root(CUT)
        yield
    finally:
        online(g)


def online(g, seconds=60):
    """Proton is in reach again, whatever happened before. This has SECONDS of its own, also when the check has used up its time."""
    before, g.end = g.end, None
    try:
        g.root(MEND, timeout=seconds)
    finally:
        g.end = before


# All that the guest sends, on the way out of its network card, with a queue of its own number. Ours is told from any other by that.
RATE = 2_000_000        # bits per second
SLOW = '''d=$(ip -4 route show default | sed -n 's/.* dev \\([^ ]*\\).*/\\1/p' | head -n 1)
[ -n "$d" ] && tc qdisc replace dev "$d" root handle 5a: tbf rate %dbit burst 16kb latency 400ms''' % RATE
FAST = '''ours() { tc qdisc show | sed -n 's/^qdisc tbf 5a: dev \\([^ ]*\\) .*/\\1/p'; }
for d in $(ours); do tc qdisc del dev "$d" root; done
left=$(ours) && [ -z "$left" ] || { echo "the network may still be slow"; exit 1; }'''


@contextlib.contextmanager
def slowed(g):
    """The guest sends no more than RATE. That a run did this is noted first: its clean-up then lifts it, whatever became of the check."""
    (g.job.out / SLOWED).touch()
    try:
        g.root(SLOW)
        yield
    finally:
        faster(g)


def faster(g, seconds=60):
    """The guest sends as fast as it can again. Like the network, this has SECONDS of its own."""
    before, g.end = g.end, None
    try:
        g.root(FAST, timeout=seconds)
    finally:
        g.end = before


SECURE_SERVER = '''python3 -c '
import socket
s = socket.socket()
s.settimeout(5)
try:
    s.connect(("put.gd", 443))
    print("reached")
except TimeoutError:
    print("lost")
' '''


def look_outside(g):
    return g.ssh(SECURE_SERVER, timeout=20)[:20].strip()


def time_for_links(g):
    """What `tidy` gets of the time that is left: it answers before the connection to it is cut, and the network has time after it."""
    seconds = int(g.end - time.monotonic()) - LAST_MEND
    if seconds < 10:
        raise CouldntRun('there was no time left to take the links back')
    return dict(seconds=seconds, timeout=seconds + 10)


def clean_up(g, links):
    """LINKS() takes the links back: first of all if the network is up, and otherwise after a try to mend it, whatever came of that.

    Each step stands alone. What went wrong in one is written down and keeps no other from being done. Returned is the first error, or None.
    None of it goes on after g.end."""
    wrong = {}

    def alone(step, *arguments):
        try:
            return step(*arguments)
        except Exception as error:
            wrong[step.__name__] = error
            with (g.check_out / 'clean-up.txt').open('a') as said:
                said.write('%s %s: %s\n' % (utc(), step.__name__, clean(str(error)) or type(error).__name__))

    def mend():
        left = int(g.end - time.monotonic())
        if left < 2:
            raise CouldntRun('there was no time left for the network')
        online(g, min(60, left))

    def lift():
        faster(g, max(2, min(30, int(g.end - time.monotonic()))))

    if (g.job.out / SLOWED).exists():      # first of all: an upload that still runs, and every link, need the network at its full speed
        alone(lift)
    up = alone(look_outside, g) == 'reached'
    if not up:
        alone(mend)
    alone(links)
    if up:
        alone(mend)
    wrong.pop('look_outside', None)     # it only decides on the order
    return next(iter(wrong.values()), None)


def programs(desktop):
    """What these checks call in a guest as its user; root's are tried by try_the_cut()."""
    return ['python3', 'systemctl', 'systemd-run', 'busctl', 'pgrep', *(
        ['xclip', 'xdotool', 'xwininfo', 'xprop', 'xrandr'] if desktop.endswith('x11') else ['wl-copy', 'wl-paste'])]


def ready(g):
    """Before the session goes out: whether this guest has all that the checks and their clean-up need."""
    if missing := g.ssh('for p in %s; do command -v $p >/dev/null || echo $p; done' % ' '.join(programs(g.desktop))).split():
        raise CouldntRun('this guest has no ' + ', '.join(missing))
    try_the_cut(g)


def right_helper(g, wanted):
    """Before the session goes out: the installed Proton helper is the very one that this run is about."""
    found = g.ssh('sha256sum "$(dpkg -L putgd | grep "/%s$")" | cut -d" " -f1' % HELPER).strip()
    if found != wanted:
        raise CouldntRun('the installed Proton helper is another one: ' + (found or 'none'))


def try_the_cut(g):
    """Whether this guest's network can be cut and mended, as the checks and their failures need it."""
    found = [look_outside(g)]
    with offline(g):
        found.append(look_outside(g))
    found.append(look_outside(g))
    if found != ['reached', 'lost', 'reached']:
        raise CouldntRun('the network of this guest can not be cut and mended: %s' % ', '.join(word or 'no answer' for word in found))


# --- the run

def chosen(names, desktop, package):
    """The checks with these NAMES, a comma between them, in this order."""
    known = {check.name: check for check in guest.choose('*', desktop, package, lent=True)}
    names = names.split(',')
    if len(set(names)) < len(names) or not set(names) <= set(known):
        raise CouldntRun('there is no such check for this desktop and package, or it is named twice')
    return [known[name] for name in names]


def too_late(now, seconds):
    """Why a loan that may last SECONDS may not start now, or None: Tier 1 needs the session from 11:30Z."""
    clock, end = now.timetz().replace(tzinfo=None), now + dt.timedelta(seconds=seconds)
    needed = now.replace(hour=BUSY[0].hour, minute=BUSY[0].minute, second=0, microsecond=0)
    if clock >= BUSY[1]:
        needed += dt.timedelta(days=1)
    if BUSY[0] <= clock < BUSY[1] or end > needed:
        return 'the nightly acceptance needs the Proton session from %s to %s UTC, and this could last until %s' % (
            *(t.strftime('%H:%M') for t in BUSY), end.strftime('%H:%M'))
    return None


LIMITED = '''#!%s
"""QEMU with a limit on the size of any file it writes. At the limit the guest is paused, and goes on after:
prlimit --pid PID --fsize=unlimited, and `cont` on its monitor."""
import os, resource, signal, sys
signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
resource.setrlimit(resource.RLIMIT_FSIZE, (%d, resource.RLIM_INFINITY))
real = %r
os.execv(real, [real] + [a + ',werror=stop' if a.endswith('/disk.qcow2,format=qcow2,if=virtio') else a for a in sys.argv[1:]])
'''


def outside(out, limit):
    """The environment of what the job must not stop, in which QEMU can't write more than LIMIT bytes to its disk."""
    environment, name = unmarked(), 'qemu-system-x86_64'
    real = next((Path(p) / name for p in environment['PATH'].split(':') if (Path(p) / name).is_file()), None)
    if real is None:
        raise CouldntRun('this machine has no ' + name)
    place = out / 'limited'
    place.mkdir(exist_ok=True)
    (place / name).write_text(LIMITED % (sys.executable, limit, str(real)))
    (place / name).chmod(0o700)
    return dict(environment, PATH='%s:%s' % (place, environment['PATH']))


def boot(row, run, out, job, limit):
    """The guest, outside the job, with all the disk it can ever use taken from the free space now."""
    guest.launch(row, run, out, job, outside=outside(out, limit))
    disk = run / 'disk.qcow2'
    if subprocess.run(['fallocate', '--keep-size', '--length', str(limit), str(disk)], stderr=subprocess.DEVNULL).returncode or \
            disk.stat().st_blocks * 512 < limit:
        raise CouldntRun('the room for the guest\'s disk could not be reserved')
    pid = lab.state(run)['pid']
    if 'Max file size             %d ' % limit not in Path('/proc/%d/limits' % pid).read_text():
        raise CouldntRun('the guest\'s disk has no upper limit')


PLACES = []     # the locks on every other display, until this process ends


def take_places(display):
    """Take the display of every other guest that could be here, so that also a runner of an older version, whose guard knows nothing of
    a guest that has to be alone, starts none beside this one."""
    for number in guest.DISPLAYS:
        if number == display:
            continue
        place = (guard.STATE / ('display-%d.lock' % number)).open('a')
        PLACES.append(place)
        try:
            fcntl.flock(place, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise CouldntRun('another guest has a place here, and this one has to be the only one') from None


def alone(run):
    if len(guard.guests()) != 1 or not guard.guests() & guard.using(run):
        raise CouldntRun('this guest is not the only one here')


def execute(plan, out, red):
    row = dict(guest.rows().get(plan['desktop']) or {})
    if not row:
        raise CouldntRun('this builder has no image of that desktop')
    if guard.machine() != BUILDER and not plan.get('rehearsal'):
        raise CouldntRun('the session is only on %s; elsewhere only `rehearse` works' % BUILDER)
    if 'proton.slow-upload' in plan['check'].split(',') and not plan.get('rehearsal'):
        refuse_a_second(guard.STATE / BIG)
    row.update(package=plan['package'], asset=guest.ASSETS[plan['desktop']][plan['package']])
    run, session = ROOT / 'work/lab-runs' / ('m' + uuid.uuid4().hex[:7]), '%s-%s' % (OWNER, uuid.uuid4().hex[:12])
    if why := too_late(dt.datetime.now(dt.timezone.utc), LIFE + RETURNING):
        raise CouldntRun(why)
    limit = GUEST_DISK_GIB * guard.GIB
    # The reserve is for others who fill the disk while the session is in the guest.
    reserve = 0 if plan.get('rehearsal') else RESERVE_DISK_GIB
    with guard.job('proton-check', need_disk_gib=GUEST_DISK_GIB + OUTPUT_GIB + reserve, need_ram_gib=guest.RAM_GIB + RESERVE_RAM_GIB,
                   timeout=LIFE, output=out, max_output_gib=OUTPUT_GIB, guest=True, only=None if plan.get('rehearsal') else run) as job:
        nightly.save(out / LOAN, dict(run=str(run), session=session, red=str(red), job=job.id, runner=[os.getpid(), guard.processes()[os.getpid()][0]],
                                      **({'only': plan['break']} if 'break' in plan else {}), **({'rehearsal': None} if plan.get('rehearsal') else {})))
        for step in reversed(WAY_BACK):     # the guard runs the last one first
            job.at_end([sys.executable, str(ME), step, str(out)])
        boot(row, run, out, job, limit)
        display = lab.state(run)['vnc_display']
        note(out, display=display)
        if not plan.get('rehearsal'):       # nothing of value is in that guest, so others may run beside it
            take_places(display)
        g = guest.Guest(run, row, plan['tag'], out, job)
        g.check_out = out
        g.frame = lambda name: None     # GNOME's new login would leave one
        guest.clean(g)
        from tools.lab.map_suite.app import install_file, with_companion
        install_file(g)
        with_companion(g)
        for name in ('in_guest.py', 'proton_guest.py'):
            g.put(Path(__file__).with_name(name))
        note(out, screen=g.screen().size)
        ready(g)
        if plan.get('helper'):
            right_helper(g, plan['helper'])
        if plan.get('rehearsal'):
            from tools.lab.map_suite import proton_rehearsal
            note(out, rehearsal=proton_rehearsal.run(g, out, short=plan['rehearsal'] == 'short', slow=plan['rehearsal'] == 'slow'))
            return
        if why := too_late(dt.datetime.now(dt.timezone.utc), job.remaining() + RETURNING):
            raise CouldntRun(why)
        while (works := look(out, 'before', 5)) is None:      # also when the job was stopped meanwhile
            pass
        if not works:
            raise CouldntRun("before the loan the builder's Proton session could not be used")
        job.check()
        alone(run)
        left = job.remaining() - TIDYING - HANDING_BACK
        if left < SHORTEST:
            raise CouldntRun('too little time was left for a loan')
        print('%s the Proton session goes on loan to the guest with the disk %s' % (utc(), run / 'disk.qcow2'), flush=True)
        note(out, began=utc(), until=time.time() + left)
        # The check itself carries the job's mark, so the guard can end it; `lend`, `lent` and the guest don't.
        lend = subprocess.Popen([sys.executable, str(TOOL), 'lend', str(run), '--session', session, '--owner', OWNER, '--purpose', PURPOSE,
                                 '--', sys.executable, str(ME), 'lent', str(out)], cwd=ROOT, env=unmarked(), **ALONE)
        while lend.poll() is None:
            time.sleep(1)
            job.check()
    # The guard has run the way back; main() waits for what took longer.


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    actions = parser.add_subparsers(dest='action', required=True)
    running = actions.add_parser('run')
    running.add_argument('tag')
    running.add_argument('--check', required=True)
    running.add_argument('--break', dest='red', metavar='NAME', action='append', help='of a single check, only this deliberate failure; nothing of such a run is for the map')
    running.add_argument('--desktop', required=True, choices=sorted(guest.ASSETS))
    running.add_argument('--package', required=True)
    rehearsing = actions.add_parser('rehearse', help='a guest without a session: whether it has what the checks need, and the clean-up with failures on purpose')
    rehearsing.add_argument('tag')
    rehearsing.add_argument('--desktop', required=True, choices=sorted(guest.ASSETS))
    rehearsing.add_argument('--package', required=True)
    rehearsing.add_argument('--short', action='store_true', help='only whether it has what the checks need, and the clicks in History')
    rehearsing.add_argument('--slow', action='store_true', help='only whether it has what the checks need, and a big upload over a slow connection')
    for action in (running, rehearsing):
        action.add_argument('--helper', metavar='SHA256', help="nothing is lent unless the installed Proton helper of a DEB has this digest")
    for name in ('bring-home', 'go-home', 'lent', 'checks', *WAY_BACK):
        actions.add_parser(name).add_argument('out', type=Path)
    args = parser.parse_args(argv)
    if args.action in ('lent', 'checks'):
        return dict(lent=lent, checks=checks)[args.action](args.out)
    if args.action in ('bring-home', 'go-home'):
        return go_home(args.out, args.action)
    if args.action in WAY_BACK:
        return step(args.out, args.action)
    out = red = None
    with contextlib.ExitStack() as life:       # what the runner holds until its end
        try:
            rehearsal = {'rehearsal': 'slow' if args.slow else 'short' if args.short else 'full'} if args.action == 'rehearse' else {}
            if args.package not in guest.ASSETS[args.desktop]:
                raise CouldntRun('put.gd has no such package for this desktop')
            if not rehearsal:
                wanted = chosen(args.check, args.desktop, args.package)
                if args.red is not None and not (len(wanted) == len(args.red) == 1 and args.red[0] in [red.__name__ for red in guest.breaks_of(wanted[0]) if red]):
                    raise CouldntRun('--break names one deliberate failure of a single check')
            _, commit = guest.published(args.tag, guest.ASSETS[args.desktop][args.package])
            out = guest.BASE / 'runs' / ('%s-%s-%s' % (dt.datetime.now(dt.timezone.utc).strftime('%Y%m%dT%H%M%SZ'), args.desktop, uuid.uuid4().hex[:4]))
            red = out.with_name(out.name + '-red')
            for folder in (out, red):
                folder.mkdir(parents=True, mode=0o700)
                nightly.save(folder / 'run.json', dict(tag=args.tag, commit=commit, desktop=args.desktop, package=args.package, check=getattr(args, 'check', ''),
                                                       mode='guest', red=folder == red, started=utc(), **rehearsal,
                                                       **({} if getattr(args, 'red', None) is None else {'break': args.red[0]}),
                                                       **({'helper': args.helper} if args.helper else {})))
            print(out, flush=True)
            life.enter_context(working(out, 'the runner'))
            execute(json.loads((out / 'run.json').read_text()), out, red)
        except (CouldntRun, guard.CouldntRun) as error:
            print(json.dumps({'result': guest.COULDNT_RUN, 'reason': clean(str(error))}), flush=True)
        except (Exception, SystemExit) as error:      # also told to stop: the guard's commands have run by now
            print(json.dumps({'result': guest.COULDNT_RUN, 'reason': 'the runner ended: ' + type(error).__name__}), flush=True)
            if out:
                (out / 'error.txt').write_text(guest.whereabouts(error))
        if out and (out / LOAN).exists() and not complete(note(out)[1]):
            print('%s the way back takes longer than the guard waits; now without a limit. Do not stop this.' % utc(), flush=True)
            bring_home(out, 'the runner')
        return finish(out, red)


def complete(loan):
    return loan.get('home') and loan.get('lock') == 'free' and (not loan.get('began') or loan.get('works') is not None)


def finish(out, red):
    """Only a loan that ended well leaves results. Whatever happened, say where the guest is."""
    if out is None or not (out / LOAN).exists():
        return 75
    _, loan = note(out)
    if 'only' in loan:
        print('This run is not for the map: only %s was tried.' % loan['only'], flush=True)
    left = {} if 'rehearsal' in loan else open_words(out)       # the links of a rehearsal are made up, also when it was broken off
    (out / OPEN).unlink(missing_ok=True)
    for tried, words in left.items():
        words = '%s, from %s. Nothing takes it back by itself: `proton_lab.py sweep-links` does, by hand or in a check of Tier 1, and only once it is %d hours old.' % (
            words, tried, proton_lab.LINK_AGE_HOURS)
        print(words, flush=True)
        with (out / OPEN).open('a') as place:
            place.write(words + '\n')
    if not loan.get('home'):
        print((out / KEPT).read_text() if (out / KEPT).exists() else 'THE GUEST MAY STILL BE UP: run %s bring-home %s' % (ME, out), flush=True)
        return 1
    if not loan.get('began'):
        words = '' if 'before' not in loan or look(out, 'before', 0) is not None else \
            '. Nothing was lent, but the look at the builder\'s session before the loan STILL RUNS and has the Proton lock'
    elif loan.get('works') is None:
        words = ', and the Proton session is home. THE LOOK AT IT AFTERWARDS STILL RUNS and has the Proton lock; later: %s bring-home %s' % (ME, out)
    else:
        words = ', and the Proton session is home' if loan['works'] else ". THE BUILDER'S PROTON SESSION DID NOT PASS TIER 1'S CHECK AFTERWARDS"
    print('%s the guest is gone%s' % (utc(), words), flush=True)
    held = loan.get('lock') != 'free'
    print('THE PROTON LOCK MAY STILL BELONG TO THIS RUN: %s. Once that is over: %s bring-home %s' % (loan.get('lock', 'nobody could look'), ME, out) if held
          else 'the Proton lock is free of this run', flush=True)
    if not left:
        print('no link of this run is open', flush=True)
    found, files = search(out, red, lent='rehearsal' not in loan)
    print('%d names, links, addresses or pictures in the %d files that are kept' % (sum(found.values()), files), flush=True)
    for path, number in found.items():
        print('%4d in %s' % (number, path), flush=True)
    if 'rehearsal' in loan and loan['rehearsal'] is None:
        print('the rehearsal did not get to its end, and nothing was lent', flush=True)
        return 1 if held or found else 75
    if 'rehearsal' in loan:
        wrong = any(loan['rehearsal'].values())
        print('THE REHEARSAL FAILED' if wrong else 'this guest has what the checks need, and nothing was lent', flush=True)
        return 1 if wrong or held or left or found else 0
    if not loan.get('works'):
        return 75 if not loan.get('began') and not held else 1
    if found:
        print('NO RESULTS before these are gone. Take them out, and then: %s bring-home %s' % (ME, out), flush=True)
        return 1
    for folder in (out, red):
        if (folder / SEEN).exists():
            seen = json.loads((folder / SEEN).read_text())
            for r in seen['results']:
                parts, words = r.get('breaks') or [r], []
                for part in parts:
                    if folder / part.get('evidence', '') in left:
                        words.append(left[folder / part['evidence']])
                        part['reason'] = results.sentence('%s. %s' % (words[-1], part['reason']))
                if words and parts != [r]:      # and the row for the whole check
                    r['reason'] = results.sentence('%s. %s' % ('; '.join(words), r['reason']))
            nightly.save(folder / SEEN, seen)
            os.replace(folder / SEEN, folder / 'results.json')
            for r in seen['results']:
                print('%s %-11s %4ds %s%s: %s' % (r['at'], r['result'], r['seconds'], r['recipe'],
                                                  ', broken on purpose' if folder == red else '', r['reason']), flush=True)
            results.write([folder], folder / 'coverage.json')
    return 1 if left or held else 0


if __name__ == '__main__':
    # The checks import guest.py by its package name: register them there, and use this file under its own name too.
    from tools.lab.map_suite import proton
    raise SystemExit(proton.main())
