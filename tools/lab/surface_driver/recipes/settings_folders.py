"""Show in folder in Settings: the desktop's file manager opens the folder that holds the file."""
from __future__ import annotations

import json
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import settings

FILE_MANAGERS = ('dolphin', 'nautilus')
CLOSE = '''import os, signal, sys
from pathlib import Path
pid, started = sys.argv[1:]
stat = Path('/proc', pid, 'stat').read_text().rsplit(')', 1)
name = Path(os.readlink('/proc/' + pid + '/exe')).name
if name not in %r or os.stat('/proc/' + pid).st_uid != os.getuid() or stat[1].split()[19] != started:
    raise SystemExit('not the file manager that opened')
os.kill(int(pid), signal.SIGTERM)
''' % (FILE_MANAGERS,)
START = 'import sys; print(open("/proc/%s/stat" % sys.argv[1]).read().rsplit(")", 1)[1].split()[19])'


def _windows(ctx):
    """The file managers' windows on the desktop, by process."""
    seen = ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']
    return [w for w in seen if any(name in (w.get('wm_class') or '').lower() for name in FILE_MANAGERS)]


class Folder:
    """A file manager window put.gd opened. Only that process, which wasn't there before, is ever closed."""

    def __init__(self, ctx):
        self.ctx, self.pid = ctx, None
        if _windows(ctx):
            ctx.blocked('a file manager window is already open on this desktop')

    def shown(self, folder):
        """Wait for one new window that shows this folder."""
        def found():
            windows = [w for w in _windows(self.ctx) if folder in (w.get('title') or '')]
            return windows[0] if len(windows) == 1 else None
        window = self.ctx.wait(found, 'the file manager shows the folder ' + folder, timeout=30)
        self.pid = str(int(window['pid']))
        reply = self.ctx.shell('python3 -c ' + shlex.quote(START) + ' ' + self.pid)
        self.started = reply['stdout'].strip()
        return window

    def open(self):
        return any(str(w['pid']) == self.pid for w in _windows(self.ctx))

    def close(self):
        if self.pid and self.open():
            self.ctx.shell('python3 -c ' + shlex.quote(CLOSE) + ' ' + self.pid + ' ' + self.started)
            self.ctx.wait(lambda: not self.open(), 'the file manager is closed again', timeout=15)


def _closed(ctx):
    """Red run: the file manager goes away again."""
    ctx.folder.close()


def _shows(ctx, press, path):
    """Press Show in folder and see the file manager show the folder of this file."""
    ctx.folder = Folder(ctx)
    try:
        press()
        window = ctx.folder.shown(path.rstrip('/').split('/')[-2])
        ctx.note('file manager: ' + json.dumps({k: window.get(k) for k in ('title', 'wm_class')}))
        ctx.break_here()
        time.sleep(1)
        ctx.expect(ctx.folder.open(), 'the folder stays open')
        ctx.frame('folder')
    finally:
        ctx.folder.close()


@recipe('advanced.config-file', timeout=180, red=_closed)
def config_file(ctx):
    """Show in folder beside the configuration file. Open in editor would start an office suite here, so it isn't pressed."""
    settings.opened(ctx, 3)
    path = settings.get(ctx)['metadata']['path']
    if not settings.call(ctx, 'ui.diagnostics', {'action': 'inspect'})['desktopSupport']['expanded']:
        settings.live_click(ctx, 'desktopSupportDetailsToggle')
    _shows(ctx, lambda: settings.live_click(ctx, 'showConfigInFolder'), path)


@recipe('diagnostics.show-in-folder', timeout=240, red=_closed)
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
