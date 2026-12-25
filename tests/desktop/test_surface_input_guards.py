"""Input and observation regressions; fake desktops are never live evidence."""
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, call, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab.surface_driver import probe
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.context import DriverContext
from tools.lab.surface_driver.target import Target


def context(profile=None):
    directory = tempfile.TemporaryDirectory()
    target = SimpleNamespace(physical=None, pointer=Mock(), release_pointer=Mock())
    ctx = DriverContext(target, dict(desktop='test', host='boat', placement='boat',
        package='deb', destination='local'), profile or {}, directory.name, directory.name)
    ctx._current_window = 'main'
    ctx.geometry = lambda _: dict(x=10, y=20, width=100, height=80, window_id=11, pid=50)
    ctx._dimensions = lambda _: (1920,1080)
    return ctx, directory


class FocusAndRoles(unittest.TestCase):
    def test_editor_press_is_released_if_x11_delivery_hold_is_interrupted(self):
        ctx, directory = context({'session':'x11'})
        self.addCleanup(directory.cleanup)
        ctx._current_window = 'editor'
        ctx._guard = Mock(return_value={'backend':'x11'})
        with patch('tools.lab.surface_driver.context.time.sleep', side_effect=RecipeFailed('interrupted hold')):
            with self.assertRaisesRegex(RecipeFailed, 'interrupted hold'):
                ctx.drag((20,30), (240,90))
        ctx.target.pointer.assert_called_once_with(20,30,1920,1080,True,'left',0)
        ctx.target.release_pointer.assert_called_once_with(20,30,1920,1080,'left',0)
        self.assertFalse(ctx._press_open)

    def test_a_click_on_hyprland_moves_onto_its_point_before_the_press(self):
        # NixOS, 2026-12-23: the pointer still stood on "Advanced" from the check before, and the press without a move did nothing.
        for desktop, x, moves in (('nixos-hyprland-wayland', 129, [126, 129]), ('omarchy-hyprland-wayland', 1, [4, 1]),
                                  ('kubuntu-kde-wayland', 129, [])):
            with self.subTest(desktop):
                ctx, directory = context()
                self.addCleanup(directory.cleanup)
                ctx.environment['desktop'], ctx._guard = desktop, Mock()
                with patch('tools.lab.surface_driver.context.time.sleep'):
                    ctx.click_at(x, 377)
                self.assertEqual(ctx.target.pointer.call_args_list,
                                 [call(at, 377, 1920, 1080, head=0) for at in moves] + [call(x, 377, 1920, 1080, True, 'left', 0)])
                ctx.target.release_pointer.assert_called_once_with(x, 377, 1920, 1080, 'left', 0)

    def test_a_look_raises_no_window_whatever_the_profile_asks_for_before_input(self):
        # Fedora, 2026-12-23: the check brought the review window to the front itself, and then said that it was there.
        ctx, directory = context({'session': 'wayland', 'compositor': {'kind': 'gnome-lab-witness'}, 'focus': {'raise_before_input': True}})
        self.addCleanup(directory.cleanup)
        front = ['the other window']

        def desktop(name, query):
            self.assertEqual(name, 'foreground')
            if query['raise']:
                front[0] = 'review'
            return {'ok': front[0] == 'review', 'obscuring_window': front[0], 'active': 42}
        ctx._probe, ctx._try_clear_screen = desktop, lambda **_: False
        with self.assertRaisesRegex(RecipeFailed, "'review' is obscured by 'the other window'"):
            ctx.focus('review', looks_only=True)
        self.assertEqual(front, ['the other window'])
        self.assertTrue(ctx.focus('review')['ok'])       # before input the profile's word still counts
        self.assertTrue(ctx.focus('review', looks_only=True)['ok'])

    def test_a_look_changes_nothing_on_the_desktop_and_not_the_target_of_the_next_input(self):
        # On X11 the probe activates a window that came just now, and the driver closes the banners and windows over one it is to click in.
        ctx, directory = context({'session': 'x11'})
        self.addCleanup(directory.cleanup)
        ctx._popup, asked = {'menu': 1}, []
        ctx._probe = lambda name, query: asked.append((name, query)) or {'ok': False, 'obscuring_window': 'a banner', 'obscuring_window_id': 42}
        for role in ('review', 'region'):
            with self.subTest(role), self.assertRaisesRegex(RecipeFailed, 'is obscured by'):
                ctx.focus(role, looks_only=True)
        self.assertEqual([(name, query['settle'], query['raise'], query['popup']) for name, query in asked], [('foreground', False, False, None)] * 2)
        self.assertEqual((ctx._current_window, ctx._popup), ('main', {'menu': 1}))
        with self.assertRaises(ValueError):
            ctx.focus('review', raise_window=True, looks_only=True)
        asked.clear()
        with self.assertRaises(RecipeFailed):       # before input all of that stays as it was
            ctx.focus('review')
        self.assertTrue(asked[0][1]['settle'])
        self.assertIn('clear_screen', [name for name, _ in asked])
        self.assertEqual((ctx._current_window, ctx._popup), ('review', None))

    def test_live_control_refuses_any_part_clipped_by_a_viewport(self):
        sys.path.insert(0, str(Path(__file__).parent))
        from test_surface_driver_desktop import row
        control = row('Upload clipboard', objectName='recordClipboardShortcut', rect=[1140, 903, 150, 36])
        control['ancestors'] = [
            {'role': 'desktop frame', 'rect': [0, 0, 1024, 768]},
            {'role': 'application', 'rect': [0, 0, 1024, 768]},
            {'role': 'frame', 'rect': [300, 73, 1320, 880]},
            {'role': 'filler', 'rect': [516, 181, 1092, 732]}]
        query = {'selector': 'recordClipboardShortcut', 'pid': 7, 'title': '^put\\.gd$'}
        with patch.object(probe, 'accessible', return_value=[control]):
            with self.assertRaisesRegex(RuntimeError, 'clipped by ancestor'):
                probe.control_geometry(query)
            control['rect'][1] = 850
            self.assertEqual(probe.control_geometry(query), control)
            control['rect'] = [1590, 850, 150, 36]  # horizontal clipping also refuses
            with self.assertRaisesRegex(RuntimeError, 'clipped by ancestor'):
                probe.control_geometry(query)

    def test_words_from_another_picture_find_a_control_only_where_qt_passes_on_no_names(self):
        sys.path.insert(0, str(Path(__file__).parent))
        from test_surface_driver_desktop import row
        reload = row('Reload from file…', rect=[500, 160, 100, 30])
        query = {'selector': 'reloadConflict', 'candidates': [
            {'name': 'reloadConflict', 'class': 'QPushButton', 'accessibleName': 'Reload from file…', 'elsewhere': True}]}
        with patch.object(probe, 'accessible', return_value=[reload]):
            self.assertEqual(probe.control_geometry(query), reload)
        with patch.object(probe, 'accessible', return_value=[dict(reload, objectName='reloadSettings')]):
            with self.assertRaisesRegex(RuntimeError, '0 matches'):
                probe.control_geometry(query)
        with patch.object(probe, 'accessible', return_value=[reload, row('Other', objectName='other', rect=[1, 1, 9, 9])]):
            with self.assertRaisesRegex(RuntimeError, '0 matches'):
                probe.control_geometry(query)

    def test_popup_is_clipped_by_its_surface_not_its_logical_owner(self):
        sys.path.insert(0, str(Path(__file__).parent))
        from test_surface_driver_desktop import row
        control = row('Submenu item', objectName='item', rect=[500, 160, 100, 30],
                      popup={'role': 'menu', 'rect': [500, 150, 180, 180]})
        control['ancestors'] = [{'role': 'menu item', 'rect': [300, 150, 180, 30]},
                                {'role': 'menu', 'rect': [500, 150, 180, 180]}]
        with patch.object(probe, 'accessible', return_value=[control]):
            self.assertEqual(probe.control_geometry({'selector': 'item'}), control)
            control['rect'][0] = 490
            with self.assertRaisesRegex(RuntimeError, 'clipped by ancestor'):
                probe.control_geometry({'selector': 'item'})


class EndpointChecks(unittest.TestCase):
    def target(self):
        target=Target.__new__(Target)
        target.physical=None
        target.run=Path('/owned/run')
        target.heartbeat=Mock()
        target._verify_endpoints=Mock()
        target.info={'heads':[{},{}]}
        target._outputs=[{'x':0,'y':0,'width':100,'height':80},
                         {'x':100,'y':0,'width':100,'height':80}]
        return target

    def test_direct_events_still_verify(self):
        target=self.target()
        with patch('tools.lab.surface_driver.target.lab.input_events'):
            target.events([])
        target._verify_endpoints.assert_called_once()


class StartupRace(unittest.TestCase):
    def test_foreign_window_arriving_before_activation_is_not_displaced(self):
        reads=iter(['0','30','30'])
        with patch.object(probe,'x11_active',side_effect=lambda:next(reads)),\
             patch.object(probe,'run',return_value='99'),\
             patch.object(probe.subprocess,'run') as activate:
            self.assertFalse(probe.x11_settle({'window_id':'10','pid':7}))
        activate.assert_not_called()


class ResizeProof(unittest.TestCase):
    def test_resize_request_without_witness_blocks_before_press(self):
        ctx,directory=context({'session':'wayland'})
        self.addCleanup(directory.cleanup)
        ctx._guard=Mock(return_value={'ok':True})
        with self.assertRaisesRegex(RecipeBlocked,'resize.*witness'):
            ctx.drag((109,99),(80,70),require_resize=True)
        ctx.target.pointer.assert_not_called()


class ShellNotificationCover(unittest.TestCase):
    def setUp(self):
        patcher = patch.object(probe, 'executable', return_value=['cinnamon'])
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_nonreactive_notification_missed_by_stage_pick_still_refuses(self):
        sys.path.insert(0,str(Path(__file__).parent))
        from test_surface_driver_desktop import FakeNode, PickNode
        banner=FakeNode('Upload failed','notification',[1420,10,480,140])
        stage=PickNode('','window',[0,0,1920,1080],PickNode('','panel',[0,0,1920,1080]))
        stage.append(banner)
        app=FakeNode('cinnamon','application',None,children=[stage])
        api=SimpleNamespace(DESKTOP_COORDS=0,STATE_SHOWING='showing')
        with patch.dict(sys.modules,pyatspi=api),patch.object(probe,'desktop_root',return_value=[app]):
            self.assertIn("notification 'Upload failed'",probe.shell_cover((1580,70),'cinnamon*'))
            self.assertIsNone(probe.shell_cover((100,500),'cinnamon*'))

    def test_covered_click_names_cover_and_dispatches_nothing(self):
        ctx,directory=context({'session':'x11','focus':{'desktop_hit_test':'shell-at-spi'},
                               'notifications':{'accessible':{'application':'cinnamon*'}}})
        self.addCleanup(directory.cleanup)
        ctx._probe=lambda name,query: probe.x11_foreground(query) if name=='foreground' else {'stopped':[]}
        with patch.object(probe,'shell_cover',return_value="cinnamon notification 'Upload failed' at [1420, 10, 480, 140]"):
            with self.assertRaisesRegex(RecipeFailed,"Upload failed"):
                ctx.click_at(1580,70)
        ctx.target.pointer.assert_not_called()


class StageOverlay(unittest.TestCase):
    def test_real_desktop_and_golden_refused_before_any_install(self):
        from tools.lab.surface_driver.compositor import stage_gnome_witness as staging
        with patch.object(staging.lab,'verify_owned_guest',side_effect=staging.lab.LabError('not an owned overlay')),\
             patch.object(staging.lab,'guest_session') as install:
            with self.assertRaisesRegex(staging.lab.LabError,'owned overlay'):
                staging.stage('/real-desktop','/missing')
        install.assert_not_called()

    def test_overlay_revalidated_at_install_boundary(self):
        from tools.lab.surface_driver.compositor import stage_gnome_witness as staging
        source=Path(staging.__file__).with_name('gnome-witness')
        with patch.object(staging.lab,'verify_owned_guest',side_effect=[{},staging.lab.LabError('endpoint changed')]) as verify,\
             patch.object(staging.lab,'state',return_value={'profile':'gnome-wayland'}),\
             patch.object(staging.lab,'load_profile',return_value={'session_process':'gnome-shell'}),\
             patch.object(staging.lab,'guest_session') as install:
            with self.assertRaisesRegex(staging.lab.LabError,'endpoint changed'):
                staging.stage('/owned/run',source)
        self.assertEqual(verify.call_count,2)
        install.assert_not_called()


class PersistentBudgets(unittest.TestCase):
    def test_shell_cover_reads_are_fresh_without_restarting_channel(self):
        sys.path.insert(0,str(Path(__file__).parent))
        from test_surface_driver_geometry import Hygiene
        target=Hygiene().probe_target()
        source="""import json,os,sys
counter=0
def foreground(query):
 global counter
 counter+=1
 return {'counter':counter,'pid':os.getpid()}
if __name__=='__main__':
 print(json.dumps({'ok':True,'result':foreground(json.loads(sys.argv[1])['query'])}))
"""
        try:
            with patch('tools.lab.surface_driver.target.lab.ssh_args',return_value=['sh','-c']):
                query={'shell_cover':'cinnamon*','point':[1580,70]}
                first=target.probe('foreground',query,source)['result']
                channel=target._probe_process.pid
                second=target.probe('foreground',query,source)['result']
                self.assertEqual((first['counter'],second['counter']),(1,1))
                self.assertNotEqual(first['pid'],second['pid'])
                self.assertEqual(target._probe_process.pid,channel)
        finally:
            target._close_probe()


class GrabEvidence(unittest.TestCase):
    target={'window_id':11,'pid':50}
    before={'epoch':'a','serial':4,'events':[]}
    event={'serial':5,'window_id':11,'pid':50,'phase':'begin','kind':'resize','operation':'RESIZING_SE'}

    def test_requires_new_resize_begin_for_exact_client(self):
        for wrong in ({'serial':4},{'window_id':12},{'pid':51},{'phase':'end'},
                      {'kind':'move','operation':'MOVING'},{'operation':'KEYBOARD_RESIZING_SE'}):
            after={'epoch':'a','serial':5,'events':[dict(self.event,**wrong)]}
            self.assertIsNone(probe.resize_started(self.before,after,self.target))
        after={'epoch':'a','serial':5,'events':[self.event]}
        self.assertEqual(probe.resize_started(self.before,after,self.target),self.event)

    def test_restarted_or_overflowed_witness_cannot_prove_gesture(self):
        for after in ({'epoch':'b','serial':5,'events':[self.event]},
                      {'epoch':'a','serial':300,'events':[dict(self.event,serial=20)]}):
            with self.assertRaisesRegex(RuntimeError,'restarted|lost events'):
                probe.resize_started(self.before,after,self.target)

    def test_resize_drag_retains_mutter_proof_after_first_motion(self):
        ctx,directory=context({'session':'wayland','compositor':{'kind':'gnome-lab-witness'}})
        self.addCleanup(directory.cleanup)
        ctx._guard=Mock(return_value={'ok':True})
        ctx._probe=Mock(side_effect=[self.before,{'epoch':'a','serial':5,'events':[self.event]}])
        ctx.drag((109,99),(80,70),steps=2,require_resize=True)
        self.assertIn('resize-start',ctx.notes[0])
        self.assertEqual(ctx.target.pointer.call_count,3)
        ctx.target.release_pointer.assert_called_once()


class DragGuards(unittest.TestCase):
    def drag_with_real_guard(self, require_resize):
        ctx,directory=context({'session':'wayland','compositor':{'kind':'gnome-lab-witness'}})
        self.addCleanup(directory.cleanup)
        observations,dispatched=[],[]
        def observe(name,query):
            observations.append((name,ctx._press_open,len(dispatched)))
            if name=='foreground':
                return {'ok':True}
            self.assertEqual(name,'resize')
            return ({'epoch':'a','serial':5,'events':[GrabEvidence.event]} if ctx._press_open
                    else GrabEvidence.before)
        def pointer(*args,**kwargs):
            self.assertTrue(ctx._press_open)
            dispatched.append((args[:2],args[4] if len(args)>4 else None))
        def release(*args):
            self.assertTrue(ctx._press_open)
        ctx._probe=Mock(side_effect=observe)
        ctx.target.pointer.side_effect=pointer
        ctx.target.release_pointer.side_effect=release
        ctx.drag((20,30),(50,60),steps=3,require_resize=require_resize)
        self.assertEqual(dispatched,[((20,30),True),((30,40),None),((40,50),None),((50,60),None)])
        self.assertEqual([holding for name,holding,_ in observations if name=='foreground'],
                         [False,True,True,True])
        self.assertEqual([(holding,sent) for name,holding,sent in observations if name=='resize'],
                         [(False,0),(True,2)] if require_resize else [])
        if require_resize:
            self.assertEqual(sum(note.startswith('resize-start ') for note in ctx.notes),1)
        ctx.target.release_pointer.assert_called_once_with(50,60,1920,1080,'left',0)
        self.assertFalse(ctx._press_open)
        self.assertFalse(ctx._input_poisoned)
        ctx._guard()  # A confirmed release also permits the next guarded input.

    def test_drag_steps_pass_real_guard_while_press_is_open(self):
        self.drag_with_real_guard(False)

    def test_resize_drag_steps_pass_real_guard_while_press_is_open(self):
        self.drag_with_real_guard(True)



class DrawnTargets(unittest.TestCase):
    """Input to a tray icon or menu row known only by its pixels (tray_pixels.py)."""
    def test_nothing_is_sent_unless_the_target_is_still_drawn_and_the_shell_is_healthy(self):
        ctx, directory = context({'session': 'wayland'})
        self.addCleanup(directory.cleanup)
        ctx.target.capture_image = Mock(return_value='capture')
        ctx.target.events = Mock()
        ctx.target.key = Mock()
        ctx.shell_failure = Mock(return_value=None)
        for call in (lambda: ctx.click_drawn(50, 60, 0, lambda image: False),
                     lambda: ctx.click_drawn(50, 60, 0, lambda image: False, wheel=-3),
                     lambda: ctx.key_drawn('Esc', 0, lambda image: False)):
            with self.assertRaisesRegex(RecipeBlocked, 'moved or was covered|closed or changed'):
                call()
        ctx.shell_failure.return_value = 'Cinnamon just crashed'
        with self.assertRaisesRegex(RecipeBlocked, 'just crashed'):
            ctx.click_drawn(50, 60, 0, lambda image: True)
        ctx.shell_failure.return_value = None
        with self.assertRaisesRegex(RecipeBlocked, 'outside'):
            ctx.click_drawn(5000, 60, 0, lambda image: True)
        ctx.target.pointer.assert_not_called()
        ctx.target.events.assert_not_called()
        ctx.target.key.assert_not_called()
        # Drawn and healthy: the check sees the capture taken just before, then the input goes.
        seen = []
        ctx.click_drawn(50.4, 60.6, 0, lambda image: seen.append(image) or True, button=None)
        self.assertEqual(seen, ['capture'])
        ctx.target.pointer.assert_called_once_with(50, 61, 1920, 1080, head=0)

    def test_the_wheel_turns_over_a_drawn_target_in_a_container_but_not_on_a_lab_machine(self):
        ctx, directory = context({'session': 'wayland'})
        self.addCleanup(directory.cleanup)
        ctx.target.capture_image = Mock(return_value='capture')
        ctx.target.physical, ctx.target.scroll_vnc = Mock(), Mock()
        ctx.shell_failure = Mock(return_value=None)
        with self.assertRaisesRegex(RecipeBlocked, 'guests and containers only'):
            ctx.click_drawn(50, 60, 0, lambda image: True, wheel=-3)
        ctx.target.scroll_vnc.assert_not_called()
        ctx.host = 'container'
        ctx._dimensions = Mock(return_value=(1920, 1080))
        with self.assertRaisesRegex(RecipeBlocked, 'configured head'):
            ctx.click_drawn(50, 60, 1, lambda image: True, wheel=-3)
        ctx.target.scroll_vnc.assert_not_called()
        ctx.click_drawn(50, 60, 0, lambda image: True, wheel=-3)
        ctx.target.scroll_vnc.assert_called_once_with(50, 60, -3)


if __name__=='__main__':
    unittest.main()
