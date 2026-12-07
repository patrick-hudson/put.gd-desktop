"""Compare the documented schema with fresh production settings; no desktop/cloud effects.

Use the locked tools/mcp environment and PUTGD_APP/PUTGD_CLI build paths.
"""
import copy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
from jsonschema import Draft202012Validator, ValidationError


class ConfigurationSchema(unittest.TestCase):
    def test_capture_defaults_and_explicit_exceptions(self):
        root = Path(__file__).resolve().parents[2]
        schema = json.loads((root / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema)
        document = json.loads((root / 'config/development.example.json').read_text(encoding='utf-8'))
        document['captureDefaults'] = {'destination': 'local', 'profileId': None, 'publicationMode': 'default'}
        for action in document['actions'].values():
            action.update(destination='default', profileId=None, publicationMode='default')
        document['actions']['clipboard']['destination'] = 'local'
        self.assertTrue(validator.is_valid(document))
        missing = copy.deepcopy(document)
        del missing['captureDefaults']
        self.assertFalse(validator.is_valid(missing))
        for key, value in [('destination', 'default'), ('publicationMode', 'invalid'), ('secretKey', 'synthetic')]:
            invalid = copy.deepcopy(document)
            invalid['captureDefaults'][key] = value
            self.assertFalse(validator.is_valid(invalid))
        invalid = copy.deepcopy(document)
        invalid['actions']['region']['profileId'] = 'separate-reference'
        self.assertFalse(validator.is_valid(invalid))

    def test_upload_clipboard_modes_and_legacy_preferences(self):
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema['properties']['preferences'])
        legacy = {'notifications': True, 'launchAtLogin': False}
        self.assertTrue(validator.is_valid(legacy))
        for mode in ('each_link', 'list'):
            self.assertTrue(validator.is_valid(legacy | {'uploadClipboardBehavior': mode}))
        for mode in ('latest', True, None, 42):
            self.assertFalse(validator.is_valid(legacy | {'uploadClipboardBehavior': mode}))
        # #2180: the copied link format, link when omitted.
        for form in ('link', 'markdown', 'html'):
            self.assertTrue(validator.is_valid(legacy | {'linkFormat': form}))
        for form in ('Markdown', 'bbcode', True, None):
            self.assertFalse(validator.is_valid(legacy | {'linkFormat': form}))

    def test_region_selection_modes(self):
        # #629: live by default (omitted), or screenshot_first.
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema['properties']['preferences'])
        legacy = {'notifications': True, 'launchAtLogin': False}
        for mode in ('live', 'screenshot_first'):
            self.assertTrue(validator.is_valid(legacy | {'regionSelectionMode': mode}))
        for mode in ('frozen', 'screenshot', True, None, 1):
            self.assertFalse(validator.is_valid(legacy | {'regionSelectionMode': mode}))

    def test_recording_frame_rate(self):
        # #984: 30 by default (omitted), or 60.
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema['properties']['preferences'])
        legacy = {'notifications': True, 'launchAtLogin': False}
        for rate in (30, 60):
            self.assertTrue(validator.is_valid(legacy | {'recordingFrameRate': rate}))
        for rate in (0, 15, 24, 59, 61, 30.5, '60', None):
            self.assertFalse(validator.is_valid(legacy | {'recordingFrameRate': rate}))

    def test_quick_redact_list(self):
        # #1618: optional word and pattern lists, with the editor's limits; omitted means none.
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema['properties']['preferences'])
        legacy = {'notifications': True, 'launchAtLogin': False}
        self.assertTrue(validator.is_valid(legacy))
        for terms in ([], ['Project Aurora'], ['a' * 100], ['x'] * 200, ['one', 'two words', 'path/like-this']):
            self.assertTrue(validator.is_valid(legacy | {'quickRedactTerms': terms}), terms)
        for terms in ([''], ['x'] * 201, ['two\nlines'], ['carriage\rreturn'], [3], 'word', None, {'0': 'x'}):
            self.assertFalse(validator.is_valid(legacy | {'quickRedactTerms': terms}), terms)
        for patterns in ([], [r'\bJIRA-\d+\b'], [r'(?i)\b[a-z0-9-]+\.corp\.example\b'], ['a' * 500], ['x'] * 50):
            self.assertTrue(validator.is_valid(legacy | {'quickRedactPatterns': patterns}), patterns)
        for patterns in ([''], ['a' * 501], ['x'] * 51, [3], 'pattern', None):
            self.assertFalse(validator.is_valid(legacy | {'quickRedactPatterns': patterns}), patterns)
        # Terms are limited after trimming, so the schema leaves their length to the editor (a word with padding is valid);
        # a pattern is never trimmed, so its 500 code points are exact, also outside the BMP.
        self.assertTrue(validator.is_valid(legacy | {'quickRedactTerms': ['x' + ' ' * 200]}))
        self.assertTrue(validator.is_valid(legacy | {'quickRedactPatterns': ['\U0001F600' * 500]}))
        self.assertFalse(validator.is_valid(legacy | {'quickRedactPatterns': ['\U0001F600' * 501]}))
        self.assertFalse(validator.is_valid(legacy | {'quickRedactPatterns': [' ' * 500 + 'x']}))
        # One line: no line feed, carriage return, U+2028 or U+2029, even at the end of an entry.
        for breaker in ('\n', '\r', '\u2028', '\u2029'):
            for entry in (f'a{breaker}b', f'a{breaker}', f'{breaker}a'):
                self.assertFalse(validator.is_valid(legacy | {'quickRedactTerms': [entry]}), repr(entry))
                self.assertFalse(validator.is_valid(legacy | {'quickRedactPatterns': [entry]}), repr(entry))
        # The schemas keep only loose bounds (raw line breaks, 200 and 1000 characters); the editor applies the
        # full rules, which tests/fixtures/text/redact-validation.json states for both sides.
        table = json.loads((Path(__file__).resolve().parents[1] / 'fixtures/text/redact-validation.json').read_text(encoding='utf-8'))
        for kind, key in (('terms', 'quickRedactTerms'), ('patterns', 'quickRedactPatterns')):
            for row in table[kind]:
                accepted = validator.is_valid(legacy | {key: [row['value']]})
                if row['rule'] == 'lineBreak':
                    self.assertFalse(accepted, (kind, repr(row['value'][:40])))
                elif row['rule'] == 'ok':
                    self.assertTrue(accepted, (kind, row['value'][:40]))
        self.assertTrue(validator.is_valid(legacy | {'quickRedactPatterns': ['(*LIMIT_MATCH=1000000000)a+', '(a+)+', '\\C']}))  # the editor decides what a pattern may do, not the schema

    def test_update_check_preferences(self):
        # #293: optional; check and channel each optional inside it.
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema['properties']['preferences'])
        legacy = {'notifications': True, 'launchAtLogin': False}
        for updates in ({}, {'check': False}, {'channel': 'build'}, {'check': True, 'channel': 'nightly'}, {'channel': 'stable'}):
            self.assertTrue(validator.is_valid(legacy | {'updates': updates}))
        for updates in ({'check': 'yes'}, {'channel': 'beta'}, {'interval': 1}, True, None):
            self.assertFalse(validator.is_valid(legacy | {'updates': updates}))

    def test_appearance_theme_and_reserved_custom_colours(self):
        # #60: theme now; accent and overrides keep their shape for phase 2.
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema['properties']['preferences'])
        legacy = {'notifications': True, 'launchAtLogin': False}
        for theme in ('system', 'dark', 'light'):
            self.assertTrue(validator.is_valid(legacy | {'appearance': {'theme': theme}}))
        full = {'theme': 'system', 'accent': None, 'overrides': {'dark': {}, 'light': {}}}
        self.assertTrue(validator.is_valid(legacy | {'appearance': full}))
        for appearance in ({}, {'theme': 'auto'}, {'theme': 'dark', 'accent': '#123456'},
                           {'theme': 'dark', 'overrides': {'dark': {'accent': '#123456'}, 'light': {}}},
                           {'theme': 'dark', 'overrides': {'dark': {}}}, {'theme': 'dark', 'colour': 'red'}):
            self.assertFalse(validator.is_valid(legacy | {'appearance': appearance}), appearance)

    def test_encrypted_links_setting(self):
        # #2079: a destination's Encrypted links default and its passphrase's own entry.
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        # The profile rules without each provider's own settings schema, which this test doesn't fill in.
        items = {key: value for key, value in schema['properties']['profiles']['items'].items() if key != 'allOf'}
        validator = Draft202012Validator(items | {'$defs': schema['$defs']})
        profile = {'id': 'bucket', 'label': 'Bucket', 'provider': 's3', 'settings': {},
                   'credentials': {'mode': 'keychain', 'reference': 'putgd/bucket'}}
        keychain = {'mode': 'keychain', 'reference': 'putgd/encrypt/bucket'}
        for encrypt in ({'mode': 'off'}, {'mode': 'on'}, {'mode': 'passphrase', 'passphraseCredentials': keychain},
                     {'mode': 'passphrase', 'passphraseCredentials': {'mode': 'session', 'reference': None}}):
            with self.subTest(encrypt=encrypt):
                self.assertTrue(validator.is_valid(profile | {'encrypt': encrypt}))
        for encrypt in ({}, {'mode': 'always'}, {'mode': 'passphrase'}, {'mode': 'on', 'extra': True},
                     {'mode': 'passphrase', 'passphraseCredentials': {'mode': 'keychain', 'reference': ''}},
                     {'mode': 'passphrase', 'passphraseCredentials': {'mode': 'keychain', 'reference': None}},
                     {'mode': 'passphrase', 'passphraseCredentials': {'mode': 'session', 'reference': 'putgd/x'}}):
            with self.subTest(encrypt=encrypt):
                self.assertFalse(validator.is_valid(profile | {'encrypt': encrypt}))
        for provider in ('proton-drive', 'nextcloud'):
            with self.subTest(provider=provider):
                self.assertTrue(validator.is_valid(profile | {'provider': provider, 'encrypt': {'mode': 'off'}}))
                self.assertFalse(validator.is_valid(profile | {'provider': provider, 'encrypt': {'mode': 'on'}}))

    def test_optional_proton_folder_name_keeps_legacy_settings_valid(self):
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema['$defs']['protonSettings'])
        settings = {'accountRootUid': 'a' * 22 + '~' + 'b' * 22,
            'folderUid': 'a' * 22 + '~' + 'c' * 22, 'shareByDefault': True,
            'linkExpirationDays': 0, 'sharePasswordReference': None, 'requestTimeoutMs': 120000}
        self.assertTrue(validator.is_valid(settings))
        settings['folderName'] = 'Synthetic folder – 📁'
        self.assertTrue(validator.is_valid(settings))
        for name in (None, 42, '', 'x' * 256, '\x00', 'Synthetic folder\n', 'Synthetic\nfolder'):
            with self.subTest(name=name):
                self.assertFalse(validator.is_valid(settings | {'folderName': name}))

    def test_optional_recording_route_template_and_limits(self):
        root = Path(__file__).resolve().parents[2]
        schema = json.loads((root / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        validator = Draft202012Validator(schema)
        document = json.loads((root / 'config/development.example.json').read_text(encoding='utf-8'))
        validator.validate(document)
        # Absent record action, template and limits stay valid (older documents).
        recorded = copy.deepcopy(document)
        recorded['actions']['record'] = {'destination': 'local', 'profileId': None, 'shortcut': 'Ctrl+Shift+9'}
        recorded['naming']['recordingTemplate'] = 'Rec-{yyyy}-{uuid}.{ext}'
        recorded['limits']['recordingAnimationSeconds'] = 15
        recorded['limits']['recordingAnimationEdge'] = 640
        validator.validate(recorded)
        inherited = copy.deepcopy(recorded)
        inherited['captureDefaults'] = {'destination': 'local', 'profileId': None, 'publicationMode': 'default'}
        inherited['actions']['record'] = {'destination': 'default', 'profileId': None, 'shortcut': ''}
        validator.validate(inherited)
        # A shortcut-only record entry keeps following the region route; a route needs both fields.
        keyed = copy.deepcopy(document)
        keyed['actions']['record'] = {'shortcut': 'Ctrl+Shift+9'}
        validator.validate(keyed)
        unpaired = copy.deepcopy(document)
        unpaired['actions']['record'] = {'destination': 'local', 'shortcut': ''}
        with self.assertRaises(ValidationError):
            validator.validate(unpaired)
        inherited.pop('captureDefaults')
        self.assertFalse(validator.is_valid(inherited))
        for field, value in (('recordingAnimationSeconds', 0), ('recordingAnimationEdge', 8), ('recordingAnimationSeconds', 'long')):
            invalid = copy.deepcopy(recorded)
            invalid['limits'][field] = value
            self.assertFalse(validator.is_valid(invalid), field)
        invalid = copy.deepcopy(recorded)
        invalid['naming']['recordingTemplate'] = '{bogus}'
        self.assertFalse(validator.is_valid(invalid))
        invalid = copy.deepcopy(recorded)
        invalid['actions']['record'] = {'destination': 'upload', 'profileId': None}
        self.assertFalse(validator.is_valid(invalid))

    def test_production_defaults_templates_and_legacy_fields(self):
        app = os.environ.get('PUTGD_APP')
        cli = os.environ.get('PUTGD_CLI')
        self.assertTrue(app and cli, 'Set PUTGD_APP and PUTGD_CLI to built production binaries')
        schema = json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))
        Draft202012Validator.check_schema(schema)
        validator = Draft202012Validator(schema)
        validator.validate(json.loads((Path(__file__).resolve().parents[2] / 'config/development.example.json').read_text(encoding='utf-8')))
        with tempfile.TemporaryDirectory(prefix='putgd-schema-') as temporary:
            root = Path(temporary)
            runtime = root / 'runtime'
            runtime.mkdir(mode=0o700)
            environment = os.environ | {'QT_QPA_PLATFORM': 'offscreen', 'XDG_RUNTIME_DIR': str(runtime),
                'XDG_CONFIG_HOME': str(root / 'config'), 'XDG_DATA_HOME': str(root / 'data'), 'XDG_STATE_HOME': str(root / 'state'),
                'XDG_SESSION_TYPE': 'unspecified', 'XDG_CURRENT_DESKTOP': 'putgd-schema-fixture'}
            for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS', 'SESSION_MANAGER'):
                environment.pop(key, None)
            socket = runtime / 'putgd/session.sock'
            subprocess.run([sys.executable, str(Path(__file__).resolve().parents[2] / 'tools/diagnostics/check_socket_paths.py'), '--socket', str(socket)], check=True, capture_output=True, text=True)
            with (root / 'resident.log').open('w') as log:
                resident = subprocess.Popen([app, '--background'], env=environment, stdout=log, stderr=log)
                try:
                    deadline = time.monotonic() + 10
                    while not socket.exists() and resident.poll() is None and time.monotonic() < deadline:
                        time.sleep(.02)
                    self.assertTrue(socket.exists(), 'Private resident did not start')
                    result = subprocess.run([cli, '--socket', str(socket), 'settings.get'], env=environment,
                        check=True, capture_output=True, text=True, timeout=20)
                    response = json.loads(result.stdout)
                    self.assertTrue(response['ok'])
                    document = response['result']['document']
                    errors = list(validator.iter_errors(document))
                    self.assertEqual([error.message for error in errors], [])
                    inherited = copy.deepcopy(document)
                    inherited['captureDefaults'] = {'destination': 'local', 'profileId': None, 'publicationMode': 'default'}
                    # Only actions with an output inherit it: Repeat last region and Copy text take a hotkey only.
                    routed = {name for name, rules in schema['properties']['actions']['properties'].items()
                              if 'destination' in rules.get('properties', {})}
                    self.assertNotIn('text', routed)
                    self.assertNotIn('repeat', routed)
                    for name, action in inherited['actions'].items():
                        if name in routed:
                            action.update(destination='default', profileId=None, publicationMode='default')
                    validator.validate(inherited)
                    checked = subprocess.run([cli, '--socket', str(socket), 'settings.validate', json.dumps({'document': inherited})], env=environment,
                        check=True, capture_output=True, text=True, timeout=20)
                    self.assertTrue(json.loads(checked.stdout)['ok'])
                    custom = copy.deepcopy(document)
                    custom['naming']['mode'] = 'template'
                    custom['naming']['fileTemplate'] = 'Share-{name}-{uuid}.{ext}'
                    custom['limits']['pendingImageBytes'] = 33554432
                    self.assertTrue(validator.is_valid(custom))
                    legacy = copy.deepcopy(document)
                    for field in ('fileTemplate', 'captureTemplate', 'imageTemplate', 'textTemplate'):
                        legacy['naming'].pop(field)
                    legacy['limits'].pop('pendingImageBytes')
                    legacy['naming']['mode'] = 'generated'
                    self.assertTrue(validator.is_valid(legacy))
                    for pattern in ('{unknown}.png', '{yyyy.png', 'x/{name}', 'x\\{name}', '', '.', '..', '{name}\n'):
                        with self.subTest(pattern=pattern):
                            invalid = copy.deepcopy(custom)
                            invalid['naming']['captureTemplate'] = pattern
                            self.assertFalse(validator.is_valid(invalid))
                    for value in (0, -1, 1.5, '67108864', 1099511627777):
                        with self.subTest(budget=value):
                            invalid = copy.deepcopy(custom)
                            invalid['limits']['pendingImageBytes'] = value
                            self.assertFalse(validator.is_valid(invalid))
                finally:
                    if resident.poll() is None:
                        resident.terminate()
                    try:
                        resident.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        resident.kill()
                        resident.wait(timeout=5)



class TextHelperProtocolSchema(unittest.TestCase):
    # #2134: every example of the text-job helper protocol is judged by schemas/text-recognition.schema.json
    # as the example says, including the output's engine member.
    def test_helper_protocol_examples(self):
        root = Path(__file__).resolve().parents[2]
        schema = json.loads((root / 'schemas/text-recognition.schema.json').read_text(encoding='utf-8'))
        examples = json.loads((root / 'tests/fixtures/text/helper-protocol.json').read_text(encoding='utf-8'))
        kinds = set()
        for case in examples['cases']:
            kinds.add(case['kind'])
            validator = Draft202012Validator({**schema, '$ref': '#/$defs/helper/$defs/' + case['kind']})
            with self.subTest(case['name']):
                self.assertEqual(validator.is_valid(case['value']), case['valid'])
        self.assertIn('output', kinds)
        self.assertTrue(any('engine' in case['value'] and case['valid'] for case in examples['cases'] if case['kind'] == 'output'))

    # Sol S10: validate the PaddleOCR model lifecycle session IPC request and response schemas.
    def test_text_model_lifecycle_session_schemas(self):
        root = Path(__file__).resolve().parents[2]
        schema = json.loads((root / 'schemas/text-recognition.schema.json').read_text(encoding='utf-8'))

        def validate_def(name, value, expected=True):
            validator = Draft202012Validator({**schema, '$ref': '#/$defs/session/$defs/' + name})
            self.assertEqual(validator.is_valid(value), expected, (name, value, [e.message for e in validator.iter_errors(value)]))

        validate_def('text.status.params', {}, True)
        validate_def('text.status.params', {'verify': True}, True)
        validate_def('text.status.params', {'verify': 'yes'}, False)
        validate_def('text.downloadModel.params', {}, True)
        validate_def('text.downloadModel.params', {'extra': 1}, False)
        validate_def('text.cancelModelDownload.params', {}, True)
        validate_def('text.deleteModel.params', {}, True)

        pack = {
            'id': 'ppocrv6-tiny',
            'name': 'PP-OCRv6 Tiny',
            'license': 'Apache-2.0',
            'languages': ['chi_sim', 'deu', 'eng', 'fra'],
            'totalBytes': 6310176,
            'files': [
                {'name': 'det.onnx', 'bytes': 1780590, 'sha256': 'a' * 64},
            ],
        }
        base_paddle = {
            'engine': 'paddle',
            'available': True,
            'pack': pack,
            'ort': {'available': True, 'probed': True, 'hint': 'Install onnxruntime', 'version': '1.26.0'},
            'model': {'state': 'installed', 'installed': True, 'verified': True, 'bytes': 6310176, 'totalBytes': 6310176, 'missingFiles': [], 'invalidFiles': []},
            'download': {'state': 'installed', 'running': False, 'phase': 'done', 'bytes': 6310176, 'total': 6310176},
        }
        # Representative verified, downloading, cancelled, failed and deleted responses.
        validate_def('text.downloadModel.result', {**base_paddle, 'available': False, 'download': {'state': 'running', 'running': True, 'phase': 'downloading', 'file': 'det.onnx', 'bytes': 1024, 'total': 6310176, 'fileIndex': 0, 'fileCount': 4}}, True)
        validate_def('text.cancelModelDownload.result', {**base_paddle, 'available': False, 'download': {'state': 'cancelled', 'running': False, 'phase': 'cancelled', 'bytes': 1024, 'total': 6310176}}, True)
        validate_def('text.downloadModel.result', {**base_paddle, 'available': False, 'download': {'state': 'failed', 'running': False, 'phase': 'failed', 'bytes': 0, 'total': 6310176, 'error': {'code': 'ocr_model_download_failed', 'message': 'Failed', 'details': {}}}}, True)
        validate_def('text.deleteModel.result', {**base_paddle, 'available': False, 'removed': True, 'model': {'state': 'missing', 'installed': False, 'verified': False, 'bytes': 0, 'totalBytes': 6310176, 'missingFiles': ['det.onnx'], 'invalidFiles': []}}, True)
        validate_def('text.deleteModel.result', base_paddle, False)  # missing required `removed`
        sources = {s: {'available': True} for s in ('region', 'window', 'monitor', 'desktop', 'clipboard', 'file', 'history')}
        validate_def('text.status.result', {
            'available': True,
            'engine': 'paddle',
            'engines': {'tesseract': '5.5.0'},
            'tesseract': {'available': True},
            'paddle': base_paddle,
            'landlockAbi': 5,
            'languages': [{'id': 'eng', 'bytes': 1000, 'kind': 'system'}],
            'sources': sources,
        }, True)


if __name__ == '__main__':
    unittest.main()
