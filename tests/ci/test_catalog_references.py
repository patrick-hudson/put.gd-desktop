"""Render-only catalog completeness checks, using synthetic manifests."""
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('check_catalog_render', ROOT / 'tools/ci/check_catalog_render.py')
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)


class Checking(unittest.TestCase):
    def test_output_is_replaced_only_when_it_is_ours(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            foreign = root / 'foreign'
            foreign.mkdir()
            (foreign / 'notes.txt').write_text('keep')
            with self.assertRaises(SystemExit):
                check.prepare_output(foreign)
            self.assertEqual((foreign / 'notes.txt').read_text(), 'keep')
            ours = root / 'ours'
            ours.mkdir()
            (ours / check.REPORT).write_text('{}')
            (ours / 'old.png').write_text('x')
            check.prepare_output(ours)
            self.assertEqual(list(ours.iterdir()), [])
            check.prepare_output(root / 'new' / 'dir')
            self.assertTrue((root / 'new' / 'dir').is_dir())

    def test_main_requires_complete_renders(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / 'dark'

            def manifest_with(**changes):
                base = {'kind': 'synthetic-ui-catalog', 'sourceReads': 0, 'platform': 'offscreen',
                        'scope': dict(check.FULL_SCOPE), 'captures': [{'file': '10-same.png'}],
                        'images': ['10-same.png']}
                base.update(changes)
                return base

            def run(document, status=0):
                def render(*args, **kwargs):
                    # Marked as the check's before it renders: a cut-off run's retry may replace it.
                    self.assertFalse(json.loads((output / check.REPORT).read_text())['ok'])
                    (output / '10-same.png').write_bytes(b'synthetic image placeholder')
                    if document is not None:
                        (output / 'manifest.json').write_text(json.dumps(document))
                    return status, 0.1

                with mock.patch.object(check, 'render', side_effect=render), \
                        mock.patch('sys.stdout', new_callable=io.StringIO), \
                        mock.patch('sys.stderr', new_callable=io.StringIO):
                    result = check.main(['--catalog', 'unused', '--scheme', 'dark', '--output', str(output)])
                self.assertEqual(json.loads((output / check.REPORT).read_text())['ok'], result == 0)
                return result

            for document in (None, {'kind': 'synthetic-ui-catalog'},
                             manifest_with(kind='not-a-synthetic-catalog'), manifest_with(sourceReads=1),
                             manifest_with(captures=[{'file': '10-same.png'}, {'file': 'missing.png'}]),
                             manifest_with(images=['10-same.png', 'missing.png']),
                             manifest_with(images=[]), manifest_with(captures=[]),
                             manifest_with(scope=dict(check.FULL_SCOPE, editorOnly=True)),
                             manifest_with(scope=dict(check.FULL_SCOPE, review=False)),
                             manifest_with(scope=None), manifest_with(platform='xcb'),
                             manifest_with(skippedCaptures=[{'state': 'hidden', 'reason': 'inspector_hidden'}])):
                with self.subTest(document=document):
                    self.assertEqual(run(document), 1)
            self.assertEqual(run(manifest_with(), status=1), 1)
            self.assertEqual(run(manifest_with()), 0)

    def test_only_the_shard_keeping_main_1_has_the_fixed_data_folder(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(check, 'DATA_ROOT', Path(tmp)):
            for parts, name in ((None, 'putgd-catalog-dark'), (['main-1'], 'putgd-catalog-dark'),
                                (['main-2'], 'putgd-catalog-dark-main-2'),
                                (['review', 'about'], 'putgd-catalog-dark-review+about')):
                with self.subTest(parts=parts):
                    folder, lock = check.data_folder('dark', None, parts)
                    lock.close()
                    self.assertEqual(folder, Path(tmp) / name)

    def test_a_shard_names_its_parts_and_never_passes_as_complete(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)
            (output / '10-same.png').write_bytes(b'synthetic image placeholder')
            shard = {'kind': 'synthetic-ui-catalog', 'sourceReads': 0, 'platform': 'offscreen',
                     'scope': dict(check.FULL_SCOPE, parts=['main-2']), 'captures': [{'file': '10-same.png'}],
                     'images': ['10-same.png']}
            (output / 'manifest.json').write_text(json.dumps(shard))
            self.assertEqual(check.shard_problem(output, ['main-2']), '')
            self.assertIn('not an offscreen render', check.shard_problem(output, ['main-1']))
            self.assertIn('not a full offscreen catalog run', check.render_problem(output))
            shard['captures'].append({'file': 'missing.png'})
            (output / 'manifest.json').write_text(json.dumps(shard))
            self.assertIn('missing', check.shard_problem(output, ['main-2']))
            shard['captures'] = []
            (output / 'manifest.json').write_text(json.dumps(shard))
            self.assertIn('no images', check.shard_problem(output, ['main-2']))

    def test_merge_needs_every_shard_to_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            first, second, output = root / '1', root / '2', root / 'dark'
            for shard, ok in ((first, True), (second, False)):
                shard.mkdir()
                (shard / check.REPORT).write_text(json.dumps({'ok': ok, 'parts': [shard.name], 'problem': 'broke',
                                                              'scheme': 'dark', 'textScale': None}))

            def run(*shards):
                merged = []

                def merge(binary, out, folders, log=None):
                    merged.append(folders)
                    (out / '10-same.png').write_bytes(b'synthetic image placeholder')
                    (out / 'manifest.json').write_text(json.dumps({
                        'kind': 'synthetic-ui-catalog', 'sourceReads': 0, 'platform': 'offscreen',
                        'scope': dict(check.FULL_SCOPE), 'captures': [{'file': '10-same.png'}],
                        'images': ['10-same.png']}))
                    return 0

                with mock.patch.object(check, 'merge', side_effect=merge), \
                        mock.patch('sys.stdout', new_callable=io.StringIO), \
                        mock.patch('sys.stderr', new_callable=io.StringIO):
                    result = check.main(['--catalog', 'unused', '--scheme', 'dark', '--output', str(output),
                                         '--merge', *map(str, shards)])
                return result, merged

            self.assertEqual(run(first, second), (1, []))
            self.assertEqual(run(first, root / 'never-ran'), (1, []))
            light = root / 'light'
            light.mkdir()
            (light / check.REPORT).write_text(json.dumps({'ok': True, 'parts': ['x'], 'scheme': 'light',
                                                          'textScale': None}))
            self.assertEqual(run(first, light), (1, []))
            result, merged = run(first)
            self.assertEqual(result, 0)
            self.assertEqual(merged, [[first]])
            self.assertEqual(json.loads((output / check.REPORT).read_text())['shards'],
                             [{'parts': ['1'], 'renderSeconds': None}])


if __name__ == '__main__':
    unittest.main()
