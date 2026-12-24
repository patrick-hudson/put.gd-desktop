"""Geometry and cleanup regressions. Run on the lab host, never as desktop proof."""
import itertools
import json
import os
from pathlib import Path
import signal
import socket
import sys
import tempfile
import time
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, call, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab.surface_driver.api import Recipe, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.target import RELEASE_TIMEOUT, Target, input_release
from tools.lab.surface_driver.context import DriverContext
from tools.lab.surface_driver.run import run_recipes


class SelectorMapping(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.ctx = DriverContext(SimpleNamespace(root='/tmp/sd-fake', physical=None),
                                 dict(desktop='mint-cinnamon-x11', host='boat', placement='boat', package='deb', destination='local'), {},
                                 self.directory.name, self.directory.name)
        self.box = dict(x=0, y=0, width=1280, height=800, pid=7, override_redirect=True)

    def test_a_drag_passes_the_points_on_its_way(self):
        seen = []
        self.ctx._guard, self.ctx._dimensions = (lambda **query: None), (lambda head: (100, 100))
        self.ctx.target = SimpleNamespace(physical=None, pointer=lambda x, y, *rest, head=0: seen.append((x, y)))
        self.ctx._drag_motion((0, 0), (20, 0), 100, 100, 'left', 0, 2, False, False, None, None, [None], ((10, 10),))
        self.assertEqual(seen, [(5, 5), (10, 10), (15, 5), (20, 0)])
        with self.assertRaisesRegex(RecipeBlocked, 'outside'):
            self.ctx.drag((0, 0), (20, 0), through=((10, 200),))

    def test_a_drag_that_leaves_its_window_asks_for_it_only_while_inside(self):
        asked, self.ctx._dimensions = [], (lambda head: (100, 100))
        self.ctx._guard, self.ctx.target = (lambda **query: asked.append(1)), SimpleNamespace(physical=None, pointer=lambda *at, head=0: None)
        self.ctx._drag_motion((0, 0), (40, 0), 100, 100, 'left', 0, 4, False, False, None, None, [None], (), dict(x=0, y=0, width=25, height=10))
        self.assertEqual(len(asked), 2)
        # On a second monitor at 200 % the window is at 110 of the desktop, and that is the pixel 20 there.
        del asked[:]
        self.ctx.profile = dict(self.ctx.profile, session='wayland', screens=[dict(head=1, x=100, y=0, scale=2)])
        self.ctx._drag_motion((20, 0), (60, 0), 100, 100, 'left', 1, 4, False, False, None, None, [None], (), dict(x=110, y=0, width=12, height=10))
        self.assertEqual(len(asked), 2)     # at 30 and at 40, which are 115 and 120

    def test_ambiguous_or_unowned_is_never_retried(self):
        for reason in ('geometry: RuntimeError: live window match is missing or ambiguous (2 matches)',
                       'geometry: unowned override-redirect target'):
            self.ctx._probe = Mock(side_effect=RecipeBlocked(reason))
            with self.assertRaisesRegex(RecipeBlocked, reason.replace('(', r'\(').replace(')', r'\)')):
                self.ctx.geometry('region')
            self.ctx._probe.assert_called_once()

    @patch('tools.lab.surface_driver.context.time.sleep')
    def test_a_selector_is_waited_for_until_the_compositor_has_its_window(self, sleep):
        early = ("geometry: RuntimeError: Wayland window cannot be placed on the desktop: Capture region: compositor window for 'Capture region' "
                 '(pid 7, 1280x800) is missing or ambiguous (0 matches); compositor has for pid 7: ')
        self.ctx._probe = Mock(side_effect=[RecipeBlocked(early + 'no windows'), self.box])
        self.ctx.geometry('region')
        self.assertEqual(self.ctx._probe.call_count, 2)
        self.ctx._probe = Mock(side_effect=RecipeBlocked(early + "'Album' 760x640"))  # another window of it: that is not the cover
        with self.assertRaisesRegex(RecipeBlocked, 'Album'):
            self.ctx.geometry('region')
        self.ctx._probe.assert_called_once()

    @patch('tools.lab.surface_driver.context.time.sleep')
    def test_the_list_of_windows_is_read_again_after_an_application_closed(self, sleep):
        closed = RecipeBlocked('windows: RuntimeError: accessibility walk incomplete: an application (pid 11) did not answer 1 call(s) '
                               'within 3000 ms (org.freedesktop.DBus.Error.NoReply: Remote peer disconnected)')
        self.ctx._probe = Mock(side_effect=[closed, [{'pid': 7}]])
        self.assertEqual(self.ctx.windows(), [{'pid': 7}])
        self.ctx._probe = Mock(side_effect=closed)  # one that stays silent still stops the check
        with self.assertRaisesRegex(RecipeBlocked, 'walk incomplete'):
            self.ctx.windows()
        self.assertEqual(self.ctx._probe.call_count, 3)
        self.ctx._probe = Mock(side_effect=RecipeBlocked('windows: compositor refused'))
        with self.assertRaisesRegex(RecipeBlocked, 'refused'):
            self.ctx.windows()
        self.ctx._probe.assert_called_once()


class PhysicalPointerSafety(unittest.TestCase):
    """Fake transports only: never connect to a desktop or an RFB listener."""
    def setUp(self):
        private = tempfile.TemporaryDirectory()
        self.addCleanup(private.cleanup)
        self.out = Path(private.name)
        self.held = json.dumps({'ok': True, 'state': 'held', 'expiresInSeconds': 600})
        self.expired = json.dumps({'ok': True, 'state': 'expired', 'expiresInSeconds': 0})
        self.target = Target.__new__(Target)
        self.target.run = self.out
        self.target.physical = SimpleNamespace(config={'name': 'f44', 'vnc_port': 59999},
                                               ssh=Mock(return_value=self.held))
        self.target._lock = ('f44', 'fake-session')
        self.target._last_heartbeat = self.target._lock_valid_until = 0
        self.target._verify_endpoints = Mock()
        self.target._rfb = Mock()
        self.target.info = {}
        self.environment = dict(desktop='mint-cinnamon-x11', host='f44', placement='native',
                                package='deb', destination='local', build='fake-transport-only')
        self.ctx = DriverContext(self.target, self.environment, {}, self.out, self.out)
        self.ctx._dimensions = lambda head: (100, 100)
        self.ctx._guard = lambda **query: {'backend': 'x11'}
        self.ctx.frame = lambda *args: None
        sleep = patch('tools.lab.surface_driver.context.time.sleep')
        sleep.start()
        self.addCleanup(sleep.stop)

    def click(self):
        self.ctx._pointer_click(10, 10, 'right', guarded=True)

    def test_a_click_keeps_when_the_button_went_down(self):
        with patch('tools.lab.surface_driver.context.time.monotonic', side_effect=itertools.count(100)):
            self.click()
        self.assertLess(self.ctx.pressed[0], self.ctx.pressed[1])

    def drag(self):
        self.ctx.drag((10, 10), (30, 30), button='right', steps=2, head=0)

    def refused(self, action, reason):
        with self.assertRaisesRegex(RecipeBlocked, reason):
            action()
        self.target._rfb.pointer_button.assert_not_called()

    def test_what_is_looked_at_during_a_drag_comes_before_the_release(self):
        did = []
        with patch.object(self.ctx, '_press', lambda *a: did.append('press')), patch.object(self.ctx, '_drag_motion', lambda *a: did.append('way')), \
                patch.object(self.ctx, '_release_pointer', lambda *a: did.append('release')):
            self.ctx._press_open = True
            self.ctx.drag((10, 10), (30, 30), held=lambda: did.append('look'))
            self.assertEqual(did, ['press', 'way', 'look', 'release'])

            def fails():
                raise RecipeBlocked('no picture')
            with self.assertRaisesRegex(RecipeBlocked, 'no picture'):
                self.ctx.drag((10, 10), (30, 30), held=fails)
        self.assertEqual(did[-1], 'release')

    def test_expired_lock_refuses_click_without_release(self):
        self.target.physical.ssh.return_value = self.expired
        self.refused(self.click, 'lock is no longer held')

    def test_expired_lock_refuses_drag_without_release(self):
        self.target.physical.ssh.return_value = self.expired
        self.refused(self.drag, 'lock is no longer held')

    def test_changed_endpoint_refuses_click_without_release(self):
        self.target._verify_endpoints.side_effect = RecipeBlocked('endpoint identity changed')
        self.refused(self.click, 'endpoint identity changed')

    def test_changed_endpoint_refuses_drag_without_release(self):
        self.target._verify_endpoints.side_effect = RecipeBlocked('endpoint identity changed')
        self.refused(self.drag, 'endpoint identity changed')

    def test_refused_press_never_opens_a_lazy_rfb_connection(self):
        self.target._rfb = None
        self.target._verify_endpoints.side_effect = RecipeBlocked('endpoint identity changed')
        with patch('tools.lab.surface_driver.target.rfb.RFB') as connect:
            for action in (self.click, self.drag):
                with self.assertRaisesRegex(RecipeBlocked, 'endpoint identity changed'):
                    action()
            connect.assert_not_called()

    def test_only_a_server_that_hung_up_over_a_new_screen_size_gets_a_new_connection(self):
        """Mint's, 2026-12-24: "Client does not support desktop size changes" (#3673)."""
        for hung_up in (False, True):
            with self.subTest(hung_up=hung_up), patch('tools.lab.surface_driver.target.rfb.RFB') as connect:
                ours, server = socket.socketpair()
                self.addCleanup(ours.close)
                self.addCleanup(server.close)
                old = self.target._rfb = Mock(sock=ours)
                server.sendall(b'2')     # a bell that nobody has read
                if hung_up:
                    server.close()
                self.target.screen_resized()
                self.assertEqual(old.close.called, hung_up)
                self.assertIs(self.target.vnc(), connect.return_value if hung_up else old)
        self.target._rfb = None
        self.target.screen_resized()        # a virtual machine has none
        self.assertIsNone(self.target._rfb)

    def test_lock_lost_mid_drag_withholds_release_and_names_host_and_button(self):
        self.target.physical.ssh.side_effect = [self.held, self.held, self.expired, self.expired]
        with self.assertRaisesRegex(RecipeBlocked, 'f44.*right.*may still be pressed'):
            self.drag()
        self.assertEqual(self.target._rfb.pointer_button.call_args_list,
                         [call(10, 10, 'right', True), call(20, 20, 'left', None)])
        self.assertTrue(self.ctx._input_poisoned)

    def test_endpoint_lost_mid_drag_withholds_release_and_names_host_and_button(self):
        self.target._verify_endpoints.side_effect = [None, None,
            RecipeBlocked('endpoint identity changed'), RecipeBlocked('endpoint identity changed')]
        with self.assertRaisesRegex(RecipeBlocked, 'f44.*right.*may still be pressed'):
            self.drag()
        self.assertEqual(self.target._rfb.pointer_button.call_args_list,
                         [call(10, 10, 'right', True), call(20, 20, 'left', None)])
        self.assertTrue(self.ctx._input_poisoned)

    def test_held_lock_releases_dispatched_click_after_fresh_checks(self):
        self.click()
        self.assertEqual(self.target._rfb.pointer_button.call_args_list,
                         [call(10, 10, 'right', True), call(10, 10, 'right', False)])
        self.assertEqual(self.target._verify_endpoints.call_count, 2)
        self.assertEqual(self.target.physical.ssh.call_count, 2)

    def test_held_lock_releases_dispatched_drag_after_fresh_checks(self):
        self.drag()
        self.assertEqual(self.target._rfb.pointer_button.call_args_list,
                         [call(10, 10, 'right', True), call(20, 20, 'left', None),
                          call(30, 30, 'left', None), call(30, 30, 'right', False)])
        self.assertEqual(self.target._verify_endpoints.call_count, 4)
        self.assertEqual(self.target.physical.ssh.call_count, 4)

    def test_a_double_click_checks_the_lock_once_and_a_slow_one_is_not_the_apps_fault(self):
        self.ctx._click_count = 2
        self.click()
        self.assertEqual(self.target._rfb.pointer_button.call_args_list,
                         [call(10, 10, 'right', True), call(10, 10, 'right', False)] * 2)
        self.assertEqual(self.target.physical.ssh.call_count, 1)
        with patch('tools.lab.surface_driver.context.DOUBLE_CLICK_SECONDS', -1):
            with self.assertRaisesRegex(RecipeBlocked, 'too slowly for a double-click'):
                self.click()
        self.assertEqual(self.target._rfb.pointer_button.call_args, call(10, 10, 'right', False))
        self.ctx._click_count = 1
        self.target.physical.ssh.reset_mock()
        self.click()   # and a single click keeps its check before each event
        self.assertEqual(self.target.physical.ssh.call_count, 2)

    def test_a_double_click_without_the_lock_presses_nothing(self):
        self.ctx._click_count = 2
        self.target.physical.ssh.return_value = self.expired
        self.refused(self.click, 'no longer held')
        self.target._rfb.pointer_button.assert_not_called()

    def test_release_forces_a_heartbeat_even_with_a_cached_lease(self):
        self.target._last_heartbeat = time.monotonic()
        self.target._lock_valid_until = time.monotonic() + 600
        self.target.physical.ssh.return_value = self.expired
        with self.assertRaisesRegex(RecipeBlocked, 'f44.*right.*may still be pressed'):
            self.target.release_pointer(10, 10, 100, 100, 'right')
        self.target._rfb.pointer_button.assert_not_called()

    def test_release_endpoint_failure_never_opens_a_lazy_rfb_connection(self):
        self.target._rfb = None
        self.target._verify_endpoints.side_effect = RecipeBlocked('endpoint identity changed')
        with patch('tools.lab.surface_driver.target.rfb.RFB') as connect:
            with self.assertRaisesRegex(RecipeBlocked, 'f44.*right.*may still be pressed'):
                self.target.release_pointer(10, 10, 100, 100, 'right')
            connect.assert_not_called()

    def test_deadline_after_physical_press_dispatch_still_releases_with_checks(self):
        def dispatch(x, y, button, down):
            if down:
                signal.raise_signal(signal.SIGALRM)
        self.target._rfb.pointer_button.side_effect = dispatch
        def deadline(*_):
            raise RecipeFailed('forced press deadline')
        previous = signal.signal(signal.SIGALRM, deadline)
        try:
            with self.assertRaisesRegex(RecipeFailed, 'forced press deadline'):
                self.click()
        finally:
            signal.signal(signal.SIGALRM, previous)
        self.assertEqual(self.target._rfb.pointer_button.call_args_list,
                         [call(10, 10, 'right', True), call(10, 10, 'right', False)])
        self.assertEqual(self.target._verify_endpoints.call_count, 2)

    def guest_drag_always_releases(self, failure):
        self.target.physical = self.target._lock = None
        def pointer(*args):
            if failure == ('press' if args[5] is True else 'move'):
                raise RecipeFailed('guest dispatch interrupted')
        with patch('tools.lab.surface_driver.target.lab.pointer', side_effect=pointer), \
             patch('tools.lab.surface_driver.target.lab.input_events') as send:
            if failure:
                with self.assertRaisesRegex(RecipeFailed, 'guest dispatch interrupted'):
                    self.drag()
            else:
                self.drag()
        send.assert_called_once()
        self.assertEqual(send.call_args.args, (self.target.run,
            [{'type': 'btn', 'data': {'button': 'right', 'down': False}}]))
        # Its own short budget: a deferred deadline is not held for long (#815).
        self.assertLessEqual(send.call_args.kwargs['timeout'], RELEASE_TIMEOUT)
        # One press, zero/two move attempts, then a fresh owned-endpoint
        # check before the button-up-only QMP packet.
        self.assertEqual(self.target._verify_endpoints.call_count,
                         {'press': 2, 'move': 3, None: 4}[failure])

    def test_guest_uncertain_press_always_releases_after_owned_endpoint_check(self):
        self.guest_drag_always_releases('press')

    def test_guest_interrupted_drag_always_releases_after_owned_endpoint_check(self):
        self.guest_drag_always_releases('move')

    def test_guest_completed_drag_releases_after_owned_endpoint_check(self):
        self.guest_drag_always_releases(None)

    def test_lost_lock_is_recorded_as_blocked_with_host_and_button(self):
        self.target.physical.ssh.side_effect = [self.held, self.expired, self.expired]
        rows = run_recipes(self.ctx, [Recipe(('editor.undo',), lambda ctx: self.drag())],
                           self.environment, self.out, 'physical-pointer-fakes', self.out/'coverage.json')
        self.assertEqual(rows[0].functional, 'blocked')
        receipt = json.loads((self.out/'receipt.json').read_text())['interactions'][0]
        self.assertRegex(receipt['note'], 'f44.*right.*may still be pressed')
        self.assertEqual(self.target._rfb.pointer_button.call_args_list, [call(10, 10, 'right', True)])


class Hygiene(unittest.TestCase):
    def test_invalid_or_symlinked_installer_receipt_refuses_before_starting_probe(self):
        """A malformed controller receipt cannot fall back to a guest-controlled path."""
        with tempfile.TemporaryDirectory() as td:
            root=Path(td);receipt=root/'package.json';target=self.probe_target();target.run=root
            with patch('tools.lab.surface_driver.target.subprocess.Popen') as process:
                for value in ({}, {'installedBinarySha256':{'/usr/bin/putgd-capture':'bad digest'}}):
                    receipt.write_text(json.dumps(value))
                    with self.subTest(value=value),self.assertRaisesRegex(RecipeBlocked,'installation receipt'):
                        target.probe('geometry',{},'def geometry(query):return {}')
                receipt.unlink();other=root/'other.json';other.write_text('{}');receipt.symlink_to(other)
                with self.assertRaisesRegex(RecipeBlocked,'installation receipt'):
                    target.probe('geometry',{},'def geometry(query):return {}')
                receipt.unlink();os.mkfifo(receipt,0o600)
                with self.assertRaisesRegex(RecipeBlocked,'installation receipt'):
                    target.probe('geometry',{},'def geometry(query):return {}')
                process.assert_not_called()

    def test_what_cancels_a_drag_is_pressed_at_its_end_while_the_button_is_down(self):
        for how, wanted in (('right', [((90, 90), True, 'right'), ((90, 90), False, 'right')]), ('Esc', ['esc'])):
            with self.subTest(how), tempfile.TemporaryDirectory() as td:
                class Input:
                    physical = None
                    def pointer(self, x, y, w, h, down=None, button='left', head=0):
                        if down is not None:
                            events.append(((x, y), down, button))
                    def key(self, codes):
                        events.extend(codes)
                events = []
                ctx = DriverContext(Input(), dict(desktop='test', host='boat', placement='boat', package='deb', destination='local'),
                                    {}, td, td)
                ctx._dimensions = lambda head: (100, 100)
                ctx._guard = lambda **query: {'backend': 'x11'}
                ctx.frame = lambda *args: None
                ctx.drag((10, 10), (90, 90), steps=4, cancel=how)
                self.assertEqual(events, [((10, 10), True, 'left'), *wanted, ((90, 90), False, 'left')])

    def test_mid_drag_failure_releases_at_last_reached_position(self):
        with tempfile.TemporaryDirectory() as td:
            class Input:
                physical = None
                def pointer(self, *args, **kw):
                    events.append(args)
            events, guards = [], []
            ctx = DriverContext(Input(), dict(desktop='test',host='boat',placement='boat',package='deb',destination='local'),
                                {},td,td)
            ctx._dimensions = lambda head:(100,100)
            def guard(**query):
                guards.append(query)
                if len(guards) == 3:
                    raise RecipeFailed('new window covers the drag')
            ctx._guard = guard
            with self.assertRaisesRegex(RecipeFailed,'new window'):
                ctx.drag((10,10),(90,90),steps=4)
            self.assertEqual(events[1][:2],(30,30))
            self.assertEqual(events[-1][:2],(30,30))
            self.assertFalse(events[-1][4])
            self.assertFalse(any(row[:2] == (90,90) for row in events))

    def test_guest_release_sends_no_absolute_movement(self):
        target = Target.__new__(Target)
        target.physical = None
        target._lock = None
        target.run = Path('/owned/run')
        with patch('tools.lab.surface_driver.target.lab.input_events') as send:
            target.release_pointer(10,20,100,100)
        self.assertEqual(send.call_args.args[1],[{'type':'btn','data':{'button':'left','down':False}}])

    def test_unmanaged_drag_checks_each_intended_point_before_moving(self):
        with tempfile.TemporaryDirectory() as td:
            events = []
            class Input:
                physical = None
                def pointer(self,*args,**kw):events.append(('pointer',args[:2]))
            ctx = DriverContext(Input(),dict(desktop='test',host='boat',placement='boat',package='deb',destination='local'),{},td,td)
            ctx._dimensions = lambda head:(100,100)
            def guard(**query):
                events.append(('guard',query['point']))
                return {'ok':True,'backend':'x11-unmanaged-hit-test'}
            ctx._guard = guard
            ctx.drag((10,10),(30,30),steps=2)
            self.assertEqual(events[:6],[('guard',(10,10)),('pointer',(10,10)),
                                        ('guard',(20,20)),('pointer',(20,20)),
                                        ('guard',(30,30)),('pointer',(30,30))])

    def probe_target(self):
        target = Target.__new__(Target)
        target.physical = None
        target.run = Path('/owned/run')
        target.heartbeat = lambda **_:None
        target.session = lambda *a,**kw:'{}'
        target.prefix = lambda:'export PATH=/usr/bin:/bin\n'
        target._probe_process = target._probe_source = None
        target._probe_failed = False
        target._probe_buffer = b''
        return target

    def test_deadline_inside_release_is_delivered_after_release_completes(self):
        completed = []
        def deadline(*_):
            raise RecipeFailed('forced deadline')
        previous = signal.signal(signal.SIGALRM, deadline)
        try:
            with self.assertRaisesRegex(RecipeFailed, 'forced deadline'):
                with input_release():
                    signal.setitimer(signal.ITIMER_REAL, .01)
                    time.sleep(.03)
                    completed.append('button up')
            self.assertEqual(completed, ['button up'])
        finally:
            signal.setitimer(signal.ITIMER_REAL, 0)
            signal.signal(signal.SIGALRM, previous)

    def test_root_cleanup_requires_created_root_and_successful_quit(self):
        target = Target.__new__(Target)
        target._rfb = None
        target.monitor_pid = target.clipboard_pid = None
        target.started = target._created_root = True
        target.root = '/tmp/sd-owned'
        calls = []
        target.cli = lambda *a: {'returncode': 0}
        target.execute = lambda script, **kw: calls.append(script) or {'returncode': 0}
        self.assertEqual(target.close(), [])
        self.assertIn('shutil.rmtree(root)', calls[0])
        self.assertFalse(target._created_root)
        calls.clear()
        self.assertEqual(target.close(), [])
        self.assertEqual(calls, [])


if __name__ == '__main__':
    unittest.main()
