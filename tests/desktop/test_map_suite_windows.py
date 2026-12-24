"""The guest helper reads windows that change while it looks: what is gone is skipped, what doesn't answer is an error."""
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import in_guest  # noqa: E402

DBUS = 'org.freedesktop.DBus.Error.'


class Error(Exception):
    def __init__(self, name, message):
        super().__init__(message)
        self.name, self.message = name, message


GI = types.ModuleType('gi.repository')
GI.GLib = types.SimpleNamespace(Error=Error, Variant=lambda kind, value: value, VariantType=str)
GI.Gio = types.SimpleNamespace(DBusError=types.SimpleNamespace(get_remote_error=lambda error: error.name))


class Bus:
    """One program on the accessibility bus. NODES: path -> (role, name, children). TROUBLE: (path, method) -> what happens then."""

    def __init__(self, nodes, trouble):
        self.nodes, self.trouble = dict(nodes), trouble

    def call_sync(self, owner, path, interface, method, arguments, *rest):
        trouble = self.trouble.get((path, method))
        if trouble == 'closes':
            for gone in [p for p in self.nodes if p.startswith(path)]:
                del self.nodes[gone]
        elif trouble:
            raise Error(*trouble)
        if path not in self.nodes:
            raise Error(DBUS + 'UnknownObject', "No such object path '%s'" % path)
        role, name, children = self.nodes[path]
        reply = {'GetState': [1 << in_guest.Item.SHOWING, 0], 'GetRole': 43 if role == 'push button' else 0, 'GetRoleName': role, 'Get': name,
                 'GetInterfaces': [], 'GetChildren': [(owner, child) for child in children]}[method]
        return types.SimpleNamespace(unpack=lambda: (reply,))


NODES = {'/w': ('frame', 'put.gd', ['/w/a', '/w/b', '/w/c']), '/w/a': ('push button', 'Close', []),
         '/w/b': ('panel', 'Notice', ['/w/b/1']), '/w/b/1': ('label', 'inside', []), '/w/c': ('push button', 'Upload', [])}
TIMEOUT = (None, 'Timeout was reached')


class Windows(unittest.TestCase):
    def setUp(self):
        self.enterContext(mock.patch.dict(sys.modules, {'gi': types.ModuleType('gi'), 'gi.repository': GI}))

    def words(self, trouble):
        return [words for _, _, words in in_guest.parts(in_guest.Item(Bus(NODES, trouble), ':1.1', '/w'))]

    def test_a_window_that_stays_is_read_whole(self):
        self.assertEqual(self.words({}), ['put.gd', 'Close', 'Notice', 'Upload', 'inside'])

    def test_a_part_that_disappears_is_skipped_and_the_rest_is_found(self):
        for method in ('GetState', 'GetRole', 'GetInterfaces', 'Get'):
            with self.subTest(method):
                self.assertEqual(self.words({('/w/b', method): 'closes'}), ['put.gd', 'Close', 'Upload'])

    def test_a_part_that_does_not_answer_is_an_error_and_not_a_shorter_list(self):
        for method in ('GetState', 'GetRole', 'GetInterfaces', 'Get', 'GetChildren'):
            for trouble in (TIMEOUT, (DBUS + 'AccessDenied', 'no'), (DBUS + 'NoReply', 'Message did not receive a reply (timeout by message bus)')):
                with self.subTest(method, trouble=trouble), self.assertRaises(in_guest.CannotLook) as caught:
                    self.words({('/w/b', method): trouble})
                self.assertNotIsInstance(caught.exception, in_guest.Gone)

    def test_a_living_part_that_does_not_know_the_question_is_an_error(self):
        # Qt answers so to every question it doesn't handle, whether or not the object is there.
        with self.assertRaises(in_guest.CannotLook) as caught:
            self.words({('/w/b', 'GetRole'): (DBUS + 'UnknownObject', "No such object path '/w/b'")})
        self.assertNotIsInstance(caught.exception, in_guest.Gone)

    def test_a_window_or_program_that_goes_while_the_windows_are_listed(self):
        def titles(trouble):
            root = '/root'
            program = in_guest.Item(Bus({**NODES, root: ('application', 'putgd-ui', ['/w', '/w/b'])}, trouble), ':1.1', root)
            with mock.patch.object(in_guest, 'processes', return_value=[{'pid': 7}]), mock.patch.object(in_guest, 'programs_shown', return_value=[(program, 7)]):
                return sorted(in_guest.our_windows())
        self.assertEqual(titles({}), ['Notice', 'put.gd'])
        self.assertEqual(titles({('/w/b', 'Get'): 'closes'}), ['put.gd'])
        self.assertEqual(titles({('/root', 'GetChildren'): 'closes'}), [])
        for trouble in ({('/w/b', 'Get'): TIMEOUT}, {('/root', 'GetChildren'): TIMEOUT}):
            with self.subTest(trouble), self.assertRaises(in_guest.CannotLook) as caught:
                titles(trouble)
            self.assertNotIsInstance(caught.exception, in_guest.Gone)

    def test_which_errors_say_that_something_is_gone(self):
        for name, message, gone in (
                ('UnknownObject', 'No such object path', True), ('ServiceUnknown', 'The name is not activatable', True), ('NameHasNoOwner', '', True),
                ('UnknownMethod', 'Object does not exist at path “/gone”', True), ('UnknownMethod', 'No such method “Other”', False),
                ('NoReply', 'Message recipient disconnected from message bus without replying', True), ('NoReply', 'Remote peer disconnected', True),
                ('NoReply', 'Message did not receive a reply (timeout by message bus)', False), ('AccessDenied', 'no', False), ('Failed', 'x', False)):
            with self.subTest(name, message=message):
                self.assertIs(in_guest.says_gone(DBUS + name, message), gone)
        self.assertIs(in_guest.says_gone(*TIMEOUT), False)

    def test_plasmas_panel_is_found_by_its_size_and_what_closes_is_left_out(self):
        class Shown(in_guest.Item):
            def __init__(self, box, places=True):
                self.place, self.places = box, places

            def can(self, interface):
                return self.places

            def box(self):
                if self.place is None:
                    raise in_guest.Gone('closed')
                return self.place
        panel, icon, bare, closed = Shown((0, 0, 1280, 54)), Shown((900, 7, 40, 40)), Shown((0, 0, 1, 1), False), Shown(None)
        shown = [(icon, 'push button', 'put.gd'), (bare, 'filler', 'nowhere'), (closed, 'menu item', 'Quit')]
        windows = [dict(wm_class='plasmashell', minimized=False, frame=frame) for frame in ([0, 746, 1280, 54], [0, 0, 1280, 800])]
        with mock.patch.multiple(in_guest, windows_of=lambda _: [panel], parts=lambda _: shown,
                                 lab_witness=lambda _: dict(windows=windows, monitors=[dict(rect=[0, 0, 1280, 800])])):
            self.assertEqual(in_guest.plasma_spots(), [dict(words='put.gd', x=920, y=773, width=1280, height=800)])

    def test_the_x_server_says_where_a_window_is_and_what_covers_it(self):
        def window(number, title, frame, minimized=False):
            return dict(window_id=number, pid=7, name=title, x=300, y=130, width=600, height=500, frame=frame, states=dict(minimized=minimized))
        framed = dict(x=299, y=100, width=602, height=531)
        shown, hits = [window('5', 'put.gd', framed), window('6', 'other', None), window('8', 'put.gd', framed, True)], {}
        probe = types.SimpleNamespace(x11_windows=lambda query: shown, x11_hit=lambda point: hits,
                                      run=lambda *_: 'Monitors: 1\n 0: +*Virtual-1 1280/338x800/211+0+0  Virtual-1')
        hits.update(path=['90', '5'], client=None)
        item = types.SimpleNamespace(name=lambda: 'Browse', has=lambda state: True, box=lambda: (100, 200, 80, 30), bus=None,
                                     property=mock.Mock(side_effect=in_guest.CannotLook('nothing is around it')))
        opened = types.SimpleNamespace(box=lambda: (0, 0, 600, 500))
        with mock.patch.dict(sys.modules, probe=probe), mock.patch.dict(in_guest.os.environ, DISPLAY=':0'), mock.patch.multiple(
                in_guest, RUNTIME=Path('/nowhere'), our_windows=lambda: {'put.gd': opened}, processes=lambda: [dict(pid=7)],
                parts=lambda _: [(item, 'push button', 'Browse')]):
            in_guest.os.environ.pop('WAYLAND_DISPLAY', None)
            self.assertEqual(in_guest.x11_witness('Windows')['windows'][1]['frame'], [300, 130, 600, 500])
            self.assertEqual(in_guest.spot('put.gd', 'Browse'), dict(x=440, y=345, width=1280, height=800))
            hits.update(path=['91'], client='5')        # the frame's own part, which only the window manager's list names
            self.assertEqual(in_guest.spot('put.gd', 'Browse')['x'], 440)
            hits.update(path=['92', '6'], client=None)
            with self.assertRaisesRegex(in_guest.CannotLook, r"covers 'Browse': .* \[300, 130, 600, 500\]; its middle is at 440, 345, .* visible part at \[299, 100, 602, 531\]"):
                in_guest.spot('put.gd', 'Browse')
            shown.append(window('9', 'put.gd', framed))
            with self.assertRaisesRegex(in_guest.CannotLook, '2 windows'):
                in_guest.spot('put.gd', 'Browse')

    def test_a_control_that_the_page_has_scrolled_away_is_told_from_one_that_is_covered(self):
        class Around(in_guest.Item):
            places = {'/button': ('/content', (0, 0, 0, 0)), '/content': ('/view', (700, 60, 300, 1100)), '/view': ('/window', (700, 60, 300, 600)),
                      '/window': ('/app', (0, 0, 1000, 700)), '/app': ('/null', None)}

            def property(self, name, interface='Accessible'):
                return self.owner, self.places[self.path][0]

            def role(self):
                return 'application' if self.path == '/app' else 'panel'

            def box(self):
                return self.places[self.path][1]
        button, frame, screen = Around(None, ':1.7', '/button'), [100, 30, 1000, 740], [0, 0, 1280, 800]
        visible = in_guest.visible_part(button, frame, screen, 100, 70)
        self.assertEqual(visible, [800, 130, 300, 600])
        for y, said in ((790, 'outside the visible part'), (729, 'something covers'), (730, 'outside the visible part')):
            self.assertRegex(str(in_guest.no_free_place('Inspect link', 900, y, frame, visible, dict(id=9, pid=None, frame=[0, 700, 1280, 100]))), said)
        other = dict(id=9, pid=1, title='of somebody', frame=[912, 605, 332, 99])
        said = str(in_guest.no_free_place('Inspect link', 900, 659, frame, visible, other))
        self.assertIn('a window of %s, [912, 605, 332, 99]; its middle is at 900, 659' % in_guest.program_of(other), said)
        self.assertNotIn('somebody', said)
        self.assertIn('no window', str(in_guest.no_free_place('Inspect link', 900, 400, frame, visible, None)))
        self.assertEqual(in_guest.overlap([0, 0, 10, 10], [20, 0, 5, 5])[2:], [0, 5])

    def test_it_waits_until_putgds_window_is_under_the_mouse(self):
        window, over = dict(id=5, pid=7, title='put.gd', minimized=False), [dict(id=9), None, dict(id=5)]
        looks, asked = [], []

        def witness(method, *where):
            if method == 'Windows':
                asked.append(method)        # the one over it has opened since the first time
                return dict(windows=[window] + [dict(id=9, pid=in_guest.os.getpid())] * (len(asked) > 1), monitors=[dict(rect=[0, 0, 1280, 800])])
            looks.append(where)
            return dict(window=over[min(len(looks), len(over)) - 1])
        with mock.patch.multiple(in_guest, desktop_witness=lambda: witness, processes=lambda: [dict(pid=7)]), mock.patch.object(in_guest.time, 'sleep'):
            self.assertEqual(in_guest.reached('put.gd', 1152, 640, 1280, 800), dict(reached=False, program=in_guest.program_of(dict(pid=in_guest.os.getpid()))))
            looks.clear()
            self.assertEqual(in_guest.reached('put.gd', 2304, 1280, 2560, 1600, seconds=5), dict(reached=True))
            self.assertEqual(looks, [('ii', '1152', '640')] * 3)        # half as many places as pixels


class Logged(unittest.TestCase):
    def test_a_line_that_is_still_being_written_is_left_for_the_next_look(self):
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(in_guest, 'STATE', Path(folder)):
            (Path(folder) / 'logs').mkdir()
            line = '{"message": "Replaced", "fields": {"pid": 7}}'
            (Path(folder) / 'logs/a.jsonl').write_text(line + '\n' + line[:-3])
            self.assertEqual(in_guest.logged('Replaced'), [{'pid': 7}])


class Remains(unittest.TestCase):
    def test_our_own_shell_scripts_are_found_and_this_look_is_not(self):
        for program, arguments, name in (
                ('/usr/bin/dash', ['/bin/sh', '/home/lab/.local/share/putgd/login/start.sh', '--background'], 'start.sh'),
                ('/usr/bin/dash', ['/bin/sh', '/tmp/.mount_put.gdabc/AppRun', '--background'], 'AppRun'),
                ('/usr/bin/bash', ['/bin/sh', '/tmp/.mount_abc/AppRun'], 'AppRun'),
                ('/usr/bin/bash', ['bash', '/opt/x/usr/bin/putgd-launcher'], 'putgd-launcher'),
                ('/usr/bin/dash', ['/bin/sh', '-c', 'exec systemctl --user stop "$2"', 'putgd-watch', '/x', 'y.path'], 'putgd-watch'),
                ('/usr/bin/bash', ['sh', '-c', 'python3 map-check/in_guest.py remains; ls putgd-launcher AppRun'], None),
                ('/usr/bin/bash', ['bash', '-lc', '/usr/bin/putgd --version'], None),
                ('/usr/bin/dash', ['sh', str(in_guest.WORK / 'putgd.sh')], None),
                ('/usr/bin/dash', ['sh', '-s'], None),
                ('/usr/bin/less', ['less', '/home/lab/.local/share/putgd/login/start.sh'], None)):
            with self.subTest(arguments):
                found = in_guest.own_script(program, arguments)
                self.assertEqual(found and found.rpartition('/')[2], name)

    def test_only_root_looks_at_every_user(self):
        with mock.patch.object(in_guest.os, 'getuid', return_value=1000), self.assertRaises(in_guest.CannotLook):
            in_guest.remains(everyone=True)

    def test_one_that_does_not_answer_is_an_answer(self):
        with mock.patch.object(in_guest, 'ready', side_effect=in_guest.CannotLook('no answer')):
            self.assertEqual(in_guest.comes_up(), {'trouble': 'no answer'})


if __name__ == '__main__':
    unittest.main()
