"""The check of put.gd without a tray icon: it passes when everything works, and notices each thing that doesn't."""
import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import guest, proof
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.checks import lifecycle, no_tray, updates

SHOWN = ['put.gd keeps running when its window is closed', 'the hotkey for a region works while the window is closed',
         'put.gd in the list of apps brings the window back', 'Quit put.gd in the menu of its window ends it',
         'with Launch at login on, its window comes up by itself after a login']


class Fedora(guest.Guest):
    """A Fedora with a put.gd that does what it should, but for its TROUBLE."""
    trouble, tray = None, ''

    def __init__(self, out, red=None):
        self.check_out = self.out = out
        self.desktop, self.package, self.recipe = 'fedora-gnome-wayland', 'rpm', guest.CHECKS['start.no-tray']
        self.red, self.broken = red, False
        self.running = self.window = self.selector = self.login = self.menu = self.frozen = False
        self.extension, self.entry, self.kept = True, True, 0

    def ssh(self, script, timeout=60, check=True):
        if 'gtk-launch' in script and self.entry and not (self.trouble == 'gone for good' and self.running):
            self.running = self.window = True
        elif 'extensions disable' in script:
            self.extension = False
        elif 'Exec=/usr/bin/true' in script:
            self.entry = False
        elif 'Hidden=true' in script:
            self.login = False
        return self.tray if 'StatusNotifierWatcher' in script else ''

    def ask(self, command, timeout=120, **more):
        if command == 'call':
            return (dict(total=self.kept if more['params'].get('localStatus') == 'saved' else 9) if more['method'] == 'history.list'
                    else dict(diagnostics=dict(trayAvailable=self.trouble == 'sees a tray')))
        if command == 'close_window':
            self.window = False
        elif command == 'quit':
            self.running = self.window = False
        elif command == 'launch_at_login':
            self.login = self.trouble != 'no login'
        elif command == 'freeze':
            self.frozen = True
        return dict(titles=['put.gd'] * self.window, processes=[1] * self.running, remains=[['putgd', 1]] * self.running, selecting=self.selector,
                    freeze=1).get(command)

    def key(self, *names):
        if names == ('ctrl', 'shift', '1'):
            self.selector = self.running and self.extension
        elif names == ('ret',) and self.menu and not self.frozen:
            self.ask('quit')

    def drag(self, box):
        self.kept += self.selector and self.trouble != 'nothing kept'
        self.selector = False

    def click(self, title, name, **more):
        assert (title, name) == ('put.gd', 'Application menu') and self.window
        self.menu = True

    def sign_in_again(self):
        self.running = self.window = self.login
        return []

    def frame(self, name):
        (self.check_out / (name + '.png')).touch()

    def read(self, name, box=None):
        self.frame(name)
        return 'About put.gd Quit put.gd' if self.menu else ''


@pytest.fixture(autouse=True)
def quick(monkeypatch):
    clock = iter(range(100_000))
    for module in (no_tray, lifecycle, updates):
        monkeypatch.setattr(module.time, 'sleep', lambda seconds: None)
        monkeypatch.setattr(module.time, 'monotonic', lambda: next(clock))
    monkeypatch.setattr(no_tray, 'ready_to_use', lambda g: None)


def test_all_of_it_works(tmp_path):
    assert 'all worked' in no_tray.without_a_tray(Fedora(tmp_path))
    assert [(p['name'], p['shown_by']) for p in proof.read(tmp_path)['shown']] == [('start.no-tray', words) for words in SHOWN]


@pytest.mark.parametrize('number', range(5))
def test_each_deliberate_failure_is_noticed_where_it_belongs(tmp_path, number):
    with pytest.raises(guest.Failed):
        no_tray.without_a_tray(Fedora(tmp_path, guest.CHECKS['start.no-tray'].red[number]))
    found = proof.read(tmp_path)
    assert [p['shown_by'] for p in found['missed']] == SHOWN[number:number + 1]
    assert [p['shown_by'] for p in found['shown']] == SHOWN[:number]


@pytest.mark.parametrize('trouble, said', [('gone for good', 'did not come back'), ('nothing kept', 'was not kept'), ('no login', 'no window of put.gd came up'),
                                           ('sees a tray', 'there is none')])
def test_a_put_gd_that_leaves_people_without_a_way_fails(tmp_path, monkeypatch, trouble, said):
    monkeypatch.setattr(Fedora, 'trouble', trouble)
    with pytest.raises(guest.Failed, match=said):
        no_tray.without_a_tray(Fedora(tmp_path))


def test_a_desktop_with_a_tray_says_nothing_about_this(tmp_path, monkeypatch):
    monkeypatch.setattr(Fedora, 'tray', 'org.kde.StatusNotifierWatcher')
    with pytest.raises(CouldntRun, match='shows tray icons'):
        no_tray.without_a_tray(Fedora(tmp_path))
