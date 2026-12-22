"""put.gd's main window among other things on the desktop: the desktop's button order, a picture from the file manager, and a resident that doesn't answer.

Guests only: a desktop setting is changed and put back, and put.gd's own resident is stopped for some seconds.
"""
from __future__ import annotations

import glob
import io
import json
import re
import shlex
import time
from contextlib import contextmanager

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures.base import Scope
from tools.lab.surface_driver.fixtures.resident import identity
from . import history, in_turn

ONE = {'owned': True, 'visible': True, 'showing': True}
# ctx.shell has the run's private folders. These are the desktop's own.
NATIVE = 'XDG_CONFIG_HOME="$HOME/.config" XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" gsettings '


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
    schema = next((name for desktop, name in (('cinnamon', 'org.cinnamon.desktop.wm.preferences'), ('gnome', 'org.gnome.desktop.wm.preferences')) if desktop in ctx.desktop), None)
    if not schema:
        ctx.blocked("this check knows no setting for the window buttons of this desktop")
    with _guest(ctx) as scope:
        key = ' ' + schema + ' button-layout '
        old = ctx.shell(NATIVE + 'get' + key)
        ctx.expect(old['returncode'] == 0 and ':' in old['stdout'], 'the desktop says where its window buttons are')

        def set_to(value):
            _done(ctx, NATIVE + 'set' + key + shlex.quote(value), 'the desktop has the buttons at ' + value)
        scope.defer("the desktop's window buttons", lambda: _done(ctx, NATIVE + 'set' + key + shlex.quote(old['stdout'].strip()), 'the buttons of the desktop are back', cleanup=True),
                    priority=10, guest_only=True)
        with _session_settings(ctx, scope):
            set_to(':minimize')
            ctx.view('ui.show', {'view': 'history'})
            _new_window(ctx)
            ctx.wait(lambda: _buttons(ctx) == [[], ['Minimize']], 'the window begins with one button on the right')
            # Red: each is looked at while the desktop still has the one before.
            for value, wanted, shows in (('close,minimize,maximize:', [['Close window', 'Minimize', 'Maximize'], []], 'Close, Minimize and Maximize stand on the left, in this order'),
                                         (':minimize,maximize,close', [[], ['Minimize', 'Maximize', 'Close window']], 'Minimize, Maximize and Close stand on the right, in this order'),
                                         ('appmenu:close', [[], ['Close window']], 'only Close is there, on the right')):
                def drawn():
                    try:
                        ctx.wait(lambda: _buttons(ctx) == wanted, shows, timeout=8)
                    finally:
                        in_turn.found(ctx, the_desktop_was_set_to=value, on_the_left_and_on_the_right=_buttons(ctx))
                in_turn.act(ctx, lambda: set_to(value), drawn, shows=shows, kept=in_turn.SCREEN)
            # A button in its new place works.
            history._click_history_node(ctx, {'name': 'Close window', 'role': 'push button'})
            ctx.wait(lambda: not history._main_windows(ctx), 'the button closes the window')
    ctx.view('ui.show', {'view': 'history'})
    in_turn.end(ctx)


def _picture():
    from tools.lab.surface_driver.catalog import image_modules
    image = image_modules()[0].new('RGB', (320, 200))
    image.putdata([(x * 255 // 320, y * 255 // 200, 200 if (x // 40 + y // 40) % 2 else 40) for y in range(200) for x in range(320)])
    written = io.BytesIO()
    image.save(written, 'PNG')
    return image, written.getvalue()


@recipe('shell.drop-image', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def drop_image(ctx):
    """A picture dragged from the desktop's file manager onto put.gd's edit button opens in the editor, pixel for pixel."""
    from .dialogs import _editor_ready
    from .outcomes import _node_point
    from .shell_menus import EDIT
    manager = ctx.profile.get('file_manager')
    if not manager or manager.get('files') == 'drawn':
        ctx.blocked('this check knows no file manager on this desktop whose files can be found')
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

        def close_manager():
            shown = lambda: ctx.windows({'title': re.escape(folder)})
            if shown():
                ctx.focus(role, raise_window=True)
                ctx.keys('Alt+F4')
                ctx.wait(lambda: not shown(), 'the file manager is closed again', timeout=15)
        scope.defer('file manager window', close_manager, priority=100, guest_only=True)
        history._wait_window(ctx, role)

        def places():
            """Where the picture is, and the edit button if the file manager doesn't cover it."""
            _, _, button = history._window_node(ctx, 'history', EDIT)
            nodes = ctx.wait(lambda: [n for n in ctx.accessible({**ONE, 'name': glob.escape(name) + '*', **manager.get('accessible', {})})
                                      if n.get('rect') and min(n['rect'][2:]) > 0], 'the picture is visible in ' + manager['process'], timeout=30)
            box, icon = _node_point(ctx, role, min(nodes, key=lambda n: n['rect'][2] * n['rect'][3]))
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
        ctx.focus(role, raise_window=False)
        ctx.frame('two-windows')
        # Red: looked at before the drag.
        in_turn.act(ctx, lambda: (ctx.focus(role, raise_window=False), ctx.drag(icon, button, steps=40)), opened, shows=shows)
        ctx.frame('after')
    in_turn.end(ctx)


TITLE = r'^Error — put\.gd$'
SAVING = 'Still saving window state. Your draft is open. Try closing the window again.'
TOO_LONG = 'Closing took too long. Your draft is still open. Try closing the window again.'
UNSAVED = 'Save or clear unfinished credentials in Destinations before taking a screen capture.'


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

        def says(words):
            def look():
                ctx.wait(lambda: shown(words), 'the window says: ' + words, timeout=8)
                ctx.expect(history._main_windows(ctx), 'the window is still open')
            return look

        def closed_while_stopped(change):
            """Alt+F4 while the resident stands still, right after a CHANGE of the window or with nothing left to save."""
            ctx.view('ui.show', {'view': 'history'})
            history._wait_window(ctx, 'history')
            ctx.focus('history')
            time.sleep(3)       # what the window had to save is saved
            resident = identity(scope)['pid']
            try:
                _done(ctx, 'kill -STOP %d' % resident, 'the resident stands still')
                if change:
                    ctx.key_drawn(change, 0, lambda image: True)
                    time.sleep(1)
                ctx.key_drawn('Alt+F4', 0, lambda image: True)
                time.sleep(7)
            finally:
                _done(ctx, 'kill -CONT %d' % resident, 'the resident goes on', cleanup=True)

        def answered(words):
            """Close on the notice."""
            ctx.click('text:Close', window='errorNotice')
            ctx.wait(lambda: not shown(words), 'the notice is closed')
        for change, words in (('Super+Up', SAVING), (None, TOO_LONG)):
            # Red: looked at before the window was told to close.
            in_turn.act(ctx, lambda: closed_while_stopped(change), says(words), shows='the window says: ' + words, kept=in_turn.SCREEN)
            answered(words)
        ctx.focus('history')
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
        in_turn.act(ctx, pressed, says(UNSAVED), shows='the window says: ' + UNSAVED, kept=in_turn.SCREEN)
        ctx.expect(captures() == before, 'no capture was started')
        answered(UNSAVED)
    in_turn.end(ctx)
