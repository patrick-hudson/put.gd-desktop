"""Official SDK / production CLI contract tests; synthetic local IPC only.

Run with PUTGD_CLI pointing at the built production binary. No desktop/cloud proof.
"""
import asyncio
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.error
import urllib.request
import zipfile
import zlib

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client
from share_mcp.server import CliAdapter, create_server, safe_commands


def synthetic_png() -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return len(data).to_bytes(4, 'big') + kind + data + zlib.crc32(kind + data).to_bytes(4, 'big')
    header = (2).to_bytes(4, 'big') + (1).to_bytes(4, 'big') + bytes([8, 2, 0, 0, 0])
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) +
            chunk(b'IDAT', zlib.compress(b'\x00' + bytes(6))) + chunk(b'IEND', b''))


class AdapterTests(unittest.IsolatedAsyncioTestCase):
    async def test_history_preview_consent(self):
        from unittest.mock import AsyncMock
        adapter = CliAdapter('/does/not/exist')
        adapter.call = AsyncMock(return_value={'ok': True})
        server = create_server(adapter)
        for params in [{'action': 'clearAll'}, {'action': 'clearDetails'}, {'action': 'restore'},
                       {'action': 'refresh'}, {'action': 'scan', 'allow_remote': True}]:
            await server.call_tool('history_preview_storage', params)
        adapter.call.assert_not_awaited()
        await server.call_tool('history_preview_storage', {'action': 'restore', 'job_id': 'scan-1'})
        adapter.call.assert_awaited_with('history.previews', {'action': 'restore', 'jobId': 'scan-1'})
        await server.call_tool('history_preview_storage', {'action': 'refresh', 'id': 'entry', 'allow_remote': True})
        adapter.call.assert_awaited_with('history.previews', {'action': 'refresh', 'id': 'entry', 'allowRemote': True})

    async def test_review_annotations(self):
        from unittest.mock import AsyncMock
        adapter = CliAdapter('/does/not/exist')
        adapter.call = AsyncMock(return_value={'ok': True})
        server = create_server(adapter)
        args = {'id': 'synthetic-operation'}
        for action, fields in [('armAnnotation', {'kind': 'highlighter'}),
                               ('placeAnnotation', {'annotation': {'rect': [20, 10, 60, 32]}}),
                               ('updateAnnotation', {'annotation': {'color': '#ffcc00'}})]:
            request = dict(args, action=action, **fields)
            await server.call_tool('drive_recording_review', request)
            adapter.call.assert_awaited_with('recording.review', request)
        adapter.call.reset_mock()
        for fields in [{'action': 'armAnnotation', 'kind': 'solid'}, {'action': 'placeAnnotation'},
                       {'action': 'updateAnnotation', 'annotation': {'kind': 'blur'}}]:
            await server.call_tool('drive_recording_review', dict(args, **fields))
        for patch in [{'size': True}, {'size': 0}, {'color': 123}, {'color': '#xyzxyz'},
                      {'points': [[False, 1]]}, {'points': [0, 1]}, {'rect': [1, 2, 3, '4']},
                      {'rect': [1, 2, 0, 4]}, {'text': 123}, {'text': 'a\nb'}, {'text': '🙂' * 251}]:
            await server.call_tool('drive_recording_review', dict(args, action='updateAnnotation', annotation=patch))
        adapter.call.assert_not_awaited()

    async def test_invalid_input_never_spawns_cli(self):
        # What an agent must never get through: an action outside the list, a secret
        # written through a configuration patch, a delete without its acknowledgement,
        # an update from an image of its choosing.
        adapter = CliAdapter('/does/not/exist')
        server = create_server(adapter)
        for name, args in [
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['email']}, {'op': 'undo'}]}),
            # #1618: terms and patterns need the list category, stay inside their limits, and never carry a line break.
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['email'], 'terms': ['Project Aurora']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'terms': []}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'terms': ['a\nb']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'terms': ['x'] * 201}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'terms': ['x' * 101]}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'patterns': ['x'] * 51}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'patterns': ['x' * 501]}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'patterns': [3]}]}),
            # The editor's rules, counted in code points: one line (even U+2028 and U+2029), a letter or digit in a word.
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'terms': ['a\u2028b']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'terms': ['...']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'terms': ['\U0001F600' * 100 + 'x']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'patterns': ['a\u2029b']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'patterns': ['a\rb']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['list'], 'patterns': ['x' * 500 + '\n']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['username']}]}),
            ('edit_image', {'id': 'synthetic-operation', 'commands': [{'op': 'redactText', 'categories': ['email', 'phone', 'ip', 'card', 'key', 'name', 'list', 'email']}]}),
            ('perform_action', {'action': 'shell'}),
            # #2180: only the three link formats.
            ('copy_history_link', {'id': 'synthetic-entry', 'format': 'bbcode'}),
            ('copy_history_links', {'ids': ['synthetic-entry'], 'format': 'Markdown'}),
            ('delete_history_uploads', {'ids': [], 'acknowledgement': ''}),
            ('setup_shortener', {'action': 'test', 'shortener_id': 's', 'expected_revision': 'r', 'definition': {'id': 's', 'token': 'inline'}}),
            ('perform_action', {'action': 'shorten', 'encrypt': True}),
            ('perform_action', {'action': 'shorten', 'delay_seconds': 3}),
            ('setup_shortener', {'action': 'store', 'shortener_id': 's', 'expected_revision': 'r'}),
            ('setup_shortener', {'action': 'store', 'shortener_id': 's', 'expected_revision': 'r', 'key_file': 'inline'}),
            ('patch_configuration', {'patch': {'shorteners': [{'apiKey': 'synthetic'}]}, 'expected_revision': 'r'}),
            ('patch_configuration', {'patch': {'shorteners': [{'signature': 'synthetic'}]}, 'expected_revision': 'r'}),
            ('patch_configuration', {'patch': {'accessKey': 'synthetic'}, 'expected_revision': 'r'}),
            ('patch_configuration', {'patch': {'captureDefaults': {'accessKey': 'synthetic'}}, 'expected_revision': 'r'}),
            ('install_update', {'confirm': True, 'image': '/tmp/x.AppImage'}),
            # #1678: the Cloudflare R2 form takes only its own fields, each action only what it needs.
            ('drive_r2_destination', {'action': 'set', 'field': 'endpoint', 'value': 'https://example.com'}),
            ('drive_r2_destination', {'action': 'set', 'field': 'bucket'}),
            ('drive_r2_destination', {'action': 'paste'}),
            ('drive_r2_destination', {'action': 'inspect', 'text': 'https://example.com'}),
            ('drive_r2_destination', {'action': 'inspect', 'text': ''}),
            ('drive_r2_destination', {'action': 'inspect', 'text': '\x00'}),
            ('drive_r2_destination', {'action': 'move', 'profile_id': '\x00', 'label': '\x00'}),
            ('drive_r2_destination', {'action': 'move', 'label': 'Lab'}),
            ('drive_r2_destination', {'action': 'add'}),
            # #1872: the Nextcloud and WebDAV form takes only its own fields.
            ('drive_dav_destination', {'action': 'set', 'field': 'password', 'value': 'x'}),
            ('drive_dav_destination', {'action': 'add', 'label': 'Lab', 'provider': 's3'}),
            ('drive_dav_destination', {'action': 'signIn', 'value': 'x'}),
            ('drive_r2_destination', {'action': 'add', 'label': 'Lab', 'profile_id': 'lab'}),
            ('drive_r2_destination', {'action': 'set', 'field': 'advanced', 'value': 'half'}),
            ('drive_r2_destination', {'action': 'set', 'field': 'bucket', 'value': 'x' * 2049}),
            # A field an action does not take is omitted, never sent as null.
            ('drive_r2_destination', {'action': 'inspect', 'field': None}),
            ('drive_r2_destination', {'action': 'move', 'text': None}),
            ('drive_r2_destination', {'action': 'set', 'field': 'bucket', 'value': None}),
            # #1871: the SFTP form and its setup steps take only their own fields; secrets never travel through either.
            ('drive_sftp_destination', {'action': 'set', 'field': 'password', 'value': 'x'}),
            ('drive_sftp_destination', {'action': 'trust'}),
            ('drive_sftp_destination', {'action': 'inspect', 'fingerprint': 'ED25519 SHA256:x'}),
            ('drive_sftp_destination', {'action': 'paste', 'text': 'x' * 4097}),
            ('sftp_destination_setup', {'action': 'trust', 'profile_id': 'lab', 'expected_revision': 'r'}),
            ('sftp_destination_setup', {'action': 'resolve', 'profile_id': 'lab', 'expected_revision': 'r', 'folder': '/srv'}),
            ('sftp_destination_setup', {'action': 'storeCredentials', 'profile_id': 'lab', 'expected_revision': 'r'}),
            # #1892: the SSH key file is a path set like the other fields, never null, never longer than 4096.
            ('drive_sftp_destination', {'action': 'set', 'field': 'keyFile', 'value': None}),
            ('drive_sftp_destination', {'action': 'set', 'field': 'keyFile', 'value': '/k' * 2049}),
            ('drive_file_dialog', {'dialog': 'sftpKey', 'action': 'open', 'field': 'root'}),
            # #2339: the GCS form never accepts credentials or unknown fields.
            ('drive_gcs_destination', {'action': 'set', 'field': 'serviceAccountJson', 'value': '{}'}),
            ('drive_gcs_destination', {'action': 'set', 'field': 'bucket', 'value': None}),
            ('drive_gcs_destination', {'action': 'add'}),
            ('drive_gcs_destination', {'action': 'inspect', 'field': 'bucket'}),
            ('drive_file_dialog', {'dialog': 'gcsKey', 'action': 'open', 'field': 'root'}),
            # #2346: the Google Drive form never accepts OAuth secrets/tokens or unknown fields.
            ('drive_gdrive_destination', {'action': 'set', 'field': 'oauthClientJson', 'value': '{}'}),
            ('drive_gdrive_destination', {'action': 'set', 'field': 'folderId', 'value': None}),
            ('drive_gdrive_destination', {'action': 'add'}),
            ('drive_gdrive_destination', {'action': 'createFolder'}),
            ('drive_gdrive_destination', {'action': 'inspect', 'field': 'folderId'}),
            ('drive_dropbox_destination', {'action': 'set', 'field': 'appKey', 'value': 'secret'}),
            ('drive_dropbox_destination', {'action': 'set', 'field': 'folderPath', 'value': None}),
            ('drive_dropbox_destination', {'action': 'add'}),
            ('drive_dropbox_destination', {'action': 'createFolder'}),
            ('drive_dropbox_destination', {'action': 'inspect', 'field': 'folderPath'}),
            # The Uguu form takes only its own fields: no credentials, no null, no other switch value.
            ('drive_uguu_destination', {'action': 'set', 'field': 'userhash', 'value': 'secret'}),
            ('drive_uguu_destination', {'action': 'set', 'field': 'server', 'value': None}),
            ('drive_uguu_destination', {'action': 'set', 'field': 'allowInsecureHttp', 'value': 'yes'}),
            ('drive_uguu_destination', {'action': 'add'}),
            ('drive_uguu_destination', {'action': 'inspect', 'field': 'server'}),
            ('drive_catbox_destination', {'action': 'set', 'field': 'userhash', 'value': 'secret'}),
            ('drive_catbox_destination', {'action': 'set', 'field': 'expiry', 'value': '48h'}),
            ('drive_catbox_destination', {'action': 'add', 'label': 'Catbox', 'provider': 'imgur'}),
            ('drive_catbox_destination', {'action': 'store', 'value': 'secret'}),
            # The Imgur form takes no credential, key or Client ID; each action only its own fields.
            ('drive_imgur_destination', {'action': 'set', 'field': 'clientId', 'value': 'secret'}),
            ('drive_imgur_destination', {'action': 'set', 'field': 'account', 'value': 'premium'}),
            ('drive_imgur_destination', {'action': 'set', 'field': 'browser', 'value': 'safari'}),
            ('drive_imgur_destination', {'action': 'set', 'field': 'browserPath', 'value': '/usr/bin/firefox\n--remote'}),
            ('drive_imgur_destination', {'action': 'add'}),
            ('drive_imgur_destination', {'action': 'addOtherUploads', 'label': 'R2'}),
            ('drive_imgur_destination', {'action': 'setOtherUploads', 'other_uploads': None}),
            ('drive_imgur_destination', {'action': 'signIn', 'value': 'password'}),
            ('drive_imgur_destination', {'action': 'inspect', 'field': 'account'}),
            ('drive_file_dialog', {'dialog': 'gdriveClient', 'action': 'open', 'field': 'root'}),
            # Sol U4: encrypt opens only the upload picker, and only as open.
            ('drive_file_dialog', {'dialog': 'albumImages', 'action': 'open', 'encrypt': True}),
            ('drive_file_dialog', {'dialog': 'uploadFiles', 'action': 'inspect', 'encrypt': True}),
            # #1753: an error log step the resident does not take, an empty clear, a filter outside setFilter.
            ('act_on_error', {'id': 'synthetic-error', 'action': 'open_destination'}),
            ('clear_errors', {'ids': []}),
            ('drive_error_log', {'action': 'inspect', 'kind': 'upload'}),
            # #2151: a Settings page by key; show needs one, and indexes or visible names aren't keys.
            ('drive_settings_page', {'action': 'show'}),
            ('drive_settings_page', {'action': 'inspect', 'page': 'Save & share'}),
            ('drive_settings_page', {'action': 'select', 'page': 'Output'}),
            ('drive_hotkeys', {'action': 'set', 'hotkey_action': 'album', 'shortcut': ''}),
            ('drive_hotkeys', {'action': 'set', 'hotkey_action': 'album', 'shortcut': '\U0001f600' * 65}),
            ('drive_hotkeys', {'action': 'inspect', 'hotkey_action': None}),
            ('drive_hotkeys', {'action': 'inspect', 'shortcut': None}),
            ('list_errors', {'kind': 'everything'}),
            # #2179: a page is 1-50 History items; a passphrase never travels through the helper; a composer
            # action takes only its own fields (a confirm on share, a remove without its row); a draft holds no secret.
            ('share_page', {'items': []}),
            ('share_page', {'items': [{'history_id': 'h'}] * 51}),
            ('share_page', {'items': [{'history_id': 'h', 'path': '/etc/passwd'}]}),
            ('share_page', {'items': [{'history_id': 'h', 'caption': 'x' * 1001}]}),
            ('share_page', {'items': [{'history_id': 'h'}], 'title': 'one\ntwo'}),
            ('share_page', {'items': [{'history_id': 'h'}], 'encrypt': True, 'passphrase': 'synthetic'}),
            # #2179 round 6: the saved draft at a revision, or items; never both, never neither.
            ('share_page', {'items': [{'history_id': 'h'}], 'expect_revision': 3}),
            ('share_page', {'expect_revision': -1}),
            ('share_page', {}),
            ('inspect_page', {'id': ''}),
            ('drive_page_composer', {'action': 'publish'}),
            ('drive_page_composer', {'action': 'share', 'confirm': True}),
            ('drive_page_composer', {'action': 'remove', 'confirm': True}),
            ('drive_page_composer', {'action': 'move', 'from_index': 0, 'to_index': -1}),
            ('drive_page_composer', {'action': 'editPage', 'id': 'h', 'index': 0}),
            ('page_draft', {'action': 'set', 'draft': {'title': 'T'}}),
            ('page_draft', {'action': 'set', 'draft': {'encrypt': {'passphrase': 'synthetic'}}, 'revision': 1}),
            ('page_draft', {'action': 'add', 'history_ids': ['h'] * 501}),
            ('page_draft', {'action': 'set', 'draft': {'title': 'T'}, 'revision': '3'}),
            ('drive_page_composer', {'action': 'move', 'from_index': 0, 'to_index': 50}),
            # Council 2026-12-02: images on this computer are absolute paths, one source per add; a copy row names a copy.
            ('page_draft', {'action': 'add', 'history_ids': ['h'], 'paths': ['/a.png']}),
            ('page_draft', {'action': 'add', 'paths': ['a.png']}),
            ('page_draft', {'action': 'get', 'paths': ['/a.png']}),
            ('drive_page_composer', {'action': 'add'}),
            ('drive_page_composer', {'action': 'add', 'history_ids': ['h'], 'paths': ['/a.png']}),
            ('page_draft', {'action': 'set', 'draft': {'rows': [{'copyId': 'c' * 32, 'sha256': 'a' * 64, 'pageSource': 'p'}]}, 'revision': 1}),
            # #2364: PaddleOCR text model tools reject wrong types / unknown args.
            ('get_text_status', {'verify': 'yes'}),
            ('download_text_model', {'extra': True}),
            ('cancel_text_model_download', {'extra': True}),
            ('delete_text_model', {'extra': True}),
        ]:
            result = await server.call_tool(name, args)
            envelope = result.structured_content or json.loads(result.content[0].text)
            self.assertEqual(envelope['error']['code'], 'invalid_request', name)

    def test_redact_terms_and_patterns_follow_the_shared_table(self):
        # #1618: the editor's validation table (tests/fixtures/text/redact-validation.json) feeds the same inputs
        # to this helper. Only the rules it can check without PCRE2 are held to it: valid rows are accepted, and
        # line breaks, empty and too long values and words without a letter or digit are refused. Every other rule
        # (compiling, empty matches and whatever else the editor adds) is skipped by name, so the table can gain or
        # lose rules; the editor's edit_command_invalid stays authoritative.
        table = json.loads((Path(__file__).resolve().parents[1] / 'fixtures/text/redact-validation.json').read_text(encoding='utf-8'))
        refused = {'lineBreak', 'empty', 'length', 'letter'}
        checked = 0
        for key in ('terms', 'patterns'):
            for row in table[key]:
                accepted = safe_commands([{'op': 'redactText', 'categories': ['list'], key: [row['value']]}])
                if row['rule'] == 'ok':
                    self.assertTrue(accepted, (key, row['value'][:40]))
                elif row['rule'] in refused:
                    self.assertFalse(accepted, (key, row['rule'], row['value'][:40]))
                else:
                    continue
                checked += 1
        self.assertGreater(checked, 30)
        # A pattern is not trimmed when it runs, so its 500 code points are counted as written.
        self.assertTrue(safe_commands([{'op': 'redactText', 'categories': ['list'], 'patterns': ['x' * 500]}]))
        self.assertFalse(safe_commands([{'op': 'redactText', 'categories': ['list'], 'patterns': [' ' * 500 + 'x']}]))


    async def test_parameters_use_stdin_without_process_argument_exposure(self):
        from unittest.mock import AsyncMock, patch
        process = AsyncMock()
        process.communicate.return_value = (b'{}', b'')
        with patch('asyncio.create_subprocess_exec', return_value=process) as start:
            await CliAdapter().call('share.inspect', {'link': 'synthetic-secret-opaque'})
        self.assertIn('--params-stdin', start.call_args.args)
        self.assertNotIn('synthetic-secret-opaque', repr(start.call_args.args))
        self.assertIn(b'synthetic-secret-opaque', process.communicate.call_args.args[0])


class CustomUploaderResidentTests(unittest.IsolatedAsyncioTestCase):
    """#1361 through the MCP helper against a real private resident and the scripted loopback
    receiver (tests/fixtures/http_uploader_server.py): import a .sxcu, test, upload, retry a
    lost reply, delete, and check its token is in nothing the resident wrote. Set PUTGD_APP
    and PUTGD_CLI to the built production binaries. Synthetic token; nothing leaves loopback."""
    TOKEN = 'putgd-synthetic-uploader-token-not-real'

    async def asyncSetUp(self):
        self.cli, self.app = os.environ.get('PUTGD_CLI'), os.environ.get('PUTGD_APP')
        if not self.cli or not self.app:
            self.fail('PUTGD_CLI and PUTGD_APP must select the built production putgd-cli and putgd')
        repository = Path(__file__).resolve().parents[2]
        self.directory = tempfile.TemporaryDirectory(prefix='putgd-mcp-')
        # Registered before anything starts: a cleanup also runs when the rest of this setup fails.
        self.addAsyncCleanup(self.stop_processes)
        self.root = Path(self.directory.name)
        runtime = self.root / 'rt'
        runtime.mkdir(mode=0o700)
        self.socket = str(runtime / 'putgd/session.sock')
        self.assertLessEqual(len(self.socket.encode('utf-8')), 107, 'Test socket exceeds Linux path limit')
        environment = os.environ | {'QT_QPA_PLATFORM': 'offscreen', 'XDG_RUNTIME_DIR': str(runtime), 'XDG_CONFIG_HOME': str(self.root / 'config'),
                                    'XDG_DATA_HOME': str(self.root / 'data'), 'XDG_STATE_HOME': str(self.root / 'state'),
                                    'XDG_CACHE_HOME': str(self.root / 'cache'), 'XDG_SESSION_TYPE': 'unspecified', 'XDG_CURRENT_DESKTOP': 'putgd-mcp-fixture'}
        for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS', 'SESSION_MANAGER'):
            environment.pop(key, None)
        self.receiver = subprocess.Popen([sys.executable, str(repository / 'tests/fixtures/http_uploader_server.py')], stdout=subprocess.PIPE, text=True)
        self.base = 'http://127.0.0.1:' + self.receiver.stdout.readline().strip()
        self.log = (self.root / 'resident.log').open('w')
        self.resident = subprocess.Popen([self.app, '--background'], env=environment, stdout=self.log, stderr=self.log)
        deadline = time.monotonic() + 15
        while not Path(self.socket).exists() and self.resident.poll() is None and time.monotonic() < deadline:
            await asyncio.sleep(.05)
        self.assertTrue(Path(self.socket).exists(), 'Private resident did not start')

    async def stop_processes(self):
        for process in (getattr(self, 'resident', None), getattr(self, 'receiver', None)):
            if process is not None and process.poll() is None:
                process.terminate()
                try:
                    process.wait(10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        if getattr(self, 'receiver', None) is not None:
            self.receiver.stdout.close()
        if hasattr(self, 'log'):
            self.log.close()
        if hasattr(self, 'directory'):
            self.directory.cleanup()

    def receiver_call(self, path, body=None):
        request = urllib.request.Request(self.base + path, data=None if body is None else json.dumps(body).encode(),
                                         headers={'Content-Type': 'application/json'}, method='GET' if body is None else 'POST')
        with urllib.request.urlopen(request, timeout=10) as reply:
            return json.loads(reply.read())

    def stored(self):
        return [entry for entry in self.receiver_call('/__state')['files'].values() if not entry['deleted']]

    def fetch(self, link):
        try:
            with urllib.request.urlopen(link, timeout=10) as reply:
                return reply.status, reply.read()
        except urllib.error.HTTPError as error:
            return error.code, b''

    def files_with_token(self):
        found = []
        for path in self.root.rglob('*'):
            if path.is_file() and path.suffix != '.sxcu' and self.TOKEN.encode() in path.read_bytes():
                found.append(str(path.relative_to(self.root)))
        return found

    async def test_shortener_draft_uses_a_private_file_without_saving_or_creating_a_link(self):
        adapter = CliAdapter(self.cli, self.socket)
        server = create_server(adapter)
        before = (await adapter.call('settings.get', {}))['result']
        draft = dict(id='sample', service='shlink', label='Draft', baseUrl=self.base)
        key = self.root / 'shortener-input'
        key.write_text(self.TOKEN + '\n')
        params = dict(action='test', shortener_id='sample', definition=draft, key_file=str(key),
                      expected_revision=before['metadata']['acceptedRevision'])
        blocked = dict(params, definition=dict(draft, service='kutt', baseUrl='https://kutt.it'))
        blocked.pop('key_file')
        refused = (await server.call_tool('setup_shortener', blocked)).structured_content
        self.assertIn('https://kutt.to', refused['error']['message'])
        key.chmod(0o644)
        refused = (await server.call_tool('setup_shortener', params)).structured_content
        self.assertEqual(refused['error']['code'], 'shortener_key_file')
        key.chmod(0o600)
        started = (await server.call_tool('setup_shortener', params)).structured_content
        key.unlink()
        self.assertTrue(started['ok'], started)
        for _ in range(100):
            job = (await adapter.call('setup.inspect', {'id': started['result']['setupId']}))['result']
            if job['state'] != 'running':
                break
            await asyncio.sleep(.1)
        self.assertEqual(job['state'], 'completed', job)
        self.assertNotIn(self.TOKEN, json.dumps(job))
        self.assertEqual([e['call'] for e in self.receiver_call('/__state')['events']], ['check-shortener'])
        after = (await adapter.call('settings.get', {}))['result']
        self.assertEqual(after['document'], before['document'])
        self.assertNotIn('sample', after['shortenerStatus'])
        self.assertEqual(self.files_with_token(), [])

    async def test_destination_uses_credentials_file_without_saving(self):
        adapter = CliAdapter(self.cli, self.socket)
        server = create_server(adapter)
        before = (await adapter.call('settings.get', {}))['result']
        rev = before['metadata']['acceptedRevision']
        profile = {
            'id': 'ephemeral-http', 'label': 'Ephemeral HTTP', 'provider': 'custom-http',
            'settings': {
                'requestMethod': 'POST', 'requestUrl': self.base + '/upload', 'bodyType': 'multipart',
                'fileFormName': 'file', 'headers': [{'name': 'Authorization', 'secret': True}],
                'parameters': [], 'arguments': [], 'data': '', 'dataSecret': False, 'accepts': ['image', 'video', 'text', 'file'],
                'connectTimeoutMs': 10000, 'requestTimeoutMs': 60000,
                'responseUrl': '{json:files[0].url}', 'thumbnailUrl': '', 'deletionUrl': '{json:files[0].delete_url}', 'errorMessage': ''
            },
            'credentials': {'mode': 'keychain', 'reference': 'putgd/http/ephemeral-http'}
        }
        patched = (await server.call_tool('patch_configuration', {
            'patch': {'profiles': list(before['document']['profiles']) + [profile]},
            'expected_revision': rev
        })).structured_content
        self.assertTrue(patched['ok'], patched)
        rev = (await adapter.call('settings.get', {}))['result']['metadata']['acceptedRevision']

        # A brand-new destination never reports locked=True.
        hint = (await server.call_tool('get_destination_credentials', {
            'profile_id': 'ephemeral-http', 'expected_revision': rev
        })).structured_content
        self.assertTrue(hint['ok'], hint)
        self.assertFalse(hint['result']['available'])
        self.assertFalse(hint['result']['locked'])

        # Relative path is refused by schema/validation; world-readable file is refused by CLI.
        bad_rel = (await server.call_tool('test_destination', {
            'profile_id': 'ephemeral-http', 'expected_revision': rev, 'credentials_file': 'relative.json'
        })).structured_content
        self.assertEqual(bad_rel['error']['code'], 'invalid_request')

        cred_file = self.root / 'dest-test-creds.json'
        cred_file.write_text(json.dumps({'values': {'headers/Authorization': 'Bearer ' + self.TOKEN}}))
        cred_file.chmod(0o644)
        bad_perm = (await server.call_tool('test_destination', {
            'profile_id': 'ephemeral-http', 'expected_revision': rev, 'credentials_file': str(cred_file)
        })).structured_content
        self.assertEqual(bad_perm['error']['code'], 'credentials_file')

        cred_file.chmod(0o600)
        started = (await server.call_tool('test_destination', {
            'profile_id': 'ephemeral-http', 'expected_revision': rev, 'credentials_file': str(cred_file)
        })).structured_content
        cred_file.unlink()
        self.assertTrue(started['ok'], started)
        for _ in range(100):
            job = (await server.call_tool('get_setup_job', {'id': started['result']['setupId']})).structured_content['result']
            if job['state'] != 'running':
                break
            await asyncio.sleep(.1)
        self.assertEqual(job['state'], 'completed', job)
        self.assertTrue(job['result'].get('ephemeralCredentials'))
        self.assertEqual(job['result']['uploadStatus'], 'uploaded')
        self.assertEqual(job['result']['cleanupStatus'], 'removed')
        self.assertNotIn(self.TOKEN, json.dumps(job))
        self.assertEqual(self.stored(), [])
        # Credentials were never saved and never written to disk.
        after_hint = (await server.call_tool('get_destination_credentials', {
            'profile_id': 'ephemeral-http', 'expected_revision': rev
        })).structured_content
        self.assertFalse(after_hint['result']['available'])
        self.assertEqual(self.files_with_token(), [])

    async def test_annotation_defaults_round_trips_through_the_resident(self):
        from jsonschema import Draft202012Validator
        schema = Path(__file__).resolve().parents[2] / 'schemas/config.schema.json'
        validator = Draft202012Validator(json.loads(schema.read_text(encoding='utf-8')))
        parameters = StdioServerParameters(command=sys.executable, args=['-m', 'share_mcp.server', '--cli', self.cli, '--socket', self.socket])
        async with stdio_client(parameters) as (read, write):
            async with ClientSession(read, write) as session:
                await session.initialize()

                async def configuration():
                    response = await session.call_tool('inspect', {})
                    return response.structured_content['result']['configuration']['result']

                config = await configuration()
                style = {'step': {'color': '#008877', 'size': 60}, 'arrow': {'size': 7}}
                for change in ({'photo': style}, {'video': 'mirror'}, {'photo': 'reset'}):
                    response = await session.call_tool('patch_configuration', {
                        'patch': {'preferences': {'annotationDefaults': change}},
                        'expected_revision': config['metadata']['observedRevision'],
                    })
                    self.assertTrue(response.structured_content['ok'], response)
                    config = await configuration()
                    validator.validate(config['document'])
                profiles = config['document']['preferences']['annotationDefaults']
                self.assertNotIn('photo', profiles)
                self.assertEqual(profiles['video']['step'], style['step'])
                self.assertEqual(profiles['video']['arrow']['size'], 7)

    async def test_capture_and_preview_preferences_round_trip_through_the_resident(self):
        from jsonschema import Draft202012Validator
        schema = Path(__file__).resolve().parents[2] / 'schemas/config.schema.json'
        validator = Draft202012Validator(json.loads(schema.read_text(encoding='utf-8')))
        parameters = StdioServerParameters(command=sys.executable, args=['-m', 'share_mcp.server', '--cli', self.cli, '--socket', self.socket])
        async with stdio_client(parameters) as (read, write):
            async with ClientSession(read, write) as session:
                await session.initialize()

                async def configuration():
                    response = await session.call_tool('inspect', {})
                    return response.structured_content['result']['configuration']['result']

                config = await configuration()
                self.assertNotIn('silverUi', config['document']['preferences'])
                self.assertNotIn('silverUi', validator.schema['properties']['preferences']['properties'])
                for enabled, action, quality in ((False, 'edit', 'high'), (True, 'scroll', 'low')):
                    response = await session.call_tool('patch_configuration', {
                        'patch': {'preferences': {'mainCaptureAction': action, 'historyPreviewQuality': quality},
                                  'retention': {'keepHistoryThumbnails': enabled, 'unlimitedPreviews': not enabled}},
                        'expected_revision': config['metadata']['observedRevision'],
                    })
                    self.assertTrue(response.structured_content['ok'], response)
                    config = await configuration()
                    validator.validate(config['document'])
                    self.assertNotIn('silverUi', config['document']['preferences'])
                    self.assertEqual(config['document']['preferences']['historyPreviewQuality'], quality)

                    self.assertEqual(config['document']['preferences']['mainCaptureAction'], action)
                    self.assertIs(config['document']['retention']['keepHistoryThumbnails'], enabled)
                    self.assertIs(config['document']['retention']['unlimitedPreviews'], not enabled)

                async def previews(action, **params):
                    reply = await session.call_tool('history_preview_storage', {'action': action, **params})
                    self.assertTrue(reply.structured_content['ok'], reply)
                    return reply.structured_content['result']

                async def finished(job):
                    for _ in range(100):
                        state = await previews('status')
                        self.assertEqual(state['jobId'], job['jobId'])
                        if state['state'] != 'running':
                            self.assertEqual(state['state'], 'done')
                            return state
                        await asyncio.sleep(.05)
                    self.fail('Preview job did not finish')

                scan = await finished(await previews('scan'))
                restore = await finished(await previews('restore', job_id=scan['jobId']))
                self.assertEqual(restore['restored'], 0)

    async def test_import_test_upload_retry_delete_and_no_token_on_disk(self):
        sxcu = self.root / 'scripted receiver.sxcu'
        sxcu.write_text(json.dumps({
            'Version': '17.0.0', 'Name': 'Scripted receiver', 'DestinationType': 'ImageUploader, TextUploader, FileUploader', 'RequestMethod': 'POST',
            'RequestURL': self.base + '/upload/json', 'Headers': {'Authorization': 'Bearer ' + self.TOKEN}, 'Body': 'MultipartFormData',
            'FileFormName': 'file', 'URL': '{json:files[0].url}', 'DeletionURL': '{json:files[0].delete}', 'ErrorMessage': '{json:error}'}))
        sxcu.chmod(0o600)
        shortener = self.root / 'shortener.sxcu'
        shortener.write_text(json.dumps({'Version': '17.0.0', 'DestinationType': 'URLShortener', 'RequestURL': self.base + '/shorten'}))
        payload = self.root / 'synthetic.png'
        payload.write_bytes(synthetic_png())
        parameters = StdioServerParameters(command=sys.executable, args=['-m', 'share_mcp.server', '--cli', self.cli, '--socket', self.socket])
        async with stdio_client(parameters) as (read, write):
            async with ClientSession(read, write) as session:
                await session.initialize()

                async def call(name, args):
                    reply = await session.call_tool(name, args)
                    self.assertFalse(reply.is_error, reply)
                    self.assertNotIn(self.TOKEN, json.dumps(reply.structured_content), name + ' returned the token')
                    return reply.structured_content

                async def until(name, args, done, seconds=30):
                    deadline = time.monotonic() + seconds
                    while True:
                        reply = await call(name, args)
                        if (reply['ok'] and done(reply['result'])) or time.monotonic() > deadline:
                            return reply
                        await asyncio.sleep(.1)

                async def revision():
                    return (await call('inspect', {}))['result']['configuration']['result']['metadata']['observedRevision']

                refused = await call('import_custom_uploader', {'path': str(shortener), 'expected_revision': await revision(), 'credential_mode': 'session'})
                self.assertEqual(refused['error']['code'], 'sxcu_unsupported_type', refused)
                stale = await call('import_custom_uploader', {'path': str(sxcu), 'expected_revision': 'stale', 'credential_mode': 'session'})
                self.assertEqual(stale['error']['code'], 'config_conflict', stale)
                imported = await call('import_custom_uploader', {'path': str(sxcu), 'expected_revision': await revision(), 'profile_id': 'scripted',
                                                                 'credential_mode': 'session'})
                self.assertTrue(imported['ok'], imported)
                self.assertEqual(imported['result']['profileId'], 'scripted')
                self.assertEqual(imported['result']['label'], 'Scripted receiver')
                self.assertEqual(imported['result']['storedValues'], ['header Authorization'])
                self.assertEqual(imported['result']['credentials'], {'mode': 'session'})
                # The configuration holds the header's name and a reference, never its value.
                configuration = (await call('inspect', {}))['result']['configuration']['result']
                profile = next(entry for entry in configuration['document']['profiles'] if entry['id'] == 'scripted')
                self.assertEqual(profile['provider'], 'custom-http')
                self.assertEqual(profile['settings']['headers'], [{'name': 'Authorization', 'secret': True}])
                self.assertEqual(profile['settings']['responseUrl'], '{json:files[0].url}')
                self.assertEqual(profile['credentials'], {'mode': 'session', 'reference': None})
                # What the resident saved is what schemas/config.schema.json describes.
                from jsonschema import Draft202012Validator
                Draft202012Validator(json.loads((Path(__file__).resolve().parents[2] / 'schemas/config.schema.json').read_text(encoding='utf-8'))).validate(configuration['document'])
                current = configuration['metadata']['observedRevision']
                hint = await call('get_destination_credentials', {'profile_id': 'scripted', 'expected_revision': current})
                self.assertEqual(hint['result']['storedValues'], ['headers/Authorization'])
                self.assertEqual(hint['result']['missingValues'], [])
                # A second import cannot take the same ID.
                again = await call('import_custom_uploader', {'path': str(sxcu), 'expected_revision': current, 'profile_id': 'scripted', 'credential_mode': 'session'})
                self.assertEqual(again['error']['code'], 'profile_exists', again)

                started = await call('test_destination', {'profile_id': 'scripted', 'expected_revision': current})
                self.assertTrue(started['ok'], started)
                job = await until('get_setup_job', {'id': started['result']['setupId']}, lambda result: result['state'] != 'running')
                self.assertEqual(job['result']['state'], 'completed', job)
                self.assertEqual(job['result']['result']['uploadStatus'], 'uploaded')
                self.assertTrue(job['result']['result']['publicReachable'])
                self.assertEqual(job['result']['result']['cleanupStatus'], 'removed')
                self.assertEqual(self.stored(), [])

                async def upload():
                    # A resident reads its saved credentials about three seconds after it
                    # starts and answers `initializing` to uploads until it has.
                    deadline = time.monotonic() + 20
                    while True:
                        accepted = await call('upload_files', {'paths': [str(payload)], 'profile_id': 'scripted'})
                        if accepted['ok'] or accepted['error']['code'] != 'initializing' or time.monotonic() > deadline:
                            break
                        await asyncio.sleep(.25)
                    self.assertTrue(accepted['ok'], accepted)
                    operation = accepted['result']['operationId']
                    finished = await until('get_operation', {'id': operation}, lambda result: result['state'] in ('completed', 'partial', 'failed', 'cancelled'))
                    records = (await call('list_history', {'limit': 20}))['result']['records']
                    return operation, finished['result'], next(record for record in records if record['operationId'] == operation)

                operation, finished, record = await upload()
                self.assertEqual(finished['state'], 'completed', finished)
                self.assertEqual(record['uploadStatus'], 'uploaded')
                link = record['receipt']['directUrl']
                self.assertEqual(self.fetch(link), (200, synthetic_png()))
                upload_event = [event for event in self.receiver_call('/__state')['events'] if event['call'] == 'upload'][-1]
                self.assertEqual(upload_event['headers']['authorization'], 'Bearer ' + self.TOKEN)
                # Deletion from History: prepared with its effect, then confirmed.
                entry = await call('get_history_entry', {'id': record['id']})
                self.assertTrue(entry['result']['capabilities']['delete'])
                self.assertTrue(entry['result']['capabilities']['referenceDelete'])
                self.assertFalse(entry['result']['capabilities']['stat'])
                prepared = await call('delete_history_uploads', {'ids': [record['id']]})
                self.assertIn('deletion URL', prepared['result']['targets'][0]['effect'])
                confirmed = await call('delete_history_uploads', {'ids': [record['id']], 'acknowledgement': prepared['result']['acknowledgement']})
                self.assertTrue(confirmed['ok'], confirmed)
                removed = await until('get_history_entry', {'id': record['id']}, lambda result: result['remoteStatus'] == 'removed')
                self.assertEqual(removed['result']['remoteStatus'], 'removed', removed)
                self.assertEqual(self.fetch(link)[0], 404)

                # A reply lost after the file was stored: unknown, never resent on its own,
                # and the explicit retry leaves a second copy, as History says it may.
                self.receiver_call('/__rules', {'rules': [{'call': 'upload', 'store': True, 'drop': True}]})
                operation, finished, record = await upload()
                self.assertEqual(finished['state'], 'partial', finished)
                self.assertEqual(record['uploadStatus'], 'unknown')
                self.assertEqual(record['error']['code'], 'http_outcome_unknown')
                self.assertIn('second copy', record['error']['message'])
                self.assertEqual(len(self.stored()), 1)
                entry = await call('get_history_entry', {'id': record['id']})
                self.assertTrue(entry['result']['capabilities']['serverNamesObjects'])
                # #1753: the error log keeps it, open, with Retry; its Retry step is operation.retry, and
                # the upload that then works marks the same entry resolved.
                logged = await until('list_errors', {'operation_id': operation}, lambda result: result['entries'])
                problem = logged['result']['entries'][0]
                self.assertEqual((problem['kind'], problem['code'], problem['historyId'], problem['resolved']),
                                 ('upload', 'http_outcome_unknown', record['id'], False), problem)
                self.assertIn('retry', problem['nextSteps'])
                retried = await call('act_on_error', {'id': problem['id'], 'action': 'retry'})
                self.assertTrue(retried['ok'], retried)
                self.assertEqual(retried['result']['method'], 'operation.retry')
                finished = await until('get_operation', {'id': operation}, lambda result: result['state'] in ('completed', 'failed', 'cancelled'))
                self.assertEqual(finished['result']['state'], 'completed', finished)
                self.assertEqual(len(self.stored()), 2)
                resolved = await until('get_error', {'id': problem['id']}, lambda result: result['resolved'])
                self.assertTrue(resolved['result']['resolved'], resolved)
                cleared = await call('clear_errors', {'resolved_only': True})
                self.assertGreaterEqual(cleared['result']['removed'], 1, cleared)
                self.assertEqual((await call('get_error', {'id': problem['id']}))['error']['code'], 'error_not_found')

                # Diagnostics packages, with names kept and hashed: neither carries the token.
                for index, names in enumerate((True, False)):
                    package = self.root / f'package-{index}.zip'
                    bundle = await call('create_diagnostics_bundle', {'output': str(package), 'include_names': names})
                    self.assertTrue(bundle['ok'], bundle)
                    with zipfile.ZipFile(package) as archive:
                        members = archive.namelist()
                        self.assertIn('config.redacted.json', members)
                        for member in members:
                            self.assertNotIn(self.TOKEN.encode(), archive.read(member), member)
                        redacted = json.loads(archive.read('config.redacted.json'))
                    packaged = next(entry for entry in redacted['profiles'] if entry['provider'] == 'custom-http')
                    self.assertEqual(packaged['settings']['headers'], [{'name': 'Authorization', 'secret': True}] if names else packaged['settings']['headers'])
                    self.assertTrue(all('value' not in row for row in packaged['settings']['headers']))
                    self.assertEqual(packaged['credentials'], {'mode': 'session'})
        # Configuration, journal, artifacts, logs and both packages: the token is in none of them.
        self.assertEqual(self.files_with_token(), [])
        self.assertTrue((self.root / 'config/putgd/config.json').is_file())
        self.assertTrue(any((self.root / 'state/putgd/logs').glob('*.jsonl')))


if __name__ == '__main__':
    unittest.main()
