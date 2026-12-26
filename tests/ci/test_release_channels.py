"""Hosted workflow boundaries. actionlint in the contracts job parses the syntax."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import textwrap
import unittest

ROOT = Path(__file__).resolve().parents[2]
WORKFLOWS = ROOT / '.github/workflows'


def workflow(name):
    return (WORKFLOWS / name).read_text()


def job(text, name):
    """Return one top-level job's block, from its key to the next job key."""
    match = re.search(r'^  ' + re.escape(name) + r':\n(.*?)(?=^  [A-Za-z0-9_-]+:\n|\Z)', text, re.S | re.M)
    if not match:
        raise AssertionError('missing job ' + name)
    return match[1]


class Workflows(unittest.TestCase):
    def test_exactly_eight_workflows_and_no_tag_or_cross_workflow_triggers(self):
        self.assertEqual(sorted(path.name for path in WORKFLOWS.glob('*.yml')),
                         ['ci-images.yml', 'ci.yml', 'map-redraw.yml', 'nightly.yml', 'nix.yml', 'package.yml',
                          'release.yml', 'renovate.yml'])
        for path in WORKFLOWS.glob('*.yml'):
            text = path.read_text()
            with self.subTest(workflow=path.name):
                self.assertNotIn('tags:', text)
                # Workflows never start each other; the only dispatch goes to the site repository.
                self.assertNotIn('/dispatches', text.replace('repos/putgd/put.gd-site/dispatches', ''))
                self.assertNotIn('gh workflow run', text)

    def test_redraw_uses_the_workflow_checkout_for_both_publication_decisions(self):
        redraw = workflow('map-redraw.yml')
        for command in ('plan $ONLY_NEW', 'clear "$TAG"'):
            self.assertIn(f'run: python3 -I -B -S tools/ci/redraw.py {command} --output "$GITHUB_OUTPUT"', redraw)
        self.assertNotIn('surface_map/redraw.py', redraw)
        for name in ('ci.yml', 'nightly.yml'):
            self.assertEqual(workflow(name).count('tools/maintenance/harness.py "$RUNNER_TEMP/test-harness"'), 2)
            self.assertNotIn('surface_map/harness.py', workflow(name))

    def test_redraw_bootstraps_the_selected_rules_and_stops_on_an_incomplete_pin(self):
        step = workflow('map-redraw.yml').split('- name: Draw the map with the recorded results', 1)[1]
        self.assertIn('working-directory: nightly', step.split('run: |', 1)[0])
        script = textwrap.dedent(step.split('run: |', 1)[1].split('- name: Retain the rendered map', 1)[0])
        folder = 'tools/lab/surface_map'
        old, new, stage = folder + '/harness.py', 'tools/maintenance/harness.py', 'tools/ci/harness_tree.py'
        for paths, success in (((), True), ((old,), True), ((old, stage), True), ((new, stage), True),
                               ((stage,), False), ((new,), False), ((old, new, stage), False)):
            with self.subTest(paths=paths), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                target = root / 'map-tree' / folder if stage in paths else root / folder
                target.mkdir(parents=True)
                for path in paths:
                    helper = root / path
                    helper.parent.mkdir(parents=True, exist_ok=True)
                    # A rejected new pin must never retry the old checkout.
                    reject = path == new and old in paths
                    helper.write_text(f'print({path!r})\nraise SystemExit({int(reject)})\n')
                (target / 'evidence_results.py').write_text('import os\nprint(os.getenv("PUTGD_MAP_HARNESS", "offline"))\n')
                (target / 'surface_map.py').write_text('print("draw")\n')
                result = subprocess.run(['bash', '-eo', 'pipefail', '-c', script], cwd=root,
                                        env=dict(PATH=os.environ['PATH'], RUNNER_TEMP=tmp, GITHUB_STEP_SUMMARY=os.devnull,
                                                 PUTGD_MAP_HARNESS='wrong'), capture_output=True, text=True)
                self.assertEqual(result.returncode == 0, success, result.stderr)
                if success:
                    pin = str(root / 'test-harness') if paths else 'offline'
                    self.assertEqual(result.stdout.splitlines(), [*paths, pin, 'draw'])
                else:
                    self.assertNotIn('draw', result.stdout)
                    self.assertNotIn(old, result.stdout)

    def test_push_nix_build_is_independent_of_nightly_reuse(self):
        push = workflow('nix.yml')
        self.assertIn('push:\n    branches: [nightly]', push)
        self.assertIn('uses: ./.github/actions/nix-build', push)
        self.assertNotIn('eval_only', push)
        self.assertNotIn('secrets.', push)
        for name in ('ci.yml', 'nightly.yml'):
            self.assertNotIn('workflows/nix.yml', workflow(name))
        self.assertIn("github.base_ref == 'nightly' && needs.changes.outputs.nix_eval_only == 'true'",
                      job(workflow('ci.yml'), 'nix'))

    def test_nix_cache_writes_only_after_publication(self):
        action = (ROOT / '.github/actions/nix-build/action.yml').read_text()
        self.assertIn('--no-link --print-out-paths nixpkgs#cachix)', action)
        self.assertIn('echo "CACHIX_BIN=$client/bin/cachix" >> "$GITHUB_ENV"', action)
        self.assertNotIn('CACHIX_AUTH_TOKEN', workflow('ci.yml'))
        self.assertNotIn('nix', job(workflow('ci.yml'), 'ci').split('steps:', 1)[0])
        for name in ('nightly.yml', 'release.yml'):
            text = workflow(name)
            cache = job(text, 'nix-cache')
            self.assertEqual(text.count('secrets.CACHIX_AUTH_TOKEN'), 1)
            self.assertIn('secrets.CACHIX_AUTH_TOKEN', cache)
            self.assertLess(cache.index('uses: ./.github/actions/nix-build'), cache.index('secrets.CACHIX_AUTH_TOKEN'))
            push = cache.split('- name: Cache the published ', 1)[1]
            self.assertIn('run: bash .github/actions/nix-build/push.sh putgd', push)
            self.assertIn("github.repository == 'putgd/put.gd-desktop'", push)
            if name == 'nightly.yml':
                self.assertIn("needs.publish.result == 'success'", cache)
                self.assertIn("github.ref == 'refs/heads/nightly'", push)
                self.assertIn("endsWith(needs.plan.outputs.tag, '-nightly')", push)
            else:
                self.assertIn("github.event_name == 'release'", push)
                self.assertIn("github.event.action == 'published'", push)
                self.assertIn('!github.event.release.prerelease', push)
                self.assertIn("startsWith(github.ref, 'refs/tags/v')", push)
                self.assertIn("github.event_name != 'release'", job(text, 'tag'))

    def test_cachix_push_distinguishes_denied_writes_from_other_failures(self):
        with tempfile.TemporaryDirectory() as tmp:
            client = Path(tmp) / 'cachix'
            (Path(tmp) / 'putgd-nix').mkdir()
            client.write_text("""#!/bin/sh
test "$1 $2 $3" = "push putgd $RUNNER_TEMP/putgd-nix" || exit 99
echo "$MESSAGE" >&2
exit "$STATUS"
""")
            client.chmod(0o700)
            for message, status, denied in [
                ('OK', 0, False), ('HTTP 401', 1, True), ('HTTP/2 403', 1, True),
                ('statusCode = 403', 1, True), ('no permissions to push', 1, True),
                ('network error', 2, False), ('/nix/store/pkg-1.401.0 403.2 KiB\nHTTP 503', 1, False),
            ]:
                with self.subTest(message=message):
                    result = subprocess.run(
                        ['bash', ROOT / '.github/actions/nix-build/push.sh', 'putgd'],
                        env=dict(PATH=os.environ['PATH'], RUNNER_TEMP=tmp, CACHIX_BIN=str(client),
                                 MESSAGE=message, STATUS=str(status)), text=True, capture_output=True)
                    self.assertEqual(result.returncode, status)
                    log = result.stdout + result.stderr
                    self.assertEqual('CACHIX_AUTH_TOKEN can write to putgd' in log, denied)
                    self.assertIn(message, result.stderr if status else result.stdout)

    def test_every_action_is_pinned_to_a_full_commit(self):
        for path in [*WORKFLOWS.glob('*.yml'), *(ROOT / '.github/actions').rglob('action.yml')]:
            for line in path.read_text().splitlines():
                use = re.match(r'\s+(?:- )?uses: (\S+)', line)
                if use and not use[1].startswith('./'):
                    with self.subTest(workflow=path.name, action=use[1]):
                        self.assertRegex(use[1], r'^[A-Za-z0-9_.-]+/[A-Za-z0-9_./-]+@[0-9a-f]{40}$')

    def test_ci_summary_accepts_only_the_selected_successes(self):
        summary = job(workflow('ci.yml'), 'ci')
        script = textwrap.dedent(summary.split("python3 - <<'PY'\n", 1)[1].rsplit('          PY', 1)[0])
        for build, packages, pipewire in ((False, False, False), (True, False, False),
                                          (False, False, True), (True, True, True)):
            expected = {'changes': 'success', 'contracts': 'success',
                        'linux': 'success' if build else 'skipped',
                        'packages': 'success' if packages else 'skipped',
                        'pipewire': 'success' if pipewire and not packages else 'skipped'}
            needs = {name: {'result': result} for name, result in expected.items()}
            needs['changes']['outputs'] = {name: str(value).lower() for name, value in
                                           (('build', build), ('packages', packages), ('pipewire', pipewire))}

            def run():
                return subprocess.run([sys.executable, '-c', script], capture_output=True, text=True,
                                      env=dict(os.environ, NEEDS=json.dumps(needs)))

            result = run()
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for name, want in expected.items():
                for result in ('failure', 'cancelled', 'skipped', 'success'):
                    if result == want:
                        continue
                    with self.subTest(build=build, packages=packages, pipewire=pipewire,
                                      job=name, result=result):
                        needs[name]['result'] = result
                        self.assertNotEqual(run().returncode, 0)
                needs[name]['result'] = want

    def test_nightly_publishes_push_ci_packages_only_from_a_verified_nightly_push(self):
        plan = job(workflow('nightly.yml'), 'plan')
        self.assertIn('python3 tools/ci/reuse_ci.py packages --commit "$SOURCE_SHA" --wait-minutes 25', plan)
        self.assertIn('actions: read', plan)
        self.assertIn("if: steps.reuse.outputs.run_id != ''", plan.split('name: source-ci-provenance', 1)[0])
        # Push CI on nightly, and manual runs as a test, build under the planned nightly name; callers with a
        # release tag and pull requests never do.
        ci = workflow('ci.yml')
        self.assertIn("planned_nightly: ${{ !inputs.release_tag && ((github.event_name == 'push' && "
                      "github.ref == 'refs/heads/nightly') || (github.event_name == 'workflow_dispatch' && "
                      "inputs.planned_nightly == true)) }}", job(ci, 'packages'))
        packages = workflow('package.yml')
        for name in ('native', 'appimage', 'sbom'):
            self.assertIn('if: inputs.planned_nightly\n        run: python3 tools/releases/nightly.py stamp\n',
                          job(packages, name))
        self.assertIn('python tools/releases/nightly.py stamp', job(packages, 'arch'))
        # Stamping never reaches GitHub: the package jobs hold a read-only token and push nothing.
        self.assertIn('permissions:\n  contents: read\nenv:', packages)
        self.assertNotIn('git push', packages)
        self.assertNotIn('contents: write', packages)

    def test_only_nightly_callers_opt_into_exact_source_ci_reuse(self):
        self.assertIn('reuse_source_ci: true', job(workflow('nightly.yml'), 'ci'))
        self.assertNotIn('reuse_source_ci: true', job(workflow('release.yml'), 'ci'))
        changes = job(workflow('ci.yml'), 'changes')
        self.assertIn('--reuse-source-ci', changes)
        self.assertIn('actions: read', changes)
        self.assertIn('name: source-ci-provenance', changes)

    def test_contracts_scan_every_ref_for_leaked_secrets(self):
        # A fork receives every public ref, so the scan reads all of them, with
        # the pinned gitleaks release and the repository's narrow allowlist.
        contracts = job(workflow('ci.yml'), 'contracts')
        self.assertIn('fetch-depth: 0', contracts.split('- name:', 1)[0])
        scan = contracts.split('- name: Scan every branch and tag for leaked secrets', 1)[1].split('- name:', 1)[0]
        self.assertIn('if: always()', scan)
        self.assertRegex(scan, r'gitleaks/releases/download/v8\.\d+\.\d+/gitleaks_8\.\d+\.\d+_linux_x64\.tar\.gz')
        self.assertRegex(scan, r'echo "[0-9a-f]{64}  \$archive" \| sha256sum --check --strict')
        for text in ('--config .gitleaks.toml', '--log-opts=--all', '--redact', '--exit-code 1',
                     '--report-path "$report_dir/raw.sarif"', '|| status=$?',
                     'python3 tools/ci/sanitize_gitleaks_sarif.py "$report_dir/raw.sarif" build/contracts/gitleaks.sarif',
                     'exit "$status"'):
            self.assertIn(text, scan)
        config = (ROOT / '.gitleaks.toml').read_text()
        self.assertIn('useDefault = true', config)
        self.assertNotIn('regexTarget = "line"', config)

    def test_packages_build_every_format_and_collect_only_tagged_runs(self):
        packages = workflow('package.yml')
        self.assertIn('  workflow_call:\n', packages)
        for text in ('name: ubuntu24.04', 'name: ubuntu26.04', 'name: debian13', 'name: fedora44', 'name: fedora45',
                     'python3 tools/releases/native.py', 'bash tools/releases/build-appimage.sh',
                     'python3 tools/releases/check_source_build.py', "if: matrix.name == 'ubuntu24.04'",
                     'check_source_build.py --inputs-of build/release'):
            self.assertIn(text, packages)
        for name in ('native', 'appimage'):
            self.assertIn("if: inputs.release_tag != '' || inputs.planned_nightly\n"
                          '        run: python3 tools/releases/verify_tag.py', job(packages, name))
            self.assertIn('bash tools/ci/sdk-source.sh', job(packages, name))
        self.assertIn('bash tools/releases/build-arch.sh', job(packages, 'arch'))
        install = job(packages, 'arch-install')
        self.assertIn('needs: arch', install)
        self.assertIn('name: release-native-archlinux', install)
        self.assertIn('bash tools/releases/smoke-arch.sh', install)
        sources = job(packages, 'appimage-sources').split('steps:', 1)[0]
        self.assertIn("if: github.event_name != 'pull_request' || github.base_ref != 'nightly' || "
                      "!inputs.defer_sources || inputs.release_tag != '' || inputs.planned_nightly\n", sources)
        collect = job(packages, 'collect')
        self.assertIn("if: inputs.release_tag != ''", collect)
        self.assertIn('needs: [native, arch, arch-install, appimage, appimage-sources, sbom]', collect)
        self.assertIn('python3 tools/releases/collect.py', collect)
        self.assertIn('name: release-assets', collect)
        # Every run, tagged or not, makes the SBOMs and their vulnerability report (#420).
        sbom = job(packages, 'sbom')
        self.assertIn('needs: [native, arch, arch-install, appimage]', sbom)
        self.assertNotIn('if:', sbom.split('steps:', 1)[0])
        for text in ('sbom.py tools', 'sbom.py database', 'sbom.py generate', 'sbom.py scan', '--release-tag "$RELEASE_TAG"',
                     'name: release-sbom', 'name: vulnerability-report'):
            self.assertIn(text, sbom)

    def test_nightly_is_scheduled_skips_unchanged_source_and_gates_publication_on_ci(self):
        nightly = workflow('nightly.yml')
        self.assertIn("schedule:\n    - cron: '23 10 * * *'", nightly)
        self.assertIn('  workflow_dispatch:\n', nightly)
        self.assertNotIn('  push:', nightly)
        self.assertIn('group: nightly-publication\n  cancel-in-progress: false', nightly)
        self.assertIn('python3 tools/releases/nightly.py plan', job(nightly, 'plan'))
        ci = job(nightly, 'ci')
        self.assertIn("if: needs.plan.outputs.skip == 'false' && needs.plan.outputs.reused_run == ''", ci)
        self.assertIn('uses: ./.github/workflows/ci.yml', ci)
        publish = job(nightly, 'publish')
        self.assertIn('needs: [plan, ci]', publish)
        # Publication follows a successful `ci` here, or a reused push-CI run with `ci` skipped; never a failure.
        self.assertIn("!cancelled() && needs.plan.result == 'success' && needs.plan.outputs.skip == 'false' &&\n"
                      "      (needs.ci.result == 'success' || (needs.ci.result == 'skipped' && needs.plan.outputs.reused_run != ''))",
                      publish)
        self.assertIn('publish.py --tag "$TAG" --directory build/publish --nightly', publish)
        self.assertIn('collect.py --tag "$TAG" --inputs build/downloaded --output build/publish --installers-only', publish)
        self.assertEqual(publish.count('run-id: ${{ env.REUSED_RUN }}'), 2)
        # Exactly the artifacts `plan` checked, never the newest of a name.
        self.assertIn('artifact-ids: ${{ needs.plan.outputs.package_artifact_ids }}', publish)
        self.assertIn('artifact-ids: ${{ needs.plan.outputs.sources_artifact_id }}', publish)
        self.assertNotIn('pattern:', publish.split('Download the push-CI run', 1)[1])
        self.assertIn("if: ${{ !cancelled() && needs.publish.result == 'success' && needs.ui-catalog.result == 'success' }}",
                      job(nightly, 'surface-map'))
        self.assertIn("if: needs.plan.outputs.skip == 'false'", job(nightly, 'ui-catalog'))
        self.assertNotIn('ui-catalog', publish.split('runs-on:', 1)[0])
        notify = publish.split('- name: Notify put.gd-site\n', 1)[1].split('      - name:', 1)[0]
        self.assertIn('SITE_DISPATCH_TOKEN: ${{ secrets.SITE_DISPATCH_TOKEN }}', notify)
        self.assertIn('if [ -z "$SITE_DISPATCH_TOKEN" ]', notify)
        self.assertIn('gh api repos/putgd/put.gd-site/dispatches', notify)
        self.assertIn('-f event_type=release-published', notify)
        self.assertIn('-f "client_payload[tag]=$TAG"', notify)
        self.assertIn('-F "client_payload[prerelease]=true"', notify)
        self.assertNotIn('/dispatches', workflow('release.yml'))
        self.assertIn('contents: write', job(nightly, 'plan'))
        self.assertIn('contents: read', ci)

    def test_scroll_tracker_groups_all_run_in_dev_and_sanitizer_ci(self):
        source = (ROOT / 'tests/unit/test_scroll_tracker.cpp').read_text()
        table = source.split('constexpr Group groups[] = {', 1)[1].split('};', 1)[0]
        groups = re.findall(r'\{\s*"([^"]+)"', table)
        cmake = (ROOT / 'cmake/TestsScroll.cmake').read_text()
        registered = re.search(r'foreach\(group ([^)]+)\)', cmake)[1].split()
        self.assertTrue(groups)
        self.assertCountEqual(groups, registered)
        presets = json.loads((ROOT / 'CMakePresets.json').read_text())['testPresets']
        pattern = next(p for p in presets if p['name'] == 'clang-asan')['filter']['include']['name']
        for group in groups:
            self.assertRegex('scroll_tracker_contract_' + group, pattern)

    def test_nightly_runs_every_test_under_the_sanitizers_without_gating_publication(self):
        # #2065: once a day, the whole set under ASan/UBSan; the pull-request job keeps the core contracts.
        nightly = workflow('nightly.yml')
        sanitizers = job(nightly, 'sanitizers')
        self.assertIn('needs: [plan, images]', sanitizers)
        self.assertIn("if: needs.plan.outputs.skip == 'false'", sanitizers)
        self.assertIn('ref: ${{ needs.plan.outputs.tag }}', sanitizers)
        self.assertIn('issues: write', sanitizers)
        self.assertIn('uses: ./.github/actions/sanitizers', sanitizers)
        self.assertIn("scope: all\n          track-failures: 'true'", sanitizers)
        self.assertNotIn('continue-on-error', sanitizers)
        for name in ('publish', 'surface-map'):
            self.assertNotIn('sanitizers', job(nightly, name).split('runs-on:', 1)[0])
        self.assertIn('uses: ./.github/workflows/ci-images.yml', job(nightly, 'images'))
        ci = job(workflow('ci.yml'), 'sanitizers')
        self.assertIn('name: sanitizers (clang ASan/UBSan)', ci)
        self.assertIn("scope: ${{ inputs.full_sanitizers && 'all' || 'contracts' }}", ci)
        action = (ROOT / '.github/actions/sanitizers/action.yml').read_text()
        self.assertIn('all) echo "PUTGD_SANITIZER_PRESET=clang-asan-all"', action)
        self.assertIn('contracts) echo "PUTGD_SANITIZER_PRESET=clang-asan"', action)
        self.assertIn('flake_ledger.py failures', action)
        # clang-asan-all is the whole set but the two uninstrumented binaries; clang-asan keeps its subset.
        presets = {preset['name']: preset for preset in json.loads((ROOT / 'CMakePresets.json').read_text())['testPresets']}
        self.assertEqual(presets['clang-asan-all'].get('filter'),
                         {'exclude': {'name': '^(ocr_confinement_integration|desktop_icon_assets)$'}})
        self.assertEqual(presets['clang-asan-all']['inherits'], 'clang-asan-reports-fatal')
        self.assertIn('include', presets['clang-asan']['filter'])
        self.assertIn('lsan.supp', presets['clang-asan-reports-fatal']['environment']['LSAN_OPTIONS'])

    def test_main_pushes_tag_and_stage_the_stable_release(self):
        # #373: no candidate channel; every push to main tags HEAD's calendar version.
        release = workflow('release.yml')
        self.assertIn('  push:\n    branches: [main]\n  workflow_dispatch:\npermissions:', release)
        self.assertNotIn('candidate', release)
        self.assertIn("group: ${{ github.event_name == 'release' && format('nix-cache-{0}', github.ref_name) "
                      "|| 'release-main' }}\n  cancel-in-progress: false", release)
        self.assertIn('python3 tools/releases/release_tag.py --output "$RUNNER_TEMP/release-tag.json"', job(release, 'tag'))
        self.assertIn('needs: [tag, ci]', job(release, 'draft'))
        self.assertIn('publish.py --tag "$TAG" --directory build/publish\n', job(release, 'draft'))
        self.assertIn('promote.py --finalize $TAG --open', job(release, 'draft'))

    def test_no_workflow_publishes_a_stable_or_candidate_release(self):
        # Comments and step-summary text may describe the manual command; nothing may run it.
        for path in WORKFLOWS.glob('*.yml'):
            commands = [line for line in path.read_text().splitlines()
                        if not line.lstrip().startswith(('#', 'echo '))]
            with self.subTest(workflow=path.name):
                self.assertFalse([line for line in commands if '--publish' in line or '--draft=false' in line])

    def test_builtin_gdrive_oauth_secrets_are_scoped_to_package_configure_only(self):
        secret_names = ('PUTGD_GDRIVE_OAUTH_CLIENT_ID', 'PUTGD_GDRIVE_OAUTH_CLIENT_SECRET', 'PUTGD_DROPBOX_APP_KEY')
        packages = workflow('package.yml')
        ci = workflow('ci.yml')
        nightly = workflow('nightly.yml')
        release = workflow('release.yml')

        # Reusable workflows declare all built-in OAuth secrets as optional so fork PRs build cleanly without them.
        for wf_name, wf_text in (('package.yml', packages), ('ci.yml', ci)):
            header = wf_text.split('\npermissions:\n', 1)[0]
            with self.subTest(workflow=wf_name):
                for name in secret_names:
                    self.assertRegex(header, rf'{name}:\n\s+description: .+\n\s+required: false')

        # Workflow-level env in package.yml must never carry the OAuth secrets.
        pkg_top_env = packages.split('\nenv:\n', 1)[1].split('\njobs:\n', 1)[0]
        for name in secret_names:
            self.assertNotIn(name, pkg_top_env)

        # Callers forward all OAuth secrets explicitly into ci.yml -> package.yml, and nowhere else.
        for caller, block in (('ci.yml:packages', job(ci, 'packages')),
                              ('nightly.yml:ci', job(nightly, 'ci')),
                              ('release.yml:ci', job(release, 'ci'))):
            with self.subTest(caller=caller):
                for name in secret_names:
                    self.assertIn(f'{name}: ${{{{ secrets.{name} }}}}', block)
        for non_package_job in ('changes', 'images', 'contracts', 'linux', 'sanitizers', 'caches', 'pipewire', 'ci'):
            block = job(ci, non_package_job)
            for name in secret_names:
                self.assertNotIn(name, block)

        # Only native, arch and appimage build steps receive the secrets; sources/sbom/collect never do.
        for pkg_job in ('native', 'arch', 'appimage'):
            block = job(packages, pkg_job)
            for name in secret_names:
                self.assertIn(f'{name}: ${{{{ secrets.{name} }}}}', block)
        for no_secret_job in ('arch-install', 'appimage-sources', 'appimage-pipewire', 'sbom', 'collect'):
            block = job(packages, no_secret_job)
            for name in secret_names:
                self.assertNotIn(name, block)

        # Native workflow step and helper packaging scripts scrub all vars right after CMake configure.
        self.assertIn('unset PUTGD_GDRIVE_OAUTH_CLIENT_ID PUTGD_GDRIVE_OAUTH_CLIENT_SECRET PUTGD_DROPBOX_APP_KEY', job(packages, 'native'))
        build_arch = (ROOT / 'tools/releases/build-arch.sh').read_text()
        for cmd in ('sdk-source.sh', 'provision-sdk.sh', 'provision_runtime.py'):
            self.assertRegex(build_arch, rf'env -u PUTGD_GDRIVE_OAUTH_CLIENT_ID -u PUTGD_GDRIVE_OAUTH_CLIENT_SECRET -u PUTGD_DROPBOX_APP_KEY [^\n]*{re.escape(cmd)}')
        self.assertIn('unset PUTGD_GDRIVE_OAUTH_CLIENT_ID PUTGD_GDRIVE_OAUTH_CLIENT_SECRET PUTGD_DROPBOX_APP_KEY', build_arch)
        self.assertIn('unset PUTGD_GDRIVE_OAUTH_CLIENT_ID PUTGD_GDRIVE_OAUTH_CLIENT_SECRET PUTGD_DROPBOX_APP_KEY',
                      (ROOT / 'tools/releases/build-appimage.sh').read_text())
        arch_py = (ROOT / 'tools/releases/arch.py').read_text()
        self.assertIn("'PUTGD_GDRIVE_OAUTH_CLIENT_SECRET'", arch_py)
        self.assertIn("'PUTGD_DROPBOX_APP_KEY'", arch_py)

        # CMakeLists.txt, cmake/GDrive.cmake and cmake/Dropbox.cmake never cache or pass secrets via -D flags;
        # they write 0600 private worker headers and disable compiler caching for credential-bearing worker targets.
        root_cmake = (ROOT / 'CMakeLists.txt').read_text()
        self.assertIn('unset(${_putgd_oauth_cache_var} CACHE)', root_cmake)
        self.assertIn('PUTGD_DROPBOX_APP_KEY', root_cmake)
        gdrive_cmake = (ROOT / 'cmake/GDrive.cmake').read_text()
        self.assertNotIn('CACHE STRING', gdrive_cmake)
        self.assertNotIn('target_compile_definitions(putgd-gdrive-worker', gdrive_cmake)
        self.assertIn('$ENV{PUTGD_GDRIVE_OAUTH_CLIENT_ID}', gdrive_cmake)
        self.assertIn('$ENV{PUTGD_GDRIVE_OAUTH_CLIENT_SECRET}', gdrive_cmake)
        self.assertIn('GDriveBuiltInOAuth.h', gdrive_cmake)
        self.assertIn('PERMISSIONS OWNER_READ OWNER_WRITE', gdrive_cmake)
        self.assertIn('set_target_properties(putgd-gdrive-worker PROPERTIES CXX_COMPILER_LAUNCHER "")', gdrive_cmake)
        dropbox_cmake = (ROOT / 'cmake/Dropbox.cmake').read_text()
        self.assertNotIn('CACHE STRING', dropbox_cmake)
        self.assertNotIn('target_compile_definitions(putgd-dropbox-worker', dropbox_cmake)
        self.assertIn('$ENV{PUTGD_DROPBOX_APP_KEY}', dropbox_cmake)
        self.assertIn('DropboxBuiltInOAuth.h', dropbox_cmake)
        self.assertIn('PERMISSIONS OWNER_READ OWNER_WRITE', dropbox_cmake)
        self.assertIn('set_target_properties(putgd-dropbox-worker PROPERTIES CXX_COMPILER_LAUNCHER "")', dropbox_cmake)

if __name__ == '__main__':
    unittest.main()
