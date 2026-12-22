"""The map suite's machine guard: its start rules as plain numbers, and its cleanup on real processes."""
import datetime as dt
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap
import time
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
                     promised=[0, 0], quiet=False, nightly_running=False, nightly_ended=False), **changes)


class Start(unittest.TestCase):
    def reason(self, disk=5, ram=5, timeout=1800, guest=True, **changes):
        return guard.refusal(seen(**changes), disk, ram, timeout, guest)

    def test_a_job_that_fits_starts(self):
        self.assertIsNone(self.reason(disk=9, ram=9))
        self.assertIsNone(self.reason(jobs=3))
        self.assertIsNone(self.reason(jobs=1, desktop='someone'))
        self.assertIsNone(self.reason(guests=1, guest=False))
        self.assertIsNone(self.reason(guests=2, host='nixos66'))
        self.assertIsNone(self.reason(guests=2, jobs=3, desktop='someone', host='nixos66'))

    def test_each_limit_refuses_with_its_own_reason(self):
        for text, needs in {
            'too little disk': dict(disk=9.5), 'too little memory': dict(ram=9.5),
            'running here: 4, the limit is 4': dict(jobs=4), 'running here: 2, the limit is 2': dict(jobs=2, desktop='someone'),
            'machines running here: 1, the limit is 1': dict(guests=1), 'machines running here: 3, the limit is 3': dict(guests=3, host='nixos66'),
            'load': dict(load=4.0), 'quiet lease': dict(quiet=True), 'in memory': dict(disk_usable=False),
            'nightly': dict(nightly_running=True),
        }.items():
            with self.subTest(text):
                self.assertIn(text, self.reason(**needs) or '')

    def test_room_promised_to_running_jobs_is_not_given_twice(self):
        self.assertIn('too little disk', self.reason(disk=5, promised=[5, 0]))
        self.assertIn('too little memory', self.reason(ram=5, promised=[0, 5]))

    def test_a_third_guest_starts_only_if_all_fit_at_full_memory(self):
        def third(free):
            # Two guests of 6 and 4.5 GiB that use 2 and 1.5 GiB so far: 7 GiB are still to come.
            running = [dict(id='a', disk=0, ram=6, guest=True), dict(id='b', disk=0, ram=4.5, guest=True)]
            used = {'a': [[0, 2]], 'b': [[0, 1.5]]}
            with mock.patch.multiple(guard, machine=lambda: 'nixos66', nightly_running=lambda: False, records=lambda: running, guests=lambda: {1, 2},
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

    def test_a_reused_pid_is_not_the_job(self):
        with mock.patch.object(guard, 'STATE', self.state):
            guard.append('x', 'pids', [self.bystander.pid, '1'])
            self.assertEqual(guard.job_processes('x'), [])
            guard.append('x', 'pids', [self.bystander.pid, guard.processes()[self.bystander.pid][0]])
            self.assertEqual([pid for pid, _ in guard.job_processes('x')], [self.bystander.pid])

    def test_two_starts_at_once_give_one_guest(self):
        both = [self.script('''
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
