#!/usr/bin/env python3
"""Standard-library checks for the kept-Proton-helper wait; fake diagnostics, no app or account."""

import json
import os
from pathlib import Path
import socket
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import wait_proton_helpers as wait  # noqa: E402


def diagnostics(kept=0, active=0, reported=True):
    proton = {'activeHelpers': active, 'protocolVersion': 1}
    if reported:
        proton['keptHelpers'] = kept
    return {'storage': {'proton-drive': proton, 's3': {}}}


class Clock:
    """A fake monotonic clock that only moves when the wait sleeps."""

    def __init__(self):
        self.now = 0.0

    def __call__(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


def waiting(readings, processes=None, timeout=120, interval=1):
    readings, processes = iter(readings), iter(processes or [])
    clock = Clock()
    result = wait.wait_for_no_kept_helper(lambda: next(readings), lambda: next(processes, []),
                                          timeout, interval, clock, clock.sleep)
    return result, clock


class WaitTests(unittest.TestCase):
    def test_waits_while_a_helper_is_kept_and_passes_once_it_is_gone(self):
        result, clock = waiting([diagnostics(kept=1)] * 3 + [diagnostics(kept=0)])
        self.assertTrue(result['passed'])
        self.assertEqual(result['polls'], 4)
        self.assertEqual(clock.now, 3)
        self.assertEqual(result['first']['keptHelpers'], 1)
        self.assertEqual(result['last'], {'activeHelpers': 0, 'keptHelpers': 0, 'helperProcesses': []})

    def test_a_helper_in_use_is_waited_out_too(self):
        result, _ = waiting([diagnostics(active=1), diagnostics(kept=1), diagnostics()])
        self.assertEqual(result['polls'], 3)

    def test_waits_for_a_helper_process_that_has_left_the_count_but_still_runs(self):
        result, clock = waiting([diagnostics()] * 3, processes=[[4242], [4242], []])
        self.assertTrue(result['passed'])
        self.assertEqual(clock.now, 2)
        self.assertEqual(result['first']['helperProcesses'], [4242])

    def test_a_helper_that_is_never_released_fails_with_a_clear_message(self):
        with self.assertRaises(wait.HelperStillKept) as raised:
            waiting(iter(lambda: diagnostics(kept=1), None), timeout=120, interval=1)
        message = str(raised.exception)
        self.assertIn('still there after 120 s', message)
        self.assertIn('keptHelpers=1', message)
        self.assertIn('Do not start the idle or settled window', message)
        self.assertIn('do not kill the helper', message)

    def test_a_helper_process_that_never_exits_is_named_in_the_failure(self):
        with self.assertRaisesRegex(wait.HelperStillKept, 'putgd-proton-runtime PIDs 4242'):
            waiting(iter(diagnostics, None), processes=iter(lambda: [4242], None), timeout=5)

    def test_never_sleeps_past_the_deadline(self):
        clock = Clock()
        with self.assertRaises(wait.HelperStillKept):
            wait.wait_for_no_kept_helper(lambda: diagnostics(kept=1), list, 2.5, 1, clock, clock.sleep)
        self.assertEqual(clock.now, 2.5)

    def test_reports_what_the_kept_helper_held_while_it_was_waited_out(self):
        readings = iter([diagnostics(kept=1)] * 2 + [diagnostics()] * 2)
        processes = iter([[5], [5], [5], []])
        sizes = iter([{'rssBytes': 90 << 20, 'pssBytes': 83 << 20}, {'rssBytes': 91 << 20, 'pssBytes': 82 << 20},
                      {'rssBytes': 1 << 20, 'pssBytes': 1 << 20}])
        clock = Clock()
        result = wait.wait_for_no_kept_helper(lambda: next(readings), lambda: next(processes), 120, 1,
                                              clock, clock.sleep, measure=lambda pids: next(sizes))
        self.assertEqual(result['heldWhileWaiting'],
                         {'peakRssBytes': 91 << 20, 'peakPssBytes': 83 << 20, 'helperProcesses': 1})
        self.assertEqual(result['first']['helperProcesses'], [5])

    def test_a_build_without_kept_helpers_still_has_its_processes_checked(self):
        result, _ = waiting([diagnostics(reported=False)] * 2, processes=[[7], []])
        self.assertFalse(result['keptHelpersReported'])
        self.assertEqual(result['polls'], 2)

    def test_diagnostics_without_the_proton_entry_or_counts_are_refused(self):
        for value in ({}, {'storage': {}}, {'storage': {'proton-drive': {'keptHelpers': 0}}},
                      diagnostics(kept=True), diagnostics(kept=-1), diagnostics(active='0')):
            with self.subTest(value=value), self.assertRaises(wait.WaitError):
                wait.proton_counts(value)


class ProcessTests(unittest.TestCase):
    def test_finds_only_this_users_proton_helpers_by_executable(self):
        with tempfile.TemporaryDirectory() as directory:
            proc = Path(directory)
            for pid, target in [(11, '/usr/libexec/putgd/proton/putgd-proton-runtime'),
                                (12, '/tmp/.mount_putgd/usr/libexec/putgd/proton/putgd-proton-runtime (deleted)'),
                                (13, '/usr/bin/putgd'), (14, '/usr/bin/putgd-proton-runtime-other')]:
                (proc / str(pid)).mkdir()
                os.symlink(target, proc / str(pid) / 'exe')
            (proc / 'self').mkdir()
            self.assertEqual(wait.helper_processes(proc), [11, 12])
            self.assertEqual(wait.helper_processes(proc, uid=os.getuid() + 1), [])

    def test_sums_the_helpers_rss_and_pss_and_skips_one_that_has_exited(self):
        with tempfile.TemporaryDirectory() as directory:
            proc = Path(directory)
            for pid, rss, pss in [(21, 1000, 800), (22, 24, 12)]:
                (proc / str(pid)).mkdir()
                (proc / str(pid) / 'smaps_rollup').write_text(
                    f'00400000-7fff [rollup]\nRss:  {rss} kB\nPss:  {pss} kB\nPss_Anon:  5 kB\n')
            self.assertEqual(wait.helper_memory([21, 22, 23], proc),
                             {'rssBytes': 1024 * 1024, 'pssBytes': 812 * 1024})


class CommandTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.state = self.root / 'calls'
        self.cli = self.root / 'putgd-cli'
        # Reports one kept helper for the first two calls, then none; records its arguments.
        self.cli.write_text(f'''#!{sys.executable}
import json,sys
from pathlib import Path
state=Path({str(self.state)!r});calls=state.read_text().splitlines() if state.exists() else []
calls.append(json.dumps(sys.argv[1:]));state.write_text('\\n'.join(calls)+'\\n')
kept=1 if len(calls)<=2 else 0
print(json.dumps({{'ok':True,'result':{{'storage':{{'proton-drive':{{'activeHelpers':0,'keptHelpers':kept,'protocolVersion':1}}}}}}}}))
''')
        self.cli.chmod(0o700)

    def run_main(self, *arguments):
        with mock.patch.object(wait, 'helper_processes', return_value=[]), \
                mock.patch('sys.stdout'), mock.patch('sys.stderr'):
            return wait.main(['--cli', str(self.cli), '--interval', '.1', *arguments])

    def test_reads_the_residents_diagnostics_until_no_helper_is_kept(self):
        output = self.root / 'wait.json'
        self.assertEqual(self.run_main('--output', str(output)), 0)
        result = json.loads(output.read_text())
        self.assertTrue(result['passed'])
        self.assertEqual(result['polls'], 3)
        self.assertEqual([json.loads(line) for line in self.state.read_text().splitlines()],
                         [['diagnostics', '{}']] * 3)

    def test_fails_with_exit_two_and_the_message_when_the_helper_stays(self):
        output = self.root / 'wait.json'
        self.cli.write_text(self.cli.read_text().replace('kept=1 if len(calls)<=2 else 0', 'kept=1'))
        self.assertEqual(self.run_main('--timeout', '1', '--output', str(output)), 2)
        result = json.loads(output.read_text())
        self.assertFalse(result['passed'])
        self.assertIn('keptHelpers=1', result['error'])

    def test_a_failing_cli_stops_the_wait(self):
        self.cli.write_text(f'#!{sys.executable}\nimport json\nprint(json.dumps({{"ok":False,"error":{{"code":"x"}}}}))\nraise SystemExit(1)\n')
        output = self.root / 'wait.json'
        self.assertEqual(self.run_main('--output', str(output)), 2)
        self.assertIn('putgd-cli diagnostics failed', json.loads(output.read_text())['error'])

    def test_the_socket_must_belong_to_the_named_resident(self):
        path = str(self.root / 's.sock')
        if len(path.encode()) > 107:
            self.skipTest('temporary directory too long for a Unix socket')
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
            listener.bind(path)
            listener.listen()
            wait.verify_socket_owner(path, os.getpid())
            with self.assertRaisesRegex(wait.WaitError, 'session_socket_owner_mismatch'):
                wait.verify_socket_owner(path, os.getpid() + 1)


if __name__ == '__main__':
    unittest.main()
