"""The daily Imgur canary: honest reasons, one tracking issue, no link kept, no check answered."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import imgur_canary as canary  # noqa: E402

LINK = 'https://i.imgur.com/AbCd123.png'
PASSED = dict(ok=True, result=dict(uploaded=True, link=LINK, linkStatus=200, linkIsImage=True, imageDeleted=True,
                                   albumDeleted=True, linkAfterDelete='missing', browser=dict(kind='firefox', snap='')))


def failed(code, message='', **result):
    return dict(ok=False, error=dict(code=code, message=message, details={'httpStatus': 429, 'deletehash': 'k'}),
                uncertain=False, result=result)


class Verdict(unittest.TestCase):
    def test_a_pass_needs_every_check_and_keeps_no_link(self):
        passed, category, _, checks = canary.verdict(PASSED, False, True)
        self.assertTrue(passed)
        self.assertIsNone(category)
        self.assertNotIn(LINK, json.dumps(checks))
        for key, value in (('linkIsImage', False), ('albumDeleted', False), ('linkAfterDelete', 'own')):
            answer = json.loads(json.dumps(PASSED))
            answer['result'][key] = value
            self.assertEqual(canary.verdict(answer, False, True)[:2], (False, 'other'), key)

    def test_each_failure_has_its_own_reason(self):
        cases = [(failed('imgur_layout_changed'), False, True, 'page_changed'),
                 (failed('imgur_challenge'), False, True, 'challenge'),
                 (failed('imgur_browser_failed'), True, True, 'challenge'),
                 (failed('imgur_rate_limited'), False, True, 'rate_limited'),
                 (failed('imgur_unreachable'), False, True, 'network'),
                 (failed('imgur_browser_timeout'), False, False, 'network'),
                 (failed('imgur_browser_timeout'), False, True, 'browser'),
                 (failed('imgur_upload_refused'), False, True, 'refused'),
                 (failed('imgur_outcome_unknown', 'Test delete unconfirmed: '+LINK, uploaded=True), False, True,
                  'left_behind'),
                 (failed('imgur_layout_changed', uploaded=True, linkAfterDelete='own'), False, True, 'left_behind'),
                 (failed('surprise'), False, True, 'other')]
        for answer, visible, network, category in cases:
            with self.subTest(code=answer['error']['code'], visible=visible, network=network):
                passed, got, reason, checks = canary.verdict(answer, visible, network)
                self.assertFalse(passed)
                self.assertEqual(got, category)
                self.assertTrue(reason.startswith(canary.CATEGORIES[category]))
                self.assertNotIn('imgur.com/', reason)
                self.assertNotIn('deletehash', json.dumps(checks))


class GreyDays(unittest.TestCase):
    def test_a_check_or_rate_limit_is_reported_on_the_second_day_running(self):
        def run(category, day, passed=False, forced=None):
            return dict(passed=passed, category=category, forced=forced, finishedAt='2026-12-%02dT15:20:30Z' % day)
        for category in canary.GREY:
            self.assertTrue(canary.grey_day(run(category, 10), None))
            self.assertTrue(canary.grey_day(run(category, 10), run(None, 9, passed=True)))
            self.assertTrue(canary.grey_day(run(category, 10), run('page_changed', 9)))
            # The same day again (a manual rerun) is still the first day.
            self.assertTrue(canary.grey_day(run(category, 10), run(category, 10)))
            for other in canary.GREY:
                self.assertFalse(canary.grey_day(run(category, 10), run(other, 9)))
            self.assertFalse(canary.grey_day(run(category, 10, forced='page-changed'), None))
        for category in set(canary.CATEGORIES) - set(canary.GREY):
            self.assertFalse(canary.grey_day(run(category, 10), None))
        self.assertFalse(canary.grey_day(run(None, 10, passed=True), None))


class Report(unittest.TestCase):
    class GitHub:
        repo = 'owner/repo'

        def __init__(self, issues):
            self.listed, self.calls = issues, []

        def issues(self):
            return self.listed

        def issue(self, title, body, existing=None):
            self.calls.append(('issue', title, body, existing and existing['number']))
            return dict(html_url='https://github.test/issue/9', number=9)

        def api(self, path, method='GET', body=None):
            self.calls.append((method, path, body))
            return dict(html_url='https://github.test/comment')

    def record(self, passed, category='page_changed'):
        return dict(passed=passed, category=None if passed else category, reason='why', checks={'errorCode': 'x'},
                    release='v26.1209.8531-nightly', gitCommit='a'*40, finishedAt='2026-12-10T15:20:00Z',
                    finishedAtCentral='2026-12-10 09:20 CST')

    def test_failures_open_once_then_comment_and_a_pass_closes(self):
        github = self.GitHub([])
        canary.report(github, self.record(False), forced=None)
        kind, title, body, existing = github.calls[0]
        self.assertEqual((kind, title, existing), ('issue', canary.ISSUE_TITLE, None))
        self.assertTrue(body.startswith(canary.HEADER))
        self.assertIn('`page_changed`', body)
        # Reopened, not duplicated, when the issue was closed by a pass.
        github = self.GitHub([dict(title=canary.ISSUE_TITLE, number=5, state='closed')])
        canary.report(github, self.record(False, 'challenge'), forced=None)
        self.assertEqual(github.calls[0][3], 5)
        self.assertIn('never answers', github.calls[0][2])
        github = self.GitHub([dict(title=canary.ISSUE_TITLE, number=5, state='open')])
        canary.report(github, self.record(False), forced='page-changed')
        method, path, body = github.calls[0]
        self.assertEqual((method, path), ('POST', 'repos/owner/repo/issues/5/comments'))
        self.assertTrue(body['body'].startswith(canary.HEADER))
        self.assertIn('--force-failure page-changed', body['body'])
        canary.report(github, self.record(True), forced=None)
        self.assertEqual(github.calls[-1], ('PATCH', 'repos/owner/repo/issues/5', dict(state='closed')))
        # A run that never got a worker still raises the alarm, with no release named.
        unprepared = dict(self.record(False, 'canary'), release=None, gitCommit='')
        github = self.GitHub([])
        canary.report(github, unprepared, forced=None)
        self.assertIn('`not identified`', github.calls[0][2])
        quiet = self.GitHub([dict(title=canary.ISSUE_TITLE, number=5, state='closed')])
        self.assertIsNone(canary.report(quiet, self.record(True), forced=None))
        self.assertEqual(quiet.calls, [])


class Run(unittest.TestCase):
    def test_a_run_that_never_gets_a_worker_is_reported(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            config = folder/'config.json'
            config.write_text(json.dumps(dict(repository='owner/repo')))
            config.chmod(0o600)
            reports = []
            def refuse(*args, **kwargs):
                raise canary.CanaryError('canary', 'the Debian 13 package has no putgd-imgur-worker')
            with patch.object(canary.nd, 'GitHub'), patch.object(canary, 'release_worker', side_effect=refuse), \
                    patch.object(canary, 'report', side_effect=lambda github, record, forced: reports.append(record)):
                code = canary.main(['--state', str(folder/'state'), '--config', str(config)])
            self.assertEqual(code, 1)
            self.assertEqual([(r['category'], r['release']) for r in reports], [('canary', None)])


class Processes(unittest.TestCase):
    def test_the_browser_wrapper_starts_only_headless(self):
        with tempfile.TemporaryDirectory() as folder:
            run = Path(folder)
            os.chmod(run, 0o700)
            browser = run/'real-firefox'
            browser.write_text('#!/bin/sh\necho started "$@"\n')
            browser.chmod(0o700)
            program, marker = canary.wrapper(run, browser)
            self.assertEqual(program.name, 'firefox')
            headless = subprocess.run([program, '--profile', 'p', '--headless', 'about:blank'], capture_output=True, text=True)
            self.assertEqual((headless.returncode, headless.stdout.strip()), (0, 'started --profile p --headless about:blank'))
            self.assertFalse(marker.exists())
            visible = subprocess.run([program, '--profile', 'p', 'about:blank'], capture_output=True, text=True)
            self.assertEqual((visible.returncode, visible.stdout), (3, ''))
            self.assertTrue(marker.exists())

    def test_the_worker_exchange_acknowledges_checkpoints_and_keeps_stdin_open(self):
        with tempfile.TemporaryDirectory() as folder:
            worker = Path(folder)/'worker'
            worker.write_text('#!/usr/bin/env python3\nimport json,sys\n'
                              'request=json.loads(sys.stdin.readline())\n'
                              'print(json.dumps({"event":"checkpoint","journal":{}}),flush=True)\n'
                              'ack=json.loads(sys.stdin.readline())\n'
                              'print(json.dumps({"ok":True,"result":{"method":request["method"],"ack":ack}}),flush=True)\n')
            worker.chmod(0o700)
            with open(Path(folder)/'log', 'wb') as log:
                final, events = canary.run_worker(worker, dict(schemaVersion=1, method='testUpload'), log, seconds=30)
            self.assertEqual(final['result'], dict(method='testUpload', ack=dict(ack=True)))
            self.assertEqual(events, ['checkpoint'])


if __name__ == '__main__':
    unittest.main()
