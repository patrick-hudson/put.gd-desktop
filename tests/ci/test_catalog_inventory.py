"""Offline fixtures for the private checker. No Qt, network, clock preload or desktop."""
import contextlib
import copy
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/ci'))
import check_catalog_inventory as inv


REV = 'a' * 40
MENU = '00-tray-menu-idle'
MASK = 'widths/history-list-1060.controls.json'
BODY = 'widths-large-text/history-list-1060.controls.json'
STATES = {
    'main-1': [MENU, '01-history-list'],
    'main-2': ['05-settings-advanced'],
    'main-3': ['settings-b2-stepper-1060'],
    'pages': ['history-pages'],
    'editor': ['20-editor-redact', '29a-editor-saving'],
    'review': ['46a-capture-countdown'],
    'about': ['about'],
    'widths': ['widths/history-list-1060', 'widths-large-text/history-list-1060'],
    'large-text': ['large-text/82-command-band-large-text'],
}


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value), encoding='utf-8')


def capture(stem):
    row = dict(file=stem + '.png', width=40, height=20)
    if '/' not in stem and stem != '29a-editor-saving':
        row['controls'] = stem + '.controls.json'
    return row


def fixture(root):
    root.mkdir()
    ids = [s for part in inv.PARTS for s in STATES[part]]
    for stem in [*ids, inv.TRAY]:
        path = root / (stem + '.png')
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(b'fixture')  # render_problem checks presence only
        if stem == '29a-editor-saving':
            continue
        if '/' in stem:
            write(path.parent / inv.CHILDREN[path.parent.name], [capture(path.stem)])
        row = dict(name='example', text='', enabled=True, rect=[0, 0, 40, 20])
        if stem == MENU:
            row.update(kind='menu-item', submenu=False)
        elif stem == '46a-capture-countdown':
            row.update(name='captureCountdown', kind='button')
        elif stem.startswith('widths-large-text/'):
            row.update(kind='text-area', sensitive=True)
        else:
            row.update(kind='field', readOnly=False, echo=2, sensitive=True)
        row['class'] = 'QAction' if stem == MENU else 'Widget'
        controls = dict(width=40, height=20, controls=[row], keys=[])
        controls['class'] = 'QMenu' if stem == MENU else 'Widget'
        write(path.with_suffix('.controls.json'), controls)
        if stem != MENU:
            widget = {'path': '', 'class': 'Widget', 'visible': False, 'text': 'private fixture'}
            write(path.with_suffix('.text.json'), {'class': 'Widget', 'widgets': [widget]})
    build = dict(schemaVersion=1, gitCommit=REV, gitTree='b' * 40, commitCount=42, dirty=False,
                 sourceProvenance='supplied', version='dev', baseVersion='base', packageVersion='pkg')
    write(root / 'manifest.json', dict(kind='synthetic-ui-catalog', build=build, qtVersion='6.8.1',
          platform='offscreen', networkActions=0, sourceReads=0, desktopAcceptance=False,
          credentialFixture='synthetic session only', scope=inv.full.FULL_SCOPE, skippedCaptures=[],
          captures=[capture(s) for s in ids], images=sorted(p.name for p in root.glob('*.png'))))
    write(root / inv.full.REPORT, dict(scheme='dark', clock=inv.full.CLOCK + ' UTC', textScale=None,
                                      ok=True, qtVersion='6.8.1'))


class PrivateInventory(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve()
        self.source = self.base / 'source'
        self.out = self.base / 'result'
        fixture(self.source)
        self.expected, self.hashes = inv.reference(self.source, REV)
        self.args = ['--catalog', sys.executable, '--output', str(self.out),
                     '--qualify-against', str(self.source), '--revision', REV]

    def shard(self, binary, directory, parts):
        directory.mkdir()
        runs = inv.PARTS[:3] if parts[0].startswith('main-') else parts
        sequence = {p: [s + '.png' for s in STATES[p]] for p in runs}
        rows = [dict(capture(s), part=p, index=i) for p in parts for i, s in enumerate(STATES[p])]
        write(directory / 'manifest.json', dict(self.expected, captures=rows, sequence=sequence,
              inventoryShardSha256='a' * 64,
              scope=dict(inv.full.FULL_SCOPE, parts=list(parts))))
        stems = {s for p in parts for s in STATES[p]}
        if 'main-1' in parts:
            stems.add(inv.TRAY)
        for name in self.hashes:
            if name.split('.')[0] in stems or any(name.endswith('-captures.json') and
                                                  name.startswith(s.split('/')[0] + '/') for s in stems if '/' in s):
                (directory / name).parent.mkdir(exist_ok=True)
                shutil.copyfile(self.source / name, directory / name)

    def merge(self, command, env):
        self.assertEqual(command[1], '--merge')
        self.assertEqual(len(command[3:]), 6)
        self.assertEqual(env['PUTGD_CATALOG_INVENTORY_ONLY'], '1')
        self.assertNotIn('PUTGD_CATALOG_PARTS', env)
        merged = command[2]
        for directory in command[3:]:
            for path in directory.rglob('*.json'):
                if path.name != 'manifest.json':
                    target = merged / path.relative_to(directory)
                    target.parent.mkdir(exist_ok=True)
                    path.rename(target)
        write(merged / 'manifest.json', self.expected)

    def test_private_end_to_end(self):
        with patch.object(inv, 'render', self.shard), patch.object(inv, 'invoke', self.merge):
            self.assertEqual(inv.main(self.args), 0)
        self.assertEqual(self.out.stat().st_mode & 0o077, 0)
        self.assertEqual(inv.scan(self.out), set(self.hashes) | {'manifest.json'})
        self.assertTrue(inv.full.render_problem(self.out))
        self.assertFalse((self.out / (MENU + '.text.json')).exists())
        self.assertTrue((self.out / (inv.TRAY + '.controls.json')).exists())
        with self.assertRaises(inv.Invalid):
            inv.run(Path(sys.executable), self.out, self.source, REV)

    def test_full_validator_before_render_and_no_payload_on_failure(self):
        with patch.object(inv.full, 'render_problem', return_value='private fixture') as validate, \
                patch.object(inv, 'render') as render, contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(inv.main(self.args), 1)
            validate.assert_called_once_with(self.source)
            render.assert_not_called()
        self.assertNotIn('private fixture', errors.getvalue())
        self.assertFalse(self.out.exists())

    def test_bad_reference(self):
        path = self.source / 'manifest.json'
        original = inv.read(path)
        for update in [dict(sourceReads=False), dict(networkActions=1), dict(desktopAcceptance=True),
                       dict(skippedCaptures=[{'state': 'a'}]), dict(build={}), dict(kind=inv.KIND),
                       dict(build=dict(original['build'], dirty=True)), dict(captures=original['captures'][:-1]),
                       dict(captures=[*original['captures'], original['captures'][0]]),
                       dict(images=['../unsafe.png']), dict(scope=dict(inv.full.FULL_SCOPE, review=1))]:
            write(path, dict(original, **update))
            with self.assertRaises((inv.Invalid, KeyError)):
                inv.reference(self.source, REV)
        write(path, original)
        with self.assertRaises(inv.Invalid):
            inv.reference(self.source, 'c' * 40)
        write(self.source / inv.full.REPORT, dict(inv.read(self.source / inv.full.REPORT), scheme='light'))
        with self.assertRaises(inv.Invalid):
            inv.reference(self.source, REV)

    def test_mask_requires_metadata_even_on_reference(self):
        path = self.source / MASK
        data = inv.read(path)
        del data['controls'][0]['sensitive']
        write(path, data)
        with self.assertRaises(inv.Invalid):
            inv.reference(self.source, REV)

    def test_shards_and_merge_reject_partial_or_mixed_runs(self):
        dirs = [self.base / str(i) for i in range(6)]
        for folder, parts in zip(dirs, inv.GROUPS):
            self.shard(None, folder, parts)
        path = dirs[0] / 'manifest.json'
        original = inv.read(path)
        for update in [dict(kind='synthetic-ui-catalog'), dict(images=['x.png']), dict(sequence={}),
                       dict(inventoryShardSha256=''),
                       dict(sourceReads=1), dict(build=dict(original['build'], gitTree='c' * 40)),
                       dict(captures=original['captures'][:-1]), dict(scope=inv.full.FULL_SCOPE)]:
            write(path, dict(original, **update))
            with self.assertRaises(inv.Invalid):
                inv.check_shards(dirs, self.expected, self.hashes)
        write(path, original)
        (dirs[-1] / MASK).unlink()
        with self.assertRaisesRegex(inv.Invalid, 'missing=1'):
            inv.check_shards(dirs, self.expected, self.hashes)

    def test_recursive_drift_and_failure_cleanup(self):
        for name in (MASK, BODY, 'large-text/82-command-band-large-text.text.json',
                     inv.TRAY + '.text.json', MENU + '.controls.json'):
            def changed(command, env):
                self.merge(command, env)
                path = command[2] / name
                data = inv.read(path)
                if name.endswith('.text.json'):
                    data['widgets'][0]['text'] = 'withheld'
                else:
                    data['controls'][0].pop('sensitive', None)
                    if name.startswith(MENU):
                        data['controls'][0]['enabled'] = False
                write(path, data)
            with patch.object(inv, 'render', self.shard), patch.object(inv, 'invoke', changed), \
                    contextlib.redirect_stderr(io.StringIO()) as errors:
                self.assertEqual(inv.main(self.args), 1)
            self.assertIn('data drift', errors.getvalue())
            self.assertNotIn('withheld', errors.getvalue())
            self.assertEqual(list(self.base.iterdir()), [self.source])

    def test_reordered_ids_link_duplicate_key_and_stray_png(self):
        self.out.mkdir()
        changed = copy.deepcopy(self.expected)
        changed['captures'].reverse()
        file = self.out / 'manifest.json'
        write(file, changed)
        with self.assertRaisesRegex(inv.Invalid, 'capture IDs'):
            inv.qualify(self.out, self.expected, self.hashes)
        file.write_text('{"a":1,"a":2}')
        with self.assertRaises(inv.Invalid):
            inv.read(file)
        extra = self.out / 'extra.png'
        extra.write_bytes(b'x')
        with self.assertRaises(inv.Invalid):
            inv.scan(self.out)
        extra.unlink()
        (self.out / 'widths').symlink_to(self.source / 'widths')
        with self.assertRaises(inv.Invalid):
            inv.scan(self.out)

    def test_opt_in_only_in_subprocess(self):
        with patch.dict(os.environ, {'PUTGD_CATALOG_THEME': 'light', 'PUTGD_CATALOG_RECORD_ONLY': '1',
                                    'DISPLAY': 'unused', 'PUTGD_TEXT_SCALE': '2'}, clear=True):
            env = inv.environment()
            self.assertNotIn('PUTGD_CATALOG_INVENTORY_ONLY', os.environ)
            self.assertEqual(env['PUTGD_CATALOG_THEME'], 'dark')
            self.assertEqual(env['QT_QPA_PLATFORM'], 'offscreen')
            self.assertEqual(env['PUTGD_CATALOG_INVENTORY_ONLY'], '1')
            self.assertFalse({'DISPLAY', 'PUTGD_TEXT_SCALE', 'PUTGD_CATALOG_RECORD_ONLY'} & env.keys())


if __name__ == '__main__':
    unittest.main()
