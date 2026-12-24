"""The stand-in file dialog on a desktop whose login runs the portal itself, as Budgie's does: only that process is replaced, and it comes back."""
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import RecipeBlocked  # noqa: E402
from tools.lab.surface_driver.fixtures import dialogs  # noqa: E402

GDBUS = """#!/bin/sh
case "$*" in
*GetConnectionUnixProcessID*) for p in /proc/[0-9]*; do [ "$(readlink $p/exe 2>/dev/null)" = "PROGRAM" ] && echo "(uint32 ${p#/proc/},)" && exit; done; exit 1;;
*introspect*) cat "HERE/talk";;
esac
"""
# The user's systemd: runs what comes after the options, and knows its process by the name of the unit.
SYSTEMD_RUN = """#!/bin/sh
while case "$1" in --unit=*) unit=${1#--unit=};; --*) ;; *) false;; esac; do shift; done
"$@" < /dev/null > /dev/null 2>&1 &
echo $! > "HERE/$unit"
"""
SYSTEMCTL = """#!/bin/sh
for unit; do :; done
cat "HERE/$unit"
"""


@unittest.skipUnless(sys.platform == 'linux', 'reads /proc')
class OwnPortal(unittest.TestCase):
    def setUp(self):
        self.here = Path(tempfile.mkdtemp(prefix='own-portal-')).resolve()
        self.addCleanup(shutil.rmtree, self.here)
        self.program, self.record = self.here / 'xdg-desktop-portal', self.here / 'putgd-lab-portal.json'
        shutil.copy(os.path.realpath('/bin/sh'), self.program)      # any program of our own that waits
        os.mkfifo(self.here / 'wait')
        (self.here / 'service').write_text('[D-BUS Service]\nExec=%s\n' % self.program)
        (self.here / 'cgroup').write_text('0::/user.slice/user-1000.slice/session-1.scope\n')
        (self.here / 'talk').write_text('<node>\n</node>\n')
        self.tool('gdbus', GDBUS.replace('PROGRAM', str(self.program)).replace('HERE', str(self.here)))
        self.tool('systemd-run', SYSTEMD_RUN.replace('HERE', str(self.here)))
        self.tool('systemctl', SYSTEMCTL.replace('HERE', str(self.here)))
        self.login('wayland')
        self.argv = [str(self.program), '-c', 'read x < %s; :' % (self.here / 'wait')]
        self.environment = {'PATH': os.environ['PATH'], 'MARK': 'of the desktop'}
        self.first = subprocess.Popen(self.argv, env=self.environment, cwd=self.here)
        self.addCleanup(self.first.wait)
        self.addCleanup(self.end)

    def tool(self, name, text):
        (self.here / name).write_text(text)
        (self.here / name).chmod(0o755)

    def login(self, kind):
        self.tool('loginctl', '#!/bin/sh\nprintf "Type=%s\\nActive=yes\\nUser=%d\\n"\n' % (kind, os.getuid()))

    def running(self):
        """The processes of our own copy of the program."""
        found = []
        for proc in Path('/proc').glob('[0-9]*'):
            try:
                if os.readlink(proc / 'exe') == str(self.program):
                    found.append(int(proc.name))
            except OSError:
                pass
        return found

    def end(self):
        for pid in self.running():
            os.kill(pid, signal.SIGKILL)

    def own(self, code, **given):
        code = code.replace('/usr/share/dbus-1/services/org.freedesktop.portal.Desktop.service', str(self.here / 'service'))
        code = code.replace("(proc / 'cgroup')", 'Path(%r)' % str(self.here / 'cgroup'))

        def shell(script, timeout, cleanup):
            self.assertTrue(cleanup)        # the end of the check's time must not cut it in the middle
            done = subprocess.run(['sh'], input=script, capture_output=True, text=True, timeout=40,
                                  env=dict(os.environ, PATH='%s:%s' % (self.here, os.environ['PATH']), PIPEWIRE_RUNTIME_DIR=str(self.here)))
            self.assertEqual(done.returncode, 0, done.stderr)
            return {'returncode': 0, 'stdout': done.stdout, 'stderr': done.stderr}
        return dialogs._own(SimpleNamespace(shell=shell), code, **given)

    def find(self):
        return self.own(dialogs.FIND, SESSION_TYPE='wayland')

    def again(self, folder):
        return self.own(dialogs.AGAIN, STAND_IN=folder)

    def one(self):
        pid, = self.running()
        environment = dict(line.split('=', 1) for line in Path('/proc/%d/environ' % pid).read_text().split('\0')[:-1])
        return pid, Path('/proc/%d/cmdline' % pid).read_text().split('\0')[:-1], environment, os.readlink('/proc/%d/cwd' % pid)

    def test_it_is_replaced_and_comes_back_as_it_was(self):
        before = self.one()
        self.assertIsNone(self.find())
        self.assertEqual(self.record.stat().st_mode & 0o777, 0o600)
        self.assertIsNone(self.again('/the/stand-in'))
        during = self.one()
        self.assertNotEqual(during[0], before[0])
        self.assertEqual(during[1:], (self.argv, dict(self.environment, XDG_DESKTOP_PORTAL_DIR='/the/stand-in'), str(self.here)))
        self.assertIsNone(self.again(None))
        after = self.one()
        self.assertNotIn(after[0], (before[0], during[0]))
        self.assertEqual(after[1:], before[1:])

    def test_the_next_check_in_the_same_login_knows_it_again(self):
        before = self.one()
        for _ in range(2):
            self.assertIsNone(self.find())
            self.assertIsNone(self.again('/the/stand-in'))
            self.assertIn('XDG_DESKTOP_PORTAL_DIR', self.one()[2])
            self.assertIsNone(self.again(None))
            (self.here / 'cgroup').write_text('0::/user.slice/user-1000.slice/user@1000.service/app.slice/putgd-lab-portal.service\n')
        self.assertEqual(self.one()[1:], before[1:])

    def test_our_own_one_that_never_took_its_name_ends_on_the_way_back(self):
        self.assertIsNone(self.find())
        self.assertIsNone(self.again('/the/stand-in'))
        ours = self.one()[0]
        self.tool('gdbus', GDBUS.replace('PROGRAM"', str(self.program) + '" ] && [ "${p#/proc/}" != "%d"' % ours).replace('HERE', str(self.here)))
        self.assertIsNone(self.again(None))
        self.assertNotEqual(self.one()[0], ours)
        self.assertNotIn('XDG_DESKTOP_PORTAL_DIR', self.one()[2])

    def test_a_start_that_was_cut_short_is_found_by_its_unit(self):
        self.assertIsNone(self.find())
        self.assertIsNone(self.again('/the/stand-in'))
        ours = self.one()[0]
        self.record.write_text(json.dumps(dict(json.loads(self.record.read_text()), pid=None, start=None)))
        self.assertIsNone(self.again(None))
        self.assertNotEqual(self.one()[0], ours)

    def test_one_that_died_meanwhile_is_started_again(self):
        self.assertIsNone(self.find())
        self.assertIsNone(self.again('/the/stand-in'))
        self.end()
        while self.running():
            time.sleep(.05)
        self.assertIsNone(self.again(None))
        self.assertNotIn('XDG_DESKTOP_PORTAL_DIR', self.one()[2])

    def test_a_portal_that_someone_uses_is_left_alone_also_at_the_end(self):
        self.assertIsNone(self.find())
        (self.here / 'talk').write_text('<node>\n  <node name="1_42"/>\n</node>\n')
        self.assertRegex(self.again('/the/stand-in'), 'is using')
        self.assertIsNone(self.again(None))
        self.assertEqual(self.running(), [self.first.pid])

    def test_a_process_that_is_not_the_one_found_is_left_alone(self):
        self.assertIsNone(self.find())
        kept = json.loads(self.record.read_text())
        self.record.write_text(json.dumps(dict(kept, start='1')))       # the number was given to another process since
        self.assertRegex(self.again('/the/stand-in'), 'something else')
        self.assertEqual(self.running(), [self.first.pid])

    def test_what_is_not_the_portal_of_this_login_is_left_alone(self):
        def service():
            (self.here / 'cgroup').write_text('0::/user.slice/user-1000.slice/user@1000.service/session.slice/xdg-desktop-portal.service\n')
        for change, why in ((lambda: self.login('tty'), 'another login'), (service, 'not run in a login session'),
                            (lambda: (self.here / 'service').write_text('Exec=/usr/libexec/xdg-desktop-portal\n'), 'another program')):
            change()
            with self.subTest(why):
                self.assertRegex(self.find(), why)
        self.end()
        self.first.wait()
        self.assertRegex(self.find(), 'nothing runs')
        self.assertFalse(self.record.exists())


class TheWay(unittest.TestCase):
    def failure(self, target, no=None, placement='guest'):
        """Set up the stand-in where the portal's service needs a target in this state, and clean up. Returns the commands and the scripts.
        NO: what the guest says when the portal should be replaced."""
        asked, ran, later = [], [], []

        def shell(script, timeout=None, cleanup=False):
            if 'PUTGD_PORTAL' in script:
                ran.append(script)
                return {'returncode': 0, 'stderr': '', 'stdout': json.dumps({'no': no} if no and 'START =' in script else {})}
            asked.append(script)
            return {'returncode': 0, 'stderr': '', 'stdout': 'graphical-session.target\n' if '-p Requisite ' in script else target + '\n' if '-p ActiveState ' in script else ''}
        scope = SimpleNamespace(ctx=SimpleNamespace(placement=placement, host='lab', profile={'session': 'wayland'}, shell=shell), root='/run/x',
                                defer=lambda label, function, **more: later.append(function),
                                **{name: lambda *a, **k: None for name in ('initialize', 'write', 'python', 'launch')})
        dialogs.failure(scope)
        for function in later:
            function()
        return [s for s in asked if 'restart' in s], ran

    def test_a_portal_that_systemd_can_start_keeps_its_way(self):
        restarts, ran = self.failure('active')
        self.assertEqual((len(restarts), ran), (2, []))

    def test_the_desktops_own_one_is_put_in_and_back_without_systemd(self):
        restarts, ran = self.failure('inactive')
        self.assertEqual(restarts, [])
        self.assertEqual([re.findall("^if ('/run/x/portals'|None):$", code, re.M) for code in ran], [[], ["'/run/x/portals'"], ['None']])

    def test_one_that_can_not_be_replaced_blocks(self):
        with self.assertRaisesRegex(RecipeBlocked, 'could not be started again: a program is using the portal now'):
            self.failure('inactive', no='a program is using the portal now')

    def test_a_real_desktop_is_left_alone(self):
        with self.assertRaisesRegex(RecipeBlocked, 'disposable guest'):
            self.failure('inactive', placement='native')


if __name__ == '__main__':
    unittest.main()
