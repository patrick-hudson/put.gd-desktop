"""Tier 1's two-minute recording on a builder's own desktop: how it is started and what its result may claim."""
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import nightly_desktops, nightly_own_desktop as own
from tools.lab.map_suite import guard
from tools.lab.map_suite.round import MACHINES

TAG = 'v26.1224.1-nightly'


class Reading(unittest.TestCase):
    def read(self, *lines, result=None):
        with tempfile.TemporaryDirectory() as run:
            if result:
                (Path(run)/'results.json').write_text(json.dumps({'results': [dict(result, recipe=own.RECIPE)]}))
            found = own.reading('\n'.join([run, *lines]))
            self.assertEqual(found['run'], run)
            return found['status'], found['assertion']

    def test_only_the_checks_own_verdict_is_green_or_red(self):
        for result, status in (('passed', 'green'), ('failed', 'red'), ('couldnt-run', 'not_run')):
            self.assertEqual(self.read('  1/1 ...', result=dict(result=result, reason='why')), (status, 'why'))

    def test_a_run_without_a_result_says_why(self):
        self.assertEqual(self.read(json.dumps(dict(result='couldnt-run', reason='the desktop is in use'))), ('not_run', 'the desktop is in use'))
        self.assertEqual(self.read(json.dumps(dict(reason='the desktop is in use: k72 is already locked by map-suite'))),
                         ('not_run', 'the desktop is in use: this machine is already locked by map-suite'))
        self.assertEqual(self.read('stopped with 1 recipes left: the load is 9'), ('not_run', 'stopped with 1 recipes left: the load is 9'))
        self.assertEqual(self.read('stopped; carry on with --resume'), ('not_run', 'it was stopped before it ended'))
        self.assertEqual(self.read(), ('not_run', 'the check ended without a result'))
        self.assertEqual(own.reading('')['status'], 'not_run')
        self.assertEqual(own.reading('{"result": "couldnt-run", "reason": "nothing to run"}')['assertion'], 'nothing to run')

    def test_a_private_reason_stays_in_the_run_folder(self):
        self.assertEqual(self.read(result=dict(result='failed', reason='saw /home/somebody/secret.png')),
                         ('red', 'the reason looks private; it is in the run folder'))


class Starting(unittest.TestCase):
    def start(self, host, nice, result=None):
        """The command, its environment and what was written. RESULT is raised when it is an error."""
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(own.os, 'getpriority', return_value=nice), \
                mock.patch.object(own, 'BASE', Path(tmp)/'base'), mock.patch.object(own.signal, 'signal'), mock.patch.object(own.os, 'dup2'), \
                mock.patch.object(own, 'nixos_tools', side_effect=lambda environment, _: dict(environment, PATH='/tools/bin')), \
                mock.patch.object(own, 'finish', side_effect=[result or '']) as finish, mock.patch('builtins.print'), \
                mock.patch('traceback.print_exc'):
            for old in ('v26.1222.1-nightly', 'v26.1223.1-nightly', TAG):
                (Path(tmp)/'base/builds'/old).mkdir(parents=True)
                os.utime(Path(tmp)/'base/builds'/old, (int(old[4:8]),)*2)
            written = Path(tmp)/'new/own-desktop.json'
            own.main([TAG, host, '/somewhere/catalog', str(written)])
            self.assertEqual({p.name for p in (Path(tmp)/'base/builds').iterdir()}, {'v26.1223.1-nightly', TAG})
            command, environment, seconds, _stop = finish.call_args.args
            self.assertLess(seconds+30+own.GRACE+10, nightly_desktops.OWN_DESKTOP_TIMEOUT)   # with the stop and the last look
            return command, environment, json.loads(written.read_text())

    def test_every_builder_runs_the_one_check_of_the_appimage_once(self):
        for host in nightly_desktops.HOSTS:
            command, environment, _ = self.start(host, 0)
            self.assertEqual(command[2:6], ['run', TAG, '--desktop', MACHINES[host]])
            self.assertEqual(command[command.index('--recipes')+1], 'recording_long.whole_monitor')
            self.assertEqual(command[command.index('--package')+1], 'appimage')
            self.assertEqual(command[command.index('--catalog')+1], '/somewhere/catalog')
            self.assertEqual(environment[guard.TIER1_VARIABLE], '1')
            self.assertEqual(environment['PUTGD_MAP_SUITE_BASE'], str(own.BASE))
            self.assertEqual(environment['PATH'] == '/tools/bin', host == 'nixos66')

    def test_under_nice_the_user_manager_starts_it_so_that_putgd_is_not(self):
        command, _, _ = self.start('d69', 10)
        self.assertEqual(command[:2], ['systemd-run', '--user'])
        self.assertNotIn('nice', ' '.join(command).lower())
        self.assertIn(guard.TIER1_VARIABLE+'=1', command)
        self.assertIn('PUTGD_MAP_SUITE_BASE='+str(own.BASE), command)
        service = (own.ROOT/'tools/lab/putgd-map-round.service').read_text()
        self.assertIn('UnsetEnvironment='+own.SESSION+'\n', service)
        self.assertIn('UnsetEnvironment='+own.SESSION, command)

    def test_what_keeps_it_from_starting_is_not_a_failure_of_putgd(self):
        found = self.start('k72', 0, OSError('no such program'))[2]
        self.assertEqual((found['status'], found['assertion']), ('not_run', 'the check could not be started: OSError'))

    def test_a_check_that_takes_too_long_is_stopped_and_gives_the_desktop_back(self):
        program = ('import signal, sys, time\n'
                   'signal.signal(signal.SIGTERM, lambda *_: (print("given back", flush=True), sys.exit(75)))\n'
                   'print("ready", flush=True)\n'
                   'time.sleep(60)\n')
        output = own.finish([sys.executable, '-c', program], dict(os.environ), 3, own.subprocess.Popen.terminate)
        self.assertEqual(output.split('\n')[:2], ['ready', 'given back'])


if __name__ == '__main__':
    unittest.main()
