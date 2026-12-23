"""put.gd's main window among other things on the desktop: the desktop's button order, a picture from the file manager, and a resident that doesn't answer.

Guests only: a desktop setting is changed and put back, and put.gd's own resident is stopped for some seconds.
"""
from __future__ import annotations

import functools
import glob
import io
import json
import re
import shlex
import time
from contextlib import contextmanager, nullcontext

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import RecipeFailed, Stopped, beside_the_failure, recipe
from tools.lab.surface_driver.fixtures.base import Scope
from tools.lab.surface_driver.fixtures.resident import identity
from . import editor, history, in_turn

ONE = {'owned': True, 'visible': True, 'showing': True}
# ctx.shell has the run's private folders. These are the desktop's own.
NATIVE = 'XDG_CONFIG_HOME="$HOME/.config" XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" gsettings '
# What the user chose, or nothing where the desktop's own first value holds: that one depends on the desktop's name and isn't written back.
CHOSEN = NATIVE.removesuffix('gsettings ') + '''python3 -c "
from gi.repository import Gio
value = Gio.Settings.new('{}').get_user_value('button-layout')
print('' if value is None else value.get_string())"'''


@contextmanager
def _guest(ctx):
    if ctx.placement not in ('boat', 'guest') or not ctx.profile.get('guest') or ctx.target.physical:
        ctx.blocked('this check changes the desktop it runs on, so it needs a disposable guest')
    scope = Scope(ctx)
    scope.initialize()
    try:
        yield scope
    finally:
        ctx.expect(not (errors := scope.close()), 'the desktop is as it was: ' + str(errors))


def _done(ctx, script, what, **options):
    ctx.expect(ctx.shell(script, **options)['returncode'] == 0, what)


def _buttons(ctx):
    """Where the window's own buttons are drawn: LEFT and RIGHT of its middle, each from left to right."""
    box = ctx.geometry('history')
    middle, found = box['x'] + box['width'] / 2, []
    for name in ('Minimize', 'Maximize', 'Restore', 'Close window'):
        for node in ctx.accessible({**ONE, 'pid': box['pid'], 'name': name, 'role': 'push button'}):
            if node.get('coordinate_space') == 'window-relative':
                ctx.blocked('the buttons have no place on the desktop')
            if node.get('rect') and node['rect'][1] < box['y'] + 80:
                found.append((node['rect'][0] + node['rect'][2] / 2, name))
    found.sort()
    return [[name for x, name in found if x < middle], [name for x, name in found if x >= middle]]


@contextmanager
def _session_settings(ctx, scope):
    """put.gd reads the settings of the desktop itself: this run's folders have their own copy, which nothing writes."""
    config, runtime = '"$XDG_CONFIG_HOME/dconf"', '"$XDG_RUNTIME_DIR/dconf"'
    put_back = ('; '.join('if test -L {0}; then rm {0}; fi; if test -e {0}.own; then mv -T {0}.own {0}; fi'.format(place) for place in (config, runtime)))
    scope.defer("this run's own copy of the desktop's settings", lambda: _done(ctx, put_back, "this run has its own copy of the settings again", cleanup=True), guest_only=True)
    _done(ctx, 'set -eu; test "$XDG_CONFIG_HOME" != "$HOME/.config"; test "$XDG_RUNTIME_DIR" != "$PIPEWIRE_RUNTIME_DIR"; '
          'test -d "$HOME/.config/dconf"; mkdir -p "$PIPEWIRE_RUNTIME_DIR/dconf"; '
          + '; '.join('if test -e {0}; then mv -T {0} {0}.own; fi; ln -sT "{1}" {0}'.format(place, own) for place, own in
                      ((config, '$HOME/.config/dconf'), (runtime, '$PIPEWIRE_RUNTIME_DIR/dconf'))), "put.gd reads the desktop's own settings")
    yield


# KWin's letters for the buttons, as its own Window Decorations page writes them. Its file gets its own bytes back at the end.
KWIN = 'set -eu; kwinrc="$HOME/.config/kwinrc"; '
KWIN_READS = '; XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" gdbus call --session --dest org.kde.KWin --object-path /KWin --method org.kde.KWin.reconfigure >/dev/null'


def _kwin_buttons(ctx, scope):
    """Plasma's own setting. The answer sets it: the letters on the left and on the right."""
    kept, link = shlex.quote(scope.root + '/kwinrc'), '"$XDG_CONFIG_HOME/kwinrc"'
    _done(ctx, KWIN + 'touch "$kwinrc"; cp -p "$kwinrc" ' + kept, "the desktop's window settings are kept")
    scope.defer("the desktop's window buttons", lambda: _done(ctx, KWIN + 'cp -p ' + kept + ' "$kwinrc"' + KWIN_READS, 'the buttons of the desktop are back', cleanup=True),
                priority=10, guest_only=True)
    # put.gd reads the file in this run's folder, which nothing writes: show it the desktop's.
    scope.defer("this run's own window settings", lambda: _done(
        ctx, 'set -eu; if test -L {0}; then rm {0}; fi; if test -e {0}.own; then mv -T {0}.own {0}; fi'.format(link), 'this run has its own window settings again',
        cleanup=True), priority=20, guest_only=True)
    _done(ctx, 'set -eu; if test -e {0}; then mv -T {0} {0}.own; fi; ln -sT "$HOME/.config/kwinrc" {0}'.format(link), "put.gd reads the desktop's own window settings")

    def set_to(left, right):
        write = 'XDG_CONFIG_HOME="$HOME/.config" kwriteconfig6 --file kwinrc --group org.kde.kdecoration2 --key '
        _done(ctx, KWIN + write + 'ButtonsOnLeft ' + shlex.quote(left) + '; ' + write + 'ButtonsOnRight ' + shlex.quote(right) + KWIN_READS,
              'the desktop has the buttons at ' + left + ':' + right)
    return set_to


def _new_window(ctx):
    """Close the window and open it again: another process, which reads the settings anew."""
    pid = int(ctx.geometry('history')['pid'])
    ctx.focus('history')
    ctx.keys('Alt+F4')
    ctx.wait(lambda: ctx.shell('test -e /proc/%d' % pid)['returncode'], "the window's process has ended", timeout=20)
    ctx.view('ui.show', {'view': 'history'})
    history._wait_window(ctx, 'history')


@recipe('shell.button-layout', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def button_layout(ctx):
    """The buttons of put.gd's window stand where the desktop has them, also after that changes while the window is open: all on the left, all on the right, and only Close."""
    schema = next((name for desktop, name in (
        ('cinnamon', 'org.cinnamon.desktop.wm.preferences'), ('gnome', 'org.gnome.desktop.wm.preferences'),
        ('budgie', 'org.gnome.desktop.wm.preferences')) if desktop in ctx.desktop), None)     # Budgie's Settings write GNOME's key (set_button_style)
    plasma = '-kde-' in ctx.desktop
    if not schema and not plasma:
        ctx.blocked("this check knows no setting for the window buttons of this desktop")
    with _guest(ctx) as scope:
        if plasma:
            set_to = _kwin_buttons(ctx, scope)
            settings, values = nullcontext(), (('', 'I'), ('XIA', ''), ('M', 'IAX'), ('', 'X'))
        else:
            key = ' ' + schema + ' button-layout '
            old = ctx.shell(NATIVE + 'get' + key)
            ctx.expect(old['returncode'] == 0 and ':' in old['stdout'], 'the desktop says where its window buttons are')
            chosen = ctx.shell(CHOSEN.format(schema))
            ctx.expect(chosen['returncode'] == 0, 'the desktop says whether its user chose that')
            back = 'set' + key + shlex.quote(chosen['stdout'].strip()) if chosen['stdout'].strip() else 'reset' + key

            def set_to(value):
                _done(ctx, NATIVE + 'set' + key + shlex.quote(value), 'the desktop has the buttons at ' + value)
            scope.defer("the desktop's window buttons", lambda: _done(ctx, NATIVE + back, 'the buttons of the desktop are back', cleanup=True),
                        priority=10, guest_only=True)
            settings, values = _session_settings(ctx, scope), ((':minimize',), ('close,minimize,maximize:',), (':minimize,maximize,close',), ('appmenu:close',))
        with settings:
            set_to(*values[0])
            ctx.view('ui.show', {'view': 'history'})
            _new_window(ctx)
            ctx.wait(lambda: _buttons(ctx) == [[], ['Minimize']], 'the window begins with one button on the right')
            # Red: each is looked at while the desktop still has the one before.
            for value, (wanted, shows) in zip(values[1:], (
                    ([['Close window', 'Minimize', 'Maximize'], []], 'Close, Minimize and Maximize stand on the left, in this order'),
                    ([[], ['Minimize', 'Maximize', 'Close window']], 'Minimize, Maximize and Close stand on the right, in this order'),
                    ([[], ['Close window']], 'only Close is there, on the right'))):
                def drawn():
                    try:
                        ctx.wait(lambda: _buttons(ctx) == wanted, shows, timeout=8)
                    finally:
                        in_turn.found(ctx, the_desktop_was_set_to=':'.join(value), on_the_left_and_on_the_right=_buttons(ctx))
                in_turn.act(ctx, lambda: set_to(*value), drawn, shows=shows, kept=in_turn.SCREEN)
            # A button in its new place works.
            history._click_history_node(ctx, {'name': 'Close window', 'role': 'push button'})
            ctx.wait(lambda: not history._main_windows(ctx), 'the button closes the window')
    ctx.view('ui.show', {'view': 'history'})
    in_turn.end(ctx)


def _picture():
    """A picture that is no other one, pixel for pixel, and whose small preview is dark.

    Omarchy's Folio draws the preview right beside the name, and the name is read off the screen. A colourful one was read as letters of it:
    "waljdropped.png" (2026-12-23). What is as dark as this counts as empty there. The bright colours are single pixels, which no preview shows.
    """
    from tools.lab.surface_driver.catalog import image_modules

    def colour(x, y):
        odd = (x // 40 + y // 40) % 2
        if x % 40 == 12 and y % 40 == 22:
            return x * 255 // 320, y * 255 // 200, 200 if odd else 40
        return y * 60 // 200, 20 if odd else 0, x * 255 // 320
    image = image_modules()[0].new('RGB', (320, 200))
    image.putdata([colour(x, y) for y in range(200) for x in range(320)])
    written = io.BytesIO()
    image.save(written, 'PNG')
    return image, written.getvalue()


def _beside(ctx, box, icon, button):
    """The point at the height of ICON where a drag has left the window BOX: on the side of BUTTON where there is room, or else at its right.

    GNOME's file manager opens a folder that a drag rests on: straight up to put.gd's button the drag crosses the path at the top of the
    window, which went to the folder / and lost the picture (2026-12-23).
    """
    scale = 1 if ctx.profile['session'] == 'x11' else box.get('scale', 1)
    left = (box['x'] - box.get('screen_x', 0)) * scale
    right = left + box['width'] * scale
    room = right + 40 < ctx.target.capture_image(box.get('head', 0)).width and not (button[0] < left and left >= 20)
    return (round(right + 20) if room else max(0, round(left - 20)), icon[1])


def _file(ctx, scope, role, name, manager, button):
    """Where the file NAME is in the file manager: (the window, the point, the points a drag to BUTTON leaves the window by)."""
    from .outcomes import _drawn_file, _node_point
    if manager.get('files') == 'drawn':     # Omarchy's Folio names no file to other programs: its name is read off the screen
        try:
            box, icon = _drawn_file(ctx, scope, role, name, manager)
        except Stopped:
            raise
        except RecipeFailed:
            with beside_the_failure(ctx, 'what the file manager showed then'):
                ctx.frame('name-not-read')
            raise
        # Whether it opens a folder under a drag isn't known. Its path is at the top too, and the way at the side does no harm.
        return box, icon, [_beside(ctx, box, icon, button)]
    nodes = ctx.wait(lambda: [n for n in ctx.accessible({**ONE, 'name': glob.escape(name) + '*', **manager.get('accessible', {})})
                              if n.get('rect') and min(n['rect'][2:]) > 0], 'the picture is visible in ' + manager['process'], timeout=30)
    box, icon = _node_point(ctx, role, min(nodes, key=lambda n: n['rect'][2] * n['rect'][3]))
    return box, icon, [_beside(ctx, box, icon, button)] if manager.get('opens_under_a_drag') else []


def _close_manager(ctx, role, folder):
    """Close the file manager's window that shows FOLDER, if there is one."""
    shown = lambda: ctx.windows({'title': re.escape(folder)})
    if not shown():
        return
    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':      # Alt+F4 does nothing there, see _closes() (#3430)
        window = 'address:' + ctx.geometry(role)['window_id']
        editor._hyprland(ctx, 'close({window="%s"})' % window, 'closewindow ' + window)
    else:
        ctx.focus(role, raise_window=True)
        ctx.keys('Alt+F4')
    ctx.wait(lambda: not shown(), 'the file manager is closed again', timeout=15)


@recipe('shell.drop-image', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def drop_image(ctx):
    """A picture dragged from the desktop's file manager onto put.gd's edit button opens in the editor, pixel for pixel."""
    from .dialogs import _editor_ready
    from .shell_menus import EDIT
    manager = ctx.profile.get('file_manager')
    if not manager:
        ctx.blocked('this check knows no file manager on this desktop')
    with _guest(ctx) as scope:
        picture, data = _picture()
        folder, name = 'pictures-' + re.sub('[^a-z0-9]', '', scope.token.lower())[:8], 'dropped.png'
        scope.write(scope.root + '/' + folder + '/' + name, data)
        settings = ctx.call('settings.get')['document']
        scope.defer("put.gd's settings", lambda: scope.save(settings), priority=40, guest_only=True)
        scope.patch({'actions': {'edit': {'destination': 'local', 'profileId': None}}, 'archive': {'keepUploads': True}})
        ctx.view('ui.show', {'view': 'history'})
        history._wait_window(ctx, 'history')
        if manager.get('quit'):
            ctx.shell(shlex.join(manager['quit']))
        scope.launch(manager['command'] + [scope.root + '/' + folder], name='file-manager')
        role, windows = 'drop-file-manager', ctx.profile.get('windows', {})
        ctx.profile['windows'] = {**windows, role: {'title': re.escape(folder), **manager.get('window', {})}}
        scope.defer('file manager input role', lambda: ctx.profile.__setitem__('windows', windows))

        scope.defer('file manager window', lambda: _close_manager(ctx, role, folder), priority=100, guest_only=True)
        history._wait_window(ctx, role)

        def places():
            """Where the picture is, and the edit button if the file manager doesn't cover it."""
            _, _, button = history._window_node(ctx, 'history', EDIT)
            box, icon, ctx.leaves_at = _file(ctx, scope, role, name, manager, button)
            covered = all(box[at] - 10 <= value < box[at] + box[size] + 10 for value, at, size in zip(button, ('x', 'y'), ('width', 'height')))
            return icon, None if covered else button
        ctx.focus(role, raise_window=False)
        if manager.get('view_keys'):
            ctx.keys(*manager['view_keys'])
        icon, button = places()
        for half in ('Super+Right', 'Super+Left'):
            if not button:
                ctx.focus(role, raise_window=False)
                ctx.keys(half)
                time.sleep(2)
                icon, button = places()
        if not button:
            ctx.blocked("the file manager covers put.gd's edit button on both halves of the screen")
        edits = lambda: [op['id'] for op in ctx.call('operation.recent')['operations'] if op['action'] == 'edit']
        before, shows = edits(), 'the editor opens with the dropped picture'

        def close_editors():
            for one in edits():
                if one not in before:
                    ctx.cli('editor.cancel', json.dumps({'id': one}))   # one that is gone already is no fault, and mustn't hide the real one
        scope.defer('the editor of the dropped picture', close_editors, priority=110, guest_only=True)

        def opened():
            new = []
            try:
                ctx.wait(lambda: new.extend(one for one in edits() if one not in before) or new, shows)
            finally:
                in_turn.found(ctx, editors_opened=len(new))
            ctx.expect(len(new) == 1 and _editor_ready(ctx, new[0])['phase'] == 'editing', 'one editor is open')
            copy = scope.root + '/as-opened.png'
            ctx.call('editor.saveCopy', {'id': new[0], 'path': copy})
            image = seen.picture(ctx, copy)
            in_turn.picture(ctx, 'as-opened', image)
            ctx.expect(image.size == picture.size and max(max(abs(a - b) for a, b in zip(one, other)) for one, other in zip(image.getdata(), picture.getdata())) <= 4,
                       'the editor has the picture from the file manager, pixel for pixel')
        # On Budgie nothing opened once, and no picture showed whether the file was on its way (#3419).
        held = lambda: in_turn.picture(ctx, 'just-before-the-drop', seen.screen(ctx))
        ctx.focus(role, raise_window=False)
        ctx.frame('two-windows')
        # Red: looked at before the drag.
        in_turn.act(ctx, lambda: (ctx.focus(role, raise_window=False), ctx.drag(icon, button, steps=40, leaves=True, held=held,
                                                                                          through=[(x, y) for x, _ in ctx.leaves_at for y in (icon[1], button[1])])), opened, shows=shows)
        ctx.frame('after')
    in_turn.end(ctx)


TITLE = r'^Error — put\.gd$'
SAVING = 'Still saving window state. Your draft is open. Try closing the window again.'
TOO_LONG = 'Closing took too long. Your draft is still open. Try closing the window again.'
UNSAVED = 'Save or clear unfinished credentials in Destinations before taking a screen capture.'


def _closes(ctx):
    """How a person makes put.gd's window larger or smaller and closes it here: (CHANGE, CLOSE), each a call that asks put.gd nothing.

    A Hyprland desktop has the keys its owner chose. NixOS's guest has none of the usual ones: Super+Up and Alt+F4 did nothing there
    (#3391). So the window gets the commands that such keys give. A tiled window has no size of its own and floats first."""
    if (ctx.profile.get('compositor') or {}).get('kind') != 'hyprctl':
        # Cinnamon tiles with Super+Up, and the window on the screen stayed as it was (2026-12-22): its key for maximizing is Alt+F10.
        larger = 'Alt+F10' if ctx.profile.get('notification_server') == 'cinnamon' else 'Super+Up'
        return tuple(functools.partial(ctx.key_drawn, key, 0, lambda image: True) for key in (larger, 'Alt+F4'))
    address = ctx.geometry('history')['window_id']
    window = 'address:' + address
    size = lambda: next(w['size'] for w in editor._all_windows(ctx) if w['address'] == address)

    def change():
        before = size()
        width, height = before[0] - 120, before[1] - 80
        editor._hyprland(ctx, 'float({action="enable",window="%s"})' % window, 'setfloating ' + window)
        editor._hyprland(ctx, 'resize({x=%d,y=%d,window="%s"})' % (width, height, window), 'resizewindowpixel exact %d %d,%s' % (width, height, window))
        ctx.wait(lambda: size() != before, "put.gd's window has another size", timeout=3)
    return change, lambda: editor._hyprland(ctx, 'close({window="%s"})' % window, 'closewindow ' + window)


@recipe('confirm.in-app-notices', needs=('destinations',), destinations=('local',), desktop_drawn=True, timeout=400, red=in_turn.red)
@in_turn.check
def in_app_notices(ctx):
    """put.gd's window says why it doesn't close or capture: its last change isn't saved yet, closing took too long, and a key was typed but not saved.

    The first two need a resident that doesn't answer, so it stands still for seven seconds. While it does, only the keyboard is used and nothing is asked.
    A fourth notice, about a draft that can't be restored, can't come up: a window state that would fail there is refused before it is stored.
    """
    from . import destinations
    from .settings_input import field_click
    with _guest(ctx) as scope:
        windows = ctx.profile.get('windows', {})
        ctx.profile['windows'] = {**windows, 'errorNotice': {'title': TITLE}}
        scope.defer('the window of a notice', lambda: ctx.profile.__setitem__('windows', windows))
        shown = lambda words: bool(ctx.accessible({**ONE, 'name': glob.escape(words) + '*'}))

        def says(words, test=None):
            def look():
                ctx.wait(lambda: shown(words), test or 'the window says: ' + words, timeout=8)
                ctx.expect(history._main_windows(ctx), 'the window is still open')
            return look

        def closed_while_stopped(changed):
            """The window is told to close while the resident stands still, right after it got another size (CHANGED) or with nothing left to save."""
            ctx.view('ui.show', {'view': 'history'})
            history._wait_window(ctx, 'history')
            ctx.focus('history')
            time.sleep(3)       # what the window had to save is saved
            resident, (change, close) = identity(scope)['pid'], _closes(ctx)
            try:
                _done(ctx, 'kill -STOP %d' % resident, 'the resident stands still')
                if changed:
                    change()
                    time.sleep(1)
                close()
                time.sleep(7)
            finally:
                _done(ctx, 'kill -CONT %d' % resident, 'the resident goes on', cleanup=True)

        def answered(words):
            """Close on the notice."""
            ctx.click('text:Close', window='errorNotice')
            ctx.wait(lambda: not shown(words), 'the notice is closed')
        for changed, words in ((True, SAVING), (False, TOO_LONG)):
            # Red: looked at before the window was told to close.
            in_turn.act(ctx, lambda: closed_while_stopped(changed), says(words), shows='the window says: ' + words, kept=in_turn.SCREEN)
            answered(words)
        ctx.focus('history')
        if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
            _closes(ctx)[1]()
        else:
            ctx.keys('Alt+F4')
        ctx.wait(lambda: not history._main_windows(ctx), 'the window closes now, as the notice said', timeout=15)

        destinations._open(ctx)
        captures = lambda: {o['id'] for o in ctx.call('operation.recent')['operations']}
        before = captures()

        def pressed():
            ctx.use_catalog('destinations', '09-stored-credential-hint')
            if ctx.profile.get('session') == 'wayland':
                field_click(ctx, 'credentialAccessKey')
            else:
                destinations._click(ctx, 'credentialAccessKey')
            ctx.type_text('lab' + scope.token[:10])
            history._click_history_node(ctx, {'name': 'Capture region'})
        # The list of signed passes takes no text with put.gd's own word for a login.
        unsaved = 'the window says to save or clear the unfinished login in Destinations before a capture'
        in_turn.act(ctx, pressed, says(UNSAVED, unsaved), shows=unsaved, kept=in_turn.SCREEN)
        ctx.expect(captures() == before, 'no capture was started')
        answered(UNSAVED)
    in_turn.end(ctx)
