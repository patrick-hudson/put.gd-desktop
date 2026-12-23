#!/usr/bin/env python3
"""Which lines of the log tell the wall's watchdog that the graphics chip was reset."""
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import wall_vnc_watchdog  # noqa: E402


class Resets(unittest.TestCase):
    def seen(self, line):
        with mock.patch.object(wall_vnc_watchdog.subprocess, 'run', return_value=SimpleNamespace(stdout='before\n%s\nafter\n' % line)):
            return wall_vnc_watchdog.resets_since(0)

    def test_each_message_of_kwin_and_the_kernel_counts(self):
        for line in ('A graphics reset attributable to the current GL context occurred.', 'A graphics reset not attributable to the current GL context occurred.',
                     'A graphics reset of an unknown cause occurred.', 'i915 0000:00:02.0: [drm] GPU HANG: ecode 9:1:85dffffb', 'i915: context reset due to GPU hang'):
            with self.subTest(line):
                self.assertTrue(self.seen(line))

    def test_the_watchdogs_own_line_does_not(self):
        watchdog = wall_vnc_watchdog.Watchdog(stale=300, grace=0, max_backoff=0, now=lambda: 0)
        watchdog.reset_logged()
        self.assertFalse(self.seen('restarting w0vncserver.service: ' + watchdog.reason()))


if __name__ == '__main__':
    unittest.main()
