"""Show in folder in Settings: the desktop's file manager opens the folder that holds the file."""
from __future__ import annotations

import glob
import json
import re
import shlex
import time

from tools.lab.surface_driver.api import DriverFailed, RecipeFailed, recipe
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
errors = []
def ask(*args):
    done = subprocess.run(['busctl', '--user', '--json=short', *args], capture_output=True, text=True, timeout=10)
    if done.returncode == 0:
        return json.loads(done.stdout)['data']
    errors.append(args[4] + ': ' + ' '.join(done.stderr.split())[:200])
if name == 'dolphin':
    said = ask('call', 'org.kde.dolphin-' + pid, '/dolphin/Dolphin_1', 'org.kde.dolphin.MainWindow', 'isUrlOpen', 's', Path(folder).as_uri())
    said = said and [said[0], said[0]]
else:
    # On Mint the common name belongs to nemo-desktop, which draws the icons and knows only its own windows. The window's own Nemo is asked.
    where = 'org.Nemo' if name == 'nemo' else 'org.freedesktop.FileManager1', '/org/freedesktop/FileManager1', 'org.freedesktop.FileManager1'
    said = ask('get-property', *where, 'OpenLocations')
    if said is None:
        windows = ask('get-property', *where, 'OpenWindowsWithLocations')
        said = windows and [uri for uris in windows.values() for uri in uris]
    said = said if said is None else [[unquote(urlsplit(uri).path).rstrip('/') for uri in said] == [folder], said]
print(json.dumps([None, errors] if said is None else said))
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

    def holds(self, window, folder, wait=10, file=None, only_one=True):
        """Whether this window has the folder with this whole path open, as the file manager itself says. Nemo shows the window before it can say that.
        Nemo on Mint says no folder at all, so there the window has to name FILE. If other folders have a file of that name too (not ONLY_ONE),
        its path bar also has to show the folder and the two above it; the uppermost of them exists only in this run."""
        name = next(name for name in FILE_MANAGERS if name in window['wm_class'].lower())
        if name == 'nemo' and file:
            # In icon view it doesn't name its files, but the line at the foot names the one that is selected.
            pid = {'pid': int(self.pid), 'showing': True}
            try:
                self.ctx.wait(lambda: self.ctx.accessible({**pid, 'name': '*' + glob.escape(file) + '*'}), 'the file manager names the file', timeout=20)
                if only_one:
                    return True
                bar = folder.split('/')[-3:]
                return bool(self.ctx.wait(lambda: all(self.ctx.accessible({**pid, 'name': glob.escape(part)}) for part in bar), 'its path bar shows ' + ' / '.join(bar)))
            except RecipeFailed:
                self.ctx.note("the file manager's window says: " + '; '.join(dict.fromkeys(row['name'] for row in self.ctx.accessible(pid) if row['name']))[:700])
                raise
        if name == 'folio':
            return self._in_the_path_field(window, folder)
        ask, until = ' '.join(['python3 -c', *map(shlex.quote, (OPEN, name, self.pid, folder))]), time.monotonic() + wait
        while True:
            reply = self.ctx.shell(ask)
            said = json.loads(reply['stdout']) if reply['returncode'] == 0 else [None, ' '.join(reply['stderr'].split())[-300:]]
            if said[0] or time.monotonic() > until:
                break
            time.sleep(.5)
        if said[0] is None:
            self.ctx.note('asked which folder it has open, the desktop says: ' + repr(said[1]))
            self.ctx.blocked('the file manager does not say which folder it has open')
        if not said[0]:
            self.ctx.note('asked which folder it has open, the file manager says: ' + repr(said[1]))
        return said[0]

    def _in_the_path_field(self, window, folder):
        """Folio, Omarchy's file manager, answers no question about its folders, and its title has only the folder's own name (#3493).
        Ctrl+L makes its path bar a field with the whole path. That is read, and Escape leaves it as it was."""
        ctx, windows, scope = self.ctx, self.ctx.profile.get('windows', {}), {'pid': int(self.pid), 'visible': True, 'showing': True}
        ctx.profile['windows'] = {**windows, 'opened-folder': {'title': '^' + re.escape(window['title']) + '$', 'owned': False,
                                                              'accessible': {'pid': int(self.pid), 'owned': False, 'coordinates': 'window'}}}

        def paths():
            fields = ctx.accessible({**scope, 'states': {'editable': True}})
            return {said for n in fields for said in (str(n.get('text') or n.get('value') or ''),) if said.startswith('/')}
        try:
            ctx.focus('opened-folder', raise_window=False)
            ctx.keys('Ctrl+L')
            try:
                said = ctx.wait(paths, "the file manager's path field has a path", timeout=10)
            except DriverFailed:
                raise
            except RecipeFailed:
                ctx.note("the file manager's window says: " + '; '.join(dict.fromkeys(n['name'] for n in ctx.accessible(scope) if n['name']))[:700])
                ctx.blocked('the file manager does not say which folder it has open')
            ctx.keys('Escape')
        finally:
            ctx.profile['windows'] = windows
        right = {path.rstrip('/') for path in said} == {folder}
        if not right:
            ctx.note('its path field says: ' + repr(sorted(said)))
        return right

    def open(self):
        return any(str(w['pid']) == self.pid for w in _windows(self.ctx))

    def close(self):
        left = {str(int(w['pid'])) for w in _windows(self.ctx) if w['pid']}
        for pid in left:
            started = self.ctx.shell('python3 -c ' + shlex.quote(START) + ' ' + pid)['stdout'].strip()
            self.ctx.shell('python3 -c ' + shlex.quote(CLOSE) + ' ' + pid + ' ' + started)
        if left:
            self.ctx.wait(lambda: not _windows(self.ctx), 'the file manager is closed again', timeout=15)


def _shows(ctx, press, path, only_one=False):
    """The file manager shows this file's folder, by its whole path. A red run looks before Show in folder is pressed.
    only_one: no other folder has a file with this name."""
    folder, file, shows = path.rstrip('/').rpartition('/')[0], path.rpartition('/')[2], 'the file manager shows the folder that holds the file'
    ctx.folder = Folder(ctx)

    def seen():
        windows, right = [], False
        try:
            windows = ctx.wait(lambda: _windows(ctx), shows, timeout=30)
            window = ctx.folder.shown(folder.rpartition('/')[2])
            right = ctx.folder.holds(window, folder, file=file, only_one=only_one)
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
    _shows(ctx, lambda: ctx.click('text:Show in folder', window='diagnostics'), saved['path'], only_one=True)
    settings.package_click(ctx, 'closePackage')
    in_turn.end(ctx)
