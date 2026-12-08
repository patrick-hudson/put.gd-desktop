"""Renovate's regex managers keep seeing every pin they manage (.github/renovate.json, #420)."""
import json
from pathlib import Path
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[2]
CONFIG = json.loads((ROOT / '.github/renovate.json').read_text())


def python_pattern(text):
    """Renovate's /…/ file patterns and (?<name>…) groups, in Python's syntax."""
    return re.compile(text.replace('(?<', '(?P<'))


def renovate_glob(pattern):
    text = re.escape(pattern).replace(r'\*\*/', '(?:.*/)?').replace(r'\*\*', '.*').replace(r'\*', '[^/]*')
    return re.compile(text + r'\Z')


def renovate_pattern_matches(pattern, value):
    if pattern.startswith('/') and pattern.endswith('/') and len(pattern) > 2:
        return bool(python_pattern(pattern[1:-1]).search(value))
    return bool(renovate_glob(pattern).match(value))


def rule_matches(rule, path, dep_name, package_name, datasource, manager='custom.regex'):
    if 'matchManagers' in rule and manager not in rule['matchManagers']:
        return False
    if 'matchDatasources' in rule and datasource not in rule['matchDatasources']:
        return False
    if 'matchFileNames' in rule and not any(renovate_pattern_matches(p, path) for p in rule['matchFileNames']):
        return False
    if 'excludeFileNames' in rule and any(renovate_pattern_matches(p, path) for p in rule['excludeFileNames']):
        return False
    if 'matchPackageNames' in rule and not any(renovate_pattern_matches(p, package_name) for p in rule['matchPackageNames']):
        return False
    if 'excludePackageNames' in rule and any(renovate_pattern_matches(p, package_name) for p in rule['excludePackageNames']):
        return False
    if 'matchDepNames' in rule and not any(renovate_pattern_matches(p, dep_name) for p in rule['matchDepNames']):
        return False
    if 'excludeDepNames' in rule and any(renovate_pattern_matches(p, dep_name) for p in rule['excludeDepNames']):
        return False
    return True


def custom_manager_entries():
    entries = []
    for manager in CONFIG['customManagers']:
        manager_name = f"custom.{manager['customType']}"
        datasource = manager.get('datasourceTemplate')
        for path in managed_files(manager):
            text = (ROOT / path).read_text()
            for pattern in manager['matchStrings']:
                for match in python_pattern(pattern).finditer(text):
                    groups = match.groupdict()
                    dep_name = groups.get('depName') or manager.get('depNameTemplate')
                    package_name = groups.get('packageName') or manager.get('packageNameTemplate') or dep_name
                    entries.append((manager_name, path, dep_name, package_name, datasource))
    return entries


def managed_files(manager):
    patterns = [python_pattern(pattern.strip('/')) for pattern in manager['managerFilePatterns']]
    tracked = subprocess.check_output(['git', '-C', str(ROOT), 'ls-files'], text=True).splitlines()
    return sorted(path for path in tracked if any(pattern.search(path) for pattern in patterns))


class RenovateConfig(unittest.TestCase):
    def test_updates_target_nightly_and_never_merge_themselves(self):
        self.assertEqual(CONFIG['baseBranchPatterns'], ['nightly'])
        self.assertFalse(CONFIG['automerge'])
        self.assertFalse(CONFIG['platformAutomerge'])
        self.assertLessEqual(CONFIG['prConcurrentLimit'], 5)
        # The workflow token cannot push .github/workflows changes (docs/release/ci.md).
        self.assertEqual(CONFIG['enabledManagers'], ['custom.regex', 'npm', 'pep621'])

    def test_every_regex_manager_matches_in_every_file_it_names(self):
        for manager in CONFIG['customManagers']:
            files = managed_files(manager)
            self.assertTrue(files, manager['managerFilePatterns'])
            for path in files:
                with self.subTest(file=path, match=manager['matchStrings']):
                    text = (ROOT / path).read_text()
                    found = [match for pattern in manager['matchStrings'] for match in python_pattern(pattern).finditer(text)]
                    self.assertTrue(found)
                    for match in found:
                        self.assertTrue(match['currentValue'])

    def test_every_release_tool_and_source_pin_is_managed(self):
        managers = CONFIG['customManagers']
        for name in ('packaging/appimage/tools.lock.json', 'packaging/sbom/tools.lock.json'):
            lock = json.loads((ROOT / name).read_text())
            seen = {match['depName'] for pattern in managers[0]['matchStrings']
                    for match in python_pattern(pattern).finditer((ROOT / name).read_text())}
            self.assertEqual(seen, {tool['name'] for tool in lock['tools']}, name)
        lock = json.loads((ROOT / 'packaging/appimage/tools.lock.json').read_text())['buildInputs']
        pinned = {item['repository'].removeprefix('https://github.com/').removesuffix('.git')
                  for item in [*lock['qtLicenseSources'], *(value for value in lock.values() if isinstance(value, dict) and 'release' in value)]}
        text = (ROOT / 'packaging/appimage/tools.lock.json').read_text()
        seen = {match['depName'] for match in python_pattern(managers[1]['matchStrings'][0]).finditer(text)}
        self.assertEqual(seen, pinned)

    def test_ignore_paths_never_hide_a_regex_managed_file(self):
        # Renovate skips ignorePaths before custom managers read their files.
        ignored = [renovate_glob(pattern) for pattern in CONFIG['ignorePaths']]
        for manager in CONFIG['customManagers']:
            for path in managed_files(manager):
                self.assertFalse(any(pattern.match(path) for pattern in ignored), path)

    def test_regex_managers_leave_workflow_actions_to_dependabot(self):
        for manager in CONFIG['customManagers']:
            for path in managed_files(manager):
                self.assertFalse(path.startswith('.github/workflows/'), path)

    def test_post_upgrade_task_is_the_allowed_refresh_command(self):
        rules = [rule for rule in CONFIG['packageRules'] if 'postUpgradeTasks' in rule]
        self.assertEqual(len(rules), 1)
        self.assertEqual(rules[0]['postUpgradeTasks']['commands'], ['python3 tools/maintenance/refresh_pins.py'])
        workflow = (ROOT / '.github/workflows/renovate.yml').read_text()
        allowed = re.search(r"RENOVATE_ALLOWED_COMMANDS: '(.*)'", workflow)[1]
        for command in rules[0]['postUpgradeTasks']['commands']:
            self.assertTrue(any(re.fullmatch(pattern, command) for pattern in json.loads(allowed)))

    def test_post_upgrade_task_covers_every_file_in_derived_pin_groups(self):
        # Renovate merges branch config across all updates in a group: if any file in a
        # group touching a derived-pin lock lacks postUpgradeTasks, the merged branch can
        # drop refresh_pins.py and commit stale derived pins (#2360).
        post_rules = [rule for rule in CONFIG['packageRules'] if 'postUpgradeTasks' in rule]
        self.assertEqual(len(post_rules), 1)
        post_task = post_rules[0]['postUpgradeTasks']
        self.assertEqual(post_task['executionMode'], 'branch')
        derived_locks = set(post_task['fileFilters'])
        self.assertEqual(
            derived_locks,
            {'packaging/appimage/tools.lock.json', 'packaging/sbom/tools.lock.json', 'cmake/dependency-lock.json'},
        )

        resolved = []
        for manager_name, path, dep_name, package_name, datasource in custom_manager_entries():
            self.assertTrue(dep_name, path)
            self.assertTrue(package_name, path)
            enabled = True
            group = None
            has_post_upgrade = False
            for rule in CONFIG['packageRules']:
                if 'matchUpdateTypes' in rule:
                    continue
                if not rule_matches(rule, path, dep_name, package_name, datasource, manager_name):
                    continue
                if 'enabled' in rule:
                    enabled = rule['enabled']
                if 'groupName' in rule:
                    group = rule['groupName']
                if 'postUpgradeTasks' in rule:
                    has_post_upgrade = bool(rule['postUpgradeTasks'].get('commands'))
            if enabled:
                branch_key = ('group', group) if group is not None else ('dep', dep_name)
                resolved.append({
                    'path': path,
                    'package_name': package_name,
                    'group': group,
                    'branch_key': branch_key,
                    'has_post_upgrade': has_post_upgrade,
                })

        self.assertEqual({entry['path'] for entry in resolved if entry['path'] in derived_locks}, derived_locks)
        derived_branches = {entry['branch_key'] for entry in resolved if entry['path'] in derived_locks}
        missing = sorted({
            (entry['path'], entry['package_name'], entry['group'])
            for entry in resolved
            if entry['branch_key'] in derived_branches and not entry['has_post_upgrade']
        })
        self.assertEqual(missing, [], 'Custom-manager files sharing a Renovate branch with a derived-pin lock lack postUpgradeTasks')

    def test_dependabot_keeps_the_workflow_actions_current_on_nightly(self):
        text = (ROOT / '.github/dependabot.yml').read_text()
        self.assertEqual(re.findall(r'package-ecosystem: (\S+)', text), ['github-actions'])
        self.assertIn('target-branch: nightly', text)
        self.assertIn("patterns: ['*']", text)

    def test_bundled_component_majors_and_the_proton_helper_wait_for_approval(self):
        approved = [rule for rule in CONFIG['packageRules'] if rule.get('dependencyDashboardApproval')]
        names = {name for rule in approved for name in rule.get('matchPackageNames', [])}
        self.assertTrue({'qt/**', 'FFmpeg/FFmpeg'} <= names)
        self.assertTrue(any(rule.get('matchFileNames') == ['tools/proton/**'] for rule in approved))


if __name__ == '__main__':
    unittest.main()
