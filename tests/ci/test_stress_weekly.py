"""Contracts for tools/ci/stress_weekly.py: SDK auto-provisioning, stale suite age, and status reporting.

All tests are offline and never call gh, ssh, or the real network.
"""
import fcntl
import http.client
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import urllib.error

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/ci'))
import stress_weekly  # noqa: E402


def make_fake_proc(root, uptime_seconds, processes, clk_tck=100):
    """Populate a fake /proc tree with uptime and per-pid comm, cmdline, and stat."""
    (root / 'uptime').write_text(f'{uptime_seconds:.2f} 0.00\n')
    for pid, comm, argv, age_seconds in processes:
        entry = root / str(pid)
        entry.mkdir()
        (entry / 'comm').write_text(comm + '\n')
        (entry / 'cmdline').write_bytes(b'\0'.join(part.encode() for part in argv) + b'\0')
        if age_seconds is not None:
            starttime = max(0, int((uptime_seconds - age_seconds) * clk_tck))
            # Fields 3..22 after '(comm)': state(3) .. itrealvalue(21) starttime(22)
            fields = ['S'] + ['0'] * 18 + [str(starttime)] + ['0'] * 5
            (entry / 'stat').write_text(f'{pid} ({comm}) ' + ' '.join(fields) + '\n')


class StaleSuites(unittest.TestCase):
    def test_processes_older_than_a_day_are_ignored_and_never_killed(self):
        uptime = 40 * 86400.0
        with tempfile.TemporaryDirectory(prefix='pgsw-proc-') as tmp:
            proc = Path(tmp)
            make_fake_proc(proc, uptime, [
                (101, 'ctest', ['ctest', '--preset', 'dev'], 3600),              # 1 h old -> active
                (102, 'ctest', ['ctest', '--preset', 'dev'], 86400),             # exactly 24 h -> active
                (103, 'ctest', ['ctest', '--preset', 'dev'], 86401),             # 24 h + 1 s -> stale
                (104, 'python3', ['python3', 'tools/ci/stress_suite.py'], 35 * 86400),  # 35 d -> stale
                (105, 'ctest', ['ctest'], None),                                 # missing stat -> conservative active
                (106, 'bash', ['bash'], 10),                                     # unrelated
            ])
            active, stale = stress_weekly.other_suites(own=set(), proc=proc, clk_tck=100)
            self.assertEqual([item['pid'] for item in active], [101, 102, 105])
            self.assertEqual([item['pid'] for item in stale], [103, 104])

    def test_stat_parser_handles_parentheses_and_spaces_in_comm(self):
        with tempfile.TemporaryDirectory(prefix='pgsw-stat-') as tmp:
            entry = Path(tmp)
            fields = ['S'] + ['0'] * 18 + ['1000'] + ['0'] * 3
            (entry / 'stat').write_text('42 (odd (proc) name) ' + ' '.join(fields) + '\n')
            age = stress_weekly.process_age(entry, uptime=100.0, clk_tck=100)
            self.assertAlmostEqual(age, 90.0)

    def test_wait_until_idle_ignores_stale_suite_without_killing(self):
        log_lines = []
        stale_entry = [{'pid': 3297143, 'uid': 1000, 'kind': 'ctest', 'ageSeconds': 42 * 86400.0}]
        with patch.object(stress_weekly, 'other_suites', return_value=([], stale_entry)), \
                patch.object(os, 'getloadavg', return_value=(0.5, 0.5, 0.5)), \
                patch.object(os, 'cpu_count', return_value=4), \
                patch.object(os, 'kill') as mock_kill, \
                patch.object(os, 'killpg') as mock_killpg:
            stress_weekly.wait_until_idle(log_lines.append, minutes=5, dry_run=False, poll=1)
        mock_kill.assert_not_called()
        mock_killpg.assert_not_called()
        self.assertTrue(any('ignoring stale suite process' in line and '3297143' in line for line in log_lines))


class SdkProvisioning(unittest.TestCase):
    def _make_tree(self, root, release='1.11.954'):
        tree = root / 'tree'
        (tree / 'cmake').mkdir(parents=True)
        (tree / 'cmake/dependency-lock.json').write_text(json.dumps({'awsSdk': {'release': release}}))
        (tree / 'tools/ci').mkdir(parents=True)
        return tree

    def test_cache_hit_reuses_sdk_without_reprovisioning(self):
        with tempfile.TemporaryDirectory(prefix='pgsw-sdk-') as tmp:
            root = Path(tmp)
            tree = self._make_tree(root)
            (tree / 'build/sdk/share/putgd-ci/aws-sdk-source-licenses').mkdir(parents=True)
            (tree / 'build/sdk/share/putgd-ci/aws-sdk-source-licenses/LICENSE').write_text('Apache-2.0\n')
            (tree / 'build/sdk-cache.json').write_text('{}\n')
            (tree / 'build/dev').mkdir(parents=True)
            (tree / 'build/dev/marker').write_text('keep')
            out = root / 'out'
            out.mkdir()
            logs = []

            class Done:
                returncode = 0
                stdout = 'SDK cache verify passed\n'
                stderr = ''

            with patch.object(stress_weekly, 'sdk_cache_key', return_value='putgd-sdk-v1-abc'), \
                    patch.object(stress_weekly.subprocess, 'run', return_value=Done()), \
                    patch.object(stress_weekly, 'run') as mock_run:
                err = stress_weekly.ensure_sdk(tree, root / 'state', 3, out, logs.append)
            self.assertIsNone(err)
            mock_run.assert_not_called()
            self.assertTrue((tree / 'build/dev/marker').is_file())

    def test_legacy_symlinks_are_unlinked_without_touching_targets_and_sdk_is_provisioned(self):
        with tempfile.TemporaryDirectory(prefix='pgsw-sdk-') as tmp:
            root = Path(tmp)
            tree = self._make_tree(root, release='1.11.954')
            shared = root / 'shared/build'
            (shared / 'sdk').mkdir(parents=True)
            (shared / 'sdk/keep.txt').write_text('shared sdk')
            (shared / 'dependencies').mkdir(parents=True)
            (shared / 'dependencies/keep.txt').write_text('shared deps')
            (tree / 'build').mkdir()
            (tree / 'build/sdk').symlink_to(shared / 'sdk')
            (tree / 'build/dependencies').symlink_to(shared / 'dependencies')
            (tree / 'build/dev').mkdir()
            (tree / 'build/dev/stale').write_text('old')
            out = root / 'out'
            out.mkdir()
            logs = []
            calls = []

            def fake_run(command, log, output=None, **options):
                calls.append((command, options.get('env', {}).get('PUTGD_SDK_JOBS')))
                if any('provision-linux-sdk.sh' in str(part) for part in command):
                    (tree / 'build/sdk/share/putgd-ci/aws-sdk-source-licenses').mkdir(parents=True)
                    (tree / 'build/sdk/share/putgd-ci/aws-sdk-source-licenses/LICENSE').write_text('Apache-2.0\n')
                    (tree / 'build/aws/obj').mkdir(parents=True)
                    (tree / 'build/dependencies/aws-sdk-cpp').mkdir(parents=True)
                elif any('sdk_cache.py' in str(part) for part in command):
                    (tree / 'build/sdk-cache.json').write_text('{"key": "putgd-sdk-v1-new"}\n')
                return 0

            with patch.object(stress_weekly, 'sdk_cache_key', return_value='putgd-sdk-v1-new'), \
                    patch.object(stress_weekly, 'ensure_disk') as mock_disk, \
                    patch.object(stress_weekly, 'run', side_effect=fake_run):
                err = stress_weekly.ensure_sdk(tree, root / 'state', 3, out, logs.append)

            self.assertIsNone(err)
            mock_disk.assert_called_once_with(tree, root / 'state', logs.append, False, extra=stress_weekly.SDK_BUILD)
            # Legacy symlink targets must remain untouched.
            self.assertEqual((shared / 'sdk/keep.txt').read_text(), 'shared sdk')
            self.assertEqual((shared / 'dependencies/keep.txt').read_text(), 'shared deps')
            # Stale build/dev and intermediate build/aws, build/dependencies are gone; new sdk is sealed.
            self.assertFalse((tree / 'build/dev').exists())
            self.assertFalse((tree / 'build/aws').exists())
            self.assertFalse((tree / 'build/dependencies').exists())
            self.assertFalse((tree / 'build/sdk').is_symlink())
            self.assertTrue((tree / 'build/sdk-cache.json').is_file())
            self.assertEqual(len(calls), 2)
            self.assertIn('provision-linux-sdk.sh', str(calls[0][0]))
            self.assertEqual(calls[0][1], '3')
            self.assertIn('seal', calls[1][0])

    def test_provisioning_failure_cleans_intermediate_dirs_and_reports_error(self):
        with tempfile.TemporaryDirectory(prefix='pgsw-sdk-') as tmp:
            root = Path(tmp)
            tree = self._make_tree(root, release='1.11.954')
            out = root / 'out'
            out.mkdir()
            logs = []

            def fail_provision(command, log, output=None, **options):
                (tree / 'build/aws').mkdir(parents=True, exist_ok=True)
                (tree / 'build/dependencies/aws-sdk-cpp').mkdir(parents=True, exist_ok=True)
                return 1

            with patch.object(stress_weekly, 'sdk_cache_key', return_value='putgd-sdk-v1-new'), \
                    patch.object(stress_weekly, 'ensure_disk'), \
                    patch.object(stress_weekly, 'run', side_effect=fail_provision):
                err = stress_weekly.ensure_sdk(tree, root / 'state', 2, out, logs.append)

            self.assertEqual(err, 'AWS SDK 1.11.954 provisioning failed')
            self.assertFalse((tree / 'build/aws').exists())
            self.assertFalse((tree / 'build/dependencies').exists())
            self.assertFalse((tree / 'build/sdk-cache.json').exists())


class StatusReporting(unittest.TestCase):
    def _token_file(self, root, value='test-token-value', mode=0o600):
        path = root / 'github-token'
        path.write_text(value + '\n')
        path.chmod(mode)
        return path

    def test_post_issue_comment_posts_without_real_network(self):
        seen = {}

        class FakeResponse(io.BytesIO):
            def __enter__(self):
                return self

            def __exit__(self, *exc):
                return False

        def fake_urlopen(request, timeout=None):
            seen['url'] = request.full_url
            seen['method'] = request.get_method()
            seen['auth'] = request.get_header('Authorization')
            seen['body'] = json.loads(request.data.decode())
            seen['timeout'] = timeout
            return FakeResponse(json.dumps({'html_url': 'https://example.invalid/issues/1003#issuecomment-1'}).encode())

        with patch.object(stress_weekly.urllib.request, 'urlopen', side_effect=fake_urlopen):
            res = stress_weekly.post_issue_comment(
                'putgd/put.gd-desktop', 1003, 'hello', 'tok-123', api_url='https://api.example.invalid')
        self.assertEqual(seen['method'], 'POST')
        self.assertEqual(seen['url'], 'https://api.example.invalid/repos/putgd/put.gd-desktop/issues/1003/comments')
        self.assertEqual(seen['auth'], 'Bearer tok-123')
        self.assertEqual(seen['body'], {'body': 'hello'})
        self.assertEqual(res['html_url'], 'https://example.invalid/issues/1003#issuecomment-1')

    def test_report_problem_catches_http_exception_without_breaking_cleanup(self):
        with tempfile.TemporaryDirectory(prefix='pgsw-http-') as tmp:
            root = Path(tmp)
            token_file = self._token_file(root, 'secret-http-tok')
            status = {'status': 'skipped', 'host': 'k72', 'ref': 'nightly', 'reason': 'busy'}
            logs = []

            def broken_http(*args):
                raise http.client.BadStatusLine('bad secret-http-tok')

            outcome = stress_weekly.report_problem(
                status, token_file, 'putgd/put.gd-desktop', 1003, logs.append, poster=broken_http)
            self.assertTrue(outcome.startswith('failed: '))
            self.assertNotIn('secret-http-tok', outcome)
            self.assertTrue(all('secret-http-tok' not in line for line in logs))

    def test_format_problem_comment_strips_private_details_and_caps_reason(self):
        marker = 'synthetic-' + 'marker-val'
        status = {
            'status': 'build-failed',
            'host': 'lab-box-72.lan',
            'ref': 'nightly',
            'commit': 'abcdef1234567890',
            'results': '/home/alice/work/flake-stress/weekly-2026-12-27',
            'reason': ('failed on lab-box-72.lan at /home/alice/work/put.gd-stress/build '
                       f'from 192.168.68.72 for alice with {marker}'),
        }
        with patch.object(stress_weekly.socket, 'gethostname', return_value='lab-box-72.lan'), \
                patch.dict(os.environ, {'USER': 'alice', 'LOGNAME': 'alice'}):
            body = stress_weekly.format_problem_comment(
                status, token=marker, home=Path('/home/alice'), host='lab-box-72.lan', user='alice')
        first_line = body.splitlines()[0]
        self.assertTrue(first_line.startswith("The weekly stress test didn't finish: "))
        for forbidden in ('lab-box-72', 'alice', '/home/alice', 'flake-stress', '192.168.68.72', marker):
            self.assertNotIn(forbidden, body)
        self.assertIn('2026-12-27', body)
        self.assertIn('`build-failed`', body)
        self.assertIn('`abcdef123456`', body)
        self.assertIn('the log is on the machine.', body)

        # Held desktop lock / quiet lease uses fixed public phrase, never another session's owner/purpose.
        lease_status = {
            'status': 'skipped',
            'host': 'lab-box-72.lan',
            'results': '/home/alice/work/flake-stress/weekly-2026-12-27',
            'reason': 'other-worker (sess-999) holds this host quiet lease for "f44 GNOME check"',
            'publicReason': 'the quiet lease was held',
        }
        with patch.object(stress_weekly.socket, 'gethostname', return_value='lab-box-72.lan'), \
                patch.dict(os.environ, {'USER': 'alice', 'LOGNAME': 'alice'}):
            lease_body = stress_weekly.format_problem_comment(lease_status, home=Path('/home/alice'), user='alice')
        self.assertTrue(lease_body.startswith("The weekly stress test didn't finish: the quiet lease was held\n"))
        for forbidden in ('other-worker', 'sess-999', 'f44', 'GNOME'):
            self.assertNotIn(forbidden, lease_body)

        # Long reasons are capped at MAX_REASON_CHARS.
        long_reason = 'x' * 300
        capped = stress_weekly.sanitize_reason(long_reason)
        self.assertLessEqual(len(capped), stress_weekly.MAX_REASON_CHARS)
        self.assertTrue(capped.endswith('...'))

    def test_report_problem_scrubs_token_and_handles_missing_or_disabled(self):
        with tempfile.TemporaryDirectory(prefix='pgsw-rep-') as tmp:
            root = Path(tmp)
            token_file = self._token_file(root, 'secret-tok-xyz')
            status = {'status': 'build-failed', 'host': 'k72-box', 'ref': 'nightly',
                      'commit': 'abcdef1234567890', 'results': '/home/alice/work/flake-stress/weekly-2026-12-27',
                      'reason': 'boom with secret-tok-xyz at /home/alice/work/put.gd-stress on k72-box'}
            posted = []
            logs = []

            def fake_poster(repo, number, body, token):
                posted.append((repo, number, body, token))
                return {'html_url': f'https://example.invalid/{repo}/issues/{number}#comment-1'}

            outcome = stress_weekly.report_problem(
                status, token_file, 'putgd/put.gd-desktop', 1003, logs.append, poster=fake_poster)
            self.assertTrue(outcome.startswith('commented: '))
            self.assertEqual(len(posted), 1)
            self.assertEqual(posted[0][1], 1003)
            self.assertTrue(posted[0][2].startswith("The weekly stress test didn't finish: "))
            for forbidden in ('secret-tok-xyz', 'k72-box', '/home/alice', 'flake-stress'):
                self.assertNotIn(forbidden, posted[0][2])
            self.assertIn('[token]', posted[0][2])
            self.assertIn('the log is on the machine.', posted[0][2])

            # Error path also scrubs token.
            logs.clear()
            def failing_poster(*args):
                raise urllib.error.URLError('bad secret-tok-xyz')
            err_outcome = stress_weekly.report_problem(
                status, token_file, 'putgd/put.gd-desktop', 1003, logs.append, poster=failing_poster)
            self.assertTrue(err_outcome.startswith('failed: '))
            self.assertNotIn('secret-tok-xyz', err_outcome)
            self.assertTrue(all('secret-tok-xyz' not in line for line in logs))

            # Missing token and disabled issue number do not call poster.
            self.assertTrue(stress_weekly.report_problem(
                status, root / 'missing', 'putgd/put.gd-desktop', 1003, logs.append, poster=failing_poster).startswith('skipped:'))
            self.assertEqual(stress_weekly.report_problem(
                status, token_file, 'putgd/put.gd-desktop', 0, logs.append, poster=failing_poster), 'disabled')

    def test_weekly_run_reports_skipped_and_build_failed_but_not_completed(self):
        with tempfile.TemporaryDirectory(prefix='pgsw-run-') as tmp:
            root = Path(tmp)
            token_file = self._token_file(root)
            args = stress_weekly.parse([
                '--tree', str(root / 'tree'),
                '--results', str(root / 'results'),
                '--state-dir', str(root / 'state'),
                '--lock-dir', str(root / 'locks'),
                '--token-file', str(token_file),
            ])
            self.assertEqual(args.status_issue, 1003)
            (root / 'state').mkdir()

            def run_once():
                log = stress_weekly.Log()
                try:
                    return stress_weekly.weekly_run(args, log)
                finally:
                    log.close()

            # 1. Skipped week -> one status report comment, exit 0.
            reports = []
            def capture_report(status, *a, **kw):
                reports.append(dict(status))
                return 'commented: #1003'

            with patch.object(stress_weekly, 'check_desktop_lock', side_effect=stress_weekly.Skip('quiet lease held')), \
                    patch.object(stress_weekly, 'report_problem', side_effect=capture_report):
                code = run_once()
            self.assertEqual(code, 0)
            self.assertEqual(len(reports), 1)
            self.assertEqual(reports[0]['status'], 'skipped')
            self.assertEqual(reports[0]['reason'], 'quiet lease held')

            # 2. Build-failed week -> one status report comment, exit 1.
            reports.clear()
            def fail_sdk(tree, state_dir, jobs, out, log):
                (out / 'build.log').write_text('CMake Error: AWSSDK missing\n')
                return 'AWS SDK 1.11.954 provisioning failed'

            with patch.object(stress_weekly, 'check_desktop_lock'), \
                    patch.object(stress_weekly, 'wait_until_idle'), \
                    patch.object(stress_weekly, 'update_tree', return_value='deadbeef1234'), \
                    patch.object(stress_weekly, 'ensure_disk'), \
                    patch.object(stress_weekly, 'ensure_sdk', side_effect=fail_sdk), \
                    patch.object(stress_weekly, 'report_problem', side_effect=capture_report):
                code = run_once()
            self.assertEqual(code, 1)
            self.assertEqual(len(reports), 1)
            self.assertEqual(reports[0]['status'], 'build-failed')
            self.assertEqual(reports[0]['reason'], 'AWS SDK 1.11.954 provisioning failed')

            # 3. Completed week -> no status report comment, exit 0.
            reports.clear()
            (root / 'tree/build/dev').mkdir(parents=True)
            def fake_run(command, log, output=None, **options):
                if '--out' in command:
                    out_dir = Path(command[command.index('--out') + 1])
                    (out_dir / 'ledger.json').write_text('{"schemaVersion": 1, "source": {"kind": "stress"}, "tests": {}}\n')
                return 0

            with patch.object(stress_weekly, 'check_desktop_lock'), \
                    patch.object(stress_weekly, 'wait_until_idle'), \
                    patch.object(stress_weekly, 'update_tree', return_value='deadbeef1234'), \
                    patch.object(stress_weekly, 'ensure_disk'), \
                    patch.object(stress_weekly, 'ensure_sdk', return_value=None), \
                    patch.object(stress_weekly, 'run', side_effect=fake_run), \
                    patch.object(stress_weekly, 'update_tracker', return_value='updated'), \
                    patch.object(stress_weekly, 'report_problem', side_effect=capture_report):
                code = run_once()
            self.assertEqual(code, 0)
            self.assertEqual(reports, [])

    def test_lock_contention_reports_only_on_real_runs(self):
        with tempfile.TemporaryDirectory(prefix='pgsw-lock-') as tmp:
            root = Path(tmp)
            state = root / 'state'
            state.mkdir()
            lock_path = state / 'weekly.lock'
            with lock_path.open('a') as held:
                fcntl.flock(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
                reports = []
                with patch.object(stress_weekly, 'report_problem', side_effect=lambda s, *a, **kw: reports.append(s) or 'ok'):
                    self.assertEqual(stress_weekly.main(['--dry-run', '--state-dir', str(state)]), 0)
                    self.assertEqual(reports, [])
                    self.assertEqual(stress_weekly.main(['--state-dir', str(state)]), 0)
                    self.assertEqual(len(reports), 1)
                    self.assertEqual(reports[0]['status'], 'skipped')
                    self.assertIn('weekly.lock', reports[0]['reason'])


if __name__ == '__main__':
    unittest.main()
