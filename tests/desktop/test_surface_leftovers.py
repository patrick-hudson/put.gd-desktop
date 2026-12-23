#!/usr/bin/env python3
"""The list of put.gd's windows: its own only, on every kind of desktop, and "not checked" where nothing lists them."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver import leftovers


class Desktop:
    def __init__(self, **profile):
        self.profile, self.rows, self.comm, self.said, self.notes = profile, [], {}, [], []

    def windows(self, query):
        return self.rows

    def _probe(self, name, query):
        assert name == 'compositor_windows' and query['compositor'] == self.profile['compositor']
        return {'windows': self.rows}

    def shell(self, command):
        return {'stdout': ''.join('%d %s\n' % row for row in self.comm.items())}

    def expect(self, good, text):
        self.said.append((good, text))

    def note(self, text):
        self.notes.append(text)


def x11(name, pid, width=800, height=600):
    return {'name': name, 'pid': pid, 'width': width, 'height': height}


class Leftovers(unittest.TestCase):
    def test_x11_keeps_putgd_processes(self):
        ctx = Desktop(session='x11')
        ctx.comm = {7: 'putgd-ui', 8: 'python3', 9: 'putgd-region'}
        ctx.rows = [x11('Settings', 7), x11('a page', 8), x11('', 9, 1920, 1080), x11('helper', 7, 1, 1)]
        self.assertEqual(leftovers.windows(ctx), ['Settings (putgd-ui)', 'no name, 1920 by 1080 (putgd-region)'])

    def test_wayland_keeps_putgd_app_ids(self):
        for kind in leftovers.LISTS:
            ctx = Desktop(session='wayland', compositor={'kind': kind})
            ctx.rows = [{'title': 'Settings', 'wm_class': 'putgd-ui'}, {'title': 'page', 'wm_class': 'firefox'}, {'title': None, 'wm_class': 'putgd-region'}]
            self.assertEqual(leftovers.windows(ctx), ['Settings (putgd-ui)', 'no name (putgd-region)'], kind)

    def test_accessible_windows_where_no_compositor_list_is_set_up(self):
        ctx = Desktop(session='wayland', at_spi={'available': True})
        ctx.rows = [{'name': 'Review recording', 'application': 'putgd-record'}, {'name': 'page', 'application': 'python3'}]
        self.assertEqual(leftovers.windows(ctx), ['Review recording (putgd-record)'])

    def test_extra_ones_are_named_and_a_second_alike_counts(self):
        ctx = Desktop(session='wayland', compositor={'kind': 'kwin-script'})
        ctx.rows = [{'title': 'Settings', 'wm_class': 'putgd-ui'}]
        self.addCleanup(patch.stopall)
        patch.object(leftovers.time, 'sleep', lambda seconds: None).start()
        before = leftovers.windows(ctx)
        leftovers.none_new(ctx, before, 0)
        ctx.rows = ctx.rows * 2
        leftovers.none_new(ctx, before, 0)
        ctx.rows = []            # one that was there before may go
        leftovers.none_new(ctx, before, 0)
        self.assertEqual(ctx.said, [(True, 'no put.gd window is left open'),
                                    (False, 'no put.gd window is left open; this one is: Settings (putgd-ui)'),
                                    (True, 'no put.gd window is left open')])

    def test_one_that_opens_a_moment_later_is_noticed(self):
        ctx = Desktop(session='wayland', compositor={'kind': 'kwin-script'})
        with patch.object(leftovers.time, 'sleep', lambda seconds: ctx.rows.append({'title': 'Settings', 'wm_class': 'putgd-ui'})):
            leftovers.none_new(ctx, [], 0)
        self.assertEqual([good for good, _ in ctx.said], [False])

    def test_not_checked_is_never_none(self):
        for profile in ({'session': 'wayland'}, {'session': 'wayland', 'compositor': {'kind': 'wayland-toplevels'}, 'at_spi': {'available': False}}):
            ctx = Desktop(**profile)
            leftovers.none_new(ctx, leftovers.windows(ctx), 0)
            self.assertEqual(ctx.said, [])
            self.assertIn('not checked', ctx.notes[0])


if __name__ == '__main__':
    unittest.main()
