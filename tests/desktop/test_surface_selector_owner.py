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
from tools.lab.surface_driver import probe  # noqa: E402
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, Stopped  # noqa: E402
from tools.lab.surface_driver.recipes import selector_owner, selectors  # noqa: E402

DESKTOPS = {'fedora-gnome-wayland': 'gnome-shell', 'ubuntu-gnome-wayland': 'gnome-shell', 'fedora-budgie-wayland': 'putgd-region',
            'mint-cinnamon-x11': 'putgd-capture', **{name + '-kde-wayland': 'putgd-region' for name in ('aurora', 'debian', 'kubuntu', 'neon')}}


class Selector(unittest.TestCase):
    def run_check(self, desktop, program=None, screen=(0, 0, 1920, 1080), box=(0, 0, 1920, 1080), look=None, layer=True, qt=False, red=False, compares=True,
                  screens=1, scale=1, state='completed', window=9, before='acquiring'):
        """The recipe with a selector of PROGRAM at BOX, opened as it does that. BEFORE: how far the capture is until the drag, STATE: what it is after it. LOOK is raised instead where the driver looks for it. COMPARES: False says yes to every picture."""
        program = program or DESKTOPS[desktop]
        self.drags, self.cancelled, self.proved, drawn = [], [], [], []

        def expect(right, words, issue=None):
            if right:
                self.proved.append(words)
            else:
                error = RecipeFailed(words)
                error.expected = True
                raise error

        def blocked(words, issue=None):
            raise RecipeBlocked(words)

        def geometry(window):
            missing = look() if callable(look) else look
            if missing:
                raise missing
            expect(drawn, 'timeout: region owned selector geometry')
            return {**dict(zip(('x', 'y', 'width', 'height'), box)), 'pid': 7, 'window_id': 9, 'gnome_selector': program == 'gnome-shell'}

        def shell(script):
            if 'xprop' in script:
                return {'returncode': 0, 'stdout': 'WM_CLASS(STRING) = "putgd-capture"' if qt else 'WM_CLASS:  not found.'}
            return {'returncode': 0, 'stdout': '/opt/putgd/%s\n' % program}

        def drag(start, end):
            self.drags.append((start, end))
            drawn.clear()

        def picture(ctx, oid, area):
            x, y, w, h = map(int, area)
            expect(self.drags and (not compares or self.drags[-1] == ((x, y), (x + w, y + h))), 'another area')

        def view(method, params):
            self.assertEqual((method, params), ('action.invoke', {'action': 'region'}))
            drawn.append(True)
            return {'operationId': 'one'}

        def call(method, params):
            if method == 'operation.cancel':
                self.cancelled.append(params['id'])
                return {}
            self.assertEqual((method, params), ('operation.inspect', {'id': 'one'}))
            if not drawn:
                return {'state': state}
            return {'state': 'accepted', 'phase': 'acquiring'} if before == 'acquiring' else {'state': before}

        def wait(predicate, about, timeout=10, interval=.2, known=None):
            expect(predicate(), 'timeout: ' + about)
        ctx = SimpleNamespace(red=red, broken=False, recipe=SimpleNamespace(red=selectors._in_turn), desktop=desktop, expect=expect, blocked=blocked, geometry=geometry,
                              profile={'session': 'x11' if 'x11' in desktop else 'wayland', **({} if 'x11' in desktop else {'compositor': {}})}, note=lambda _: None,
                              drag=drag, shell=shell, frame=lambda *_, **__: None, wait=wait, view=view, call=call, focus=lambda *_, **__: None, _missed=None,
                              _probe=lambda name, query: {'windows': [{'pid': 7, 'id': window, 'surface_class': 'KWin::' + ('LayerShellV1Window' if layer else 'XdgToplevelWindow')}]})
        ctx.break_here = lambda: ctx.recipe.red(ctx) if red and ctx._missed is None else None
        picture_of = SimpleNamespace(size=tuple(round(v * scale) for v in screen[2:]))
        with patch.object(selector_owner.seen, 'screen', return_value=picture_of), patch.multiple(selector_owner, _local=lambda _: contextlib.nullcontext(), _screen=lambda _: list(screen), _hold_still=lambda _: None,
                            _env=lambda _: {'screens': [list(screen)] * screens},
                            _proof=lambda _, name, words, test: test(), _picture_is=picture, _selector_closed=lambda _: None):
            selector_owner.selector_of_this_desktop.__wrapped__(ctx)

    def test_each_desktop_has_its_own(self):
        for desktop, program in DESKTOPS.items():
            with self.subTest(desktop):
                self.run_check(desktop)
                self.assertEqual(self.drags, [((480, 270), (1440, 810))])
                with self.assertRaisesRegex(RecipeFailed, 'it is gnome-shell' if program != 'gnome-shell' else 'it is putgd-region'):
                    self.run_check(desktop, 'gnome-shell' if program != 'gnome-shell' else 'putgd-region')

    def test_the_right_program_with_the_wrong_kind_of_window(self):
        for desktop, wrong in (('neon-kde-wayland', {'layer': False}), ('neon-kde-wayland', {'window': 8}), ('mint-cinnamon-x11', {'qt': True})):
            with self.subTest(desktop), self.assertRaisesRegex(RecipeFailed, 'it is a window of putgd-'):
                self.run_check(desktop, **wrong)

    def test_the_cover_of_x11_on_a_wayland_desktop(self):
        for desktop in ('neon-kde-wayland', 'fedora-budgie-wayland'):
            with self.subTest(desktop), self.assertRaisesRegex(RecipeFailed, 'it is putgd-capture'):
                self.run_check(desktop, 'putgd-capture')

    def test_it_has_to_cover_the_screen(self):
        with self.assertRaisesRegex(RecipeFailed, 'layer, at'):
            self.run_check('neon-kde-wayland', box=(0, 0, 1920, 1040))

    def test_only_a_selector_that_is_not_there_is_a_failure(self):
        for error in (RecipeBlocked('the probe has no answer'), Stopped('the time of the check is over'), RecipeFailed('timeout: region owned selector geometry')):
            with self.subTest(type(error).__name__), self.assertRaises(type(error)) as caught:
                self.run_check('neon-kde-wayland', look=error)
            self.assertIs(caught.exception, error)

    def test_a_selector_that_never_comes_is_a_failure_and_its_capture_ends(self):
        """Another program opened one that the driver doesn't take for the selector, or the capture never got that far."""
        missing = RecipeFailed('timeout: region owned selector geometry')
        for more, why, cancelled in (({'look': missing}, 'owned selector geometry', ['one']), ({'before': 'accepted'}, 'starts to take the picture', ['one']),
                                     ({'before': 'failed'}, 'does not fail before', [])):
            for desktop in ('ubuntu-gnome-wayland', 'mint-cinnamon-x11'):
                with self.subTest(desktop, **more), self.assertRaisesRegex(RecipeFailed, why) as caught:
                    self.run_check(desktop, **more)
                self.assertNotIsInstance(caught.exception, RecipeBlocked)
                self.assertEqual(self.cancelled, cancelled)

    def budgie_says(self, *selector, outputs=([0, 0, 1920, 1080],)):
        """The driver's own words on labwc for a selector of this size on these OUTPUTS."""
        placement = probe.WaylandPlacement({'kind': 'toplevel-pixels'})
        with patch.multiple(probe, owned=lambda pid: True, selector_process=lambda pid: True, wlr_outputs=lambda: list(outputs)):
            try:
                return placement._pixel_toplevel(7, 'Capture region', [0, 0, *selector])
            except RuntimeError as error:
                row = {'role': 'frame', 'name': 'Capture region', 'visible': True, 'showing': True, 'rect': None, 'coordinate_error': str(error)}
        with patch.object(probe, 'accessible', return_value=[row]), patch.dict(probe.os.environ, XDG_SESSION_TYPE='wayland'), \
                self.assertRaises(RuntimeError) as said:
            probe.geometry({'title': 'Capture region', 'selector': True, 'compositor': {'kind': 'toplevel-pixels'}})
        return RecipeBlocked('geometry: RuntimeError: ' + str(said.exception))

    def on_budgie(self, *looks, each=1):
        """Run it with these LOOKS one after the other, the last one again and again. Each takes so many seconds."""
        clock, looks = [100.0], list(looks)

        def look():
            clock[0] += each
            return looks.pop(0) if len(looks) > 1 else looks[0]
        with patch.object(selector_owner.time, 'monotonic', lambda: clock[0]), \
                patch.object(selector_owner.time, 'sleep', lambda seconds: clock.__setitem__(0, clock[0] + seconds)):
            self.run_check('fedora-budgie-wayland', look=look)

    def test_one_that_is_too_small_on_budgie_is_a_failure(self):
        self.assertEqual(self.budgie_says(1920, 1080)['frame'], [0, 0, 1920, 1080])
        with self.assertRaisesRegex(RecipeFailed, 'as large as the screen and not 1920x1044'):
            self.on_budgie(self.budgie_says(1920, 1044))
        self.assertEqual(self.cancelled, ['one'])
        self.assertFalse([words for words in self.proved if 'as large as' in words])

    def test_one_that_comes_late_still_gets_its_moment_to_grow(self):
        self.on_budgie(self.budgie_says(640, 480), None, each=20)
        self.assertEqual(self.drags, [((480, 270), (1440, 810))])

    def test_a_lab_that_knows_no_output_is_no_failure(self):
        with self.assertRaisesRegex(RecipeBlocked, 'selector 1920x1080 matches 0 outputs'):
            self.on_budgie(self.budgie_says(1920, 1080, outputs=()))

    def test_two_screens_of_its_size_are_no_finding(self):
        with self.assertRaisesRegex(RecipeBlocked, 'matches 2 outputs'):
            self.run_check('fedora-budgie-wayland', look=RecipeBlocked('geometry: Capture region: selector 1920x1080 matches 2 outputs'))

    def test_a_red_run_misses_each_thing_the_check_names(self):
        for desktop in DESKTOPS:
            with self.subTest(desktop), self.assertRaisesRegex(RecipeFailed, '5 left out or broken in turn'):
                self.run_check(desktop, red=True)
            self.assertEqual(len(self.drags), 3)

    def test_a_capture_that_never_ends_is_no_wrong_area_that_was_noticed(self):
        with self.assertRaisesRegex(RecipeFailed, 'the capture of another area is finished'):       # the recipe makes "stopped early" of it
            self.run_check('neon-kde-wayland', red=True, state='cancelled')

    def test_a_comparison_that_always_says_yes_is_no_red_run(self):
        with self.assertRaisesRegex(RecipeBlocked, 'says yes without the drag'):
            self.run_check('neon-kde-wayland', red=True, compares=False)

    def test_what_nobody_wrote_down_stays_unanswered(self):
        for desktop in ('arch-sway-wayland', 'ubuntu-gnome-x11', 'kubuntu-kde-x11'):
            with self.subTest(desktop), self.assertRaisesRegex(RecipeBlocked, 'not written down'):
                self.run_check(desktop, 'putgd-region')
        for more in ({'screens': 2}, {'scale': 1.25}, {'scale': 2}):
            with self.subTest(more), self.assertRaisesRegex(RecipeBlocked, 'one screen at 100 percent'):
                self.run_check('neon-kde-wayland', **more)

    def test_one_of_the_two_checks_starts_on_every_desktop(self):
        for desktop in (*DESKTOPS, 'nixos-hyprland-wayland', 'omarchy-hyprland-wayland'):
            started = [name for name in ('selectors.selector_is_a_layer', 'selector_owner.selector_of_this_desktop') if not suite.parked(name, desktop, 'guest')]
            self.assertEqual(len(started), 1, desktop)


if __name__ == '__main__':
    unittest.main()
