"""The clean-up of the Ubuntu guest against a scripted dpkg and apt; no VM is started."""
import contextlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab import fresh_guest, image_libraries, lab, multi_output_checks, nightly_desktop_guest
from tools.lab.map_suite import guest as map_guest
from tools.lab.map_suite.api import CouldntRun


class Ubuntu:
    """A guest's packages. `apt` may change what the plan says and what a purge does."""

    def __init__(self, extra, version='26.04', plan=(), purge=None, status=0):
        listed = [name for name in fresh_guest.UBUNTU[1].read_text().splitlines() if name and name[0] != '#']
        self.states = dict.fromkeys(listed + ['openssh-server', 'linux-image-7.0.0-38-generic'] + list(extra), 'installed')
        self.version, self.plan, self.status, self.calls = version, plan, status, []
        self.purge = purge or (lambda names: [self.states.pop(name) for name in names])

    def ssh(self, run, script, timeout=60):
        if script == fresh_guest.LOOK:
            # dpkg names the processor of a package that may be there for two; apt does so only for the other one.
            return 'release ubuntu %s\n' % self.version + ''.join('%s %s\n' % (s, n + ':amd64' * (n == 'libgl1')) for n, s in self.states.items())
        how, names = re.search(r'Timeout=120 (-[sy]) purge -- (.*?) <', script).groups()
        self.calls.append(how)
        names = names.split()
        if how == '-y':
            self.purge(names)
        return '\n'.join([*('Purg %s [1]' % name for name in names), *self.plan, 'exit %d' % self.status, ''])


class FreshGuest(unittest.TestCase):
    def clean(self, guest, profile='gnome-wayland'):
        with tempfile.TemporaryDirectory() as out, patch.object(lab, 'verify_owned_guest'), \
                patch.object(lab, 'state', return_value={'profile': profile}), patch.object(lab, 'ssh', guest.ssh):
            try:
                return fresh_guest.clean(Path('run'), out)
            finally:
                path = Path(out)/'fresh-guest.json'
                self.report = json.loads(path.read_text()) if path.exists() else None
                log = Path(out)/'fresh-guest.log'
                self.log = log.read_text() if log.exists() else ''

    def stops(self, guest, reason, calls):
        with self.assertRaisesRegex(RuntimeError, reason) as caught:
            self.clean(guest)
        self.assertIs(type(caught.exception), RuntimeError)     # Tier 1 shows only those words, never a LabError's
        self.assertFalse(self.report['clean'])
        self.assertTrue(self.report['error'])
        self.assertEqual(guest.calls, calls)

    def test_a_former_build_machine_loses_what_a_new_ubuntu_does_not_have(self):
        guest = Ubuntu(['libopengl0', 'g++', 'putgd', 'libgl1:i386'])
        guest.states.update({'old-tool': 'config-files', 'never-there': 'not-installed'})
        self.assertEqual(self.clean(guest)['extra'], ['g++', 'libgl1:i386', 'libopengl0', 'old-tool', 'putgd'])
        self.assertTrue(self.report['clean'])
        self.assertEqual(guest.calls, ['-s', '-y'])
        self.assertNotIn('libopengl0', guest.states)
        self.assertLessEqual({'openssh-server', 'linux-image-7.0.0-38-generic', 'libgl1'}, set(guest.states))

    def test_a_new_ubuntu_needs_no_root_and_other_desktops_stay_as_they_are(self):
        guest = Ubuntu(fresh_guest.KEEP)
        self.assertTrue(self.clean(guest)['clean'])
        self.assertEqual(guest.calls, [])
        kubuntu = Ubuntu(['g++'])
        self.assertIsNone(self.clean(kubuntu, 'kde-wayland'))
        self.assertIn('g++', kubuntu.states)

    def test_nothing_is_removed_when_apt_would_touch_what_stays(self):
        for word in ('Remv', 'Purg'):
            self.stops(Ubuntu(['libopengl0'], plan=[word + ' gnome-shell [50.1]']), 'also remove packages that stay: gnome-shell', ['-s'])
        self.stops(Ubuntu(['libopengl0'], plan=['Inst libfoo (1)']), 'would install packages: libfoo', ['-s'])
        self.stops(Ubuntu(['libopengl0'], status=100), 'apt refused', ['-s'])

    def test_a_guest_that_is_not_clean_afterwards_stops_the_run(self):
        self.stops(Ubuntu(['libopengl0'], purge=lambda names: None), 'packages were left: libopengl0', ['-s', '-y'])
        guest = Ubuntu(['libopengl0'])
        guest.purge = lambda names: [guest.states.pop(name) for name in [*names, 'gnome-shell']]
        self.stops(guest, 'packages that stay were lost: gnome-shell', ['-s', '-y'])
        self.stops(Ubuntu(['libopengl0'], version='26.10'), 'not Ubuntu 26.04', [])

        for error in (subprocess.TimeoutExpired('ssh', 900), lab.LabError('ssh lab@192.0.2.1 failed')):
            def breaks(names):
                raise error
            self.stops(Ubuntu(['libopengl0'], purge=breaks), 'made like a new Ubuntu: the connection broke or a step took too long', ['-s', '-y'])
            self.assertNotIn('exit 0', self.log)    # the plan's own good end would say that all went well

    def test_the_list_has_what_the_appimage_may_take_from_the_system_and_not_libopengl0(self):
        names = set(fresh_guest.UBUNTU[1].read_text().splitlines())
        self.assertNotIn('libopengl0', names)
        self.assertLessEqual({'libgl1', 'libegl1', 'libva2', 'gnome-shell'}, names)
        self.assertFalse(names & set(fresh_guest.KEEP))

    def test_a_map_check_says_why_its_guest_could_not_be_made_new(self):
        def start(error):
            with tempfile.TemporaryDirectory() as folder, patch.object(map_guest, 'free_display', lambda *_: 72), patch.object(lab, 'QMP'), \
                    patch.object(lab, 'state', return_value={'pid': 1}), patch.object(nightly_desktop_guest, 'before_install', side_effect=error), \
                    contextlib.redirect_stdout(io.StringIO()):
                lab.QMP.return_value.__enter__.return_value.execute.return_value = ''
                job = Mock()
                job.run.return_value.returncode = 0
                map_guest.launch(dict(profile='p', golden='g', bootstrapKey='k', desktop='d'), Path(folder), Path(folder), job)
        with self.assertRaisesRegex(CouldntRun, '^packages were left: g$'):
            start(RuntimeError('packages were left: g'))
        with self.assertRaises(lab.LabError):       # its words may name an address
            start(lab.LabError('ssh lab@192.0.2.1 failed'))

    def test_updaters_are_held_before_the_packages_go(self):
        order = []
        with patch.object(nightly_desktop_guest, 'hold_package_updates', lambda *_: order.append('hold')), \
                patch.object(fresh_guest, 'clean', lambda *_: order.append('clean')):
            nightly_desktop_guest.before_install('run', 'out')
        self.assertEqual(order, ['hold', 'clean'])


class Tools(unittest.TestCase):
    """The lab's own tools, which the clean-up may have taken off."""

    def install(self, profile='gnome-wayland-appimage', **says):
        """The commands of prepare_apt, and what stopped it. SAYS is what apt answers to one of them, or the error it ends with."""
        did, self.scripts, self.logs = [], [], {}
        installed = ['xclip', 'libgl1']

        def ssh(run, script, timeout=60):
            if script == fresh_guest.LOOK:
                return 'release ubuntu 26.04\n' + ''.join('installed %s\n' % name for name in installed)
            if 'dpkg-query -L' in script:
                return '/.\n/usr/lib/x86_64-linux-gnu/libOpenGL.so.0\n/usr/lib/x86_64-linux-gnu/libOpenGL.so.0.0.0\n/usr/lib/x86_64-linux-gnu/dri/foo.so\n/usr/share/doc/libopengl0\n'
            did.append(next(word for word in ('-s install', 'update', '-y install', 'install -y') if word in script))
            self.scripts.append(script)
            answer = says.get({'-s install': 'plan', 'update': 'update'}.get(did[-1], 'install'), 'exit 0\n')
            if isinstance(answer, Exception):
                raise answer
            if did[-1] == '-y install':
                installed.append('libopengl0')
            return answer
        with tempfile.TemporaryDirectory() as out, patch.object(lab, 'ssh', ssh), patch.object(lab, 'state', return_value={'profile': profile}):
            try:
                nightly_desktop_guest.prepare_apt('run', Path(out))
            except RuntimeError as error:
                self.assertIs(type(error), RuntimeError)
                did.append(str(error))
            self.logs = {path.name: path.read_text() for path in Path(out).iterdir()}
        return did

    def test_what_the_tools_bring_is_in_the_result(self):
        self.assertEqual(self.install(plan='Inst xclip (2)\nexit 0\n'), ['update', '-s install', '-y install'])
        self.assertIn('python3-gi-cairo', self.scripts[-1])
        brought = json.loads(self.logs['lab-libraries.json'])
        self.assertEqual((brought['packages'], brought['libraries']), (['libopengl0'], ['libOpenGL.so.0']))

    def test_the_other_systems_do_what_they_always_did(self):
        self.assertEqual(self.install('kde-wayland', plan='Inst xclip (1)\n'), ['-s install', 'install -y'])
        self.assertNotIn('python3-gi-cairo', ' '.join(self.scripts))
        self.assertEqual(self.install('cinnamon-x11', plan='Inst mesa-libgallium (1)\n'), ['-s install', 'desktop-package transaction refused'])

    def test_a_plan_that_touches_the_desktop_or_removes_something_is_refused(self):
        self.assertEqual(self.install(plan='Inst mesa-libgallium [1] (2)\nexit 0\n')[2:], ['desktop-package transaction refused'])
        for word in ('Remv', 'Purg'):
            self.assertIn('apt would remove nautilus', self.install(plan=word + ' nautilus [1]\nexit 0\n')[2])

    def test_every_step_that_fails_stops_the_run_and_leaves_its_words(self):
        late = subprocess.TimeoutExpired('ssh', 900, output=b'Get:1 xclip\n')
        for step, log, calls in (('update', 'probe-refresh.txt', 1), ('plan', 'probe-plan.txt', 2), ('install', 'probe-install.txt', 3)):
            did = self.install(**{step: 'E: no network\nexit 100\n'})
            self.assertEqual(len(did), calls + 1)
            self.assertIn(log + ' has its words', did[-1])
            self.assertIn('E: no network', self.logs[log])
            did = self.install(**{step: late})
            self.assertIn('a step took too long', did[-1])
            self.assertIn('Get:1 xclip', self.logs[log])

    def test_reading_the_package_lists_waits_for_their_lock_and_for_nothing_else(self):
        lock = 'E: Could not get lock /var/lib/apt/lists/lock. It is held by process 7 (apt-get)'
        for answers, runs, end in (([(100, lock), (0, 'Hit:1')], 2, 'exit 0\n'), ([(100, 'E: Failed to fetch')], 1, 'exit 100\n')):
            with tempfile.TemporaryDirectory() as folder:
                bin = Path(folder)
                (bin / 'sudo').write_text('#!/bin/sh\necho >> %s/calls\ncase $(wc -l < %s/calls) in\n' % (bin, bin) + ''.join(
                    "%d) echo '%s'; exit %d;;\n" % (number, words, code) for number, (code, words) in enumerate(answers, 1)) + 'esac\n')
                (bin / 'sleep').write_text('#!/bin/sh\n')
                for name in ('sudo', 'sleep'):
                    (bin / name).chmod(0o755)
                said = subprocess.run(['sh', '-s'], input=nightly_desktop_guest.REFRESH, capture_output=True, text=True, timeout=20,
                                      env=dict(os.environ, PATH='%s:%s' % (bin, os.environ['PATH']))).stdout
                self.assertTrue(said.endswith(end), said)
                self.assertEqual((bin / 'calls').read_text().count('\n'), runs)


GL = 'libOpenGL.so.0'


class Image(unittest.TestCase):
    """What the AppImage finds in the clean guest, before anything of the lab's can hide a gap."""

    def look(self, files, ldd):
        """FILES: name in the image -> the libraries it lists. LDD: the same name -> what the loader says."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder).resolve()
            for name, needs in files.items():
                (root / name).parent.mkdir(parents=True, exist_ok=True)
                (root / name).write_bytes(b'\x7fELF' + b''.join(b'\0' + need.encode() for need in needs) + b'\0')

            def run(argv, **options):
                self.assertEqual(options['env']['LD_LIBRARY_PATH'], '%s/usr/lib:%s/usr/lib/putgd' % (root, root))
                said = ldd.get(str(Path(argv[1]).relative_to(root)), '')
                return subprocess.CompletedProcess(argv, 0 if said else 1, said.replace('IMAGE', str(root)), '' if said else 'ldd: broken')
            with patch.object(image_libraries.subprocess, 'run', run):
                return image_libraries.look(root, json.loads(fresh_guest.ALLOWED.read_text()))

    def test_a_missing_library_is_named_with_the_files_that_list_it(self):
        gone = '\t%s => not found\n' % GL
        found = self.look({'usr/bin/putgd': ['libQt6Gui.so.6'], 'usr/lib/libQt6Gui.so.6': [GL], 'usr/plugins/platforms/libqxcb.so': [GL]},
                          {'usr/bin/putgd': '\tlibQt6Gui.so.6 => IMAGE/usr/lib/libQt6Gui.so.6 (0x1)\n' + gone,
                           'usr/lib/libQt6Gui.so.6': gone, 'usr/plugins/platforms/libqxcb.so': gone})
        self.assertEqual(found, dict(files=3, unread=[], notOnTheList={}, missing={GL: ['usr/lib/libQt6Gui.so.6', 'usr/plugins/platforms/libqxcb.so']}))
        self.assertIn(GL + ' (needed by usr/lib/libQt6Gui.so.6, usr/plugins/platforms/libqxcb.so)', fresh_guest.lacking(found))

    def test_a_gap_nobody_in_the_image_lists_and_a_system_that_is_too_old_count_too(self):
        found = self.look({'usr/bin/putgd': []}, {'usr/bin/putgd': "\tlibXau.so.6 => not found\nusr/bin/putgd: /lib/libc.so.6: version `GLIBC_2.99' not found (required by usr/bin/putgd)\n"})
        self.assertEqual(found['missing'], {'libXau.so.6': ['usr/bin/putgd'], 'libc.so.6 with GLIBC_2.99': ['usr/bin/putgd']})

    def test_only_what_the_builds_own_list_excuses_is_excused(self):
        x11, va = 'libva-x11.so.2', 'libva.so.2'
        plugin = 'usr/lib/gstreamer-1.0/libgstvaapi.so'
        gone = '\t%s => not found\n'
        files = {plugin: [x11, va], image_libraries.FALLBACK + '/' + va: []}
        said = {plugin: gone % x11 + gone % va, image_libraries.FALLBACK + '/' + va: '\tstatically linked\n'}
        self.assertEqual(self.look(files, said)['missing'], {})
        self.assertEqual(self.look({plugin: [va]}, {plugin: gone % va})['missing'], {va: [plugin]})
        self.assertEqual(self.look({'usr/bin/putgd-record': [x11]}, {'usr/bin/putgd-record': gone % x11})['missing'], {x11: ['usr/bin/putgd-record']})

    def test_a_library_of_the_system_that_the_list_does_not_have_is_written_down(self):
        there = '\t%s => /usr/lib/x86_64-linux-gnu/%s (0x1)\n'
        found = self.look({'usr/bin/putgd': ['libc.so.6', 'libfoo.so.1']}, {'usr/bin/putgd': ''.join(there % (n, n) for n in ('libc.so.6', 'libfoo.so.1', 'libbehind.so.1'))})
        self.assertEqual((found['missing'], found['notOnTheList']), ({}, {'libfoo.so.1': ['usr/bin/putgd']}))
        self.assertEqual(self.look({'usr/bin/putgd': []}, {})['unread'], ['usr/bin/putgd'])

    def test_a_look_that_did_not_work_stops_the_run_and_only_some_guests_get_one(self):
        def look(answer, profile='gnome-wayland-appimage'):
            with tempfile.TemporaryDirectory() as out, patch.object(lab, 'verify_owned_guest'), patch.object(lab, 'put') as put, \
                    patch.object(lab, 'state', return_value={'profile': profile}), patch.object(lab, 'ssh', side_effect=answer):
                return fresh_guest.look('run', 'putgd.AppImage', out), put.call_count
        good = dict(files=2, unread=[], missing={}, notOnTheList={})
        self.assertEqual(look([json.dumps(good)]), (good, 1))
        self.assertEqual(fresh_guest.lacking(good), '')
        for answer in (dict(good, files=0), dict(good, unread=['a'])):
            with self.assertRaisesRegex(RuntimeError, 'could not be looked up'):
                look([json.dumps(answer)])
        with self.assertRaisesRegex(RuntimeError, 'LabError'):
            look(lab.LabError('ssh failed (exit 1)'))
        self.assertEqual(look([json.dumps(good)], 'kde-wayland-appimage'), (good, 1))
        self.assertEqual(look([], 'cinnamon-x11-appimage'), (None, 0))
        self.assertEqual(fresh_guest.lacking(None), '')

    def test_the_monitor_checks_take_their_tools_from_apt_beside_an_appimage_too(self):
        for profile, manager in (('gnome-wayland-appimage', 'deb'), ('cinnamon-x11-appimage', 'deb'), ('aurora-kde-wayland', None)):
            args = Mock(desktop='d', package='appimage', profile=profile, sudo_password=False, artifact='a', layout='')
            with patch.object(multi_output_checks, 'install'), patch.object(lab, 'layout'), patch.multiple(fresh_guest, look=Mock(return_value=None)), \
                    patch.multiple(nightly_desktop_guest, before_install=Mock(), prepare=Mock()):
                multi_output_checks.prepare('run', args, 'out')
                self.assertEqual(nightly_desktop_guest.prepare.call_args.args[1].get('probePackageManager'), manager)


class Profiles(unittest.TestCase):
    def test_beside_an_appimage_the_entry_is_in_the_scripts_menu_of_nautilus(self):
        """The first Ubuntu row with a nightly's AppImage looked for it in the menu itself, where only the packages put it."""
        from tools.lab.surface_driver.profiles import load_profile
        for desktop, package, submenu in (('ubuntu-gnome-wayland', 'appimage', 'Scripts'), ('ubuntu-gnome-wayland', 'deb', None),
                                          ('fedora-gnome-wayland', 'appimage', 'Scripts'), ('mint-cinnamon-x11', 'appimage', None)):
            with self.subTest(desktop=desktop, package=package), tempfile.TemporaryDirectory() as out:
                folder = nightly_desktop_guest.write_profiles(dict(desktop=desktop, package=package), dict(command=['firefox']), Path(out) / 'profiles')
                before, now = load_profile(desktop)['file_manager'], load_profile(desktop, folder)['file_manager']
                self.assertEqual(now, before | ({'submenu': submenu} if submenu else {}))


if __name__ == '__main__':
    unittest.main()
