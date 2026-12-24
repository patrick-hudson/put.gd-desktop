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
from tools.lab.surface_driver.api import REGISTRY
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


if __name__ == '__main__':
    unittest.main()
