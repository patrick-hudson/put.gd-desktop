"""The save folders chosen in a dialog: a copy that an earlier upload left there proves nothing."""
import shutil
import subprocess
from types import SimpleNamespace

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.surface_driver.api import RecipeFailed
from tools.lab.surface_driver.recipes import dialogs


@pytest.mark.parametrize('there', [0, 1])
def test_only_a_new_copy_counts(tmp_path, monkeypatch, there):
    sent, folder = tmp_path / 'Sent', tmp_path / 'Chosen folder root' / 'text'
    sent.mkdir()
    (sent / 'text.txt').write_text('words')
    if there:
        folder.mkdir(parents=True)
        (folder / 'text.txt').write_text('words')
    saves = []

    def call(method, params):
        if method == 'upload.files' and saves:
            folder.mkdir(parents=True, exist_ok=True)
            shutil.copy(params['paths'][0], folder / 'text-new.txt')
        return {'operationId': 'one'} if method == 'upload.files' else {'state': 'completed'}

    def expect(condition, words):
        if not condition:
            raise RecipeFailed(words)

    def shell(script):
        done = subprocess.run(['sh', '-c', script], capture_output=True, text=True)
        return dict(returncode=done.returncode, stdout=done.stdout)
    ctx = SimpleNamespace(call=call, expect=expect, shell=shell, wait=lambda look, words, timeout: expect(look(), words))
    monkeypatch.setattr(dialogs.in_turn, 'found', lambda ctx, **what: None)
    lands = lambda: dialogs._lands(ctx, {'profile_id': 'x'}, str(sent), 'text', str(folder), 'the text file is saved there')
    with pytest.raises(RecipeFailed, match='the text file is saved there'):
        lands()
    saves.append(True)
    lands()
