"""What the update checks read from a picture of the screen."""
import contextlib
import json
from types import SimpleNamespace

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import guest
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.checks import repositories, updates
from tools.lab.map_suite.checks.updates import reads

SAYS = 'Updated from 26.1221.9025-nightly to 26.1222.9066-nightly with a zsync update that downloaded'
# As read from Settings: the row's name in between, one word misread, a line broken in two.
SCREEN = '''General
Install Updated from 26.1221.9025-nightly to 26.1222.9066-nightly with a
zsync updale that downloaded 957 KB on 12/21/26
Release notes'''


def test_a_sentence_is_found_among_other_words():
    assert reads(SAYS, SCREEN)
    assert reads('to 26.1222.9066-nightly with', SCREEN.replace('9066-nightly', '9066-nighily'))


def test_another_version_or_another_sentence_is_not_it():
    assert not reads(SAYS, SCREEN.replace('9066', '9025'))
    assert not reads("The update wasn't installed: The folder isn't writable.", SCREEN)
    assert not reads(SAYS, '')


def test_a_build_that_is_not_the_newest_any_more_is_named_with_its_own_file(tmp_path, monkeypatch):
    file = tmp_path / 'putgd-26.1222.9658-nightly-x86_64.AppImage'
    file.write_bytes(b'image')
    row = lambda name, **more: dict(name='putgd-26.1222.9760-nightly-' + name, url='https://example.org/v26.1222.9760-nightly/' + name, size=9, sha256='newer', **more)
    newest = {'channel': 'nightly', 'release': {'tag': 'v26.1222.9760-nightly', 'version': '26.1222.9760-nightly', 'assets': {
        'appimage': row('x86_64.AppImage'), 'ubuntu24.04': row('ubuntu24.04-x86_64.deb')}}}
    stable = {'channel': 'stable', 'release': {'tag': 'v26.1216.8716', 'version': '26.1216.8716', 'assets': {}}}
    served = {}
    monkeypatch.setattr(updates, 'answer', lambda channel: {'stable': stable, 'nightly': newest}[channel])
    monkeypatch.setattr(updates, 'checksums', lambda g: {file.name: 'its own'})
    monkeypatch.setattr(updates, 'serve_feed', lambda g, texts: served.update(texts) or 'http://127.0.0.1:1')
    g = SimpleNamespace(channel='nightly', tag='v26.1222.9658-nightly', version='26.1222.9658-nightly', artifact=lambda: file,
                        expect_lab=lambda fine, reason: (_ for _ in ()).throw(AssertionError(reason)) if not fine else None)
    assert updates.as_newest(g) == {'PUTGD_UPDATE_FEED_URL': 'http://127.0.0.1:1'}
    release = json.loads(served['nightly'])['release']
    assert (release['tag'], release['version']) == (g.tag, g.version)
    assert release['assets'] == {'appimage': {'name': file.name, 'url': 'https://example.org/v26.1222.9658-nightly/x86_64.AppImage', 'size': 5, 'sha256': 'its own'}}
    assert json.loads(served['stable']) == stable
    # While it is the newest release, the real update server is asked.
    served.clear()
    newest['release'].update(tag=g.tag, version=g.version)
    assert updates.as_newest(g) == {} and not served


@pytest.mark.parametrize('offers, wanted', [('v26.1222.9554-nightly', 'blocked'), ('v26.1221.10000-nightly', 'blocked'), ('v26.1222.9658-nightly', 'real server'),
                                            ('v26.1222.10001-nightly', 'own answer'), ('v26.1223.7-nightly', 'own answer')])
def test_an_update_server_that_is_stuck_on_an_older_build_is_never_helped_along(tmp_path, monkeypatch, offers, wanted):
    def blocked(reason):
        raise CouldntRun(reason)
    file, served = tmp_path / 'putgd-26.1222.9658-nightly-x86_64.AppImage', []
    file.write_bytes(b'image')
    asset = {'name': 'putgd-%s-x86_64.AppImage' % offers[1:], 'url': 'https://example.org/' + offers, 'size': 9, 'sha256': 'another'}
    monkeypatch.setattr(updates, 'answer', lambda channel: {'channel': channel, 'release': {'tag': offers, 'version': offers[1:], 'assets': {'appimage': asset}}})
    monkeypatch.setattr(updates, 'checksums', lambda g: {file.name: 'its own'})
    monkeypatch.setattr(updates, 'serve_feed', lambda g, texts: served.append(texts) or 'http://127.0.0.1:1')
    g = SimpleNamespace(channel='nightly', tag='v26.1222.9658-nightly', version='26.1222.9658-nightly', artifact=lambda: file, blocked=blocked,
                        expect_lab=lambda fine, reason: None if fine else pytest.fail(reason))
    if wanted == 'blocked':
        with pytest.raises(CouldntRun, match='^the update server offers %s, not the build under test$' % offers[1:]):
            updates.as_newest(g)
    else:
        assert bool(updates.as_newest(g)) is (wanted == 'own answer')
    assert bool(served) is (wanted == 'own answer')


@pytest.mark.parametrize('package, tag, has', [('deb', 'v26.1222.9658-nightly', '26.1222.9769~nightly'), ('rpm', 'v26.1222.9658-nightly', '')])
def test_the_way_to_the_other_channel_and_back_is_not_judged_once_a_newer_build_is_out(monkeypatch, package, tag, has):
    def blocked(reason):
        raise CouldntRun(reason)
    g = SimpleNamespace(package=package, channel='nightly', tag=tag, blocked=blocked)
    monkeypatch.setattr(repositories, 'install_file', lambda g: None)
    monkeypatch.setattr(repositories, 'refresh', lambda g: has)
    monkeypatch.setattr(repositories, 'in_repository', lambda g: has)
    monkeypatch.setattr(repositories, 'with_companion', lambda g: pytest.fail('it went on with another build than the one under test'))
    with pytest.raises(CouldntRun, match='offers %s, not the build under test' % (has or 'nothing')):
        repositories.repo_channel(g)


def test_a_download_is_read_only_once_the_browser_has_ended_it(monkeypatch):
    monkeypatch.setattr(updates.time, 'sleep', lambda seconds: None)
    looks = ['', '0 a.AppImage\n', '0 a.AppImage\n', '0 a.AppImage\n5 x.part\n', '0 a.AppImage\n9 x.part\n', '9 a.AppImage\n', '9 a.AppImage\n']

    def ssh(script, check=True):
        if 'sha256sum' in script:
            assert not looks, 'read before it was whole'
            return 'abc  a.AppImage\n'
        return 0, looks.pop(0)
    assert updates.browser_saves(SimpleNamespace(ssh=ssh)) == {'a.AppImage': 'abc'}


def test_an_address_that_only_its_own_strip_gives_is_read(monkeypatch):
    # Fedora, 2026-12-23: what the reader gave for the whole screen, and for the strip with the address, once the page had loaded.
    monkeypatch.setattr(updates.time, 'sleep', lambda seconds: None)
    strip = 'CG Q github.com/putgd/put.gd-desktop/releases/tag/v26.1222.9898-nightly A ww'
    seen = lambda name, box=None: strip if box else 'Y github.com\ngithub-actions released this 3 hours ago'
    expect = lambda right, words: None if right else pytest.fail(words)
    g = SimpleNamespace(read=seen, expect=expect)
    assert updates.shows(g, 'releases/tag/v26.1222.9898-nightly', 'notes', 0, updates.ADDRESS) == strip
    with pytest.raises(pytest.fail.Exception, match='does not say'):
        updates.shows(g, 'releases/tag/v26.1222.9897-nightly', 'notes', 0, updates.ADDRESS)


def test_nothing_downloaded_is_said_so():
    assert updates.browser_saves(SimpleNamespace(ssh=lambda script, check=True: '' if 'sha256sum' in script else (0, '')), 0) == {}


UPDATER = '7 /usr/bin/python3 /usr/bin/update-manager'


@pytest.mark.parametrize('desktop, package, there', [('ubuntu-gnome-wayland', 'deb', True), ('fedora-gnome-wayland', 'rpm', True), ('kubuntu-kde-wayland', 'deb', True),
                                                     ('ubuntu-gnome-wayland', 'appimage', False), ('mint-cinnamon-x11', 'deb', False)])
def test_where_the_button_for_updates_is_checked(desktop, package, there):
    assert [check.name for check in guest.choose('update.open-updater', desktop, package)] == ['update.open-updater'] * there


@pytest.mark.parametrize('latest, opened, error, desktop, reminder, before', [
    ('99.101.1-nightly', ['Updates'], None, 'fedora-gnome-wayland', '', ''), ('99.101.1-nightly', [], pytest.fail.Exception, 'fedora-gnome-wayland', '', ''),
    ('26.1222.9898-nightly', ['Updates'], CouldntRun, 'fedora-gnome-wayland', '', ''),
    ('99.101.1-nightly', ['Updates'], None, 'ubuntu-gnome-wayland', '', ''), ('99.101.1-nightly', [], pytest.fail.Exception, 'ubuntu-gnome-wayland', '', ''),
    # What Ubuntu's own reminder opens, or could open, says nothing about the button.
    ('99.101.1-nightly', ['Updates'], CouldntRun, 'ubuntu-gnome-wayland', '5 update-notifier', ''), ('99.101.1-nightly', ['Updates'], CouldntRun, 'ubuntu-gnome-wayland', '', UPDATER)])
def test_the_updater_is_opened_from_the_build_under_test(monkeypatch, latest, opened, error, desktop, reminder, before):
    """Not from an older one that the build under test is offered to."""
    clock, did = iter(range(0, 10_000, 10)), []
    monkeypatch.setattr(updates, 'time', SimpleNamespace(sleep=lambda seconds: None, monotonic=lambda: next(clock)))
    monkeypatch.setattr(updates, 'ready_to_use', lambda g, tag=None: did.append(tag))
    monkeypatch.setattr(updates, 'start', lambda g, environment: did.append(environment))
    monkeypatch.setattr(updates, 'feed', lambda g, version: 'feed of ' + version)

    @contextlib.contextmanager
    def proves(*_):
        yield
    monkeypatch.setattr(updates, 'proves', proves)

    def ask(command, **more):
        if command == 'shown':
            return opened if 'click' in did else []
        return {'action': {'updater': {'program': '/usr/bin/gnome-software', 'name': 'Software'}}, 'result': {'latest': latest}} if command == 'call' else []

    def expect(right, words):
        if not right:
            pytest.fail(words)

    def expect_lab(right, words):
        if not right:
            raise CouldntRun(words)
    def ssh(script, check=True):
        if 'pgrep' in script:
            return 0, reminder if 'update-notifier' in script else UPDATER if 'click' in did else before
        did.append(script)
        return 0, ''
    g = SimpleNamespace(desktop=desktop, ssh=ssh, root=ssh, ask=ask, expect=expect, expect_lab=expect_lab, click=lambda *_: did.append('click'), scroll_to=lambda *_: None,
                        frame=lambda name: None, keep=lambda *_: None, break_here=lambda: None)
    with pytest.raises(error) if error else contextlib.nullcontext():
        assert updates.open_updater(g) == "Open software updates in put.gd's Settings opened Software."
    # Ubuntu's own reminder is off before put.gd starts, and stays as it is elsewhere.
    off = [step for step in did if isinstance(step, str) and 'update-notifier' in step]
    assert len(off) == 2 * (desktop == 'ubuntu-gnome-wayland') and did[1:1 + len(off)] == off
    assert [step for step in did if not isinstance(step, str) or step == 'click'][:2] == [None, {'PUTGD_UPDATE_FEED_URL': 'feed of ' + updates.NEXT}][:1 if reminder else 2]
