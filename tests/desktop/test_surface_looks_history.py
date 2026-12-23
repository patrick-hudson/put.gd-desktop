"""Checks that looked at the wrong thing on one desktop: where they look now (History, 2026-12-23)."""
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import history, history_view, shell_menus  # noqa: E402


class PagesOfHistory(unittest.TestCase):
    def test_mint_has_exactly_one_label_with_these_words(self):
        # Mint's Qt 6.4 passes no ids on (#3184).
        for ids, found, right in ((False, 1, True), (False, 0, False), (False, 2, False), (None, 1, True), (None, 0, False)):
            ctx = SimpleNamespace(profile={'at_spi': {} if ids is None else {'object_names': ids}})
            rows = lambda _ctx, **query: [{'name': 'Items 1–50 of 60 '}] * found if query == ({'objectName': 'historyPagePosition'} if ids is None else {'name': 'Items 1–50 of 60'}) else []
            with mock.patch.object(history, '_nodes', rows):
                self.assertEqual(history._page_says(ctx, 'Items 1–50 of 60'), right)


class TiledHistory(unittest.TestCase):
    def test_width_and_height_are_waited_for(self):
        sizes = iter([(1440, 700), (1440, 880)])
        ctx = SimpleNamespace(geometry=lambda _role: dict(zip(('width', 'height'), sizes_now), window_id='0x1'), wait=lambda look, _words: self.assertEqual([step(look) for _ in range(2)], [False, True]))
        sizes_now = (900, 900)

        def step(look):
            nonlocal sizes_now
            sizes_now = next(sizes)
            return look()
        with mock.patch.object(shell_menus.editor, '_hyprland') as told:
            shell_menus._as_wide_as(ctx, 1440, 880)
        self.assertIn('1440 880', told.call_args.args[2])


class RowOfTheHiddenGallery(unittest.TestCase):
    def test_the_row_inside_the_list_is_the_one(self):
        # Mint, 2026-12-23: [list], [its row], [the same item of the gallery that isn't shown].
        shown = [{'name': 'one', 'rect': [255, 172, 976, 102]}, {'name': 'one', 'rect': [239, 172, 128, 107]}]

        def wait(look, words, timeout=0):
            if not look():
                raise RecipeFailed(words)
        ctx = SimpleNamespace(geometry=lambda role: {'pid': 7}, wait=wait, note=mock.Mock(), blocked=mock.Mock(side_effect=RecipeBlocked('not one row')),
                              accessible=lambda query: [{'name': 'list', 'rect': [255, 172, 976, 761]}] if 'role' not in query else shown)
        self.assertEqual(history._searched_row_node(ctx), shown[0])
        for other in ({'name': 'two', 'rect': [239, 172, 128, 107]}, {'name': 'one', 'rect': [255, 274, 976, 102]}):
            shown[1] = other
            self.assertRaises(RecipeBlocked, history._searched_row_node, ctx)


class Places(unittest.TestCase):
    def test_mint_finds_the_details_button_by_what_it_says(self):
        for desktop, asked in (('mint-cinnamon-x11', 'text:Show details'), ('kubuntu-kde-wayland', 'historyDetailsToggle')):
            ctx = mock.Mock(environment={'desktop': desktop}, geometry=lambda window: {'pid': 5})
            ctx.accessible.return_value = [{'name': 'Show details'}, {'name': 'Hidden details of a file'}]
            history_view._toggle_details(ctx)
            ctx.click.assert_called_once_with(asked, window='history')


if __name__ == '__main__':
    unittest.main()
