#!/usr/bin/env python3
"""Review recipe contracts: kept-time arithmetic and the target-side verifier. Not acceptance evidence."""
from __future__ import annotations

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
import json
import os
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.context import DriverContext
from tools.lab.surface_driver.fixtures import recordings
from tools.lab.surface_driver.recipes import dialogs, review


def run_target_python(script, *, timeout):
    source = script.split('\n', 1)[1].rsplit('\n', 2)[0]
    stdout, stderr = StringIO(), StringIO()
    code = 0
    with redirect_stdout(stdout), redirect_stderr(stderr):
        try:
            exec(source, {})
        except SystemExit as error:
            code = error.code
    return {'returncode': code, 'stdout': stdout.getvalue(), 'stderr': stderr.getvalue()}


class ChooserSave(unittest.TestCase):
    def test_review_fixture_forces_owned_chooser_before_recording(self):
        scope = Mock()
        recordings.copy_recording(scope)
        self.assertEqual([call.args[0] for call in scope.ctx.fixture.call_args_list],
                         ['file-dialog-fallback', 'recording'])


    def test_foreign_portal_is_refused_without_review_input(self):
        ctx = Mock()
        ctx.shell.return_value = {'returncode': 0}
        ctx.expect.side_effect = self.assertTrue
        ctx.wait.return_value = {'open': True, 'backend': 'portal'}
        ctx.blocked.side_effect = RecipeBlocked('foreign chooser')
        ctx.call.return_value = {'fileDialog': {'open': True, 'backend': 'portal'}}
        with self.assertRaisesRegex(RecipeBlocked, 'foreign chooser'):
            dialogs.choose_review_copy(ctx, 'current', '/tmp/private/out/a.mp4', output_dir='/tmp/private/out')
        ctx.keys.assert_not_called()
        ctx.type_text.assert_not_called()
        ctx.click.assert_not_called()


    def test_export_fault_restores_owned_working_file_on_input_error(self):
        scope = Mock()
        scope.ctx.fixture.return_value = recordings.Fixture(id='current', output_dir='/tmp/private/out')
        restore = Mock()
        with patch.object(recordings, '_replace_working', return_value=restore), \
             patch.object(dialogs, 'choose_review_copy', side_effect=RuntimeError('chooser failed')):
            with self.assertRaisesRegex(RuntimeError, 'chooser failed'):
                recordings.export_failure(scope)
        restore.assert_called_once_with()


if __name__ == '__main__':
    unittest.main()
