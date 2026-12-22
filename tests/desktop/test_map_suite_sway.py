"""The check of Settings on Sway: it passes with the right notice, and notices each wrong one."""
import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import guest, proof
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.checks import sway, updates

GNOME = 'The put.gd extension is not running. Turn it on in Extensions.'


class Desktop(guest.Guest):
    """A guest with Sway and a put.gd that goes by the name of its desktop, but for its TROUBLE."""
    ended = installable = True
    home, notices = '/home/lab', {'sway': sway.NO_HOTKEYS, 'GNOME': GNOME + ' Check again'}

    def __init__(self, out, red=None):
        self.check_out = self.out = out
        self.desktop, self.package, self.recipe = 'kubuntu-kde-wayland', 'deb', guest.CHECKS['shortcuts.no-support']
        self.red, self.broken, self.name = red, False, None

    def ssh(self, script, timeout=60, check=True):
        if 'swaymsg exec' in script:
            assert self.session == 'sway'
            self.name = script.split('XDG_CURRENT_DESKTOP=')[1].split()[0]
        text = 'lab' if script == 'id -un' else ''
        return text if check else (0 if self.installable else 100, text)

    def root(self, script, timeout=300, check=True):
        assert '--setenv=XDG_CURRENT_DESKTOP=sway' in script and '-p User=lab ' in script
        self.session = 'sway'

    def ask(self, command, timeout=120, script='in_guest.py', **arguments):
        return dict(source=dict(adapter='wayland-data-control')) if arguments.get('method') == 'capabilities' else []

    def read(self, name, box=None):
        (self.check_out / (name + '.png')).touch()
        return self.notices[self.name] + ' Capture region Not set'


@pytest.fixture(autouse=True)
def quick(monkeypatch):
    clock = iter(range(10_000))
    for module in (sway, updates):
        monkeypatch.setattr(module.time, 'sleep', lambda seconds: None)
        monkeypatch.setattr(module.time, 'monotonic', lambda: next(clock))
    monkeypatch.setattr(sway, 'ready_to_use', lambda g: None)


def test_the_right_notice_passes(tmp_path):
    g = Desktop(tmp_path)
    assert 'on Sway' in sway.no_support(g)
    assert [p['name'] for p in proof.read(tmp_path)['shown']] == ['shortcuts-page.unsupported-desktop']


def test_the_deliberate_failure_is_noticed(tmp_path):
    with pytest.raises(guest.Failed, match='does not say'):
        sway.no_support(Desktop(tmp_path, sway.taken_for_gnome))
    assert [p['name'] for p in proof.read(tmp_path)['missed']] == ['shortcuts-page.unsupported-desktop']


@pytest.mark.parametrize('shown', ['', 'Waiting for the desktop to report which hotkeys work.', sway.NO_HOTKEYS + ' Check again'])
def test_a_put_gd_that_says_something_else_fails(tmp_path, monkeypatch, shown):
    monkeypatch.setattr(Desktop, 'notices', {'sway': shown})
    with pytest.raises(guest.Failed):
        sway.no_support(Desktop(tmp_path))


def test_no_sway_says_nothing_about_put_gd(tmp_path, monkeypatch):
    monkeypatch.setattr(Desktop, 'installable', False)
    with pytest.raises(CouldntRun, match='Sway could not be installed'):
        sway.no_support(Desktop(tmp_path))
