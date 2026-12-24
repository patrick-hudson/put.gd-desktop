"""Where the checks of the notifications select the text on the test's page."""
from types import SimpleNamespace

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.surface_driver.api import RecipeFailed
from tools.lab.surface_driver.recipes import notices


@pytest.mark.parametrize('server, y, height, top', [
    ('cinnamon', 0, 760, 340),          # Mint: the panel is at the bottom
    ('cinnamon', 40, 760, 380),         # and moved to the top
    ('cinnamon', 0, 400, None),         # not maximized at all
    ('gnome-shell', 0, 760, 380)])      # the page says it right there
def test_the_selection_lies_over_the_text_wherever_the_panel_is(monkeypatch, server, y, height, top):
    def expect(condition, words):
        if not condition:
            raise RecipeFailed(words)
    monkeypatch.setattr(notices.seen, 'screen', lambda ctx: SimpleNamespace(width=1280, height=800))
    ctx = SimpleNamespace(profile={'notification_server': server}, expect=expect, geometry=lambda role: {'x': 0, 'y': y, 'width': 1280, 'height': height})
    place = lambda: notices._over_the_panel(ctx, SimpleNamespace(role='page'), [200, 380, 600, 90])
    if top is None:
        with pytest.raises(RecipeFailed, match='the page ends at the panel'):
            place()
    else:
        assert place() == [200, top, 600, 90]
