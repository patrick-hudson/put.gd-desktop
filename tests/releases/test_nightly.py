"""Synthetic Git/GitHub protocol; no hosted builds or release mutations."""
import copy
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools/releases'))
import quiet_git  # noqa: F401  (disables git background maintenance, #99)
import nightly
import github_api
import release_tag

SHA = 'a' * 40
REPO = 'fixture/putgd'


class API:
    """Remote tags, refs and releases as one synthetic repository."""
    repository = REPO
    def __init__(self):
        self.downloaded = []
        self.after_release = None
        self.release_list = []
        self.assets = {}
        self.commit = SHA
        self.tags = {}
        self.created = []
    def json(self, path, **kwargs):
        if path.startswith('git/matching-refs/tags/'):
            prefix = unquote(path[len('git/matching-refs/tags/'):])
            return [[{'ref': 'refs/tags/' + name, 'object': {'type': 'commit', 'sha': sha}}
                     for name, sha in sorted(self.tags.items()) if name.startswith(prefix)]]
        if path.startswith('git/ref/tags/'):
            name = unquote(path[len('git/ref/tags/'):])
            if self.tags and name not in self.tags:
                raise subprocess.CalledProcessError(1, ['gh', 'api', path])
            return {'object': {'sha': self.tags.get(name, self.commit), 'type': 'commit'}}
        if path == 'git/refs' and kwargs.get('method') == 'POST':
            name = kwargs['data']['ref'][len('refs/tags/'):]
            self.tags[name] = kwargs['data']['sha']
            self.created.append(name)
            return {'ref': kwargs['data']['ref']}
        if path.startswith('releases/'):
            return self.after_release or self.release_list[0]
        if path.startswith('releases?'):
            return [self.release_list]
        raise AssertionError(path)
    def asset_bytes(self, asset_id):
        self.downloaded.append(asset_id)
        return self.assets[asset_id]


class Fixture(unittest.TestCase):
    """One clean full-history Git checkout whose HEAD, committed 2026-10-12 UTC, is 26.1012.1."""
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='pgnightly-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name) / 'source'
        self.root.mkdir()
        (self.root / 'CMakeLists.txt').write_text('project(putgd LANGUAGES CXX)\n')
        self.git('init', '-q')
        self.git('config', 'user.name', 'Synthetic fixture')
        self.git('config', 'user.email', 'fixture@example.invalid')
        self.git('add', '.')
        subprocess.run(['git', '-C', str(self.root), 'commit', '-qm', 'Fixture'], check=True,
                       env=dict(os.environ, GIT_AUTHOR_DATE='2026-10-12T03:04:05Z',
                                GIT_COMMITTER_DATE='2026-10-12T03:04:05Z'))
        self.sha = self.git('rev-parse', 'HEAD')
        self.api = API()
        self.api.commit = self.sha
        self.api.tags = {'unrelated': 'c' * 40}
        # The synthetic remote is local: fetching a created tag creates it here.
        fetch = subprocess.run
        def run(command, **kwargs):
            if command[:4] == ['git', '-C', str(self.root), 'fetch']:
                name = command[-1].split(':', 1)[1][len('refs/tags/'):]
                self.git('tag', '-f', name, self.api.tags[name])
                return subprocess.CompletedProcess(command, 0)
            return fetch(command, **kwargs)
        patcher = patch.object(subprocess, 'run', side_effect=run)
        patcher.start()
        self.addCleanup(patcher.stop)
    def git(self, *args):
        return subprocess.check_output(['git', '-C', str(self.root), *args], text=True).strip()


class NightlyPlan(Fixture):
    def tag(self):
        return 'v26.1012.1-nightly'


    def test_dirty_or_shallow_source_is_rejected(self):
        (self.root / 'untracked.txt').write_text('dirty\n')
        with self.assertRaisesRegex(ValueError, 'clean source'):
            nightly.prepare(self.root)


    def test_existing_tag_on_another_source_never_mutates(self):
        self.api.tags[self.tag()] = 'b' * 40
        with self.assertRaisesRegex(ValueError, 'another source'):
            nightly.plan(self.api, self.root, 'refs/heads/nightly')
        self.assertEqual(self.api.created, [])


    def test_a_version_older_than_an_existing_nightly_is_refused(self):
        # A rewritten committer date must not publish a nightly that sorts below the last one.
        self.api.tags['v26.1013.5-nightly'] = 'b' * 40
        with self.assertRaisesRegex(ValueError, 'would not sort after the existing nightly v26.1013.5-nightly'):
            nightly.plan(self.api, self.root, 'refs/heads/nightly')
        self.assertEqual(self.api.created, [])
        self.assertEqual(nightly.newest_nightly(self.api), 'v26.1013.5-nightly')

    def test_only_the_nightly_branch_publishes_nightlies(self):
        for ref in ('refs/heads/main', 'refs/heads/feature', 'refs/tags/v0.1.1'):
            with self.subTest(ref=ref), self.assertRaisesRegex(ValueError, 'nightly branch'):
                nightly.plan(self.api, self.root, ref)
        self.assertEqual(self.api.created, [])


class PlannedNightly(Fixture):
    """Push CI names its packages after the nightly the commit will become; the tag stays local."""
    tag = 'v26.1012.1-nightly'


    def test_a_manual_run_may_stamp_but_pull_requests_and_other_pushes_never(self):
        self.assertEqual(nightly.stamp(self.root, 'workflow_dispatch', 'refs/heads/topic')['tag'], self.tag)
        self.git('tag', '-d', self.tag)
        for event, ref in (('pull_request', 'refs/pull/1/merge'), ('push', 'refs/heads/main'),
                           ('schedule', 'refs/heads/nightly'), ('', '')):
            with self.subTest(event=event), self.assertRaisesRegex(ValueError, 'planned nightly name'):
                nightly.stamp(self.root, event, ref)
        self.assertEqual(self.git('tag', '--list', 'v*'), '')

    def test_a_same_named_tag_on_another_commit_is_refused_and_kept(self):
        (self.root / 'CMakeLists.txt').write_text('project(putgd LANGUAGES CXX C)\n')
        subprocess.run(['git', '-C', str(self.root), 'commit', '-qam', 'Second'], check=True,
                       env=dict(os.environ, GIT_AUTHOR_DATE='2026-10-12T04:04:05Z',
                                GIT_COMMITTER_DATE='2026-10-12T04:04:05Z'))
        self.git('tag', 'v26.1012.2-nightly', self.sha)
        with self.assertRaisesRegex(ValueError, 'another commit'):
            nightly.stamp(self.root, 'push', 'refs/heads/nightly')
        self.assertEqual(self.git('rev-parse', 'v26.1012.2-nightly^{commit}'), self.sha)


class StableRelease(Fixture):
    def cut(self):
        return release_tag.cut(self.api, self.root, 'refs/heads/main')


    def test_stable_tag_on_another_commit_is_never_moved(self):
        self.api.tags['v26.1012.1'] = 'b' * 40
        with self.assertRaisesRegex(ValueError, 'already identifies'):
            self.cut()
        self.assertEqual(self.api.created, [])

    def test_only_main_cuts_stable_releases(self):
        for ref in ('refs/heads/nightly', 'refs/pull/1/merge'):
            with self.subTest(ref=ref), self.assertRaisesRegex(ValueError, 'main only'):
                release_tag.cut(self.api, self.root, ref)
        self.assertEqual(self.api.created, [])


class PublicNightly(unittest.TestCase):
    def setUp(self):
        self.api = API()
        self.tag = 'v26.1012.2-nightly'
        self.release = {'tag': self.tag, 'version': self.tag[1:], 'channel': 'nightly', 'gitCommit': SHA}
        files = {name: name.encode() for name in nightly.public_inventory(self.tag) if name != 'SHA256SUMS'}
        files['release-builds.json'] = json.dumps({'release': self.release}).encode()
        files['SHA256SUMS'] = ''.join(hashlib.sha256(data).hexdigest() + '  ' + name + '\n'
                                    for name, data in sorted(files.items())).encode()
        self.api.release_list = [{'id': 66, 'tag_name': self.tag, 'draft': False, 'prerelease': True,
                                 'assets': [{'id': i + 1, 'name': name, 'size': len(data), 'state': 'uploaded'}
                                            for i, (name, data) in enumerate(files.items())]}]
        self.api.assets = {i + 1: data for i, data in enumerate(files.values())}


    def test_corrupt_incomplete_wrong_channel_or_source_cannot_skip(self):
        original = copy.deepcopy(self.api.release_list)
        for mode in ('missing', 'corrupt', 'channel', 'source', 'stable'):
            with self.subTest(mode=mode):
                self.api.release_list = copy.deepcopy(original)
                assets = self.api.release_list[0]['assets']
                saved = dict(self.api.assets)
                if mode == 'missing':
                    assets.pop()
                elif mode == 'corrupt':
                    self.api.assets[assets[0]['id']] = b'corrupt'
                elif mode == 'stable':
                    self.api.release_list[0]['prerelease'] = False
                else:
                    self.release['channel' if mode == 'channel' else 'gitCommit'] = 'stable' if mode == 'channel' else 'b' * 40
                with self.assertRaises(ValueError):
                    nightly.published_nightly(self.api, self.tag, self.release)
                self.api.assets = saved
                self.release.update(channel='nightly', gitCommit=SHA)


if __name__ == '__main__':
    unittest.main()
