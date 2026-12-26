"""Provision the PipeWire image from the same script the AppImage check runs."""
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools/ci'))
import ci_images


class PipeWireImage(unittest.TestCase):
    def test_check_is_in_the_build_context_and_its_contents_change_the_tag(self):
        script = Path('tests/native/pipewire/ci_check.sh')
        config = ci_images.load()
        with tempfile.TemporaryDirectory() as temporary:
            context = Path(temporary)
            ci_images.context(config, 'pipewire', context)
            staged = context / script
            self.assertEqual(staged.read_bytes(), (ROOT / script).read_bytes())
            tag = ci_images.tag(config, 'pipewire', '2026w01')
            self.assertEqual(ci_images.tag(config, 'pipewire', '2026w01', context), tag)
            with staged.open('ab') as stream:
                stream.write(b'\n# changed installation\n')
            self.assertNotEqual(ci_images.tag(config, 'pipewire', '2026w01', context), tag)


if __name__ == '__main__':
    unittest.main()
