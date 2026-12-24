"""The save folders chosen in a dialog: a copy that an earlier upload left there proves nothing."""
import shutil
import subprocess
from types import SimpleNamespace

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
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


class Folio:
    """Omarchy's file window as the pictures of 2026-12-23 show it: Return in the path field only goes to that place."""
    BUTTONS = {'folder': 'Choose', 'open': 'Open', 'save': 'Save'}

    def __init__(self, mode, *, there=('/r', '/r/Chosen folder', '/r/one.png'), button=True, tells=True):
        self.mode, self.there, self.button, self.tells = mode, there, button, tells
        self.path, self.place, self.name = None, '/home', 'Screen-Capture.png' if mode == 'save' else None
        self.on, self.open, self.chosen, self.log = 'name' if mode == 'save' else 'list', True, None, []
        self.profile = {'session': 'wayland', 'dialogs': {'portal_identity': {'pid': 7}, 'backends': {'portal': {
            'chooser': 'folio', 'location_keys': ['Ctrl+L'], 'accept_buttons': self.BUTTONS}}}}

    def keys(self, *keys):
        for key in keys:
            if key == 'Ctrl+L':
                self.on, self.path = 'path', ''
            elif key == 'Return':
                assert self.on == 'path', 'Return anywhere else would accept'
                if self.path in self.there:
                    self.place, self.path, self.on = self.path, None, 'list'

    def write(self, words):
        setattr(self, self.on, words)

    def accessible(self, query):
        if query.get('role') == 'push button':
            return [{'rect': [900, 600, 90, 36]}] if self.button and query['name'] == '*' + self.BUTTONS[self.mode] + '*' else []
        fields = [n for n in ({'text': self.path, 'rect': [40, 50, 800, 38]}, {'text': self.name, 'rect': [20, 600, 650, 38]}) if n['text'] is not None]
        if 'text' in query:
            return [n for n in fields if n['text'] == query['text'].rstrip('*')]
        if query.get('states') == {'editable': True}:
            return fields
        return [{'name': 'x'}] if self.tells and query.get('name') == self.place.rsplit('/', 1)[1] else []

    def geometry(self, _window):
        return {'x': 0, 'y': 0, 'width': 1000, 'height': 700}

    def click_at(self, x, y, head=0):
        self.log.append((x, y))
        if x < 700:
            self.on = 'name'
        else:
            self.open, self.chosen = False, self.place + '/' + self.name if self.mode == 'save' else self.place

    def wait(self, look, words, **_):
        if not (answer := look()):
            raise RecipeFailed('timeout: ' + words)
        return answer

    def blocked(self, words, **_):
        raise RecipeBlocked(words)

    def focus(self, *_, **__): pass
    def frame(self, *_, **__): pass
    def note(self, words): self.log.append(words)


@pytest.mark.parametrize('mode, path, clicks', [('folder', '/r/Chosen folder', [(945, 618)]), ('open', '/r/one.png', [(945, 618)]),
                                                ('save', '/r/new copy.png', [(345, 619), (945, 618)])])
def test_omarchys_file_window_takes_the_typed_place_only_with_its_button(monkeypatch, mode, path, clicks):
    monkeypatch.setattr(dialogs, 'enter_text', lambda ctx, words: ctx.write(words))
    ctx = Folio(mode)
    dialogs._input(ctx, 'portal', path, mode, lambda: {'open': ctx.open})
    assert (ctx.chosen, [at for at in ctx.log if isinstance(at, tuple)]) == (path, clicks)
    ctx = Folio(mode, tells=False)      # a dialog that names no places is still used, and the result is judged from what put.gd got
    dialogs._input(ctx, 'portal', path, mode, lambda: {'open': ctx.open})
    assert ctx.chosen == path


@pytest.mark.parametrize('how, words', [(dict(there=()), 'did not go to the typed place'), (dict(button=False), 'has no single button')])
def test_a_file_window_that_does_otherwise_stops_the_check(monkeypatch, how, words):
    monkeypatch.setattr(dialogs, 'enter_text', lambda ctx, words: ctx.write(words))
    for mode, path in (('folder', '/r/Chosen folder'), ('save', '/r/new copy.png')):
        ctx = Folio(mode, **how)
        with pytest.raises(RecipeBlocked, match=words):
            dialogs._input(ctx, 'portal', path, mode, lambda: {'open': ctx.open})
        assert ctx.open


def test_omarchys_profile_names_the_buttons_of_its_file_window():
    import json
    from pathlib import Path
    file = Path(dialogs.__file__).parents[1] / 'profiles/omarchy-hyprland-wayland.d/dialogs.json'
    portal = json.loads(file.read_text())['dialogs']['backends']['portal']
    assert portal['chooser'] == 'folio' and portal['accept_buttons'] == Folio.BUTTONS


def test_nixos_has_gtks_file_window_and_none_of_omarchys_buttons():
    from tools.lab.surface_driver.profiles import load_profile
    nixos, mint = (load_profile(name)['dialogs']['backends'] for name in ('nixos-hyprland-wayland', 'mint-cinnamon-x11'))
    # The same portal as on Mint (xdg-desktop-portal-gtk), but it opens on "Recent"; Mint's one other line is about X11.
    ways = ('geometry_accessible', 'folder_first_keys', 'folder_accept_keys')
    assert {key: value for key, value in nixos['portal'].items() if key not in ways} == {key: value for key, value in mint['portal'].items() if key not in ways}
    assert (nixos['portal']['folder_first_keys'], nixos['portal']['folder_accept_keys']) == (['Alt+Home'], [])
    assert 'accept_buttons' not in nixos['portal'] and nixos['fallback'] == mint['fallback']
    assert load_profile('omarchy-hyprland-wayland')['dialogs']['backends']['portal']['chooser'] == 'folio'


def test_gnomes_file_window_is_accepted_with_its_select_button_on_both_gnomes():
    # Return only marked the typed picture in GNOME's file window, and "Select" waited to be pressed (Fedora, 2026-12-23).
    from tools.lab.surface_driver.profiles import load_profile
    for name in ('ubuntu-gnome-wayland', 'fedora-gnome-wayland'):
        portal = load_profile(name)['dialogs']['backends']['portal']
        assert (portal['chooser'], portal['folder_accept_keys'], portal['open_accept_keys']) == ('gnome', ['Alt+S'], ['Alt+S'])


class Gtk(Folio):
    """GTK 3's file window for a folder (gtkfilechooserwidget.c 3.24): Select is off in "Recent" until a real folder is shown, and Return is Select."""
    def __init__(self, settings, *, recent):
        super().__init__('folder')
        self.profile['dialogs']['backends']['portal'] = settings
        self.place = None if recent else '/home'

    def keys(self, *keys):
        for key in keys:
            self.log.append(key)
            if key == 'Alt+Home':
                self.place, self.path, self.on = '/home', None, 'list'
            elif key == 'Ctrl+L':
                # Pressed in the field it takes the field away again.
                self.on, self.path = ('list', None) if self.on == 'path' else ('path', '')
            elif key == 'Return' and self.on == 'path' and self.place and self.path in self.there:
                self.open, self.chosen = False, self.path
            elif key == 'Alt+S':
                self.on = 'search'


@pytest.mark.parametrize('recent', [True, False])
def test_gtks_file_window_goes_to_a_real_place_before_a_folder_is_typed(monkeypatch, recent):
    from tools.lab.surface_driver.profiles import load_profile
    monkeypatch.setattr(dialogs, 'enter_text', lambda ctx, words: ctx.write(words))
    settings = load_profile('nixos-hyprland-wayland')['dialogs']['backends']['portal']
    ctx = Gtk(settings, recent=recent)
    dialogs._input(ctx, 'portal', '/r/Chosen folder', 'folder', lambda: {'open': ctx.open})
    assert ctx.chosen == '/r/Chosen folder' and 'Alt+S' not in ctx.log
    # What happened on 2026-12-23: from "Recent" nothing was chosen, and Alt+S opened the search.
    ctx = Gtk({**settings, 'folder_first_keys': [], 'folder_accept_keys': ['Alt+S']}, recent=recent)
    dialogs._input(ctx, 'portal', '/r/Chosen folder', 'folder', lambda: {'open': ctx.open})
    assert (ctx.chosen, ctx.on) == ((None, 'search') if recent else ('/r/Chosen folder', 'path'))
    # A folder that isn't there is not chosen, and the caller sees the window still open.
    ctx = Gtk(settings, recent=recent)
    dialogs._input(ctx, 'portal', '/r/no such folder', 'folder', lambda: {'open': ctx.open})
    assert ctx.open and ctx.chosen is None


DESKTOPS, PUTGDS = {'role': 'dialog', 'owned': False, 'rect': [5, 5, 9, 9]}, {'role': 'dialog', 'owned': True, 'rect': None}


@pytest.mark.parametrize('nodes, right', [
    ([DESKTOPS, PUTGDS], True),                                         # Debian, NixOS and Omarchy, 2026-12-23
    ([DESKTOPS, dict(PUTGDS, rect=[1, 1, 9, 9])], False),               # both on the screen
    ([PUTGDS], False)])                                                 # put.gd's own one, in a place nobody can tell
def test_put_gds_window_that_is_never_drawn_is_not_the_dialog(monkeypatch, nodes, right):
    def expect(condition, words):
        if not condition:
            raise RecipeFailed(words)
    states = [{'open': True, 'backend': 'portal', 'title': 'T'}, {'open': False}]
    ctx = SimpleNamespace(view=lambda *_: None, expect=expect, frame=lambda *_: None, accessible=lambda query: nodes, wait=lambda look, words, **_: look() or expect(False, words),
                          call=lambda method, what: (states.pop(0) if len(states) > 1 else states[0]) if what['action'] == 'inspect' else None)

    class Seen(Exception):
        pass

    def look(ctx, breaks, whose, heals, **_):
        whose()
        raise Seen
    monkeypatch.setattr(dialogs.in_turn, 'look', look)
    monkeypatch.setattr(dialogs.in_turn, 'found', lambda ctx, **what: None)
    with pytest.raises(Seen if right else RecipeFailed):
        dialogs._whose(ctx, 'portal', {'folder': '/f'})


@pytest.mark.parametrize('kind, paste, mode, wrote', [
    ('toplevel-pixels', True, 'open', [('enter', '"/r/a.png"')]),     # Budgie, 2026-12-23 (#3303)
    ('toplevel-pixels', True, 'folder', [('enter', '"/r/a.png"')]),
    ('toplevel-pixels', False, 'save', [('type', '"/r/a.png"')]),
    ('kwin', True, 'open', [('enter', '/r/a.png')]),
    ('kwin', False, 'save', [('type', '!/r/a.png'), 'Home', 'Delete'])])     # Debian, the same day
def test_qts_list_of_files_does_not_lie_over_put_gds_own_file_window(monkeypatch, kind, paste, mode, wrote):
    did = []
    monkeypatch.setattr(dialogs, 'enter_text', lambda ctx, words: did.append(('enter', words)))
    monkeypatch.setattr(dialogs, '_frame', lambda *_: None)
    ctx = SimpleNamespace(profile={'compositor': {'kind': kind}, 'dialogs': {'backends': {'fallback': {}}}}, type_text=lambda words: did.append(('type', words)),
                          click=lambda *_, **__: None, keys=lambda *keys: did.extend(keys))
    dialogs._typed(ctx, 'fallback', '/r/a.png', mode, paste=paste)
    assert did == ['Ctrl+A', *wrote]
