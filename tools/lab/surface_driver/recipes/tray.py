"""Real-input tray/notification/shortcut recipes; never activate a D-Bus action.

Desktop node selectors live in profile fragments. AT-SPI is an observation
channel only: clicks use its live screen rectangle, never doAction().
Synthetic clipboard owners and settings rollback come from core fixtures.
The local scenarios mirror tray_progress.py's regular-file archive obstruction.
"""
from __future__ import annotations

from contextlib import contextmanager
import hashlib
import json
import re
import glob
import shlex
import time

from tools.lab import lab
from tools.lab.surface_driver import seen, tray_look, tray_pixels
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe


TERMINAL = {'completed', 'failed', 'partial', 'interrupted', 'cancelled'}
LABELS = {
    'region': 'Capture region', 'window': 'Capture window',
    'desktop': 'Capture desktop', 'edit': 'Capture region & edit',
    'record': 'Record screen', 'clipboard': 'Upload clipboard',
}
CHORDS = {
    'region': 'Ctrl+Shift+1', 'window': 'Ctrl+Shift+2',
    'desktop': 'Ctrl+Shift+3', 'edit': 'Ctrl+Shift+4',
    'record': 'Ctrl+Shift+5', 'clipboard': 'Ctrl+Shift+6',
}
FIXTURE_TITLE = 'put.gd independent synthetic paint / paste fixture'


def _frame(ctx, label, **options):
    return ctx.frame(label, **options)


def _focus(ctx, window):
    return ctx.focus(window, raise_window=ctx.profile.get('session') != 'wayland')


def _profile(ctx):
    return ctx.profile.get('tray', {})


def _shell(ctx, script):
    result = ctx.shell(script)
    ctx.expect(result.get('returncode') == 0, 'synthetic tray setup command succeeded')
    return result.get('stdout', '').strip()


def _menu_parent_state(ctx, node):
    parents = [a for a in node.get('ancestors', []) if a.get('role') == 'menu item']
    if not parents or not node.get('pid'):
        ctx.blocked('Named shell menu label lacks its live owned menu-item parent', 670)
    rect = parents[-1].get('rect')
    if not isinstance(rect, (list, tuple)) or len(rect) != 4 or min(rect[2:]) <= 0:
        ctx.blocked('Shell menu parent has no positive live rectangle', 670)
    rows = ctx.accessible({'name': '*', 'role': 'menu item', 'pid': node['pid'],
                           'application': _profile(ctx)['icon']['application']})
    rows = [r for r in rows if r.get('rect') == rect and r.get('pid') == node['pid']
            and r.get('visible') and r.get('showing')]
    if len(rows) != 1 or 'enabled' not in rows[0]:
        ctx.blocked('Shell menu parent enabled state is missing or ambiguous', 670)
    return dict(node, enabled=rows[0]['enabled'])


def _nodes(ctx, name, role=None):
    is_menu = role == 'menu item'
    menu_policy = _profile(ctx).get('menu', {}) if is_menu else {}
    role = menu_policy.get('role', role)
    query = {'name': name}
    roles = menu_policy.get('roles')   # GTK names a row that opens a submenu "menu", and a choice a radio item
    if role and not roles:
        query['role'] = role
    if is_menu:
        query['application'] = _profile(ctx)['icon']['application']
    def on_screen(node):
        rect = node.get('rect', node.get('bounds'))
        if not rect:
            return False
        if isinstance(rect, dict):
            x, y, w, h = (rect[k] for k in ('x', 'y', 'width', 'height'))
        else:
            x, y, w, h = rect
        return (x >= 0 and y >= 0 and w > 0 and h > 0
                and not (menu_policy.get('reject_origin') and x == 0 and y == 0))
    # A trailing * matches a prefix (accessible() matches names as globs).
    exact = (lambda n: n.get('name', '').startswith(name[:-1])) if name.endswith('*') else (lambda n: n.get('name') == name)
    nodes = [n for n in ctx.accessible(query)
             if exact(n) and n.get('visible', True) and (not roles or n.get('role') in roles)
             and n.get('showing', True) and on_screen(n)]
    if menu_policy.get('enabled_from_parent'):
        nodes = [_menu_parent_state(ctx, n) for n in nodes]
    if not nodes and menu_policy.get('names_can_be_old'):
        nodes = _rows_drawn(ctx, name, [n for n in ctx.accessible({'application': query['application']})
                                        if n.get('role') in roles and n.get('name') and n.get('showing', True) and on_screen(n)])
    return nodes


def _rows_drawn(ctx, name, rows):
    """The rows that say NAME on the screen. Waybar's menu library names a row once: when put.gd
    renames it, the drawn text changes and the accessible name does not."""
    if not rows:
        return []
    plain = lambda text: re.sub(r'[\s.…]+', '', text).lower()
    from PIL import ImageOps
    left, top = (min(n['rect'][i] for n in rows) for i in (0, 1))
    right, bottom = (max(n['rect'][i] + n['rect'][i + 2] for n in rows) for i in (0, 1))
    screen = ctx.target.capture_image(0).convert('L')
    for x, y, w, h in (n['rect'] for n in rows):   # a disabled row is pale grey: give each row its full contrast
        screen.paste(ImageOps.autocontrast(screen.crop((x + 4, y + 3, x + w - 4, y + h - 3))), (x + 4, y + 3))
    lines = _ocr(ctx, screen.crop((left, top, right, bottom)))
    wanted = plain(name.rstrip('*'))
    said = [line for line in lines if (plain(line['text']).startswith(wanted) if name.endswith('*') else plain(line['text']) == wanted)]
    middles = [top + line['rect'][1] + line['rect'][3] / 2 for line in said]
    return [dict(n, drawn=name) for n in rows if any(n['rect'][1] <= y < n['rect'][1] + n['rect'][3] for y in middles)]


def _node(ctx, name, role=None):
    def find():
        found = _nodes(ctx, name, role)
        if len(found) > 1:
            ctx.blocked('Desktop selector needs ownership/notification scoping: ' + name, 670)
        return found[0] if found else None
    return ctx.wait(find, 'visible desktop node: ' + name)


def _point(ctx, node):
    rect = node.get('rect', node.get('bounds'))
    if not rect:
        ctx.blocked('AT-SPI node has no screen rectangle; real input cannot be targeted')
    if isinstance(rect, dict):
        x, y, w, h = (rect[k] for k in ('x', 'y', 'width', 'height'))
    else:
        x, y, w, h = rect
    ctx.expect(w > 0 and h > 0 and x >= 0 and y >= 0, 'desktop node is on screen')
    return round(x + w / 2), round(y + h / 2)


# Stable catalog row IDs (#711/#738; src/ui/TrayMenu.cpp names every row).
# Desktop menus are still resolved through live shell nodes; catalog
# rectangles never authorize desktop input. The output rows are what
# _local's all-local routes produce (commandtext::outputSummary).
OUTPUT_ROWS = ('All actions: Local only', 'Capture region & edit · Record screen: Save when you choose')
CONTROLS = {
    'trayOutputSummary': 'Output: Local only', 'trayChangeOutput': 'Change output…',
    **LABELS, **{'trayOutputRow%d' % i: row for i, row in enumerate(OUTPUT_ROWS)},
    'trayCancelUpload': 'Cancel upload', 'other-captures': 'Other captures',
    'edit-sources': 'Edit image', 'scrolledit': 'Scroll capture & edit',
    'trayEditClipboard': 'Edit clipboard image', 'trayEditFile': 'Edit an image file…',
    'copy-sources': 'Copy from region', 'files-and-albums': 'Files & albums',
    'history': 'Open put.gd', 'preferences': 'Settings',
    'trayQuit': 'Quit put.gd', 'trayRegionEncrypted': 'Capture region (encrypted)',
    'trayUploadFiles': 'Upload files…', 'trayUploadEncryptedFiles': 'Upload encrypted files…',
    'trayAlbum': 'Make an album', 'trayAlbumImages': 'Album from images…',
    'trayAlbumHost': 'Add host for albums…', 'trayShortenClipboard': 'Shorten clipboard link',
}


def _press(ctx, name, role=None, button='left'):
    name = CONTROLS.get(name, name)
    node = _node(ctx, name, role)
    ctx.expect(node.get('enabled', True), 'desktop control is enabled: ' + name)
    # Preserve shell/application ownership through the independent hit-test.
    query = {'name': node['name'] if node.get('drawn') else name, 'role': node['role']}
    if node.get('drawn'):
        query['within'] = node['rect']
    if node.get('pid'):
        query['pid'] = node['pid']
    elif node.get('application'):
        query['application'] = node['application']
    else:
        ctx.blocked('Desktop node lacks an ownership identity: ' + name, 670)
    if _profile(ctx).get('hover_before_click'):
        ctx.hover_accessible(query)
        _shell(ctx, "python3 -c 'import time; time.sleep(.25)'\n")
    ctx.click_accessible(query, button=button)
    return node


def _ready(ctx):
    return ctx.wait(lambda: (s if (s := ctx.call('ui.snapshot')).get('operationsReady') else None),
                    'resident journal is ready', timeout=30)


def _begin(ctx, *, show_ui=True):
    _ready(ctx)
    ctx.fixture('app-profile')
    if show_ui:
        ctx.view('ui.show', {'view': 'settings'})
    snapshot = _ready(ctx)
    if not snapshot['diagnostics'].get('trayAvailable'):
        ctx.blocked('Resident reports no desktop tray host', 670)
    return snapshot


def _page(ctx, name):
    def selected():
        node = _node(ctx, name, 'page tab')
        states = node.get('states', {})
        if 'selected' in node:
            return node['selected']
        if 'selected' not in states and 'checked' not in states:
            ctx.blocked('AT-SPI needs the selected state to prove page navigation', 670)
        return bool(states.get('selected') or states.get('checked'))
    ctx.wait(selected, 'selected main page: ' + name)


def _icon(ctx):
    selector = _profile(ctx).get('icon')
    if not selector:
        ctx.blocked('Profile has no owned desktop tray icon selector', 670)
    def drawn():
        nodes = ctx.accessible(selector)
        nodes = [n for n in nodes if n.get('visible') and n.get('showing')
                 and n.get('rect') and (min(n['rect'][k] for k in ('width', 'height'))
                      if isinstance(n['rect'], dict) else min(n['rect'][2:])) > 0]
        if len(nodes) > 1:
            ctx.blocked('Desktop tray icon selector is ambiguous; needs an owned panel rectangle', 670)
        return nodes[0] if nodes else None
    try:
        # SNI registration precedes Plasma's drawn/accessibility delegate.
        # Observe its birth; ambiguity and all input witnesses stay strict.
        return ctx.wait(drawn, 'uniquely drawn desktop tray icon', timeout=10)
    except RecipeFailed:
        ctx.blocked('Desktop tray icon selector is missing; needs an owned panel rectangle', 670)


def _icon_node(ctx, timeout=10):
    """The tray icon's accessible node, or None where the host exports none (pixel trays)."""
    selector = _profile(ctx).get('icon')
    if not selector:
        return None
    def drawn():
        try:
            found = ctx.accessible(selector)
        except RecipeBlocked:
            return None  # No AT-SPI on this desktop: the icon is found by its pixels.
        nodes = [n for n in found if n.get('visible') and n.get('showing') and n.get('rect')
                 and (min(n['rect'][k] for k in ('width', 'height')) if isinstance(n['rect'], dict)
                      else min(n['rect'][2:])) > 0]
        if len(nodes) > 1:
            ctx.blocked('Desktop tray icon selector is ambiguous; needs an owned panel rectangle', 670)
        return nodes[0] if nodes else None
    try:
        return ctx.wait(drawn, 'uniquely drawn desktop tray icon', timeout=timeout)
    except RecipeFailed:
        return None


TRAY_TITLES = ('Capturing', 'Processing', 'Uploading', 'Upload complete', 'Saved', 'Last action failed')


def _published_glyphs(ctx):
    """put.gd's tray glyph exactly as the running resident publishes it now, read when it is settled.

    Never a stored image: the StatusNotifierItem's IconPixmap frames (and its IconName PNG on hosts
    that only read names). Two reads a moment apart must agree, and no upload fill or success tint
    may be showing.
    """
    from tools.lab.surface_driver import tray_pixels
    import base64
    import time
    def read():
        rows = ctx.tray(pixels=True)
        if len(rows) != 1 or not rows[0].get('icon_pixmaps'):
            ctx.blocked('the resident publishes no single StatusNotifier icon to match', 670)
        return rows[0]
    first = read()
    time.sleep(1.5)
    item = read()
    if [p['sha256'] for p in item['icon_pixmaps']] != [p['sha256'] for p in first['icon_pixmaps']]:
        ctx.blocked('put.gd\'s tray icon changed while it was read; it must be idle and settled to match', 670)
    title = item.get('tooltip', {}).get('title', '')
    if title.startswith(TRAY_TITLES):
        ctx.blocked('put.gd\'s tray icon is busy (' + title + '); it must be idle to match', 670)
    glyphs = [tray_pixels.glyph(tray_pixels.pixmap_image(p['width'], p['height'], base64.b64decode(p['argb'])))
              for p in item['icon_pixmaps']]
    if item.get('icon_name'):
        read_png = ctx.shell('base64 -w0 -- ' + shlex.quote(item['icon_name']))
        if read_png.get('returncode') != 0:
            ctx.blocked('the resident names a tray icon file it does not have', 670)
        glyphs.append(tray_pixels.glyph(tray_pixels.png_image(base64.b64decode(read_png['stdout'].strip()))))
    state = ctx.call('ui.snapshot')['diagnostics'].get('trayIcon', {})
    ctx.note('tray_icon_published=' + json.dumps(dict(glyph=state.get('glyph'), shown=state.get('shown'),
             calendarOverride=state.get('calendarOverride'), title=title,
             frames=[[p['width'], p['height'], p['sha256'][:12]] for p in item['icon_pixmaps']],
             icon_name=bool(item.get('icon_name'))), sort_keys=True))
    return glyphs, item


OMARCHY_PIN = r'''python3 - "$1" "$2" <<'PIN'
import json, os, sys
from pathlib import Path
path = Path.home()/'.config/omarchy/shell.json'
action, value = sys.argv[1], sys.argv[2]
def tray(document):
    entries = [e for side in document['bar']['layout'].values() if isinstance(side, list) for e in side
               if isinstance(e, dict) and e.get('id') == 'omarchy.tray']
    if len(entries) != 1:
        sys.exit('no single omarchy.tray bar entry')
    return entries[0]
document = json.loads(path.read_text())
entry = tray(document)
if action == 'read':
    print(json.dumps(entry.get('pinned')))
    sys.exit(0)
if action == 'pin':
    entry['pinned'] = list(dict.fromkeys((entry.get('pinned') or []) + [value]))
else:
    previous = json.loads(value)
    if previous is None:
        entry.pop('pinned', None)
    else:
        entry['pinned'] = previous
temporary = path.with_name(path.name + '.putgd-lab')
temporary.write_text(json.dumps(document, indent=2) + '\n')
os.replace(temporary, path)
print(json.dumps(tray(json.loads(path.read_text())).get('pinned')))
PIN
'''


@contextmanager
def _tray_shown(ctx, item):
    """Keep put.gd's tray icon on the bar while the block runs.

    Omarchy's tray keeps every item in a drawer that opens while the pointer is over its chevron;
    a user pins an item (the tray's right-click Pin) to keep it on the bar. The lab adds put.gd's
    item, by its StatusNotifier Id, to the tray's pinned list. The fixture scope puts the earlier
    value back in its deadline-exempt cleanup, which fails the run's cleanup if it can't.
    """
    if (_profile(ctx).get('pixels') or {}).get('reveal') != 'omarchy-pin':
        yield
        return
    read = ctx.shell('set -- read -\n' + OMARCHY_PIN)
    if read.get('returncode') != 0:
        ctx.blocked('could not read Omarchy\'s tray pin setting', 670)
    previous = read['stdout'].strip()
    def restore():
        # The value read back from disk after the write must be the one the cell found.
        result = ctx.shell('set -- restore ' + shlex.quote(previous) + '\n' + OMARCHY_PIN)
        if result.get('returncode') != 0 or result.get('stdout', '').strip() != previous:
            raise RecipeBlocked('Omarchy\'s tray pin setting was not put back')
    # Cleanup is registered before anything is written.
    ctx._fixture_manager.scope.defer('omarchy tray pin', restore, guest_only=True)
    if ctx.shell('set -- pin ' + shlex.quote(item['id']) + '\n' + OMARCHY_PIN).get('returncode') != 0:
        ctx.blocked('could not pin put.gd\'s tray item on Omarchy\'s bar', 670)
    ctx.note('omarchy_tray_pin=' + item['id'] + ' (was ' + previous + ')')
    yield


def _panel(ctx, image):
    """The panel strip of the first output, from the profile's tray.pixels {edge, thickness}."""
    from tools.lab.surface_driver import tray_pixels
    policy = _profile(ctx)['pixels']
    scale = next((s.get('scale', 1) for s in ctx.profile.get('screens', []) if s.get('head', 0) == 0), 1)
    if ctx.profile.get('session') == 'x11':
        scale = 1
    return tray_pixels.band(image.size, policy['edge'], round(policy['thickness'] * scale))


def _pixel_icon(ctx, glyphs):
    """put.gd's tray icon found on the panel by its published shape: (found, panel, capture)."""
    from tools.lab.surface_driver import tray_pixels
    last = []
    def attempt():
        image = ctx.target.capture_image(0)
        panel = _panel(ctx, image)
        try:
            return tray_pixels.locate(image, panel, glyphs), panel, image
        except tray_pixels.NoMatch as error:
            last[:] = [str(error)]
            return None
    try:
        # A host may still be drawing a newly shown item.
        found, panel, image = ctx.wait(attempt, 'put.gd\'s tray icon drawn on the panel', timeout=6, interval=.5)
    except RecipeFailed:
        _frame(ctx, 'tray-icon-not-found')
        ctx.blocked('tray icon found by its pixels: ' + (last[0] if last else 'nothing to match'), 670)
    ctx.note('tray_icon_pixels=' + json.dumps(found, sort_keys=True))
    return found, panel, image


def _same_icon(image, panel, glyphs, rect):
    """A fresh capture still shows exactly one copy of the glyph on the panel, where it was found."""
    from tools.lab.surface_driver import tray_pixels
    try:
        again = tray_pixels.locate(image, panel, glyphs)
    except tray_pixels.NoMatch:
        return False
    return all(abs(a - b) <= 1 for a, b in zip(again['rect'], rect))


def _on_bar(ctx, glyphs):
    """put.gd's icon as the bar draws it, found by GLYPHS' shape: (box around it, the bar's strip, the screenshot)."""
    node, last = _icon_node(ctx), []
    def attempt():
        image = seen.screen(ctx)
        if node:
            rect = node['rect']
            x, y, w, h = (rect[k] for k in ('x', 'y', 'width', 'height')) if isinstance(rect, dict) else rect
            box = [max(0, round(x)), max(0, round(y)), min(image.width, round(x + w)), min(image.height, round(y + h))]
            panel = (0, box[1], image.width, box[3])
        else:
            box = panel = _panel(ctx, image)
        try:
            found = tray_pixels.locate(image, box, glyphs)
        except tray_pixels.NoMatch as error:
            last[:] = [str(error)]
            return None
        if not node:   # room for a badge, which is wider than some of the shapes
            x, y, w, h = found['rect']
            box = [max(panel[0], x - h // 4), max(panel[1], y - h // 4), min(panel[2], x + w + h // 4), min(panel[3], y + h + h // 4)]
        ctx.note('drawn icon=' + json.dumps(found, sort_keys=True))
        return box, panel, image
    try:
        return ctx.wait(attempt, "put.gd's own icon is drawn on the bar", timeout=8)
    except RecipeFailed:
        ctx.note('no icon: ' + ' '.join(last))
        raise


def _look(ctx, box, label=None):
    look = tray_look.Look(seen.screen(ctx), box)
    if label:
        seen.keep(ctx, look.image, 'icon-' + label, 12)
        ctx.note('icon %s: %s' % (label, json.dumps(look.colours())))
    return look


def _menu_activity(ctx):
    """put.gd's record of what the tray host asked of its menu (ui.snapshot diagnostics.trayMenu)."""
    menu = ctx.call('ui.snapshot')['diagnostics'].get('trayMenu')
    if not isinstance(menu, dict) or not isinstance(menu.get('rows'), list):
        ctx.blocked('the resident reports no tray menu activity (diagnostics.trayMenu); this build predates it', 670)
    return menu


def _asked(menu):
    return menu.get('shows', 0) + menu.get('opened', 0)


def _pixel_menu(ctx, labels, glyphs):
    """Open put.gd's tray menu with a real right-click on its icon, found by its pixels, and verify it.

    put.gd's own record must show the host asking for the menu after the click; the screen must show
    a popup by the icon whose lines read as LABELS, in order (tesseract), as a cross-check. Returns
    the rows put.gd served, the drawn line of each label and the popup's box and capture.
    """
    from tools.lab.surface_driver import tray_pixels
    # A pointer left over the panel (an earlier run's click) draws over the icon and its hover
    # highlight: move it to the middle of the output, where no tray shape is, before matching.
    width, height = ctx.target.capture_image(0).size
    ctx.click_drawn(width // 2, height // 2, 0, lambda image: True, button=None)
    found, panel, before = _pixel_icon(ctx, glyphs)
    x, y, w, h = found['rect']
    showing = lambda image: tray_pixels.menu_box(before, image, panel, found['rect'])
    box = None
    # Cinnamon's host sometimes asks put.gd for the menu and then draws nothing, and then takes the
    # next click as closing that undrawn menu; a user clicks again. Up to three right-clicks, each only
    # while no popup shows; the popup must follow a click the host asked put.gd's menu for.
    menu = None
    for attempt in (1, 2, 3):
        served = _menu_activity(ctx)
        ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda image: _same_icon(image, panel, glyphs, found['rect'])
                        and showing(image) is None, button='right')
        asked = lambda: (m if _asked(m := _menu_activity(ctx)) > _asked(served) else None)
        what = 'the tray host asking put.gd for its menu after the right-click'
        if attempt == 1:
            menu = ctx.wait(asked, what, timeout=5)
        else:
            try:
                menu = ctx.wait(asked, what, timeout=5)
            except RecipeFailed:
                ctx.note('tray host did not ask for the menu after right-click ' + str(attempt))
                continue
        try:
            box = ctx.wait(lambda: showing(ctx.target.capture_image(0)), 'a menu drawn next to the tray icon', timeout=5)
            break
        except RecipeFailed:
            ctx.note('tray menu not drawn after right-click ' + str(attempt))
    if box is None:
        _frame(ctx, 'tray-menu-not-seen')
        ctx.blocked('tray menu by its pixels: three right-clicks drew no menu next to the icon within 5 s each', 670)
    rows = [r for r in menu['rows'] if r.get('visible')]
    ctx.note('tray_menu_served=' + json.dumps(dict(rows=[r.get('label') for r in rows], shows=menu.get('shows'),
                                                   opened=menu.get('opened')), ensure_ascii=False))
    opened = dict(rows=rows, icon=found['rect'], glyphs=glyphs, box=box, showing=showing, panel=panel)
    try:
        # The pointer still rests on the icon, whose tooltip can cover the first row (Omarchy): park
        # it beside the popup, over no row (a hovered row reads badly), on whichever side has room.
        park = (box[0] - 40 if box[0] >= 60 else box[2] + 40, (box[1] + box[3]) // 2)
        ctx.click_drawn(*park, 0, lambda image: showing(image) is not None, button=None)
        box = _seen(ctx, lambda: showing(ctx.target.capture_image(0)), 'the menu still drawn with the pointer moved off the icon')
        image = _settled_menu(ctx, box, showing)
        opened.update(box=box, image=image)
        first = _read_menu(ctx, image, box, labels=labels)
        clickable = tray_pixels.align(labels, first)
        read, rest = clickable, []
        if None in read and (_profile(ctx).get('pixels') or {}).get('scroll_menu'):
            # A host that caps the menu's height scrolls it (Omarchy's card, 420 px): read the rest,
            # then scroll back to the first view, the one whose rows are clicked.
            centre = ((box[0] + box[2]) // 2, (box[1] + box[3]) // 2)
            # m74's VNC input is slow: the card can rest between wheel clicks still queued, so a
            # settled view may be only part of the way down (v26.1201.7650, 18 rows). Scroll again
            # while rows are unread; only the last view counts, with the first one, so a row cut
            # at the bottom of a part-way view is never read as text of its own.
            for attempt in range(3):
                still = ((lambda current: _same(image, current, box)) if attempt == 0
                         else (lambda current: showing(current) is not None))
                ctx.click_drawn(*centre, 0, still, wheel=-10)
                # Off the rows again before reading: a hovered row reads badly.
                ctx.click_drawn(*park, 0, lambda current: showing(current) is not None, button=None)
                scrolled = _settled_menu(ctx, box, showing)
                # Dismissal compares with the view now drawn, should this read fail.
                opened.update(image=scrolled)
                _menu_frame(ctx, 'tray-menu-scrolled')
                rest = _read_menu(ctx, scrolled, box, labels=labels)
                # Omarchy's card cuts the row at its top edge once scrolled; that row was read whole
                # in the first view, which overlaps this one.
                cut = tray_pixels.clipped_top(labels, rest, box, first)
                rest = [l for l in rest if l is not cut]
                ctx.note('tray_menu_scrolled=' + json.dumps(dict(lines=[l['text'] for l in rest],
                                                                 cut_by_edge=cut['text'] if cut else None), ensure_ascii=False))
                read = tray_pixels.align(labels, first + rest)
                if None not in read:
                    break
            # Back to the top, then click from a fresh read of that view: rows are clicked only where
            # they are drawn now. One more batch up than went down, slow input included.
            for _ in range(attempt + 2):
                ctx.click_drawn(*centre, 0, lambda current: showing(current) is not None, wheel=10)
                ctx.click_drawn(*park, 0, lambda current: showing(current) is not None, button=None)
                image = _settled_menu(ctx, box, showing)
                opened.update(image=image)
                top = _read_menu(ctx, image, box, labels=labels)
                clickable = tray_pixels.align(labels, top)
                if clickable[0] is not None:
                    break
            # Only the view the rows are clicked in is checked: a part-way view's cut rows are no text.
            rest += top
            opened.update(image=image)
        unknown = tray_pixels.unknown_lines(labels, first + rest)
        ctx.note('tray_menu_drawn=' + json.dumps(dict(box=list(box), lines=[l['text'] for l in first],
                                                      unread=[l for l, m in zip(labels, read) if m is None],
                                                      unknown=unknown), ensure_ascii=False))
        if unknown:
            ctx.blocked('the drawn tray menu shows text that is no agreed row: ' + ', '.join(unknown), 670)
        _menu_frame(ctx, 'tray-menu-by-pixels')
    except BaseException:
        _dismiss_drawn_menu(ctx, opened)
        raise
    return dict(opened, lines=dict(zip(labels, clickable)), read=dict(zip(labels, read)))


def _read_menu(ctx, image, box, margin=12, labels=()):
    # The change box leaves out the panel strip, which a menu may overlap by a few pixels (Budgie's
    # last row): read a margin around it.
    x0, y0 = max(0, box[0] - margin), max(0, box[1] - margin)
    lines = _ocr(ctx, image.crop((x0, y0, min(image.width, box[2] + margin), min(image.height, box[3] + margin))))
    for line in lines:
        line['rect'][0] += x0
        line['rect'][1] += y0
    from tools.lab.surface_driver import tray_pixels
    twice = tray_pixels.repeated_labels(labels, lines)
    if twice:
        ctx.blocked('the drawn tray menu shows a row twice: ' + ', '.join(twice), 670)
    return lines


def _settled_menu(ctx, box, showing):
    """The capture once the popup's pixels stop changing (fade-in, scrolling), with the popup there."""
    def settled():
        first = ctx.target.capture_image(0)
        return first if showing(first) is not None and _same(first, _stable_menu(ctx, box), box) else None
    return _seen(ctx, settled, 'the drawn menu settled')


def _seen(ctx, predicate, what, timeout=5):
    """Wait for something only the screen shows; the lab not seeing it is not a failure of put.gd."""
    try:
        return ctx.wait(predicate, what, timeout=timeout)
    except RecipeFailed:
        _frame(ctx, 'tray-menu-not-seen')
        ctx.blocked('tray menu by its pixels: no ' + what + ' within ' + str(timeout) + ' s', 670)


def _stable_menu(ctx, box):
    import time
    time.sleep(.25)
    return ctx.target.capture_image(0)


def _same(first, second, box):
    from PIL import ImageChops
    return ImageChops.difference(first.crop(box).convert('RGB'), second.crop(box).convert('RGB')).getbbox() is None


def _same_but_row(first, second, box, row, pad=10):
    """BOX is unchanged except in the band of the menu row ROW [x, y, w, h] (its hover highlight)."""
    from PIL import ImageChops
    difference = ImageChops.difference(first.crop(box).convert('RGB'), second.crop(box).convert('RGB'))
    difference.paste((0, 0, 0), (0, max(0, row[1] - pad - box[1]), difference.width,
                                 min(difference.height, row[1] + row[3] + pad - box[1])))
    return difference.getbbox() is None


def _ocr(ctx, image, layout=4):
    """Text lines in IMAGE, read by tesseract in the guest, as for Omarchy's banners (_ocr_notice).

    LAYOUT is tesseract's page mode: 4 reads the rows of a menu, 11 words scattered over a window.
    """
    import base64
    import io
    from tools.lab.surface_driver import tray_pixels
    stream = io.BytesIO()
    image.convert('RGB').resize((image.width * 2, image.height * 2)).save(stream, format='PNG')
    read = ctx.shell('printf %s ' + shlex.quote(base64.b64encode(stream.getvalue()).decode())
                     + ' | base64 -d | tesseract stdin - --psm ' + str(int(layout)) + ' tsv 2>/dev/null')
    if read.get('returncode'):
        ctx.blocked('tesseract could not read the tray menu', 670)
    lines = tray_pixels.ocr_lines(read['stdout'])
    for line in lines:
        line['rect'] = [round(v / 2) for v in line['rect']]
    return lines


def _press_drawn_row(ctx, opened, label):
    """A real click on the drawn row LABEL of a menu _pixel_menu() verified, while it is unchanged."""
    line = opened['lines'].get(label)
    if not line:
        ctx.blocked('the tray menu row "' + label + '" could not be read on screen', 670)
    x, y, w, h = line['rect']
    ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda image: _same(opened['image'], image, opened['box']))


def _dismiss_drawn_menu(ctx, opened, *, pressed=None):
    """Close a menu _pixel_menu() opened: Esc, then a second right-click on the icon (Omarchy keeps its
    card open on Esc). Quiet when it is already gone or has changed.

    PRESSED: the label of a row that was clicked, which closes the menu when the host takes it. A
    click the host ignored leaves the menu open, holding the pointer and keyboard grab every later
    cell of the row needs, and with that row hovered: the menu still counts as the one the cell
    read when only that row's band changed.
    """
    import time
    box = opened['box']
    row = (opened['lines'].get(pressed) or {}).get('rect') if pressed else None
    def showing(image):
        # A popup is still drawn next to the icon, and it is the one the cell read.
        drawn = opened['showing'](image)
        if drawn is None:
            return False
        if 'image' not in opened:
            return True
        if row is None:
            return _same(opened['image'], image, box)
        # The same bounds (menu_box works in 4 px steps), so no popup joined it, and the same pixels.
        return (all(abs(a - b) <= 4 for a, b in zip(drawn, box))
                and _same_but_row(opened['image'], image, box, row))
    for attempt in ('key', 'icon'):
        try:
            if attempt == 'key':
                ctx.key_drawn('Esc', 0, showing)
            else:
                x, y, w, h = opened['icon']
                ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda image: showing(image) and _same_icon(
                    image, opened['panel'], opened['glyphs'], opened['icon']), button='right')
        except RecipeBlocked:
            return
        time.sleep(1)
        if not showing(ctx.target.capture_image(0)):
            return


def _icon_input(ctx, button='left'):
    _icon(ctx)
    if _profile(ctx).get('hover_before_click'):
        ctx.hover_accessible(_profile(ctx)['icon'])
        _shell(ctx, "python3 -c 'import time; time.sleep(.25)'\n")
    ctx.click_accessible(_profile(ctx)['icon'], button=button)


def _menu(ctx):
    _icon_input(ctx, 'right')
    return _node(ctx, 'Open put.gd', 'menu item')


def _output_title(ctx):
    """The Output submenu's row, whatever output the profile has."""
    def find():
        names = sorted({n['name'] for n in _nodes(ctx, 'Output: *', 'menu item')
                        if n.get('name', '').startswith('Output: ')})
        if len(names) > 1:
            ctx.blocked('More than one Output row is showing: ' + ', '.join(names), 670)
        return names[0] if names else None
    return ctx.wait(find, 'visible desktop node: Output submenu')


def _click_beside(ctx):
    """A click at the bottom of the screen: an open menu takes it and closes."""
    width, height = ctx.target.capture_image(0).size
    ctx.click_drawn(width // 2, height - 40, 0, lambda image: True)
    ctx.shell('sleep .5')


def _dismiss_menu(ctx, *, depth=1):
    if _profile(ctx).get('menu_prepare_background'):
        _icon_input(ctx, 'right')
    elif (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        _click_beside(ctx)   # keys need one of put.gd's windows, and it may have none
    else:
        ctx.keys(*(['Esc'] * depth))


def _menu_frame(ctx, label, capture='full'):
    # Keep the full desktop, including the shell menu and panel icon. Passing
    # reference= would crop the current Qt window and hide the interaction.
    # Catalog identity is a review hint, never a desktop pixel comparator.
    reference = _profile(ctx).get('references', {}).get(capture)
    _frame(ctx, label)
    if reference:
        ctx.note('desktop catalog reference=' + reference)


def _patch(ctx, patch):
    current = ctx.call('settings.get')
    return ctx.call('settings.patch', {
        'patch': patch, 'expectedRevision': current['metadata']['acceptedRevision'],
    })


def _menu_gone(ctx):
    """Red run: a click beside the menu closes it before it is read."""
    _click_beside(ctx)


def _somewhere_else(ctx):
    """Red run: the window shows another page than the row asked for."""
    ctx.call('ui.show', {'view': 'about'})
    ctx.call('ui.show', {'view': 'history' if ctx._tray_target != 'history' else 'settings'})


def _banners_gone(ctx):
    """Red run: the desktop never shows the banner, as in its do-not-disturb mode."""
    ctx.clear_screen()


def _uploads_over(ctx):
    """Red run: the uploads are cancelled before the tray is read."""
    for operation in ctx._tray_uploads:
        ctx.call('operation.cancel', {'id': operation})
        ctx.wait(lambda: _recent_state(ctx, operation) in TERMINAL, 'the upload is over')


def _upload_starts(ctx):
    """Red run: put.gd is busy."""
    ctx.fixture('tray-offline')


def _recording_again(ctx):
    """Red run: the recording runs on, as if it had never been paused."""
    ctx._tray_recording.resume()
    ctx.wait(lambda: ctx._tray_recording.inspect().get('state') == 'recording', 'the recording runs again')


def _recording_over(ctx):
    """Red run: the recording ends behind the tray's back."""
    ctx._tray_recording.stop()


def _notifications_on(ctx):
    _patch(ctx, {'preferences': {'notifications': True}})


def _package_gone(ctx):
    """Red run: the package and its folder are deleted."""
    _shell(ctx, 'rm -f -- %s/*.zip && rmdir -- %s' % ((shlex.quote(ctx._tray_folder),) * 2))


def _folder_open(ctx):
    """Red run: the folder that could not be written to can be."""
    _shell(ctx, 'chmod 700 -- ' + shlex.quote(ctx._tray_folder))


def _recent_state(ctx, identity):
    return ctx.call('operation.inspect', {'id': identity})['state']


def _shows_window(ctx, saved, action, role='settings'):
    """The saved picture is what the screen shows: of a window, all of it; of a whole screen, that same window's part."""
    box = ctx.geometry(role)
    rect = [box[k] for k in ('x', 'y', 'width', 'height')]
    shown = seen.screen(ctx)
    if action == 'window':
        ctx.expect(abs(saved.width - rect[2]) <= 2 and abs(saved.height - rect[3]) <= 2, 'the picture has the window\'s size')
        seen.shows(ctx, saved, shown, rect[:2], 'the picture shows the window')
        return
    ctx.expect(saved.size == shown.size, 'the picture has the screen\'s size')
    # Banners come and go at the right edge and the bar has a clock: compare the window's left two thirds.
    part = [rect[0] + 20, rect[1] + 20, rect[2] * 2 // 3, rect[3] - 40]
    seen.shows(ctx, saved, shown, (0, 0), 'the picture shows the screen', part)


def _recent(ctx):
    return ctx.call('operation.recent')['operations']


def _new_operation(ctx, previous, action):
    def find():
        matches = [o for o in _recent(ctx) if o['id'] not in previous and o['action'] == action]
        ctx.expect(len(matches) <= 1, 'one operation admitted for one real input')
        return matches[0] if matches else None
    operation = ctx.wait(find, 'new ' + action + ' operation')
    ctx.note('operation=' + operation['id'] + ' action=' + action)
    return operation


def _settled(ctx, operation):
    settled = ctx.wait(lambda: (o if (o := ctx.call('operation.inspect', {'id': operation['id']}))
                               ['state'] in TERMINAL else None), 'operation settled', timeout=30)
    ctx.note('operation=' + settled['id'] + ' state=' + settled['state'] + ' artifacts=' +
             ','.join(i.get('artifact', {}).get('id', '') for i in settled.get('items', [])))
    return settled


@contextmanager
def _local(ctx, *, failure=False, notifications=True, notification_only=False, desktop_menu=False):
    """Core owns profile restoration and helper cleanup, including timeouts."""
    _begin(ctx, show_ui=not ((notification_only and _profile(ctx).get('notification_prepare_cli'))
                             or (desktop_menu and _profile(ctx).get('menu_prepare_background'))))
    profile = ctx.fixture('app-profile')
    root = profile.root
    archive = profile.output_dir
    if failure:
        archive = root + '/tray-blocked'
        _shell(ctx, 'umask 077\nprintf synthetic > ' + shlex.quote(archive) + '\n')
    routes = {action: {'destination': 'local', 'profileId': None, 'shortcut': chord}
              for action, chord in CHORDS.items() if action != 'record'}
    routes['record'] = {'shortcut': CHORDS['record']}
    _patch(ctx, {'actions': routes, 'captureDefaults': {'destination': 'local', 'profileId': None,
                                     'publicationMode': 'default'},
                 'archive': {'root': archive, 'keepUploads': True,
                             'folders': {k: None for k in ('images', 'videos', 'text', 'other')}},
                 'preferences': {'notifications': notifications}})
    yield root


def _clipboard(ctx, image=False):
    if image:
        ctx.blocked('Core has no native image clipboard owner descriptor; text fixture cannot prove image editing', 670)
    fixture = ctx.fixture('events.clipboard')
    ctx.wait(lambda: ctx.clipboard_text() == fixture.text, 'synthetic clipboard ownership')


def _local_input(ctx, *, notification_only=False):
    _clipboard(ctx)
    previous = {o['id'] for o in _recent(ctx)}
    if notification_only and _profile(ctx).get('notification_prepare_cli'):
        # State preparation only. Notification actions still require a drawn
        # banner, guarded real input and exact ActionInvoked correlation.
        ctx.call('action.invoke', {'action': 'clipboard'})
        return previous
    # Emit the toast through real input without spending its short draw window
    # navigating or framing a tray menu. The native binding is checked first.
    binding = ctx.call('ui.snapshot')['diagnostics'].get('shortcuts', {}).get('bindings', {}).get('clipboard', {})
    ctx.expect(binding.get('bound'), 'clipboard shortcut is natively bound')
    ctx.keys(CHORDS['clipboard'])
    return previous


def _local_upload(ctx, *, notification_only=False):
    return _settled(ctx, _new_operation(ctx, _local_input(ctx, notification_only=notification_only), 'clipboard'))


def _notice(ctx, summary, body=None, exclude=()):
    def find():
        matches = [n for n in ctx.notifications() if isinstance(n.get('id'), int) and n['id'] not in exclude
                   and n.get('summary') == summary and (body is None or body in n.get('body', ''))]
        return matches[-1] if matches else None
    return ctx.wait(find, 'desktop notification: ' + summary)


def _no_window(ctx):
    ctx.expect(not _nodes(ctx, 'History', 'page tab'), "put.gd's window is not open")


@recipe('tray.activate', desktop_drawn=True, red=_somewhere_else)
def activate(ctx):
    """A left click on the icon opens the window, which was closed, on History."""
    _begin(ctx, show_ui=False)
    _no_window(ctx)
    ctx._tray_target = 'history'
    _frame(ctx, 'before')
    if _profile(ctx).get('activation_clicks', 1) == 2:
        _icon(ctx)
        ctx.double_click_accessible(_profile(ctx)['icon'])
    else:
        _icon_input(ctx)
    state = ctx.call('ui.history', {'action': 'inspect'})
    ctx.expect(isinstance(state, dict) and bool(state), 'History inspector answers after tray activation')
    ctx.break_here()
    _page(ctx, 'History')
    _frame(ctx, 'after')


def _by_pixels(ctx):
    """Whether this tray exports nothing to AT-SPI (Budgie, Cinnamon, Omarchy), so that it must be seen."""
    return bool(_profile(ctx).get('pixels')) and _icon_node(ctx, timeout=5) is None


@contextmanager
def _drawn_menu(ctx):
    """The menu that a right-click on the drawn icon opens: it has the agreed rows, and no other."""
    from tools.lab.surface_driver.recipes import outcomes
    layout = outcomes.tray_layout()
    glyphs, item = _published_glyphs(ctx)
    with _tray_shown(ctx, item):
        opened = _pixel_menu(ctx, layout, glyphs)
        try:
            served = [r.get('label', '') for r in opened['rows']]
            ctx.expect(len(served) == len(layout) and all(outcomes._agreed(a, b) for a, b in zip(served, layout)),
                       'the tray menu has the agreed rows, in order, and no other')
            unread = [label for label in layout if not opened['read'].get(label)]
            if unread:
                ctx.blocked('the drawn tray menu could not be read for: ' + ', '.join(unread), 670)
            yield opened
        finally:
            _dismiss_drawn_menu(ctx, opened)


def _drawn_menu_is_right(ctx):
    with _drawn_menu(ctx) as opened:
        ctx.break_here()
        ctx.expect(opened['showing'](ctx.target.capture_image(0)) is not None, 'the menu is on the screen')
        _menu_frame(ctx, 'after')


@recipe('tray.context-menu', desktop_drawn=True, checks=('start.tray',), red=_menu_gone)
def context_menu(ctx):
    background = _profile(ctx).get('menu_prepare_background', False)
    _begin(ctx, show_ui=not background)
    _frame(ctx, 'before')
    if _by_pixels(ctx):
        return _drawn_menu_is_right(ctx)
    opened = False
    try:
        _menu(ctx)
        opened = True
        ctx.break_here()
        for name in ('Capture region', 'Other captures', 'Capture region & edit', 'Edit image',
                     'Copy from region', 'Record screen', 'Upload clipboard', 'Files & albums',
                     'Capture delay: none', 'Open put.gd', 'Settings', 'Quit put.gd'):
            _node(ctx, name, 'menu item')
        # Destinations and About put.gd left the tray (2026-11-14); the window has them.
        for name in ('History', 'Destinations', 'About put.gd'):
            ctx.expect(not _nodes(ctx, name, 'menu item'), 'tray menu has no row: ' + name)
        _menu_frame(ctx, 'after')
    finally:
        if opened:
            if background:
                _icon_input(ctx, 'right')
            else:
                ctx.keys('Esc')


def _navigation(interaction, label, target):
    @recipe(interaction, desktop_drawn=True, red=_somewhere_else)
    def navigate(ctx):
        ctx._tray_target = target
        _begin(ctx, show_ui=target != 'history' and not _profile(ctx).get('menu_prepare_background'))
        if target == 'history':
            _no_window(ctx)
        if target == 'settings':
            ctx.view('ui.show', {'view': 'history'})
        _menu(ctx)
        _menu_frame(ctx, 'before')
        if target == 'capture':
            # Change output… closes the Capture output submenu, whose title
            # names the profile's output ("Capture output: …").
            _press(ctx, _output_title(ctx), 'menu item')
        _press(ctx, next((k for k,v in CONTROLS.items() if v == label), label), 'menu item')
        ctx.shell('sleep .5')
        ctx.break_here()
        if target == 'history':
            ctx.expect(bool(ctx.call('ui.history', {'action': 'inspect'})), 'History inspector answers')
            _page(ctx, 'History')
        elif target == 'settings':
            _page(ctx, 'Settings')
        elif target == 'capture':
            _page(ctx, 'Settings')
            ctx.wait(lambda: ctx.call('ui.viewState').get('settings', {}).get('section') == 'Output',
                     'Settings Save & share section')
        elif target == 'editFile':
            state = ctx.call('ui.fileDialog', {'dialog': 'editImage', 'action': 'inspect'})
            ctx.expect(state.get('open'), 'edit image file chooser is open')
        _frame(ctx, 'after')
    navigate.__name__ = interaction.replace('.', '_').replace('-', '_')
    return navigate


for _id, _label, _target in (
    ('tray.menu-history', 'Open put.gd', 'history'),
    ('tray.menu-settings', 'Settings', 'settings'),
    ('tray.menu-change-output', 'Change output…', 'capture'),
):
    globals()[_id.replace('.', '_').replace('-', '_')] = _navigation(_id, _label, _target)


def _row_read(ctx, name, submenu=False):
    """The row that says NAME in the open menu, or in the SUBMENU beside it. Where the desktop keeps the
    old name of a renamed row, every row is read off the screen by itself, the pale grey ones too."""
    policy = _profile(ctx).get('menu', {})
    if not policy.get('names_can_be_old'):
        return _node(ctx, name, 'menu item')
    from PIL import ImageOps
    plain = lambda text: re.sub(r'[\W_]+', '', text).lower()
    column = lambda n: (n['rect'][0], n['rect'][2])
    def find():
        rows = [n for n in ctx.accessible({'application': _profile(ctx)['icon']['application']})
                if n.get('role') in policy['roles'] and n.get('name') and n.get('showing', True) and n['rect'][2] > 0 and n['rect'][3] > 0]
        menu = {column(n) for n in rows if n['name'] == 'Open put.gd'}
        rows = [n for n in rows if menu and (column(n) in menu) is not submenu]
        screen = ctx.target.capture_image(0).convert('L') if rows else None
        for node in rows:
            x, y, w, h = node['rect']
            line = ImageOps.autocontrast(screen.crop((x + 4, y + 2, x + w - 4, y + h - 2)))
            said = plain(''.join(read['text'] for read in _ocr(ctx, ImageOps.expand(line, 10, 255), 7)))
            if said.startswith(plain(name)) if name.endswith('*') else said == plain(name):
                return dict(node, drawn=name)
    return ctx.wait(find, 'visible desktop node: ' + name, timeout=30)


@recipe('tray.menu-output-submenu', desktop_drawn=True, red=_menu_gone)
def output_submenu(ctx):
    """The submenu names the default, when editing and recording save, the actions that go elsewhere in one row, and Change output…"""
    with _local(ctx, desktop_menu=True):
        server = ctx.fixture('loopback-s3')
        _patch(ctx, {'actions': {action: {'destination': 'upload', 'profileId': server.profile_id} for action in ('window', 'desktop')}})
        _menu(ctx)
        _menu_frame(ctx, 'before')
        try:
            _press(ctx, _output_title(ctx), 'menu item')
            _menu_frame(ctx, 'opened', 'output')
            ctx.break_here()
            for index, row in enumerate(('Default: Local only', OUTPUT_ROWS[1], 'Capture window · Capture desktop: Uploads right away*')):
                node = _row_read(ctx, row, submenu=True)
                if 'enabled' not in node:
                    ctx.blocked('AT-SPI needs the enabled state to prove informational output rows are disabled', 670)
                ctx.expect(node.get('enabled') is False, 'output row is informational: %d' % index)
            _row_read(ctx, 'Change output…', submenu=True)
            _menu_frame(ctx, 'after', 'output')
        finally:
            _dismiss_menu(ctx, depth=2)


def _chooser_closed(ctx):
    ctx.call('ui.fileDialog', {'dialog': 'editImage', 'action': 'cancel'})


@recipe('tray.menu-edit-file', desktop_drawn=True, red=_chooser_closed)
def edit_file(ctx):
    _begin(ctx, show_ui=not _profile(ctx).get('menu_prepare_background'))
    _menu(ctx)
    _press(ctx, 'edit-sources', 'menu item')
    _menu_frame(ctx, 'before')
    _press(ctx, 'trayEditFile', 'menu item')
    focused = False
    try:
        chooser = lambda: ctx.call('ui.fileDialog', {'dialog': 'editImage', 'action': 'inspect'}).get('open')
        ctx.wait(chooser, 'real tray input opened the image chooser')
        ctx.break_here()
        ctx.expect(chooser(), 'the image chooser stays open')
        # A desktop whose chooser window has a title to find it by names that window in its profile.
        _focus(ctx, 'trayEditChooser' if 'trayEditChooser' in ctx.profile.get('windows', {}) else 'fileDialog')
        focused = True
        _frame(ctx, 'after')
    finally:
        if focused:
            ctx.keys('Esc')


def _undone(ctx):
    """Red run: the selector goes away again, or the saved file is no longer what was captured or copied."""
    operation, paths, text = ctx._tray
    if text == 'sent':
        from tools.lab.surface_driver.recipes import agents
        agents._object_gone(ctx)
    elif text:
        _shell(ctx, 'printf changed > ' + shlex.quote(paths[0]))
    elif paths:
        seen.spoil(ctx, *paths)
    else:
        ctx.call('operation.cancel', {'id': operation})


def _saved_paths(ctx, settled):
    return [i['local']['path'] for i in settled['items']]


def _drag_and_compare(ctx, identity, action, shown):
    """Drag over the middle of the screen: that part, as it was SHOWN before, is saved here or opens in the editor."""
    x, y, w, h = shown.width // 4, shown.height // 4, shown.width // 2, shown.height // 2
    ctx.drag((x, y), (x + w, y + h))
    if action == 'region':
        settled = _settled(ctx, {'id': identity})
        ctx.expect(settled['state'] == 'completed' and settled['items'][0]['uploadStatus'] == 'local_only', 'the picture was saved here only')
        path = _saved_paths(ctx, settled)[0]
    else:
        ctx.wait(lambda: _recent_state(ctx, identity) == 'editing', 'the picture opens in the editor')
        ctx.focus('editor', raise_window=False)
        path = ctx.target.root + '/files/from-the-editor.png'
        ctx.call('editor.saveCopy', {'id': identity, 'path': path, 'overwrite': True})
    _frame(ctx, 'captured')
    saved = seen.picture(ctx, path)
    seen.keep(ctx, saved, action)
    ctx.expect(saved.size == (w, h), 'the picture has the size of the drag')
    seen.shows(ctx, saved, shown, (x, y), 'the picture is that part of the screen')
    if action == 'edit':
        ctx.call('editor.cancel', {'id': identity})


def _menu_stays(ctx):
    """The window and desktop hotkeys leave the tray menu open, so that it can be captured."""
    for action in ('window', 'desktop'):
        previous = {o['id'] for o in _recent(ctx)}
        _menu(ctx)
        rows = [n['rect'] for n in _nodes(ctx, 'Open put.gd', 'menu item') + _nodes(ctx, 'Quit put.gd', 'menu item')]
        left, top = (round(min(q[i] for q in rows)) for i in (0, 1))
        right, bottom = (round(max(q[i] + q[i + 2] for q in rows)) for i in (0, 1))
        shown = seen.screen(ctx)
        ctx.keys(CHORDS[action])
        settled = _settled(ctx, _new_operation(ctx, previous, action))
        ctx.expect(settled['state'] == 'completed', 'the ' + action + ' was captured')
        _frame(ctx, 'menu-and-' + action)
        ctx.expect(bool(_nodes(ctx, 'Quit put.gd', 'menu item')), 'the menu is still open after the ' + action + ' hotkey')
        if action == 'desktop':
            saved = seen.picture(ctx, _saved_paths(ctx, settled)[0])
            seen.shows(ctx, saved, shown, (0, 0), 'the open menu is in the picture', [left, top, right - left, bottom - top])
        _dismiss_menu(ctx)


def _bound(ctx, action):
    """put.gd's diagnostics once the desktop answered for the shortcut; Budgie's bridge takes a moment."""
    def answered():
        found = ctx.call('ui.snapshot')['diagnostics']
        state = found.get('shortcuts', {}).get('bindings', {}).get(action, {}).get('state')
        return found if state != 'pending' else None
    try:
        return ctx.wait(answered, 'the desktop answers for the shortcut', timeout=15)
    except RecipeFailed:
        return ctx.call('ui.snapshot')['diagnostics']


def _action_recipe(interaction, action, shortcut=False, menu_open=False):
    @recipe(interaction, desktop_drawn=True, timeout=300 if action == 'record' and shortcut else 120, red=_undone)
    def action_recipe(ctx):
        # The moving test picture covers a bar that has the tray, so the menu captures put.gd's own window.
        role = 'trayFixture' if action == 'window' and (
            shortcut or _profile(ctx).get('pixels', {}).get('edge') != 'top') else 'settings'
        with _local(ctx, desktop_menu=not shortcut):
            if shortcut:
                diagnostics = _bound(ctx, action)
                status = diagnostics.get('shortcuts', {})
                if not status.get('available'):
                    ctx.blocked('Resident reports no global shortcut channel: ' +
                                _profile(ctx).get('shortcut_reason', 'desktop channel unavailable'),
                                _profile(ctx).get('shortcut_issue'))
                binding = status.get('bindings', {}).get(action, {})
                ctx.note('native shortcut channel=' + str(status.get('channel')) + ' binding=' + json.dumps(binding, sort_keys=True))
                if not binding.get('bound'):
                    helper = diagnostics.get('capabilities', {}).get('source', {}).get('helper', {})
                    ctx.note('native binding=' + json.dumps(binding))
                    if helper.get('outdated'):
                        ctx.blocked('Guest GNOME helper is outdated (' + str(helper.get('extensionVersion')) +
                                    ' vs packaged ' + str(helper.get('packagedExtensionVersion')) +
                                    ') and omits binding: ' + action, 670)
                ctx.expect(binding.get('bound'), 'test shortcut bound: ' + action)
            if action == 'window':
                if role == 'trayFixture':
                    ctx.fixture('selector-desktop').command('freeze')
                _focus(ctx, role)
            if action == 'clipboard':
                server = ctx.fixture('loopback-s3')
                _patch(ctx, {'actions': {'clipboard': {'destination': 'upload', 'profileId': server.profile_id}}})
                _clipboard(ctx)
            previous = {o['id'] for o in _recent(ctx)}
            shown = seen.screen(ctx)
            if not shortcut or menu_open:
                _menu(ctx)
            _menu_frame(ctx, 'before')
            if shortcut:
                ctx.keys(CHORDS[action])
            else:
                if action in ('window', 'desktop'):
                    _press(ctx, 'other-captures', 'menu item')
                _press(ctx, action, 'menu item')
            operation = _new_operation(ctx, previous, action)
            if action in ('region', 'edit', 'record'):
                ctx.expect(operation['state'] not in {'failed', 'interrupted'}, 'selector opened without an error')
                if menu_open:
                    ctx.expect(not _nodes(ctx, 'Quit put.gd', 'menu item'), 'shortcut closed tray menu')
                _frame(ctx, 'after')
                ctx._tray = operation['id'], [], False
                ctx.break_here()
                name = 'Recording region' if action == 'record' else 'Capture region'
                try:
                    ctx.wait(lambda: _recent_state(ctx, operation['id']) not in TERMINAL
                             and any((n.get('rect') or [0, 0, 0, 0])[2] > 0 for n in ctx.accessible(
                                 {'owned': True, 'name': name, 'visible': True, 'showing': True})),
                             'the selector is on the screen', timeout=8)
                except RecipeFailed:
                    ctx.note('selector: ' + _recent_state(ctx, operation['id']) + ' ' + json.dumps(
                        [{k: n.get(k) for k in ('role', 'visible', 'showing', 'rect', 'pid')} for n in ctx.accessible({'name': name})]))
                    raise
                # If targeting is refused, fixture teardown owns selector
                # cleanup; never retry keyboard input through a failed guard.
                _focus(ctx, 'recsel' if action == 'record' else 'region')
                if action != 'record' and not menu_open:
                    _drag_and_compare(ctx, operation['id'], action, shown)
                    return
                ctx.keys('Esc')
                # A real cancellation also establishes that the shortcut did
                # not merely admit work which failed before showing a selector.
                settled = _settled(ctx, operation)
                ctx.expect(settled['state'] == 'cancelled', 'selector cancelled through real Escape input')
                if action == 'record' and shortcut:
                    _record_toggle(ctx)
                if menu_open:
                    _menu_stays(ctx)
            elif action == 'clipboard':
                settled = _settled(ctx, operation)
                ctx.expect(settled['state'] == 'completed' and [i['uploadStatus'] for i in settled['items']] == ['uploaded'],
                           'the clipboard was uploaded')
                notice = _notice(ctx, 'Upload complete')
                _drawn_notice(ctx, notice)
                _frame(ctx, 'after')
                from tools.lab.surface_driver.recipes import agents
                row = next(h for h in ctx.call('history.list', {'limit': 5})['records'] if h.get('operationId') == operation['id'])
                ctx._agents = {'link': ctx.call('history.detail', {'id': row['id']})['link']}
                ctx._tray = operation['id'], [], 'sent'
                ctx.break_here()
                served = agents._fetch(ctx, ctx._agents['link'])
                ctx.expect(served['status'] == 200 and served['sha256'] == hashlib.sha256(ctx.fixture('events.clipboard').text.encode()).hexdigest(),
                           'the server has the text that was copied')
                ctx.expect((ctx.clipboard_text() or '').strip() == ctx._agents['link'], 'the clipboard has the link')
            else:
                settled = _settled(ctx, operation)
                ctx.expect(settled['state'] == 'completed' and settled.get('items'), 'local action completed')
                ctx.expect(all(i.get('uploadStatus') == 'local_only' and i.get('local', {}).get('status') == 'saved'
                               for i in settled['items']), 'every output saved locally without publication')
                _frame(ctx, 'after')
                paths = _saved_paths(ctx, settled)
                ctx._tray = operation['id'], paths, False
                ctx.break_here()
                _shows_window(ctx, seen.picture(ctx, paths[0]), action, role)
    action_recipe.__name__ = interaction.replace('.', '_').replace('-', '_')
    return action_recipe


for _action in LABELS:
    _id = 'tray.menu-' + {'edit': 'capture-region-edit', 'record': 'record',
                         'clipboard': 'upload-clipboard'}.get(_action, 'capture-' + _action)
    globals()[_id.replace('.', '_').replace('-', '_')] = _action_recipe(_id, _action)
    _id = 'shortcut.' + _action
    globals()[_id.replace('.', '_').replace('-', '_')] = _action_recipe(_id, _action, shortcut=True)

shortcut_closes_tray_menu = _action_recipe('shortcut.closes-tray-menu', 'region', shortcut=True, menu_open=True)


def _marks_lost(ctx):
    """Red run: the blur and the redaction leave the edit, as if put.gd had lost them before saving."""
    from tools.lab.surface_driver.recipes import editor
    editor._forget_marks(ctx)


@recipe('editor.save-copy', 'editor.upload', needs=('image', 'file-dialog-fallback'), desktop_drawn=True, timeout=420,
        checks=('capture.all-then-edit',), red=_marks_lost)
def capture_then_edit(ctx):
    """Three hotkeys save a region, a window and the whole screen, each with its row in History. The fourth takes a region
    into the editor: the blur and the redaction drawn there are in the saved copy and in the picture on the server."""
    from tools.lab.surface_driver.recipes import dialogs, editor
    dialogs._backend(ctx, 'fallback')
    with _local(ctx):
        server = ctx.fixture('loopback-s3')
        _patch(ctx, {'actions': {'edit': {'destination': 'upload', 'profileId': server.profile_id}}})
        ctx.fixture('selector-desktop').command('freeze')
        def capture(action):
            previous, shown = {o['id'] for o in _recent(ctx)}, seen.screen(ctx)
            ctx.keys(CHORDS[action])
            operation = _new_operation(ctx, previous, action)
            if action in ('region', 'edit'):
                ctx.wait(lambda: any((n.get('rect') or [0, 0, 0, 0])[2] > 0 for n in ctx.accessible(
                    {'owned': True, 'name': 'Capture region', 'visible': True, 'showing': True})), 'the selector is on the screen', timeout=8)
                _focus(ctx, 'region')
            return operation['id'], shown
        for action in ('region', 'window', 'desktop'):
            _focus(ctx, 'trayFixture')
            identity, shown = capture(action)
            if action == 'region':
                _drag_and_compare(ctx, identity, action, shown)
            else:
                settled = _settled(ctx, {'id': identity})
                ctx.expect(settled['state'] == 'completed', 'the ' + action + ' was captured')
                saved = seen.picture(ctx, _saved_paths(ctx, settled)[0])
                seen.keep(ctx, saved, action)
                _shows_window(ctx, saved, action, 'trayFixture')
                _frame(ctx, action)
            ctx.expect(any(h.get('operationId') == identity for h in ctx.call('history.list', {'limit': 5})['records']),
                       'History has the ' + action)
        op, shown = capture('edit')
        ctx._editor = op
        x, y, w, h = shown.width // 4, shown.height // 4, shown.width // 2, shown.height // 2
        ctx.drag((x, y), (x + w, y + h))
        ctx.wait(lambda: _recent_state(ctx, op) == 'editing', 'the picture opens in the editor')
        try:
            _focus(ctx, 'editor')
            for kind, (left, top, wide, high) in (('blur', (w // 8, h // 8, w // 3, h // 3)), ('redact', (w * 5 // 8, h * 5 // 8, w // 4, h // 4))):
                editor._tool(ctx, op, kind)
                ctx.drag(editor._point(ctx, op, left, top), editor._point(ctx, op, left + wide, top + high))
            marks = ctx.wait(lambda: (s if len(s := editor._inspect(ctx, op)['shapes']) == 2 else None), 'a blur and a redaction are drawn')
            _frame(ctx, 'marked')
            ctx.break_here()
            def edited(path, where):
                picture = seen.picture(ctx, path)
                seen.keep(ctx, picture, where)
                ctx.expect(picture.size == (w, h), 'the picture %s has the size of the drag' % where)
                part, (blur, mask) = shown.crop((x, y, x + w, y + h)), ([r[0], r[1], r[0] + r[2], r[1] + r[3]] for r in (m['rect'] for m in marks))
                ctx.expect(picture.crop(mask).getextrema() == ((0, 0),) * 3, 'the redaction is black in the picture ' + where)
                ctx.expect(seen.alike(picture.crop(blur), part.crop(blur)) < .97, 'the blur is in the picture ' + where)
                for box in (blur, mask):
                    part.paste(picture.crop(box), box)
                ctx.expect(seen.alike(picture, part) >= seen.SHARE, 'the rest of the picture %s is what the screen showed' % where)
                return picture
            chooser = lambda: ctx.call('editor.fileDialog', {'id': op, 'action': 'inspect'})
            ctx.click('editorSaveCopy', window='editor')
            dialogs._ready(ctx, chooser, 'fallback', 'save')
            path = editor._copy_path(ctx)
            dialogs._input(ctx, 'fallback', path, 'save', chooser)
            ctx.wait(lambda: (editor._inspect(ctx, op)['view']['lastSave'] or {}).get('path') == path, 'the copy is saved where the dialog said')
            copy = edited(path, 'in the saved copy')
            _focus(ctx, 'editor')
            ctx.click('editorUpload', window='editor')
            settled = _settled(ctx, {'id': op})
            ctx.expect(settled['state'] == 'completed' and [i['uploadStatus'] for i in settled['items']] == ['uploaded'], 'the edited picture was uploaded')
        finally:
            if _recent_state(ctx, op) == 'editing':
                ctx.call('editor.cancel', {'id': op})
        row = next(r for r in ctx.call('history.list', {'limit': 5})['records'] if r.get('operationId') == op)
        link, path = ctx.call('history.detail', {'id': row['id']})['link'], editor._copy_path(ctx)
        _shell(ctx, 'python3 -c ' + shlex.quote('import sys,urllib.request;open(sys.argv[2],"wb").write(urllib.request.urlopen(sys.argv[1],timeout=10).read())')
               + ' ' + shlex.quote(link) + ' ' + shlex.quote(path))
        ctx.expect(seen.alike(edited(path, 'on the server'), copy) == 1, 'the server has the same picture as the saved copy')
        ctx.wait(lambda: (ctx.clipboard_text() or '').strip() == link, 'the link is on the clipboard')
        _frame(ctx, 'after')


def _drawn_over(ctx):
    ctx.call('editor.apply', {'id': ctx._tray[0], 'commands': [{'op': 'add', 'shape': {'kind': 'redact', 'rect': [50, 50, 300, 200]}}]})


@recipe('tray.menu-edit-clipboard', desktop_drawn=True, red=_drawn_over)
def edit_clipboard(ctx):
    """Edit clipboard image opens the picture another program copied, pixel for pixel."""
    from tools.lab.surface_driver.fixtures.clipboard import owner
    with _local(ctx) as root:
        source = ctx.fixture('image').path
        owner(ctx._fixture_manager.scope, source, 'image/png', name='picture-clipboard')
        previous = {o['id'] for o in _recent(ctx)}
        _menu(ctx)
        _press(ctx, 'edit-sources', 'menu item')
        _menu_frame(ctx, 'before')
        _press(ctx, 'trayEditClipboard', 'menu item')
        operation = _new_operation(ctx, previous, 'edit')
        operation = ctx.wait(lambda: (o if (o := ctx.call('operation.inspect', {'id': operation['id']}))
                                      ['state'] == 'editing' else None), 'clipboard image editor')
        ctx._tray = operation['id'], [], False
        try:
            _frame(ctx, 'after')
            ctx.break_here()
            path = root + '/from-clipboard.png'
            ctx.call('editor.saveCopy', {'id': operation['id'], 'path': path})
            opened, copied = seen.picture(ctx, path), seen.picture(ctx, source)
            ctx.expect(opened.size == copied.size and opened.tobytes() == copied.tobytes(),
                       'the editor has the picture that was on the clipboard')
        finally:
            ctx.call('editor.cancel', {'id': operation['id']})


@recipe('notification.saved-locally', desktop_drawn=True, red=_banners_gone)
def saved_locally(ctx):
    with _local(ctx, notification_only=True):
        op = _local_upload(ctx, notification_only=True)
        ctx.expect(op['state'] == 'completed' and op['items'], 'local clipboard operation completed')
        ctx.expect(all(i['local']['status'] == 'saved' and i['uploadStatus'] == 'local_only' for i in op['items']),
                   'saved-local toast agrees with operation inspection')
        _drawn_notice(ctx, _notice(ctx, 'Saved locally', 'Saved locally'))
        _frame(ctx, 'after')


@recipe('tray.icon-attention', desktop_drawn=True, red=_menu_gone)
def local_failure_attention(ctx):
    fixture = ctx.fixture('tray-attention')
    original = fixture.operation_id
    # The failure badge leaves the icon after eight seconds; the menu row stays until opened.
    # The tray's own history proves the badge showed; frame it while it still does.
    tray = lambda: ctx.call('ui.snapshot')['diagnostics'].get('trayIcon', {})
    ctx.wait(lambda: any(step.get('activity') == 'failed' for step in tray().get('history', [])),
             'the failure badge showed on the tray icon')
    if tray().get('activity') == 'failed':
        _frame(ctx, 'failure-badge')
    else:
        ctx.note('failure badge had already timed out before the first frame')
    _menu(ctx)
    ctx.break_here()
    _node(ctx, 'Local save failed', 'menu item')
    _frame(ctx, 'attention-row')
    fixture.retry()
    retried = _settled(ctx, fixture.state)
    ctx.expect(retried['id'] == original and all(i['local']['status'] == 'saved' for i in retried['items']), 'retry retains operation and saves each item')
    _node(ctx, 'Local save failed', 'menu item')
    _press(ctx, 'Local save failed', 'menu item')
    ctx.wait(lambda: ctx.call('ui.viewState').get('settings', {}).get('section') == 'Output', 'attention opens local-copy settings')
    _menu(ctx)
    try:
        ctx.expect(not _nodes(ctx, 'Local save failed', 'menu item'), 'attention click clears latch')
        _frame(ctx, 'after')
        ctx.review('Compare the panel danger glyph and badge with idle')
    finally:
        _dismiss_menu(ctx)


@recipe('notification.local-save-failed', desktop_drawn=True, red=_banners_gone)
def local_save_failed_notice(ctx):
    with _local(ctx, failure=True, notification_only=True):
        previous = _local_input(ctx, notification_only=True)
        notice = _notice(ctx, 'Local save failed')
        _drawn_notice(ctx, notice)
        op = _settled(ctx, _new_operation(ctx, previous, 'clipboard'))
        ctx.expect(op['state'] == 'failed' and op['items'], 'genuine local obstruction failed the operation')
        ctx.expect(all(i['uploadStatus'] == 'local_only' and i['local']['status'] == 'failed' for i in op['items']), 'failed local copies were not published')
        ctx.expect('save-diagnostics' in notice.get('actions', []), 'native failure banner offers diagnostics')
        _frame(ctx, 'after')


@recipe('tray.menu-attention', desktop_drawn=True, timeout=240, red=_menu_gone)
def failed_uploads_row(ctx):
    """A failed upload leaves a row in the menu; opening it shows the failed uploads and takes the row away."""
    ctx.expect(ctx.fixture('tray-failed').state['state'] in ('failed', 'partial'), 'the storage server refused the upload')
    rows = lambda: _nodes(ctx, 'Failed uploads (1)', 'menu item')
    _menu(ctx)
    ctx.break_here()
    try:
        ctx.wait(rows, 'the menu has the row Failed uploads (1)', timeout=10)
    except RecipeFailed:
        ctx.note('rows: ' + json.dumps([[n.get(k) for k in ('name', 'role', 'visible', 'showing', 'rect')]
                                        for n in ctx.accessible({'application': _profile(ctx)['icon']['application']})
                                        if 'menu' in n.get('role', '') and (n.get('showing') or 'ailed' in n.get('name', ''))]))
        raise
    _frame(ctx, 'attention-row')
    _press(ctx, 'Failed uploads (1)', 'menu item')
    _page(ctx, 'History')
    ctx.wait(lambda: ctx.call('ui.history', {'action': 'inspect'})['query']['uploadStatus'] == 'failed',
             'the row opens History on the failed uploads')
    _frame(ctx, 'failed-uploads')
    _menu(ctx)
    try:
        ctx.expect(not rows(), 'the row is gone once it was opened')
        _frame(ctx, 'after')
    finally:
        _dismiss_menu(ctx)


@recipe('notification.preference-off', desktop_drawn=True, red=_notifications_on)
def notifications_off(ctx):
    with _local(ctx, notifications=False, notification_only=True):
        # A Notify call can be observed before its method return supplies the
        # notification ID. Preserve the monitor timestamp in the identity.
        identity = lambda n: (n.get('id'), n.get('at'), n.get('summary'), n.get('body'))
        old_ids = {identity(n) for n in ctx.notifications()}
        ctx.break_here()
        op = _local_upload(ctx, notification_only=True)
        ctx.expect(op['state'] == 'completed', 'operation still completes with notifications disabled')
        # Observe a bounded quiet window as well as the terminal resident state.
        _shell(ctx, "python3 -c 'import time; time.sleep(1)'\n")
        ctx.call('ui.snapshot')
        ctx.expect(not [n for n in ctx.notifications() if identity(n) not in old_ids
                        and n.get('summary') == 'Saved locally'], 'operation toast suppressed')
        _frame(ctx, 'after')


def _older_banners_away(ctx, notice):
    """Mako keeps an earlier run's failure banner until someone closes it: only this one may be read or clicked."""
    if ctx.profile.get('notification_server') != 'mako':
        return
    script = """import json,subprocess
for n in json.loads(subprocess.run(['makoctl','list','-j'],stdout=subprocess.PIPE,check=True).stdout):
    if n['app_name']=='put.gd' and n['summary']==SUMMARY and n['id']!=ID: subprocess.run(['makoctl','dismiss','-n',str(n['id'])],check=True)
""".replace('SUMMARY', repr(notice['summary'])).replace('ID', repr(notice['id']))
    _shell(ctx, 'python3 -c ' + shlex.quote(script))


def _mako_action(ctx, notice, action):
    """Mako draws no buttons: a click on the banner does its default action, makoctl does any other one."""
    summary = ' '.join(notice['summary'].split())
    _older_banners_away(ctx, notice)
    if ctx.recipe.red is _banners_gone:
        ctx.break_here()
    if action != 'default':
        _drawn_notice(ctx, notice)
        ran = ctx.shell('makoctl invoke -n %d %s' % (notice['id'], shlex.quote(action)))
        ctx.expect(ran['returncode'] == 0, 'makoctl does the action ' + action)
    else:
        def banner(image):
            left = image.width - ctx.profile['notifications']['ocr_area']['width']
            lines = _ocr(ctx, image.crop((left, 30, image.width, image.height // 2)))
            found = [l['rect'] for l in lines if summary in ' '.join(l['text'].split())]
            return [found[0][0] + left, found[0][1] + 30, *found[0][2:]] if found else None
        x, y, w, h = ctx.wait(lambda: banner(ctx.target.capture_image(0)), 'the banner is on the screen', timeout=6)
        ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda image: banner(image) is not None)
    ctx.wait(lambda: any(e['action'] == action for n in ctx.notifications() if n['id'] == notice['id']
                         for e in n.get('action_events', [])), 'mako reports the action ' + action, timeout=5)


def _action(ctx, notice, action):
    if ctx.profile.get('notification_server') == 'mako':
        _mako_action(ctx, notice, action)
    else:
        ctx.notification_action(notice['id'], action)
    current = next(n for n in ctx.notifications() if n.get('id') == notice['id'])
    ctx.expect(any(e.get('action') == action for e in current.get('action_events', [])),
               'ActionInvoked belongs to the exact notification ID and action')
    ctx.note('notification action=' + action + ' evidence=' + json.dumps({k: current.get(k) for k in
             ('id', 'sender', 'server', 'at', 'action_events', 'closed')}))
    return current


@contextmanager
def _other_windows(ctx):
    """Yields a function: windows of other programs that opened since. They are closed at the end, on Hyprland only."""
    hyprland = (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl'
    windows = lambda: json.loads(_shell(ctx, 'hyprctl clients -j')) if hyprland else []
    before = {w['address'] for w in windows()}
    fresh = lambda: [w for w in windows() if w['address'] not in before and 'putgd' not in w['class'] and w['mapped']]
    try:
        yield fresh
    finally:
        if hyprland:
            until = time.monotonic() + 15      # the browser or file manager may still be starting
            while not fresh() and time.monotonic() < until:
                ctx.shell('sleep .5')
            for window in fresh():
                close = 'hl.dsp.window.close({window="address:%s"})' % window['address']
                ctx.shell('hyprctl dispatch ' + shlex.quote(close) + ' | grep -qx ok || hyprctl dispatch closewindow address:' + window['address'])
            ctx.shell('sleep 1')


def _host_opened(ctx, target, after=0):
    # Read only our private persistent log; do not export unrelated log records.
    script = """python3 - <<'PYLOG'
import json,os
from datetime import datetime
from pathlib import Path
rows=[]
for path in Path(os.environ['XDG_STATE_HOME']).rglob('putgd-*.jsonl'):
 for line in path.read_text().splitlines():
  try: row=json.loads(line)
  except ValueError: continue
  if row.get('message')=='Opened on the host' and row.get('fields',{}).get('target')==TARGET and datetime.fromisoformat(row['time'].replace('Z','+00:00')).timestamp()>=AFTER:
   rows.append(row)
print('opened' if rows else '')
PYLOG
""".replace('TARGET', repr(target)).replace('AFTER', repr(after))
    ctx.wait(lambda: _shell(ctx, script) == 'opened', 'accepted host open: ' + target)


def _diagnostics(ctx, *, reveal=False, denied=False, read=False):
    with _local(ctx, failure=True, notification_only=True) as root:
        folder = ctx._tray_folder = root + '/diagnostics'
        _shell(ctx, 'mkdir -m ' + ('500' if denied else '700') + ' -- ' + shlex.quote(folder))
        _patch(ctx, {'preferences': {'diagnostics': {'debugLogging': False, 'packageFolder': folder}}})
        previous = _local_input(ctx, notification_only=True)
        notice = _notice(ctx, 'Local save failed')
        if denied:
            ctx.break_here()
        _action(ctx, notice, 'save-diagnostics')
        result = _notice(ctx, 'Diagnostics not saved' if denied else 'Diagnostics saved')
        if denied or read:
            if read:
                ctx.break_here()
            _drawn_notice(ctx, result)
        else:
            ctx.break_here()
            # Consume the one banner slot immediately, before inspecting the
            # journal/package or taking a frame. Both shells serialize banners.
            with _other_windows(ctx) as opened:
                _action(ctx, result, 'show-in-folder')
                if reveal:
                    _host_opened(ctx, 'diagnostics-folder', result.get('at', 0))
                    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
                        ctx.wait(opened, 'a file manager window opens', timeout=20)
                        _frame(ctx, 'folder')
        op = _settled(ctx, _new_operation(ctx, previous, 'clipboard'))
        ctx.expect(op['state'] == 'failed', 'local obstruction produced the diagnostic source operation')
        if denied:
            ctx.expect(not _shell(ctx, 'find ' + shlex.quote(folder) + " -maxdepth 1 -name '*.zip' -print"),
                       'failed diagnostics produced no package')
        else:
            ctx.expect('Nothing was uploaded.' in result.get('body', ''), 'package was saved without publication')
            package = ctx.shell("python3 - <<'PYZIP'\nimport zipfile\nfrom pathlib import Path\nfiles=list(Path(" +
                          repr(folder) + ").glob('*.zip'))\nassert len(files)==1\nwith zipfile.ZipFile(files[0]) as z: assert z.testzip() is None\nprint(files[0].name)\nPYZIP")
            name = package['stdout'].strip()
            ctx.expect(package['returncode'] == 0 and name.endswith('.zip'), 'one valid diagnostics package exists in the selected private folder')
            if read:
                body = ''.join(result['body'].split())
                ctx.expect(name in body and re.search(r'[KM]B', body) and folder.rsplit('/', 1)[1] in body,
                           'the banner names the file, its size and its folder')
            told = ctx.shell('python3 -c ' + shlex.quote('import sys,zipfile;z=zipfile.ZipFile(sys.argv[1]);print(sum(sys.argv[2].encode() in z.read(n) for n in z.namelist()))')
                             + ' ' + shlex.quote(folder + '/' + name) + ' ' + shlex.quote(op['id']))
            ctx.expect(told['returncode'] == 0 and int(told['stdout']) > 0, 'the package tells about this very upload')
        _frame(ctx, 'after')


@recipe('notification.save-diagnostics', desktop_drawn=True, red=_package_gone)
def save_diagnostics(ctx):
    _diagnostics(ctx)


def _last_banner_gone(ctx):
    """Red run: the desktop takes the banner away as soon as it comes."""
    _banners_gone(ctx)


@recipe('notification.diagnostics-saved', desktop_drawn=True, red=_last_banner_gone)
def diagnostics_saved(ctx):
    _diagnostics(ctx, read=True)


@recipe('notification.show-in-folder', desktop_drawn=True, red=_package_gone)
def show_in_folder(ctx):
    _diagnostics(ctx, reveal=True)


def _put_gd_frozen(ctx):
    """Red run: put.gd stands still, so it can't close the banner that was used."""
    ctx.shell('kill -STOP %d' % ctx._tray_pid)


@recipe('notification.resident-close', desktop_drawn=True, red=_put_gd_frozen)
def resident_close(ctx):
    """A banner with a button stays until it is used, off GNOME and Plasma; then put.gd closes it."""
    with _local(ctx, failure=True, notification_only=True) as root:
        _shell(ctx, 'mkdir -m 700 -- ' + shlex.quote(root + '/diagnostics'))
        _patch(ctx, {'preferences': {'diagnostics': {'debugLogging': False, 'packageFolder': root + '/diagnostics'}}})
        _local_input(ctx, notification_only=True)
        notice = _notice(ctx, 'Local save failed')
        stays = _profile(ctx)['resident_notifications']
        ctx.expect(bool(notice.get('hints', {}).get('resident')) == stays, 'resident hint agrees with desktop policy')
        ctx.expect(notice.get('timeout') == (0 if stays else 10000), 'action banner timeout agrees with desktop policy')
        _frame(ctx, 'banner')
        ctx._tray_pid = ctx.tray()[0]['pid']
        ctx.break_here()
        try:
            _action(ctx, notice, 'save-diagnostics')
            closed = lambda: next((n.get('closed') for n in ctx.notifications() if n.get('id') == notice['id']), None)
            ctx.note('closed=%s' % json.dumps(ctx.wait(closed, 'the used banner is closed', timeout=6)))
        finally:
            ctx.shell('kill -CONT %d' % ctx._tray_pid)
        _notice(ctx, 'Diagnostics saved')
        _frame(ctx, 'after')


@recipe('notification.diagnostics-not-saved', desktop_drawn=True, red=_folder_open)
def diagnostics_not_saved(ctx):
    """A folder that can't be written to: Diagnostics not saved. A package that is gone: Show in folder failed."""
    _diagnostics(ctx, denied=True)
    ctx.call('ui.show', {'view': 'settings'})
    folder = ctx._tray_folder
    _shell(ctx, 'chmod 700 -- ' + shlex.quote(folder))
    known = {n['id'] for n in ctx.notifications()}
    ctx.call('action.invoke', {'action': 'clipboard'})
    _action(ctx, _notice(ctx, 'Local save failed', exclude=known), 'save-diagnostics')
    saved = _notice(ctx, 'Diagnostics saved', exclude=known)
    _shell(ctx, 'rm -f -- %s/*.zip' % shlex.quote(folder))
    _action(ctx, saved, 'show-in-folder')
    _drawn_notice(ctx, _notice(ctx, 'Show in folder failed', exclude=known))
    _frame(ctx, 'show-in-folder-failed')


@recipe('notification.recording-stopped', desktop_drawn=True, red=_banners_gone)
def recording_stopped(ctx):
    fixture = ctx.fixture('recording-budget-stop')
    notice = _notice(ctx, 'Recording stopped', body='Largest file')
    _drawn_notice(ctx, notice)
    state = ctx.call('recording.inspect', {'id': fixture.recording_id})
    ctx.expect(state['state'] == 'reviewing' and state.get('stopReason') == 'budget',
               'budget stop retains the exact recording for private review')
    _frame(ctx, 'after')


@recipe('notification.incomplete-uploads', desktop_drawn=True, timeout=300, red=_banners_gone)
def incomplete_uploads(ctx):
    fixture = ctx.fixture('upload-incomplete')
    notice = _notice(ctx, 'Incomplete uploads left')
    _drawn_notice(ctx, notice)
    state = ctx.call('operation.inspect', {'id': fixture.operationId})
    ctx.expect(state['state'] in ('failed', 'partial'), 'multipart failure retained its exact operation')
    _frame(ctx, 'after')


def _left_click(ctx):
    """Red run: the icon does react, as it does to a left click: History opens."""
    _icon_input(ctx)
    ctx.shell('sleep 1')


@contextmanager
def _asked_of_icon(ctx):
    """Yields a function: what the bar has passed on to put.gd's icon since (Activate, SecondaryActivate, Scroll, ...)."""
    owner = ctx.tray()[0]['owner']
    log = ctx.target.root + '/files/icon-calls.log'
    started = ctx.shell('nohup busctl --user --json=short --match=%s monitor > %s 2>/dev/null & echo $!' % (
        shlex.quote("type='method_call',interface='org.kde.StatusNotifierItem',destination='" + owner + "'"), shlex.quote(log)))
    pid = int(started['stdout'])
    ctx.shell('sleep 1')
    try:
        yield lambda: re.findall(r'"member":"(\w+)"', _shell(ctx, 'cat -- ' + shlex.quote(log)))
    finally:
        ctx.shell('kill %d' % pid)


@recipe('tray.scroll-noop', desktop_drawn=True, red=_left_click)
def scroll_noop(ctx):
    """The bar passes a middle click and the wheel on to put.gd's icon, and nothing happens."""
    _begin(ctx)
    _page(ctx, 'Settings')
    before = {o['id'] for o in _recent(ctx)}
    point = _point(ctx, _icon(ctx))
    _frame(ctx, 'before')
    with _asked_of_icon(ctx) as asked:
        _icon_input(ctx, button='middle')
        ctx.scroll_accessible(_profile(ctx)['icon'], clicks=2)
        ctx.scroll_accessible(_profile(ctx)['icon'], clicks=-2)
        ctx.shell('sleep 1')
        calls = asked()
        ctx.note('the bar passed on: ' + ' '.join(calls))
        ctx.expect('SecondaryActivate' in calls and 'Scroll' in calls, "the middle click and the wheel reached put.gd's icon")
        ctx.break_here()
    started = {o['id'] for o in _recent(ctx)} - before
    for identity in started:
        ctx.call('operation.cancel', {'id': identity})
    ctx.expect(not started, 'middle click/scroll admit no operation')
    ctx.expect(not _nodes(ctx, 'Quit put.gd', 'menu item'), 'middle click/scroll open no tray menu')
    _page(ctx, 'Settings')
    _frame(ctx, 'after')


@recipe('tray.icon-idle', desktop_drawn=True, checks=('start.tray',), red=_upload_starts)
def idle(ctx):
    """The bar shows put.gd's own icon in the colour of the bar's other icons, and its menu has no warning."""
    _begin(ctx, show_ui=not _profile(ctx).get('menu_prepare_background'))
    ctx.expect(all(o['state'] in TERMINAL for o in _recent(ctx)), 'resident has no active operation')
    glyphs, _ = _published_glyphs(ctx)
    ctx.break_here()
    box, panel, image = _on_bar(ctx, glyphs)
    look, other = _look(ctx, box, 'idle'), tray_look.neighbours_colour(image, panel, box)
    ctx.note('icon colour %s, its neighbours %s' % (look.main_colour(), other))
    ctx.expect(look.share('plain') > .95, 'the icon has no status colour')
    ctx.expect(other and max(abs(a - b) for a, b in zip(look.main_colour(), other)) <= 64,
               "the icon has the colour of the bar's other icons")
    _frame(ctx, 'before')
    # app-profile starts a fresh private resident; there is no prior attention
    # latch to clear. Observe all menu labels together instead of repeatedly
    # walking the shell tree for names which should be absent.
    if _by_pixels(ctx):
        return _drawn_menu_is_right(ctx)
    _menu(ctx)
    try:
        policy = _profile(ctx).get('menu', {})
        rows = ctx.accessible({'name': '*', 'role': policy.get('role', 'menu item'),
                               'application': _profile(ctx)['icon']['application'],
                               'visible': True, 'showing': True})
        names = set()
        for node in rows:
            rect = node.get('rect')
            if isinstance(rect, dict):
                rect = [rect[k] for k in ('x', 'y', 'width', 'height')]
            if (node.get('visible') and node.get('showing') and rect and min(rect[:2]) >= 0
                    and min(rect[2:]) > 0):
                names.add(node.get('name'))
        ctx.expect('Cancel upload' not in names, 'idle menu has no cancel-upload row')
        ctx.expect(not names.intersection({'Local save failed', 'Destination error',
                   'Capture failed', 'Action failed'}), 'idle menu has no attention latch')
        _frame(ctx, 'after')
    finally:
        _dismiss_menu(ctx)


def _pointer_away(ctx):
    """Red run: the pointer leaves the icon."""
    ctx.hover(960, 700)
    ctx.shell('sleep 1')


@recipe('tray.tooltip', desktop_drawn=True, red=_pointer_away)
def tooltip(ctx):
    _begin(ctx, show_ui=not _profile(ctx).get('menu_prepare_background'))
    icon = _icon(ctx)
    ctx.hover_accessible(_profile(ctx)['icon'])
    rows = ctx.tray()
    ctx.expect(len(rows) == 1, 'one owned status notifier')
    ctx.note('SNI tooltip=' + json.dumps(rows[0]['tooltip']))
    ctx.break_here()
    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        # Waybar's tooltip has no accessible node: read it under the bar, around the icon.
        box = (max(0, icon['rect'][0] - 200), 30, icon['rect'][0] + 300, 130)
        ctx.wait(lambda: any(rows[0]['tooltip']['title'] in line['text'] for line in _ocr(ctx, ctx.target.capture_image(0).crop(box))),
                 'the tooltip is drawn at the icon', timeout=6)
        _frame(ctx, 'after')
        return
    policy = {'role': 'tool tip', 'application': _profile(ctx)['icon']['application'],
              'visible': True, 'showing': True}
    try:
        ctx.wait(lambda: ctx.accessible(policy), 'drawn shell tooltip', timeout=5)
    except RecipeFailed:
        ctx.blocked('SNI tooltip metadata is available, but the drawn tooltip is absent from shell accessibility', 670)
    _frame(ctx, 'after')


@recipe('tray.menu-shortcut-suffix', desktop_drawn=True)
def shortcut_suffix(ctx):
    with _local(ctx, desktop_menu=True):
        _menu(ctx)
        depth = 1
        try:
            for action in ('region', 'edit', 'record', 'clipboard'):
                node = _node(ctx, LABELS[action], 'menu item')
                accelerator = node.get('accelerator')
                if not accelerator:
                    ctx.blocked('Shell menu exposes no accelerator metadata for ' + action, 670)
                ctx.expect(accelerator == CHORDS[action], 'menu accelerator agrees with accepted shortcut: ' + action)
            _press(ctx, 'other-captures', 'menu item')
            depth = 2
            for action in ('window', 'desktop'):
                node = _node(ctx, LABELS[action], 'menu item')
                accelerator = node.get('accelerator')
                if not accelerator:
                    ctx.blocked('Shell menu exposes no accelerator metadata for ' + action, 670)
                ctx.expect(accelerator == CHORDS[action], 'menu accelerator agrees with accepted shortcut: ' + action)
            _menu_frame(ctx, 'after')
        finally:
            _dismiss_menu(ctx, depth=depth)


BIG = 48 * 1024 * 1024


@recipe('tray.icon-uploading', desktop_drawn=True, timeout=240, red=_uploads_over)
def uploading_icon(ctx):
    """While a file uploads the icon fills with green from the bottom, as far as the server has got; then it is plain again."""
    _begin(ctx)
    glyphs, _ = _published_glyphs(ctx)
    box, _, _ = _on_bar(ctx, glyphs)
    server = ctx.fixture('loopback-s3')
    _patch(ctx, {'limits': {'maxFileBytes': 2 * BIG, 'maxBatchBytes': 2 * BIG}})
    path = ctx.target.root + '/files/big.bin'
    _shell(ctx, 'head -c %d /dev/urandom > %s' % (BIG, shlex.quote(path)))
    has = lambda: int(_shell(ctx, 'python3 -c ' + shlex.quote(
        'import urllib.request;print(urllib.request.urlopen("http://127.0.0.1:%d/__received",timeout=5).read().decode())' % server['port'])))
    server.control(holdBytes=int(.3 * BIG))
    sent = ctx.call('upload.files', {'paths': [path], 'profileId': server.profile_id})
    ctx._tray_uploads = [sent.get('operationId') or sent['id']]
    levels = []
    for share in (.3, .7):
        server.control(holdBytes=int(share * BIG))
        ctx.wait(lambda: has() >= share * BIG, 'the server has %d%% of the file' % (share * 100), timeout=30)
        ctx.shell('sleep 1.5')
        if not levels:
            ctx.break_here()
        got = has() / BIG
        look = _look(ctx, box, 'at-%d-percent' % (got * 100))
        level = look.filled()
        ctx.note('the server has %.0f%%, the icon is filled to %s; put.gd says %s' % (got * 100, level, json.dumps(
            [i.get('uploadProgress') for i in ctx.call('operation.inspect', {'id': ctx._tray_uploads[0]}).get('items', [])])))
        ctx.expect(level is not None and look.share('green') + look.share('blue') > .85, 'the icon is green below and blue above')
        ctx.expect(abs(level - got) <= .15, 'the green has climbed as far as the upload has got')
        levels.append(level)
        _frame(ctx, 'uploading-%d' % (share * 100))
    ctx.expect(levels[1] > levels[0], 'the green climbs')
    ctx.call('operation.cancel', {'id': ctx._tray_uploads[0]})
    ctx.wait(lambda: _look(ctx, box).share('plain') > .95, 'the icon is plain again after the upload', timeout=15)
    _look(ctx, box, 'after')
    _frame(ctx, 'after')


@recipe('tray.menu-upload-status', desktop_drawn=True, red=_uploads_over)
def uploading(ctx):
    fixture = ctx.fixture('tray-offline')
    ctx.view('ui.show', {'view': 'history'})
    operation = ctx.call('operation.inspect', {'id': fixture.operation_id})
    ctx.expect(any(i.get('uploadStatus') == 'uploading' for i in operation.get('items', [])),
               'loopback fixture is still uploading')
    states = ctx.tray()
    ctx.expect(len(states) == 1 and bool(states[0]['icon_pixmaps']), 'one owned SNI icon has pixels')
    ctx._tray_uploads = [fixture.operation_id]
    ctx.break_here()
    ctx.note('upload operation=' + fixture.operation_id + ' icon=' + json.dumps(states[0]['icon_pixmaps']))
    _menu(ctx)
    try:
        _node(ctx, 'Cancel upload', 'menu item')
        _row_read(ctx, 'Uploading 1 file*')
        _menu_frame(ctx, 'after', 'uploading')
        ctx.review('Compare native panel progress glyph and status row against the uploading catalog')
    finally:
        _dismiss_menu(ctx)


WATCH_ICON = '''import subprocess,sys,time
from io import BytesIO
from PIL import Image
box,folder,item=sys.argv[1],sys.argv[2],sys.argv[3:5]
end=time.time()+14
with open(folder+'/icon.log','w') as log:
    while time.time()<end:
        image=Image.open(BytesIO(subprocess.run(['grim','-g',box,'-t','ppm','-'],stdout=subprocess.PIPE,check=True).stdout)).convert('RGB')
        green=sum(g>110 and g>r+35 and g>b+20 for r,g,b in image.getdata())
        says=subprocess.run(['busctl','--user','get-property',*item,'org.kde.StatusNotifierItem','ToolTip'],stdout=subprocess.PIPE,universal_newlines=True).stdout
        log.write('%.3f %d %d\\n'%(time.time(),green,'"Upload complete"' in says));log.flush()
'''


@recipe('tray.icon-complete', desktop_drawn=True, timeout=240, red=_uploads_over)
def icon_complete(ctx):
    """While put.gd says "Upload complete" its icon is green; a moment later it is plain again."""
    if ctx.profile.get('session') != 'wayland' or ctx.shell('command -v grim && command -v busctl')['returncode']:
        ctx.blocked('Needs grim and busctl to look at the icon many times a second')
    upload = ctx.fixture('tray-offline')
    ctx.view('ui.show', {'view': 'settings'})
    rect = _icon(ctx)['rect']
    x, y, w, h = (rect[k] for k in ('x', 'y', 'width', 'height')) if isinstance(rect, dict) else rect
    item, = ctx.tray()
    folder = ctx.target.root + '/files/icon'
    _shell(ctx, 'mkdir -p -m 700 -- ' + shlex.quote(folder))
    _shell(ctx, 'nohup python3 -c %s %s %s %s %s >/dev/null 2>&1 &' % tuple(map(shlex.quote, (
        WATCH_ICON, '%d,%d %dx%d' % (x, y, w, h), folder, item['owner'], item['path']))))
    ctx.shell('sleep 1.5')
    ctx._tray_uploads = [upload.operation_id]
    ctx.break_here()
    ctx.fixture('loopback-s3').control()
    done = _settled(ctx, {'id': upload.operation_id})
    ctx.shell('sleep 14')
    rows = [line.split() for line in _shell(ctx, 'cat -- ' + shlex.quote(folder + '/icon.log')).splitlines()]
    looks = [(float(at), int(green) > 12, said == '1') for at, green, said in rows]
    over = [(at, green) for at, green, said in looks if said]
    ctx.note('%d looks at the icon; "Upload complete" in %d, green in %d of them, for %.2f s; at the end %s'
             % (len(looks), len(over), sum(green for _, green in over), over[-1][0] - over[0][0] if over else 0, looks[-1][1:]))
    ctx.expect(len(over) > 5 and sum(green for _, green in over) >= .8 * len(over),
               'the icon was green while put.gd said that the upload is complete')
    ctx.expect(over[-1][0] - over[0][0] < 4 and looks[-1][1:] == (False, False), 'a moment later it was plain again')
    ctx.expect(done['state'] == 'completed', 'the upload finished')
    _frame(ctx, 'after')


def _accepts_all(ctx):
    """Red run: the storage server takes every file."""
    ctx.fixture('loopback-s3').control()


@recipe('notification.completed-with-problem', desktop_drawn=True, timeout=240, red=_accepts_all)
def some_files_refused(ctx):
    """Of two files the server takes one: the banner says how many were uploaded and how many failed."""
    _ready(ctx)
    server = ctx.fixture('loopback-s3')
    server.control(holdsAtMost=1)
    folder = ctx.target.root + '/files/two'
    names = [folder + '/one.txt', folder + '/two.txt']
    _shell(ctx, 'mkdir -p -m 700 -- %s && echo first > %s && echo second > %s' % tuple(map(shlex.quote, [folder] + names)))
    ctx.call('history.list', {'limit': 1})   # answers once put.gd has started completely
    ctx.break_here()
    sent = ctx.call('upload.files', {'paths': names, 'profileId': server.profile_id})
    done = _settled(ctx, {'id': sent.get('operationId') or sent['id']})
    notice = _notice(ctx, 'Finished with errors')
    states = sorted(i.get('uploadStatus') for i in done['items'])
    ctx.expect(done['state'] == 'partial' and states == ['failed', 'uploaded'], 'one file was uploaded and one was not')
    ctx.expect('1 of 2' in notice.get('body', ''), 'the banner counts them')
    _drawn_notice(ctx, notice)
    _frame(ctx, 'after')


@recipe('notification.upload-complete', desktop_drawn=True, timeout=300, red=_banners_gone)
def upload_complete(ctx):
    """The banner for one file, for three and for an album: its words on the screen, and the click that opens the link."""
    _ready(ctx)
    first = ctx.fixture('upload')
    ctx.expect(first.state['state'] == 'completed', 'loopback publication completed')
    server, folder, seen_before = ctx.fixture('loopback-s3'), ctx.target.root + '/files/', set()
    def banner(begins, frame, ends=('copied to clipboard.', 'Click to open in browser.')):
        notice = _notice(ctx, 'Upload complete', body=begins, exclude=seen_before)
        seen_before.update(n['id'] for n in ctx.notifications())
        ctx.expect(notice['body'].startswith(begins) and all(words in notice['body'] for words in ends), 'the banner begins with: ' + begins)
        _drawn_notice(ctx, notice)
        _words_drawn(ctx, begins, *ends)
        _frame(ctx, frame)
        with _other_windows(ctx):
            _action(ctx, notice, 'default')
            _host_opened(ctx, 'notification-link', notice.get('at', 0))
    banner('Uploaded.', 'one')
    names = [folder + 'n%d.png' % i for i in range(3)]
    _shell(ctx, 'mkdir -p -m 700 -- %s && for f in %s; do cp -- %s "$f"; done' % (
        shlex.quote(folder), ' '.join(map(shlex.quote, names)), shlex.quote(ctx.fixture('image').path)))
    ctx.call('upload.files', {'paths': names, 'profileId': server.profile_id})
    banner('3 files uploaded.', 'three')
    rows = ctx.call('history.list', {'limit': 10})['records']
    ctx.call('page.share', {'items': [{'historyId': row['id']} for row in rows[:2]], 'title': 'Synthetic album', 'profileId': server.profile_id})
    banner('Album uploaded.', 'album')


def banner_opens_browser(ctx):
    """A click on the Mako banner shows the uploaded picture in the desktop's own browser."""
    _ready(ctx)
    notice = _notice(ctx, 'Upload complete')
    ctx.break_here()
    with _other_windows(ctx) as opened:
        _action(ctx, notice, 'default')
        browser = ctx.wait(opened, 'a browser window opens', timeout=30)[0]
        ctx.note('opened by ' + browser['class'])
        ctx.shell('sleep 4')
        def picture():
            box = next((w for w in opened() if w['address'] == browser['address']), browser)
            (x, y), (w, h) = box['at'], box['size']
            page = ctx.target.capture_image(0).convert('RGB').crop((x, y + 90, x + w, y + h))
            counts = page.getcolors(1 << 24)
            return all(sum(n for n, c in counts if max(abs(a - b) for a, b in zip(c, wanted)) <= seen.NEAR) >= 5000
                       for wanted in lab.FIXTURE_RGB)
        try:
            ctx.wait(picture, 'the browser shows the uploaded picture', timeout=20)
        finally:
            _frame(ctx, 'browser')


@recipe('notification.link-copy-result', desktop_drawn=True, red=_banners_gone)
def banner_link_copied(ctx):
    """The banner says the link is on the clipboard, and it is."""
    _ready(ctx)
    upload = ctx.fixture('upload')
    notice = _notice(ctx, 'Upload complete')
    ctx.expect('Link copied to clipboard.' in notice.get('body', ''), 'the banner says the link was copied')
    _drawn_notice(ctx, notice)
    ctx.expect((ctx.clipboard_text() or '').strip() == upload.link, 'the clipboard has the link of this upload')
    _frame(ctx, 'after')


def _words_drawn(ctx, *sentences):
    """The banner's sentences, read on the screen where the desktop puts its banners; elsewhere its title is all that was read."""
    area = ctx.profile.get('notifications', {}).get('ocr_area')
    if area:
        for words in sentences:
            ctx.wait(lambda: _ocr_notice(ctx, {'summary': words}, area), 'read on the screen: ' + words, timeout=5)


def _ocr_notice(ctx, notice, area):
    """The banner's summary read from the screen's notification area (head 0), for a shell whose
    notification cards export nothing to AT-SPI (Omarchy's quickshell)."""
    import base64
    import io
    image = ctx.target.capture_image(0).convert('RGB')
    width, height = image.size
    w = int(area['width']) if area['width'] > 1 else int(width * area['width'])
    h = int(area['height']) if area['height'] > 1 else int(height * area['height'])
    x = width - w if area.get('anchor', 'top-right').endswith('right') else 0
    y = height - h if area.get('anchor', 'top-right').startswith('bottom') else 0
    stream = io.BytesIO()
    image.crop((x, y, x + w, y + h)).resize((w * 2, h * 2)).save(stream, format='PNG')
    read = ctx.shell('printf %s ' + shlex.quote(base64.b64encode(stream.getvalue()).decode())
                     + ' | base64 -d | tesseract stdin - --psm 6 2>/dev/null')
    if read['returncode']:
        ctx.blocked('tesseract could not read the notification area')
    return ' '.join(notice['summary'].split()) in ' '.join(read['stdout'].split())


def _ocr_frame(ctx, notice, frame, by_body=False):
    """The banner's summary (by_body: its body's first words) read inside one compositor frame on
    head 0 (desktop = head pixels there)."""
    wanted = ' '.join((__import__('html').unescape(notice.get('body', '')).split()[:3] if by_body
                       else notice['summary'].split()))
    if not wanted:
        return False
    image = ctx.target.capture_image(0).convert('RGB')
    x, y, w, h = (int(v) for v in frame)
    left, top, right, bottom = max(0, x), max(0, y), min(image.width, x + w), min(image.height, y + h)
    if right - left < 8 or bottom - top < 8:
        return False  # off screen: not drawn where anyone can see it
    import base64
    import io
    stream = io.BytesIO()
    image.crop((left, top, right, bottom)).resize(((right - left) * 2, (bottom - top) * 2)).save(stream, format='PNG')
    read = ctx.shell('printf %s ' + shlex.quote(base64.b64encode(stream.getvalue()).decode())
                     + ' | base64 -d | tesseract stdin - --psm 6 2>/dev/null')
    return not read['returncode'] and wanted in ' '.join(read['stdout'].split())


def _drawn_notice(ctx, notice, *, by_body=False):
    _older_banners_away(ctx, notice)
    if ctx.recipe.red is _banners_gone:
        ctx.break_here()
    area = ctx.profile.get('notifications', {}).get('ocr_area')
    if area and not by_body:
        if ctx.profile.get('notification_server') == 'mako':
            # A pointer left on the tray icon opens its tooltip, which is drawn over the banner.
            width, height = ctx.target.capture_image(0).size
            ctx.click_drawn(width // 2, height - 40, 0, lambda image: True, button=None)
        ctx.wait(lambda: _ocr_notice(ctx, notice, area), 'drawn shell popup (read on screen): ' + notice['summary'],
                 timeout=ctx.profile.get('notifications', {}).get('draw_seconds', 3))
        return
    policy = ctx.profile.get('notifications', {}).get('accessible')
    if not policy:
        ctx.blocked('Notification profile has no shell ownership selector', 670)
    def drawn():
        name = (glob.escape(__import__('html').unescape(notice.get('body', ''))) if by_body else
                ctx.profile.get('notifications', {}).get('title_name_glob', '{summary}').replace('{summary}', glob.escape(notice['summary'])))
        ctx.expect(bool(name), 'notification has an observable body or title')
        unplaced = ctx.profile.get('notifications', {}).get('placement') == 'unplaced'
        def on_screen(node):
            rect = node.get('rect')
            if isinstance(rect, dict):
                rect = [rect[k] for k in ('x', 'y', 'width', 'height')]
            if not rect and node.get('coordinate_space') == 'ambiguous-notification':
                # Several shell banners match this node (#1003: put.gd's first-run notice under
                # "Upload complete"). Drawn only if its summary reads inside one of their frames.
                return any(_ocr_frame(ctx, notice, frame, by_body) for frame in node.get('candidate_frames') or [])
            if not rect and unplaced:
                # A layer-shell popup the compositor gives no position (labwc): showing is all there is to prove.
                return node.get('coordinate_space') == 'window-relative'
            return rect and min(rect[:2]) >= 0 and min(rect[2:]) > 0
        for field in ('text', 'name') if by_body else ('name',):
            nodes = ctx.accessible({**policy, field: name, 'visible': True, 'showing': True})
            if any(on_screen(n) for n in nodes):
                return True
        return False
    ctx.wait(drawn, 'drawn shell popup: ' + notice['summary'],
             timeout=ctx.profile.get('notifications', {}).get('draw_seconds', 3))


def _record_toggle(ctx):
    active = ctx.fixture('tray-active-recording')
    _focus(ctx, 'trayFixture')
    ctx.keys(CHORDS['record'])
    ctx.wait(lambda: active.inspect().get('state') == 'reviewing', 'record shortcut stops the same recording', timeout=40)
    previous = {o['id'] for o in _recent(ctx)}
    other = ctx.fixture('settings-focus-loss')
    _focus(ctx, other.role)
    ctx.keys(CHORDS['record'])
    # Validate activation without raising the review window ourselves.
    ctx.focus('review', raise_window=False)
    ctx.expect(active.inspect()['state'] == 'reviewing', 'toggle raises existing review')
    ctx.expect({o['id'] for o in _recent(ctx)} == previous, 'raise admits no new operation')
    _frame(ctx, 'raised-review')


@recipe('tray.icon-recording', desktop_drawn=True, timeout=240, red=_recording_again)
def recording_icon(ctx):
    """The icon has a red dot while the screen is recorded, two bars in its place while that is paused, and neither afterwards."""
    _begin(ctx, show_ui=False)
    box, _, _ = _on_bar(ctx, _published_glyphs(ctx)[0])
    active = ctx._tray_recording = ctx.fixture('tray-active-recording')
    ctx.wait(lambda: active.inspect().get('state') == 'recording', 'recording phase')
    active.uncover()
    dot = ctx.wait(lambda: _look(ctx, box).dot(), 'a red dot is drawn on the icon', timeout=10)
    _look(ctx, box, 'recording')
    _frame(ctx, 'recording')
    active.pause()
    ctx.wait(lambda: active.inspect().get('state') == 'paused', 'paused recording phase')
    ctx.break_here()
    ctx.shell('sleep 1')
    paused = _look(ctx, box, 'paused')
    ctx.expect(not paused.dot() and not paused.share('red'), 'the red dot is gone while the recording is paused')
    ctx.expect(paused.bars(dot) == 2, 'two bars are drawn where the dot was')
    _frame(ctx, 'paused')
    active.resume()
    ctx.wait(lambda: _look(ctx, box).dot(), 'the red dot is back once the recording goes on', timeout=10)
    active.stop()
    ctx.wait(lambda: _look(ctx, box).share('plain') > .95, 'the icon is plain again after the recording', timeout=10)
    _look(ctx, box, 'after')
    _frame(ctx, 'after')


@recipe('tray.menu-cancel-upload', desktop_drawn=True, timeout=300, red=_uploads_over)
def cancel_uploads(ctx):
    """One upload is cancelled at once from the menu; for two, Cancel all uploads… asks first."""
    one = ctx.fixture('tray-offline').operation_id
    _begin(ctx, show_ui=False)
    ctx._tray_uploads = [one]
    ctx.break_here()
    _menu(ctx)
    _menu_frame(ctx, 'one')
    _press(ctx, 'trayCancelUpload', 'menu item')
    ctx.wait(lambda: _recent_state(ctx, one) == 'cancelled', 'the upload was cancelled', timeout=30)
    active = ctx.fixture('tray-two-uploads')
    expected = set(active.operation_ids)
    ctx.expect(len(expected) == 2 and all(o['state'] not in TERMINAL for o in active.inspect()), 'two independent uploads are active')
    _menu(ctx)
    _press(ctx, 'Cancel all uploads…', 'menu item')
    state = ctx.wait(lambda: (v if (v := ctx.call('ui.history', {'action': 'inspect'})).get('cancelAllConfirmation', {}).get('open') else None), 'native cancel-all confirmation')
    ctx.expect(set(state['cancelAllConfirmation']['operationIds']) == expected, 'confirmation identifies exactly the two owned uploads')
    _frame(ctx, 'confirmation')
    _focus(ctx, 'confirm')
    ctx.click('historyConfirmCancelAll', window='confirm')
    ctx.wait(lambda: all(o['state'] == 'cancelled' for o in active.inspect()), 'both confirmed uploads cancelled', timeout=75)
    _frame(ctx, 'cancelled')


@recipe('tray.menu-update-available', desktop_drawn=True, timeout=240, red=_menu_gone)
def update_available(ctx):
    ctx.fixture('tray-update-available')
    _begin(ctx, show_ui=False)
    status = ctx.call('update.status')
    label = 'Update: ' + status['result']['latest']
    _menu(ctx)
    ctx.break_here()
    _press(ctx, label, 'menu item')
    ctx.wait(lambda: ctx.call('ui.viewState').get('settings', {}).get('section') == 'General', 'Updates page opened')
    _frame(ctx, 'after')


def _runs_again(ctx):
    """Red run: put.gd is started again, as if Quit had left it running."""
    ctx._tray_lifecycle.launch()


@recipe('tray.menu-quit', desktop_drawn=True, checks=('lifecycle.quit',), red=_runs_again)
def quit_resident(ctx):
    lifecycle = ctx._tray_lifecycle = ctx.fixture('resident-lifecycle')
    _begin(ctx, show_ui=False)
    glyphs, _ = _published_glyphs(ctx)
    _, panel, _ = _on_bar(ctx, glyphs)
    def drawn():
        try:
            return bool(tray_pixels.locate(seen.screen(ctx), panel, glyphs))
        except tray_pixels.NoMatch:
            return False
    ctx.expect(drawn(), "put.gd's icon is the only one of its shape on the bar")
    if _by_pixels(ctx):
        with _drawn_menu(ctx) as opened:
            _press_drawn_row(ctx, opened, 'Quit put.gd')
            ctx.wait(lifecycle.stopped, 'real Quit releases the private socket')
    else:
        _menu(ctx)
        _press(ctx, 'trayQuit', 'menu item')
    ctx.wait(lifecycle.stopped, 'real Quit releases the private socket')
    ctx.break_here()
    left = """import os,glob
root=ROOT.encode();found=[]
for p in glob.glob('/proc/[0-9]*'):
    try:
        if root in open(p+'/environ','rb').read() and 'putgd' in os.readlink(p+'/exe'): found.append(open(p+'/comm').read().strip())
    except OSError: pass
print(' '.join(found))""".replace('ROOT', repr(ctx.target.root))
    ctx.wait(lambda: _shell(ctx, 'python3 -c ' + shlex.quote(left)) == '', 'no process of put.gd is left', timeout=15)
    ctx.wait(lambda: not drawn(), "put.gd's icon is gone from the bar", timeout=10)
    _frame(ctx, 'quit')
    restarted = lifecycle.launch()
    ctx.expect(restarted != lifecycle.initial, 'fresh authenticated resident PID/start identity')
    _ready(ctx)
    _frame(ctx, 'restored')


@recipe('tray.qt-fallback', desktop_drawn=True)
def qt_fallback(ctx):
    graphical = ctx.fixture('tray-qt-fallback')
    ctx.expect(graphical.graphical and graphical.native_session == ctx.profile['session'], 'real QApplication preserves native desktop')
    ctx.wait(lambda: len(ctx.tray()) == 1, 'graphical Qt tray item registered before its toast')
    with _local(ctx, failure=True, notification_only=True):
        previous = _local_input(ctx, notification_only=True)
        notice = _notice(ctx, 'Local save failed')
        ctx.expect('save-diagnostics' not in notice.get('actions', []), 'Qt fallback toast has no action buttons')
        _drawn_notice(ctx, notice)
        _settled(ctx, _new_operation(ctx, previous, 'clipboard'))
        _frame(ctx, 'toast')
        if _profile(ctx).get('activation_clicks', 1) == 2:
            _icon(ctx); ctx.double_click_accessible(_profile(ctx)['icon'])
        else:
            _icon_input(ctx)
        _page(ctx, 'History')
        _frame(ctx, 'history')


def _over_grabbed_menu(ctx):
    """A menu of another program has the keyboard: its rows follow the arrow keys. put.gd's hotkey still opens the selector."""
    with _local(ctx):
        menu = ctx.fixture('shortcut-grabbed-menu')
        ctx.focus(menu.role, raise_window=True)
        box = ctx.geometry(menu.role)
        ctx.click_at(box['x'] + box['width'] // 2, box['y'] + box['height'] // 2, button='right')
        ctx.wait(lambda: len(menu.rows()) == 2, 'the other program shows its menu')
        ctx.keys('Down')
        ctx.wait(lambda: any((r.get('states') or {}).get('selected') for r in menu.rows().values()),
                 'the menu has the keyboard: the arrow key chose a row')
        _frame(ctx, 'other-menu')
        previous = {o['id'] for o in _recent(ctx)}
        ctx.keys(CHORDS['region'])
        operation = _new_operation(ctx, previous, 'region')
        ctx._tray = operation['id'], [], False
        ctx.break_here()
        ctx.wait(lambda: _recent_state(ctx, operation['id']) not in TERMINAL and any(
            (n.get('rect') or [0] * 4)[2] > 0 for n in ctx.accessible({'owned': True, 'name': 'Capture region', 'visible': True, 'showing': True})),
            'the selector is on the screen', timeout=8)
        _frame(ctx, 'after')
        _focus(ctx, 'region')
        ctx.keys('Esc')
        ctx.expect(_settled(ctx, operation)['state'] == 'cancelled', 'the selector has the keyboard: Escape cancels it')


@recipe('shortcut.over-open-menu', desktop_drawn=True, red=_undone)
def other_client_menu(ctx):
    if ctx.profile.get('session') == 'wayland':
        return _over_grabbed_menu(ctx)
    popup = ctx.fixture('shortcut-other-menu')
    ctx.expect(bool(popup.observe()), 'separate owned popup is visible')
    _frame(ctx, 'other-client-menu')
    if not popup.keyboard_grab_verified:
        ctx.blocked('Real other-client popup exists, but its native keyboard-grab ownership is not witnessed', 670)
    ctx.blocked('Native grabbed-popup key targeting is not exposed by this fixture', 670)


def _shortcut_works(ctx):
    """Red run: the shortcut being recorded still starts its action."""
    ctx.call('action.invoke', {'action': 'clipboard'})


def _grabs_back(ctx):
    """Red run: Settings stops recording, so the shortcuts work again."""
    ctx._tray_recorder.cancel()
    ctx.shell('sleep 1')


@recipe('shortcut.ignored-while-recording', desktop_drawn=True, red=_shortcut_works)
def recorder_ignores_shortcut(ctx):
    recorder = ctx.fixture('shortcut-settings-recorder')
    _patch(ctx, {'actions': {'clipboard': {'shortcut': CHORDS['clipboard']}}})
    ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings']['clipboard'].get('bound'),
             'native clipboard binding ready before recorder')
    before = recorder.no_operation_baseline()
    recorder.start('region')
    previous = {o['id'] for o in _recent(ctx)}
    ctx.keys(CHORDS['clipboard'])
    # The recorder took the keys: the row says who has them, and goes on recording.
    ctx.wait(lambda: ctx.accessible({'owned': True, 'name': 'Upload clipboard already uses*', 'visible': True, 'showing': True}),
             'the row being recorded says the hotkey is taken')
    ctx.break_here()
    ctx.shell('sleep 1')
    ctx.expect({o['id'] for o in _recent(ctx)} == previous, 'recorded chord admitted no operation')
    after = recorder.no_operation_baseline()
    ctx.expect(after == before, 'native shortcut recorder leaves operations and history unchanged')
    _frame(ctx, 'recorded')


@recipe('shortcut.paused-while-settings-records', desktop_drawn=True, red=_grabs_back)
def recorder_releases_grabs(ctx):
    recorder = ctx.fixture('shortcut-settings-recorder')
    _patch(ctx, {'actions': {name: {'shortcut': chord} for name, chord in CHORDS.items()}})
    def bindings_ready():
        bindings = recorder.status()['bindings']
        return bindings if all(bindings.get(name, {}).get('bound') for name in CHORDS) else None
    before = ctx.wait(bindings_ready, 'native bindings ready before shortcut recording')
    expected = {k for k,v in before.items() if v.get('bound')}
    ctx.expect(bool(expected), 'native bindings are present before recording')
    recorder.start('region')
    ctx._tray_recorder = recorder
    ctx.break_here()
    state = recorder.status()['bindings']
    ctx.expect(all(state[k].get('state') == 'recording' and state[k].get('bound') is False for k in expected), 'native grabs released during recording')
    recorder.cancel()
    ctx.wait(lambda: all(recorder.status()['bindings'][k].get('bound') for k in expected), 'all native grabs restored')
    _frame(ctx, 'restored')


@recipe('shortcut.layout-change', desktop_drawn=True)
def keyboard_layout_change(ctx):
    with _local(ctx):
        _patch(ctx, {'actions': {'clipboard': {'shortcut': 'Ctrl+Shift+Y'}}})
        _clipboard(ctx)
        layout = ctx.fixture('shortcut-keyboard-layout', layout='de')
        ctx.wait(lambda: layout.shortcuts()['bindings']['clipboard'].get('bound'), 'letter shortcut rebound on German layout')
        previous = {o['id'] for o in _recent(ctx)}
        # QMP's physical US Z key produces Y on the owned German X11 map.
        ctx.keys('Ctrl+Shift+Z')
        op = _settled(ctx, _new_operation(ctx, previous, 'clipboard'))
        ctx.expect(op['state'] == 'completed', 'rebound physical letter key invokes clipboard')
        layout.restore()
        ctx.wait(lambda: layout.shortcuts()['bindings']['clipboard'].get('bound'), 'binding restored with original map')
        _frame(ctx, 'after')


@recipe('notification.action-rejected', desktop_drawn=True, red=_banners_gone)
def action_rejected(ctx):
    ctx.fixture('settings-no-output')
    _patch(ctx, {'actions': {'clipboard': {'shortcut': CHORDS['clipboard']}}})
    ctx.view('ui.show', {'view': 'settings'})
    _clipboard(ctx)
    before = {o['id'] for o in _recent(ctx)}
    ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings']['clipboard'].get('bound'),
             'native clipboard binding available')
    ctx.keys(CHORDS['clipboard'])
    notice = _notice(ctx, 'Action failed')
    _drawn_notice(ctx, notice)
    ctx.expect({o['id'] for o in _recent(ctx)} == before, 'rejected action admits no operation')
    _frame(ctx, 'rejected')


@recipe('notification.upload-failed', desktop_drawn=True, timeout=240, red=_banners_gone)
def upload_failed_notice(ctx):
    failed = ctx.fixture('tray-failed')
    ctx.expect(failed.state['state'] in ('failed', 'partial'), 'loopback write fault fails the owned upload')
    notice = _notice(ctx, 'Finished with errors', body='Upload failed')
    ctx.expect(bool(notice.get('body')), 'failure notice includes a reason')
    _drawn_notice(ctx, notice)
    _frame(ctx, 'failed-upload')
    before = {n['id'] for n in ctx.notifications()}
    cancelled = ctx.fixture('tray-offline').operation_id   # its server holds the file, so it can't finish first
    ctx.call('operation.cancel', {'id': cancelled})
    ctx.wait(lambda: _recent_state(ctx, cancelled) == 'cancelled', 'separate upload was cancelled', timeout=75)
    ctx.shell('sleep 2')   # a banner would have come by now
    fresh = [n for n in ctx.notifications() if n.get('id') not in before]
    ctx.expect(not any(any(message in n.get('body', '') for message in ('Upload failed', 'Upload interrupted')) for n in fresh),
               'cancelled upload emits no failure toast')
    _frame(ctx, 'cancelled-without-failure-toast')
    ctx.note('Not checked here: the words for an interrupted upload, with and without a local copy.')


# Explicit declarations are independent rows, so unavailable scenarios never
# silently disappear from a lane run. Issue numbers are filled by the follow-up
# tracker; no provider session is borrowed to cover an offline-only campaign.
BLOCKED = {
    'shortcut.locked-session': 'Needs core-owned visible session lock/unlock lifecycle and protected login handling',
    'notification.in-flight-limit': 'Needs a delayed-reply notification server fixture; eight outstanding Notify calls are not eight visible toasts',
}


def _blocked_recipe(interaction, reason):
    @recipe(interaction, desktop_drawn=True)
    def unavailable(ctx):
        _frame(ctx, 'before')
        ctx.note(reason)
        _frame(ctx, 'after')
        ctx.blocked(reason, _profile(ctx).get('fixture_issue'))
    unavailable.__name__ = interaction.replace('.', '_').replace('-', '_')
    return unavailable


for _id, _reason in BLOCKED.items():
    globals()[_id.replace('.', '_').replace('-', '_')] = _blocked_recipe(_id, _reason)
