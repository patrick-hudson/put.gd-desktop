"""The Hyprland IPC and labwc pixel witnesses against recorded replies and synthetic frames."""
import random
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab.surface_driver import probe  # noqa: E402

CLIENT = dict(mapped=True, hidden=False, floating=False, fullscreen=0, focusHistoryID=1, monitor=0, stableId='5a1')
MONITORS = [{'id': 0, 'name': 'Virtual-1', 'activeWorkspace': {'id': 1}, 'specialWorkspace': {'id': 0}}]
# Omarchy 4.5's own layer surfaces: the bar and the notification column span the output.
LAYERS = {'Virtual-1': {'levels': {
    '0': [{'address': '0xb0', 'x': 0, 'y': 0, 'w': 1280, 'h': 800, 'namespace': 'omarchy-background', 'pid': 905}],
    '1': [],
    '2': [{'address': '0xb2', 'x': 0, 'y': 0, 'w': 1280, 'h': 800, 'namespace': 'omarchy-bar', 'pid': 905}],
    '3': [{'address': '0xb3', 'x': 881, 'y': 0, 'w': 399, 'h': 800, 'namespace': 'omarchy-notifications', 'pid': 905}]}}}


def client(address, title, at, size, **extra):
    return dict(CLIENT, address=address, title=title, at=at, size=size, pid=extra.pop('pid', 100),
                **{'class': extra.pop('wm_class', 'putgd-ui'), 'workspace': {'id': extra.pop('workspace', 1)}}, **extra)


class HyprlandWitness(unittest.TestCase):
    def document(self, clients, active='0xa1', layers=LAYERS):
        return probe.hyprland_parse(clients, MONITORS, layers, {'address': active})

    def test_parse_keeps_geometry_pid_focus_and_hides_other_workspaces(self):
        windows = self.document([client('0xa1', 'put.gd', [10, 20], [300, 200]),
                                 client('0xa2', 'away', [0, 0], [50, 50], workspace=3)])['windows']
        main = next(w for w in windows if w['id'] == '0xa1')
        self.assertEqual((main['frame'], main['content'], main['pid'], main['focus']),
                         ([10, 20, 300, 200], [10, 20, 300, 200], 100, True))
        self.assertTrue(next(w for w in windows if w['id'] == '0xa2')['minimized'])
        bar = next(w for w in windows if w['id'] == '0xb2')
        self.assertEqual((bar['layer'], bar['wm_class'], bar['title']), ('top', 'omarchy-bar', ''))

    def test_drawing_order_layers_floating_fullscreen(self):
        clients = [client('0xa1', 'tiled', [0, 0], [600, 600], focusHistoryID=0),
                   client('0xa2', 'old float', [100, 100], [200, 200], floating=True, focusHistoryID=3),
                   client('0xa3', 'new float', [150, 150], [200, 200], floating=True, focusHistoryID=1)]
        document = self.document(clients, layers={})
        self.assertEqual(probe.hyprland_pick((160, 160), document)['window']['id'], '0xa3')
        self.assertEqual(probe.hyprland_pick((110, 110), document)['window']['id'], '0xa2')
        self.assertEqual(probe.hyprland_pick((10, 10), document)['window']['id'], '0xa1')
        self.assertIsNone(probe.hyprland_pick((900, 700), document)['window'])
        full = self.document(clients + [client('0xa4', 'cover', [0, 0], [1280, 800], fullscreen=2)], layers={})
        self.assertEqual(probe.hyprland_pick((160, 160), full)['window']['id'], '0xa4')

    def test_dialog_allowed_over_fullscreen_is_drawn_above_it(self):
        # Recorded on Omarchy 4.6 (Hyprland 0.57.2), #2433: History took over the kiosk's fullscreen
        # and its delete confirmation opened over it.
        history = client('0xa1', 'put.gd', [0, 0], [1280, 800], fullscreen=2, focusHistoryID=1,
                         allowedOverFullscreen=True)
        dialog = client('0xa2', 'Delete from destination — put.gd', [360, 186], [560, 429], floating=True,
                        focusHistoryID=0, allowedOverFullscreen=True)
        document = self.document([history, dialog], layers={})
        self.assertEqual(probe.hyprland_pick((800, 580), document)['window']['id'], '0xa2')
        self.assertEqual(probe.hyprland_pick((100, 100), document)['window']['id'], '0xa1')
        # Not allowed over fullscreen (or Hyprland too old to say): the fullscreen window covers it.
        hidden = self.document([history, dict(dialog, allowedOverFullscreen=False)], layers={})
        self.assertEqual(probe.hyprland_pick((800, 580), hidden)['window']['id'], '0xa1')
        older = {k: v for k, v in dialog.items() if k != 'allowedOverFullscreen'}
        self.assertEqual(probe.hyprland_pick((800, 580), self.document([history, older], layers={}))['window']['id'],
                         '0xa1')
        # Pinned, or grouped with the fullscreen window, also draws over it.
        pinned = self.document([history, dict(older, pinned=True)], layers={})
        self.assertEqual(probe.hyprland_pick((800, 580), pinned)['window']['id'], '0xa2')
        grouped = self.document([history, dict(older, grouped=['0xa1', '0xa2'])], layers={})
        self.assertEqual(probe.hyprland_pick((800, 580), grouped)['window']['id'], '0xa2')
        # Only over the fullscreen window of its own workspace, and still under the shell's top layer.
        elsewhere = self.document([dict(history, workspace={'id': 2}), dialog], layers={})
        self.assertEqual(probe.hyprland_pick((800, 580), elsewhere)['window']['id'], '0xa2')
        self.assertFalse(next(w for w in elsewhere['windows'] if w['id'] == '0xa2')['stack'] >
                         next(w for w in elsewhere['windows'] if w['id'] == '0xa1')['stack'])
        # A fullscreen window on a shown special workspace is drawn later and may cover it: no lift.
        special = client('0xa3', 'scratch', [0, 0], [1280, 800], fullscreen=2, workspace=-98, focusHistoryID=2)
        both = probe.hyprland_parse([history, dialog, special],
                                    [dict(MONITORS[0], specialWorkspace={'id': -98})], {}, {'address': '0xa2'})
        self.assertNotEqual(probe.hyprland_pick((800, 580), both)['window']['id'], '0xa2')
        shell = self.document([history, dialog])
        self.assertEqual(probe.hyprland_pick((900, 300), shell)['window']['wm_class'], 'omarchy-notifications')

    def test_spanning_shell_layers_are_on_top_and_background_is_desktop(self):
        document = self.document([client('0xa1', 'put.gd', [0, 0], [600, 600])])
        self.assertEqual(probe.hyprland_pick((10, 10), document)['window']['wm_class'], 'omarchy-bar')
        self.assertEqual(probe.hyprland_pick((900, 10), document)['window']['wm_class'], 'omarchy-notifications')
        empty = self.document([], layers={'Virtual-1': {'levels': {'0': LAYERS['Virtual-1']['levels']['0']}}})
        self.assertIsNone(probe.hyprland_pick((10, 10), empty)['window'])

    def test_shell_layer_over_target_is_decided_by_the_targets_pixels(self):
        document = self.document([client('0xa1', 'put.gd', [0, 0], [600, 600])])
        target = {'window_id': '0xa1', 'pid': 100}
        window = (600, 600, bytes(600 * 600 * 3))
        with patch.object(probe, 'hyprland_windows', return_value=document), \
             patch.object(probe, 'owned', return_value=False), \
             patch.object(probe, 'grim', side_effect=lambda i=None: window if i else (1280, 800, bytes(1280 * 800 * 3))):
            self.assertTrue(probe.hyprland_foreground(target, (10, 10))['ok'])
        # A card over the point only: the rest of the window is its own pixels.
        card = bytearray(1280 * 800 * 3)
        for row in range(0, 40):
            card[row * 1280 * 3:(row * 1280 + 40) * 3] = b'\x01' * 120
        with patch.object(probe, 'hyprland_windows', return_value=document), \
             patch.object(probe, 'owned', return_value=False), \
             patch.object(probe, 'time') as clock, \
             patch.object(probe, 'quickshell_cards', return_value=1), \
             patch.object(probe, 'grim', side_effect=lambda i=None: window if i else (1280, 800, bytes(card))):
            clock.sleep = lambda _: None
            result = probe.hyprland_foreground(target, (10, 10))
            self.assertFalse(result['ok'])
            self.assertRegex(result['obscuring_window'], 'omarchy-bar .*1 notification cards')
        # A see-through window never matches: decided by the reserved strip and the card count.
        for reserved, cards, ok in ((False, 0, True), (True, 0, False), (False, 2, False), (False, None, False)):
            with self.subTest(reserved=reserved, cards=cards), \
                 patch.object(probe, 'hyprland_windows', return_value=document), \
                 patch.object(probe, 'owned', return_value=False), \
                 patch.object(probe, 'time') as clock, \
                 patch.object(probe, 'hyprland_reserved', return_value=reserved), \
                 patch.object(probe, 'quickshell_cards', return_value=cards), \
                 patch.object(probe, 'grim', side_effect=lambda i=None: window if i else (1280, 800, b'\x01' * (1280 * 800 * 3))):
                clock.sleep = lambda _: None
                self.assertEqual(probe.hyprland_foreground(target, (10, 10))['ok'], ok)

    def test_the_empty_notification_layer_over_a_selector_is_not_in_the_way(self):
        layer = lambda address, name, pid: {'address': address, 'x': 0, 'y': 0, 'w': 1280, 'h': 800, 'namespace': name, 'pid': pid}
        selector, notices, other = layer('0xc1', 'putgd-region-selector', 100), layer('0xb3', 'omarchy-notifications', 7), layer('0xb4', 'wofi', 8)
        for surfaces, cards, ok in (([selector, notices], 0, True), ([selector, notices], 1, False), ([selector, notices], None, False),
                                    ([selector, other, notices], 0, False), ([selector, other], 0, False)):
            document = self.document([], layers={'Virtual-1': {'levels': {'3': surfaces}}})
            with self.subTest(layers=[s['namespace'] for s in surfaces], cards=cards), \
                 patch.object(probe, 'hyprland_windows', return_value=document), \
                 patch.object(probe, 'owned', side_effect=lambda pid: pid == 100), \
                 patch.object(probe, 'quickshell_cards', return_value=cards):
                self.assertEqual(probe.hyprland_foreground({'window_id': '0xc1', 'pid': 100}, (10, 10))['ok'], ok)

    def test_another_window_on_top_is_named_without_pixels(self):
        document = self.document([client('0xa1', 'put.gd', [0, 0], [600, 600]),
                                  client('0xa2', 'Firefox', [0, 0], [300, 300], floating=True, wm_class='firefox')],
                                 layers={})
        with patch.object(probe, 'hyprland_windows', return_value=document), \
             patch.object(probe, 'grim', side_effect=AssertionError('no capture needed')):
            result = probe.hyprland_foreground({'window_id': '0xa1', 'pid': 100}, (10, 10))
        self.assertEqual((result['ok'], result['obscuring_window']), (False, 'Firefox'))

    def test_unknown_pids_and_shell_layers_are_never_signalled(self):
        clients = [client('0xa1', 'fixture', [0, 0], [1280, 800], fullscreen=2, pid=-1),
                   client('0xa2', 'nag', [10, 10], [300, 200], floating=True, pid=4321, wm_class='nag')]
        layers = {'Virtual-1': {'levels': {'3': [{'address': '0xb3', 'x': 0, 'y': 0, 'w': 1280, 'h': 800,
                                                  'namespace': 'wallpaper', 'pid': -1}]}}}
        document = self.document(clients, layers=layers)
        self.assertEqual([w['pid'] for w in document['windows']], [4321, None, None])
        sent, starts = [], iter(['777'] * 2 + [None] * 50)
        with patch.object(probe, 'hyprland_windows', return_value=document), \
             patch.object(probe, 'close_notifications', return_value=1), \
             patch.object(probe, 'owned', return_value=False), \
             patch.object(probe, 'process_name', side_effect=lambda pid: {4321: 'nag'}.get(pid)), \
             patch.object(probe, 'process_start', side_effect=lambda pid: next(starts)), \
             patch.object(probe.os, 'pidfd_open', side_effect=lambda pid: 100 + pid), \
             patch.object(probe.os, 'close'), \
             patch.object(probe.signal, 'pidfd_send_signal', side_effect=lambda fd, number: sent.append((fd - 100, number))), \
             patch.object(probe.os, 'kill', side_effect=AssertionError('kill by pid')):
            result = probe.clear_screen({'compositor': {'kind': 'hyprctl'}, 'above': '0xa1', 'obscuring': '0xa2', 'shell': []})
        # Only the named nag process, through its own descriptor; KILL to an exited process is a no-op.
        self.assertEqual(sent, [(4321, probe.signal.SIGTERM), (4321, probe.signal.SIGKILL)])
        self.assertEqual(result['stopped'], [{'title': 'nag', 'process': 'nag'}])
        with patch.object(probe.os, 'pidfd_open', side_effect=AssertionError('opened')):
            probe.stop_windows([{'pid': p} for p in (-1, 0, 1, None, True)])

    def test_closed_banners_count_only_where_the_profile_settles_for_them(self):
        settles = {'compositor': {'clear_banners_only': True}}
        with patch.object(probe, 'layout', side_effect=RuntimeError('no window geometry')):
            with patch.object(probe, 'close_notifications', return_value=3):
                self.assertEqual(probe.clear_screen(settles)['newest_notification'], 3)
                for query in ({}, {'compositor': {'kind': 'labwc'}}):   # as Tier 1 asks: it fails like before
                    with self.assertRaises(RuntimeError):
                        probe.clear_screen(query)
            with patch.object(probe, 'close_notifications', side_effect=OSError), self.assertRaises(RuntimeError):
                probe.clear_screen(settles)

    def test_signals_go_only_to_the_process_whose_start_was_read(self):
        sent = []
        starts = {4321: iter(['777', '999'])}  # the pid was reused between the read and the descriptor
        with patch.object(probe, 'process_start', side_effect=lambda pid: next(starts[pid])), \
             patch.object(probe.os, 'pidfd_open', return_value=104), patch.object(probe.os, 'close') as close, \
             patch.object(probe.signal, 'pidfd_send_signal', side_effect=lambda fd, number: sent.append(number)):
            probe.stop_windows([{'pid': 4321}])
        self.assertEqual(sent, [])
        close.assert_called_once_with(104)

    def test_activate_refuses_a_malformed_address(self):
        with self.assertRaises(RuntimeError):
            probe.hyprland_activate('0xa1; reload')


def noise(width, height, seed):
    generator = random.Random(seed)
    return bytes(generator.randrange(256) for _ in range(width * height * 3))


def paste(screen, window, x, y):
    sw, sh, sb = screen
    ww, wh, wb = window
    data = bytearray(sb)
    for r in range(wh):
        data[((y + r) * sw + x) * 3:((y + r) * sw + x + ww) * 3] = wb[r * ww * 3:(r + 1) * ww * 3]
    return sw, sh, bytes(data)


class AWindowThatHyprlandCutsOff(unittest.TestCase):
    """The sizes are from the runs of 2026-12-23 on NixOS (1024x768) and Omarchy."""
    CHOOSER = 'Save original file as \u2014 put.gd'
    LOOKS = client('0xc1', CHOOSER, [519, 52], [483, 694], pid=1454, wm_class='xdg-desktop-portal-gtk')

    def placed(self, *looks, title=CHOOSER, pid=1454, size=(659, 694), again=None, kind='hyprctl', owned=(100,)):
        """Where the driver puts the window; each of LOOKS is Hyprland's list at one look, and the last one stays."""
        looks, sizes = list(looks), list(again or [size])
        clock = iter(range(0, 1000))

        def listed(_compositor):
            return probe.hyprland_parse(looks.pop(0) if len(looks) > 1 else looks[0], MONITORS, {}, {})
        with patch.object(probe, 'compositor_windows', listed), patch.object(probe, 'owned', lambda who: who in owned), \
                patch.object(probe.time, 'sleep'), patch.object(probe.time, 'monotonic', lambda: next(clock) / 4):
            return probe.WaylandPlacement({'kind': kind}).toplevel(pid, title, [0, 0, *size], lambda: [0, 0, *(sizes.pop(0) if sizes else size)])

    def test_the_desktops_file_chooser_has_the_place_the_compositor_says(self):
        place = self.placed([self.LOOKS])
        self.assertEqual((place['dx'], place['dy'], place['window_id'], place['frame']), (519, 52, '0xc1', [519, 52, 483, 694]))

    def test_a_window_that_may_be_another_or_still_changes_has_none(self):
        twin, moved = dict(self.LOOKS, address='0xc2'), dict(self.LOOKS, size=[659, 694])
        for words, looks, how in (
                ('0 matches', [[self.LOOKS, twin]], {}),
                ('0 matches', [[dict(self.LOOKS, title='Another')]], {}),
                ('0 matches', [[dict(self.LOOKS, pid=9)]], {}),
                ('0 matches', [[dict(self.LOOKS, size=[483, 600])]], {}),        # smaller both ways: no cut at one edge
                ('0 matches', [[self.LOOKS]], dict(kind='kwin-script')),
                ('still changing', [[self.LOOKS]], dict(again=[(483, 694)])),    # the program has got its new size only now
                ('still changing', [[self.LOOKS], [moved]], {})):
            with self.subTest(words=words, how=how), self.assertRaisesRegex(RuntimeError, words):
                self.placed(*looks, **how)

    def test_put_gds_own_window_stays_refused_and_the_reason_says_what_is_missing(self):
        dialog = client('0xd1', 'Create diagnostics package \u2014 put.gd', [680, 321], [560, 464])
        with self.assertRaisesRegex(RuntimeError, "shows only 560x464 of 'Create diagnostics package' .* draws 560x519: its bottom is cut off"):
            self.placed([dialog], title='Create diagnostics package', pid=100, size=(560, 519))

    def test_a_question_hyprland_lists_a_moment_later_is_waited_for(self):
        main = client('0xa1', 'put.gd', [12, 38], [1896, 1030])
        question = client('0xa2', 'Forget key \u2014 put.gd', [726, 466], [468, 174])
        ask = dict(title=question['title'], pid=100, size=(468, 174))
        self.assertEqual(self.placed([main], [main], [main, question], **ask)['frame'], [726, 466, 468, 174])
        with self.assertRaisesRegex(RuntimeError, '0 matches'):       # and one that never comes stays without a place
            self.placed([main], **ask)
        with self.assertRaisesRegex(RuntimeError, '0 matches'):       # another program's window gets one look
            self.placed([main], [main, question], **ask, owned=())

    def test_an_edge_around_a_recording_is_not_waited_for(self):
        """It has no title, so screen readers get the program's name (Qt 6.10); Hyprland lists it as a layer without one."""
        listed = client('0xa3', 'putgd-record', [190, 296], [646, 3])      # what a second look would find
        with patch.object(probe, 'executable', return_value={'putgd-record'}):
            with self.assertRaisesRegex(RuntimeError, '0 matches'):
                self.placed([], [listed], title='putgd-record', pid=100, size=(646, 3))
            question = dict(listed, title='Discard recording?')
            self.assertEqual(self.placed([], [question], title=question['title'], pid=100, size=(646, 3))['window_id'], '0xa3')

    def test_only_what_is_on_the_screen_can_be_clicked(self):
        class Node:
            def __init__(self, name, role, rect, children=()):
                self.name, self.role, self.rect, self.children, self.description = name, role, rect, children, ''
            def getRoleName(self): return self.role
            def get_process_id(self): return 1454
            def getAttributes(self): return []
            def getState(self): return SimpleNamespace(contains=lambda value: value in ('visible', 'showing', 'enabled'))
            def queryComponent(self): return SimpleNamespace(getExtents=lambda coords: tuple(self.rect))
            def queryText(self): raise NotImplementedError
            def queryAction(self): raise NotImplementedError
            def __iter__(self): return iter(self.children)
        buttons = [Node('Cancel', 'push button', [7, 7, 74, 34]), Node('Save', 'push button', [578, 7, 74, 34]),
                   Node('Name', 'text', [148, 7, 400, 34])]
        window = Node(self.CHOOSER, 'file chooser', [0, 0, 659, 694], buttons)
        root = Node('desktop', 'desktop frame', [0, 0, 1, 1], [Node('xdg-desktop-portal-gtk', 'application', [0, 0, 1, 1], [window])])
        api = SimpleNamespace(DESKTOP_COORDS=0, **{'STATE_' + k.upper(): k for k in ('visible', 'showing', 'enabled')})
        with patch.dict(probe.os.environ, XDG_SESSION_TYPE='wayland'), patch.dict(sys.modules, pyatspi=api), \
                patch.object(probe, 'desktop_root', return_value=root), patch.object(probe, 'popup_roots', return_value=[]), \
                patch.object(probe, 'owned', return_value=False), patch.object(probe.time, 'sleep'), \
                patch.object(probe, 'compositor_windows', lambda _: probe.hyprland_parse([self.LOOKS], MONITORS, {}, {})):
            rows = {row['name']: row for row in probe.accessible({'pid': 1454, 'compositor': {'kind': 'hyprctl'}})}
        self.assertEqual(rows[self.CHOOSER]['rect'], [519, 52, 483, 694])       # what the picture shows of it
        self.assertEqual(rows['Cancel']['rect'], [526, 59, 74, 34])
        for name in ('Save', 'Name'):       # beyond the edge, and across it
            self.assertFalse(rows[name]['rect'], name)
            self.assertEqual(rows[name]['coordinate_space'], 'window-relative')


class LabwcWindows(unittest.TestCase):
    """Budgie, 2026-12-23: what a window or a menu without a place says, and which window an open menu belongs to."""

    def test_a_window_that_is_not_listed_says_whether_it_is_minimized(self):
        listed = [dict(id='1', title='Pattern', wm_class='cover.py', minimized=False), dict(id='2', title='Review', wm_class='putgd-record', minimized=True)]
        for windows, words in ((listed, r"\(0 matches\); toplevels: 'Pattern' \(cover.py\); minimized: 'Review' \(putgd-record\)$"),
                               (listed[:1], r"toplevels: 'Pattern' \(cover.py\); minimized: none$")):
            with self.subTest(words=words), patch.object(probe, 'compositor_windows', return_value={'windows': windows}), \
                    patch.object(probe, 'owned', return_value=True), patch.object(probe, 'app_id_names', return_value=True), \
                    self.assertRaisesRegex(RuntimeError, words):
                probe.WaylandPlacement({'kind': 'toplevel-pixels'}).toplevel(7, 'Review', [0, 0, 80, 50])

    def menu_of(self, *windows):
        """The place of the entry of an open menu, while the program has these windows: (name, whether it is shown)."""
        shown = ('visible', 'showing', 'enabled')

        class Node:
            description = ''

            def __init__(self, name, role, rect, states=shown, children=()):
                self.name, self.role, self.rect, self.states, self.children = name, role, rect, states, children
            def getRoleName(self): return self.role
            def get_process_id(self): return 7
            def getAttributes(self): return []
            def getState(self): return SimpleNamespace(contains=lambda value: value in self.states)
            def queryComponent(self): return SimpleNamespace(getExtents=lambda coords: tuple(self.rect))
            def queryText(self): raise NotImplementedError
            def queryAction(self): raise NotImplementedError
            def __iter__(self): return iter(self.children)
        entry = Node('2×', 'menu item', [40, 60, 90, 20])
        tops = [Node(name, 'filler', [0, 0, 200, 100], shown if there else ('enabled',)) for name, there in windows]
        # The walk takes the last child first: the windows are known before the menu.
        root = Node('desktop', 'desktop frame', [0, 0, 1, 1], children=[Node('putgd-record', 'application', [0, 0, 1, 1], children=[
            Node('speeds', 'popup menu', [40, 40, 90, 80], children=[entry]), *tops])])
        api = SimpleNamespace(DESKTOP_COORDS=0, WINDOW_COORDS=1, **{'STATE_' + k.upper(): k for k in shown})
        with patch.dict(probe.os.environ, XDG_SESSION_TYPE='wayland'), patch.dict(sys.modules, pyatspi=api), \
                patch.object(probe, 'desktop_root', return_value=root), patch.object(probe, 'popup_roots', return_value=[]), \
                patch.object(probe, 'owned', return_value=True), \
                patch.object(probe.WaylandPlacement, 'toplevel', lambda _self, _pid, title, _rect, again=None: dict(dx=300, dy=100, window_id=title, frame=[300, 100, 200, 100])):
            rows = probe.accessible({'pid': 7, 'name': '2×', 'compositor': {'kind': 'toplevel-pixels'}})
        return rows[0]['rect'], rows[0].get('coordinate_error')

    def test_an_open_menu_belongs_to_the_window_that_is_shown(self):
        """review.speeds couldn't run: the program had a second window, and nobody knew which."""
        self.assertEqual(self.menu_of(('Review', True)), ([340, 160, 90, 20], None))
        self.assertEqual(self.menu_of(('Review', True), ('a closed list', False)), ([340, 160, 90, 20], None))
        self.assertEqual(self.menu_of(('Review', True), ('Export failed', True)),
                         (None, "popup parent of pid 7 is missing or ambiguous (2): 'Export failed', 'Review'"))
        self.assertEqual(self.menu_of(('Review', False)), (None, 'popup parent of pid 7 is missing or ambiguous (0)'))


class HyprlandShellInput(unittest.TestCase):
    """Pointer and keyboard input to surfaces Hyprland does not name as windows: Waybar and the selector."""

    def layers(self, *overlays):
        return {'Virtual-1': {'levels': {
            '2': [{'address': '0xb2', 'x': 0, 'y': 0, 'w': 1280, 'h': 30, 'namespace': 'waybar', 'pid': 905}],
            '3': [dict(address='0xc%d' % i, x=0, y=0, w=1280, h=800, namespace=name, pid=pid)
                  for i, (name, pid) in enumerate(overlays)]}}}

    def document(self, *overlays):
        clients = [client('0xa1', 'put.gd', [0, 30], [1280, 770])]
        return probe.hyprland_parse(clients, MONITORS, self.layers(*overlays), {'address': '0xa1'})

    def hit(self, node, point, *overlays):
        with patch.object(probe, 'hyprland_windows', return_value=self.document(*overlays)), \
                patch.object(probe, 'owned', side_effect=lambda pid: pid == 100):
            return probe.hyprland_shell_hit(node, point)

    def test_bar_icon_needs_the_bar_under_the_pointer(self):
        icon = dict(pid=905, rect=[1000, 0, 18, 30], popup=False)
        self.assertTrue(self.hit(icon, (1009, 15))['ok'])
        self.assertFalse(self.hit(icon, (1009, 60))['ok'])
        self.assertFalse(self.hit(dict(icon, pid=906), (1009, 15))['ok'])
        self.assertFalse(self.hit(icon, (1009, 15), ('lock', 77))['ok'])

    def test_menu_row_needs_the_point_inside_it_and_no_foreign_overlay(self):
        row = dict(pid=905, rect=[1000, 100, 200, 28], popup=True)
        self.assertTrue(self.hit(row, (1100, 110))['ok'])
        self.assertFalse(self.hit(row, (1100, 140))['ok'])
        covered = self.hit(row, (1100, 110), ('lock', 77))
        self.assertEqual((covered['ok'], covered['obscuring_window']), (False, 'lock'))

    def test_the_dimmed_screen_around_a_recording_lets_clicks_through(self):
        icon, row = dict(pid=905, rect=[1000, 0, 18, 30], popup=False), dict(pid=905, rect=[1000, 100, 200, 28], popup=True)
        for node, point in ((icon, (1009, 15)), (row, (1100, 110))):
            self.assertTrue(self.hit(node, point, ('putgd-record', 100))['ok'])
            self.assertFalse(self.hit(node, point, ('putgd-record', 77))['ok'])
            self.assertFalse(self.hit(node, point, ('putgd-region-selector', 100))['ok'])
            self.assertFalse(self.hit(node, point, ('putgd-record', 100), ('lock', 77))['ok'])

    def test_submenu_rows_move_by_the_menu_they_open_from(self):
        window, menu = dict(role='window', rect=[1495, 16, 220, 400]), dict(role='menu', rect=[0, 0, 1, 1])
        row = dict(rect=[230, 60, 180, 28], ancestors=[window, menu, menu])
        self.assertEqual(probe.submenu_rect(row), [1725, 76, 180, 28])
        self.assertEqual(probe.submenu_rect(dict(row, ancestors=[window, menu])), row['rect'])
        self.assertEqual(probe.submenu_rect(dict(row, ancestors=[menu, menu])), row['rect'])

    def test_selector_layer_takes_the_keyboard_unless_another_overlay_is_open(self):
        def ask(*overlays):
            document = self.document(*overlays)
            query = dict(compositor=dict(kind='hyprctl'), geometry=dict(pid=100, window_id='0xc0'))
            with patch.object(probe, 'compositor_windows', return_value=document), \
                    patch.object(probe, 'owned', side_effect=lambda pid: pid == 100):
                return probe.witness_foreground(query)
        self.assertTrue(ask(('putgd-region', 100))['ok'])
        self.assertFalse(ask(('putgd-region', 100), ('lock', 77))['ok'])
        self.assertFalse(ask(('lock', 77))['ok'])
        for cards, ok in ((0, True), (1, False), (None, False)):     # Omarchy's layer stays when its last card is gone
            with self.subTest(cards=cards), patch.object(probe, 'quickshell_cards', return_value=cards):
                self.assertEqual(ask(('putgd-region', 100), ('omarchy-notifications', 77))['ok'], ok)
                self.assertFalse(ask(('putgd-region', 100), ('omarchy-notifications', 77), ('lock', 78))['ok'])


class PixelWitness(unittest.TestCase):
    def setUp(self):
        self.window = (80, 50, noise(80, 50, 1))
        self.screen = paste((320, 200, bytes(320 * 200 * 3)), self.window, 113, 47)


    def test_window_is_found_exactly_where_its_pixels_are(self):
        self.assertEqual(probe.locate_pixels(self.window, self.screen), {'rect': [113, 47, 80, 50], 'visible': 1.0})

    def test_a_dialog_that_only_its_shadow_makes_larger_than_the_screen_is_found(self):
        """dialogs.edit_image_portal on Budgie, 2026-12-23: 1315x1090 with the shadow, on 1920x1080."""
        dialog = (80, 190, noise(80, 190, 4))
        screen = paste((320, 200, noise(320, 200, 5)), dialog, 113, 6)
        with_shadow = paste((100, 210, bytes(100 * 210 * 3)), dialog, 12, 9)
        found = probe.locate_pixels(with_shadow, screen)
        self.assertEqual(found, {'rect': [101, -3, 100, 210], 'visible': 1.0})
        self.assertTrue(probe.pixels_at(with_shadow, screen, found['rect'], (150, 100)))
        self.assertFalse(probe.pixels_at(with_shadow, screen, found['rect'], (105, 100)))     # the shadow is no place to click
        with self.assertRaisesRegex(RuntimeError, 'does not fit'):      # its content itself is larger
            probe.locate_pixels((100, 210, noise(100, 210, 6)), screen)

    def test_a_refused_click_says_which_window_is_active_and_where_it_was_found(self):
        listed = lambda active: {'windows': [{'id': 'a', 'title': 'Details', 'wm_class': 'putgd-ui', 'focus': active == 'a'},
                                             {'id': 'b', 'title': 'Question', 'wm_class': 'putgd-ui', 'focus': active == 'b'},
                                             {'id': 'c', 'title': 'a letter', 'wm_class': 'mousepad', 'focus': active == 'c'}]}
        query = {'compositor': {'kind': 'toplevel-pixels'}, 'geometry': {'window_id': 'a'}, 'point': (1, 1), 'raise': True,
                 'display': {'size': [320, 200]}}
        for after, says in (('a', 'read it again'), ('b', "that is 'Question'"), ('c', "that is 'mousepad'"), (None, 'none the compositor names')):
            states = iter([listed('b')] + [listed(after)] * 99)
            clock = iter(range(0, 99, 2))
            with patch.object(probe, 'compositor_windows', side_effect=lambda *_: next(states)), \
                    patch.object(probe, 'compositor_activate', return_value=True), \
                    patch.object(probe.time, 'sleep'), patch.object(probe.time, 'monotonic', side_effect=lambda: next(clock)):
                answer = probe.witness_foreground(query)
            self.assertEqual((answer['ok'], answer['unverified']), (False, True))
            self.assertIn(says, answer['obscuring_window'])
            self.assertEqual(answer['raised'], 'a' if after == 'b' else None)    # only a window of the same program may keep the keyboard
        target = {'window_id': 'a', 'x': 113, 'y': 60, 'width': 80, 'height': 50}
        with patch.object(probe, 'grim', side_effect=lambda one=None: self.window if one else self.screen), \
                patch.object(probe, 'toplevel_pixel_windows', return_value=listed('a')):
            answer = probe.toplevel_pixels_foreground({'kind': 'toplevel-pixels'}, target, (120, 70), attempts=1)
        self.assertIn('from [113, 60] to [113, 47]', answer['obscuring_window'])

    def test_partly_covered_window_still_found_and_hit_test_follows_the_cover(self):
        sw, sh, sb = paste(self.screen, (40, 50, b'\xff' * (40 * 50 * 3)), 113, 47)
        located = probe.locate_pixels(self.window, (sw, sh, sb))
        self.assertEqual(located['rect'], [113, 47, 80, 50])
        self.assertLess(located['visible'], 1.0)
        self.assertFalse(probe.pixels_at(self.window, (sw, sh, sb), located['rect'], (120, 60)))
        self.assertTrue(probe.pixels_at(self.window, (sw, sh, sb), located['rect'], (180, 80)))


    def test_an_open_menu_is_cut_off_a_capture_only_where_the_profile_asks(self):
        menu = (30, 20, noise(30, 20, 2))
        capture = paste(paste((100, 50, bytes(100 * 50 * 3)), self.window, 0, 0), menu, 70, 10)
        cut = probe.own_pixels({'popups_in_captures': True}, capture, 80, 50)
        self.assertEqual(cut, probe.crop(capture, 0, 0, 80, 50))
        screen = paste(self.screen, menu, 113 + 70, 47 + 10)
        self.assertEqual(probe.locate_pixels(cut, screen)['rect'], [113, 47, 80, 50])
        self.assertEqual(probe.own_pixels({}, capture, 80, 50), capture)    # as Tier 1 asks: refused like before
        self.assertEqual(probe.own_pixels({'popups_in_captures': True}, self.window, 80, 50), self.window)

    MENU = [62, 10, 30, 20]     # relative to the window: it sticks out 12 px to the right

    def captured(self, width, height, window=None, at=(0, 0)):
        """The window with its open menu, as labwc captures them."""
        return paste(paste((width, height, bytes(width * height * 3)), window or self.window, *at), (30, 20, noise(30, 20, 2)), 62, 10)

    def place(self, capture, menus, window=(0, 0, 80, 50), display=False, windows=('putgd-ui',), scale=1, screens=None, settle=0):
        """Where the driver places put.gd's window when labwc captures CAPTURE (or each of several in turn) and MENUS are open."""
        shown = paste(self.screen, (30, 20, noise(30, 20, 2)), 113 + 62, 47 + 10)
        captures, screens = iter(capture if isinstance(capture, list) else [capture] * 99), iter(screens or [shown] * 99)
        placement = probe.WaylandPlacement({'kind': 'toplevel-pixels', **({'history_display': dict(
            size=[320, 200], rect=[0, 0, 320, 200])} if display else {})})
        placement.MAP_SETTLE = settle
        listed = [dict(id=str(i), title='put.gd' if i == 0 else 'Another', wm_class=c) for i, c in enumerate(windows)]
        opened = {'side_effect': menus} if isinstance(menus, Exception) else {'return_value': menus}
        with patch.object(probe, 'owned', return_value=True), patch.object(probe, 'app_id_names', side_effect=lambda c, pid: c == 'putgd-ui'), \
             patch.object(probe, 'compositor_windows', return_value={'windows': listed}), patch.object(probe.time, 'sleep'), \
             patch.object(probe, 'grim', side_effect=lambda wid=None: next(captures if wid else screens)), \
             patch.object(probe, 'display_screen', return_value=shown), patch.object(probe, 'open_menus', **opened), \
             patch.object(probe, 'wlr_randr', return_value=[dict(enabled=True, scale=scale, position=dict(x=0, y=0),
                                                                 modes=[dict(current=True, width=320, height=200)])]):
            return placement.toplevel(42, 'put.gd', list(window))['frame']

    def test_a_capture_with_the_open_menu_is_accepted_only_at_exactly_their_size(self):
        """Nightly 9898 on Fedora Budgie: the file menu reached 12 px past put.gd's window (1268x752 for 1256x752)."""
        for display in (False, True):
            self.assertEqual(self.place(self.captured(92, 50), [self.MENU], display=display), [113, 47, 80, 50])
        self.assertEqual(self.place(self.captured(92, 50), [[67, 14, 30, 20]], window=(5, 4, 80, 50)), [113, 47, 80, 50])
        self.assertEqual(self.place(self.captured(92, 60), [[62, 40, 30, 20]]), [113, 47, 80, 50])
        self.assertEqual(self.place(self.captured(92, 50), [self.MENU], windows=('putgd-ui', 'firefox')), [113, 47, 80, 50])
        for name, size, menus, more in (
                ('no menu is open', (92, 50), [], {}),
                ('wider than the menu reaches', (93, 50), [self.MENU], {}),
                ('narrower than the menu reaches', (91, 50), [self.MENU], {}),
                ('taller, and the menu ends inside', (92, 51), [self.MENU], {}),
                ('the menu lies inside the window', (92, 50), [[40, 10, 30, 20]], {}),
                ('the menu starts left of the window', (92, 50), [[-1, 10, 93, 20]], {}),
                ('the menu starts above the window', (92, 50), [[62, -1, 30, 20]], {}),
                ('the menu covers the window and could be captured alone', (92, 60), [[0, 0, 92, 60]], {}),
                ('the menu has no rectangle', (92, 50), [None], {}),
                ('the menu has no size', (92, 50), [[92, 10, 0, 0]], {}),
                ('the menu has a negative width', (92, 50), [[100, 10, -8, 20]], {}),
                ('the menu has a negative height', (92, 60), [[62, 70, 30, -10]], {}),
                ('two menus are open', (92, 50), [self.MENU, [40, 10, 30, 20]], {}),
                ('one of two menus has no rectangle', (92, 50), [self.MENU, None], {}),
                ('the process has another window', (92, 50), [self.MENU], {'windows': ('putgd-ui', 'putgd-ui')}),
                ('the output is scaled', (92, 50), [self.MENU], {'scale': 1.25}),
                ('the scale is unknown', (92, 50), [self.MENU], {'scale': None})):
            with self.subTest(name), self.assertRaisesRegex(RuntimeError, 'captures %dx%d but its accessible window is 80x50' % size):
                self.place(self.captured(*size), menus, **more)
        with self.assertRaisesRegex(probe.HistoryDisplayMiss, 'History is resizing'):
            self.place(self.captured(92, 50), [], display=True)
        with self.assertRaisesRegex(NotImplementedError, 'NoReply'):      # place() reports it as no placement
            self.place(self.captured(92, 50), NotImplementedError('NoReply'))

    def test_a_menu_never_makes_another_window_pass(self):
        """Another window of the right size, menu and all: its pixels are not on the outputs."""
        for display in (False, True):
            with self.assertRaisesRegex(probe.HistoryDisplayMiss if display else RuntimeError, 'pixels are not found on the outputs'):
                self.place(self.captured(92, 50, (80, 50, noise(80, 50, 9))), [self.MENU], display=display)

    def test_a_shadow_is_taken_off_before_a_menu_is_looked_for(self):
        shadow = paste((92, 62, bytes(92 * 62 * 3)), self.window, 6, 6)
        self.assertEqual(self.place(shadow, [[62, 40, 30, 22]]), [113, 47, 80, 50])

    def test_the_menu_is_cut_off_again_when_the_window_is_captured_once_more(self):
        """The window is still covered at first; its second capture, and a third of another size, have the menu as well."""
        covered, menu = (320, 200, bytes(320 * 200 * 3)), self.captured(92, 50)
        self.assertEqual(self.place([menu, menu], [self.MENU], screens=[covered] + [paste(
            self.screen, (30, 20, noise(30, 20, 2)), 175, 57)] * 9, settle=5), [113, 47, 80, 50])
        self.assertEqual(self.place([menu, self.captured(95, 50), menu], [self.MENU], screens=[covered] + [paste(
            self.screen, (30, 20, noise(30, 20, 2)), 175, 57)] * 9, settle=5), [113, 47, 80, 50])

    def open_menus(self, *entries):
        """open_menus() over the watcher's file. Each entry: (role, rectangle, focused, what a call to it raises)."""
        import json
        import tempfile
        roles = {'popup menu': 41, 'tool tip': 51, 'push button': 43}
        class Node(probe.RawNode):
            def __init__(self, connection, bus, path, pid=None):
                self.connection, self.bus, self.path, self.pid = connection, bus, path, pid
            def _call(self, interface, method, *args):
                if self.path == probe.ROOT_PATH:
                    return {'Get': 'put.gd'}[method]
                role, rect, _, error = entries[int(self.path)]
                if error and method == error[0]:
                    raise NotImplementedError(error[1])
                # Qt 6: an open QMenu is a window, so its parent is the application, and it has the program's name.
                return {'GetRole': roles[role], 'GetState': [1 << 25 | 1 << 12, 0], 'GetExtents': rect,
                        'Get': {'Parent': (self.bus, probe.ROOT_PATH), 'Name': 'putgd-ui'}.get(args[-1] if args else None)}[method]
            def getRoleName(self):
                return {v: k for k, v in roles.items()}[self._call(self.ACCESSIBLE, 'GetRole')]
            def getExtents(self, coordinates):
                return self._call('Component', 'GetExtents')
        with tempfile.TemporaryDirectory() as folder:
            file = Path(folder) / 'popups.json'
            file.write_text(json.dumps([{'bus': ':1.7', 'path': str(i), 'pid': 42, **({'focus': True} if e[2] else {})}
                                        for i, e in enumerate(entries)] + [{'bus': ':1.8', 'path': '0', 'pid': 43}]))
            with patch.dict(sys.modules, pyatspi=SimpleNamespace(STATE_SHOWING=25, STATE_FOCUSED=12, DESKTOP_COORDS=0)), \
                 patch.object(probe, 'popup_file', return_value=str(file)), patch.object(probe, 'a11y_bus'), \
                 patch.object(probe, 'RawNode', Node):
                return probe.open_menus(42)

    def test_the_open_menus_of_a_process_are_found_as_qt_6_reports_them(self):
        menu = ('popup menu', self.MENU, False, None)
        self.assertEqual(self.open_menus(menu), [self.MENU])
        self.assertEqual(self.open_menus(('tool tip', [2, 2, 9, 9], False, None), menu), [self.MENU])
        # A menu with the keyboard is listed twice, as a popup and as the focused widget: it is one menu.
        self.assertEqual(self.open_menus(menu, ('popup menu', self.MENU, True, None)), [self.MENU])
        self.assertEqual(self.open_menus(menu, ('popup menu', [9, 9, 9, 9], False, None)), [self.MENU, [9, 9, 9, 9]])

    def test_a_menu_that_does_not_answer_is_never_left_out_in_silence(self):
        menu = ('popup menu', self.MENU, False, None)
        for method in ('GetState', 'GetRole', 'GetExtents'):
            with self.subTest(method), self.assertRaisesRegex(NotImplementedError, 'NoReply'):
                self.open_menus(menu, ('popup menu', [9, 9, 9, 9], False, (method, 'org.freedesktop.DBus.Error.NoReply')))
        # One that closed meanwhile is gone; one that says no rectangle still counts as open.
        self.assertEqual(self.open_menus(menu, ('popup menu', [9, 9, 9, 9], False, ('GetState', 'UnknownObject'))), [self.MENU])
        self.assertEqual(self.open_menus(menu, ('popup menu', [9, 9, 9, 9], False, ('GetExtents', 'UnknownObject'))), [self.MENU, None])

    def test_a_popup_captured_for_a_dialog_is_never_cut_into_the_dialog(self):
        rule = {'app_id': 'putgd-ui', 'title': 'Delete', 'position': [113, 47]}
        menu, window = (90, 60, noise(90, 60, 3)), dict(id='owned', title='Delete', wm_class='putgd-ui')
        open_menu = paste(paste((100, 50, bytes(100 * 50 * 3)), self.window, 0, 0), (30, 20, noise(30, 20, 2)), 70, 10)
        for rules, captured, dialog in (([rule], menu, True), ([], open_menu, False)):
            placement = probe.WaylandPlacement({'kind': 'toplevel-pixels', 'popups_in_captures': True, 'window_rules': rules})
            placement._windows, placement.MAP_SETTLE = [window], 0
            with patch.object(probe, 'owned', return_value=True), patch.object(probe, 'app_id_names', return_value=True), \
                 patch.object(probe, 'grim', side_effect=lambda wid=None: captured if wid else self.screen), \
                 patch.object(placement, '_dialog', return_value={'frame': 'the dialog'}) as found:
                frame = placement.toplevel(42, 'Delete', [0, 0, 80, 50])['frame']
            self.assertEqual((found.called, frame), (dialog, 'the dialog' if dialog else [113, 47, 80, 50]))

    def test_one_rule_can_be_for_the_windows_that_are_named_after_a_file(self):
        rule = 'Preview: * \u2014 put.gd'
        for title, right in (('Preview: a.png \u2014 put.gd', True), ('Preview: \u2014 put.gd', False), ('Preview: a.png', False),
                             ('QR code: a.png \u2014 put.gd', False), ('Preview:  \u2014 put.gd', False)):
            self.assertIs(probe.rule_names(rule, title), right, title)
        self.assertFalse(probe.rule_names('Error \u2014 put.gd', 'Error \u2014 put.gd 2'))
        rules = {'window_rules': [{'app_id': 'putgd-ui', 'title': rule, 'position': [113, 47]}]}
        self.assertEqual(probe.rule_rect(rules, 'Preview: a.png \u2014 put.gd', 'putgd-ui', (80, 50)), [113, 47, 80, 50])

    def test_a_window_rule_position_must_show_the_window(self):
        rules = {'window_rules': [{'app_id': 'putgd-ui', 'title': 'Delete', 'position': [113, 47]}]}
        placed = probe.place_pixels(rules, 'Delete', 'putgd-ui', self.window, self.screen)
        self.assertEqual((placed['rect'], placed['by']), ([113, 47, 80, 50], 'window rule'))
        moved = {'window_rules': [{'app_id': 'putgd-ui', 'title': 'Delete', 'position': [10, 10]}]}
        with self.assertRaisesRegex(RuntimeError, 'window-rule position'):
            probe.place_pixels(moved, 'Delete', 'putgd-ui', self.window, self.screen)
        # A rule for another app or title does not apply; without one a dialog is refused.
        self.assertEqual(probe.place_pixels(moved, 'Delete', 'other', self.window, self.screen)['by'], 'pixels')
        with self.assertRaisesRegex(RuntimeError, 'no lab window rule'):
            probe.place_pixels({}, 'Delete', 'putgd-ui', self.window, self.screen, rule_only=True)


    def labwc(self, *titles, rules=(), captures=None, screen=None, focus=None, **more):
        """A placement on labwc with these windows of put.gd's; CAPTURES by title, SCREEN the outputs."""
        windows = [dict(id=title, title=title, wm_class='putgd-ui', focus=title == focus, **more) for title in titles]
        placement = probe.WaylandPlacement({'kind': 'toplevel-pixels', 'window_rules': [
            {'app_id': 'putgd-ui', 'title': title, 'position': list(at)} for title, at in rules]})
        placement._windows, placement.MAP_SETTLE = windows, 0
        for name, value in dict(owned=lambda pid: True, app_id_names=lambda app_id, pid: app_id == 'putgd-ui',
                                toplevel_pixel_windows=lambda compositor: {'windows': windows}, compositor_windows=lambda compositor: {'windows': windows},
                                grim=lambda wid=None: (captures or {})[wid] if wid else screen, popup_file=lambda: '/nonexistent').items():
            patcher = patch.object(probe, name, side_effect=value)
            setattr(self, name, patcher.start())
            self.addCleanup(patcher.stop)
        return placement

    @staticmethod
    def card(width=240, height=64):
        """A small question of put.gd's: flat, with a line of words, and three dots of what lies under each round corner."""
        image = paste((width, height, bytes((42, 42, 46)) * width * height), (130, 8, noise(130, 8, 7)), 30, 20)
        return image, [(x, y) for x in (0, 1, 2, width - 3, width - 2, width - 1) for y in (*range(14), *range(height - 14, height))]

    def corners(self, image, dots, seed):
        data, under = bytearray(image[2]), random.Random(seed)
        for x, y in dots:
            data[(y * image[0] + x) * 3:(y * image[0] + x) * 3 + 3] = bytes(under.randrange(256) for _ in range(3))
        return image[0], image[1], bytes(data)

    def test_what_shines_through_a_small_questions_round_corners_is_no_evidence_against_it(self):
        # Budgie, 2026-12-23: "Error" lay at its place in full, and 16 of its 105 cells with detail were over its corners.
        card, dots = self.card()
        parent = paste((300, 180, bytes((23, 23, 25)) * 300 * 180), self.corners(card, dots, 1), 0, 0)
        screen = paste((320, 200, bytes((23, 23, 25)) * 320 * 200), self.corners(card, dots, 2), 40, 60)
        self.assertLess(probe.pixel_share(probe.crop(parent, 0, 0, 240, 64), screen, 40, 60, detailed=True), probe.KNOWN_SHARE)
        seen = {'put.gd': parent, 'Error \u2014 put.gd': (1, 1, b'\0\0\0')}
        placement = self.labwc(*seen, rules=[('Error \u2014 put.gd', (40, 60))], captures=seen, screen=screen)
        self.assertEqual(placement.toplevel(42, 'Error \u2014 put.gd', [0, 0, 240, 64])['frame'], [40, 60, 240, 64])
        # Its words still have to be there, and at that place.
        for wrong in (paste(screen, (130, 8, noise(130, 8, 8)), 70, 80), paste((320, 200, bytes((23, 23, 25)) * 320 * 200), card, 41, 60)):
            self.grim.side_effect = lambda wid=None: seen[wid] if wid else wrong
            placement = probe.WaylandPlacement(placement.compositor)
            placement.MAP_SETTLE = 0
            with self.assertRaisesRegex(RuntimeError, '0 of its process'):
                placement.toplevel(42, 'Error \u2014 put.gd', [0, 0, 240, 64])

    def test_a_dialog_is_found_by_the_title_its_compositor_has(self):
        # "Create diagnostics package" is what screen readers are told; labwc and its window rule have the whole title.
        whole = 'Create diagnostics package \u2014 put.gd'
        seen = {'put.gd': paste((200, 120, bytes(200 * 120 * 3)), self.window, 0, 0), whole: (1, 1, b'\0\0\0')}
        placement = self.labwc(*seen, rules=[(whole, (113, 47))], captures=seen, screen=self.screen)
        found = placement.toplevel(42, 'Create diagnostics package', [0, 0, 80, 50])
        self.assertEqual((found['frame'], found['window_id']), ([113, 47, 80, 50], whole))
        target = dict(window_id=whole, pid=42, name='Create diagnostics package', x=113, y=47, width=80, height=50)
        self.assertTrue(probe.toplevel_pixels_foreground(placement.compositor, target, (150, 70), attempts=1)['ok'])
        # Another program's window is not it, nor is a window whose title only begins like that.
        self.owned.side_effect = lambda pid: False
        self.assertEqual(placement.pixel_windows(42, 'Create diagnostics package'), [])
        self.owned.side_effect = lambda pid: True
        self.assertEqual(placement.pixel_windows(42, 'Create diagnostics'), [])

    def test_a_window_that_has_no_place_is_not_looked_for_again_for_each_of_its_rows(self):
        placement = self.labwc('put.gd')
        with patch.object(placement, '_toplevel', side_effect=RuntimeError('not found')) as look:
            for _ in range(47):
                with self.assertRaisesRegex(RuntimeError, 'not found'):
                    placement.toplevel(42, 'put.gd', [0, 0, 80, 50])
            self.assertEqual(look.call_count, 2)
        with patch.object(placement, '_toplevel', side_effect=[RuntimeError('covered'), {'dx': 1}]) as look:
            with self.assertRaises(RuntimeError):
                placement.toplevel(42, 'Error', [0, 0, 80, 50])
            self.assertEqual([placement.toplevel(42, 'Error', [0, 0, 80, 50]) for _ in range(3)], [{'dx': 1}] * 3)
            self.assertEqual(look.call_count, 2)

    def test_a_video_that_fills_the_output_is_there_although_its_clock_runs_on(self):
        flat = (320, 200, bytes((139, 0, 139)) * 320 * 200)
        flat = paste(flat, (60, 1, noise(60, 1, 9)), 40, 100)       # one row stands still: it says where, but one is not enough
        now, then = (paste(flat, (60, 12, noise(60, 12, seed)), 40, 40) for seed in (3, 4))
        with patch.object(probe, 'wlr_outputs', return_value=[[0, 0, 320, 200]]) as outputs:
            place = lambda screen, **how: probe.place_pixels({}, 'putgd synthetic fixture', 'python3', now, screen, **how)
            self.assertEqual((place(then, fullscreen=True)['rect'], place(then, fullscreen=True)['by']), ([0, 0, 320, 200], 'output'))
            with self.assertRaisesRegex(RuntimeError, 'pixels are not found'):
                place(then)
            with self.assertRaisesRegex(RuntimeError, 'nor does it fill the one output'):       # something large lies over it
                place(paste(then, (200, 90, noise(200, 90, 5)), 60, 105), fullscreen=True)
            outputs.return_value = [[0, 0, 320, 200], [320, 0, 320, 200]]
            with self.assertRaisesRegex(RuntimeError, 'not found'):
                place(then, fullscreen=True)

    def test_a_page_with_little_on_it_that_fills_the_output_is_there(self):
        page = paste((320, 200, b'\xff' * 3 * 320 * 200), (320, 60, bytes((20, 90, 200)) * 320 * 60), 0, 70)
        ambiguous = RuntimeError("the window's pixels are ambiguous on the outputs ((0, 1):1.00, (0, 0):1.00)")
        with patch.object(probe, 'wlr_outputs', return_value=[[0, 0, 320, 200]]), \
                patch.object(probe, 'locate_pixels', side_effect=ambiguous):
            place = lambda screen, **how: probe.place_pixels({}, 'putgd synthetic fixture', 'python3', page, screen, **how)
            self.assertEqual(place(page, fullscreen=True), {'rect': [0, 0, 320, 200], 'visible': 1.0, 'by': 'output'})
            with self.assertRaisesRegex(RuntimeError, 'ambiguous'):      # not in full screen: nothing says where it is
                place(page)
            with self.assertRaisesRegex(RuntimeError, 'nor does it fill the one output'):
                place(paste(page, (200, 90, noise(200, 90, 5)), 60, 60), fullscreen=True)

    def test_a_viewer_whose_question_keeps_the_keyboard_is_clicked_only_where_it_shows(self):
        """labwc 0.20 never makes the technical details the active window while "Delete from destination" is open."""
        from tools.lab.surface_driver.api import RecipeBlocked
        from tools.lab.surface_driver.context import DriverContext
        listed = {'windows': [{'id': 'details', 'title': 'Details', 'wm_class': 'putgd-ui', 'focus': False},
                              {'id': 'question', 'title': 'Question', 'wm_class': 'putgd-ui', 'focus': True}]}
        covered = paste(self.screen, (30, 30, bytes(30 * 30 * 3)), 113, 47)
        clock = iter(range(0, 9999, 2))
        for screen, shows in ((self.screen, True), (covered, False)):
            ctx, raised = object.__new__(DriverContext), []
            ctx._check_time = lambda: None
            ctx._input_poisoned = ctx._press_open = False
            ctx._popup, ctx._current_window = None, 'details'
            ctx.shell_failure, ctx._try_clear_screen = lambda full: None, lambda obscuring=None: False
            ctx.profile = {'session': 'wayland', 'compositor': {'kind': 'toplevel-pixels'}, 'focus': {'raise_before_input': True}}
            ctx._with_display = lambda query, probe=True: dict(query, display=screen)
            ctx._probe = lambda name, query: probe.witness_foreground(dict(query, compositor=ctx.profile['compositor']))
            place = dict(window_id='details', x=113, y=47, width=80, height=50)
            with patch.object(probe, 'compositor_windows', return_value=listed), patch.object(probe, 'toplevel_pixel_windows', return_value=listed), \
                    patch.object(probe, 'compositor_activate', side_effect=lambda _, wid: raised.append(wid) or True), \
                    patch.object(probe, 'grim', return_value=self.window), patch.object(probe, 'display_screen', side_effect=lambda display: display), \
                    patch.object(probe.time, 'sleep'), patch.object(probe.time, 'monotonic', side_effect=lambda: next(clock)):
                if shows:
                    self.assertTrue(ctx._guard(point=(150, 70), geometry=place)['ok'])
                    self.assertEqual(raised, ['details'])
                else:
                    with self.assertRaises(RecipeBlocked):
                        ctx._guard(point=(130, 60), geometry=place)

    def test_a_window_that_lies_whole_under_others_comes_to_the_front_when_a_check_asks_for_it(self):
        row = {'pid': 42, 'name': 'put.gd', 'role': 'frame', 'ancestors': []}
        placement = self.labwc('put.gd', 'About put.gd', focus='About put.gd')
        query = {'title': '^put\\.gd$', 'compositor': placement.compositor}

        def activate(compositor, wid):
            for window in placement._windows:
                window['focus'] = window['id'] == wid
            return True
        with patch.object(probe, 'accessible', return_value=[row, dict(row, name='About put.gd')]) as rows, \
                patch.object(probe, 'compositor_activate', side_effect=activate) as raised:
            self.assertTrue(probe.raise_toplevel(query))
            self.assertFalse(probe.raise_toplevel(query))       # it is active already
            rows.return_value = [row, row]
            self.assertFalse(probe.raise_toplevel(dict(query, title='put')))
            self.assertEqual([call.args[1] for call in raised.call_args_list], ['put.gd'])

    def test_only_the_window_that_was_asked_for_is_looked_for(self):
        """A recording check's own cover fills the screen behind the review window: nothing it could be found by, 2.5 s each time."""
        class Node:
            def __init__(self, name, role, rect, pid=0, children=()):
                self.name, self.role, self.rect, self.pid, self.children, self.description = name, role, rect, pid, children, ''
            def getRoleName(self): return self.role
            def get_process_id(self): return self.pid
            def getAttributes(self): return []
            def getState(self): return SimpleNamespace(contains=lambda value: value in ('visible', 'showing', 'enabled'))
            def queryComponent(self): return SimpleNamespace(getExtents=lambda coords: tuple(self.rect))
            def queryText(self): raise NotImplementedError
            def queryAction(self): raise NotImplementedError
            def __iter__(self): return iter(self.children)
        def program(pid, name, size):
            return Node(name, 'application', [0, 0, 1, 1], pid, [Node(name, 'frame', [0, 0, *size], pid)])
        root = Node('desktop', 'desktop frame', [0, 0, 1, 1], 0, [program(41, 'cover', (320, 200)), program(42, 'review', (80, 50))])
        listed = [dict(id=name, title=name, wm_class=name, focus=name == 'review') for name in ('cover', 'review')]
        looked = []

        def grim(wid=None):
            looked.append(wid)
            return {None: self.screen, 'review': self.window, 'cover': (320, 200, b'\xff\0\xff' * (320 * 200))}[wid]
        api = SimpleNamespace(DESKTOP_COORDS=0, **{'STATE_' + k.upper(): k for k in ('visible', 'showing', 'enabled')})
        query = {'compositor': {'kind': 'toplevel-pixels'}, 'title': '^review$'}
        with patch.dict(probe.os.environ, XDG_SESSION_TYPE='wayland'), patch.dict(sys.modules, pyatspi=api), \
                patch.object(probe, 'desktop_root', return_value=root), patch.object(probe, 'popup_roots', return_value=[]), \
                patch.object(probe, 'owned', return_value=True), patch.object(probe, 'compositor_windows', return_value={'windows': listed}), \
                patch.object(probe, 'app_id_names', lambda name, pid: name == {41: 'cover', 42: 'review'}[pid]), \
                patch.object(probe.WaylandPlacement, 'MAP_SETTLE', 0), patch.object(probe, 'grim', grim):
            box = probe.geometry(query)
            self.assertEqual([box[k] for k in ('x', 'y', 'width', 'height', 'window_id')], [113, 47, 80, 50, 'review'])
            self.assertEqual([row['rect'] for row in probe.windows(query)], [[113, 47, 80, 50]])
            self.assertNotIn('cover', looked)
            with self.assertRaisesRegex(RuntimeError, 'cover: the window has no distinctive pixels'):    # asked for, it is looked for
                probe.geometry(dict(query, title='^cover$'))
            self.assertEqual({row['name']: row['rect'] for row in probe.windows({'compositor': query['compositor']})},
                             {'review': [113, 47, 80, 50], 'cover': None})      # and so is each window when no title is given

    def test_only_a_check_that_wants_the_window_in_front_raises_it(self):
        from tools.lab.surface_driver.api import RecipeBlocked
        from tools.lab.surface_driver.context import DriverContext
        covered = 'Wayland window cannot be placed on the desktop: put.gd: the window has no distinctive pixels on the outputs (occluded, moving or flat)'

        def focus(raise_window=True, error=covered, kind='toplevel-pixels', recipe='about.website'):
            ctx, asked = object.__new__(DriverContext), []
            answers = [RecipeBlocked(error), {'x': 1}]
            ctx.profile, ctx.recipe, ctx.note = {'compositor': {'kind': kind}}, SimpleNamespace(name=recipe), lambda words: None

            def geometry(window):
                answer = answers.pop(0)
                if isinstance(answer, Exception):
                    raise answer
                return answer
            ctx.geometry, ctx._guard = geometry, lambda **how: how['geometry']
            ctx._probe = lambda name, query: asked.append(name) or True
            try:
                return ctx.focus('settings', raise_window=raise_window), asked
            except RecipeBlocked:
                return None, asked
        self.assertEqual(focus(), ({'x': 1}, ['raise_toplevel']))
        for how in (dict(raise_window=False), dict(error='0 matches'), dict(kind='hyprctl'), dict(recipe='outcomes.upload')):
            self.assertEqual(focus(**how), (None, []))

    def test_the_toplevel_list_reports_fullscreen_only_for_a_window_it_names_once(self):
        module = SimpleNamespace(socket_path=lambda: 'x', snapshot=lambda _: {
            'active': {'identifier': 'k'},
            'ext': [{'identifier': 'k', 'app_id': 'firefox', 'title': 'Kiosk'},
                    {'identifier': 'a', 'app_id': 'putgd-ui', 'title': 'History'},
                    {'identifier': 'b', 'app_id': 'putgd-ui', 'title': 'History'}],
            'wlr': [{'app_id': 'firefox', 'title': 'Kiosk', 'fullscreen': True},
                    {'app_id': 'putgd-ui', 'title': 'History', 'fullscreen': True},
                    {'app_id': 'putgd-ui', 'title': 'History', 'fullscreen': False}]})
        with patch.object(probe, 'toplevels_module', return_value=module):
            windows = {w['id']: w for w in probe.toplevel_pixel_windows({})['windows']}
        self.assertEqual([(i, windows[i]['fullscreen'], windows[i]['focus']) for i in 'kab'],
                         [('k', True, True), ('a', False, False), ('b', False, False)])


    def test_the_display_snapshot_stands_for_the_outputs_over_the_target(self):
        import base64
        import lzma
        crop = probe.crop(self.screen, 113, 47, 80, 50)
        display = {'size': [320, 200], 'rect': [113, 47, 80, 50], 'xz': base64.b64encode(lzma.compress(crop[2])).decode()}
        screen = probe.display_screen(display)
        self.assertEqual(probe.crop(screen, 113, 47, 80, 50), self.window)
        self.assertTrue(probe.pixels_at(self.window, screen, [113, 47, 80, 50], (150, 70)))
        with self.assertRaisesRegex(RuntimeError, 'does not match'):
            probe.display_screen(dict(display, rect=[300, 47, 80, 50]))

    def test_history_placement_rechecks_a_miss_on_fresh_full_displays(self):
        from PIL import Image
        from unittest.mock import Mock
        from tools.lab.surface_driver.context import DriverContext
        from tools.lab.surface_driver.api import RecipeBlocked

        # Only 24 of 50 rows agree in the old output. The actual display
        # shows the entire window, then a cover, a duplicate and a move.
        stale = paste(self.screen, (80, 26, bytes(80 * 26 * 3)), 113, 71)
        twice = paste(self.screen, self.window, 5, 5)
        moved = paste((320, 200, bytes(320 * 200 * 3)), self.window, 24, 85)
        ctx = object.__new__(DriverContext)
        ctx.profile = {'session': 'wayland', 'at_spi': {'available': True},
                       'compositor': {'kind': 'toplevel-pixels'}}
        ctx._current_window, ctx._deadline, ctx.HISTORY_SETTLE = 'confirmAction', float('inf'), 0
        ctx.note, ctx._observed = Mock(), Mock()
        ctx.target = Mock(physical=False, info={'vnc_display': 1})
        ctx.target.display_image.side_effect = [Image.frombytes('RGB', screen[:2], screen[2])
                                                for screen in (stale, self.screen, stale, self.screen, stale, self.screen,
                                                               stale, stale, stale, twice, moved, self.screen, twice)]
        window = dict(id='owned', title='put.gd', wm_class='putgd-ui')
        def geometry(name, query, source, timeout):
            placement = probe.WaylandPlacement(query['compositor'])
            placement._windows = [window]
            placement.MAP_SETTLE = 0
            try:
                frame = placement.toplevel(42, 'put.gd', [0, 0, 80, 50])['frame']
            except probe.HistoryDisplayError as error:
                return {'ok': False, 'error': type(error).__name__+': '+str(error)}
            except RuntimeError as error:
                return {'ok': False, 'error': 'RuntimeError: Wayland window cannot be placed on the desktop: put.gd: '+str(error)}
            return {'ok': True, 'result': dict(zip(('x', 'y', 'width', 'height'), frame), pid=42)}
        ctx.target.probe = geometry
        with patch.object(probe, 'owned', return_value=True), patch.object(probe, 'app_id_names', return_value=True), \
             patch.object(probe, 'wlr_outputs', return_value=[[0, 0, 320, 200]]) as outputs, \
             patch.object(probe, 'grim', side_effect=lambda wid=None: self.window if wid else stale) as capture:
            box = ctx.geometry('history')
            self.assertEqual(box['x'], 113)
            ctx.profile['windows'] = {'historyRowMenu': {'owner': 'history', 'popup': True}}
            items = {'owned': True, 'pid': 42, 'role': 'menu item'}
            self.assertEqual(ctx.accessible(items)['x'], 113)
            menu = ctx._live_control('text:Delete from destination…', 'historyRowMenu', box, [])
            self.assertEqual(menu['x'], 113)
            # Two fresh window/display pairs for each read, and never grim's picture of the outputs.
            self.assertEqual([c.args for c in capture.call_args_list], [('owned',)] * 6)
            self.assertEqual(ctx.target.display_image.call_count, 6)
            with patch.object(ctx, '_probe') as read:
                ctx.accessible({'owned': True, 'pid': 99})
                self.assertFalse(read.call_args.kwargs)
            with self.assertRaisesRegex(RecipeBlocked, 'not found.*0.48'):
                ctx.geometry('history')
            with self.assertRaisesRegex(RecipeBlocked, 'ambiguous'):
                ctx.geometry('history')
            self.assertEqual(ctx.geometry('history')['x'], 24)
            self.assertEqual(ctx.target.display_image.call_count, 11)
            # A dialog can leave focus on History while another window is requested.
            ctx._current_window = 'history'
            with patch.object(probe, 'grim', side_effect=lambda wid=None: self.window if wid else self.screen):
                ctx.geometry('settings')
            with patch.object(ctx, '_probe') as read:
                ctx.accessible(items)
                read.assert_called_once_with('accessible', items)
            # A reopened History is looked up on the display again, and what grim shows of the outputs decides nothing.
            self.assertEqual(ctx.geometry('history')['x'], 113)
            with patch.object(probe, 'grim', side_effect=lambda wid=None: self.window if wid else self.screen):
                with self.assertRaisesRegex(RecipeBlocked, 'ambiguous'):
                    ctx.geometry('history')
            self.assertEqual(ctx.target.display_image.call_count, 13)

            # A launch override takes priority over the profile's default.
            for heads in ([{'head': 0}, {'head': 1}], None, []):
                with patch.dict(ctx.target.info, heads=heads):
                    with self.assertRaisesRegex(RecipeBlocked, 'not found'):
                        ctx.geometry('history')
            self.assertEqual(ctx.target.display_image.call_count, 13)
            ctx.target.display_image.side_effect = None
            ctx.target.display_image.return_value = Image.frombytes('RGB', self.screen[:2], self.screen[2])
            for layout in ([], [[0, 0, 320, 200], [320, 0, 320, 200]], [[0, 0, 640, 400]]):
                outputs.return_value = layout
                with self.assertRaisesRegex(RecipeBlocked, 'complete single output'):
                    ctx.geometry('history')
            self.assertEqual(ctx.target.display_image.call_count, 16)
            ctx.DISPLAY_BYTES = 1
            outputs.return_value = [[0, 0, 320, 200]]
            with patch.object(probe, 'grim', side_effect=lambda wid=None: self.window if wid else self.screen):
                with self.assertRaisesRegex(RecipeBlocked, "the display's picture is too large: [0-9]+ bytes compressed, 1 at most"):
                    ctx.geometry('history')         # grim shows it, and still doesn't stand in
                del ctx.DISPLAY_BYTES
                ctx.PROBE_REQUEST_BYTES = 5000
                with self.assertRaisesRegex(RecipeBlocked, 'the geometry request with the display is [0-9]+ bytes, over 1 MiB'):
                    ctx.geometry('history')
                del ctx.PROBE_REQUEST_BYTES
                ctx.target.display_image.return_value = None
                tries = ctx.target.display_image.call_count
                with self.assertRaisesRegex(RecipeBlocked, 'the display could not be read'):
                    ctx.geometry('history')
                self.assertEqual(ctx.target.display_image.call_count, tries + 3)

    def test_a_history_the_display_does_not_show_keeps_its_rows_without_a_place(self):
        """A question can lie over History. Its rows are read all the same, History's say why they have no place, and grim's picture gives none."""
        from tools.lab.surface_driver.api import RecipeBlocked
        from tools.lab.surface_driver.context import DriverContext
        ctx, asked = object.__new__(DriverContext), []
        ctx.profile = {'at_spi': {'available': True}, 'compositor': {'kind': 'toplevel-pixels'}}
        ctx._history_display_pid, ctx.HISTORY_SETTLE = 42, 0
        missed = "the window's pixels are not found on the outputs ((240, 82):0.26)"

        def answer(name, query, history_display=False, history_unplaced=None):
            asked.append('display' if history_display else history_unplaced)
            if history_display:
                raise RecipeBlocked(name + ': HistoryDisplayMiss: ' + missed)
            return ['the question']
        ctx._probe = answer
        with patch('time.sleep'):
            self.assertEqual(ctx.accessible({'owned': True, 'pid': 42}), ['the question'])
            self.assertEqual(asked, ['display'] * 3 + [missed])
            with self.assertRaisesRegex(RecipeBlocked, 'not found on the outputs'):     # "within" would drop the rows without a word
                ctx.accessible({'owned': True, 'pid': 42, 'within': [0, 0, 9, 9]})
        placement = probe.WaylandPlacement({'kind': 'toplevel-pixels', 'history_unplaced': missed})
        placement._windows = [dict(id='owned', title='put.gd', wm_class='putgd-ui')]
        with patch.object(probe, 'owned', return_value=True), patch.object(probe, 'app_id_names', return_value=True), \
             patch.object(probe, 'grim', side_effect=AssertionError('no picture is taken')):
            with self.assertRaisesRegex(RuntimeError, 'not found on the outputs'):
                placement.toplevel(42, 'put.gd', [0, 0, 80, 50])

    def test_a_history_that_was_not_found_leaves_both_pictures(self):
        """Through the probe's real server: the window as it was captured and the display it was looked for on, the newest pair only."""
        import json
        import os
        import subprocess
        import tempfile
        from PIL import Image
        from tools.lab.surface_driver.api import RecipeBlocked
        from tools.lab.surface_driver.context import DriverContext
        from tools.lab.surface_driver.target import PROBE_SERVER, probe_limits
        shown = Image.frombytes('RGB', self.screen[:2], self.screen[2])
        # The real toplevel(), with a window whose picture isn't on the display. Each capture differs from the one before.
        source = Path(probe.__file__).read_text() + '''
def geometry(query):
    global grim, wlr_outputs, owned, app_id_names
    grim = lambda wid=None: (80, 50, bytes([query['turn'], 7, 9]) * 4000)
    wlr_outputs = lambda strict=False: [[0, 0, 320, 200]]
    owned = app_id_names = lambda *_: True
    placement = WaylandPlacement(query['compositor'])
    placement._windows = [dict(id='owned', title='put.gd', wm_class='putgd-ui')]
    return placement.toplevel(42, 'put.gd', [0, 0, 80, 50])
'''
        server = subprocess.Popen([sys.executable, '-c', 'import json, sys; exec(json.loads(sys.stdin.readline()))'],
                                  env=dict(os.environ, XDG_SESSION_TYPE='wayland'), stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        server.stdin.write(json.dumps('SOURCE=%r\nHELPER_DIGESTS={}\nPRELOAD=False\nLIMITS=%r\n%s' % (source, probe_limits(), PROBE_SERVER))+'\n')
        self.addCleanup(lambda: (server.stdin.close(), server.wait(10), server.stdout.close()))
        turns = []

        def ask(name, query, source, timeout):
            turns.append(1)
            server.stdin.write(json.dumps({'probe': name, 'query': dict(query, turn=len(turns))}) + '\n')
            server.stdin.flush()
            return json.loads(server.stdout.readline())
        with tempfile.TemporaryDirectory() as folder:
            ctx = object.__new__(DriverContext)
            ctx.profile = {'session': 'wayland', 'compositor': {'kind': 'toplevel-pixels'}}
            ctx._deadline, ctx.HISTORY_SETTLE, ctx.frames, ctx.out = float('inf'), 0, [], Path(folder)
            ctx.recipe, ctx.note = SimpleNamespace(name='history_links.open'), self.fail
            ctx.evidence = SimpleNamespace(frame=lambda image, path: (path.parent.mkdir(parents=True, exist_ok=True), image.save(path)))
            ctx.target = SimpleNamespace(probe=ask, display_image=lambda head: shown)
            for turn in (3, 6):
                with self.assertRaisesRegex(RecipeBlocked, 'HistoryDisplayMiss: '):
                    ctx._history_probe('geometry', {})
                self.assertEqual([(f.label, f.path) for f in ctx.frames], [
                    ('history-missed-window', 'frames/history_links.open/00-history-missed-window.png'),
                    ('history-missed-display', 'frames/history_links.open/01-history-missed-display.png')])
                window, display = (Image.open(ctx.out / f.path) for f in ctx.frames)
                self.assertEqual((window.size, window.tobytes()), ((80, 50), bytes([turn, 7, 9]) * 4000))
                self.assertEqual((display.size, display.tobytes()), (shown.size, shown.tobytes()))
            ctx.frames, ctx._frames_withheld = [], 'a signed link'
            with self.assertRaisesRegex(RecipeBlocked, 'HistoryDisplayMiss: '):
                ctx._history_probe('geometry', {})
            self.assertEqual(ctx.frames, [])
            # Pictures that can't be kept never take the place of the miss.
            ctx._frames_withheld, ctx.evidence, notes = None, None, []
            ctx.note = notes.append
            with self.assertRaisesRegex(RecipeBlocked, 'HistoryDisplayMiss: '):
                ctx._history_probe('geometry', {})
            self.assertIn('when History was not found is not known', notes[0])

    def test_a_window_just_shown_gets_time_to_settle_on_the_display(self):
        from tools.lab.surface_driver.api import RecipeBlocked
        from tools.lab.surface_driver.context import DriverContext
        ctx, clock, asked = object.__new__(DriverContext), [0.0], []

        def answer(name, query, history_display):
            asked.append(clock[0])
            if clock[0] < 1.9:
                raise RecipeBlocked('geometry: HistoryDisplayMiss: History is resizing')
            return 'placed'
        ctx._probe = answer
        with patch('time.monotonic', lambda: clock[0]), patch('time.sleep', lambda s: clock.__setitem__(0, clock[0] + s)):
            self.assertEqual(ctx._history_probe('geometry', {}), 'placed')
        self.assertGreater(len(asked), 3)

    def test_a_whole_screen_that_was_too_large_for_zlib_is_sent(self):
        from PIL import Image
        from tools.lab.surface_driver.context import DriverContext
        # Rows that come back only after more bytes than zlib looks back over: it would send 4 MB of this.
        rows = noise(1920, 20, 9) * 54
        ctx = object.__new__(DriverContext)
        ctx.note = self.fail
        ctx.target = SimpleNamespace(display_image=lambda head: Image.frombytes('RGB', (1920, 1080), rows))
        self.assertEqual(probe.display_screen(ctx._display_snapshot()), (1920, 1080, rows))

    def test_history_requires_one_known_enabled_output_even_if_another_lacks_a_mode(self):
        import json
        active = dict(enabled=True, position=dict(x=0, y=0), modes=[dict(current=True, width=320, height=200)])
        for other in ({'enabled': True}, {}, {'enabled': None}):
            reply = SimpleNamespace(returncode=0, stdout=json.dumps([active, other]))
            with patch.object(probe.subprocess, 'run', return_value=reply):
                with self.assertRaisesRegex(RuntimeError, 'one known enabled output'):
                    probe.wlr_outputs(strict=True)

    def test_history_placement_does_not_authorize_a_covered_point(self):
        import base64
        import lzma
        target = dict(window_id='owned', name='put.gd', x=113, y=47, width=80, height=50)
        window = dict(id='owned', title='put.gd', wm_class='putgd-ui')
        covered = paste(self.screen, (16, 16, bytes(16 * 16 * 3)), 142, 62)
        display = dict(size=[320, 200], rect=[0, 0, 320, 200],
                       xz=base64.b64encode(lzma.compress(covered[2])).decode())
        self.assertEqual(probe.locate_pixels(self.window, covered)['rect'], [113, 47, 80, 50])
        with patch.object(probe, 'grim', return_value=self.window), \
             patch.object(probe, 'toplevel_pixel_windows', return_value={'windows': [window]}):
            def hit(point):
                return probe.toplevel_pixels_foreground({}, target, point, attempts=1, display=display)['ok']
            self.assertFalse(hit((150, 70)))
            self.assertTrue(hit((180, 70)))

    def test_a_cursor_at_the_point_is_not_a_cover(self):
        rect = [113, 47, 80, 50]
        self.assertTrue(probe.pixels_at(self.window, self.screen, rect, (150, 70)))
        # Hyprland's software cursor at the point is not a cover; in a cursor-free capture
        # (grim's default, labwc) the same pixels are one, and so is a corner at the point.
        cursor = paste(self.screen, (12, 20, b'\x10' * (12 * 20 * 3)), 150, 70)
        self.assertTrue(probe.pixels_at(self.window, cursor, rect, (150, 70), cursor=True))
        self.assertFalse(probe.pixels_at(self.window, cursor, rect, (150, 70)))
        corner = paste(self.screen, (2, 2, b'\x10' * (2 * 2 * 3)), 150, 70)
        self.assertFalse(probe.pixels_at(self.window, corner, rect, (150, 70)))
        card = paste(self.screen, (30, 30, b'\x10' * (30 * 30 * 3)), 140, 60)
        self.assertFalse(probe.pixels_at(self.window, card, rect, (150, 70), cursor=True))
        self.assertFalse(probe.pixels_at(self.window, self.screen, rect, (400, 70)))

    def test_a_pointer_around_its_hotspot_is_not_a_cover(self):
        """The double arrow on the edge of a selection covers all four boxes at the point; what is around it still has to be the window's own."""
        rect, dark = [113, 47, 80, 50], lambda w, h: (w, h, b'\x10' * (w * h * 3))
        arrows = paste(self.screen, dark(24, 24), 138, 58)
        self.assertTrue(probe.pixels_at(self.window, arrows, rect, (150, 70), cursor=True))
        self.assertFalse(probe.pixels_at(self.window, arrows, rect, (150, 70)))
        for x, y in ((126, 46), (147, 46), (168, 46), (126, 67), (168, 67), (126, 88), (147, 88), (168, 88)):      # something at any place of the ring
            with self.subTest(at=(x, y)):
                self.assertFalse(probe.pixels_at(self.window, paste(arrows, dark(6, 6), x, y), rect, (150, 70), cursor=True))
        self.assertFalse(probe.pixels_at(self.window, paste(self.screen, dark(320, 60), 0, 60), rect, (150, 70), cursor=True))     # a dock over the lower part
        # The ring doesn't fit into the window here, so nothing is excused.
        self.assertFalse(probe.pixels_at(self.window, paste(self.screen, dark(24, 24), 106, 58), rect, (118, 70), cursor=True))

    def test_a_hand_at_the_point_is_not_a_cover(self):
        """Omarchy's hand over a cover lane, as in the picture of 2026-12-24 (#3734): 6 pixels to the left of its point, 11 to the right, 18 below, here with its shadow."""
        width, height = 200, 120
        window = (width, height, bytes((x * 7 + y * 13 + c * 29) % 251 for y in range(height) for x in range(width) for c in range(3)))
        dark = lambda w, h: (w, h, b'\x10' * (w * h * 3))
        hand = paste(window, dark(22, 24), 92, 59)
        rect, point = [0, 0, width, height], (100, 60)
        self.assertTrue(probe.pixels_at(window, hand, rect, point, cursor=True))
        self.assertFalse(probe.pixels_at(window, hand, rect, point))
        for x, y in ((83, 46), (99, 46), (118, 46), (83, 59), (118, 59), (83, 84), (99, 84), (118, 84)):      # something at any place of the ring around the hand
            with self.subTest(at=(x, y)):
                self.assertFalse(probe.pixels_at(window, paste(hand, dark(6, 6), x, y), rect, point, cursor=True))
        self.assertFalse(probe.pixels_at(window, paste(window, dark(200, 50), 0, 50), rect, point, cursor=True))      # a dock over the lower part

    def test_flat_missing_and_repeated_windows_are_refused(self):
        with self.assertRaisesRegex(RuntimeError, 'no distinctive pixels'):
            probe.locate_pixels((80, 50, bytes(80 * 50 * 3)), self.screen)
        with self.assertRaisesRegex(RuntimeError, 'no distinctive pixels|not found'):
            probe.locate_pixels((80, 50, noise(80, 50, 2)), self.screen)
        twice = paste(self.screen, self.window, 0, 140)
        with self.assertRaisesRegex(RuntimeError, 'ambiguous'):
            probe.locate_pixels(self.window, twice)
        with self.assertRaisesRegex(RuntimeError, 'does not fit'):
            probe.locate_pixels((400, 10, noise(400, 10, 3)), self.screen)

    def test_app_id_must_name_the_process(self):
        with patch.object(probe, 'executable', return_value=['dolphin']):
            # PID 0 has no /proc entry, so only the mocked executable is consulted.
            self.assertTrue(probe.app_id_names('org.kde.dolphin', 0))
            self.assertFalse(probe.app_id_names('firefox', 0))
            self.assertFalse(probe.app_id_names('', 0))
        import os
        import select
        import subprocess
        import sys
        # The child reports from its own code once it runs, so its environment is in
        # place before /proc/<pid>/environ is read (a fresh exec can show it late).
        kiosk = subprocess.Popen([sys.executable, '-c', 'import sys, time; sys.stdout.write("r"); sys.stdout.flush(); time.sleep(30)'],
                                 stdout=subprocess.PIPE, env=dict(os.environ, MOZ_APP_REMOTINGNAME='putgdsurfacexyz'))
        try:
            ready, _, _ = select.select([kiosk.stdout], [], [], 10)
            self.assertTrue(ready and kiosk.stdout.read(1) == b'r', 'the child never started')
            self.assertTrue(probe.app_id_names('putgdsurfacexyz', kiosk.pid))
            self.assertFalse(probe.app_id_names('putgdsurfaceother', kiosk.pid))
        finally:
            kiosk.kill()
            kiosk.wait()
            kiosk.stdout.close()


    def test_selector_target_refuses_points_outside_and_showing_shell_overlays(self):
        target = {'window_id': 'layer:7:Capture region', 'x': 0, 'y': 0, 'width': 320, 'height': 200}
        compositor = {'kind': 'toplevel-pixels', 'overlay_shells': ['budgie-daemon']}
        with patch.object(probe, 'shell_overlays_showing', return_value=[]):
            self.assertTrue(probe.toplevel_pixels_foreground(compositor, target, (10, 10))['ok'])
            self.assertFalse(probe.toplevel_pixels_foreground(compositor, target, (400, 10))['ok'])
        with patch.object(probe, 'shell_overlays_showing', return_value=['budgie-daemon']):
            self.assertFalse(probe.toplevel_pixels_foreground(compositor, target, (10, 10))['ok'])


if __name__ == '__main__':
    unittest.main()
