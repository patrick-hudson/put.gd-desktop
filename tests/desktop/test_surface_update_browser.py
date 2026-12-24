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
    def test_the_picture_is_of_the_banner_once_it_stands_still(self):
        from PIL import Image
        empty = Image.new('RGB', (400, 300))

        def banner(left):
            image = empty.copy()
            image.paste((200, 200, 200), (left, 40, left + 100, 80))
            return image
        looks = [empty, banner(280), banner(250), banner(250), empty]
        ctx = SimpleNamespace(target=SimpleNamespace(capture_image=lambda head: looks.pop(0)))
        with mock.patch.object(links.time, 'sleep'):
            whole, part = links._as_drawn(ctx, empty)
        self.assertEqual((whole.size, part.size, len(looks)), ((400, 300), (140, 80), 1))
        self.assertEqual(part.getpixel((20, 20)), (200, 200, 200))

    def read(self, *texts):
        from PIL import Image
        ctx = SimpleNamespace(blocked=mock.Mock(side_effect=RecipeBlocked('stopped')))
        with mock.patch.object(links.tray, '_ocr', side_effect=lambda *_, **__: [{'text': texts[min(ocr.call_count, len(texts)) - 1]}]) as ocr, \
                mock.patch.object(links.in_turn, 'found') as found:
            try:
                links._names_drawn(ctx, Image.new('RGB', (40, 40)), '99.1231.999')
            finally:
                self.kept = found.call_args.kwargs['on_the_screen']

    def test_the_version_must_be_on_the_screen(self):
        self.read('put.gd 99.1231.99', 'put.gd 99.1231. 999 is available.')
        self.assertEqual(self.kept, 'put.gd 99.1231. 999 is available.')
        with self.assertRaises(RecipeBlocked):
            self.read('put.gd 99.1231.998 is available.')
        self.assertEqual(len(self.kept), 6)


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
