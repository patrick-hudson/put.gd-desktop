"""Controller contracts. No release, cache, build or desktop is contacted."""
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import subprocess
import tempfile
import time
import unittest
from unittest.mock import patch
from urllib.error import HTTPError

from tools.lab import lab, nightly_nix, overlay_cleanup
from tools.lab.surface_driver.profiles import load_profile

TAG = 'v26.1218.8782-nightly'
COMMIT = '0123456789' * 4
REF = 'github:patrick-hudson/put.gd-desktop/' + TAG + '#putgd'
STORE = '/nix/store/' + 'a' * 32 + '-putgd-' + COMMIT[:12]


class PublishedFlake(unittest.TestCase):
    def test_requires_published_tag_and_exact_narinfo(self):
        with patch.object(subprocess, 'check_output', return_value=STORE) as evaluate, \
             patch('urllib.request.urlopen') as fetch:
            for name in ('nightly', 'main', TAG[:-8]):
                with self.assertRaises(RuntimeError):
                    nightly_nix.published_path(name, time.monotonic())
            evaluate.assert_not_called()
            fetch.side_effect = [io.BytesIO(b'StorePath: /wrong\n'),
                                 HTTPError('', 404, 'missing', {}, None),
                                 io.BytesIO(('StorePath: ' + STORE + '\n').encode())]
            with self.assertRaisesRegex(RuntimeError, 'different store path'):
                nightly_nix.published_path(TAG, time.monotonic())
            with self.assertRaisesRegex(RuntimeError, 'Local builds are disabled'):
                nightly_nix.published_path(TAG, time.monotonic())
            self.assertEqual(nightly_nix.published_path(TAG, time.monotonic()), (REF, STORE))
            self.assertIn(REF + '.outPath', evaluate.call_args.args[0])
            self.assertEqual(fetch.call_args.args[0], nightly_nix.CACHE + '/' + 'a' * 32 + '.narinfo')

    def test_cold_signed_substitution_only(self):
        signed = dict(narHash='sha256-example', signatures=['patrick-hudson.cachix.org-1:example'])
        for override in (dict(ultimate=True), dict(signatures=[]), dict(narHash='wrong'), {}):
            with self.subTest(override=override), tempfile.TemporaryDirectory() as home:
                root = Path(home)/'output'
                profile = Path(home)/'.nix-profile'
                profile.mkdir()

                def run(args, **kwargs):
                    if args[-1] == '--ort-probe':
                        return json.dumps(dict(available=True))
                    if args[0] != 'nix':
                        return json.dumps(dict(gitCommit=COMMIT, dirty=False, sourceProvenance='nix'))
                    if args[1] == 'path-info':
                        record = signed if '--store' in args else dict(signed, **override)
                        return json.dumps({str(root): record})
                    self.assertEqual(args[args.index('--max-jobs') + 1], '0')
                    self.assertEqual(args[args.index('builders') + 1], '')
                    self.assertIn('--no-accept-flake-config', args)
                    if args[1] == 'build':
                        self.assertEqual(args[-1], REF)
                        binary = root/'libexec/putgd/bin/putgd'
                        binary.parent.mkdir(parents=True)
                        binary.write_bytes(b'fixture')
                        return str(root)
                    self.assertEqual(args[1:3], ['profile', 'add'])
                    (profile/'bin').symlink_to(root/'libexec/putgd/bin')
                    return ''

                with patch.object(Path, 'home', return_value=Path(home)), \
                     patch.object(subprocess, 'check_output', side_effect=run), redirect_stdout(io.StringIO()) as output:
                    if override:
                        with self.assertRaisesRegex(RuntimeError, 'signed Cachix substitution'):
                            nightly_nix.guest_install(REF, str(root), COMMIT, nightly_nix.CACHE)
                        self.assertFalse((profile/'bin').exists())
                    else:
                        nightly_nix.guest_install(REF, str(root), COMMIT, nightly_nix.CACHE)
                        receipt = json.loads(output.getvalue())
                        self.assertEqual(receipt['narHash'], signed['narHash'])
                        self.assertIn('/usr/bin/putgd', receipt['installedBinarySha256'])
                    with self.assertRaisesRegex(RuntimeError, 'already present'):
                        nightly_nix.guest_install(REF, str(root), COMMIT, nightly_nix.CACHE)


class GuestImage(unittest.TestCase):
    def test_pin_only_the_console_key(self):
        endpoint = '[127.0.0.1]:22446'
        with tempfile.TemporaryDirectory() as directory:
            run = Path(directory)
            public = run/'host-key.pub'
            key = 'ssh-ed25519 ' + 'A' * 68
            public.write_text(key + ' guest\n' + key + '\n')
            with self.assertRaisesRegex(lab.LabError, 'Invalid console'):
                lab.pin_serial_host_key(run, endpoint, time.monotonic() + 3)
            self.assertFalse((run/'known_hosts').exists())
            public.write_text('OVMF\r\n\x1b[2J' + key + ' guest\r\n')
            with patch.object(lab, 'command') as validate:
                lab.pin_serial_host_key(run, endpoint, time.monotonic() + 3)
                validate.assert_called_once()
            self.assertEqual((run/'known_hosts').read_text(), endpoint + ' ' + key + '\n')
            self.assertFalse(overlay_cleanup.nix_image(run/'nixos-disk-image/image.qcow2'))

    def test_uses_waybar_and_the_native_hyprland_witness(self):
        profile = lab.load_profile('nixos-hyprland')
        self.assertEqual(profile['session_process'], '.waybar-wrapped')
        policy = load_profile('nixos-hyprland-wayland')
        self.assertEqual(policy['compositor']['kind'], 'hyprctl')
        self.assertEqual(policy['notification_server'], 'mako')
        self.assertNotIn('reveal', policy['tray']['pixels'])
