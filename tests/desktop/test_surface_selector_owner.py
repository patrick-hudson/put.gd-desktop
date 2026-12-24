"""Whose selector is on the screen: what the check for region.backends accepts, and what it doesn't."""
import contextlib
import sys
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import suite  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import selector_owner  # noqa: E402

PROGRAMS = {'fedora-gnome-wayland': 'gnome-shell', 'ubuntu-gnome-wayland': 'gnome-shell', 'fedora-budgie-wayland': 'putgd-region',
            'mint-cinnamon-x11': 'putgd-capture', **{name + '-kde-wayland': 'putgd-region' for name in ('aurora', 'debian', 'kubuntu', 'neon')}}


class Selector(unittest.TestCase):
    def run_check(self, desktop, program=None, screen=(0, 0, 1920, 1080), box=(0, 0, 1920, 1080), opens=True, saved=True):
        program = program or PROGRAMS[desktop]

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)

        def blocked(words, issue=None):
            raise RecipeBlocked(words)

        def geometry(window):
            if not opens:
                raise RecipeBlocked('no window')
            return {**dict(zip(('x', 'y', 'width', 'height'), box)), 'pid': 7, 'gnome_selector': program == 'gnome-shell'}
        drags = []
        ctx = SimpleNamespace(red=False, recipe=None, profile={'session': 'x11' if 'x11' in desktop else 'wayland'}, desktop=desktop, expect=expect, blocked=blocked, geometry=geometry,
                              note=lambda _: None, drag=lambda *points: drags.append(points), shell=lambda script: {'stdout': '/opt/putgd/%s\n' % program})
        with patch.multiple(selector_owner, _local=lambda _: contextlib.nullcontext(), _screen=lambda _: list(screen), _hold_still=lambda _: None,
                            _open_region=lambda _: 'one', _op=lambda *_: {'state': 'completed'}, _each=lambda _, do, seen: (do(), seen()),
                            _proof=lambda _, name, words, test: test(), _picture_is=lambda _, oid, area: expect(saved, 'another area'), _without=lambda *_: None,
                            _selector_closed=lambda _: None, _tell=lambda _: None):
            selector_owner.selector_of_this_desktop(ctx)
        return drags

    def test_each_desktop_has_its_own(self):
        for desktop in PROGRAMS:
            with self.subTest(desktop):
                self.assertEqual(self.run_check(desktop), [((480, 270), (1440, 810))])
                other = 'putgd-region' if PROGRAMS[desktop] != 'putgd-region' else 'putgd-capture'
                with self.assertRaisesRegex(RecipeFailed, 'it is of ' + other):
                    self.run_check(desktop, other)

    def test_it_has_to_be_there_and_cover_the_screen(self):
        with self.assertRaisesRegex(RecipeFailed, 'there is none'):
            self.run_check('neon-kde-wayland', opens=False)
        with self.assertRaisesRegex(RecipeFailed, 'putgd-region, at'):
            self.run_check('neon-kde-wayland', box=(0, 0, 1920, 1040))

    def test_the_drag_has_to_take_its_area(self):
        with self.assertRaisesRegex(RecipeFailed, 'another area'):
            self.run_check('mint-cinnamon-x11', saved=False)

    def test_a_desktop_nobody_wrote_down_stays_unanswered(self):
        with self.assertRaisesRegex(RecipeBlocked, 'not written down'):
            self.run_check('arch-sway-wayland', 'putgd-region')

    def test_one_of_the_two_checks_starts_on_every_desktop(self):
        for desktop in (*PROGRAMS, 'nixos-hyprland-wayland', 'omarchy-hyprland-wayland'):
            started = [name for name in ('selectors.selector_is_a_layer', 'selector_owner.selector_of_this_desktop') if not suite.parked(name, desktop, 'guest')]
            self.assertEqual(len(started), 1, desktop)


if __name__ == '__main__':
    unittest.main()
