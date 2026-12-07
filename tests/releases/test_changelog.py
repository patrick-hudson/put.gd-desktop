"""Release notes list the pull requests merged since the previous release (#188)."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools/releases'))
import quiet_git  # noqa: F401  (disables git background maintenance, #99)
import changelog
import publish

ENV = dict(os.environ, GIT_AUTHOR_NAME='Fixture', GIT_AUTHOR_EMAIL='fixture@example.invalid',
           GIT_COMMITTER_NAME='Fixture', GIT_COMMITTER_EMAIL='fixture@example.invalid')
REPO = 'fixture/putgd'
URL = 'https://github.com/' + REPO

# The lookup the generator would get from GitHub: labels and closing issues.
METADATA = {
    3: {'labels': [], 'closes': [11]},
    4: {'labels': ['bug'], 'closes': [12, 13]},
    5: {'labels': [], 'closes': []},
    6: {'labels': [], 'closes': []},
    7: {'labels': [], 'closes': [14]},
    8: {'labels': [], 'closes': []},
    10: {'labels': [], 'closes': []},
    20: {'labels': [], 'closes': []},
}

NIGHTLY = f"""## What's changed

### Fixes

- Upload the clipboard again ([#4]({URL}/pull/4)), closes [#12]({URL}/issues/12), [#13]({URL}/issues/13)

### Recording

- Keep the bar on its screen ([#5]({URL}/pull/5))

### Uploads

- Abort retired multipart uploads ([#7]({URL}/pull/7)), closes [#14]({URL}/issues/14)

### Lab

- Add the m74 Cinnamon server ([#6]({URL}/pull/6))

### Tests and CI

- Complete overlapping uploads by name ([#8]({URL}/pull/8))

## Downloads and sources

Full comparison: {URL}/compare/v0.1.1-nightly.4...v0.1.1-nightly.12
"""


class Changelog(unittest.TestCase):
    """A fixture history: nightly with numbered PR merges, promoted once to main.

        v0.1.0 (stable, main)
          #2 docs, #3 feat          -> v0.1.1-nightly.4
          #4 fix, #5 recording, #6 lab, #7 s3, #8 test -> v0.1.1-nightly.12
        #10 release promotion (nightly -> main) -> v0.1.1-rc.1
        #20 docs on nightly after the candidate
    """

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='pgchangelog-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.git('init', '-q', '-b', 'main')
        self.commit('base')
        self.git('tag', 'v0.1.0')
        self.git('tag', 'v0.1.0-dev.1.20261001000000+gabcdef123456')  # not a release grammar tag
        self.git('checkout', '-q', '-b', 'nightly')
        self.pull(2, 'docs: explain the release flow')
        self.pull(3, 'feat: reorder destinations in Settings (#11)')
        self.git('tag', 'v0.1.1-nightly.4')
        self.pull(4, 'fix: upload the clipboard again (#12, #13)')
        self.pull(5, 'Recording: keep the bar on its screen')
        self.pull(6, 'lab: add the m74 Cinnamon server')
        self.pull(7, 'feat(s3): abort retired multipart uploads (#14)')
        self.pull(8, 'test(operations): complete overlapping uploads by name')
        self.git('tag', 'v0.1.1-nightly.12')
        self.git('checkout', '-q', 'main')
        self.merge(10, 'nightly', 'release: v0.1.1', 'nightly')
        self.git('tag', 'v0.1.1-rc.1')
        self.git('checkout', '-q', 'nightly')
        self.pull(20, 'docs: candidate notes')
        self.git('tag', 'v0.1.1-nightly.15')

    def git(self, *args):
        return subprocess.check_output(['git', '-C', str(self.root), *args], text=True, env=ENV).strip()

    def commit(self, message, path='history.txt'):
        with (self.root / path).open('a') as stream:
            stream.write(message + '\n')
        self.git('add', path)
        self.git('commit', '-qm', message)

    def merge(self, number, branch, title, head=None):
        self.git('merge', '-q', '--no-ff', branch, '-m', f'Merge pull request #{number} from fixture/{head or branch}',
                 '-m', title)

    def pull(self, number, title):
        branch = f'claude/change-{number}'
        self.git('checkout', '-q', '-b', branch)
        self.commit(title)
        self.git('checkout', '-q', 'nightly')
        self.merge(number, branch, title)

    def squash(self, number, title, path='history.txt'):
        self.commit(f'{title} (#{number})', path=path)

    def section(self, tag, metadata=METADATA):
        seen = []

        def lookup(repository, numbers):
            seen.append((repository, numbers))
            return {number: metadata[number] for number in numbers if number in metadata}
        text = changelog.section(self.root, tag, REPO, lookup=lookup)
        self.assertEqual([repository for repository, _ in seen], [REPO])
        return text, seen[0][1]

    def test_nightly_lists_pull_requests_since_the_previous_nightly(self):
        text, looked_up = self.section('v0.1.1-nightly.12')
        self.assertEqual(looked_up, [4, 5, 6, 7, 8])
        self.assertEqual(text, NIGHTLY)
        # Deterministic: the same history and lookup give the same bytes.
        self.assertEqual(self.section('v0.1.1-nightly.12')[0], text)

    def test_candidate_lists_everything_since_the_previous_stable_and_folds_noise(self):
        text, looked_up = self.section('v0.1.1-rc.1')
        # The promotion pull request (#10, head nightly) is plumbing, not a change.
        self.assertEqual(looked_up, [2, 3, 4, 5, 6, 7, 8])
        self.assertTrue(text.startswith("## What's changed\n"))
        self.assertIn(f'### Features\n\n- Reorder destinations in Settings ([#3]({URL}/pull/3)), '
                      f'closes [#11]({URL}/issues/11)\n', text)
        for heading in ('### Documentation', '### Lab', '### Tests and CI'):
            self.assertNotIn(heading, text)
        self.assertIn(f'Also 3 documentation, lab and test changes: [#2]({URL}/pull/2), '
                      f'[#6]({URL}/pull/6), [#8]({URL}/pull/8).\n', text)
        self.assertTrue(text.endswith(f'Full comparison: {URL}/compare/v0.1.0...v0.1.1-rc.1\n'))
        # #20 merged after the candidate, so it isn't in it.
        self.assertNotIn('#20', text)

    def test_stable_on_the_candidate_commit_also_starts_from_the_previous_stable(self):
        self.git('tag', 'v0.1.1', 'v0.1.1-rc.1')
        self.assertEqual(changelog.previous_tag(self.root, 'v0.1.1'), 'v0.1.0')
        self.assertEqual(changelog.previous_tag(self.root, 'v0.1.1-nightly.15'), 'v0.1.1-nightly.12')
        text, _ = self.section('v0.1.1-nightly.15')
        self.assertIn(f'### Documentation\n\n- Candidate notes ([#20]({URL}/pull/20))\n', text)

    def test_lookup_reads_labels_and_closing_issues_in_chunks(self):
        queries = []

        def graphql(command, **kwargs):
            self.assertEqual(command[:3], ['gh', 'api', 'graphql'])
            self.assertIn('owner=fixture', command)
            self.assertIn('name=putgd', command)
            numbers = [int(n) for n in re.findall(r'pullRequest\(number: ([0-9]+)\)', command[4])]
            queries.append(numbers)
            pulls = {f'p{n}': {'labels': {'nodes': [{'name': 'bug'}]},
                               'closingIssuesReferences': {'nodes': [{'number': n + 100}, {'number': n + 50}]}}
                     for n in numbers}
            return json.dumps({'data': {'repository': pulls}})
        with patch.object(changelog.subprocess, 'check_output', side_effect=graphql):
            found = changelog.lookup_pulls(REPO, [1, 2, 3], chunk=2)
        self.assertEqual(queries, [[1, 2], [3]])
        self.assertEqual(found[3], {'labels': ['bug'], 'closes': [53, 103]})
        with patch.object(changelog.subprocess, 'check_output', side_effect=subprocess.CalledProcessError(1, 'gh')), \
             patch.object(sys, 'stderr'):
            self.assertEqual(changelog.lookup_pulls(REPO, [1, 2, 3], chunk=2), {})

    def test_calendar_nightly_follows_the_last_pre_calendar_nightly(self):
        # #373: every calendar version sorts after every 0.Y.Z one.
        self.pull(21, 'fix: first calendar change')
        self.git('tag', 'v26.1022.17-nightly')
        self.assertEqual(changelog.previous_tag(self.root, 'v26.1022.17-nightly'), 'v0.1.1-nightly.15')
        self.pull(22, 'fix: second calendar change')
        self.git('tag', 'v26.1023.19-nightly')
        self.assertEqual(changelog.previous_tag(self.root, 'v26.1023.19-nightly'), 'v26.1022.17-nightly')
        text, numbers = self.section('v26.1023.19-nightly')
        self.assertEqual(numbers, [22])
        self.assertIn('## Downloads and sources\n\nFull comparison: ' + URL + '/compare/v26.1022.17-nightly...', text)

    def test_unpublished_releases_never_start_the_changes(self):
        # A stable tag whose acceptance failed, or a nightly whose publication failed, was never released.
        self.git('checkout', '-q', 'main')
        self.merge(30, 'nightly', 'release: promote nightly', 'nightly')
        self.git('tag', 'v26.1022.20')
        self.commit('hotfix')
        self.git('tag', 'v26.1023.22')
        self.assertEqual(changelog.previous_tag(self.root, 'v26.1023.22'), 'v26.1022.20')
        self.assertEqual(changelog.previous_tag(self.root, 'v26.1023.22', {'v0.1.0', 'v26.1023.22'}), 'v0.1.0')
        self.assertEqual(changelog.previous_stable(self.root, 'v26.1023.22', set()), None)
        released = []
        text = changelog.section(self.root, 'v26.1023.22', REPO, lookup=None,
                                 released=lambda repository: released.append(repository) or {'v0.1.0'})
        self.assertEqual(released, [REPO])
        self.assertIn('## Downloads and sources\n\nFull comparison: ' + URL + '/compare/v0.1.0...', text)

    def test_publish_keeps_staging_when_the_history_is_unavailable(self):
        with patch.object(changelog, 'section', side_effect=subprocess.CalledProcessError(128, 'git')), \
             patch.object(sys, 'stderr') as stderr:
            text = publish.changes_section('v0.1.1-nightly.12', {'repository': REPO})
        self.assertIn('could not be listed', text)
        self.assertTrue(text.startswith("## What's changed\n"))
        self.assertTrue(text.endswith('## Downloads and sources\n\n'))
        self.assertTrue(stderr.write.called)

    def test_squash_merges_and_mixed_history_on_nightly(self):
        # Mix squash-merged PRs, classic merge-commit PRs with sub-commits mentioning
        # (#issue), plumbing subjects, and non-PR commits on nightly.
        self.squash(21, 'feat(storage): add Google Drive destination')
        self.git('checkout', '-q', '-b', 'fix/icon')
        self.commit('wip helper (#999)')
        self.commit('fix(tray): polish icon (#888)')
        self.git('checkout', '-q', 'nightly')
        self.merge(22, 'fix/icon', 'fix(tray): polish icon (#888)')
        self.squash(23, 'feat: add foo (#100)')
        self.squash(24, 'fix: handle retries (#101, #102)')
        self.squash(25, 'release: promote nightly 26.1206.1')
        self.commit('changelog: next stable release')
        # Nested classic PR merge inside a feature branch stays included, while its
        # single-parent sub-commits mentioning (#998) are still excluded.
        self.git('checkout', '-q', '-b', 'feat/parent')
        self.commit('parent base')
        self.git('checkout', '-q', '-b', 'feat/sub')
        self.commit('wip sub (#998)')
        self.git('checkout', '-q', 'feat/parent')
        self.merge(26, 'feat/sub', 'feat: nested sub-pr')
        self.git('checkout', '-q', 'nightly')
        self.merge(27, 'feat/parent', 'feat: parent feature')
        self.git('tag', 'v26.1206.30-nightly')

        pulls = changelog.merged_pulls(self.root, 'v0.1.1-nightly.15', 'v26.1206.30-nightly')
        self.assertEqual(pulls, [
            (21, 'feat(storage): add Google Drive destination'),
            (22, 'fix(tray): polish icon (#888)'),
            (23, 'feat: add foo (#100)'),
            (24, 'fix: handle retries (#101, #102)'),
            (26, 'feat: nested sub-pr'),
            (27, 'feat: parent feature'),
        ])

        offline = changelog.section(self.root, 'v26.1206.30-nightly', REPO, lookup=None)
        self.assertIn(f'- Add Google Drive destination ([#21]({URL}/pull/21))\n', offline)
        self.assertNotIn(f'closes [#21]', offline)
        self.assertIn(f'- Polish icon ([#22]({URL}/pull/22)), closes [#888]({URL}/issues/888)\n', offline)
        self.assertIn(f'- Add foo ([#23]({URL}/pull/23)), closes [#100]({URL}/issues/100)\n', offline)
        self.assertIn(
            f'- Handle retries ([#24]({URL}/pull/24)), closes [#101]({URL}/issues/101), [#102]({URL}/issues/102)\n',
            offline)
        self.assertIn(f'- Nested sub-pr ([#26]({URL}/pull/26))\n', offline)
        self.assertIn(f'- Parent feature ([#27]({URL}/pull/27))\n', offline)
        self.assertNotIn('#999', offline)
        self.assertNotIn('#998', offline)
        self.assertNotIn('#25', offline)

        online, looked_up = self.section('v26.1206.30-nightly', metadata={
            21: {'labels': ['uploads'], 'closes': []},
            22: {'labels': ['bug'], 'closes': [888]},
            23: {'labels': ['enhancement'], 'closes': [100]},
            24: {'labels': ['bug'], 'closes': [101, 102]},
            26: {'labels': [], 'closes': []},
            27: {'labels': [], 'closes': []},
        })
        self.assertEqual(looked_up, [21, 22, 23, 24, 26, 27])
        self.assertIn(f'- Add foo ([#23]({URL}/pull/23)), closes [#100]({URL}/issues/100)\n', online)

    def test_promotion_and_back_merge_pull_squash_merges_within_range(self):
        self.git('tag', 'v0.1.1', 'v0.1.1-rc.1')
        # Add squash merges and a classic merge (with a (#777) sub-commit) on nightly.
        self.squash(31, 'feat: first squash')
        self.git('checkout', '-q', '-b', 'feat/classic')
        self.commit('wip (#777)')
        self.git('checkout', '-q', 'nightly')
        self.merge(32, 'feat/classic', 'fix: classic merge')
        self.squash(33, 'docs: document squash')

        # A hotfix on main plus a standard nightly -> main promotion merge.
        self.git('checkout', '-q', 'main')
        self.squash(34, 'fix: hotfix on main', path='hotfix.txt')
        self.merge(35, 'nightly', 'release: promote nightly 26.1206.40', 'nightly')
        self.git('tag', 'v26.1206.40')

        promoted = changelog.merged_pulls(self.root, 'v0.1.1', 'v26.1206.40')
        self.assertEqual(sorted(n for n, _ in promoted), [20, 31, 32, 33, 34])
        self.assertEqual(len(promoted), 5)

        # Older-nightly promotion from a release/* branch carries its nightly squash merges
        # without listing the promotion PR itself or later nightly commits.
        self.git('checkout', '-q', 'nightly')
        self.squash(40, 'feat: pinned nightly change')
        self.git('checkout', '-q', '-b', 'release/pinned-40')
        self.commit('changelog: next stable release (v26.1206.42-nightly)', path='CHANGELOG.md')
        self.git('checkout', '-q', 'nightly')
        self.squash(41, 'feat: later nightly change')
        self.git('checkout', '-q', 'main')
        self.merge(42, 'release/pinned-40', 'release: promote nightly 26.1206.42 to stable exactly as shipped')
        self.git('tag', 'v26.1206.45')

        older = changelog.merged_pulls(self.root, 'v26.1206.40', 'v26.1206.45')
        self.assertEqual(older, [(40, 'feat: pinned nightly change')])

        # Back-merge main -> nightly carries hotfixes from main without duplicating PRs.
        self.squash(43, 'fix: post-release hotfix', path='hotfix.txt')
        self.git('checkout', '-q', 'nightly')
        self.merge(44, 'main', 'chore: merge main into nightly', 'main')
        self.git('tag', 'v26.1206.50-nightly')

        back_merged = changelog.merged_pulls(self.root, 'v0.1.1-nightly.15', 'v26.1206.50-nightly')
        self.assertEqual(sorted(n for n, _ in back_merged), [31, 32, 33, 34, 40, 41, 43])
        self.assertEqual(len(back_merged), 7)


if __name__ == '__main__':
    unittest.main()
