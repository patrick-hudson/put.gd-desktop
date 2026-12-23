"""Controller contracts. No release, cache, build or desktop is contacted."""
from contextlib import redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from urllib.error import HTTPError

from tools.lab import lab, nightly_desktops, nightly_nix, overlay_cleanup
from tools.lab.surface_driver.api import RecipeBlocked
from tools.lab.surface_driver.context import DriverContext
from tools.lab.surface_driver.fixtures.live_outcomes import admit
from tools.lab.surface_driver.profiles import load_profile

TAG = 'v26.1218.8782-nightly'
COMMIT = '0123456789' * 4
REF = 'github:putgd/put.gd-desktop/' + TAG + '#putgd'
STORE = '/nix/store/' + 'a' * 32 + '-putgd-' + COMMIT[:12]


class PublishedFlake(unittest.TestCase):
    def test_flake_and_guest_trust_the_same_cache(self):
        self.assertEqual(nightly_nix.CACHE, 'https://putgd.cachix.org')
        root = Path(__file__).resolve().parents[2]
        for path in ('flake.nix', 'tools/lab/nixos66/nightly-image.nix'):
            text = (root / path).read_text()
            self.assertIn('extra-substituters = [ "' + nightly_nix.CACHE + '" ];', text)
            self.assertIn('putgd.cachix.org-1:+oejJEmBvrMmbYFKuDmumlKjeWm3P3+AWiiFTr7Y0oI=', text)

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
            request = fetch.call_args.args[0]
            self.assertEqual(request.full_url, nightly_nix.CACHE + '/' + 'a' * 32 + '.narinfo')
            self.assertEqual(request.get_header('User-agent'), 'putgd-nightly-desktops/1.0')

    def test_cold_signed_substitution_only(self):
        signed = dict(narHash='sha256-example', signatures=['putgd.cachix.org-1:example'])
        for override in (dict(ultimate=True), dict(signatures=[]), dict(signatures=['other.cachix.org-1:example']),
                         dict(narHash='wrong'), {}):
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
    def test_live_proton_uses_only_the_current_store_disk_under_the_builder_lock(self):
        row = dict(live=True, s3=False, proton=True, desktop='nixos-hyprland-wayland')
        cells = nightly_desktops.row_cells(row, 'waiting', 'nixos66')
        self.assertEqual(set(cells).intersection(nightly_desktops.LIVE), {'proton_region_upload'})
        state = dict(profile='nixos-hyprland', golden='/synthetic/putgd-lab/nixos-hyprland-image/disk.qcow2')
        ctx = SimpleNamespace(destination='proton', placement='guest', host='nixos66', desktop=row['desktop'],
                              target=SimpleNamespace(physical=None, run=Path('/synthetic/run')),
                              profile={'guest': state['profile']}, _live_admitted=True)
        with patch.object(Path, 'home', return_value=Path('/synthetic')), \
             patch.object(lab, 'state', return_value=state), \
             patch.object(overlay_cleanup, 'nix_image', return_value=True) as immutable, \
             patch.dict('os.environ', PUTGD_TIER1_SESSION='synthetic-session'), \
             patch('tools.lab.desktop_lock.Desktop', side_effect=RecipeBlocked('lock denied')) as lock:
            for ctx.package in ('appimage', 'nix'):
                with self.assertRaisesRegex(RecipeBlocked, 'lock denied'):
                    admit(ctx)
            self.assertEqual(lock.call_count, 2)
            lock.reset_mock()
            for ctx.destination, immutable.return_value in [('s3', True), ('proton', False)]:
                with self.assertRaisesRegex(RecipeBlocked, 'NixOS Live Proton'):
                    admit(ctx)
            immutable.return_value = True
            state['golden'] = '/synthetic/other/disk.qcow2'
            with self.assertRaisesRegex(RecipeBlocked, 'NixOS Live Proton'):
                admit(ctx)
            lock.assert_not_called()

    def test_retire_store_disk_without_an_external_lab_images_root(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            run = root/'work/lab-runs/guest'
            run.mkdir(parents=True)
            base = root/'nix/store'/('a' * 32 + '-nixos-disk-image')/'disk.qcow2'
            base.parent.mkdir(parents=True)
            base.write_bytes(b'golden')
            disk = run/'disk.qcow2'
            info = dict(schemaVersion=1, id='guest', profile='nixos-hyprland', overlay=str(disk),
                        golden=str(base), golden_sha256=hashlib.sha256(base.read_bytes()).hexdigest())
            (run/'state.json').write_text(json.dumps(info))

            def check(run, *, evidence_manifest, images_root):
                self.assertIsNone(images_root)
                self.assertEqual(overlay_cleanup._run_state(run, images_root), (run, disk, base, 'guest'))
                overlay_cleanup._check_chains(disk, base, images_root)
                return {'checked': True}

            with patch.object(overlay_cleanup, 'ROOT', root), \
                 patch.object(overlay_cleanup, 'nix_image', side_effect=lambda path: path == base), \
                 patch.object(overlay_cleanup, '_chain', return_value=[disk, base]), \
                 patch.object(lab, 'cleanup_overlay', side_effect=check) as cleanup:
                nightly_desktops.finish_retirement(run, root)
                cleanup.assert_called_once()
                base.write_bytes(b'changed')
                with self.assertRaisesRegex(overlay_cleanup.CleanupError, 'differs'):
                    nightly_desktops.finish_retirement(run, root)

    def test_pin_only_the_console_key(self):
        endpoint = '[127.0.0.1]:22446'
        with tempfile.TemporaryDirectory() as directory:
            run = Path(directory)
            with self.assertRaisesRegex(lab.LabError, 'QEMU exited during boot'):
                lab.pin_serial_host_key(run, endpoint, time.monotonic() + 3, -1)
            public = run/'host-key.pub'
            key = 'ssh-ed25519 ' + 'A' * 68
            public.write_text(key + ' guest\n' + key + '\n')
            with self.assertRaisesRegex(lab.LabError, 'Invalid console'):
                lab.pin_serial_host_key(run, endpoint, time.monotonic() + 3, os.getpid())
            self.assertFalse((run/'known_hosts').exists())
            public.write_text('OVMF\r\n\x1b[2J' + key + ' guest\r\n')
            with patch.object(lab, 'command') as validate:
                lab.pin_serial_host_key(run, endpoint, time.monotonic() + 3, os.getpid())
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

    def test_tier_1_reads_the_same_profile_whatever_the_map_checks_need(self):
        with tempfile.TemporaryDirectory() as folder:
            target = SimpleNamespace(root=folder, physical=None)
            environment = dict(desktop='nixos-hyprland-wayland', host='boat', placement='boat', package='appimage', destination='local')
            ctx = DriverContext(target, environment, load_profile('nixos-hyprland-wayland'), folder, folder)
            for name in (None, 'outcomes.tray_menu', 'tray.context_menu', 'outcomes_live.live_upload'):
                ctx.begin(name and SimpleNamespace(name=name, timeout=60))
                with self.subTest(recipe=name):
                    tray, banner = ctx.profile['tray'], ctx.profile['notifications']['ocr_area']
                    self.assertEqual(banner['anchor'], 'top-right')
                    self.assertEqual(ctx.profile['compositor']['kind'], 'hyprctl')
                    self.assertNotIn('map_checks', ctx.profile)
                    if name == 'tray.context_menu':
                        self.assertEqual(tray['icon'], {'name': '*', 'role': 'icon', 'application': 'waybar'})
                        self.assertEqual((tray['resident_notifications'], tray['menu']['names_can_be_old'], banner['width']), (True, True, 312))
                        self.assertEqual(ctx.profile['compositor']['shell_application'], 'waybar')
                        continue
                    # What the nightly recipes were written for: no label "put.gd" on the bar, so they read the menu's pixels.
                    self.assertEqual(tray['icon'], {'name': 'put.gd', 'role': 'label', 'application': 'waybar*'})
                    self.assertEqual((tray['resident_notifications'], tray.get('menu'), banner['width']), (False, None, 400))
                    self.assertFalse(ctx.profile['compositor'].get('shell_application'))
