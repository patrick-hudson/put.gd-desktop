"""Path selection must never skip a job that a changed input can affect."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tests/releases'))
import quiet_git  # noqa: E402,F401  (disables git background maintenance, #99)
spec = importlib.util.spec_from_file_location('ci_changes', ROOT / 'tools/ci/changes.py')
changes = importlib.util.module_from_spec(spec)
spec.loader.exec_module(changes)


class Selection(unittest.TestCase):
    def assertSelects(self, paths, build, packages):
        result = changes.select(paths)
        self.assertEqual((result['build'], result['packages']), (build, packages), paths)

    def test_documentation_runs_contracts_only(self):
        self.assertSelects(['docs/ci.md', 'README.md', 'AGENTS.md', 'CLAUDE.md', 'CHANGELOG.md',
                            'docs/evidence/live-s3-memory/source114/manifest.json'], False, False)

    def test_python_lab_and_release_tests_run_contracts_only(self):
        self.assertSelects(['tools/lab/lab.py', 'tests/desktop/test_lab.py', 'tests/desktop/kde.yaml',
                            'tests/releases/test_publish.py', 'tests/ci/test_changes.py',
                            'tests/performance/observe_cold_family.py', 'tools/mcp/share_mcp/server.py',
                            '.github/renovate.json', '.github/dependabot.yml', 'tools/maintenance/refresh_pins.py',
                            '.gitleaks.toml', 'tools/git-hooks/hooklib.py',
                            'tools/lab/surface_driver/secret-states.json', 'tools/lab/surface_driver/redact.py',
                            'tools/lab/surface_driver/gate.py', 'tools/lab/surface_driver/context.py'],
                           False, False)

    def test_published_nixos_modules_select_the_flake_build(self):
        for name in ('appimage.nix', 'appimage-run.nix', 'autostart.nix'):
            path = 'packaging/nix/' + name
            with self.subTest(path=path):
                self.assertTrue((ROOT / path).is_file())
                self.assertSelects([path], True, True)
                self.assertFalse(changes.nix_eval_only([path]))

    def test_nixos_builder_changes_still_select_the_flake_build(self):
        for path in ('tools/lab/nixos66/target/configuration.nix', 'tools/lab/nixos66/nightly-image.nix'):
            self.assertSelects([path], True, False)
            self.assertFalse(changes.nix_eval_only([path]))

    def test_compiled_or_ctest_inputs_build(self):
        for path in ('src/core/Settings.cpp', 'tests/unit/test_settings.cpp', 'tests/native/x11/test_x11.cpp',
                     'tests/native/x11/test_x11_selector_accessibility.cpp', 'tests/native/test_gnome_ownership.mjs',
                     'tests/performance/bench_capture.cpp',
                     'schemas/config.schema.json', 'tools/diagnostics/check_socket_paths.py',
                     'some/new/directory/file.txt'):
            with self.subTest(path=path):
                self.assertSelects([path], True, False)

    def test_packaging_inputs_build_and_package(self):
        for path in ('packaging/linux/CMakeLists.txt', 'tools/releases/collect.py', 'tools/proton/runtime-lock.json',
                     'cmake/Proton.cmake', 'CMakeLists.txt', 'CMakePresets.json', 'LICENSE',
                     'THIRD_PARTY_NOTICES.md', 'integrations/gnome/extension.js', '.github/workflows/ci.yml',
                     'tools/ci/sdk_cache.py', 'tools/verify_dependencies.py', 'docs/release/build.md',
                     'docs/user/proton-drive.md', '.gitignore', '.github/actions/sanitizers/action.yml'):
            with self.subTest(path=path):
                self.assertSelects([path], True, True)

    def test_only_ordinary_source_and_tests_can_defer_nix_build(self):
        ordinary = ['src/core/Settings.cpp', 'src/ui/Ui.h', 'src/strings/en/app.toml',
                    'tests/gui/test_history_view.cpp', 'cmake/TestsScroll.cmake', 'docs/release/ci.md']
        self.assertTrue(changes.nix_eval_only(ordinary))
        self.assertFalse(changes.nix_eval_only(None))
        for path in ('flake.nix', 'flake.lock', 'packaging/nix/package.nix', 'packaging/nix/appimage.nix',
                     'src/filemanager/plugin.cpp', 'cmake/Recording.cmake', 'tools/proton/runtime-lock.json',
                     'tools/verify_dependencies.py', '.github/actions/nix-build/action.yml', 'unknown/input'):
            with self.subTest(path=path):
                self.assertFalse(changes.nix_eval_only(ordinary + [path]))

    def test_core_app_and_their_tests_select_the_sanitizer_job(self):
        for path in ('src/core/Settings.cpp', 'src/app/OperationService.cpp', 'src/ipc/UiControl.cpp', 'tests/unit/test_settings.cpp',
                     'tests/integration/test_storage_locations.cpp', 'tests/fixtures/U2Fixtures.h', 'tests/fuzz/corpus/s3wire/upload',
                     'CMakeLists.txt', 'CMakePresets.json', 'cmake/Proton.cmake', '.github/workflows/ci.yml',
                     'tools/ci/sdk_cache.py', '.github/actions/sanitizers/action.yml', 'tests/sanitizer/lsan.supp'):
            with self.subTest(path=path):
                self.assertTrue(changes.select([path])['sanitizers'])
        for path in ('src/ui/SettingsWindow.cpp', 'src/storage/s3/S3Driver.cpp', 'tests/gui/test_settings_appearance.cpp',
                     'tests/unit/test_portable_appimage.py', 'packaging/appimage/AppRun',
                     '.github/workflows/package.yml', 'docs/ci.md'):
            with self.subTest(path=path):
                self.assertFalse(changes.select([path])['sanitizers'])

    def test_every_included_cmake_file_selects_what_the_root_file_does(self):
        def jobs(path):
            return {job: changes.select([path])[job] for job in ('build', 'packages', 'sanitizers', 'pipewire')}
        included = sorted((ROOT / 'cmake').glob('*.cmake'))
        self.assertIn(ROOT / 'cmake/TestsS3.cmake', included)
        self.assertEqual(jobs('CMakeLists.txt'), {'build': True, 'packages': True, 'sanitizers': True, 'pipewire': True})
        for path in included:
            with self.subTest(path=path.name):
                self.assertEqual(jobs(path.relative_to(ROOT).as_posix()), jobs('CMakeLists.txt'))

    def test_recorder_sources_and_the_pipewire_check_select_the_pipewire_job(self):
        for path in ('src/record/WaylandAcquisition.cpp', 'src/record/RecordingPipeline.cpp'):
            with self.subTest(path=path):
                self.assertTrue(changes.select([path])['pipewire'])
                self.assertSelects([path], True, False)
        # The check's own scripts are read by that job alone.
        for path in ('tests/native/pipewire/run_buffers.sh', 'tests/native/pipewire/ci_check.sh',
                     'tests/native/pipewire/recorder_properties.cpp', 'tests/native/pipewire/private-pipewire.conf',
                     'tests/native/pipewire/screencast_like_src.c'):
            with self.subTest(path=path):
                self.assertTrue(changes.select([path])['pipewire'])
                self.assertSelects([path], False, False)
        # Packaging builds a new AppImage, which the job checks.
        for path in ('packaging/appimage/media.json', 'tools/releases/build-appimage.sh', '.github/workflows/ci.yml'):
            with self.subTest(path=path):
                self.assertTrue(changes.select([path])['pipewire'])
        for path in ('src/core/Settings.cpp', 'src/ui/SettingsWindow.cpp', 'tests/native/x11/test_x11.cpp',
                     'docs/ci.md', 'tools/lab/lab.py'):
            with self.subTest(path=path):
                self.assertFalse(changes.select([path])['pipewire'])

    def test_nightly_pr_exempts_only_the_stress_driver_and_scroll_test_definition(self):
        stress = 'tools/ci/stress_weekly.py'
        scroll = 'cmake/TestsScroll.cmake'
        jobs = ('build', 'packages', 'sanitizers', 'pipewire')
        def selected(paths, nightly=True):
            result = changes.select_pr(paths, 'nightly' if nightly else 'main')
            return {job for job in jobs if result[job]}
        self.assertEqual(selected([stress]), set())
        self.assertEqual(selected([stress, scroll]), {'build', 'sanitizers'})
        self.assertEqual(selected([scroll, 'src/record/ScrollCapture.cpp']), {'build', 'sanitizers', 'pipewire'})
        for path in (stress, scroll):
            self.assertEqual(selected([path], False), set(jobs))
            self.assertEqual(selected([path, 'cmake/Recording.cmake']), set(jobs))

    def test_defer_only_known_source_neutral_package_prs(self):
        paths = ['cmake/Recording.cmake', 'src/record/ScrollCapture.cpp', 'tests/unit/test_scroll_tracker.cpp']
        self.assertTrue(changes.select_pr(paths, 'nightly')['defer_sources'])
        self.assertFalse(changes.select_pr(paths, 'main').get('defer_sources'))
        for path in ('packaging/appimage/media.json', 'tools/releases/provision-ort.py', 'tools/ci/images/profiles.json',
                     'cmake/dependency-lock.json', 'tools/proton/runtime-lock.json', '.github/workflows/package.yml',
                     'docs/release/build.md', 'cmake/Unknown.cmake', 'new/path'):
            with self.subTest(path=path):
                self.assertFalse(changes.select_pr(paths + [path], 'nightly')['defer_sources'])

    def test_map_pin_runs_contracts_and_staging_code_keeps_full_ci(self):
        self.assertSelects(['tools/maintenance/harness.py', 'tests/desktop/test_surface_harness.py'],
                           False, False)
        for path in ('tools/ci/harness_tree.py', 'tools/ci/contracts.py', 'tools/ci/redraw.py'):
            self.assertSelects([path], True, True)
            self.assertTrue(changes.select([path])['sanitizers'])
            self.assertFalse(changes.select_pr([path], 'nightly')['defer_sources'])

    def test_mixed_change_takes_the_union(self):
        self.assertSelects(['docs/ci.md', 'src/main.cpp'], True, False)
        self.assertSelects(['docs/ci.md', 'packaging/appimage/AppRun'], True, True)
        self.assertSelects([], False, False)


class FullAndSanitizerSelection(unittest.TestCase):
    def test_unknown_base_keeps_full_selection(self):
        result = changes.select(None)
        self.assertEqual(changes.select_pr(None, 'nightly'), result)
        self.assertIsNone(result['paths'])
        for group in ('build', 'packages', 'sanitizers', 'pipewire'):
            self.assertTrue(result[group], group)

    def test_a_manual_run_of_every_sanitizer_test_selects_nothing_else(self):
        # ci.yml's full_sanitizers input (#2065): contracts and sanitizers only.
        with tempfile.TemporaryDirectory(prefix='pgchanges-') as directory:
            output = Path(directory) / 'output'
            environment = {key: value for key, value in os.environ.items() if key != 'GITHUB_STEP_SUMMARY'}
            subprocess.run([sys.executable, str(ROOT / 'tools/ci/changes.py'), '--event', 'workflow_dispatch',
                            '--sanitizers-only'], check=True, capture_output=True,
                           env=dict(environment, GITHUB_OUTPUT=str(output)))
            self.assertEqual(output.read_text(), 'build=false\npackages=false\nsanitizers=true\npipewire=false\n')


class GitDiff(unittest.TestCase):
    def test_deleted_and_renamed_paths_are_both_reported(self):
        with tempfile.TemporaryDirectory(prefix='pgchanges-') as directory:
            root = Path(directory)
            def git(*args):
                return subprocess.check_output(['git', '-C', str(root), *args], text=True,
                    env=dict(os.environ, GIT_AUTHOR_NAME='Fixture', GIT_AUTHOR_EMAIL='fixture@example.invalid',
                             GIT_COMMITTER_NAME='Fixture', GIT_COMMITTER_EMAIL='fixture@example.invalid'))
            git('init', '-q')
            (root / 'docs').mkdir()
            (root / 'docs/a.md').write_text('same content\n' * 20)
            git('add', '.')
            git('commit', '-qm', 'base')
            (root / 'src').mkdir()
            git('mv', 'docs/a.md', 'src/a.md')
            git('commit', '-qm', 'move')
            paths = changes.changed_paths(root, 'HEAD^1', 'HEAD')
            self.assertEqual(sorted(paths), ['docs/a.md', 'src/a.md'])
            self.assertTrue(changes.select(paths)['build'])


if __name__ == '__main__':
    unittest.main()
