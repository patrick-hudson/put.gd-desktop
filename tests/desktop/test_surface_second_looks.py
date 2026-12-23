"""Checks that looked at the wrong thing on one desktop: where they look now (2026-12-23)."""
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.request
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver import browser, probe  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.context import DriverContext  # noqa: E402
from tools.lab.surface_driver.fixtures.base import Scope  # noqa: E402
from tools.lab.surface_driver.fixtures.s3_server import Server  # noqa: E402
from tools.lab.surface_driver.recipes import about_website, destinations, dialogs, editor, history, history_view, keyring, monitors, review, scroll, selectors, settings, settings_effects, settings_input, settings_pages, settings_updates, shell_menus, shell_window, text, tray  # noqa: E402


class Wallets(unittest.TestCase):
    def test_debians_plasma_uses_gnomes_keyring(self):
        for provider, kwallet in (('gnome-keyring-d', False), ('ksecretd', True), ('kwalletd6', True), (None, True)):
            scope, ctx = mock.Mock(), SimpleNamespace(environment={'desktop': 'debian-kde-wayland'})
            scope.json.return_value = {'provider': provider}
            self.assertEqual([keyring._plasma(ctx, scope) for _ in range(2)], [kwallet] * 2, provider)
            scope.json.assert_called_once()     # it does not change during a check


class Submenu(unittest.TestCase):
    def test_a_row_right_behind_the_end_of_the_menus_own_row_is_found(self):
        # Debian's Plasma: "Capture r|Capture window" was read as one row.
        far = [{'text': 'Capture r Capture window', 'rect': [1604, 730, 168, 16]}]
        near = [{'text': 'Capture r', 'rect': [1604, 730, 55, 12]}, {'text': 'Capture window', 'rect': [1672, 734, 99, 14]}]
        menu = SimpleNamespace(box=lambda: (1590, 668, 1920, 1036), _lines=lambda gap=24: (None, near if gap < 13 else far))
        ctx = SimpleNamespace(profile={'tray': {}}, _tray_drawn=menu, note=mock.Mock())
        with mock.patch.object(tray, '_menu_activity', return_value={'rows': [{'label': 'Other captures', 'children': [{'label': 'Capture window', 'enabled': True}]}]}):
            self.assertEqual([(row['rect'], row['enabled']) for row in tray._rows_by_pixels(ctx, 'Capture window')], [([1672, 734, 99, 14], True)])
            self.assertEqual(tray._rows_by_pixels(ctx, 'Capture monitor'), [])


class MenuBesideAMovingPicture(unittest.TestCase):
    def test_only_the_menu_has_to_stand_still_and_only_it_is_read(self):
        # Kubuntu, while a picture that moves is recorded: the menu was on the screen, and the check waited for the picture to stop.
        from PIL import Image, ImageDraw
        turn, read = [0], []

        def screen(_head):
            image = Image.new('RGB', (400, 300), (145, 0, 145))
            draw = ImageDraw.Draw(image)
            turn[0] += 1
            draw.rectangle((20 + turn[0] % 5 * 8, 40, 120, 140), fill=(0, 200, 0))
            if turn[0] > 1:
                draw.rectangle((280, 100, 380, 280), fill=(140, 140, 140))
                draw.text((290, 120), 'Open put.gd', fill=(10, 10, 10))
            return image

        def wait(look, words, timeout=0):
            for _ in range(3):
                if value := look():
                    return value
            raise RecipeFailed(words)
        ctx = SimpleNamespace(target=SimpleNamespace(capture_image=screen), wait=wait)
        with mock.patch.object(tray, '_ocr', lambda ctx, page, *_: read.append(page.size) or [{'text': 'Open put.gd', 'rect': [10, 20, 60, 10]}]), \
                mock.patch.object(monitors.time, 'sleep'):
            menu = tray._drawn_beside_the_tree(ctx)
            lines = menu._lines()[1]
            self.assertEqual((read[0][0] <= 108, lines[0]['rect'][0] >= 280), (True, True), (read, lines))
            menu.alone = False
            with self.assertRaisesRegex(RecipeFailed, 'the menu is drawn'):
                menu._lines()


class TitleWithTheApplicationsName(unittest.TestCase):
    def test_dolphin_on_debian(self):
        window = dict(pid=7, title='pictures — Dolphin', frame=[579, 228, 762, 579], content=[580, 257, 760, 550], id='w', type=0)
        for changed, right in (({}, True), ({'pid': 8}, False), ({'content': [580, 257, 700, 550]}, False), ({'title': 'pictures of a cat'}, False), ({'content': None}, False)):
            placement = probe.WaylandPlacement({})
            placement._windows = [{**window, **changed}]
            with mock.patch.object(probe, 'owned', return_value=False), mock.patch.object(placement, 'MAP_SETTLE', 0):
                if right:
                    self.assertEqual(placement.toplevel(7, 'pictures', [0, 0, 760, 550])['dx'], 580)
                else:
                    with self.assertRaisesRegex(RuntimeError, '0 matches'):
                        placement.toplevel(7, 'pictures', [0, 0, 760, 550])


class QuestionThatIsStillOpening(unittest.TestCase):
    def test_the_click_waits_for_it(self):
        # Mint: the second question was asked for and clicked at once, and had no window yet.
        geometry, clicked = mock.Mock(side_effect=[RecipeBlocked('0 matches'), {'x': 1}]), []

        def wait(look, words):
            return look() or look()
        ctx = SimpleNamespace(profile={}, geometry=geometry, wait=wait, click=lambda control, window: clicked.append((geometry.call_count, window)))
        destinations._click(ctx, 'confirmDiscard', window='confirmDestinationReload')
        self.assertEqual(clicked, [(2, 'confirmDestinationReload')])

    def test_a_menu_has_no_window_to_wait_for(self):
        # Mint and Kubuntu, 2026-12-23: the open menu of a destination was waited for as if it were a question.
        ctx = SimpleNamespace(profile={'windows': {'destinationActionsMenu': {'owner': 'destinations', 'popup': True}}}, click=mock.Mock(), wait=mock.Mock(side_effect=AssertionError))
        destinations._click(ctx, 'text:Rename destination', window='destinationActionsMenu')
        ctx.click.assert_called_once_with('text:Rename destination', window='destinationActionsMenu')


class ShownSecretField(unittest.TestCase):
    def test_after_show_it_is_an_ordinary_field(self):
        # Mint, 2026-12-23: the names of the fields aren't told there, so it is looked for by its words and role.
        for control, there, found in (('secret', 'text', True), ('secret', 'password text', True), ('secret', 'label', False), ('other', 'text', False)):
            rows = lambda query: [{'role': there}] if query.get('role') == there and query.get('name') == 'Secret key' else []
            ctx = SimpleNamespace(profile={'live_controls': {'secret': {'name': 'Secret key', 'role': 'password text'}, 'other': {'name': 'Secret key', 'role': 'check box'}}},
                                  accessible=rows, blocked=mock.Mock(side_effect=RecipeBlocked('not found')))
            if found:
                self.assertEqual(destinations._accessible(ctx, control), {'role': there})
            else:
                self.assertRaises(RecipeBlocked, destinations._accessible, ctx, control)


class NothingOpensLinks(unittest.TestCase):
    def test_put_gd_itself_is_still_found(self):
        # Aurora: the AppImage is started by a program in the home folder of the guest, which the changed PATH left out.
        for ours in ('/home/a user/lab/bin/putgd-launcher', '/usr/bin/putgd', ''):
            scope = mock.Mock(root='/r')
            ctx = SimpleNamespace(_fixture_manager=SimpleNamespace(scope=scope), target=SimpleNamespace(app_executable='putgd'), wait=mock.Mock(), expect=mock.Mock(),
                                  shell=lambda *_, **__: {'returncode': 0, 'stdout': ours + '\n'}, blocked=mock.Mock(side_effect=RecipeBlocked('not found')))
            with mock.patch.object(about_website, '_script', return_value='7') as script, mock.patch.object(about_website, 'settings'):
                if not ours:
                    self.assertRaises(RecipeBlocked, about_website._nothing_opens_links, ctx)
                    continue
                about_website._nothing_opens_links(ctx)
            script.assert_any_call(ctx, about_website.NO_OPENER, '/r/programs', ours)
            scope.restart.assert_called_once_with({'PATH': '/r/programs'})

    def test_the_folder_has_put_gd_but_nothing_that_opens_links(self):
        with tempfile.TemporaryDirectory() as root:
            for number, ours in enumerate(('/elsewhere/putgd-launcher', '/usr/bin/sh')):
                folder = Path(root, str(number))
                subprocess.run([sys.executable, '-c', about_website.NO_OPENER, str(folder), ours], check=True)
                self.assertEqual((os.readlink(folder / Path(ours).name), (folder / 'gio').is_symlink(), (folder / 'xdg-open').is_symlink()), (ours, False, False))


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


class WindowsByName(unittest.TestCase):
    def test_x11_leaves_out_the_windows_of_another_name(self):
        # Mint: every window of put.gd's was given, so "Delete remote file?" was found twice (#3185).
        there = [{'name': 'put.gd'}, {'name': 'About put.gd'}, {'name': 'Create diagnostics package — put.gd'}]
        with mock.patch.dict(os.environ, XDG_SESSION_TYPE='x11'), mock.patch.object(probe, 'x11_windows', return_value=there):
            for query, names in (({'name': 'About*'}, ['About put.gd']), ({'name': 'Create diagnostics package'}, [there[2]['name']]), ({'name': 'Delete*'}, []),
                                 ({'title': '.*'}, [w['name'] for w in there])):
                self.assertEqual([w['name'] for w in probe.windows(query)], names)


class PagesOfHistory(unittest.TestCase):
    def test_mint_has_exactly_one_label_with_these_words(self):
        # Mint's Qt 6.4 passes no ids on (#3184).
        for ids, found, right in ((False, 1, True), (False, 0, False), (False, 2, False), (None, 1, True), (None, 0, False)):
            ctx = SimpleNamespace(profile={'at_spi': {} if ids is None else {'object_names': ids}})
            rows = lambda _ctx, **query: [{'name': 'Items 1–50 of 60 '}] * found if query == ({'objectName': 'historyPagePosition'} if ids is None else {'name': 'Items 1–50 of 60'}) else []
            with mock.patch.object(history, '_nodes', rows):
                self.assertEqual(history._page_says(ctx, 'Items 1–50 of 60'), right)


class QuestionOfTheReview(unittest.TestCase):
    def test_only_a_profile_that_names_the_window_changes_where_it_is_looked_for(self):
        profiles = ROOT / 'tools/lab/surface_driver/profiles'
        from tools.lab.surface_driver.profiles import load_profile
        for path in sorted(p for p in profiles.glob('*.json') if json.loads(p.read_text()).get('desktop') == p.stem):
            with self.subTest(path.stem):
                self.assertEqual(review._question(SimpleNamespace(profile=load_profile(path.stem))), 'reviewDiscard' if path.stem == 'mint-cinnamon-x11' else 'confirmAction')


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


class ReviewComesBack(unittest.TestCase):
    def test_a_window_that_is_off_the_screen_for_a_moment_is_looked_for_again_on_x11(self):
        gone = RecipeBlocked('geometry: RuntimeError: live window match is missing or ambiguous (0 matches); the app shows: …')
        for session, passes in (('x11', True), ('wayland', False)):
            said = {'review': [gone]}

            def focus(role, **_):
                if said.get(role):
                    raise said[role].pop()

            def wait(look, *_, **__):
                self.assertTrue(look() or look())
            ctx = mock.Mock(profile={'session': session, 'window_titles': {'review': 'Review'}}, focus=focus, wait=wait)
            ctx.fixture.return_value.inspect.return_value = {'state': 'reviewing'}
            with mock.patch.multiple(tray, _recent=lambda _ctx: [], _frame=mock.DEFAULT):
                if passes:
                    tray._record_toggle(ctx)
                else:
                    self.assertRaises(RecipeBlocked, tray._record_toggle, ctx)


class FirefoxEntry(unittest.TestCase):
    def test_it_is_told_which_window_may_come_to_the_front(self):
        # Without this line GLib keeps the token for itself, and a hidden Firefox stays hidden (Fedora and Kubuntu, 2026-12-23).
        self.assertIn('StartupNotify=true', (ROOT / 'tools/lab/surface_driver/browser.py').read_text())


class FirefoxInATile(unittest.TestCase):
    def test_only_the_right_page_on_hyprland_is_given_the_whole_screen(self):
        from tools.lab.surface_driver import browser
        right = dict(named=True, media=True, hostOK=True, status=200, content=True, complete=True, focused=True, fullscreen=False, blank=False,
                     networkError=False, certificateError=False)
        for desktop, change, asked in (('Hyprland', {}, True), ('KDE', {}, False), ('Hyprland', {'blank': True}, False), ('Hyprland', {'named': False}, False),
                                       ('Hyprland', {'fullscreen': True}, False)):
            client = mock.Mock(broken=False)
            client.call.side_effect = lambda what, *_: ['one'] if what.endswith('GetWindowHandles') else None
            client.script.return_value = {'matched': False, 'diagnostic': {**right, **change}}
            with mock.patch.dict(os.environ, XDG_CURRENT_DESKTOP=desktop):
                self.assertIn('pending', browser._observe(client, {}))
            self.assertEqual(mock.call('WebDriver:FullscreenWindow') in client.call.mock_calls, asked)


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


class CommandsOfTheUser(unittest.TestCase):
    def test_they_run_outside_the_checks_own_folders_and_say_what_went_wrong(self):
        names = {'os': os, 'subprocess': subprocess}
        code = keyring.WALLET[keyring.WALLET.index('def as_user'):keyring.WALLET.index('def login')]
        exec(code, names)
        private = {'XDG_CONFIG_HOME': '/check/config', 'XDG_RUNTIME_DIR': '/check/runtime', 'PIPEWIRE_RUNTIME_DIR': '/run/user/1000'}
        with mock.patch.dict(os.environ, private):
            names['as_user']('sh', '-c', 'test "$XDG_RUNTIME_DIR$XDG_CONFIG_HOME" = /run/user/1000')
            with self.assertRaisesRegex(SystemExit, 'sh ended with 3: no way'):
                names['as_user']('sh', '-c', 'echo no way >&2; exit 3')


class CancelInGnomesDialog(unittest.TestCase):
    def cancelled(self, chooser, clicks, cancels=9, told=(300, 40, 34, 34)):
        """What was clicked in a dialog that closes at click number CLICKS, or never. It has a Cancel for the first CANCELS of them."""
        done, chosen = [], {'archive': {'root': '/before'}}

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)

        def call(name, what):
            if what['action'] == 'open':
                done.clear()
            return {'open': len(done) < clicks, 'last': {'status': 'cancelled'}}
        ctx = SimpleNamespace(profile={'dialogs': {'backends': {'portal': {'chooser': chooser}}}, 'session': 'wayland'}, view=mock.Mock(), call=call, shell=mock.Mock(), note=mock.Mock(),
                              geometry=lambda window: {'x': 100, 'y': 40, 'width': 800, 'height': 500}, focus=mock.Mock(),
                              click_at=lambda x, y, head=0: done.append((x, y)),
                              expect=expect, wait=lambda look, words, **_: look() or expect(False, words), keys=lambda key: done.extend([key] * clicks))
        with mock.patch.multiple(dialogs, _frame=mock.DEFAULT, _ready=mock.DEFAULT, _typed=mock.DEFAULT, _settings=lambda ctx: chosen,
                                 _portal_buttons=lambda ctx, name: [{'rect': list(told)}] if name == 'Close' or len(done) < cancels else [],
                                 _click_portal=lambda ctx, name: done.append(name)), \
                mock.patch.object(dialogs.in_turn, 'look', lambda ctx, breaks, look, heals, **_: look()), mock.patch.object(dialogs.in_turn, 'found'):
            dialogs._cancelled(ctx, 'portal', {'folder': '/chosen'})
        return done

    def test_a_click_that_only_closes_the_list_is_followed_by_another(self):
        self.assertEqual([len(self.cancelled('gnome', n)) for n in (1, 2, 3, 4)], [1, 2, 3, 4])

    def test_a_dialog_without_a_cancel_of_its_own_is_left_with_its_x(self):
        """Ubuntu, 2026-12-23: the only Cancel belonged to the typed path and was gone after the first click."""
        self.assertEqual(self.cancelled('gnome', 2, cancels=1), ['*Cancel*', 'Close'])

    def test_an_x_that_is_told_in_the_wrong_corner_is_clicked_at_the_right_end_of_the_title_bar(self):
        """Ubuntu, 2026-12-23: Cancel and Close were both told at the dialog's own corner, where its search button is."""
        self.assertEqual(self.cancelled('gnome', 2, told=(100, 40, 34, 34)), [(877, 63), (877, 63)])

    def test_a_dialog_that_stays_open_fails(self):
        for chooser, clicks in (('gnome', 5), ('kde', 2), ('gtk', 2)):
            with self.assertRaisesRegex(RecipeFailed, 'folder chooser cancelled'):
                self.cancelled(chooser, clicks)


class LateControls(unittest.TestCase):
    def test_a_control_that_is_not_told_yet_is_looked_for_once_more_and_a_missing_one_says_what_is_there(self):
        for window, late, looks in (('editor', 1, 2), ('editor', 9, 2), ('settings', 1, 1)):
            seen, notes = [], []

            def find(*_):
                seen.append(1)
                if len(seen) <= late:
                    raise RecipeBlocked('control: RuntimeError: owned live control is missing, hidden, disabled or ambiguous (0 matches)')
                return 'row'
            ctx = SimpleNamespace(accessible=lambda query: [{'name': 'Upload', 'role': 'push button'}, {'name': 'Text', 'role': 'label'}], note=notes.append)
            with mock.patch('tools.lab.surface_driver.context.time.sleep'):
                if (window, late) == ('editor', 1):
                    self.assertEqual(DriverContext._soon(ctx, find, 'placeMark', window, {}, []), 'row')
                else:
                    self.assertRaises(RecipeBlocked, DriverContext._soon, ctx, find, 'placeMark', window, {}, [])
            self.assertEqual(len(seen), looks)
            self.assertEqual(notes, ['no placeMark among the 2 controls the desktop tells of; buttons: Upload'] if late == 9 else [])


class Rail(unittest.TestCase):
    def test_without_a_box_of_its_own_it_is_what_is_left_of_the_heading(self):
        row = lambda name, x, y, role='list item', known='': {'name': name, 'role': role, 'objectName': known, 'rect': [x, y, 184, 38]}
        nodes = [row('General', 488, 157, 'label', 'settingsPageHeadingGeneral'), row('Capture', 256, 195), row('General', 256, 157),
                 row('another', 256, 500), row('in the page', 500, 300)]
        self.assertEqual([n['name'] for n in settings._rail(None, nodes)], ['General', 'Capture', 'another'])
        self.assertEqual(settings._rail(None, nodes[1:]), [])
        nodes.append({'name': '', 'role': 'list', 'objectName': 'settingsNavigation', 'rect': [250, 150, 200, 100]})
        self.assertEqual([n['name'] for n in settings._rail(None, nodes)], ['General', 'Capture'])


class Budgie(unittest.TestCase):
    def test_it_knows_put_gds_own_controls_and_has_a_place_for_each_dialog(self):
        from tools.lab.map_suite import machine
        from tools.lab.nightly_desktop_guest import merge_labwc_rules
        from tools.lab.surface_driver.profiles import load_profile
        own, gnome = load_profile('fedora-budgie-wayland'), load_profile('ubuntu-gnome-wayland')
        for key in ('settingsSection0', 'settingsSection6'):
            self.assertEqual(own['live_controls'][key], gnome['live_controls'][key])
        self.assertEqual(own['control_names']['placeMark'], gnome['control_names']['placeMark'])
        self.assertIn('editorSavedMenu', own['windows'])
        rules = own['compositor']['window_rules'] + machine.LABWC_RULES
        names = [(r['app_id'], r['title']) for r in rules]
        self.assertEqual(len(names), len(set(names)))       # a window with two rules is refused
        self.assertIn(('putgd-ui', 'Custom color — put.gd'), names)
        self.assertEqual(merge_labwc_rules('<labwc_config/>', rules).count('<windowRule '), len(rules))


class PageAndPanel(unittest.TestCase):
    def test_gnomes_panel_shows_beside_a_page_that_is_no_longer_full_screen(self):
        page, paste = mock.Mock(), mock.Mock()
        page.beside_panel.return_value = [700, 220, 160, 60]
        ctx = SimpleNamespace(profile={'compositor': {'kind': 'gnome-lab-witness'}, 'session': 'wayland'}, text=SimpleNamespace(page=page))
        self.assertEqual(text.tray_reachable(ctx, [690, 200, 160, 60], paste), [700, 220, 160, 60])
        paste.up.assert_not_called()

    def test_the_click_on_the_page_waits_once_for_the_paste_window_to_get_its_place(self):
        for words, tries in (("input target 'proof-page' is obscured by 'putgd paste target' (window 7)", 2), ("input target 'proof-page' is obscured by 'Firefox'", 1)):
            clicks = mock.Mock(side_effect=RecipeBlocked(words))
            ctx = SimpleNamespace(profile={'session': 'wayland'}, focus=mock.Mock(), click_at=clicks)
            with mock.patch.object(text.time, 'sleep'):
                self.assertRaises(RecipeBlocked, text.click_page, ctx, SimpleNamespace(role='proof-page'), [100, 200, 50, 20])
            self.assertEqual(clicks.call_count, tries)


class HistoryDaysOnMint(unittest.TestCase):
    def test_the_field_is_found_in_the_row_of_its_label(self):
        node = lambda name, role, y, text='': {'name': name, 'role': role, 'rect': [300, y, 200, 30], 'description': text}
        for text_, wrong in (('Days', None), ('Days\nChoose 1 to 36500 days', "the field isn't marked wrong")):
            nodes = [node('Keep history for', 'label', 402), node('30', 'combo box', 400, 'Days'), node('30', 'text', 400, text_), node('7 days', 'combo box', 440, 'Retry\nmore')]
            seen = []
            ctx = SimpleNamespace(profile={'at_spi': {'object_names': False}}, expect=lambda ok, words, issue=None: ok or seen.append(words))
            checks = {}

            def turn(ctx_, *steps, **_):
                for step in steps:
                    checks[getattr(step, '__name__', '')] = step
            with mock.patch.multiple(settings_pages, opened=mock.Mock(), patch=mock.Mock(), call=mock.Mock(), _nodes=lambda _: nodes), \
                    mock.patch.multiple(settings_pages.in_turn, look=turn, act=turn, found=mock.Mock(), end=mock.Mock(), stays=mock.Mock(), create=True):
                ctx._fixture_manager = mock.Mock()
                try:
                    getattr(settings_pages.history_kept_30_days, '__wrapped__', settings_pages.history_kept_30_days)(ctx)
                except Exception:       # what follows needs a desktop
                    pass
                self.assertIn('not_marked', checks)
                checks['not_marked']()
            self.assertEqual(seen, [wrong] if wrong else [])


class NamedOtherwiseOnMint(unittest.TestCase):
    """Mint, 2026-12-23: the window that asks is an alert there, and the list in the package's window has no id."""
    def test_the_window_that_asks_before_all_uploads_are_cancelled(self):
        for names, window in ((False, 'historyCancelAllConfirmation'), (True, 'confirm'), (None, 'confirm')):
            self.assertEqual(tray._cancel_window(SimpleNamespace(profile={'at_spi': {'object_names': names}})), window)

    def test_the_list_of_what_is_in_the_package(self):
        node = lambda name, identity='', role='label': {'name': name, 'objectName': identity, 'role': role}
        listed = node('manifest.json: contents and checksums\nlogs/putgd.jsonl: 22 log records')
        self.assertEqual(settings_effects._contents_list([node('Covers'), listed]), [listed])
        self.assertEqual(settings_effects._contents_list([node('Covers')]), [])
        self.assertEqual(settings_effects._contents_list([node('Cancel', 'closePackage'), listed]), [])
        named = node('manifest.json: contents', 'packageContents')
        self.assertEqual(settings_effects._contents_list([named, listed]), [named])

    def test_a_sentence_that_a_screen_reader_can_say(self):
        def heard(*nodes):
            ctx = SimpleNamespace(accessible=lambda query: list(nodes), geometry=lambda window: {'pid': 7}, expect=lambda ok, words: self.assertTrue(ok, words))
            return settings_updates._heard(ctx, 'updateStatus')
        node = lambda name, identity='', role='label': {'name': name, 'objectName': identity, 'role': role}
        self.assertEqual(heard(node('General'), node('Check now', role='push button'), node('put.gd 99.1 is\navailable')), 'General put.gd 99.1 is available')
        self.assertEqual(heard(node('General', 'title'), node('Up to date', 'updateStatus')), 'Up to date')
        for nodes in ([node('Up to date', 'title')], [node('Check now', role='push button')]):
            with self.assertRaises(AssertionError):
                heard(*nodes)


class AboutBehindTheWindow(unittest.TestCase):
    def away(self, kind, error):
        keys = []
        ctx = SimpleNamespace(profile={'compositor': {'kind': kind}}, focus=mock.Mock(side_effect=error), note=mock.Mock(), keys=keys.append)
        settings._about_away(ctx)
        return keys

    def test_only_budgie_leaves_it_open_and_only_when_it_is_covered(self):
        covered = RecipeBlocked('About put.gd: the window has no distinctive pixels on the outputs (occluded, moving or flat)')
        self.assertEqual(self.away('toplevel-pixels', covered), [])
        self.assertEqual(self.away('toplevel-pixels', None), ['Esc'])
        for kind, error in (('kwin-script', covered), ('toplevel-pixels', RecipeBlocked('the window is missing'))):
            with self.assertRaises(RecipeBlocked):
                self.away(kind, error)


class AltGrOnPlasma(unittest.TestCase):
    def test_the_keyboard_file_is_as_it_was_afterwards(self):
        for before, back in (('', '--delete'), ('compose:caps\n', '-- compose:caps')):
            ran = []

            def shell(command, **_):
                ran.append(command)
                return {'returncode': 0, 'stdout': before}
            ctx = SimpleNamespace(profile={'session': 'wayland', 'compositor': {'kind': 'kwin-script'}}, placement='guest', shell=shell,
                                  expect=lambda ok, words: self.assertTrue(ok, words))
            with mock.patch.object(settings_effects.time, 'sleep'), self.assertRaises(KeyError), settings_effects._alt_gr(ctx):
                self.assertIn('-- lv3:ralt_switch && gdbus emit', ran[-1])
                raise KeyError
            self.assertIn(back + ' && gdbus emit', ran[-1])
            self.assertEqual(len(ran), 3)


class Cleanup(unittest.TestCase):
    def test_what_went_wrong_before_is_told_too(self):
        notes = []
        scope = Scope(SimpleNamespace(target=SimpleNamespace(root='/r'), _deadline=0, note=notes.append))
        scope.defer('window', mock.Mock(side_effect=RecipeBlocked('0 matches')))
        scope.defer('program', mock.Mock(side_effect=OSError('a path')))
        try:
            raise RecipeFailed('Expected: the picture is there')
        except RecipeFailed:
            self.assertEqual(sorted(scope.close()), ['program: OSError', 'window: RecipeBlocked'])
        self.assertEqual(notes, ['went wrong before the cleanup: Expected: the picture is there', 'cleanup, window: 0 matches'])


class Places(unittest.TestCase):
    def test_a_drag_leaves_the_file_manager_at_the_side(self):
        ctx = SimpleNamespace(profile={'session': 'wayland'}, target=mock.Mock())
        ctx.target.capture_image.return_value.width = 1920
        self.assertEqual(shell_window._beside(ctx, {'x': 540, 'width': 900}, (780, 380)), (1460, 380))
        self.assertEqual(shell_window._beside(ctx, {'x': 960, 'width': 960}, (1100, 380)), (940, 380))

    def test_the_wheel_turns_over_the_part_that_scrolls(self):
        window = {'x': 100, 'y': 100, 'width': 1000, 'height': 800, 'pid': 5}
        for control, point in (('errorLogStep_retry', (976, 750)), ('errorLogClear', (1076, 500))):
            ctx = mock.Mock()
            ctx.accessible.return_value = [{'rect': [400, 600, 600, 300]}]
            settings_input.native_wheel(ctx, window, -3, control)
            self.assertEqual(ctx.scroll.call_args.args, (*point, -3))

    def test_a_button_with_a_menu_is_found_without_its_role(self):
        ctx = mock.Mock(profile={}, catalog=mock.Mock(inventories={}))
        ctx.catalog.candidates.return_value = [{'class': 'QPushButton'}]
        row = {'rect': [200, 200, 50, 30], 'ancestors': [{'role': 'frame', 'rect': [100, 100, 1000, 800]}]}
        ctx.accessible.side_effect = lambda query: [] if 'role' in query else [row]
        self.assertIsNone(settings_input.native_viewport(ctx, 'errorLogClear', {'x': 100, 'y': 100, 'width': 1000, 'height': 800, 'pid': 5}, 0))

    def test_kdes_folder_field_is_clicked_only_if_it_lacks_the_keyboard(self):
        for focused, clicks in ((False, 1), (True, 0)):
            ctx = mock.Mock(profile={'dialogs': {'portal_identity': {'pid': 7}}})
            ctx.accessible.return_value = [{'rect': [10, 20, 300, 30], 'text': '/home', 'states': {'focused': focused}}, {'rect': [10, 90, 300, 30], 'text': 'a filter'}]
            with mock.patch.object(dialogs, '_click_place') as click:
                dialogs._click_folder_field(ctx)
            self.assertEqual(click.call_count, clicks)

    def test_mint_finds_the_details_button_by_what_it_says(self):
        for desktop, asked in (('mint-cinnamon-x11', 'text:Show details'), ('kubuntu-kde-wayland', 'historyDetailsToggle')):
            ctx = mock.Mock(environment={'desktop': desktop}, geometry=lambda window: {'pid': 5})
            ctx.accessible.return_value = [{'name': 'Show details'}, {'name': 'Hidden details of a file'}]
            history_view._toggle_details(ctx)
            ctx.click.assert_called_once_with(asked, window='history')

    def test_gnomes_menu_rows_are_text(self):
        for menu, role in (({'role': 'label'}, 'label'), ({}, 'menu item')):
            s = mock.Mock(left_out=False)
            with mock.patch.multiple(tray, _menu=mock.DEFAULT, _press=mock.DEFAULT, _by_pixels=mock.Mock(return_value=False),
                                     _profile=mock.Mock(return_value={'icon': {'application': 'shell'}, 'menu': menu})):
                scroll.tray_row(mock.Mock(fixture=lambda name: s), 'other-captures', 'Capture scrolling region')
            s.click_row.assert_called_once_with('Capture scrolling region', application='shell', role=role)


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


class Apart(unittest.TestCase):
    def test_two_uploads_end_one_after_the_other(self):
        with tempfile.TemporaryDirectory() as root:
            (Path(root) / 'control.json').write_text(json.dumps({'apart': .5}))
            server = Server(root)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            ends = []
            def put(name):
                urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:%d/bucket/%s' % (server.server_address[1], name), data=b'x', method='PUT'), timeout=10).read()
                ends.append(time.monotonic())
            both = [threading.Thread(target=put, args=(name,)) for name in 'ab']
            [one.start() for one in both]
            [one.join() for one in both]
            server.shutdown()
            server.server_close()
        self.assertGreater(abs(ends[1] - ends[0]), .4)


class HiddenFirefox(unittest.TestCase):
    def test_only_the_check_that_hides_firefox_lets_it_raise_its_window(self):
        # Marionette's focusmanager.testmode only pretends to raise a window (Fedora, Kubuntu and Ubuntu).
        for options, wanted in (({}, None), ({'comes_forward': True}, True)):
            ctx = SimpleNamespace(profile={}, placement='guest', destination='s3', note=mock.Mock(), review=mock.Mock())
            with mock.patch.object(browser, '_remote', side_effect=RuntimeError('far enough')) as remote, self.assertRaises(RuntimeError):
                browser.default_browser(ctx, 'firefox', **options).__enter__()
            self.assertEqual(remote.call_args_list[0].args[1], 'prepare')
            self.assertEqual(remote.call_args_list[0].args[2].get('comes_forward'), wanted)


class MinimizedOnX11(unittest.TestCase):
    def test_a_mapped_window_with_that_state_is_minimized(self):
        for rows, wanted in (([], True), ([{'states': {'minimized': True}}], True), ([{'states': {'minimized': False}}], False), ([{'states': {}}], False)):
            ctx = SimpleNamespace(profile={'session': 'x11'}, windows=lambda _query, rows=rows: rows)
            self.assertEqual(review._minimized(ctx), wanted, rows)


class LateActivation(unittest.TestCase):
    def test_a_late_answer_is_looked_for_again(self):
        # Mint: xdotool waited two seconds for an activation that came a moment later.
        active = iter(['0', '0', '10'])
        with mock.patch.object(probe, 'x11_active', side_effect=lambda: next(active)), mock.patch.object(probe.time, 'sleep'), \
                mock.patch.object(probe.subprocess, 'run', side_effect=subprocess.TimeoutExpired('xdotool', 2)):
            self.assertTrue(probe.x11_settle({'window_id': '10', 'pid': 7}))


class PushedIcon(unittest.TestCase):
    def test_an_icon_one_place_on_is_still_seen_on_plasma(self):
        from PIL import Image
        for server, wanted in (('plasmashell', True), ('gnome', False)):
            now, done = [1000.], []

            def passes(seconds):
                now[0] += seconds

            def picture(_head):
                passes(.02)
                image = Image.new('RGB', (200, 100))
                if done and .3 < now[0] - done[0] < .9:
                    image.paste((60, 200, 120), (130, 0, 146, 20))    # 30 pixels to the left of where it was found
                return image

            def shell(_ctx, script):
                if script.startswith('date'):
                    return '%.6f' % now[0]
                if script.startswith('cat'):
                    at = lambda n: done[0] - .5 + n / 50
                    return '\n'.join('%.3f %.3f %d' % (at(n), at(n) + .01, .3 < at(n) - done[0] < .9) for n in range(150))
                return ''
            ctx = SimpleNamespace(profile={'session': 'x11', 'notification_server': server}, target=SimpleNamespace(capture_image=picture),
                                  shell=lambda _script: None, note=lambda _text: None)
            with mock.patch.object(tray, '_shell', shell), mock.patch.object(tray, 'WATCH_SECONDS', 2), mock.patch.object(monitors, '_save'), \
                    mock.patch.object(tray, 'time', SimpleNamespace(time=lambda: now[0], sleep=passes)):
                looks = tray._watched_from_outside(ctx, (160, 0, 16, 20), {'owner': ':1.1', 'path': '/Item'}, '/nowhere', lambda: done.append(now[0]))
            self.assertEqual(any(green for _, green, said in looks if said), wanted, server)
            self.assertEqual(looks[-1][1:], (False, False))


class DeafWatcher(unittest.TestCase):
    def run_reader(self, desktop, session='wayland'):
        scope = mock.Mock()
        ctx = SimpleNamespace(desktop=desktop, profile={'session': session}, _fixture_manager=SimpleNamespace(scope=scope),
                              _clipboard_reader=lambda: (['cat', 'board'], b''))
        with mock.patch.object(settings_effects.time, 'sleep'), settings_effects._read_again_and_again(ctx, 3):
            pass
        return scope

    def test_the_clipboard_is_read_again_and_again_where_it_cannot_be_watched(self):
        for desktop in ('fedora-gnome-wayland', 'kubuntu-kde-wayland'):
            scope = self.run_reader(desktop)
            self.assertEqual(scope.launch.call_args.kwargs, {'name': 'clipboard-read-3'})
            scope.stop.assert_called_once_with(scope.launch.return_value)
        for desktop, session in (('debian-kde-wayland', 'wayland'), ('mint-cinnamon-x11', 'x11')):
            self.run_reader(desktop, session).launch.assert_not_called()

    def test_each_text_is_told_once(self):
        with tempfile.TemporaryDirectory() as root:
            board, out = Path(root) / 'board', Path(root) / 'out'
            board.write_text('one')
            argv = self.run_reader('fedora-gnome-wayland').launch.call_args.args[0]
            with out.open('w') as log:
                reading = subprocess.Popen(argv, cwd=root, stdout=log)
                try:
                    for text in ('one', 'two\nthree'):
                        board.write_text(text)
                        time.sleep(1)
                finally:
                    reading.kill()
                    reading.wait()
            self.assertEqual(out.read_text().split()[::2], [settings_effects._digest(text) for text in ('one', 'two\nthree')])


class RowThatDoesNotSay(unittest.TestCase):
    def test_put_gd_told_the_desktop_whether_it_can_be_chosen(self):
        rows = [{'label': 'Output', 'children': [{'label': 'Default: Local only', 'enabled': False}, {'label': 'Change output…', 'enabled': True}]}]
        with mock.patch.object(tray, '_menu_activity', return_value={'rows': rows}):
            self.assertEqual(tray._told_enabled(None, lambda text: text.startswith('Default')), {'enabled': False})
            self.assertEqual(tray._told_enabled(None, lambda text: 'o' in text), {})
            self.assertEqual(tray._told_enabled(None, lambda text: False), {})


if __name__ == '__main__':
    unittest.main()
