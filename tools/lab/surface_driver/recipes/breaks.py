"""What a --red run breaks: the thing a person relies on, never the check that looks at it.

Each function runs once, where its recipe calls ctx.break_here(). Only the run's private profile and
put.gd's own processes in it are touched.
"""
from __future__ import annotations

import json
import shlex
import time

from tools.lab.surface_driver.api import RecipeBlocked

FOLDER = '"${XDG_CONFIG_HOME:?}/putgd"'
PRIVATE = '[ "$XDG_CONFIG_HOME" != "$HOME/.config" ] && [ -O ' + FOLDER + ' ] && '


def _done(ctx, script):
    if ctx.shell(script)['returncode']:
        raise RecipeBlocked('the red run could not break the real thing')


def settings_not_saved(ctx):
    """Nothing can be written to put.gd's settings folder, so no change is saved. It ends with the recipe."""
    ctx.fixture('launcher')   # costs nothing, and makes sure that there is a cleanup to join
    ctx._fixture_manager.scope.defer('settings folder writable again', lambda: _writable(ctx), priority=600)
    _done(ctx, PRIVATE + 'chmod 500 ' + FOLDER + ' && ! touch ' + FOLDER + '/probe 2>/dev/null')


def _writable(ctx):
    _done(ctx, PRIVATE + 'chmod 700 ' + FOLDER)


def mend_settings(ctx):
    """Let a recipe put its settings back after settings_not_saved."""
    if getattr(ctx, 'broken', False):
        _writable(ctx)


def other_clipboard(ctx):
    """Another program's text replaces what put.gd copied."""
    time.sleep(1)   # after put.gd's own copy, which arrives a moment after the click
    write_clipboard(ctx, 'copied by another program')


def python(ctx, code, *arguments, timeout=60):
    """Run CODE on the desktop. Its arguments go in over stdin too: anyone could read a signed link in the list of processes."""
    return ctx.shell("python3 - <<'SCRIPT'\nimport json, sys\nsys.argv[1:] = json.loads(" + repr(json.dumps(arguments)) + ')\n' + code + '\nSCRIPT\n', timeout=timeout)


def write_clipboard(ctx, text):
    # The profile names the type: wl-copy guesses it with xdg-mime, which can't in a KDE session without KDE_SESSION_VERSION.
    writer = ctx.profile.get('settings', {}).get('clipboard_write_command') or {
        'wayland': 'wl-copy --type text/plain', 'x11': 'xclip -selection clipboard'}.get(ctx.profile.get('session'))
    if not writer:
        raise RecipeBlocked('this desktop has no clipboard writer')
    _done(ctx, 'printf %s ' + shlex.quote(text) + ' | ' + writer + ' >/dev/null 2>&1')


def window_dies(window):
    """put.gd's window process ends, as in a crash."""
    def broken(ctx):
        pid = str(int(ctx.geometry(window)['pid']))
        _done(ctx, 'tr "\\0" "\\n" < /proc/%s/environ | grep -qxF "XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:?}" && kill -KILL %s' % (pid, pid))
        time.sleep(1)
    return broken


def server_stops(ctx):
    """The loopback server put.gd uploads to goes away."""
    _done(ctx, 'kill -KILL ' + str(int(ctx.fixture('loopback-s3').process['pid'])))
