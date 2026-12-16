"""SBOM components come from the packages' own inventories; the policy flags or blocks by channel (#420)."""
import datetime
import copy
import json
import re
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/releases'))
import sbom

LOCK = {'awsSdk': {'repository': 'https://github.com/aws/aws-sdk-cpp.git', 'release': '1.11.907', 'commit': 'a' * 40,
                   'submodules': [{'path': 'crt/aws-crt-cpp', 'commit': 'b' * 40},
                                  {'path': 'crt/aws-crt-cpp/crt/s2n', 'commit': 'c' * 40},
                                  {'path': 'crt/aws-crt-cpp/crt/aws-lc', 'commit': 'd' * 40},
                                  {'path': 'crt/aws-crt-cpp/crt/s2n/tests/cbmc/aws-verification-model-for-libcrypto', 'commit': 'e' * 40}]}}
NOTICES = """put.gd Proton runtime: installed dependency license inventory.

Package: @oven/bun-linux-x64 1.4.2
Classification: embedded-runtime
Declared license: MIT
Integrity: sha512-x

Package: @protontech/openpgp 6.3.1
Classification: bundled-js
Declared license: LGPL-3.0+
Integrity: sha512-y

Package: typescript 5.9.3
Classification: build-only
Declared license: Apache-2.0
Integrity: sha512-z

Package: ky 1.14.3
Classification: bundled-js
Declared license: not declared
Integrity: sha512-w
"""
INVENTORY = {'components': [
    {'id': 'putgd', 'name': 'put.gd', 'version': '26.1023.1058-nightly'},
    {'id': 'ffmpeg', 'name': 'FFmpeg', 'version': '7.1.5', 'license': 'GPL-2.0-or-later',
     'source': {'repository': 'https://github.com/FFmpeg/FFmpeg.git', 'commit': 'f' * 40}},
    {'id': 'qtbase', 'name': 'Qt qtbase', 'version': '6.12.0', 'license': 'LGPL-3.0-only',
     'source': {'repository': 'https://github.com/qt/qtbase.git', 'commit': '1' * 40},
     'embedded': [{'name': 'LibPNG', 'version': '1.6.47', 'license': 'libpng-2.0'},
                  {'name': 'PCRE2', 'version': '10.45', 'license': 'BSD-3-Clause'},
                  {'name': 'PCRE2 - Stack-less Just-In-Time Compiler', 'version': '10.45'},
                  {'name': 'Unicode Common Locale Data Repository (CLDR)', 'version': 'v46.1'},
                  {'name': 'Anti-aliasing rasterizer from FreeType 2', 'version': 'unknown'}]},
    {'id': 'qtkeychain', 'name': 'QtKeychain', 'version': '8eac9889775c',
     'source': {'repository': 'https://github.com/frankosterfeld/qtkeychain.git', 'commit': '8eac9889775ca45c106d077bb0d3744754a1570a'}},
    {'id': 'aws-sdk-cpp', 'name': 'AWS SDK', 'version': '1.11.907'},
    {'id': 'proton-helper', 'name': 'Proton helper', 'version': 'x'},
    {'id': 'ubuntu:libssl3t64', 'name': 'libssl3t64', 'version': '3.0.13-0ubuntu3.6', 'license': 'Apache-2.0',
     'source': {'distribution': 'Ubuntu 24.04', 'sourcePackage': 'openssl', 'sourceVersion': '3.0.13-0ubuntu3.6'}},
    {'id': 'ubuntu:libx264-164', 'name': 'libx264-164', 'version': '2:0.164.3108+git31e19f9-1',
     'source': {'distribution': 'Ubuntu 24.04', 'sourcePackage': 'x264', 'sourceVersion': '2:0.164.3108+git31e19f9-1'}},
    {'id': 'ubuntu:zlib1g', 'name': 'zlib1g', 'version': '1:1.3.dfsg-3.1ubuntu2.1',
     'source': {'distribution': 'Ubuntu 24.04', 'sourcePackage': 'zlib', 'sourceVersion': '1:1.3.dfsg-3.1ubuntu2.1'}},
]}


def properties(item):
    return {prop['name']: prop['value'] for prop in item['properties']}


class Components(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='pgsbom-')
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        for path, body in (('usr/share/doc/putgd/bundled-components.json', json.dumps(INVENTORY)),
                           ('usr/share/putgd/dependency-lock.json', json.dumps(LOCK)),
                           ('usr/libexec/putgd/proton/THIRD-PARTY-NOTICES.txt', NOTICES)):
            (self.root / path).parent.mkdir(parents=True, exist_ok=True)
            (self.root / path).write_text(body)

    def by_name(self, components):
        return {item['name']: item for item in components}


    def test_paddle_pack_revisions_match_the_helper_in_native_and_appimage_notices(self):
        doc = self.root / 'usr/share/doc/putgd'
        (doc / 'paddleocr-LICENSE').write_text('Apache-2.0')
        manifest = (sbom.ROOT / 'src/core/PaddleModelManifest.h').read_text()
        spec = json.loads((sbom.ROOT / 'packaging/appimage/components.json').read_text())
        app = next(item for item in spec['components'] if item['id'] == 'putgd')
        self.assertIn('usr/share/doc/putgd/paddleocr-LICENSE', app['noticeFiles'])
        for components, notices in (
                (sbom.native_components, (sbom.ROOT / 'packaging/linux/runtime-notices.txt.in').read_text()),
                (sbom.appimage_components, '\n'.join(item['name'] for item in app['embedded']))):
            (doc / 'runtime-notices.txt').write_text(notices)
            entries = self.by_name(components(self.root))
            for name in ('PP-OCRv6_tiny_det_onnx', 'PP-OCRv6_tiny_rec_onnx'):
                model = entries[name]
                self.assertIn(f"{name}/resolve/{model['version']}/", manifest)
                self.assertEqual(model['licenses'], [{'expression': 'Apache-2.0'}])
                self.assertEqual(properties(model)['putgd:embeddedIn'], 'putgd-ocr')

    def test_disposition_fingerprint_uses_actual_bytes_and_rejects_added_tools(self):
        for identifier, library, tool in [('ffmpeg', 'libavcodec.so.61', 'ffmpeg'),
                                           ('icu', 'libicuuc.so.73', 'genrb')]:
            with self.subTest(component=identifier):
                name = 'usr/lib/' + library
                path = self.root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'synthetic original library')
                item = {'id': identifier, 'files': [name]}
                before = dict(sbom.appimage_scope_properties(self.root, item))
                self.assertEqual(before['putgd:toolsAbsent'], 'true')
                path.write_bytes(b'synthetic changed build/configuration')
                after = dict(sbom.appimage_scope_properties(self.root, item))
                self.assertNotEqual(before['putgd:filesSha256'], after['putgd:filesSha256'])
                executable = self.root / 'usr/bin' / tool
                executable.parent.mkdir(parents=True, exist_ok=True)
                executable.write_bytes(b'synthetic tool')
                self.assertEqual(dict(sbom.appimage_scope_properties(self.root, item))['putgd:toolsAbsent'], 'false')
                executable.unlink()
        (self.root / 'usr/lib/libicutu.so.73').write_bytes(b'synthetic tool utility library')
        self.assertEqual(dict(sbom.appimage_scope_properties(self.root, item))['putgd:toolsAbsent'], 'false')

    def test_embedded_harfbuzz_scope_binds_qt_commit_library_bytes_and_absent_wasm_shaper(self):
        gui = self.root / 'usr/lib/libQt6Gui.so.6'
        gui.parent.mkdir(parents=True, exist_ok=True)
        gui.write_bytes(b'synthetic Qt GUI with hb_shape and 14.5.0')
        module = {'id': 'qtbase', 'source': {'commit': '1' * 40}, 'files': ['usr/lib/libQt6Core.so.6', 'usr/lib/libQt6Gui.so.6']}
        entry = {'name': 'HarfBuzz-NG', 'version': '14.5.0', 'usedBy': ['libQt6Gui.so.6']}
        before = dict(sbom.embedded_scope_properties(self.root, module, entry))
        self.assertEqual(before, {'putgd:commit': '1' * 40, 'putgd:filesSha256': sbom.files_digest(self.root, ['usr/lib/libQt6Gui.so.6']),
                                  'putgd:toolsAbsent': 'true'})
        # Only HarfBuzz gets this scope; other attributions keep their plain records.
        self.assertEqual(sbom.embedded_scope_properties(self.root, module, {'name': 'LibPNG', 'usedBy': ['libQt6Gui.so.6']}), [])
        gui.write_bytes(b'synthetic rebuilt Qt GUI')
        self.assertNotEqual(dict(sbom.embedded_scope_properties(self.root, module, entry))['putgd:filesSha256'],
                            before['putgd:filesSha256'])
        for marker in sbom.WASM_SHAPER_MARKERS:
            with self.subTest(marker=marker):
                gui.write_bytes(b'synthetic Qt GUI\0' + marker + b'\0(ii$*)\0')
                self.assertEqual(dict(sbom.embedded_scope_properties(self.root, module, entry))['putgd:toolsAbsent'], 'false')
        gui.write_bytes(b'synthetic Qt GUI')
        for runtime in ('usr/lib/libiwasm.so', 'usr/lib/libvmlib.a'):
            with self.subTest(runtime=runtime):
                (self.root / runtime).write_bytes(b'synthetic WAMR')
                self.assertEqual(dict(sbom.embedded_scope_properties(self.root, module, entry))['putgd:toolsAbsent'], 'false')
                (self.root / runtime).unlink()
        self.assertEqual(dict(sbom.embedded_scope_properties(self.root, module, entry))['putgd:toolsAbsent'], 'true')
        with self.assertRaisesRegex(ValueError, 'missing from its Qt module'):
            sbom.embedded_scope_properties(self.root, module, {**entry, 'usedBy': ['libQt6Gui.so.6', 'libQt6Widgets.so.6']})
        gui.unlink()
        with self.assertRaises(ValueError):
            sbom.embedded_scope_properties(self.root, module, entry)

    def test_appimage_harfbuzz_component_matches_its_scope_only_while_the_evidence_holds(self):
        gui = self.root / 'usr/lib/libQt6Gui.so.6'
        gui.parent.mkdir(parents=True, exist_ok=True)
        gui.write_bytes(b'synthetic Qt GUI')
        inventory = copy.deepcopy(INVENTORY)
        qtbase = next(item for item in inventory['components'] if item['id'] == 'qtbase')
        qtbase['files'] = ['usr/lib/libQt6Gui.so.6']
        qtbase['embedded'].append({'name': 'HarfBuzz-NG', 'version': '14.5.0', 'license': 'MIT', 'usedBy': ['libQt6Gui.so.6']})
        (self.root / 'usr/share/doc/putgd/bundled-components.json').write_text(json.dumps(inventory))
        harfbuzz = self.by_name(sbom.appimage_components(self.root))['harfbuzz']
        self.assertEqual(harfbuzz['cpe'], 'cpe:2.3:a:harfbuzz_project:harfbuzz:14.5.0:*:*:*:*:*:*:*')
        props = properties(harfbuzz)
        self.assertEqual(props['putgd:embeddedIn'], 'qtbase')
        policy = {'schemaVersion': 2, 'severities': ['Critical', 'High'], 'requireFix': True,
                  'block': {'development': False, 'nightly': False, 'stable': True},
                  'ignore': [{'id': 'CVE-2026-113679', 'component': 'harfbuzz', 'reason': 'WASM shaper not built',
                              'expires': '2027-01-29', 'scope': 'hb'}],
                  'scopes': {'hb': {'package': 'appimage', 'component': 'harfbuzz', 'version': '14.5.0',
                                    'properties': {key: props[key] for key in ('putgd:commit', 'putgd:filesSha256', 'putgd:toolsAbsent')}}}}
        finding = {'id': 'CVE-2026-113679', 'severity': 'High', 'aliases': [], 'component': 'harfbuzz', 'version': '14.5.0',
                   'origin': 'bundled', 'fixState': 'fixed', 'fixedIn': ['15.0.0'], 'package': 'appimage', 'properties': props}
        today = datetime.date(2026, 11, 1)
        items = [dict(finding)]
        sbom.classify(items, policy, 'stable', today)
        self.assertEqual(items[0]['status'], 'accepted until 2027-01-29')
        gui.write_bytes(b'synthetic Qt GUI\0font_glyph_to_string\0')
        changed = properties(self.by_name(sbom.appimage_components(self.root))['harfbuzz'])
        items = [{**finding, 'properties': changed}]
        sbom.classify(items, policy, 'stable', today)
        self.assertEqual(items[0]['status'], 'blocking (acceptance scope mismatch)')

    def test_embedded_sqlite_scope_binds_driver_bytes_and_absent_session_extension(self):
        driver = self.root / 'usr/plugins/sqldrivers/libqsqlite.so'
        driver.parent.mkdir(parents=True, exist_ok=True)
        driver.write_bytes(b'synthetic driver\0ENABLE_FTS5\0')
        module = {'id': 'qtbase', 'source': {'commit': '1' * 40}, 'files': ['usr/lib/libQt6Sql.so.6', 'usr/plugins/sqldrivers/libqsqlite.so']}
        entry = {'name': 'SQLite', 'version': '3.53.4', 'usedBy': ['libqsqlite.so']}
        before = dict(sbom.embedded_scope_properties(self.root, module, entry))
        self.assertEqual(before, {'putgd:commit': '1' * 40, 'putgd:toolsAbsent': 'true',
                                  'putgd:filesSha256': sbom.files_digest(self.root, ['usr/plugins/sqldrivers/libqsqlite.so'])})
        for marker in sbom.SQLITE_SESSION_MARKERS:
            with self.subTest(marker=marker):
                driver.write_bytes(b'synthetic driver\0' + marker + b'\0')
                self.assertEqual(dict(sbom.embedded_scope_properties(self.root, module, entry))['putgd:toolsAbsent'], 'false')
        driver.write_bytes(b'synthetic rebuilt driver')
        self.assertNotEqual(dict(sbom.embedded_scope_properties(self.root, module, entry))['putgd:filesSha256'],
                            before['putgd:filesSha256'])
        with self.assertRaisesRegex(ValueError, 'Embedded SQLite library missing'):
            sbom.embedded_scope_properties(self.root, module, {**entry, 'usedBy': ['libqsqlcipher.so']})

    def test_put_gd_stays_out_of_the_sqlite_code_its_disposition_rules_out(self):
        # The FTS5 CVEs in policy.json are accepted because put.gd never reaches FTS5
        # and opens only its own history database (#1210). Changing that revokes them.
        sources = [path for path in (sbom.ROOT / 'src').rglob('*') if path.suffix in ('.cpp', '.h')]
        self.assertTrue(sources)
        connections = []
        for path in sources:
            text = path.read_text(errors='replace')
            self.assertIsNone(re.search(r'\bfts[345]\b|VIRTUAL\s+TABLE|\bATTACH\s+(?:DATABASE\b|[\x27"?:@$])|load_extension|sqlite3changeset|sqlite3session',
                                        text, re.IGNORECASE), path)
            connections += [path.name] * text.count('"QSQLITE"')
        self.assertEqual(connections, ['HistoryStore.cpp'])

    def test_disposition_fingerprint_rejects_missing_or_external_files(self):
        for name in ['usr/lib/missing.so', '../outside']:
            with self.subTest(name=name), self.assertRaises(ValueError):
                sbom.appimage_scope_properties(self.root, {'id': 'icu', 'files': [name]})


class Policy(unittest.TestCase):
    def finding(self, **values):
        return {'id': 'CVE-2026-1', 'severity': 'High', 'aliases': [], 'component': 'libpng', 'version': '1.6.47',
                'origin': 'bundled', 'fixState': 'fixed', 'fixedIn': ['1.6.56'], 'package': 'appimage', **values}

    def policy(self, ignore=()):
        return {'schemaVersion': 1, 'severities': ['Critical', 'High'], 'requireFix': True,
                'block': {'development': False, 'nightly': False, 'stable': True}, 'ignore': list(ignore)}


    def test_only_fixable_serious_bundled_findings_flag_and_stable_blocks(self):
        today = datetime.date(2026, 10, 23)
        items = [self.finding(), self.finding(id='CVE-2026-2', fixState='not-fixed', fixedIn=[]),
                 self.finding(id='CVE-2026-3', severity='Medium'), self.finding(id='CVE-2026-4', origin='distro'),
                 self.finding(id='CVE-2026-5', origin='bundled-distro')]
        self.assertFalse(sbom.classify(items, self.policy(), 'nightly', today))
        self.assertEqual([item['status'] for item in items], ['flagged', 'reported', 'reported', 'reported', 'flagged'])
        self.assertTrue(sbom.classify(items, self.policy(), 'stable', today))
        self.assertEqual(items[0]['status'], 'blocking')

    def test_accepted_findings_until_expiry_by_id_or_alias(self):
        rule = {'id': 'CVE-2026-1', 'component': 'libpng', 'reason': 'decoder not built', 'expires': '2026-11-01'}
        items = [self.finding(), self.finding(id='GHSA-xxxx', aliases=['CVE-2026-1']), self.finding(component='sqlite')]
        sbom.classify(items, self.policy([rule]), 'stable', datetime.date(2026, 10, 23))
        self.assertEqual([item['status'] for item in items], ['accepted until 2026-11-01', 'accepted until 2026-11-01', 'blocking'])
        sbom.classify(items, self.policy([rule]), 'stable', datetime.date(2026, 11, 2))
        self.assertEqual(items[0]['status'], 'blocking (acceptance expired 2026-11-01)')

    def test_policy_requires_reason_and_expiry(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / 'policy.json'
            for rule in ({'id': 'CVE-1', 'component': 'x', 'expires': '2026-11-01'},
                         {'id': 'CVE-1', 'component': 'x', 'reason': ' ', 'expires': '2026-11-01'},
                         {'id': 'CVE-1', 'component': 'x', 'reason': 'r', 'expires': 'soon'}):
                path.write_text(json.dumps(self.policy([rule])))
                with self.assertRaises(ValueError):
                    sbom.load_policy(path)

    def test_policy_requires_complete_upstream_advisory_acceptances(self):
        complete = {'id': 'GHSA-1', 'component': 'bun', 'version': '1.4.4', 'helperSha256': 'a' * 64, 'reason': 'r',
                    'expires': '2027-01-15', 'issue': 1, 'evidence': 'packaging/sbom/dispositions/1.json'}
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / 'policy.json'
            for rule in ([{k: v for k, v in complete.items() if k != key} for key in complete]
                         + [{**complete, 'reason': ' '}, {**complete, 'expires': 'soon'}, {**complete, 'scope': 'any'},
                            {**complete, 'helperSha256': 'A' * 64}, {**complete, 'issue': '1'},
                            {**complete, 'evidence': '../secret.json'}]):
                path.write_text(json.dumps({**self.policy([]), 'upstreamAdvisories': [rule]}))
                with self.subTest(rule=rule), self.assertRaises(ValueError):
                    sbom.load_policy(path)
            path.write_text(json.dumps({**self.policy([]), 'upstreamAdvisories': [complete]}))
            self.assertEqual(sbom.load_policy(path)['upstreamAdvisories'], [complete])

    def scoped_policy(self):
        policy = self.policy([{'id': 'CVE-2026-1', 'component': 'libpng', 'reason': 'synthetic audited build',
                               'expires': '2027-01-21', 'scope': 'audited'}])
        policy['schemaVersion'] = 2
        policy['scopes'] = {'audited': {'package': 'appimage', 'component': 'libpng', 'version': '1.6.47',
                                       'properties': {'putgd:commit': 'a' * 40, 'putgd:filesSha256': 'b' * 64,
                                                      'putgd:toolsAbsent': 'true'}}}
        return policy

    def test_scoped_acceptance_is_bound_to_package_version_commit_and_actual_build(self):
        policy = self.scoped_policy()
        props = policy['scopes']['audited']['properties']
        original = self.finding(properties=props.copy())
        cases = [self.finding(properties=props.copy(), package='debian13'),
                 self.finding(properties=props.copy(), version='1.6.48'), self.finding(),
                 self.finding(properties=props.copy(), id='CVE-2026-NEW')]
        for key, value in [('putgd:commit', 'c' * 40), ('putgd:filesSha256', 'd' * 64), ('putgd:toolsAbsent', 'false')]:
            cases.append(self.finding(properties={**props, key: value}))
        sbom.classify([original, *cases], policy, 'stable', datetime.date(2026, 10, 24))
        self.assertEqual(original['status'], 'accepted until 2027-01-21')
        self.assertEqual(original['acceptance']['scope'], 'audited')
        self.assertTrue(all(item['status'].startswith('blocking') for item in cases))
        sbom.classify([original], policy, 'stable', datetime.date(2027, 1, 22))
        self.assertEqual(original['status'], 'blocking (acceptance expired 2027-01-21)')
        self.assertNotIn('acceptance', original)

    def test_scoped_policy_rejects_incomplete_or_mismatched_guards(self):
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / 'policy.json'
            mutations = [lambda p: p['ignore'][0].update(scope='unknown'),
                         lambda p: p.update(schemaVersion=1),
                         lambda p: p['ignore'][0].pop('scope'),
                         lambda p: p['scopes']['audited'].pop('version'),
                         lambda p: p['scopes']['audited'].update(component='ffmpeg'),
                         lambda p: p['scopes']['audited']['properties'].pop('putgd:filesSha256'),
                         lambda p: p['scopes']['audited']['properties'].update({'putgd:commit': 'not-a-commit'})]
            for mutate in mutations:
                policy = copy.deepcopy(self.scoped_policy())
                mutate(policy)
                path.write_text(json.dumps(policy))
                with self.subTest(policy=policy), self.assertRaises(ValueError):
                    sbom.load_policy(path)

    def test_findings_take_scope_evidence_from_sbom_not_scanner_claims(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            bom, scan = root / 'bom.json', root / 'scan.json'
            props = self.scoped_policy()['scopes']['audited']['properties']
            bom.write_text(json.dumps({'metadata': {'component': {'properties': [{'name': 'putgd:label', 'value': 'appimage'}]}},
                                       'components': [sbom.component('libpng', '1.6.47', 'pkg:generic/libpng@1.6.47', 'bundled',
                                                                      properties=list(props.items()))]}))
            scan.write_text(json.dumps({'matches': [{'artifact': {'name': 'libpng', 'version': '1.6.47',
                                                                  'properties': {'putgd:filesSha256': 'forged'}},
                                                     'vulnerability': {'id': 'CVE-2026-1', 'severity': 'High'}}]}))
            self.assertEqual(sbom.findings(bom, scan)[0]['properties']['putgd:filesSha256'], props['putgd:filesSha256'])

    def test_repository_policy_and_tool_lock_are_valid(self):
        policy = sbom.load_policy()
        self.assertEqual(policy['schemaVersion'], 2)
        self.assertTrue(policy['block']['stable'])
        self.assertTrue(policy['requireFix'])
        self.assertEqual(policy['severities'], ['Critical', 'High'])
        self.assertFalse(policy['block']['nightly'])
        evidence = json.loads((sbom.ROOT / 'packaging/sbom/dispositions/511.json').read_text())
        self.assertEqual(evidence['scopeFingerprints'], policy['scopes'])
        inputs = json.loads((sbom.ROOT / 'packaging/appimage/tools.lock.json').read_text())['buildInputs']
        for scope in policy['scopes'].values():
            if scope['component'] in ('harfbuzz', 'sqlite'):
                # Embedded in the official Qt binaries: bound to the locked Qt and its qtbase commit.
                item = next(item for item in inputs['qtLicenseSources'] if item['repository'].endswith('/qtbase.git'))
                self.assertEqual(evidence[scope['component']]['qt'], inputs['qt'], 'Qt changes require embedded disposition reassessment')
                self.assertEqual(item['release'], inputs['qt'])
                self.assertEqual(scope['version'], evidence[scope['component']]['version'])
                self.assertEqual(scope['properties']['putgd:commit'], evidence[scope['component']]['qtSource']['commit'])
            else:
                item = inputs[scope['component']]
                self.assertEqual(scope['version'], item['release'])
            self.assertEqual(scope['properties']['putgd:commit'], item['commit'])
        if any(scope['component'] == 'ffmpeg' for scope in policy['scopes'].values()):
            configure = json.loads((sbom.ROOT / 'packaging/appimage/media.json').read_text())['ffmpeg']['configure']
            self.assertEqual(evidence['ffmpeg']['configuredComponents'], configure,
                             'FFmpeg configure changes require disposition reassessment')
        for entry in policy['ignore']:
            self.assertIn(entry['scope'], policy['scopes'])
            self.assertEqual(entry['evidence'], 'packaging/sbom/dispositions/511.json')
        bun = json.loads((sbom.ROOT / 'tools/proton/runtime-lock.json').read_text())['bunVersion']
        for entry in policy.get('upstreamAdvisories', []):
            # An acceptance names one embedded Bun; a Bun change must remove or reassess it.
            self.assertEqual((entry['component'], entry['version']), ('bun', bun))
            helper = json.loads((sbom.ROOT / 'tools/proton/notices/SOURCES.json').read_text())['helperSha256']
            self.assertEqual(entry['helperSha256'], helper, 'A helper change requires advisory reassessment')
            evidence = json.loads((sbom.ROOT / entry['evidence']).read_text())
            self.assertEqual((evidence['id'], evidence['version'], evidence['method']['helperSha256']),
                             (entry['id'], entry['version'], entry['helperSha256']))
        lock = json.loads(sbom.TOOLS_LOCK.read_text())
        self.assertEqual({tool['name'] for tool in lock['tools']}, {'syft', 'grype'})
        for tool in lock['tools']:
            self.assertRegex(tool['sha256'], r'^[0-9a-f]{64}$')
            self.assertTrue(tool['url'].startswith('https://github.com/' + tool['repository'] + '/releases/download/' + tool['release'] + '/'))


if __name__ == '__main__':
    unittest.main()
