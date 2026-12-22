"""What put.gd may leave behind: its windows and its work files. List them when a check begins and compare at its end."""
from __future__ import annotations

from collections import Counter
from contextlib import contextmanager
import re
import shlex
import time

PUTGD = re.compile(r'put\.?gd', re.I)
LISTS = ('gnome-lab-witness', 'kwin-script', 'hyprctl', 'toplevel-pixels')   # these name each window's app


def windows(ctx):
    """put.gd's own windows, one line each, sorted: seen, covered or without a name. None where nothing lists them.

    X11 gives the windows of put.gd's processes, GNOME, KDE, Hyprland and labwc the windows and layers with put.gd's
    app ID. A desktop that is not set up for that gives the ones that screen readers are told of.
    """
    compositor = ctx.profile.get('compositor') or {}
    if ctx.profile['session'] == 'x11':
        rows = [w for w in ctx.windows({'selector_screens': True}) if min(w['width'], w['height']) > 10]
        pids = sorted({int(w['pid']) for w in rows if w['pid']})
        # The check's own windows belong to the same private session: the process tells them apart.
        names = dict(line.split(' ', 1) for line in ctx.shell(
            'for p in %s; do [ -r /proc/$p/comm ] && echo "$p $(cat /proc/$p/comm)"; done; true' % ' '.join(map(str, pids)))['stdout'].splitlines() if ' ' in line)
        found = [(w['name'] or 'no name, %d by %d' % (w['width'], w['height']), names.get(str(w['pid']), '')) for w in rows]
    elif compositor.get('kind') in LISTS:
        listed = ctx._probe('compositor_windows', {'compositor': compositor})['windows']
        found = [(w.get('title') or 'no name', w.get('wm_class') or '') for w in listed]
    elif ctx.profile.get('at_spi', {}).get('available'):
        found = [(w['name'] or 'no name', w['application'] or '') for w in ctx.windows({'visible': True, 'showing': True})]
    else:
        return None
    return sorted('%s (%s)' % row for row in found if PUTGD.search(row[1]))


def none_new(ctx, before, seconds=5):
    """put.gd shows no window that was not there BEFORE, and none two seconds later either; one on its way out has SECONDS for that."""
    deadline, clean = time.monotonic() + seconds, False
    while True:
        now = windows(ctx)
        if before is None or now is None:
            ctx.note("put.gd's windows were not checked: nothing lists them on this desktop")
            return
        extra = sorted((Counter(now) - Counter(before)).elements())
        if clean and not extra:
            return ctx.expect(True, 'no put.gd window is left open')
        if extra and time.monotonic() > deadline:
            return ctx.expect(False, 'no put.gd window is left open; this one is: ' + ', '.join(extra))
        clean = not extra
        time.sleep(2 if clean else .3)      # one that opens a moment later is left open too


@contextmanager
def one_more(ctx, close=lambda ctx: ctx.click('windowClose', window='settings')):
    """For a red run: put.gd's Settings stand open meanwhile, which none_new has to notice. CLOSE takes them away again."""
    before = windows(ctx)
    ctx.view('ui.show', {'view': 'settings'})
    if before is None:
        time.sleep(2)
    else:
        ctx.wait(lambda: Counter(windows(ctx)) - Counter(before), "put.gd's Settings are open and listed", timeout=15)
    try:
        yield
    finally:
        close(ctx)


def work_files(ctx):
    """What put.gd makes while it works and takes away again.

    Its folders in /tmp: putgd-capture-* on X11 only (CaptureProcessController), pgi-* and pge-* for pictures on every
    desktop (ImageJob, EditorJob); and hidden files in the save folder.
    """
    root = shlex.quote(ctx.call('settings.get')['document']['archive']['root'])
    found = ctx.shell("ls -d /tmp/putgd-capture-* /tmp/pgi-* /tmp/pge-* 2>/dev/null; find %s -mindepth 1 -name '.*' 2>/dev/null; true" % root)['stdout']
    return sorted(line for line in found.split('\n') if line)
