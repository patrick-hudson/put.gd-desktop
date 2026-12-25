"""The map suite's machine guard: its start rules as plain numbers, and its cleanup on real processes."""
import datetime as dt
import fcntl
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap
import time
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import guard  # noqa: E402

# A private state folder and a roomy machine that is never busy, whatever machine the tests run on.
SETUP = f'''
import os, subprocess, sys, time
from pathlib import Path
sys.path.insert(0, {str(ROOT)!r})
from tools.lab.map_suite import guard
guard.STATE, guard.EVERY = Path(sys.argv[1]), 0.2
guard.machine = lambda: 'k72'
guard.desktop_holder = lambda host: None
guard.nightly_refusal = lambda *_: None
guard.guests = set
guard.memory_available = lambda: 1000.0
guard.shutil.disk_usage = lambda _: type('Disk', (), dict(free=1000 * guard.GIB))
guard.storage_preflight.classify_filesystem = lambda _: dict(availableBytes=1000 * guard.GIB, inodeCheckPassed=True, filesystemType='ext2/ext3')
guard.os.getloadavg = lambda: (0.0, 0.0, 0.0)
output = Path(sys.argv[1]) / 'out'
'''


def at(hour, minute=0):
    return dt.datetime(2026, 12, 22, hour, minute, tzinfo=dt.timezone.utc)


def seen(**changes):
    return dict(dict(host='k72', now=at(1), disk_free=39.0, disk_usable=True, ram_free=13.0, load=0.2, cpus=4, jobs=0, desktop=None, guests=0,
                     promised=[0, 0], only_guest=False, quiet=False, nightly_running=False, nightly_ended=False, nightly_locked=False, until=None, note='is not there'), **changes)


class TheOnlyGuest(unittest.TestCase):
    """The guest that has the lab's Proton session on loan is the only one on its machine."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.state, self.run_folder = Path(folder.name) / 'state', Path(folder.name) / 'm1234567'

    def python(self, script):
        done = subprocess.run([sys.executable, '-c', SETUP + textwrap.dedent(script), str(self.state), str(self.run_folder)], capture_output=True, text=True, timeout=50)
        self.assertEqual(done.returncode, 0, done.stderr)
        return done.stdout

    def test_it_starts_only_alone_and_no_other_starts_until_it_is_gone(self):
        said = self.python("""
            run = sys.argv[2]
            def tries(**more):
                try:
                    with guard.job('other', 0, 0, 20, output, 1, **more):
                        return 'started'
                except guard.CouldntRun as why:
                    return str(why)
            with guard.job('first', 0, 0, 20, output, 1, guest=True):
                pass
            guard.guests = lambda: {1}
            print(tries(only=run))
            guard.guests = set
            with guard.job('lent', 0, 0, 20, output, 1, only=run):
                mark = os.environ.pop(guard.VARIABLE)       # as another program
                print(tries(guest=True), tries(), sep='; ')
                os.environ[guard.VARIABLE] = mark
            # The job is over, but its machine had to stay up.
            kept = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)', run + '/disk.qcow2'])
            print(tries(guest=True), tries(), sep='; ')
            kept.kill(); kept.wait()
            print(tries(guest=True))
        """)
        self.assertEqual(said.splitlines(), ['another virtual machine is here, and this one has to be the only one',
                                             'the virtual machine here has to stay the only one; started',
                                             'the virtual machine here has to stay the only one; started', 'started'])


class AfterAGraphicsReset(unittest.TestCase):
    """Debian, 2026-12-22: Plasma drew put.gd's window black after a reset of the graphics chip, until KWin was started again (#3475)."""
    LINE = '1798000000.125000 desktop kwin_wayland[7]: A graphics reset attributable to the current GL context occurred.\n'

    def said(self, kwin=(7, 1797990000.4), stdout='', stderr='', returncode=None, **run):
        returncode = (0 if stdout else 1) if returncode is None else returncode
        self.asked = mock.Mock(return_value=SimpleNamespace(stdout=stdout, stderr=stderr, returncode=returncode), **run)
        with mock.patch.object(guard, 'kwin_started', return_value=kwin), mock.patch.object(guard.subprocess, 'run', self.asked):
            return guard.graphics_reset()

    def test_a_reset_since_kwins_start_is_named_with_its_time(self):
        self.assertEqual(self.said(stdout=self.LINE), 'the graphics chip was reset at 2026-12-23 04:26Z, and KWin has not been started again since')
        command = self.asked.call_args.args[0]
        self.assertEqual(command[command.index('--since') + 1], '@1797990001')     # what came before that start is over

    def test_every_message_of_kwin_and_the_kernel_counts(self):
        self.said()
        command = self.asked.call_args.args[0]
        pattern = command[command.index('--grep') + 1]
        for line in ('A graphics reset attributable to the current GL context occurred.', 'A graphics reset not attributable to the current GL context occurred.',
                     'A graphics reset of an unknown cause occurred.', 'i915 0000:00:02.0: [drm] GPU HANG: ecode 12:1:85dffffb', 'context reset due to GPU hang'):
            self.assertRegex(line, pattern)
        self.assertNotRegex('A graphics reset notice was read', pattern)

    def test_only_the_kernel_and_this_kwin_are_asked_and_only_since_the_machine_started(self):
        self.said()     # a line of sudo or of a test may hold the same words
        command = self.asked.call_args.args[0]
        self.assertIn('-b', command)
        self.assertEqual(command[command.index('--grep') + 2:], ['_TRANSPORT=kernel', '+', '_PID=7'])

    def test_without_a_reset_or_without_kwin_there_is_nothing_to_say(self):
        self.assertIsNone(self.said())
        self.assertIsNone(self.said(kwin=None, stdout=self.LINE))
        self.asked.assert_not_called()

    def test_a_log_that_cannot_be_read_is_not_taken_for_a_good_one(self):
        for wrong in (dict(stderr='Compiled without pattern matching support'), dict(side_effect=subprocess.TimeoutExpired('journalctl', 60)), dict(side_effect=FileNotFoundError()),
                      dict(returncode=-9), dict(returncode=2), dict(returncode=-15, stdout=self.LINE)):
            with self.subTest(wrong), self.assertRaisesRegex(guard.CouldntRun, 'log could not be read'):
                self.said(**wrong)

    def test_the_start_is_that_of_this_users_newest_kwin(self):
        ticks, me = os.sysconf('SC_CLK_TCK'), os.getuid()
        table = {1: ('kwin_wayland', me, 100, 'S'), 2: ('kwin_wayland', me, 500, 'S'), 3: ('kwin_wayland_wr', me, 900, 'S'),
                 4: ('kwin_wayland', me + 1, 900, 'S'), 5: ('kwin_wayland', me, 900, 'Z')}
        def status(path, errors=None):
            self.assertEqual(errors, 'replace')
            name, uid, *_ = table[int(path.parent.name)]
            return 'Name:\t%s\nUmask:\t0022\nUid:\t%d\t%d\t%d\t%d\n' % (name, uid, uid, uid, uid)
        with mock.patch.object(guard, 'processes', lambda: {pid: (str(start * ticks), pid, state) for pid, (_, _, start, state) in table.items()}), \
                mock.patch.object(guard.Path, 'read_text', status), mock.patch.object(guard.time, 'time', return_value=10000.0), \
                mock.patch.object(guard.time, 'clock_gettime', return_value=1000.0):
            self.assertEqual(guard.kwin_started(), (2, 9500.0))
            table[2] = ('.kwin_wayland-w', me, 600, 'S')      # NixOS
            self.assertEqual(guard.kwin_started(), (2, 9600.0))
            for pid in 1, 2:
                table[pid] = ('gnome-shell', *table[pid][1:])
            self.assertIsNone(guard.kwin_started())


class Start(unittest.TestCase):
    def reason(self, disk=5, ram=5, timeout=1800, guest=True, **changes):
        return guard.refusal(seen(**changes), disk, ram, timeout, guest)

    def test_a_job_that_fits_starts(self):
        self.assertIsNone(self.reason(disk=9, ram=9))
        self.assertIsNone(self.reason(jobs=3))
        self.assertIsNone(self.reason(jobs=1, desktop='someone'))
        self.assertIsNone(self.reason(guests=1, guest=False))
        self.assertIsNone(self.reason(guests=2, host='nixos66'))
        self.assertIsNone(self.reason(guests=2, host='f44'))
        self.assertIsNone(self.reason(guests=2, jobs=3, desktop='someone', host='nixos66'))

    def test_each_limit_refuses_with_its_own_reason(self):
        for text, needs in {
            'too little disk': dict(disk=9.5), 'too little memory': dict(ram=9.5),
            'running here: 4, the limit is 4': dict(jobs=4), 'running here: 2, the limit is 2': dict(jobs=2, desktop='someone'),
            'machines running here: 1, the limit is 1': dict(guests=1, host='a-new-one'), 'machines running here: 3, the limit is 3': dict(guests=3), 'machines running here: 5, the limit is 5': dict(guests=5, host='nixos66'),
            'load': dict(load=4.0), 'quiet lease': dict(quiet=True), 'in memory': dict(disk_usable=False),
            'nightly': dict(nightly_running=True), 'holds a lock here': dict(nightly_locked=True),
        }.items():
            with self.subTest(text):
                self.assertIn(text, self.reason(**needs) or '')

    def test_a_container_answers_only_for_its_own_disk_and_its_one_job(self):
        self.assertIsNone(self.reason(host='container', guest=False, load=99, ram=99, nightly_running=True, nightly_locked=True))
        self.assertIn('too little disk', self.reason(host='container', guest=False, disk=9.5))
        self.assertIn('in memory', self.reason(host='container', guest=False, disk_usable=False))

    def test_room_promised_to_running_jobs_is_not_given_twice(self):
        self.assertIn('too little disk', self.reason(disk=5, promised=[5, 0]))
        self.assertIn('too little memory', self.reason(ram=5, promised=[0, 5]))

    def test_a_third_guest_starts_only_if_all_fit_at_full_memory(self):
        def third(free):
            # Two guests of 6 and 4.5 GiB that use 2 and 1.5 GiB so far: 7 GiB are still to come.
            running = [dict(id='a', disk=0, ram=6, guest=True), dict(id='b', disk=0, ram=4.5, guest=True)]
            used = {'a': [[0, 2]], 'b': [[0, 1.5]]}
            with mock.patch.multiple(guard, machine=lambda: 'nixos66', nightly_running=lambda: False, nightly_locked=lambda _: False, records=lambda: running, guests=lambda: {1, 2},
                                     job_processes=lambda job: [({'a': 1, 'b': 2}[job], '0')], lines=lambda job, _: used[job],
                                     desktop_holder=lambda _: 'someone', memory_available=lambda: free), \
                    mock.patch.object(guard.desktop_lock, 'quiet_holder', lambda: None):
                now = guard.look(Path.home())
            self.assertEqual((now['guests'], now['promised']), (2, [0, 7]))
            return guard.refusal(dict(now, now=at(1), disk_free=200, disk_usable=True, load=0), 5, 4.5, 1800, True)

        self.assertIsNone(third(free=15.5))  # 7 + 4.5, and 4 stay free
        self.assertIn('too little memory', third(free=15.4))

    def test_the_environment_can_raise_a_floor_but_not_lower_it(self):
        with mock.patch.dict(os.environ, PUTGD_GUARD_DISK_FLOOR_GIB='35', PUTGD_GUARD_RAM_FLOOR_GIB='1'):
            self.assertEqual(guard.floors(), (35, 4))

    def test_space_that_falls_too_fast_stops_the_job_before_the_floor(self):
        self.assertIsNone(guard.room(34, 0, 30, 'disk', before=35))
        self.assertIn('fell by 5.0 GiB', guard.room(34, 0, 30, 'disk', before=39))

    def test_a_container_is_known_by_its_file_and_a_builder_stays_one_with_it(self):
        with mock.patch.object(guard.desktop_lock, 'CONTAINER', Path(__file__)):
            with mock.patch.object(guard.desktop_lock, 'HOSTS', {'k72': ('192.0.2.1', '')}):
                self.assertEqual(guard.machine(), 'container')
            with mock.patch.object(guard.desktop_lock, 'HOSTS', {'k72': ('127.0.0.1', '')}), \
                    mock.patch.object(guard.desktop_lock, 'LOCK_DIR', str(Path(__file__).parent)):
                self.assertEqual(guard.machine(), 'k72')

    def test_any_other_machine_is_refused(self):
        with mock.patch.object(guard.desktop_lock, 'HOSTS', {'k72': ('192.0.2.1', '')}), self.assertRaises(guard.CouldntRun):
            guard.machine()


class Nightly(unittest.TestCase):
    def test_the_window_opens_only_when_the_nightly_run_is_over(self):
        def free(now, timeout=600, running=False, ended=False):
            return guard.nightly_refusal(now, timeout, running, ended) is None
        self.assertTrue(free(at(11)))
        self.assertTrue(free(at(12) - dt.timedelta(minutes=5), timeout=1200))
        self.assertFalse(free(at(12) - dt.timedelta(minutes=5), timeout=1201))
        self.assertFalse(free(at(12)))
        self.assertFalse(free(at(17, 59)))
        self.assertTrue(free(at(14), ended=True))
        self.assertTrue(free(at(18)))
        self.assertFalse(free(at(18), running=True))
        self.assertFalse(free(at(18), timeout=20 * 3600))

    def test_only_tier_1s_own_check_starts_while_tier_1_has_the_builders(self):
        seen = dict(host='d69', now=at(14), nightly_running=True, nightly_ended=False, nightly_locked=False, until=None, note='is not there',
                    desktop=None, jobs=0, quiet=False, guests=0, load=0, cpus=8, disk_usable=True, disk_free=1000, ram_free=1000, promised=[0, 0])

        def why(**other):
            return guard.refusal(dict(seen, **other), 1, 1, 600, False)
        self.assertIn('is running here', why())
        with mock.patch.dict(guard.os.environ, {guard.TIER1_VARIABLE: '1'}):
            self.assertIsNone(why())
            self.assertIsNone(why(nightly_running=False))
            self.assertIsNone(why(now=at(12, 10)), 'a run by hand may be here before the hours of Tier 1')
            self.assertIn('still holds a lock here', why(nightly_locked=True))
            self.assertIn('the load is', why(load=9))


NOTE = {'machine': 'k72', 'date': '2026-12-22', 'from': '2026-12-22T12:04:00Z', 'until': '2026-12-22T16:45:00Z', 'said_by': 'the Sr Manager',
        'run': {'tag': 'v26.1222.9554-nightly', 'started': '2026-12-22T11:37:00Z'}}


class HandedBack(unittest.TestCase):
    """The note that gives a builder back before 18:00Z."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.note, self.locks = Path(folder.name) / 'tier1-over.json', Path(folder.name) / 'locks'
        self.locks.mkdir()
        self.now = at(13)
        clock = type('Clock', (dt.datetime,), {'now': classmethod(lambda cls, tz=None: self.now)})
        for patch in (mock.patch.object(guard, 'NOTE', self.note), mock.patch.object(guard, 'STATE', Path(folder.name) / 'state'),
                      mock.patch.object(guard.desktop_lock, 'LOCK_DIR', str(self.locks)), mock.patch.object(guard.desktop_lock, 'now_utc', lambda: self.now),
                      mock.patch.object(guard.desktop_lock, 'quiet_holder', lambda: None), mock.patch.object(guard, 'dt', SimpleNamespace(datetime=clock, timedelta=dt.timedelta, timezone=dt.timezone)),
                      mock.patch.multiple(guard, machine=lambda: 'k72', guests=set, memory_available=lambda: 1000.0, nightly_running=lambda: self.running)):
            patch.start()
            self.addCleanup(patch.stop)
        self.running = False

    def why(self, note=NOTE, now=None, timeout=600):
        """Why Tier 1 lets no job start, or None, as the guard reads this machine."""
        self.now = now or self.now
        self.note.unlink(missing_ok=True)
        if note is not None:
            self.note.write_text(note if isinstance(note, str) else json.dumps(note))
        return guard.refusal(dict(guard.look(self.locks), disk_free=1000, disk_usable=True, load=0, jobs=0, desktop=None), 1, 1, timeout, False)

    def test_it_opens_the_window_from_its_start_to_its_end(self):
        self.assertIsNone(self.why())
        self.assertIsNone(self.why(now=at(12, 4)))
        self.assertIn('tier1-over.json counts only from 12:04Z to 16:45Z', self.why(now=at(12, 3)))
        self.assertIn('tier1-over.json counts only from 12:04Z to 16:45Z', self.why(now=at(16, 45)))
        self.assertIsNone(self.why(now=at(18)), 'nobody needs it any more')

    def test_the_whole_time_limit_has_to_end_before_it_does(self):
        self.assertIsNone(self.why(now=at(16, 35), timeout=600))
        self.assertIn('past 16:45Z, until when the note tier1-over.json', self.why(now=at(16, 35), timeout=601))
        self.assertEqual(guard.free_until('k72', at(16)), at(16, 45))
        self.assertEqual(guard.free_until('k72', at(18)), at(12, 15) + dt.timedelta(days=1))
        # The next day's run keeps its own limit.
        self.assertIn('past 12:15Z', self.why(now=at(18), timeout=20 * 3600))

    def test_a_missing_broken_old_or_foreign_note_is_no_note(self):
        def without(*names):
            return {k: v for k, v in NOTE.items() if k not in names}
        yesterday = json.loads(json.dumps(NOTE).replace('2026-12-22', '2026-12-21'))
        for says, notes in {
            'is not there': [None],
            'can\'t be read or is not complete': [
                '', '[]', '1', json.dumps(NOTE)[:-9], *(without(name) for name in NOTE), dict(NOTE, said_by=' '), dict(NOTE, said_by=None),
                dict(NOTE, run='v26.1222.9554-nightly'), dict(NOTE, run={'tag': 'v26.1222.9554-nightly'}), dict(NOTE, until='16:45'),
                dict(NOTE, until=NOTE['from']), dict(NOTE, run=dict(NOTE['run'], started=NOTE['until']))],
            'is not for today': [yesterday, dict(NOTE, date='2026-12-21'), dict(NOTE, until='2026-12-23T16:45:00Z')],
            'is for another machine': [dict(NOTE, machine='d69')],
        }.items():
            for note in notes:
                with self.subTest(says, note=note):
                    self.assertIn('until it ends (18:00Z if that can\'t be seen here); the note tier1-over.json ' + says, self.why(note))

    def test_it_counts_for_nothing_while_tier_1_runs_or_holds_a_lock(self):
        self.running = True
        self.assertIn('is running here', self.why())
        self.running = False
        stamp = '%Y-%m-%dT%H:%M:%SZ'

        def lock(name, owner, expires=at(14), **more):
            record = dict(owner=owner, session='s', host='k72', purpose='p', acquired=at(12, 50).strftime(stamp),
                          expires=expires.strftime(stamp), heartbeat=at(12, 55).strftime(stamp), **more)
            (self.locks / name).write_text(guard.desktop_lock.render_lock(record))
        for name in 'desktop.lock', 'proton.lock':
            for more in {}, {'blocked': 'a person has to look'}:
                with self.subTest(name, **more):
                    lock(name, 'nightly-desktops', **more)
                    self.assertIn('still holds a lock here', self.why() or '')
            lock(name, 'nightly-desktops', expires=at(12, 59))
            self.assertIsNone(self.why(), 'it ran out')
            lock(name, 'someone else')
            self.assertIsNone(self.why())
            (self.locks / name).write_text('half a lo')
            os.utime(self.locks / name, (at(12, 59).timestamp(),) * 2)
            self.assertIn('still holds a lock here', self.why() or '', 'nobody can say whose it is')
            (self.locks / name).unlink()
        (self.locks / 'tier1-guest.lock.d').mkdir()
        self.assertIn('still holds a lock here', self.why())
        self.assertIn('still holds a lock here', self.why(now=at(19)), 'and after the window too')

    def test_the_status_says_that_it_is_there_and_until_when(self):
        self.why()
        with mock.patch.object(guard, 'refusal', lambda *_: None):
            found = guard.status()
            self.assertEqual(found['tier1_note'], 'tier1-over.json gives this machine back until 16:45Z, said by the Sr Manager, '
                                                  'after v26.1222.9554-nightly of 11:37Z')
            self.assertEqual(found['can_start']['max_seconds'], 225 * 60)
            self.note.unlink()
            self.assertEqual(guard.status()['tier1_note'], 'tier1-over.json is not there')


class Cleanup(unittest.TestCase):
    """Real processes; only the machine's numbers are fixed."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.state = Path(folder.name)
        self.bystander = subprocess.Popen(['sleep', '300'], start_new_session=True)
        self.addCleanup(self.bystander.wait)
        self.addCleanup(self.bystander.kill)

    def script(self, body):
        process = subprocess.Popen([sys.executable, '-c', SETUP + textwrap.dedent(body), str(self.state)], stdout=subprocess.PIPE, text=True,
                                   env={**os.environ, 'HOME': str(self.state)})  # so nothing reaches a real builder's own jobs
        self.addCleanup(process.stdout.close)
        self.addCleanup(process.wait)
        self.addCleanup(process.kill)
        return process

    def wait_gone(self, pids):
        end = time.monotonic() + 20
        while any(row[2] not in 'ZX' for pid, row in guard.processes().items() if pid in pids):
            self.assertLess(time.monotonic(), end, 'processes of the job are still running')
            time.sleep(0.05)

    def test_every_way_a_job_ends_stops_all_of_its_processes_and_nothing_else(self):
        start = '''
            job = guard.Job('t', 1, 1, 60, output, 0.01)
            try:
                with job:
                    job.at_end(['touch', sys.argv[1] + '/cleaned'])
                    own = subprocess.Popen(['setsid', 'sleep', '300'])  # carries the job's id
                    other = subprocess.Popen(['env', '-i', 'setsid', 'sleep', '300'])  # doesn't, so it is registered
                    time.sleep(0.3)
                    job.register(other.pid)
                    print(own.pid, other.pid, flush=True)
                    %s
            except guard.CouldntRun as error:
                print(error, flush=True)
        '''
        for name, action, reason in (
                ('normal end', 'pass', ''),
                ('too much output', "job.run(['sh', '-c', 'head -c 30M /dev/zero > ' + str(output) + '/big; sleep 300'])", 'is its limit'),
                ('stopped by its owner', "job.stop('doomed'); job.check()", 'stopped early: doomed'),
                ('time limit', "job._deadline = time.monotonic() + 0.5; job.run(['sleep', '300'])", 'time limit'),
                ('one command too slow', "try: job.run(['sleep', '300'], timeout=0.3)\n                    except subprocess.TimeoutExpired: print('slow')", 'slow'),
                ('guard killed', 'os.kill(os.getpid(), 9)', '')):
            with self.subTest(name):
                process = self.script(start % action)
                pids = {int(pid) for pid in process.stdout.readline().split()}
                self.assertEqual(len(pids), 2)
                if name == 'guard killed':
                    process.wait()
                    self.assertIn("'problems': []", self.script('print(guard.reap())').communicate()[0])
                self.wait_gone(pids)
                self.assertIn(reason, process.stdout.read())
                end = time.monotonic() + 20
                while list(self.state.glob('*.json')) and time.monotonic() < end:
                    time.sleep(0.05)
                self.assertEqual(sorted(path.name for path in self.state.iterdir()), ['cleaned', 'lock', 'out'])
                (self.state / 'cleaned').unlink()
                for path in (self.state / 'out').iterdir():
                    path.unlink()
                self.assertIsNone(self.bystander.poll())

    def test_a_guest_is_charged_for_its_own_disk_and_not_for_its_neighbours(self):
        said = self.script('''
            guests = output.parent / 'lab-runs'
            with guard.Job('t', 0.02, 1, 60, output, 0.01) as job:
                job.track(guests / 'mine')  # lab.py makes this folder itself, and refuses one that is there
                print((guests / 'mine').exists())
                for name in ('other', 'mine'):
                    (guests / name).mkdir()
                    (guests / name / 'disk').write_bytes(bytes(30 << 20))
                    print(job._breach())
        ''').communicate(timeout=30)[0].splitlines()
        self.assertEqual(said[:2], ['False', 'None'])
        self.assertIn('GiB of disk and had asked for 0.02 GiB', said[2])

    def test_a_command_is_under_nice_unless_put_gd_is_watched_in_it(self):
        said = self.script('''
            say = 'import os; print(os.nice(0), open("/proc/self/oom_score_adj").read().strip())'
            print(os.nice(0), flush=True)
            with guard.Job('t', 1, 1, 60, output, 1) as job:
                job.run([sys.executable, '-c', say])
                done = job.run([sys.executable, '-c', say], lowered=False)
            print(done.args == [sys.executable, '-c', say])
        ''').communicate(timeout=30)[0].split()
        own = int(said[0])
        self.assertEqual(said.pop(), 'True')     # the caller's words, not the shell's around them
        self.assertEqual(said[1:], [str(min(19, own + 10)), '800', str(own), '800'])     # first in line for memory in both

    def test_a_command_that_starts_while_the_job_is_being_stopped_is_stopped_too(self):
        said = self.script('''
            job, append = guard.Job('t', 1, 1, 60, output, 1), guard.append
            def stopped_meanwhile(*row):
                job.reason = 'too late'  # the watcher has looked for processes already and won't again
                append(*row)
            guard.append = stopped_meanwhile
            try:
                with job:
                    job.run(['sleep', '8'])
            except guard.CouldntRun as error:
                print(error, time.monotonic() - job._deadline + 60 < 5)
        ''').communicate(timeout=30)[0]
        self.assertEqual(said.strip(), 'too late True')

    def test_a_stop_from_outside_ends_the_command_before_its_owner_clears_up(self):
        said = self.script('''
            import signal, threading
            def told(*_):
                raise KeyboardInterrupt
            signal.signal(signal.SIGTERM, told)
            with guard.Job('t', 1, 1, 60, output, 1) as job:
                threading.Timer(0.5, os.kill, (os.getpid(), signal.SIGTERM)).start()
                try:
                    job.run(['sleep', '300'])
                except KeyboardInterrupt:
                    print(guard.job_processes(job.id))
        ''').communicate(timeout=30)[0]
        self.assertEqual(said.strip(), '[]')

    def test_a_cleanup_command_that_cannot_start_does_not_block_the_rest(self):
        said = self.script('''
            with guard.job('t', 1, 1, 60, output, 1) as job:
                job.at_end(['touch', sys.argv[1] + '/cleaned'])
                job.at_end(['/no/such/command'])
            print(guard.records())
        ''').communicate(timeout=30)[0]
        self.assertEqual(said.strip(), '[]')
        self.assertTrue((self.state / 'cleaned').exists())

    def test_what_a_job_holds_is_let_go_after_its_guest_is_gone(self):
        # The display of a guest is taken until then (#3488).
        said = self.script('''
            import contextlib
            @contextlib.contextmanager
            def held():
                yield
                print('let go', (Path(sys.argv[1]) / 'cleaned').exists())
            for end in ('', 'doomed'):
                with contextlib.suppress(guard.CouldntRun), guard.job('t', 1, 1, 60, output, 1) as job:
                    job.at_end(['touch', sys.argv[1] + '/cleaned'])
                    lock = held()
                    lock.__enter__()
                    job.hold(lock)
                    print('at work', (Path(sys.argv[1]) / 'cleaned').exists())
                    if end:
                        job.stop(end)
                        job.check()
                (Path(sys.argv[1]) / 'cleaned').unlink()
        ''').communicate(timeout=30)[0]
        self.assertEqual(said.split('\n'), ['at work False', 'let go True'] * 2 + [''])

    def test_a_job_ends_in_order_when_its_cleanup_or_letting_go_fails(self):
        said = self.script('''
            import contextlib, io, signal
            @contextlib.contextmanager
            def held(broken):
                yield
                print('let go')
                if broken:
                    raise OSError('made up')
            for number in (signal.SIGTERM, signal.SIGHUP):
                signal.signal(number, signal.SIG_DFL)   # nohup leaves the second one ignored
            real = guard.finish
            def fails(record):
                real(record)
                raise RuntimeError('cleanup')
            for guard.finish, broken, end in ((fails, False, None), (fails, True, None), (real, True, None), (real, True, lambda job: job.stop('doomed')),
                                              (real, True, lambda job: os.kill(os.getpid(), signal.SIGTERM) or time.sleep(5))):
                said = io.StringIO()
                try:
                    with contextlib.redirect_stderr(said), guard.job('t', 1, 1, 60, output, 1) as job:
                        lock = held(broken)
                        lock.__enter__()
                        job.hold(lock)
                        if end:
                            end(job)
                    print('no error')
                except (Exception, SystemExit) as error:
                    print(type(error).__name__, error)
                print(guard.VARIABLE in os.environ, job._undertaker.poll(), [signal.getsignal(n) is signal.SIG_DFL for n in (signal.SIGTERM, signal.SIGHUP)], said.getvalue().strip())
        ''').communicate(timeout=60)[0]
        order, told = 'False 0 [True, True] ', 'guard: t: what the job held could not be let go (OSError)'
        self.assertEqual(said.splitlines(), ['let go', 'RuntimeError cleanup', order, 'let go', 'RuntimeError cleanup', order + told, 'let go', 'no error', order + told,
                                             'let go', 'CouldntRun stopped early: doomed', order + told, 'let go', 'SystemExit %d' % guard.COULDNT_RUN, order + told])

    def test_a_guest_that_outlives_the_cleanup_keeps_its_display_until_it_is_reaped(self):
        for fails in ("raise KeyboardInterrupt('again')", "return ['1 processes could not be stopped']"):
            with self.subTest(fails):
                owner = self.script('''
                    import contextlib, fcntl, signal
                    signal.signal(signal.SIGTERM, signal.SIG_DFL)
                    @contextlib.contextmanager
                    def held():
                        with open(sys.argv[1] + '/display', 'a') as handle:
                            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
                            yield
                    def fails(record):
                        %s
                    def work():
                        with guard.job('t', 1, 1, 60, output, 1) as job:
                            lock = held()
                            lock.__enter__()
                            job.hold(lock)
                            subprocess.Popen(['sleep', '300'], stdout=subprocess.DEVNULL)
                            guard.finish = fails
                    try:
                        work()
                    except KeyboardInterrupt:
                        pass
                    import gc
                    gc.collect()
                    print(guard.VARIABLE in os.environ, signal.getsignal(signal.SIGTERM) is signal.SIG_DFL, guard._unfinished[0]._undertaker.poll(), flush=True)
                    time.sleep(300)
                ''' % fails)
                self.assertEqual(owner.stdout.readline().strip(), 'False True None')   # the undertaker still waits
                with mock.patch.object(guard, 'STATE', self.state), open(self.state / 'display', 'a') as display:
                    record, = guard.records()
                    guests = [pid for pid, _ in guard.job_processes(record['id'])]
                    self.assertTrue(guests)
                    with self.assertRaises(BlockingIOError):
                        fcntl.flock(display, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    owner.kill()
                    owner.wait()
                    self.assertIn("'problems': []", self.script('print(guard.reap())').communicate()[0])
                    self.wait_gone(guests)
                    fcntl.flock(display, fcntl.LOCK_EX | fcntl.LOCK_NB)

    def test_a_reused_pid_is_not_the_job(self):
        with mock.patch.object(guard, 'STATE', self.state):
            guard.append('x', 'pids', [self.bystander.pid, '1'])
            self.assertEqual(guard.job_processes('x'), [])
            guard.append('x', 'pids', [self.bystander.pid, guard.processes()[self.bystander.pid][0]])
            self.assertEqual([pid for pid, _ in guard.job_processes('x')], [self.bystander.pid])

    def test_two_starts_at_once_give_one_guest(self):
        both = [self.script('''
            guard.MAX_GUESTS = {}
            try:
                with guard.job('g', 1, 1, 60, output, 1, guest=True) as job:
                    print('started', flush=True)
                    job.run(['sleep', '3'])
            except guard.CouldntRun as error:
                print(error, flush=True)
        ''') for _ in range(2)]
        said = [process.communicate(timeout=30)[0].strip() for process in both]
        self.assertCountEqual(said, ['virtual machines running here: 1, the limit is 1', 'started'])


if __name__ == '__main__':
    unittest.main()
