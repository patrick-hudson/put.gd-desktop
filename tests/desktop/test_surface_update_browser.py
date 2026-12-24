"""What the update's browser checks ask of the browser: exactly the addresses that put.gd builds, on the test's own server."""
import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import suite
from tools.lab.surface_driver import browser
from tools.lab.surface_driver.api import REGISTRY, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.recipes import update_browser as links


class RealDesktop(unittest.TestCase):
    def test_both_refuse_before_anything_is_started(self):
        for function in (links.update_links, links.update_notification):
            recipe = next(r for r in REGISTRY if r.function is function)
            self.assertEqual(recipe.needs, ())      # the driver sets these up before the check itself can say no
            self.assertTrue(suite.parked(recipe.name, 'kubuntu-kde-wayland', 'physical'))
            self.assertIsNone(suite.parked(recipe.name, 'fedora-gnome-wayland', 'guest', 'appimage'))


class Packages(unittest.TestCase):
    def test_a_package_that_the_system_updates_sends_no_notification_so_nothing_is_started(self):
        for package in ('deb', 'rpm', 'arch'):
            self.assertIn('AppImage', suite.parked('update_browser.update_notification', 'kubuntu-kde-wayland', 'guest', package))
        self.assertIsNone(suite.parked('update_browser.update_notification', 'fedora-gnome-wayland', 'guest', 'appimage'))

    def test_the_check_itself_says_so_too(self):
        class Blocked(Exception):
            pass
        ctx = SimpleNamespace(red=False, blocked=mock.Mock(side_effect=Blocked))
        with mock.patch.object(links.links, '_guest'), mock.patch.object(links.settings, 'opened'), \
                mock.patch.object(links, '_status', return_value={'build': {'packageTarget': 'ubuntu26.04'}}), self.assertRaises(Blocked):
            links.update_notification.__wrapped__(ctx)


class Banners(unittest.TestCase):
    def test_they_are_turned_on_once_the_checks_own_setup_is_there(self):
        class Reached(Exception):
            pass
        ctx, setup = SimpleNamespace(red=False), object()       # like a real one, it has no setup before the first fixture

        def opened(ctx, *_, **__):
            ctx._fixture_manager = SimpleNamespace(scope=setup)
        with mock.patch.object(links.links, '_guest'), mock.patch.object(links.settings, 'opened', opened), \
                mock.patch.object(links, '_status', return_value={'build': {'packageTarget': 'appimage'}}), \
                mock.patch.object(links.outcomes, '_show_banners', side_effect=Reached) as shown, self.assertRaises(Reached):
            links.update_notification.__wrapped__(ctx)
        shown.assert_called_once_with(ctx, setup)


class Address(unittest.TestCase):
    def test_the_two_pages_are_where_put_gd_itself_would_look_for_them(self):
        named = links.release('stable', '99.1231.999')['release']
        for address, pages in ((named['notesUrl'], links.notes), (named['assets']['appimage']['url'], links.download)):
            self.assertEqual(address, links.GITHUB + pages('99.1231.999'))
            shown = links.page('99.1231.999', pages('99.1231.999'))
            self.assertEqual((shown['url_host'], shown['url_path']), ('127.0.0.1', '/' + address.removeprefix('https://')))


class StandIn(unittest.TestCase):
    def test_the_add_on_sees_only_the_site_and_sends_it_to_the_tests_server(self):
        with tempfile.TemporaryDirectory() as folder:
            browser._stand_in(Path(folder) / 'on', {'https://github.com/': 'http://127.0.0.1:1/github.com/'})
            manifest = json.loads((Path(folder) / 'on/manifest.json').read_text())
            self.assertEqual(manifest['permissions'], ['webRequest', 'webRequestBlocking', 'https://github.com/*'])
            self.assertIn('const sites = {"https://github.com/": "http://127.0.0.1:1/github.com/"};', (Path(folder) / 'on/pages.js').read_text())

    def test_it_needs_the_firefox_that_is_started_here(self):
        with self.assertRaises(ValueError):
            browser.default_browser(None, on_click=True, stand_in={'https://github.com/': 'http://127.0.0.1:1/'})


class Hyprland(unittest.TestCase):
    """Firefox fills the screen, Hyprland has no key that hides it, and its desktops hold a notification back meanwhile."""

    def ctx(self, *looks):
        def wait(predicate, what, **_):
            for _ in range(5):
                if value := predicate():
                    return value
            raise RecipeFailed('timeout: ' + what)
        ctx = SimpleNamespace(profile={'compositor': {'kind': 'hyprctl'}}, wait=wait, blocked=mock.Mock(side_effect=RecipeBlocked('stopped')), said=[])
        left = list(looks)
        ctx._probe = lambda *_: {'windows': left.pop(0) if len(left) > 1 else left[0]}
        ctx.shell = lambda command: ctx.said.append(command) or {'returncode': 0}
        ctx.expect = self.assertTrue
        return ctx

    def window(self, fullscreen, focus=True):
        return [{'id': '0xabc', 'fullscreen': fullscreen, 'focus': focus}]

    def test_firefox_leaves_the_full_screen_and_no_key_is_sent(self):
        ctx = self.ctx(self.window(True), self.window(True), self.window(False))
        with mock.patch.object(links, 'private_window', return_value=True), mock.patch.object(links.links, '_desktop_forward') as key:
            links._uncovered(ctx)
        key.assert_not_called()
        self.assertEqual(len(ctx.said), 1)
        self.assertIn('window="address:0xabc"', ctx.said[0])

    def test_without_the_keyboard_the_page_could_not_be_seen_so_it_stops(self):
        ctx = self.ctx(self.window(False, focus=False))
        with mock.patch.object(links, 'private_window', return_value=True), self.assertRaises(RecipeBlocked):
            links._uncovered(ctx)

    def test_the_other_desktops_hide_it_with_their_key(self):
        ctx = SimpleNamespace(profile={'compositor': {'kind': 'kwin-script'}})
        with mock.patch.object(links.links, '_desktop_forward') as key:
            links._uncovered(ctx)
        key.assert_called_once_with(ctx)


class Drawn(unittest.TestCase):
    def ctx(self, *looks, server='cinnamon'):
        looks = list(looks)
        return SimpleNamespace(profile={'notification_server': server}, blocked=mock.Mock(side_effect=RecipeBlocked('stopped')), left=looks,
                               target=SimpleNamespace(capture_image=lambda head: looks.pop(0) if len(looks) > 1 else looks[0]))

    def screen(self, *drawn):
        from PIL import Image
        image = Image.new('RGB', (1280, 800))
        for box in drawn:
            image.paste((200, 200, 200), box)
        return image

    def test_the_picture_is_of_the_banner_once_it_stands_still(self):
        empty, banner = self.screen(), lambda left: self.screen((left, 40, left + 100, 80))
        ctx = self.ctx(empty, banner(1100), banner(1050), banner(1050), empty)
        with mock.patch.object(links.time, 'sleep'):
            whole, part = links._as_drawn(ctx, empty)
        self.assertEqual((whole.size, part.size, len(ctx.left)), ((1280, 800), (140, 80), 1))
        self.assertEqual(part.getpixel((20, 20)), (200, 200, 200))

    def test_a_clock_that_changes_in_the_panel_is_no_notification(self):
        for server, clock in (('gnome-shell', (590, 8, 690, 24)), ('plasmashell', (1180, 755, 1270, 790)), ('cinnamon', (1180, 765, 1270, 790)),
                              ('budgie-daemon', (1180, 765, 1270, 790)), ('mako', (1180, 5, 1270, 25)), ('quickshell', (600, 5, 690, 20))):
            with self.subTest(server), mock.patch.object(links.time, 'monotonic', side_effect=range(100)), \
                    mock.patch.object(links.time, 'sleep'), mock.patch.object(links.in_turn, 'picture') as kept, self.assertRaises(RecipeBlocked):
                links._as_drawn(self.ctx(self.screen(clock), server=server), self.screen())
            kept.assert_called_once()

    def test_the_whole_banner_is_in_the_picture_where_it_reaches_furthest_from_the_edge(self):
        for server, banner in (('cinnamon', (781, 10, 1270, 110)), ('plasmashell', (781, 600, 1270, 700)), ('budgie-daemon', (820, 5, 1270, 100))):
            with self.subTest(server), mock.patch.object(links.time, 'sleep'):
                _, part = links._as_drawn(self.ctx(self.screen(banner), server=server), self.screen())
            drawn = links._changed(self.screen().crop((0, 0, *part.size)), part)
            self.assertEqual((drawn[2] - drawn[0], drawn[3] - drawn[1]), (banner[2] - banner[0], banner[3] - banner[1]))

    def counting(self, *lefts):
        looks = []
        for left in lefts:
            looks.append(self.screen((800, 600, 1200, 700)))
            looks[-1].paste((0, 80, 200), (800, 696, left, 700))
        return looks

    def test_a_countdown_in_the_notification_does_not_hold_it_up(self):
        ctx = self.ctx(*self.counting(1200, 1180, 1160, 1140), server='plasmashell')
        with mock.patch.object(links.time, 'sleep') as waited:
            links._as_drawn(ctx, self.screen())
        self.assertEqual(waited.call_count, 1)

    def test_one_that_still_fades_in_is_not_taken(self):
        from PIL import Image
        faint, full = Image.blend(self.screen(), self.screen((800, 600, 1200, 700)), .3), self.screen((800, 600, 1200, 700))
        with mock.patch.object(links.time, 'sleep'):
            _, part = links._as_drawn(self.ctx(faint, full, full, server='plasmashell'), self.screen())
        self.assertEqual(part.getpixel((25, 25)), (200, 200, 200))

    def test_every_desktops_place_is_known(self):
        for file in Path(browser.__file__).with_name('profiles').glob('*-*-*.json'):
            server = json.loads(file.read_text())['notification_server']
            left, top, right, bottom = links._place(self.ctx(None, server=server), (1280, 800))
            self.assertTrue(0 <= left < right <= 1280 and 0 <= top < bottom <= 800, file.name)

    def read(self, *texts):
        ctx = SimpleNamespace(blocked=mock.Mock(side_effect=RecipeBlocked('stopped')))
        with mock.patch.object(links.tray, '_ocr', side_effect=lambda *_, **__: [{'text': texts[min(ocr.call_count, len(texts)) - 1]}]) as ocr, \
                mock.patch.object(links.in_turn, 'found') as found:
            try:
                return links._names_drawn(ctx, self.screen(), '99.1231.999')
            finally:
                self.kept = found.call_args.kwargs['on_the_screen']

    def test_the_version_must_be_on_the_screen(self):
        self.assertTrue(self.read('put.gd 99.1231.99', 'put.gd 99.1231. 999 is available.'))
        self.assertEqual(self.kept, 'put.gd 99.1231. 999 is available.')
        self.assertFalse(self.read('put.gd 99.1231.998 is available.'))
        self.assertEqual(len(self.kept), 6)

    def test_no_other_version_counts_as_this_one(self):
        said = 'f put.gd Just now x Update available put.gd %s available. Download it in Settings > General > U...'
        for right in ('99.1231.999 is', '99. 1231.999 is', '99.12 31.9 99 is', '99.1231.999is'):
            self.assertTrue(links._has(said % right, '99.1231.999'), right)
        self.assertTrue(links._has('put.gd99.1231.999 is', '99.1231.999'))
        self.assertTrue(links._has('put.gd 99.1231.999', '99.1231.999'))
        for other in ('99.1231.9991 is', '99.1231.999 1 is', '99.1231.99 91 is', '199.1231.999 is', '1 99.1231.999 is', '9.99.1231.999 is',
                      '99.1231.999.1 is', '99.1231.999-nightly is', '99.1231.999l is', '99.1231.99 is', '99.101.7 is'):
            self.assertFalse(links._has(said % other, '99.1231.999'), other)

    def test_only_a_picture_without_any_word_says_nothing(self):
        with self.assertRaises(RecipeBlocked):
            self.read('', '= .:')


class Broken(unittest.TestCase):
    """The notification's run that is broken on purpose, with a desktop that is played here."""

    def run_it(self, red, reads=lambda drawn, wanted: drawn == wanted):
        done, state = [], {'server': None, 'firefox': False}
        version = '99.1231.999'

        class Pages:
            def __enter__(self):
                state['firefox'] = True

            def __exit__(self, *_):
                state['firefox'] = False
        feed = SimpleNamespace(version=version, ledger=lambda: [], publish=lambda what: state.update(server=what['release']['version']))

        def expect(yes, what):
            if not yes:
                error = RecipeFailed(what)
                error.expected = True
                raise error

        def opens(ctx, trigger, wanted, what):
            self.assertTrue(state['firefox'])       # it is in front only when it has just been started
            state['clicked'] = None
            trigger()
            expect(state['clicked'] == wanted['name'], what)

        def look(ctx, breaks, seen, repair=None, *, shows, names=None, kept):
            if not ctx.red:
                seen()
                done.append((shows, kept))
                return
            breaks()
            with self.assertRaises(RecipeFailed) as missed:
                seen()
            self.assertEqual(str(missed.exception), shows)
            done.append((state['server'], shows, kept))
            if repair:
                repair()
                seen()
        notes = []
        ctx = SimpleNamespace(red=red, blocked=mock.Mock(side_effect=RecipeBlocked('stopped')), _fixture_manager=SimpleNamespace(scope=None),
                              expect=expect, wait=lambda predicate, what, **_: predicate(),
                              notifications=lambda: list(notes), target=SimpleNamespace(capture_image=lambda head: mock.MagicMock()))

        def updates(ctx, **what):
            if what.get('check'):
                notes.append({'id': len(notes) + 1, 'summary': links.TITLE, 'body': state['server']})
        asked = iter(range(1000))
        feed.ledger = lambda: [{}] * next(asked)
        stands = dict(_status=lambda ctx: {'build': {'packageTarget': 'appimage'}}, _feed=lambda ctx: feed, _pages=lambda *_: Pages(),
                      _due=lambda *_: self.assertFalse(state['firefox']), _uncovered=lambda ctx: self.assertTrue(state['firefox']), _updates=updates,
                      _as_drawn=lambda ctx, without: (None, state['server']), _names_drawn=lambda ctx, drawn, wanted: reads(drawn, wanted),
                      open_and_verify=opens)
        with mock.patch.multiple(links, **stands), mock.patch.object(links.links, '_guest'), mock.patch.object(links.settings, 'opened'), \
                mock.patch.object(links.outcomes, '_show_banners'), mock.patch.object(links.time, 'sleep'), \
                mock.patch.multiple(links.tray, _earlier_banners_away=mock.DEFAULT, _action=lambda *_: state.update(clicked=state['server'])), \
                mock.patch.multiple(links.in_turn, look=look, picture=mock.DEFAULT, found=mock.DEFAULT, end=mock.DEFAULT):
            links.update_notification.__wrapped__(ctx)
        return done

    def test_each_break_is_missed_by_the_test_that_shows_it(self):
        names, opens = 'a notification names the new version', "a click on it opens the new version's release page"
        self.assertEqual(self.run_it(red=True), [(links.OTHER, names, 'notification'), (links.OTHER, opens, 'browser-content'),
                                                 ('99.1231.999', opens, 'browser-content')])

    def test_a_reading_that_never_says_yes_proves_no_break(self):
        with self.assertRaises(RecipeBlocked):
            self.run_it(red=True, reads=lambda drawn, wanted: False)

    def test_a_normal_run_reads_the_notification_that_it_clicks(self):
        names, opens = 'a notification names the new version', "a click on it opens the new version's release page"
        self.assertEqual(self.run_it(red=False), [(names, 'notification'), (opens, 'browser-content')])


class FirstLook(unittest.TestCase):
    def due(self, *lefts):
        """_due with a put.gd whose starts choose LEFTS, one after the other."""
        starts, clock = [], [0]
        ctx = SimpleNamespace(wait=lambda predicate, what: predicate(), expect=self.assertTrue, blocked=mock.Mock(side_effect=RecipeBlocked('stopped')),
                              _fixture_manager=SimpleNamespace(scope=SimpleNamespace(restart=lambda *_, **__: starts.append(1))))
        asked = mock.Mock(side_effect=lambda *_: lefts[len(starts) - 1])
        with mock.patch.object(links, '_status', return_value={'nextCheckAt': 'then', 'notifies': True}), mock.patch.object(links, '_updates'), \
                mock.patch.object(links.settings_effects, '_script', asked), mock.patch.object(links.time, 'monotonic', lambda: clock[0]), \
                mock.patch.object(links.time, 'sleep', lambda seconds: clock.__setitem__(0, clock[0] + seconds)):
            links._due(ctx, SimpleNamespace(ledger=list))
        self.assertEqual(asked.call_count, len(starts))     # the time is read once after each start, also after the last
        return len(starts), clock[0]

    def test_it_starts_again_until_the_look_comes_early(self):
        starts, waited = self.due(800, 700, 310)
        self.assertEqual(starts, 3)
        self.assertGreaterEqual(waited, 315)

    def test_without_an_early_one_it_says_so(self):
        with self.assertRaises(RecipeBlocked):
            self.due(*[800] * links.STARTS)


if __name__ == '__main__':
    unittest.main()
