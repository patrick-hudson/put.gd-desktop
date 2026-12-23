"""Checks that looked at the wrong thing on one desktop: where they look now (History, 2026-12-23)."""
import os
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver import probe  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import albums, history, history_view, shell_menus  # noqa: E402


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

    def test_it_is_clicked_where_it_was_found(self):
        # Its name alone fits the gallery's item too, so nothing may look for it a second time.
        row = {'name': 'one', 'rect': [255, 172, 976, 102]}
        for how, clicked in (({}, mock.call.click_at(743, 223, button='left', head=0)), ({'button': 'right'}, mock.call.click_at(743, 223, button='right', head=0)),
                             ({'double': True}, mock.call.double_click_at(743, 223, head=0))):
            ctx = mock.Mock(profile={'session': 'x11'})
            with (mock.patch.object(history, '_searched_row_node', return_value=row),
                  mock.patch.object(history, '_wait_window', return_value={'x': 0, 'y': 0, 'width': 1280, 'height': 960})):
                history._searched_row(ctx, **how)
            self.assertEqual(ctx.mock_calls, [mock.call.focus('history', raise_window=False), clicked])


class TheFileDialogOfTheBackdrop(unittest.TestCase):
    def test_the_settings_window_does_not_count_as_the_dialog(self):
        settings, dialog = ({'name': name, 'role': role} for name, role in (('put.gd', 'frame'), ('Choose a backdrop picture — put.gd', 'dialog')))

        def x11(query):     # as xdotool does it: only the title counts
            return [w for w in there if probe.re.search(query.get('title', '.*'), w['name'])]
        for session in ('x11', 'wayland'):
            for there, gone in (([settings, dialog], False), ([settings], True)):
                ctx = SimpleNamespace(windows=lambda query: probe.windows({'owned': True, **query}), wait=lambda look, words, timeout: self.assertEqual(look(), gone))
                with (mock.patch.dict(os.environ, XDG_SESSION_TYPE=session), mock.patch.object(probe, 'x11_windows', x11),
                      mock.patch.object(probe, 'accessible', lambda query, toplevel, title: there)):
                    albums.gone(ctx, 'backdropFile', 'the file dialog to close')


class TheEditorOfAScrollingCapture(unittest.TestCase):
    def test_the_word_editing_without_a_window_is_not_enough(self):
        looks = {}
        ctx = mock.Mock(red=False, profile={'session': 'x11', 'window_titles': {'editor': '^Edit '}})
        ctx.wait = lambda look, words, timeout=0: look() or self.fail(words)
        with (mock.patch.multiple(shell_menus, **dict.fromkeys(('_still', '_entry', '_drag_and_stop', '_close_editor', '_command_control', 'input_release', 'qcodes'), mock.MagicMock()),
                                  _settle=lambda ctx, made: {'state': 'cancelled'}, _state=lambda ctx, made: 'editing'),
              mock.patch.object(shell_menus.in_turn, 'end'),
              mock.patch.object(shell_menus.in_turn, 'look', lambda ctx, breaks, seen, repair, **told: looks.__setitem__(told['kept'], seen))):
            shell_menus.scroll_entries(ctx)
            ctx.windows.return_value = [{'name': 'Edit image'}]
            looks['editor']()
            ctx.windows.return_value = []
            self.assertRaises(AssertionError, looks['editor'])


class WhatInspectSays(unittest.TestCase):
    def test_a_made_up_memory_value_is_not_taken_for_a_moving_one(self):
        own = {'memory': {'inUse': 1, 'allocatorReclamationSupported': True}, **{str(n): n for n in range(30)}}
        for made_up, right in (({}, True), ({'inUse': 2}, True), ({'inUse': 1, 'free': 9}, False)):
            told = {**own, 'memory': {**own['memory'], **made_up}}
            ctx = mock.Mock(call=lambda method, *more: {'state': 'ready'} if method == 'ui.viewState' else own,
                            mcp=lambda tool: {'capabilities': own, 'diagnostics': told, 'configuration': own} if tool == 'inspect' else {'state': 'ready'})
            ctx.expect = lambda holds, words: holds or self.fail(words)
            with mock.patch.object(history, '_frame'), mock.patch.object(history, '_selected_page', return_value=True):
                if right:
                    history.mcp_inspect(ctx)
                else:
                    self.assertRaisesRegex(AssertionError, 'different: memory.free', history.mcp_inspect, ctx)


class Places(unittest.TestCase):
    def test_mint_finds_the_details_button_by_what_it_says(self):
        for desktop, asked in (('mint-cinnamon-x11', 'text:Show details'), ('kubuntu-kde-wayland', 'historyDetailsToggle')):
            ctx = mock.Mock(environment={'desktop': desktop}, geometry=lambda window: {'pid': 5})
            ctx.accessible.return_value = [{'name': 'Show details'}, {'name': 'Hidden details of a file'}]
            history_view._toggle_details(ctx)
            ctx.click.assert_called_once_with(asked, window='history')


if __name__ == '__main__':
    unittest.main()
