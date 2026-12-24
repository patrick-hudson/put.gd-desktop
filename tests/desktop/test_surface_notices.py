"""Where the checks of the notifications select the text on the test's page."""
from types import SimpleNamespace

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.surface_driver.api import RecipeBlocked
from tools.lab.surface_driver.recipes import notices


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
