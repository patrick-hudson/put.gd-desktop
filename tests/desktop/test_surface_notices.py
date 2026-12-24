"""Where the checks of the notifications select the text on the test's page."""
import io
import json
import os
import re
import signal
import subprocess
import sys
import time
from types import SimpleNamespace

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.recipes import notices, tray


@pytest.mark.parametrize('server, y, height, top', [
    ('cinnamon', 0, 760, 340),          # Mint: the panel is at the bottom
    ('cinnamon', 40, 760, 380),         # and moved to the top
    ('cinnamon', 0, 400, None),         # not maximized at all
    ('gnome-shell', 0, 760, 380)])      # the page says it right there
def test_the_selection_lies_over_the_text_wherever_the_panel_is(monkeypatch, server, y, height, top):
    def blocked(words):
        raise RecipeBlocked(words)
    monkeypatch.setattr(notices.seen, 'screen', lambda ctx: SimpleNamespace(width=1280, height=800))
    ctx = SimpleNamespace(profile={'notification_server': server}, blocked=blocked, geometry=lambda role: {'x': 0, 'y': y, 'width': 1280, 'height': height})
    place = lambda: notices._over_the_panel(ctx, SimpleNamespace(role='page'), [200, 380, 600, 90])
    if top is None:
        with pytest.raises(RecipeBlocked, match='the page does not end at the panel'):
            place()
    else:
        assert place() == [200, top, 600, 90]


@pytest.mark.parametrize('answers, right', [(['ok', 'ok'], True), (['ok', 'no such window'], False), (['', 'ok'], False)])
def test_the_page_covers_the_question_in_full_screen_on_omarchy(answers, right):
    sent = []

    def shell(command):
        sent.append(command)
        return {'stdout': answers[len(sent) - 1] + '\n'}

    def blocked(words):
        raise RecipeBlocked(words)
    ctx = SimpleNamespace(shell=shell, blocked=blocked, geometry=lambda role: {'window_id': '0x5'})
    if not right:
        with pytest.raises(RecipeBlocked, match='did not put the page over the question'):
            notices._cover_full_screen(ctx, SimpleNamespace(role='page'))
        return
    notices._cover_full_screen(ctx, SimpleNamespace(role='page'))
    assert [('focus' in c, 'fullscreen' in c, 'address:0x5' in c) for c in sent] == [(True, False, True), (False, True, True)]


@pytest.mark.parametrize('dark, found', [
    ([(1535, 31, 1914, 129)], [1535, 31, 380, 99]),                     # Omarchy, run 6670
    ([(1535, 31, 1914, 129), (1535, 140, 1914, 238)], None),            # two cards
    ([(0, 0, 1919, 25), (1535, 31, 1914, 129)], None),                  # the bar is there: the page isn't in full screen yet
    ([], None)])
def test_omarchys_card_is_found_on_the_white_page(dark, found):
    from PIL import Image, ImageDraw
    image = Image.new('RGB', (1920, 1080), 'white')
    for box in dark:
        ImageDraw.Draw(image).rectangle(box, fill=(26, 27, 38), outline=(122, 162, 247))
    ImageDraw.Draw(image).text((745, 200), 'the page', fill='black')
    assert notices._card(image) == found


def on_hyprland(*windows, layers=()):
    """What _over_the_middle asks for: the windows from the lowest to the highest, each with its place."""
    rows = [{'id': name, 'title': name, 'rect': list(rect), 'stack': stack, 'minimized': False, 'layer': None} for stack, (name, rect) in enumerate(windows)]
    rows += [{'id': name, 'title': '', 'rect': [0, 0, 1920, 1080], 'stack': 50, 'minimized': False, 'layer': 'overlay'} for name in layers]
    return SimpleNamespace(_layout=lambda: rows, geometry=lambda role: {'window_id': '0x7', 'x': 700, 'y': 400, 'width': 500, 'height': 300})


QUESTION, PAGE = ('0x7', (700, 400, 500, 300)), ('the page', (0, 0, 1920, 1080))


@pytest.mark.parametrize('windows, over', [
    ([QUESTION, PAGE], 'the page'),
    ([PAGE, QUESTION], None),
    ([PAGE, QUESTION, ('beside', (0, 0, 800, 1080))], None)])       # over its edge, but not over its middle
def test_a_question_is_covered_by_the_window_drawn_over_its_middle(windows, over):
    assert notices._over_the_middle(on_hyprland(*windows, layers=['omarchy-notifications']), 'sensitive') == over


def test_a_question_that_hyprland_does_not_show_is_not_in_front():
    assert notices._over_the_middle(on_hyprland(PAGE), 'sensitive') == notices.NOWHERE


def test_a_card_that_omarchy_closed_itself_is_not_waited_for(monkeypatch):
    def closed(ctx, notice):
        raise RecipeBlocked('the banner closed or was replaced before the click')
    monkeypatch.setattr(notices.tray, '_banner_open', closed)
    monkeypatch.setattr(notices.seen, 'screen', lambda ctx: pytest.fail('looked for a card that is gone'))
    with pytest.raises(RecipeBlocked, match='the banner closed'):
        notices._on_the_card(SimpleNamespace(wait=lambda look, *_, **__: look()), {'id': 1})


@pytest.mark.parametrize('moves', [True, False])
def test_the_card_is_closed_also_when_the_pointer_does_not_move(monkeypatch, moves):
    did = []

    def away(ctx):
        did.append('away')
        if not moves:
            raise RecipeBlocked('no input')
    monkeypatch.setattr(notices.tray, '_pointer_away', away)
    ctx = SimpleNamespace(clear_screen=lambda: did.append('cleared'))
    if moves:
        notices._off_the_card(ctx)
    else:
        with pytest.raises(RecipeBlocked):
            notices._off_the_card(ctx)
    assert did == ['away', 'cleared']


def test_the_notification_server_goes_on_by_itself_but_no_other_program_does():
    compile(tray.BURST, 'burst', 'exec')
    names = {}
    exec(tray.BURST[tray.BURST.index('START = '):tray.BURST.index('exec(START)')], names)
    exec(names['START'], names)
    server = subprocess.Popen(['sleep', '60'])
    stopped = lambda: open('/proc/%d/stat' % server.pid).read().rpartition(')')[2].split()[0] == 'T'
    try:
        for same, goes_on in (('1', False), (names['started'](server.pid), True)):
            os.kill(server.pid, signal.SIGSTOP)
            names.update(server=server.pid, same=same)
            exec(re.search(r'later = .*', tray.BURST)[0], names)
            assert 'sleep(8)' in names['later']
            subprocess.run([sys.executable, '-c', names['later'].replace('sleep(8)', 'sleep(0)')], check=True, timeout=20)
            end = time.monotonic() + 5
            while stopped() == goes_on and time.monotonic() < end:
                time.sleep(.05)
            assert stopped() is not goes_on
    finally:
        server.kill()
        server.wait()


def test_a_window_is_found_in_a_scaled_picture():
    window = {'x': 1930, 'y': 20, 'width': 400, 'height': 300}
    assert tray.picture_box(window) == (1930, 20, 2330, 320)
    assert tray.picture_box({**window, 'screen_x': 1920, 'screen_y': 0, 'scale': 1.5}) == (15, 30, 615, 480)


def test_a_refused_upload_says_why():
    names = {'json': json}
    source = tray.BURST[tray.BURST.index('def why('):]
    exec(source[:source.index('print(json')], names)
    call = lambda text: SimpleNamespace(stdout=io.BytesIO(text))
    assert names['why'](call(b'{"error": {"code": "queue_full", "message": "Too many.", "details": {}}}'), 1) == 'queue_full: Too many. {}'
    for text in (b'', b'{"ok": true}', b'{"error": null}'):
        assert names['why'](call(text), -11) == 'ended with -11'


@pytest.mark.parametrize('answer, raises', [
    ('resident upload.files: profile_not_found', None),
    ('resident upload.files: initializing; put.gd had not finished starting 60 s after it was first asked', DriverFailed),
    ('resident upload.files: queue_full', DriverFailed),
    (None, RecipeFailed)])
def test_the_burst_waits_until_put_gd_takes_uploads(answer, raises):
    asked = []

    def call(method, params):
        asked.append((method, params))
        if answer:
            raise DriverFailed(answer)

    def expect(right, words):
        if not right:
            raise RecipeFailed(words)
    ctx = SimpleNamespace(call=call, expect=expect)
    if raises:
        with pytest.raises(raises):
            tray._uploads_are_taken(ctx, '/f')
    else:
        tray._uploads_are_taken(ctx, '/f')
    assert asked == [('upload.files', {'paths': ['/f'], 'profileId': 'no-such-destination'})]


def test_the_check_asks_before_the_twelve_uploads(monkeypatch):
    """The question comes after the settings are changed and before the server refuses and the burst starts."""
    did = []

    class Asked(Exception):
        pass

    def ask(ctx, path):
        did.append(path)
        raise Asked
    monkeypatch.setattr(tray, '_begin', lambda ctx: None)
    monkeypatch.setattr(tray, '_patch', lambda ctx, what: did.append('settings'))
    monkeypatch.setattr(tray, '_shell', lambda ctx, command: did.append('burst' if 'python3' in command else 'files'))
    monkeypatch.setattr(tray, '_uploads_are_taken', ask)
    server = SimpleNamespace(profile_id='p', control=lambda **what: did.append(what))
    ctx = SimpleNamespace(placement='guest', target=SimpleNamespace(root='/r', socket='/s'), fixture=lambda name: server,
                          _fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda *a, **k: None)))
    with pytest.raises(Asked):
        getattr(tray.in_flight_limit, '__wrapped__', tray.in_flight_limit)(ctx)
    assert did == ['settings', 'files', '/r/files/refused-01.txt']
