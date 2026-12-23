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


@pytest.mark.parametrize('session, clicked', [('wayland', (300, 450)), ('x11', (200, 300))])
def test_a_button_of_the_desktops_dialog_is_clicked_in_that_window(session, clicked):
    """As a part of the desktop's panels it was refused: the window over it was the dialog itself (Aurora and Mint, 2026-12-22)."""
    did, places = [], [[150, 280, 100, 40]]

    def blocked(words):
        raise RecipeFailed(words)
    ctx = SimpleNamespace(
        profile={'session': session, 'dialogs': {'portal_identity': {'pid': 7}}}, blocked=blocked, wait=lambda look, words: look(),
        accessible=lambda query: [{'rect': rect} for rect in places + [None]] if query['pid'] == 7 else [],
        geometry=lambda window: {'x': 100, 'y': 100, 'width': 400, 'height': 300, 'scale': 1.5, 'head': 1},
        focus=lambda window, raise_window: did.append(window), note=lambda _words: None, click_at=lambda x, y, head: did.append((x, y, head)))
    dialogs._click_portal(ctx, '*Cancel*')
    assert did == ['portalFileDialog', (*clicked, 1)]
    places[:] = [[0, 0, 50, 20]]
    with pytest.raises(RecipeFailed, match='the button Cancel has no place'):
        dialogs._click_portal(ctx, '*Cancel*')


@pytest.mark.parametrize('chooser, roles, found', [('gnome', ('label', 'filler'), True), ('gnome', ('label', 'frame', 'filler'), True), ('gtk', ('label', 'filler'), False)])
def test_fedoras_file_window_has_no_role_of_its_own(chooser, roles, found):
    """Fedora 45, 2026-12-23: the window was drawn, and the check waited for one that calls itself a window."""
    state = {'open': True, 'backend': 'portal', 'mode': 'save', 'title': 'Save a copy — put.gd'}
    nodes = [{'role': role, 'rect': [n, 0, 9, 9], 'pid': 7} for n, role in enumerate(roles)]

    def wait(look, words, **_):
        value = look()
        if not value:
            raise RecipeFailed(words)
        return value
    ctx = SimpleNamespace(profile={'dialogs': {'backends': {'portal': {'chooser': chooser}}}}, accessible=lambda query: nodes, wait=wait, expect=lambda right, what: None,
                          geometry=lambda role: {'pid': 7}, focus=lambda *_, **__: None, note=lambda text: None, frame=lambda *_, **__: None)
    if found:
        dialogs._ready(ctx, lambda: state, 'portal', 'save')
        assert ctx.profile['dialogs']['portal_identity']['pid'] == 7
    else:
        with pytest.raises(RecipeFailed, match='accessible and drawn'):
            dialogs._ready(ctx, lambda: state, 'portal', 'save')
