"""Show in folder in Settings: the desktop's file manager opens the folder that holds the file."""
from __future__ import annotations

import json
import re
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import in_turn, settings

FILE_MANAGERS = ('dolphin', 'nautilus', 'nemo', 'folio')
CLOSE = '''import os, signal, sys
from pathlib import Path
pid, started = sys.argv[1:]
stat = Path('/proc', pid, 'stat').read_text().rsplit(')', 1)
name = Path(os.readlink('/proc/' + pid + '/exe')).name
# NixOS runs Dolphin as .dolphin-wrapped.
name = name[1:-8] if name.startswith('.') and name.endswith('-wrapped') else name
if name not in %r or os.stat('/proc/' + pid).st_uid != os.getuid() or stat[1].split()[19] != started:
    raise SystemExit('not the file manager that opened')
os.kill(int(pid), signal.SIGTERM)
''' % (FILE_MANAGERS,)
START = 'import sys; print(open("/proc/%s/stat" % sys.argv[1]).read().rsplit(")", 1)[1].split()[19])'


# The whole path of what the file manager has open: a window's title only has the folder's own name.
OPEN = '''import json, subprocess, sys
from pathlib import Path
from urllib.parse import unquote, urlsplit
name, pid, folder = sys.argv[1:]
def ask(*args):
    done = subprocess.run(['busctl', '--user', '--json=short', *args], capture_output=True, text=True, timeout=10)
    return json.loads(done.stdout)['data'] if done.returncode == 0 else None
if name == 'dolphin':
    said = ask('call', 'org.kde.dolphin-' + pid, '/dolphin/Dolphin_1', 'org.kde.dolphin.MainWindow', 'isUrlOpen', 's', Path(folder).as_uri())
    print(json.dumps(None if said is None else said[0]))
else:
    said = ask('get-property', 'org.freedesktop.FileManager1', '/org/freedesktop/FileManager1', 'org.freedesktop.FileManager1', 'OpenLocations')
    print(json.dumps(None if said is None else [unquote(urlsplit(uri).path).rstrip('/') for uri in said] == [folder]))
'''


def _windows(ctx):
    """The file managers' windows on the desktop, by process."""
    kind = (ctx.profile.get('compositor') or {}).get('kind')
    # Fedora's GNOME has no window list of its own here, and Budgie's names no process: there the accessibility tree says both.
    if ctx.profile['session'] == 'x11' or kind in (None, 'toplevel-pixels', 'wayland-toplevels'):
        rows = [w for w in ctx.windows({'owned': False}) if w['pid']]
        names = ctx.shell('for p in %s; do echo "$p $(cat /proc/$p/comm 2>/dev/null)"; done' % ' '.join(sorted({str(int(w['pid'])) for w in rows})))
        names = dict(line.split(' ', 1) for line in names['stdout'].splitlines() if ' ' in line)
        # The whole name: Nemo's desktop icons are a window of nemo-desktop, which is always there.
        return [{'pid': w['pid'], 'title': w['name'], 'wm_class': names.get(str(int(w['pid'])), '')} for w in rows
                if names.get(str(int(w['pid'])), '') in FILE_MANAGERS]
    seen = ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']
    # The whole word here as well: org.kde.dolphin and org.gnome.Nautilus, but not nemo-desktop or a previewer.
    return [w for w in seen if set(re.split(r'[\s.]+', (w.get('wm_class') or '').lower())) & set(FILE_MANAGERS)]


class Folder:
    """A file manager window put.gd opened. There was none before, so whatever is open at the end is closed, also after the time limit."""

    def __init__(self, ctx):
        self.ctx, self.pid = ctx, None
        if _windows(ctx):
            ctx.blocked('a file manager window is already open on this desktop')
        ctx._fixture_manager.scope.defer('file manager window', self.close, priority=600)

    def shown(self, folder):
        """Wait for one new window that shows this folder."""
        def found():
            windows = [w for w in _windows(self.ctx) if folder in (w.get('title') or '')]
            return windows[0] if len(windows) == 1 else None
        window = self.ctx.wait(found, 'the file manager shows the folder ' + folder, timeout=30)
        self.pid = str(int(window['pid']))
        return window

    def holds(self, window, folder):
        """Whether this window has the folder with this whole path open, as the file manager itself says."""
        name = next(name for name in FILE_MANAGERS if name in window['wm_class'].lower())
        reply = self.ctx.shell(' '.join(['python3 -c', *map(shlex.quote, (OPEN, name, self.pid, folder))]))
        said = json.loads(reply['stdout']) if reply['returncode'] == 0 else None
        if said is None:
            self.ctx.blocked('the file manager does not say which folder it has open')
        return said

    def open(self):
        return any(str(w['pid']) == self.pid for w in _windows(self.ctx))

    def close(self):
        left = {str(int(w['pid'])) for w in _windows(self.ctx) if w['pid']}
        for pid in left:
            started = self.ctx.shell('python3 -c ' + shlex.quote(START) + ' ' + pid)['stdout'].strip()
            self.ctx.shell('python3 -c ' + shlex.quote(CLOSE) + ' ' + pid + ' ' + started)
        if left:
            self.ctx.wait(lambda: not _windows(self.ctx), 'the file manager is closed again', timeout=15)


def _shows(ctx, press, path):
    """The file manager shows this file's folder, by its whole path. A red run looks before Show in folder is pressed."""
    folder, shows = path.rstrip('/').rpartition('/')[0], 'the file manager shows the folder that holds the file'
    ctx.folder = Folder(ctx)

    def seen():
        windows, right = [], False
        try:
            windows = ctx.wait(lambda: _windows(ctx), shows, timeout=30)
            window = ctx.folder.shown(folder.rpartition('/')[2])
            right = ctx.folder.holds(window, folder)
        finally:
            in_turn.found(ctx, file_manager_windows=[window.get('title') for window in windows], it_has_the_whole_path_open=right)
        ctx.expect(right, shows)
    try:
        in_turn.act(ctx, press, seen, shows=shows)
        time.sleep(1)
        ctx.expect(ctx.folder.open(), 'the folder stays open')
        ctx.frame('folder')
    finally:
        ctx.folder.close()


@recipe('advanced.config-file', timeout=240, red=in_turn.red)
@in_turn.check
def config_file(ctx):
    """Show in folder beside the configuration file. Open in editor would start an office suite here, so it isn't pressed."""
    settings.opened(ctx, 3)
    path = settings.get(ctx)['metadata']['path']
    if not settings.call(ctx, 'ui.diagnostics', {'action': 'inspect'})['desktopSupport']['expanded']:
        settings.live_click(ctx, 'desktopSupportDetailsToggle')
    _shows(ctx, lambda: settings.live_click(ctx, 'showConfigInFolder'), path)
    in_turn.end(ctx)


@recipe('diagnostics.show-in-folder', timeout=300, red=in_turn.red)
@in_turn.check
def saved_package(ctx):
    """Show in folder beside a saved diagnostics package."""
    settings.open_package(ctx)
    ctx.wait(lambda: not settings.package(ctx)['uploadTarget']['checking'], 'the upload target is known', timeout=90)
    if settings.package(ctx)['upload']:
        settings.package_click(ctx, 'uploadPackage')
    settings.package_click(ctx, 'savePackage')
    saved = ctx.wait(lambda: settings.package(ctx).get('saved'), 'the package is saved')
    _shows(ctx, lambda: ctx.click('text:Show in folder', window='diagnostics'), saved['path'])
    settings.package_click(ctx, 'closePackage')
    in_turn.end(ctx)
