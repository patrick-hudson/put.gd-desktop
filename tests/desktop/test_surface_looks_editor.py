"""Checks that looked at the wrong thing on one desktop: where they look now (the editor and text, 2026-12-23)."""
import json
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import editor, text  # noqa: E402


class MinimisedEditorOnGnome(unittest.TestCase):
    def test_it_comes_back_through_the_desktop_where_put_gd_may_not_raise_it(self):
        for kind, reason, goes_on in (('gnome-lab-witness', 'activation_refused', True), ('kwin-script', 'activation_refused', False), ('gnome-lab-witness', 'other', False)):
            sizes, before = iter([{'width': 9}, {'width': 5}, {'states': {'minimized': True}}]), {'width': 5, 'window_id': 7}

            def expect(right, words):
                if not right:
                    raise RecipeFailed(words)
            ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, click=mock.Mock(), geometry=lambda role: next(sizes), expect=expect, note=mock.Mock(), _guard=mock.Mock(),
                                  wait=lambda look, words: expect(look(), words), call=lambda *_: {'raised': False, 'reason': reason})
            with mock.patch.multiple(editor, _each=lambda ctx, act, look: (act(), look()), _inspect=lambda ctx, op: {'phase': 'editing'}, _mapped_window=mock.DEFAULT) as found:
                if goes_on:
                    editor._resized_and_back(ctx, 'op', before)
                    ctx._guard.assert_called_once_with(window='editor', geometry=before, raise_window=True)
                else:
                    self.assertRaises((RecipeBlocked, RecipeFailed), editor._resized_and_back, ctx, 'op', before)
                self.assertEqual(found['_mapped_window'].called, goes_on)


class InFrontByItself(unittest.TestCase):
    def test_only_the_desktop_brings_the_editor_to_the_front(self):
        # In the Fedora guest and on Budgie the driver raised it for this question (2026-12-23).
        covered, notes = "input target 'editor' is obscured by 'another window' (window 1)", []

        def look(answers):
            answers = iter(answers)

            def focus(role, looks_only=False):
                self.assertTrue(role == 'editor' and looks_only)
                answer = next(answers)
                if isinstance(answer, Exception):
                    raise answer
                return answer

            def wait(ready, words, timeout):
                if not any(ready() for _ in range(2)):
                    raise RecipeFailed(words)
            editor.in_front_by_itself(SimpleNamespace(focus=focus, wait=wait, note=notes.append, covered=lambda error: 'no distinctive pixels' in str(error)), 'it is there')
        look([DriverFailed(covered), {'ok': True}])
        look([RecipeBlocked('the window has no distinctive pixels'), {'ok': True}])
        self.assertEqual(notes, [])
        with self.assertRaisesRegex(RecipeFailed, 'it is there'):
            look([DriverFailed(covered)] * 2)
        self.assertEqual(notes, [covered])
        with self.assertRaisesRegex(RecipeBlocked, 'no answer'):
            look([RecipeBlocked('no answer')])


class EdgeOfTheEditor(unittest.TestCase):
    def test_plasma_is_given_the_side_where_only_the_width_changes(self):
        # Aurora: the corner lay below Plasma's bar.
        for desktop, height, start in (('aurora-kde-wayland', 900, (1298, 550)), ('aurora-kde-wayland', 700, (1295, 995)), ('fedora-gnome-wayland', 900, (1295, 995))):
            box, dragged = {'x': 100, 'y': 100, 'width': 1200, 'height': 900}, []

            def drag(begin, end):
                dragged.append((begin, end))
                box.update(width=800, height=height)
            ctx = SimpleNamespace(desktop=desktop, profile={}, geometry=lambda _role: dict(box), drag=drag, wait=lambda look, *_, **__: self.assertTrue(look()), expect=mock.Mock(), note=mock.Mock())
            editor._resize(ctx, 800, height)
            self.assertEqual(dragged[0][0], start)
            self.assertEqual(dragged[0][1][0] - start[0], -400)

    def test_a_first_pull_that_fell_short_is_corrected_by_the_same_side(self):
        box, dragged = {'x': 100, 'y': 100, 'width': 1200, 'height': 900}, []

        def drag(begin, end):
            dragged.append((begin, end))
            box['width'] = 900 if len(dragged) == 1 else 800

        def wait(look, *_, **__):
            if not look():
                raise RecipeFailed('not that size')
        ctx = SimpleNamespace(desktop='aurora-kde-wayland', profile={}, geometry=lambda _role: dict(box), drag=drag, wait=wait, note=mock.Mock())
        editor._resize(ctx, 800, 900)
        self.assertEqual(dragged, [((1298, 550), (898, 550)), ((998, 550), (898, 550))])


class PageAndPanel(unittest.TestCase):
    def test_gnomes_panel_shows_beside_a_page_that_is_no_longer_full_screen(self):
        page, paste = mock.Mock(), mock.Mock()
        page.beside_panel.return_value = [700, 220, 160, 60]
        ctx = SimpleNamespace(profile={'compositor': {'kind': 'gnome-lab-witness'}, 'session': 'wayland'}, text=SimpleNamespace(page=page))
        self.assertEqual(text.tray_reachable(ctx, [690, 200, 160, 60], paste), [700, 220, 160, 60])
        paste.up.assert_not_called()

    def test_on_hyprland_the_content_beside_the_other_window_has_to_look_as_before(self):
        from PIL import Image
        for same, full in ((True, False), (True, True), (False, False)):
            before, after = Image.new('RGB', (1920, 1080), 'white'), Image.new('RGB', (1920, 1080), 'white')
            before.paste((200, 0, 0), (690, 200, 850, 260))
            after.paste((200, 0, 0) if same else (0, 0, 0), (300, 230, 460, 290))
            page, paste = mock.Mock(role='proof-page'), mock.Mock(role='proof-paste')
            page.now.return_value = [300, 230, 160, 60]
            ctx = SimpleNamespace(profile={'compositor': {'kind': 'hyprctl'}, 'session': 'wayland'}, text=SimpleNamespace(page=page), focus=mock.Mock(),
                                  target=mock.Mock(), blocked=mock.Mock(side_effect=RecipeFailed('blocked')), click_drawn=mock.Mock(),
                                  geometry=lambda role: {'proof-paste': {'window_id': '0x5', 'x': 8, 'y': 28, 'width': 948, 'height': 1044},
                                                         'proof-page': {'window_id': '0x6', 'x': 964, 'y': 28, 'width': 948, 'height': 1044}}[role], shell=mock.Mock(side_effect=lambda command: {
                                      'stdout': json.dumps([{'address': '0x5', 'fullscreen': 2 * full}, {'address': '0x6', 'fullscreen': 2}]) if 'clients' in command else 'ok'}))
            # Before the first picture the pointer goes away: NixOS draws it, and it reached into the compared area (2026-12-23).
            pointed = before.copy()
            pointed.paste((20, 200, 230), (770, 150, 795, 182))
            ctx.target.capture_image.side_effect = [pointed, before, after]
            if same:
                self.assertEqual(text.tray_reachable(ctx, [690, 200, 160, 60], paste), [300, 230, 160, 60])
            else:
                self.assertRaises(RecipeFailed, text.tray_reachable, ctx, [690, 200, 160, 60], paste)
            # At last it goes over the right one of the two windows, so that it changes no border while the tray menu is open (Omarchy, 2026-12-23).
            self.assertEqual([call.args[:2] for call in ctx.click_drawn.call_args_list], [(960, 1020), (1438, 1012)][:1 + same])
            self.assertEqual({call.kwargs['button'] for call in ctx.click_drawn.call_args_list}, {None})
            asked = [call.args[0] for call in ctx.shell.call_args_list if 'dispatch' in call.args[0]]
            self.assertEqual(len(asked), int(full))     # Omarchy gives the new window the full screen
            self.assertTrue(all('address:0x5' in command and 'unset' in command for command in asked))
            ctx.focus.assert_called_once_with('proof-paste', raise_window=True)

    def test_put_gds_window_does_not_stay_behind_the_page(self):
        def opened(full, kind='hyprctl'):
            places, asked = iter([(0, 0), (8, 28), (964, 28), (964, 28), (964, 28)]), []

            def geometry(role):
                if role == 'proof-page':
                    return {'window_id': '0x6'}
                x, y = next(places)
                return {'window_id': '0x7', 'x': x, 'y': y, 'width': 948, 'height': 1044, 'measured': object()}

            def wait(ready, words, timeout=10, interval=.2):
                for _ in range(5):
                    if ready():
                        return
                self.fail(words)

            def shell(command):
                asked.append(command)
                return {'stdout': json.dumps([{'address': '0x7', 'fullscreen': 0}, {'address': '0x6', 'fullscreen': 2 * full}]) if 'clients' in command else 'ok'}
            ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, text=SimpleNamespace(page=SimpleNamespace(role='proof-page')),
                                  view=lambda *_: asked.append('shown'), geometry=geometry, wait=wait, shell=shell)
            with mock.patch.multiple(text.history, _click_history_node=lambda *_: asked.append('clicked'), _wait_window=lambda *_: None):
                text.open_by(ctx, None, 'window')
            return [('unset' if 'address:0x6' in one and 'unset' in one else 'windows') if 'hyprctl' in one else one for one in asked], next(places)
        self.assertEqual(opened(True), (['shown', 'windows', 'unset', 'clicked'], (964, 28)))      # not clicked while it still moves
        self.assertEqual(opened(False)[0], ['shown', 'windows', 'clicked'])
        self.assertEqual(opened(True, 'kwin')[0], ['shown', 'clicked'])

    def test_the_selection_goes_around_the_page_as_it_lies_now(self):
        page, ctx = mock.Mock(), mock.Mock()
        page.now.return_value = [300, 230, 160, 60]
        with mock.patch.object(text.selectors, '_focus_selector'):
            text.select(ctx, [690, 200, 160, 60], page)
            text.select(ctx, [690, 200, 160, 60])
        edge = text.EDGE
        self.assertEqual([call.args for call in ctx.drag.call_args_list], [((x - edge, y - edge), (x + 160 + edge, y + 60 + edge)) for x, y in ((300, 230), (690, 200))])

    def test_the_click_on_the_page_waits_once_for_the_paste_window_to_get_its_place(self):
        for words, tries in (("input target 'proof-page' is obscured by 'putgd paste target' (window 7)", 2), ("input target 'proof-page' is obscured by 'Firefox'", 1)):
            clicks = mock.Mock(side_effect=DriverFailed(words))
            ctx = SimpleNamespace(profile={'session': 'wayland'}, focus=mock.Mock(), click_at=clicks)
            with mock.patch.object(text.time, 'sleep'):
                self.assertRaises(DriverFailed, text.click_page, ctx, SimpleNamespace(role='proof-page'), [100, 200, 50, 20])
            self.assertEqual(clicks.call_count, tries)


class Labels(unittest.TestCase):
    def run_label(self, physical, results):
        """RESULTS: the word that arrives each time, and whether its label is still open."""
        typed, state = iter(results), {'text': '', 'open': True}
        def keys(chord):
            if chord == 'Return':
                state['text'], state['open'] = next(typed)
            elif chord == 'Ctrl+Z':
                state['text'] = ''
        def wait(look, what, timeout=None):
            if not look():
                raise RecipeFailed('Expected: ' + what)
        ctx = SimpleNamespace(target=SimpleNamespace(physical=physical), type_text=mock.Mock(), keys=mock.Mock(side_effect=keys), wait=wait, note=mock.Mock(),
                              click=mock.Mock(side_effect=lambda *_, **__: state.update(open=True)))
        seen = lambda *_: {'shapes': [{'text': state['text']}] if state['text'] and not state['open'] else [], 'view': {'editingText': state['open']}}
        with mock.patch.object(editor, '_inspect', side_effect=seen):
            editor._type_label(ctx, {})
        return ctx

    def test_a_key_that_the_connection_repeats_is_typed_again(self):
        self.assertEqual(self.run_label(True, [('placedd', True), ('placedd', False), ('placed', False)]).type_text.call_count, 3)

    def test_a_guest_gets_one_try_and_a_wrong_word_stays_wrong(self):
        with self.assertRaises(RecipeFailed):
            self.run_label(False, [('placedd', False)])
        with self.assertRaises(RecipeFailed):
            self.run_label(True, [('placedd', False)] * 3)


if __name__ == '__main__':
    unittest.main()
