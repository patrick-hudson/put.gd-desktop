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
