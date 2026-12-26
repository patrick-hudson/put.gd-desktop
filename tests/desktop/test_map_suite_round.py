"""Read an archive of the actual desktop HEAD. The full round suite runs in the pinned harness."""
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import round as rounds  # noqa: E402

TAG = 'v26.1222.9030-nightly'


class Machines(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.state = Path(folder.name)

    def results(self, **files):
        (self.state / 'results').mkdir(exist_ok=True)
        good = dict(recipe='review.trim', result='failed', at='2026-12-21T04:00:00Z', build=TAG,
                    desktop='kubuntu-kde-wayland', package='appimage', placement='physical',
                    commit='0a1b2c3d4e5f', sentence='x', issue=7)
        good['interactions'] = [json.loads((ROOT / 'tools/lab/surface_map/model.json').read_text())['interactions'][0]['id']]
        for name, change in files.items():
            (self.state / 'results' / ('2026-12-22-round-%s-x.json' % name)).write_text(
                json.dumps(dict(schemaVersion=2, campaign='x', checks=[{k: v for k, v in dict(good, **change).items() if v is not None}])))

    def test_the_nightlys_whole_code_reads_results_from_its_archive(self):
        archive = subprocess.run(['git', '-C', str(ROOT), 'archive', '--format=tar.gz', '--prefix=put.gd-desktop-x/', 'HEAD'],
                                 check=True, capture_output=True).stdout
        self.results(**{'010000': {}})
        good = json.loads((self.state / 'results/2026-12-22-round-010000-x.json').read_text())
        named, private = (dict(good, checks=[dict(good['checks'][0], recipe=name)]) for name in ('destinations.add_credentials', 'k72'))

        class Broken(io.BytesIO):
            def read(self, *_):
                raise rounds.http.client.IncompleteRead(b'')
        for answer, whole in ((archive[:len(archive) // 2], False), (b'<html>', False), (b'', False), (None, False), (archive, True)):
            with mock.patch.object(rounds.urllib.request, 'urlopen', return_value=Broken() if answer is None else io.BytesIO(answer)), \
                    tempfile.TemporaryDirectory() as folder:
                if whole:
                    code = rounds.code_of(TAG, folder)
                    self.assertEqual(rounds.readable([good, named, private], code), [True, True, False])
                    if 'PUTGD_MAP_HARNESS' in os.environ:
                        with mock.patch.dict(os.environ):
                            del os.environ['PUTGD_MAP_HARNESS']
                            self.assertEqual(rounds.readable([good, named, private], code), [True, True, False])
                else:
                    self.assertRaises(OSError, rounds.code_of, TAG, folder)


if __name__ == '__main__':
    unittest.main()
