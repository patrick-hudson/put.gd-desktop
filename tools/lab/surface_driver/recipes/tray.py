"""Real-input tray/notification/shortcut recipes; never activate a D-Bus action.

Desktop node selectors live in profile fragments. AT-SPI is an observation
channel only: clicks use its live screen rectangle, never doAction().
Synthetic clipboard owners and settings rollback come from core fixtures.
The local scenarios mirror tray_progress.py's regular-file archive obstruction.
"""
from __future__ import annotations

from contextlib import contextmanager, nullcontext
from datetime import datetime
import hashlib
import io
import json
import random
import re
import glob
import shlex
import time
from urllib.parse import unquote, urlsplit

from tools.lab import lab
from tools.lab.map_suite.proof import proves
from tools.lab.surface_driver import leftovers, seen, tray_look, tray_pixels
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, Stopped, beside_the_failure, recipe
from tools.lab.surface_driver.browser import default_browser
from tools.lab.surface_driver.catalog import image_modules
from tools.lab.surface_driver.fixtures import hotkeys
from tools.lab.surface_driver.target import input_release, qcodes
from . import in_turn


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
    if is_menu and (_by_pixels(ctx) or getattr(ctx, '_tray_rows_drawn', False)):
        return _rows_by_pixels(ctx, name)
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
    # An open submenu has rows beside the menu's own: a line belongs to the row it starts in.
    starts = [(left + line['rect'][0], top + line['rect'][1] + line['rect'][3] / 2) for line in said]
    return [dict(n, drawn=name) for n in rows for x, y, w, h in [n['rect']] if any(x <= a < x + w and y <= b < y + h for a, b in starts)]


def _node(ctx, name, role=None, timeout=10):
    def find():
        found = _nodes(ctx, name, role)
        # Plasma can list a row of a submenu twice: the same place on the screen is the same row.
        places = [n.get('rect', n.get('bounds')) for n in found]
        if len(found) > 1 and (not places[0] or any(place != places[0] for place in places)):
            ctx.blocked('Desktop selector needs ownership/notification scoping: %s at %s' % (name, json.dumps(places)), 670)
        return found[0] if found else None
    return ctx.wait(find, 'visible desktop node: ' + name, timeout=timeout)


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
    if node.get('by_pixels'):
        # Without what a reading can get wrong: the dots at the end, the value after the name.
        ctx._tray_drawn.press('Output:' if name.startswith('Output: ') else name.rstrip('…*'),
                              opens=bool(node.get('submenu')) and ('cinnamon' in ctx.environment['desktop'] or _plasma(ctx)))
        return node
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
        _still_there(ctx, name, lambda: ctx.hover_accessible(query))
        _shell(ctx, "python3 -c 'import time; time.sleep(.25)'\n")
    _still_there(ctx, name, lambda: ctx.click_accessible(query, button=button))
    return node


def _ready(ctx):
    return ctx.wait(lambda: (s if (s := ctx.call('ui.snapshot')).get('operationsReady') else None),
                    'resident journal is ready', timeout=30)


def _earlier_banners_closed(ctx):
    """Cinnamon keeps the banner of a failure on the screen after the check that caused it: the next one would read the old words there."""
    if ctx.profile.get('session') != 'x11' or ctx.recipe.name.startswith('outcomes') or getattr(ctx, '_banners_closed_for', None) is ctx.recipe:
        return
    ctx._banners_closed_for = ctx.recipe
    ctx.clear_screen()


def _begin(ctx, *, show_ui=True):
    _earlier_banners_closed(ctx)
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
        if ctx.profile.get('at_spi', {}).get('object_names') is False:
            from .history import _selected_page     # Mint's Qt 6.4 doesn't always say which tab is chosen, so what the page has on it counts too
            return _selected_page(ctx, name)
        return bool(states.get('selected') or states.get('checked'))
    ctx.wait(selected, 'selected main page: ' + name)


def _drawn_nodes(nodes):
    return [n for n in nodes if n.get('visible') and n.get('showing') and n.get('rect')
            and (min(n['rect'][k] for k in ('width', 'height')) if isinstance(n['rect'], dict) else min(n['rect'][2:])) > 0]


def _icon_rows(ctx, selector):
    """What the accessibility tree has for the icon. Plasma's versions call it a label or a button; the taskbar's button has an id."""
    found = ctx.accessible(selector)
    tier1 = ctx.recipe.name.startswith('outcomes')
    # Debian's Plasma has an invisible label of that name besides the button that is drawn (2026-12-22).
    there = (lambda nodes: nodes) if tier1 else _drawn_nodes
    if not there(found) and selector.get('role') == 'label':
        button = {**selector, 'role': 'button', 'objectName': ''}
        if there(buttons := ctx.accessible(button)):
            selector.update(button)     # clicks and the wheel look for it by the same words
            found = buttons
    if not there(found) and not tier1:
        # In some weeks put.gd's title is a greeting while it is idle ("put.gd - Happy Holidays!"), and a desktop may give that as the name.
        for title in ({item.get('title') for item in ctx.tray()} | {'put.gd'}) - {selector.get('name'), None, ''}:
            for role in ('label', 'button'):
                named = {**selector, 'name': title, 'role': role, **({'objectName': ''} if role == 'button' else {})}
                if there(others := ctx.accessible(named)):
                    selector.update(named)
                    ctx.note('the tray icon is called: ' + title)
                    return others
    return found


def _panel_in_sight(ctx, command):
    """COMMAND takes the full-screen test pattern off the panel, on a desktop where it lies over it."""
    if _profile(ctx).get('full_screen_covers_panel') or (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        command()
        time.sleep(1)


def _icon(ctx):
    if _by_pixels(ctx):
        # The shape put.gd publishes now, which may say that it is busy.
        glyphs, item = _published_glyphs(ctx, busy=True)
        with _tray_shown(ctx, item):
            found, panel, _ = _pixel_icon(ctx, glyphs)
        return {'name': 'put.gd', 'rect': list(found['rect']), 'by_pixels': (panel, glyphs)}
    selector = _profile(ctx).get('icon')
    if not selector:
        ctx.blocked('Profile has no owned desktop tray icon selector', 670)
    def drawn():
        nodes = _drawn_nodes(_icon_rows(ctx, selector))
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
            found = _icon_rows(ctx, selector)
        except RecipeBlocked:
            return None  # No AT-SPI on this desktop: the icon is found by its pixels.
        nodes = _drawn_nodes(found)
        if len(nodes) > 1:
            ctx.blocked('Desktop tray icon selector is ambiguous; needs an owned panel rectangle', 670)
        return nodes[0] if nodes else None
    try:
        return ctx.wait(drawn, 'uniquely drawn desktop tray icon', timeout=timeout)
    except RecipeFailed:
        return None


TRAY_TITLES = ('Capturing', 'Processing', 'Uploading', 'Upload complete', 'Saved', 'Last action failed')


def _glyphs_of(ctx, item):
    """The shapes in which ITEM, put.gd's StatusNotifierItem as it was just read, publishes its icon."""
    import base64
    glyphs = [tray_pixels.glyph(tray_pixels.pixmap_image(p['width'], p['height'], base64.b64decode(p['argb'])))
              for p in item['icon_pixmaps']]
    if item.get('icon_name'):
        read_png = ctx.shell('base64 -w0 -- ' + shlex.quote(item['icon_name']))
        if read_png.get('returncode') != 0:
            ctx.blocked('the resident names a tray icon file it does not have', 670)
        glyphs.append(tray_pixels.glyph(tray_pixels.png_image(base64.b64decode(read_png['stdout'].strip()))))
    return glyphs


def _published_glyphs(ctx, busy=False):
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
    for _ in range(10 if busy else 0):      # how the last capture went shows for a moment
        if [p['sha256'] for p in item['icon_pixmaps']] == [p['sha256'] for p in first['icon_pixmaps']]:
            break
        first = item
        time.sleep(1.5)
        item = read()
    if [p['sha256'] for p in item['icon_pixmaps']] != [p['sha256'] for p in first['icon_pixmaps']]:
        ctx.blocked('put.gd\'s tray icon changed while it was read; it must be idle and settled to match', 670)
    title = item.get('tooltip', {}).get('title', '')
    if title.startswith(TRAY_TITLES) and not busy:
        ctx.blocked('put.gd\'s tray icon is busy (' + title + '); it must be idle to match', 670)
    glyphs = _glyphs_of(ctx, item)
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
    scope = ctx._fixture_manager.scope
    if (_profile(ctx).get('pixels') or {}).get('reveal') != 'omarchy-pin' or getattr(ctx, '_tray_pinned_in', None) is scope:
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
    ctx._tray_pinned_in = scope
    yield


def _panel(ctx, image, head=0):
    """The panel strip in IMAGE, the picture of monitor HEAD, from the profile's tray.pixels {edge, thickness}."""
    from tools.lab.surface_driver import tray_pixels
    policy = _profile(ctx)['pixels']
    scale = next((s.get('scale', 1) for s in ctx.profile.get('screens', []) if s.get('head', 0) == head), 1)
    if ctx.profile.get('session') == 'x11':
        scale = 1
    return tray_pixels.band(image.size, policy['edge'], round(policy['thickness'] * scale))


def _pointer_off_the_bar(ctx, misses, head=0):
    """After the third MISS: a pointer that an earlier check left on the icon hides half of it."""
    misses.append(True)
    if len(misses) == 3:
        width, height = ctx.target.capture_image(head).size
        ctx.click_drawn(width // 2, height // 2, head, lambda image: True, button=None)


def _pixel_icon(ctx, glyphs, head=0):
    """put.gd's tray icon found on the panel of monitor HEAD by its published shape: (found, panel, capture)."""
    from tools.lab.surface_driver import tray_pixels
    last, misses = [], []
    def attempt():
        image = ctx.target.capture_image(head)
        panel = _panel(ctx, image, head)
        try:
            return tray_pixels.locate(image, panel, glyphs), panel, image
        except tray_pixels.NoMatch as error:
            last[:] = [str(error)]
            _pointer_off_the_bar(ctx, misses, head)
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


def _plasma_colours(ctx):
    """Where Plasma's style has no colours of its own, put.gd takes the bar's from the desktop's colour scheme. That is in the
    user's kdeglobals, which the put.gd of a check doesn't read: give it a copy while the check runs. A link would let a KDE
    program that the check starts write into the desktop's own file."""
    if not (_profile(ctx).get('icon') or {}).get('application', '').startswith('plasmashell'):
        return
    if ctx.shell('[ -e "$HOME/.config/kdeglobals" ] && [ ! -e "$XDG_CONFIG_HOME/kdeglobals" ] && cp -- "$HOME/.config/kdeglobals" "$XDG_CONFIG_HOME/kdeglobals"')['returncode'] == 0:
        ctx._fixture_manager.scope.defer("the desktop's colours", lambda: ctx.shell('rm -f -- "$XDG_CONFIG_HOME/kdeglobals"'))
        time.sleep(2)       # put.gd sees the new file and draws its icon again


def _on_bar(ctx, glyphs, item=None, node=None):
    """put.gd's icon as the bar draws it, found by GLYPHS' shape: (box around it, the bar's strip, the screenshot). ITEM: what put.gd
    publishes, if the caller has just read it. NODE: the icon in the accessibility tree, if the caller has found it there."""
    if ctx.recipe.name.startswith(('tray.', 'tray_rows.')):     # the check that changes the bar's theme sees to the colours itself
        _plasma_colours(ctx)
    # Where it is known already that no accessibility tree has the icon, ten more seconds of looking there are left out.
    last, misses = [], []
    if not node and not getattr(ctx, '_tray_by_pixels', False):
        node = _icon_node(ctx)
    if not node:
        if not _profile(ctx).get('pixels'):
            ctx.blocked("the accessibility tree has no icon of put.gd, and the profile doesn't say where the bar is")
        with _tray_shown(ctx, item or _published_glyphs(ctx, busy=True)[1]):
            pass        # it stays on the bar until the check is over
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
            _pointer_off_the_bar(ctx, misses)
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


def _moved(ctx, box):
    """Where the icon is now: another program's new icon moves it along the bar. BOX itself where no accessibility tree has it."""
    node = _icon_node(ctx) if _profile(ctx).get('icon') and not _by_pixels(ctx) else None
    if not node:
        return box
    rect = node['rect']
    x, y, w, h = (rect[k] for k in ('x', 'y', 'width', 'height')) if isinstance(rect, dict) else rect
    now = [round(x), round(y), round(x + w), round(y + h)]
    if now[2] - now[0] != box[2] - box[0] or now[3] - now[1] != box[3] - box[1] or now[1] != box[1]:
        return box      # only along the bar; a box of another size is not the one that was found first
    if now != list(box):
        ctx.note('the icon moved from %d to %d on the bar' % (box[0], now[0]))
    return now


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
        opened.update(box=box, image=image, park=park)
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


def _ocr(ctx, image, layout=4, gap=None, uneven=False):
    """Text lines in IMAGE, read by tesseract in the guest, as for Omarchy's banners (_ocr_notice).

    LAYOUT is tesseract's page mode: 4 reads the rows of a menu, 11 words scattered over a window.
    GAP splits a line where two words are further apart than that. UNEVEN: tells light from dark place by place, not once for the whole picture.
    """
    import base64
    import io
    from tools.lab.surface_driver import tray_pixels
    stream = io.BytesIO()
    image.convert('RGB').resize((image.width * 2, image.height * 2)).save(stream, format='PNG')
    read = ctx.shell('printf %s ' + shlex.quote(base64.b64encode(stream.getvalue()).decode())
                     + ' | base64 -d | OMP_THREAD_LIMIT=1 tesseract stdin - --psm ' + str(int(layout)) + (' -c thresholding_method=1' if uneven else '') + ' tsv 2>/dev/null')
    if read.get('returncode'):
        ctx.blocked('tesseract could not read the tray menu', 670)
    lines = tray_pixels.ocr_lines(read['stdout'], gap and 2 * gap)
    for line in lines:
        line['rect'] = [round(v / 2) for v in line['rect']]
        line['words'] = [(word, [round(v / 2) for v in rect]) for word, rect in line['words']]
    return lines


def _dark_on_light(image, turned=False):
    """IMAGE as a reader likes it: dark words on a light ground, with an empty margin. The ground is what most of IMAGE itself is. TURNED: the other
    way round, for light words on a ground that is light too."""
    from PIL import ImageOps
    grey = image.convert('L')
    half, seen, ground = grey.width * grey.height / 2, 0, 0
    for ground, count in enumerate(grey.histogram()):
        seen += count
        if seen >= half:
            break
    if (ground < 128) != turned:
        grey, ground = ImageOps.invert(grey), 255 - ground
    return ImageOps.autocontrast(ImageOps.expand(grey, 12, fill=ground))


def _scrolled_to(ctx, opened, label):
    """The drawn row LABEL of a menu that was read further down (Omarchy's card shows only part of it), after the wheel has brought it there."""
    if not opened.get('read', {}).get(label):
        return None
    box, showing, labels = opened['box'], opened['showing'], list(opened['lines'])
    centre = ((box[0] + box[2]) // 2, (box[1] + box[3]) // 2)
    for _ in range(3):
        ctx.click_drawn(*centre, 0, lambda current: showing(current) is not None, wheel=-10)
        ctx.click_drawn(*opened['park'], 0, lambda current: showing(current) is not None, button=None)
        image = _settled_menu(ctx, box, showing)
        opened.update(image=image, lines=dict(zip(labels, tray_pixels.align(labels, _read_menu(ctx, image, box, labels=labels)))))
        if opened['lines'][label]:
            return opened['lines'][label]
    return None


def _press_drawn_row(ctx, opened, label):
    """A real click on the drawn row LABEL of a menu _pixel_menu() verified, while it is unchanged."""
    line = opened['lines'].get(label) or _scrolled_to(ctx, opened, label)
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


def _still_there(ctx, name, does):
    """DOES sends input to NAME, which was found a moment ago. Plasma's tree sometimes leaves it out of the very next look (2026-12-22,
    23:32Z): the driver has sent nothing then, so it is asked once more."""
    try:
        return does()
    except RecipeBlocked as error:
        if str(error) != 'desktop input control is missing or ambiguous' or ctx.recipe.name.startswith('outcomes'):
            raise
    ctx.note('just found and then missing or there twice: ' + name + '; it is looked for again')
    time.sleep(1)
    try:
        return does()
    except RecipeBlocked as error:
        raise RecipeBlocked(str(error) + ': ' + name) from error


def _icon_input(ctx, button='left', wheel=0, tries=3):
    node = _icon(ctx)
    if node.get('by_pixels'):
        x, y, w, h = node['rect']
        try:
            ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda image: _same_icon(image, *node['by_pixels'], node['rect']), button=button, wheel=wheel)
        except RecipeBlocked as error:
            # Nothing was sent. The icon moves along when the bar gets or loses another one.
            if 'moved or was covered before the input' not in str(error) or tries < 2 or ctx.recipe.name.startswith('outcomes'):
                raise
            ctx.note('the icon moved before the click; it is looked for again')
            time.sleep(1)
            _icon_input(ctx, button, wheel, tries - 1)
        return
    if wheel:
        ctx.scroll_accessible(_profile(ctx)['icon'], clicks=wheel)
        return
    if _profile(ctx).get('hover_before_click'):
        _still_there(ctx, 'the icon', lambda: ctx.hover_accessible(_profile(ctx)['icon']))
        _shell(ctx, "python3 -c 'import time; time.sleep(.25)'\n")
    _still_there(ctx, 'the icon', lambda: ctx.click_accessible(_profile(ctx)['icon'], button=button))


def _menu(ctx):
    if _by_pixels(ctx):
        return _menu_by_pixels(ctx)
    ctx._tray_rows_drawn, plasma = False, (_profile(ctx).get('icon') or {}).get('application', '').startswith('plasmashell')
    if ctx.recipe.name.startswith('outcomes'):
        plasma = False      # Tier 1's own check stays as it was
    menu = _drawn_beside_the_tree(ctx) if plasma else None
    _icon_input(ctx, 'right')
    try:
        return _node(ctx, 'Open put.gd', 'menu item', timeout=30)     # one look through a slow Plasma takes most of ten seconds
    except RecipeFailed:
        if not menu or menu.box() is None:
            raise
    # Twice Plasma told screen readers nothing about the rows of a menu that was open on the screen.
    ctx.note('Plasma lists no row of the menu that is open; its rows are read off the screen')
    ctx._tray_drawn, ctx._tray_rows_drawn = menu, True
    return _node(ctx, 'Open put.gd', 'menu item', timeout=15)


def _drawn_beside_the_tree(ctx):
    """The screen before the menu opens, for a desktop whose accessibility tree may leave its rows out."""
    from .monitors import Menu
    menu = Menu(ctx)
    before = menu.before

    def box():
        # The panel is along the bottom. What changes there is the clock and the icon. The menu stands on it; what else changes on
        # the screen, such as a picture that moves while it is recorded, doesn't.
        now = ctx.target.capture_image(0)
        panel = now.height // 20
        popups = [b for b in tray_pixels.changed(before, now, tray_pixels.band(now.size, 'bottom', panel))
                  if b[2] - b[0] >= 80 and b[3] - b[1] >= 120 and b[3] >= now.height - panel - 48]
        return max(popups, key=lambda b: (b[2] - b[0]) * (b[3] - b[1]), default=None)
    menu.box, menu.alone = box, True
    return menu


def _watch_for_menu(ctx):
    """Remember the screen without a menu, where only pixels can tell that one opened. Returns the icon."""
    from .monitors import Menu
    if _by_pixels(ctx):         # a pointer over the bar draws over the icon
        width, height = ctx.target.capture_image(0).size
        ctx.click_drawn(width // 2, height // 2, 0, lambda image: True, button=None)
    icon = _icon(ctx)
    if icon.get('by_pixels'):
        menu = ctx._tray_drawn = Menu(ctx)
        before, (panel, _) = menu.before, icon['by_pixels']
        menu.box = lambda: tray_pixels.menu_box(before, ctx.target.capture_image(0), panel, icon['rect'])
        menu.panel = panel
    return icon


def _pointer_beside(ctx, menu, box):
    """Move the pointer off the open MENU in BOX, and over none of its rows. Hyprland gives the window under the pointer the focus and draws other
    outlines then, which counted as part of the menu: it seemed as wide as the screen (Omarchy, 2026-12-24). On the bar no window gets it."""
    x, y, panel = box[0] - 40 if box[0] >= 60 else box[2] + 40, (box[1] + box[3]) // 2, getattr(menu, 'panel', None)
    if panel and (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl' and panel[2] - panel[0] > panel[3] - panel[1]:
        y = (panel[1] + panel[3]) // 2
    ctx.click_drawn(x, y, 0, lambda image: True, button=None)


def _menu_by_pixels(ctx):
    """The menu of an icon that no accessibility tree has: a real right-click on its pixels; its rows are read off the screen."""
    icon = _watch_for_menu(ctx)
    panel, glyphs = icon['by_pixels']
    x, y, w, h = icon['rect']
    menu = ctx._tray_drawn
    for attempt in range(3):    # Cinnamon sometimes asks put.gd for the menu and draws nothing; a person clicks again
        ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda image: _same_icon(image, panel, glyphs, icon['rect']), button='right')
        try:
            box = menu.place = ctx.wait(menu.box, 'a menu drawn next to the tray icon', timeout=5)
            break
        except RecipeFailed:
            ctx.note('no menu was drawn after right-click %d' % (attempt + 1))
    else:
        _frame(ctx, 'tray-menu-not-seen')
        ctx.blocked('three right-clicks on the icon drew no menu beside it', 670)
    # Off the icon, whose tooltip can cover the first row, and over no row.
    _pointer_beside(ctx, menu, box)
    menu.open = seen.screen(ctx).crop(box)
    return {'name': 'the menu', 'rect': [box[0], box[1], box[2] - box[0], box[3] - box[1]], 'by_pixels': True}


def _rows_by_pixels(ctx, name):
    """The rows of the open menu, or of the submenu opened last, that read NAME on the screen."""
    menu = getattr(ctx, '_tray_drawn', None)
    if menu is None:
        ctx.blocked('the screen was not looked at before the menu could open', 670)
    if menu.box() is None:
        return []
    wanted, plain = tray_pixels.normal(name.rstrip('*…')), lambda line: tray_pixels.normal(line['text'])
    def says(line):
        # A mark drawn before the words (a tick, an icon) can be read as a letter or two, an arrow after them too.
        # The space between two words can get lost: "Copy fromregion" (Kubuntu, 2026-12-23).
        words = r' ?'.join(map(re.escape, wanted.split()))
        found = re.search(r'(?:^|^\S{1,2} )' + words + ('' if name.endswith('*') else r'(?: \S)?$'), plain(line))
        return found is not None or cut(line) is not None
    def cut(line):
        """The beginning of a long row that Omarchy's card ends with …, or None. Without that mark it is another, shorter row."""
        start = re.sub(r'[^a-z0-9]+$', '', plain(line))
        return start if line['text'].rstrip().endswith(('…', '.')) and 12 <= len(start) < len(wanted) and wanted.startswith(start) else None
    def served(rows):
        for row in rows:
            yield row
            yield from served(row.get('children', []))
    for wheel in (0, -10, 10) if (_profile(ctx).get('pixels') or {}).get('scroll_menu') else (0,):
        box = menu.box()
        if wheel and box:       # Omarchy's card shows part of a long menu
            ctx.click_drawn((box[0] + box[2]) // 2, (box[1] + box[3]) // 2, 0, lambda image: True, wheel=wheel)
            _pointer_beside(ctx, menu, box)
        try:
            found = [line for line in menu._lines()[1] if says(line)]
            # Plasma draws a submenu over the end of the menu's own rows: "Capture r|Capture window" stand 13 pixels apart (Debian,
            # 2026-12-23), the words of one row about five.
            found = found or [line for line in menu._lines(gap=10)[1] if says(line)]
        except RecipeFailed:
            return []           # it closed
        if found:
            break
    # What put.gd told the desktop about the row: a greyed row can't be read off its pixels for certain, nor every mark in its words.
    told = [row for row in served(_menu_activity(ctx)['rows'] if found else ()) if row.get('visible', True) and (
        tray_pixels.normal(row.get('label', '')).startswith(wanted) if name.endswith('*') else tray_pixels.normal(row.get('label', '')) == wanted)]
    rows = []
    for line in found:
        # Of a row that is cut short the screen shows the beginning. The whole of it is what put.gd told the desktop.
        same = [row for row in told if tray_pixels.normal(row['label']).replace(' ', '') in plain(line).replace(' ', '') or (cut(line) and tray_pixels.normal(row['label']).startswith(cut(line)))]
        if cut(line):
            if len(same) != 1:
                continue
            ctx.note('the desktop cuts this row short: ' + line['text'])
        enabled = {row.get('enabled') for row in same}
        rows.append({'name': same[0]['label'] if name.endswith('*') and len(same) == 1 else line['text'] if name.endswith('*') else name,
                     'role': 'menu item', 'rect': line['rect'], 'by_pixels': True,
                     'submenu': any(row.get('children') for row in same), **({'enabled': enabled.pop()} if len(enabled) == 1 else {})})
    return rows


def _dismiss_by_pixels(ctx, beside=None):
    """Close the open menu. BESIDE clicks where the caller knows a harmless place, instead of at the bottom of the screen."""
    menu = getattr(ctx, '_tray_drawn', None)
    if menu is None:
        return
    place, hyprland = getattr(menu, 'place', None), (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl'
    bare = getattr(menu, 'bare', None) or getattr(menu, 'before', None)     # once a row was pressed, BEFORE has the menu in it
    bare = bare.crop(place) if place and bare else None
    first = None        # the menu's place before the first key: a submenu or a scrolled menu looks different from MENU.OPEN
    # Omarchy keeps its card on Escape and on another right-click on the icon, which opens it again if it was closed (2026-12-24, #3733).
    for how in ('esc', 'esc', 'beside', None if hyprland else 'icon'):
        if menu.box() is None:
            return
        # Something as large as a menu is new below the bar, but the menu's own place looks as it did before the menu: it is closed. The
        # focus gives a window another border on Omarchy.
        now = seen.screen(ctx).crop(place) if place else None
        first = first or now
        same = seen.alike(bare, now) if bare else None
        if bare and same >= .95:
            ctx.note('the menu is closed; what else changed on the screen is no menu')
            return
        if how is None:
            opened = getattr(menu, 'open', None)
            if opened and seen.alike(opened, now) >= .9:
                ctx.blocked('the tray menu is still open after Escape and a click beside it')
            if first and seen.alike(first, now) >= .9:
                ctx.blocked("Escape and a click beside the tray menu changed nothing in the menu's place, so a submenu or a scrolled menu can still be open")
            ctx.note('the place of the menu shows neither the menu nor what was there before it')
            return
        if bare and how == 'icon':
            ctx.note("%.0f%% of the menu's place is as it was before the menu, so it counts as open and the icon is clicked" % (same * 100))
        if how == 'esc':
            with input_release(ctx.review, label='a key'):
                ctx.target.key(['esc'])
        elif how == 'beside':
            (beside or _click_beside)(ctx)
        else:
            _icon_input(ctx, 'right')
        time.sleep(.7)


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


def _dismiss_menu(ctx, *, depth=1, keys=True, beside=None):
    """Close the open menu. KEYS=False: put.gd's window may be covered, so it can't be asked for the keyboard. BESIDE: see _dismiss_by_pixels."""
    if _by_pixels(ctx):
        _dismiss_by_pixels(ctx, beside)
    elif _profile(ctx).get('menu_prepare_background'):
        _icon_input(ctx, 'right')
    elif not keys or (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl' or (
            _plasma(ctx) and not ctx.windows({'visible': True, 'showing': True})):
        _click_beside(ctx)   # keys need one of put.gd's windows, and it may have none: a fixture that restarts put.gd closes it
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
    if ctx._tray_target == 'capture':     # the row leads to one page of Settings: the red run is on another one
        ctx.call('ui.show', {'view': 'settings'})
        ctx.call('ui.settingsPage', {'action': 'show', 'page': 'General'})
        return
    ctx.call('ui.show', {'view': 'history' if ctx._tray_target != 'history' else 'settings'})


def _press_x(ctx, banner):
    """Close the desktop's notification at BANNER with the x at its right. False if it has none."""
    policy = ctx.profile['notifications']['accessible']
    x, y, w, h = map(round, banner)

    def button():
        # The x has no name. Any other button of a banner is below its words.
        found = [n['rect'] for n in ctx.accessible({**policy, 'role': 'push button', 'visible': True, 'showing': True, 'within': [x, y, w, 48]})
                 if n.get('rect') and min(n['rect'][2:]) > 0]
        return max(found) if found else None

    def press(rect, button='left'):
        before = ctx.target.capture_image(0)
        ctx.click_drawn(rect[0] + rect[2] / 2, rect[1] + rect[3] / 2, 0, lambda image: _same(before, image, (x, y, x + w, y + h)), button=button)
    if not (place := button()):
        return False
    # Cinnamon counts a click only on a button that already knows the pointer is on it. One that arrives together with
    # the pointer does nothing (Mint, 2026-12-23).
    press(place, button=None)
    time.sleep(.25)
    if place := button():       # else the banner has gone in the meantime
        press(place)
    return True


def _close_warning(ctx, titles):
    """GNOME and Cinnamon keep a warning on the screen, and later banners behind it, until the person closes it with the x at its right."""
    policy = ctx.profile.get('notifications', {}).get('accessible', {})
    if not policy.get('application', '').startswith(('gnome-shell', 'cinnamon')):
        return
    for title in [n for name in titles for n in ctx.accessible({**policy, 'name': name, 'visible': True, 'showing': True})]:
        banner = next((a['rect'] for a in reversed(title.get('ancestors', [])) if a.get('role') == 'notification' and a.get('rect')), None)
        if banner and _press_x(ctx, banner):
            return


def no_banner(ctx, most=10):
    """No program has a notification on the screen. GNOME keeps an urgent one, such as its own about updates, until a person closes it,
    and the others wait behind it: a check can leave five, and up to MOST are closed here."""
    policy = ctx.profile.get('notifications', {}).get('accessible', {})
    if not policy.get('application', '').startswith('gnome-shell'):
        return
    for tries in range(most + 1):
        shown = [n['rect'] for n in ctx.accessible({**policy, 'role': 'notification', 'visible': True, 'showing': True}) if n.get('rect') and min(n['rect'][2:]) > 0]
        if not shown:
            return
        if tries == most:
            ctx.blocked('a notification stays on the screen')
        # Without an x it has just gone by itself: put.gd's "Saved locally" on Ubuntu and Fedora, 2026-12-23. The next look tells.
        _press_x(ctx, shown[0])
        time.sleep(1)


def _banners_gone(ctx):
    """Red run: the desktop never shows the banner, as in its do-not-disturb mode."""
    _banners_off(ctx, 'the desktop still shows the banner that the red run took away')


def _banners_off(ctx, otherwise):
    """Every banner of put.gd's is off the screen. Where one stays, the check couldn't run, with the words OTHERWISE."""
    ctx.clear_screen()
    policy = ctx.profile.get('notifications', {}).get('accessible')
    if not policy:
        return
    titles = {'*' + glob.escape(notice['summary']) + '*' for notice in ctx.notifications() if notice.get('summary')}
    shown = lambda: any(ctx.accessible({**policy, 'name': title, 'visible': True, 'showing': True}) for title in titles)
    began, side = time.monotonic(), 0
    while shown():
        # GNOME lets nobody but the sender close a banner. It goes by itself, but only after somebody has moved the pointer.
        if time.monotonic() > began + 30:
            ctx.blocked(otherwise)
        width, height = ctx.target.capture_image(0).size
        side = 20 - side
        ctx.click_drawn(width // 2 + side, height - 40, 0, lambda image: True, button=None)
        time.sleep(1)
        if time.monotonic() > began + 10 and shown():
            _close_warning(ctx, titles)


def _uploads_over(ctx):
    """Red run: the uploads are cancelled before the tray is read."""
    for operation in ctx._tray_uploads:
        ctx.call('operation.cancel', {'id': operation})
        ctx.wait(lambda: _recent_state(ctx, operation) in TERMINAL, 'the upload is over')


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
    if action == 'window' and ctx.profile.get('notification_server') in ('mako', 'quickshell', 'budgie-daemon'):
        ctx._try_clear_screen()      # Here the window reaches put.gd's own banner, which lay over its corner (Budgie: #3417)
        time.sleep(1)
    box = ctx.geometry(role)
    rect = [box[k] for k in ('x', 'y', 'width', 'height')]
    if action == 'window' and ctx.profile.get('compositor', {}).get('kind') == 'kwin-script':
        # Plasma draws the title bar itself. It belongs to the window and to its picture, but not to what the program calls its window.
        rect = next(w['frame'] for w in ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows'] if w['id'] == box['window_id'])
    shown = seen.screen(ctx)
    if action == 'window':
        in_turn.picture(ctx, 'the-saved-picture', saved)
        right = abs(saved.width - rect[2]) <= 2 and abs(saved.height - rect[3]) <= 2
        ctx.expect(right, 'the picture has the window\'s size' + ('' if right else '; it is %d by %d, and the window %d by %d' % (*saved.size, *rect[2:])))
        # The two pixels of size are the window's edge, so the picture can begin as much earlier or later.
        x, y = min(((round(rect[0]) + dx, round(rect[1]) + dy) for dx in range(-2, 3) for dy in range(-2, 3)),
                   key=lambda at: (-seen.alike(saved, shown.crop((*at, at[0] + saved.width, at[1] + saved.height))), abs(at[0] - rect[0]) + abs(at[1] - rect[1])))
        if (x, y) != (round(rect[0]), round(rect[1])):
            ctx.note('the picture begins %d, %d pixels from where the desktop says that the window does' % (x - round(rect[0]), y - round(rect[1])))
        seen.shows(ctx, saved, shown, (x, y), 'the picture shows the window')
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
    if notification_only:
        _banners_on(ctx)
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


def _banners_on(ctx):
    """The lab's GNOME guests start with ordinary banners turned off: on for this check, before put.gd sends one."""
    _earlier_banners_closed(ctx)
    ctx.fixture('app-profile')
    from tools.lab.surface_driver.recipes import outcomes
    outcomes._show_banners(ctx, ctx._fixture_manager.scope)
    _ready(ctx)     # the fixture just started put.gd again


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
    # Hyprland's keys come a moment after put.gd's start, and tray.qt_fallback has just started it (NixOS and Omarchy, 2026-12-22).
    bound = lambda: ctx.call('ui.snapshot')['diagnostics'].get('shortcuts', {}).get('bindings', {}).get('clipboard', {}).get('bound')
    ctx.wait(bound, 'clipboard shortcut is natively bound', timeout=10)
    ctx.keys(CHORDS['clipboard'])
    return previous


def _local_upload(ctx, *, notification_only=False):
    return _settled(ctx, _new_operation(ctx, _local_input(ctx, notification_only=notification_only), 'clipboard'))


def _notice(ctx, summary, body=None, exclude=(), timeout=10):
    def find():
        matches = [n for n in ctx.notifications() if isinstance(n.get('id'), int) and n['id'] not in exclude
                   and n.get('summary') == summary and (body is None or body in n.get('body', ''))]
        return matches[-1] if matches else None
    return ctx.wait(find, 'desktop notification: ' + summary, timeout=timeout)


def _no_window(ctx):
    ctx.expect(not _nodes(ctx, 'History', 'page tab'), "put.gd's window is not open")


@recipe('tray.activate', desktop_drawn=True, timeout=300, red=_somewhere_else)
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
    if not hasattr(ctx, '_tray_by_pixels'):
        ctx._tray_by_pixels = bool(_profile(ctx).get('pixels')) and _icon_node(ctx, timeout=5) is None
    return ctx._tray_by_pixels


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


@recipe('tray.context-menu', desktop_drawn=True, timeout=300, checks=('start.tray',), red=_menu_gone)
def context_menu(ctx):
    background = _profile(ctx).get('menu_prepare_background', False)
    _begin(ctx, show_ui=False)
    if _by_pixels(ctx):     # put.gd's window stays closed: its words behind the menu would be read as rows (Omarchy, 2026-12-22)
        _frame(ctx, 'before')
        return _drawn_menu_is_right(ctx)
    if not background:
        ctx.view('ui.show', {'view': 'settings'})
    _frame(ctx, 'before')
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
    @recipe(interaction, desktop_drawn=True, timeout=300, red=_somewhere_else)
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


def _submenu_row(ctx, name, rects, plain):
    """The line that says NAME in Waybar's open submenu, whose rows screen readers know at RECTS. After put.gd has changed the
    submenu these still have its old rows, a few pixels too far to the right, so only the area is taken from them. Whether the
    row can be chosen is what put.gd told the desktop."""
    from PIL import ImageOps
    left, top = min(r[0] for r in rects) + 4, min(r[1] for r in rects)
    right, bottom = max(r[0] + r[2] for r in rects) - 24, max(r[1] + r[3] for r in rects)
    # Pale grey becomes black.
    area = ctx.target.capture_image(0).convert('L').crop((left, top, right, bottom)).point(lambda v: max(0, min(255, (v - 150) * 255 // 105)))
    fits = lambda text: plain(text).startswith(plain(name)) if name.endswith('*') else plain(text) == plain(name)
    line = next((read for read in _ocr(ctx, ImageOps.expand(area, 10, 255)) if fits(read['text'])), None)
    if not line:
        return None

    x, y, w, h = line['rect']
    return {'name': name, 'role': 'menu item', 'drawn': name, 'rect': [left + x - 10, top + y - 10, w, h], **_told_enabled(ctx, fits)}


def _told_enabled(ctx, fits):
    """{'enabled': ...} as put.gd told the desktop for the row whose words FIT, or {} if no row does or they differ."""
    def served(rows):
        for row in rows:
            yield row
            yield from served(row.get('children', []))
    enabled = {row.get('enabled') for row in served(_menu_activity(ctx)['rows']) if row.get('visible', True) and fits(row.get('label', ''))}
    return {'enabled': enabled.pop()} if len(enabled) == 1 else {}


def _plain(text):
    return re.sub(r'[\W_]+', '', text).lower()


def _old_rows(ctx, submenu=False):
    """What screen readers know of Waybar's open menu, or of the SUBMENU beside it: where a row is, and maybe an old name for it.

    put.gd's row for an upload is hidden and without words until a file goes up, and Waybar keeps that first, empty name:
    "Uploading 1 file…" was on the screen and never read (NixOS, nine times until 2026-12-23, #3646). The menu itself has no name either, but it is no "menu item"."""
    policy = _profile(ctx)['menu']
    column = lambda n: (n['rect'][0], n['rect'][2])
    rows = [n for n in ctx.accessible({'application': _profile(ctx)['icon']['application']})
            if n.get('role') in policy['roles'] and (n.get('name') or not submenu and n['role'] == 'menu item') and n.get('showing', True) and n.get('rect') and n['rect'][2] > 0 and n['rect'][3] > 0]
    menu = {column(n) for n in rows if n.get('name') == 'Open put.gd'}
    return [n for n in rows if menu and (column(n) in menu) is not submenu]


def _row_words(ctx, screen, rect):
    """What is drawn in the row at RECT of Waybar's open menu on the picture SCREEN, as _ocr gives it: its places begin 6 px left of the row and 8 px above it."""
    from PIL import ImageOps, ImageStat
    x, y, w, h = rect
    # A row is known a few pixels too far to the right, as in the submenu. With the menu's edge in it, "Failed uploads (1)" was read as "Failed uploads (1) 1" (NixOS, 2026-12-23).
    line = screen.convert('L').crop((x + 4, y + 2, x + w - 24, y + h - 2))
    if ImageStat.Stat(line).median[0] < 128:    # the lit row has white words on blue: the reader gets dark ones on light
        line = ImageOps.invert(line)
    return _ocr(ctx, ImageOps.expand(ImageOps.autocontrast(line), 10, 255), 7)


def _rows_said(ctx):
    """Each row of Waybar's open menu with the words that are drawn in it, one after the other."""
    rows = _old_rows(ctx)
    screen = ctx.target.capture_image(0) if rows else None
    for node in rows:
        yield node, ' '.join(read['text'] for read in _row_words(ctx, screen, node['rect']))


def _row_names(ctx, names, labels):
    """The names of the open menu's rows that fit NAMES. Where the desktop keeps the old name of a renamed row, the words
    drawn in the menu count: whichever of put.gd's LABELS they are."""
    if not _profile(ctx).get('menu', {}).get('names_can_be_old'):
        return [n['name'] for name in names for n in _nodes(ctx, name, 'menu item')]
    said = {_plain(text) for _, text in _rows_said(ctx)}
    return [label for label in labels if _plain(label) in said]


def _row_read(ctx, name, submenu=False):
    """The row that says NAME in the open menu, or in the SUBMENU beside it. Where the desktop keeps the
    old name of a renamed row, every row is read off the screen by itself, the pale grey ones too."""
    policy = _profile(ctx).get('menu', {})
    if not policy.get('names_can_be_old'):
        node = _node(ctx, name, 'menu item')
        # Cinnamon's rows don't say whether they can be chosen (Mint, 2026-12-23).
        return node if 'enabled' in node else {**node, **_told_enabled(ctx, lambda text: text.startswith(name[:-1]) if name.endswith('*') else text == name)}
    fits = lambda text: _plain(text).startswith(_plain(name)) if name.endswith('*') else _plain(text) == _plain(name)
    def find():
        if submenu:
            rows = _old_rows(ctx, submenu=True)
            return _submenu_row(ctx, name, [n['rect'] for n in rows], _plain) if rows else None
        for node, said in _rows_said(ctx):
            if fits(said):
                # Cinnamon's rows don't say whether they can be chosen (Mint, 2026-12-23).
                return {**({} if 'enabled' in node else _told_enabled(ctx, fits)), **node, 'drawn': name}
    return ctx.wait(find, 'visible desktop node: ' + name, timeout=30)


@recipe('tray.menu-output-submenu', desktop_drawn=True, timeout=300, red=_menu_gone)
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


def _chooser_drawn(ctx):
    """The chooser may be the desktop's own window: put.gd then shows screen readers no more than an empty place holder with its title."""
    title = ctx.call('ui.fileDialog', {'dialog': 'editImage', 'action': 'inspect'})['title']

    def drawn():
        nodes = [n for n in ctx.accessible({'name': glob.escape(title), 'visible': True, 'showing': True}) if n.get('role') in ('dialog', 'file chooser', 'frame')]
        nodes = [n for n in nodes if n.get('rect')] or nodes        # KDE lists a second, empty one that is never on the screen
        return nodes[0] if len(nodes) == 1 else None
    window = ctx.wait(drawn, 'the image chooser is on the screen', timeout=12)
    ctx.note('the chooser: ' + json.dumps({k: window.get(k) for k in ('name', 'role', 'application', 'rect')}))


def _others_windows(ctx):
    """The windows of other programs that are on the screen, as the desktop itself lists them. GNOME also lists minimized ones and small helpers."""
    windows = ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']
    return {w['id']: w.get('title') or w.get('wm_class') or 'no name' for w in windows
            if not w.get('layer') and not w.get('minimized') and min((w.get('frame') or [0, 0, 200, 200])[2:]) >= 200 and not leftovers.PUTGD.search(w.get('wm_class') or '')}


def _chooser_closed(ctx):
    ctx.call('ui.fileDialog', {'dialog': 'editImage', 'action': 'cancel'})


@recipe('tray.menu-edit-file', desktop_drawn=True, timeout=300, red=_chooser_closed)
def edit_file(ctx):
    _begin(ctx, show_ui=not _profile(ctx).get('menu_prepare_background'))
    _menu(ctx)
    _press(ctx, 'edit-sources', 'menu item')
    _menu_frame(ctx, 'before')
    # The chooser is a window of the desktop's own there, and what put.gd tells screen readers about is only its place holder.
    # GNOME, 2026-12-22: it was open on the screen, and not to be found among what screen readers are told.
    listed = (ctx.profile.get('compositor') or {}).get('kind') in ('hyprctl', 'gnome-lab-witness')
    before = _others_windows(ctx) if listed else {}
    _press(ctx, 'trayEditFile', 'menu item')

    def chooser():
        try:
            return ctx.call('ui.fileDialog', {'dialog': 'editImage', 'action': 'inspect'}).get('open')
        except DriverFailed as error:
            if not str(error).endswith(': ui_view_closed'):
                raise
            return False    # put.gd's window, which the click opens first, isn't there yet

    def closed():
        try:
            if chooser():
                _chooser_closed(ctx)
        except (RecipeBlocked, RecipeFailed):
            pass        # the window that it belonged to is gone
    ctx._fixture_manager.scope.defer('the image chooser', closed, priority=600)
    ctx.wait(chooser, 'real tray input opened the image chooser')
    ctx.break_here()
    ctx.expect(chooser(), 'the image chooser stays open')
    if listed:
        opened = ctx.wait(lambda: [title for window, title in _others_windows(ctx).items() if window not in before], "the desktop's chooser is on the screen", timeout=12)
        ctx.note('new windows of other programs: ' + ', '.join(opened))
    else:
        _chooser_drawn(ctx)
    time.sleep(1)       # it fades in
    _frame(ctx, 'after')
    closed()


def _selector(ctx, name='Capture region'):
    from tools.lab.surface_driver.recipes import selectors
    # put.gd's own window has a button that is called Capture region, too.
    if any((n.get('rect') or [0] * 4)[2] > 0 for n in ctx.accessible({'owned': True, 'name': name, 'visible': True, 'showing': True})
           if n.get('role') not in ('push button', 'button')) or selectors._shell_shows(ctx, name):
        return True
    if ctx.profile.get('session') != 'x11':
        return False
    try:        # on X11 its cover may be there without a word to screen readers
        return bool(ctx.geometry('region' if name == 'Capture region' else 'recsel'))
    except (RecipeBlocked, RecipeFailed):
        return False


def _undone(ctx):
    """Red run: the selector goes away again, or the saved file is no longer what was captured or copied."""
    operation, paths, text = ctx._tray
    if text == 'sent':
        from tools.lab.surface_driver.recipes import agents
        agents._object_gone(ctx)
    elif text:
        _shell(ctx, 'printf changed > ' + shlex.quote(paths[0]))
    elif paths and getattr(ctx, '_tray_other_colours', False):
        _other_colours(ctx)     # the picture is an older one now: the window was drawn like that before
    elif paths and getattr(ctx, '_tray_pattern', None):
        _pattern_runs_on(ctx)   # the same for the window with the test pattern
    elif paths:
        seen.spoil(ctx, *paths)
    else:
        ctx.call('operation.cancel', {'id': operation})


def _pattern_runs_on(ctx):
    """The test pattern runs for a moment and stops again. An older picture of the same window is then not what the screen shows."""
    before = seen.screen(ctx)
    ctx._tray_pattern.command('resume')
    time.sleep(2)
    ctx._tray_pattern.command('freeze')
    time.sleep(1)
    if seen.alike(seen.screen(ctx), before) >= seen.SHARE:
        ctx.blocked('the test pattern did not run on')


def _other_colours(ctx):
    """put.gd's window turns from dark to light or back. An older picture of the same page is then not what the screen shows."""
    if _profile(ctx).get('menu_prepare_background'):
        ctx.view('ui.show', {'view': 'settings'})       # _local leaves it closed there for the menu's sake
    box = ctx.geometry('settings')
    drawn = lambda: seen.screen(ctx).crop((box['x'] + 20, box['y'] + 20, box['x'] + box['width'] * 2 // 3, box['y'] + box['height'] - 20))
    before = drawn()
    pixel = before.convert('L').resize((1, 1)).getpixel((0, 0))
    _patch(ctx, {'preferences': {'appearance': {'theme': 'light' if pixel < 128 else 'dark'}}})
    ctx.wait(lambda: seen.alike(drawn(), before) < .5, 'the window is drawn in the other colours', timeout=15)
    time.sleep(1)
    ctx._tray_other_colours = True


def _saved_paths(ctx, settled):
    return [i['local']['path'] for i in settled['items']]


def _editor_opens(ctx, identity):
    """put.gd says that it edits a moment before the editor's window is on the screen."""
    ctx.wait(lambda: _recent_state(ctx, identity) == 'editing', 'the picture opens in the editor')

    def placed():
        try:
            return ctx.geometry('editor')
        except RecipeBlocked as error:
            if 'live window match is missing or ambiguous (0 matches)' not in str(error):
                raise
            return None
    ctx.wait(placed, 'the editor\'s window is on the screen')


def _drag_and_compare(ctx, identity, action, shown):
    """Drag over the middle of the screen: that part, as it was SHOWN before, is saved here or opens in the editor."""
    x, y, w, h = shown.width // 4, shown.height // 4, shown.width // 2, shown.height // 2
    ctx.drag((x, y), (x + w, y + h))
    if action == 'region':
        settled = _settled(ctx, {'id': identity})
        ctx.expect(settled['state'] == 'completed' and settled['items'][0]['uploadStatus'] == 'local_only', 'the picture was saved here only')
        path = _saved_paths(ctx, settled)[0]
    else:
        from tools.lab.surface_driver.recipes import editor
        _editor_opens(ctx, identity)
        editor.in_front_by_itself(ctx, 'the editor comes to the front')
        path = ctx.target.root + '/files/from-the-editor.png'
        ctx.call('editor.saveCopy', {'id': identity, 'path': path, 'overwrite': True})
    _frame(ctx, 'captured')
    saved = seen.picture(ctx, path)
    seen.keep(ctx, saved, action)
    ctx.expect(saved.size == (w, h), 'the picture has the size of the drag')
    seen.shows(ctx, saved, shown, (x, y), 'the picture is that part of the screen')
    if action == 'edit':
        ctx.call('editor.cancel', {'id': identity})


def _bound(ctx, action):
    """put.gd's diagnostics once the desktop answered for the shortcut; Budgie's bridge takes a moment, and so does a busy GNOME."""
    def answered():
        found = ctx.call('ui.snapshot')['diagnostics']
        binding = found.get('shortcuts', {}).get('bindings', {}).get(action, {})
        # GNOME's has no state: while put.gd waits for GNOME, it is not bound and says no reason. A refusal has its error (GnomeAdapter.cpp).
        waiting = binding.get('state') == 'pending' or binding.get('requested') and not any(binding.get(key) for key in ('bound', 'error', 'state'))
        return None if waiting else found
    try:
        return ctx.wait(answered, 'the desktop answers for the shortcut', timeout=15)
    except RecipeFailed:
        return ctx.call('ui.snapshot')['diagnostics']


def _registered(ctx, action, timeout=10):
    """Whether the desktop has put.gd's hotkey for ACTION by then. Only written down: it decides nothing."""
    try:
        return bool(ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics'].get('shortcuts', {}).get('bindings', {}).get(action, {}).get('bound'),
                             'the hotkey is registered', timeout=timeout))
    except RecipeFailed:
        return False


def _action_recipe(interaction, action, shortcut=False):
    @recipe(interaction, desktop_drawn=True, timeout=300 if action == 'record' or not shortcut else 120, red=_undone)
    def action_recipe(ctx):
        role = 'trayFixture' if action == 'window' else 'settings'      # put.gd refuses to capture its own window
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
                    scene = ctx._tray_pattern = ctx.fixture('selector-desktop')
                    scene.command('freeze')
                    # Over the whole screen it covers the panel, and a picture of the whole screen would do for one of the window (Look C).
                    scene.command('small')
                    time.sleep(1)
                _focus(ctx, role)
                box, whole = ctx.geometry(role), seen.screen(ctx).size
                if box['width'] * box.get('scale', 1) >= whole[0] and box['height'] * box.get('scale', 1) >= whole[1]:
                    ctx.blocked('the test window is as large as the screen')
            if action == 'clipboard':
                _banners_on(ctx)
                server = ctx.fixture('loopback-s3')
                _patch(ctx, {'actions': {'clipboard': {'destination': 'upload', 'profileId': server.profile_id}}})
                if shortcut:
                    # A server that wasn't there before starts put.gd again, and the window that the hotkey is pressed in is gone (Debian, 2026-12-23).
                    ctx.view('ui.show', {'view': role})
                    ctx.wait(lambda: ctx.windows({'title': ctx.profile['window_titles'][role]}), 'Settings is open')
                _clipboard(ctx)
            if action == 'desktop':
                _other_colours(ctx)
            previous = {o['id'] for o in _recent(ctx)}
            shown = seen.screen(ctx)
            if not shortcut:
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
                _frame(ctx, 'after')
                ctx._tray = operation['id'], [], False
                ctx.break_here()
                name = 'Recording region' if action == 'record' else 'Capture region'
                try:
                    ctx.wait(lambda: _recent_state(ctx, operation['id']) not in TERMINAL and _selector(ctx, name),
                             'the selector is on the screen', timeout=8)
                except RecipeFailed:
                    ctx.note('selector: ' + _recent_state(ctx, operation['id']) + ' ' + json.dumps(
                        [{k: n.get(k) for k in ('role', 'visible', 'showing', 'rect', 'pid')} for n in ctx.accessible({'name': name})]))
                    raise
                # If targeting is refused, fixture teardown owns selector
                # cleanup; never retry keyboard input through a failed guard.
                _focus(ctx, 'recsel' if action == 'record' else 'region')
                if action != 'record':
                    _drag_and_compare(ctx, operation['id'], action, shown)
                    return
                ctx.keys('Esc')
                # A real cancellation also establishes that the shortcut did
                # not merely admit work which failed before showing a selector.
                settled = _settled(ctx, operation)
                ctx.expect(settled['state'] == 'cancelled', 'selector cancelled through real Escape input')
                if shortcut:
                    _record_toggle(ctx)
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


def _edited_again(ctx, source, shapes):
    """Red run: the picture that put.gd's editor saves with SOURCE under the marks SHAPES."""
    from tools.lab.surface_driver.recipes import editor
    window = lambda: bool(ctx.windows({'title': ctx.profile['window_titles']['editor']}))
    ctx.wait(lambda: not window(), "the last editor's window closes")
    path, op = editor._copy_path(ctx), editor._result(ctx.call('editor.open', {'source': 'file', 'path': source}))['operationId']
    try:
        _editor_opens(ctx, op)
        editor._result(ctx.call('editor.apply', {'id': op, 'commands': [
            {'op': 'add', 'shape': {key: shape[key] for key in ('kind', 'rect', 'strength') if key in shape}} for shape in shapes]}))
        ctx.call('editor.saveCopy', {'id': op, 'path': path})
    finally:
        ctx.call('editor.cancel', {'id': op})
    return path


@recipe(needs=('image', 'file-dialog-fallback'), desktop_drawn=True, timeout=600, checks=('capture.all-then-edit',), red=in_turn.red)
@in_turn.check
def capture_then_edit(ctx):
    """Three hotkeys save a region, a window and the whole screen, each with its row in History. The fourth takes a region
    into the editor: the blur and the redaction drawn there are in the saved copy and in the picture on the server.
    The test pattern runs on before each of them, so an earlier capture shows something else."""
    from tools.lab.surface_driver.recipes import dialogs, editor
    dialogs._backend(ctx, 'fallback')
    with _local(ctx):
        server = ctx.fixture('loopback-s3')
        _patch(ctx, {'actions': {'edit': {'destination': 'upload', 'profileId': server.profile_id}}})
        ctx._tray_pattern = ctx.fixture('selector-desktop')
        ctx._tray_pattern.command('freeze')
        def capture(action):
            previous, shown = {o['id'] for o in _recent(ctx)}, seen.screen(ctx)
            ctx.keys(CHORDS[action])
            operation = _new_operation(ctx, previous, action)
            if action in ('region', 'edit'):
                ctx.wait(lambda: _selector(ctx), 'the selector is on the screen', timeout=8)
                _focus(ctx, 'region')
            return operation['id'], shown
        for action in ('region', 'window', 'desktop'):
            if action != 'region':
                _pattern_runs_on(ctx)
            _focus(ctx, 'trayFixture')
            identity, shown = capture(action)
            if action == 'region':
                _drag_and_compare(ctx, identity, action, shown)
                earlier = _saved_paths(ctx, _settled(ctx, {'id': identity}))[0]
            else:
                settled = _settled(ctx, {'id': identity})
                ctx.expect(settled['state'] == 'completed', 'the ' + action + ' was captured')
                saved = seen.picture(ctx, _saved_paths(ctx, settled)[0])
                seen.keep(ctx, saved, action)
                _shows_window(ctx, saved, action, 'trayFixture')
                _frame(ctx, action)
            ctx.expect(any(h.get('operationId') == identity for h in ctx.call('history.list', {'limit': 5})['records']),
                       'History has the ' + action)
        _pattern_runs_on(ctx)
        op, shown = capture('edit')
        x, y, w, h = shown.width // 4, shown.height // 4, shown.width // 2, shown.height // 2
        ctx.drag((x, y), (x + w, y + h))
        _editor_opens(ctx, op)
        try:
            _focus(ctx, 'editor')
            if ctx.red:
                unmarked = editor._copy_path(ctx)
                ctx.call('editor.saveCopy', {'id': op, 'path': unmarked})
            for kind, (left, top, wide, high) in (('blur', (w // 8, h // 8, w // 3, h // 3)), ('redact', (w * 5 // 8, h * 5 // 8, w // 4, h // 4))):
                editor._tool(ctx, op, kind)
                ctx.drag(editor._point(ctx, op, left, top), editor._point(ctx, op, left + wide, top + high))
            marks = ctx.wait(lambda: (s if len(s := editor._inspect(ctx, op)['shapes']) == 2 else None), 'a blur and a redaction are drawn')
            _frame(ctx, 'marked')
            chooser = lambda: ctx.call('editor.fileDialog', {'id': op, 'action': 'inspect'})
            ctx.click('editorSaveCopy', window='editor')
            dialogs._ready(ctx, chooser, 'fallback', 'save')
            copy = editor._copy_path(ctx)
            # put.gd leaves a clipboard alone that changed during the edit, so nothing is pasted here.
            dialogs._input(ctx, 'fallback', copy, 'save', chooser, paste=False)
            ctx.wait(lambda: (editor._inspect(ctx, op)['view']['lastSave'] or {}).get('path') == copy, 'the copy is saved where the dialog said')
            _focus(ctx, 'editor')
            ctx.click('editorUpload', window='editor')
            settled = _settled(ctx, {'id': op})
            ctx.expect(settled['state'] == 'completed' and [i['uploadStatus'] for i in settled['items']] == ['uploaded'], 'the edited picture was uploaded')
        finally:
            if _recent_state(ctx, op) == 'editing':
                ctx.call('editor.cancel', {'id': op})
        row = next(r for r in ctx.call('history.list', {'limit': 5})['records'] if r.get('operationId') == op)
        link = ctx.call('history.detail', {'id': row['id']})['link']
        ctx.wait(lambda: (ctx.clipboard_text() or '').strip() == link, 'the link is on the clipboard')
        _frame(ctx, 'after')

        part, before = shown.crop((x, y, x + w, y + h)), seen.picture(ctx, earlier)
        blur, mask = ([r[0], r[1], r[0] + r[2], r[1] + r[3]] for r in (m['rect'] for m in marks))
        now = {'copy': copy}
        is_black, is_blurred = 'the redaction is black in the saved copy', 'the blur is in the saved copy'
        is_shown = 'the rest of the picture in the saved copy is what the screen showed'
        is_same = 'the server has the same picture as the saved copy'

        def rest(picture, other):
            """The share of the pixels outside the blur and the redaction that two pictures have in common."""
            other = other.copy()
            for box in (blur, mask):
                other.paste(picture.crop(box), box)
            return seen.alike(picture, other)

        def saved():
            picture = seen.picture(ctx, now['copy'])
            in_turn.picture(ctx, 'the-saved-copy', picture)
            ctx.expect(picture.size == (w, h), 'the saved copy has the size of the drag')
            black, blurred, right = picture.crop(mask).getextrema() == ((0, 0),) * 3, seen.alike(picture.crop(blur), part.crop(blur)), rest(picture, part)
            in_turn.found(ctx, the_redaction_is_black=black, under_the_blur_like_the_screen=round(blurred, 4),
                          the_rest_like_the_screen=round(right, 4), the_rest_like_the_earlier_capture=round(rest(picture, before), 4))
            ctx.expect(black, is_black)
            ctx.expect(blurred < .97, is_blurred)
            ctx.expect(right >= seen.SHARE, is_shown)

        def sent():
            path = editor._copy_path(ctx)
            _shell(ctx, 'python3 -c ' + shlex.quote('import sys,urllib.request;open(sys.argv[2],"wb").write(urllib.request.urlopen(sys.argv[1],timeout=10).read())')
                   + ' ' + shlex.quote(link) + ' ' + shlex.quote(path))
            picture, wanted = seen.picture(ctx, path), seen.picture(ctx, copy)
            in_turn.picture(ctx, 'on-the-server', picture)
            right = seen.alike(picture, wanted) if picture.size == wanted.size else 0
            in_turn.found(ctx, on_the_server_like_the_saved_copy=round(right, 4))
            ctx.expect(right == 1, is_same)

        def send(path):
            _shell(ctx, 'python3 -c ' + shlex.quote('import sys;from urllib.request import Request,urlopen;'
                   'urlopen(Request(sys.argv[1],open(sys.argv[2],"rb").read(),method="PUT"),timeout=10)') + ' ' + shlex.quote(link) + ' ' + shlex.quote(path))
        # As if put.gd had lost one of the marks, and then as if the earlier capture lay under both.
        for shows, source, shapes in ((is_black, 'unmarked', marks[:1]), (is_blurred, 'unmarked', marks[1:]), (is_shown, 'earlier', marks)):
            in_turn.look(ctx, lambda: now.update(copy=_edited_again(ctx, unmarked if source == 'unmarked' else earlier, shapes)), saved,
                         lambda: now.update(copy=copy), shows=shows)
        in_turn.look(ctx, lambda: send(earlier), sent, lambda: send(copy), shows=is_same)
        in_turn.end(ctx)


def _drawn_over(ctx):
    ctx.call('editor.apply', {'id': ctx._tray[0], 'commands': [{'op': 'add', 'shape': {'kind': 'redact', 'rect': [50, 50, 300, 200]}}]})


def _four_colours(ctx, name, unlike=()):
    """A picture of four fields in colours of this run alone, none of them near one of UNLIKE: its path and the colours."""
    Image, _, _ = image_modules()
    colours = []
    while len(colours) < 4:
        colour = tuple(random.randrange(256) for _ in range(3))
        if all(max(abs(a - b) for a, b in zip(colour, other)) > 40 for other in (*colours, *unlike)):
            colours.append(colour)
    picture = Image.new('RGB', (640, 320))
    for n, colour in enumerate(colours):
        x, y = n % 2 * 320, n // 2 * 160
        picture.paste(colour, (x, y, x + 320, y + 160))
    written, path = io.BytesIO(), '%s/%s.png' % (ctx._fixture_manager.scope.root, name)
    picture.save(written, format='PNG')
    ctx._fixture_manager.scope.write(path, written.getvalue())
    return path, colours


@recipe('tray.menu-edit-clipboard', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def edit_clipboard(ctx):
    """Edit clipboard image opens the picture another program copied, pixel for pixel. Its colours are new in every run."""
    from tools.lab.surface_driver.fixtures.clipboard import owner
    shows = 'the editor has the picture that was on the clipboard'
    with _local(ctx) as root:
        scope = ctx._fixture_manager.scope
        scope.initialize()
        copied, colours = _four_colours(ctx, 'copied')
        # put.gd says "editing" before its window is there, and would say it without one too.
        window = lambda: bool(ctx.windows({'title': ctx.profile['window_titles']['editor']}))

        @contextmanager
        def editing(source, name):
            """The editor, opened from the tray while the picture SOURCE is on the clipboard."""
            owner(scope, source, 'image/png', name=name)
            previous = {o['id'] for o in _recent(ctx)}
            _menu(ctx)
            _press(ctx, 'edit-sources', 'menu item')
            _menu_frame(ctx, 'before')
            _press(ctx, 'trayEditClipboard', 'menu item')
            operation = _new_operation(ctx, previous, 'edit')
            try:
                ctx.wait(lambda: ctx.call('operation.inspect', {'id': operation['id']})['state'] == 'editing', 'clipboard image editor')
                ctx._tray = operation['id'], [], False
                ctx.wait(window, "the editor's window opens", timeout=30)
                _frame(ctx, 'after')
                yield operation['id']
            finally:
                ctx.call('editor.cancel', {'id': operation['id']})
            ctx.wait(lambda: not window(), "the editor's window closes")

        def same(identity):
            path = root + '/from-clipboard-%d.png' % len(ctx.frames)
            ctx.call('editor.saveCopy', {'id': identity, 'path': path})
            opened, wanted = seen.picture(ctx, path), seen.picture(ctx, copied)
            in_turn.picture(ctx, 'opened-in-the-editor', opened)
            middles = [opened.convert('RGB').getpixel((x, y)) for y in (opened.height // 4, opened.height * 3 // 4)
                       for x in (opened.width // 4, opened.width * 3 // 4)]
            in_turn.found(ctx, colours_of_the_four_fields_copied=colours, and_in_the_editor=middles)
            right = window() and opened.size == wanted.size and opened.tobytes() == wanted.tobytes()
            ctx.expect(right, shows + ('' if right else '; its four fields were %s, and the editor has %s' % (colours, middles)))
        if ctx.red:
            older, _ = _four_colours(ctx, 'of-another-run', colours)
            with editing(older, 'older-clipboard') as identity:
                in_turn.look(ctx, lambda: None, lambda: same(identity), shows=shows)
        with editing(copied, 'picture-clipboard') as identity:
            in_turn.look(ctx, lambda: _drawn_over(ctx), lambda: same(identity), shows=shows)
        in_turn.end(ctx)


@recipe('notification.saved-locally', desktop_drawn=True, red=_banners_gone)
def saved_locally(ctx):
    with _local(ctx, notification_only=True):
        op = _local_upload(ctx, notification_only=True)
        ctx.expect(op['state'] == 'completed' and op['items'], 'local clipboard operation completed')
        ctx.expect(all(i['local']['status'] == 'saved' and i['uploadStatus'] == 'local_only' for i in op['items']),
                   'saved-local toast agrees with operation inspection')
        _drawn_notice(ctx, _notice(ctx, 'Saved locally', 'Saved locally'))
        _frame(ctx, 'after')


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
        # The red run took the banner away itself.
        _click_title(ctx, summary, still=lambda: ctx.broken or _banner_open(ctx, notice))
    ctx.wait(lambda: any(e['action'] == action for n in ctx.notifications() if n['id'] == notice['id']
                         for e in n.get('action_events', [])), 'mako reports the action ' + action, timeout=5)


def _plasma(ctx):
    return ctx.profile.get('notification_server') == 'plasmashell'


def _budgie(ctx):
    """Its compositor says of no banner where it is, so its words are looked for on the screen. Omarchy's and NixOS's
    say as little, but their banners are no Budgie cards: they were looked for there as such, and not found (2026-12-23)."""
    return ctx.profile.get('notification_server') == 'budgie-daemon'


def _on_card(image, rect):
    """Whether RECT lies on a banner of Budgie's: a card of one colour, 384 wide and 8 from the right edge, on something else.
    That is what its pictures of 2026-12-23 show in each row of a banner and in no other. Words of the window beneath are on none."""
    left, right = image.width - 392, image.width - 9
    x, y, w, h = rect
    if min(w, h) <= 0 or x < left or x + w - 1 > right or y < 0 or y + h > image.height:
        return False
    for row in range(y, y + h):
        card = image.getpixel((left + 4, row))
        if image.getpixel((right - 4, row)) != card or card in (image.getpixel((left - 4, row)), image.getpixel((right + 4, row))):
            return False
    return True


def _words_on_card(ctx, image, words):
    """The rectangle of the topmost line or button that says exactly WORDS on one of Budgie's banners, or None."""
    image, left, top = image.convert('RGB'), image.width - 392, 30
    # Two buttons beside each other are two lines: their words are further apart than those of one.
    for line in _ocr(ctx, image.crop((left, top, image.width - 8, image.height // 2)), gap=20):
        rect = [line['rect'][0] + left, line['rect'][1] + top, *line['rect'][2:]]
        if ' '.join(line['text'].split()).casefold() == words.casefold() and _on_card(image, rect):
            return rect
    return None


def _same_words_away(ctx, notice, words):
    """Close put.gd's older banners that say WORDS too. Budgie shows an older one above the new one, and the click went there
    (links.notification_open, 2026-12-23: the file goes up twice, and both banners say "Upload complete"). A newer one lies below and
    stays: it may be a notice that put.gd sent twice."""
    def says(n):
        """As _words_on_card reads a card: any line of it, in any case. Where the body breaks into lines isn't known, so WORDS may be anywhere in it."""
        return any(words.casefold() in ' '.join(text.split()).casefold() for text in (n['summary'], n.get('body') or '', *n.get('actions', [])[1::2]))
    older = lambda: [n for n in ctx.notifications() if n['id'] not in (None, notice['id']) and n['at'] < notice['at'] and says(n)]
    there = [n['id'] for n in older() if not n.get('closed')]
    for identity in there:
        _shell(ctx, 'gdbus call --session --dest org.freedesktop.Notifications --object-path /org/freedesktop/Notifications '
                    '--method org.freedesktop.Notifications.CloseNotification %d' % identity)
    if there:
        ctx.wait(lambda: all(n.get('closed') for n in older()), 'the older banners with the same words are closed', timeout=3)
        ctx.note('closed %d older banner(s) that say "%s" too' % (len(there), words))
    gone = [n['closed']['at'] for n in older() if n.get('closed')]
    # Budgie fades a banner out for a quarter of a second, also one whose time was up. The notices' times are the guest's own.
    if gone and float(_shell(ctx, 'date +%s.%N')) - max(gone) < 1:
        time.sleep(.4)


def _budgie_clicked(ctx, notice, action):
    """A click on Budgie's banner or on its button, where its words are read."""
    _banner_open(ctx, notice)
    offered = dict(zip(notice.get('actions', [])[::2], notice.get('actions', [])[1::2]))
    if action not in offered:
        ctx.blocked('the banner does not offer ' + action)
    words = ' '.join((notice['summary'] if action == 'default' else offered[action]).split())
    _same_words_away(ctx, notice, words)
    try:
        _click_title(ctx, words, still=lambda: _banner_open(ctx, notice))
        clicked = time.monotonic()
    except DriverFailed:    # covered input or the time limit is an answer of its own
        raise
    except RecipeFailed:
        with beside_the_failure(ctx, 'how long the banner was there'):
            ctx.note(_how_long(ctx, notice))
        _banner_open(ctx, notice)       # one that put.gd closed is a failure of put.gd's
        ctx.blocked('"%s" was not found on a banner on the screen' % words)
    try:
        ctx.wait(lambda: any(e['action'] == action for n in ctx.notifications() if n['id'] == notice['id']
                             for e in n.get('action_events', [])), 'Budgie reports the click', timeout=5)
    except DriverFailed:    # covered input or the time limit is an answer of its own
        raise
    except RecipeFailed:
        with beside_the_failure(ctx, 'how long the banner was there'):
            # The notices' times are the guest's own.
            made = float(ctx.shell('date +%s.%N')['stdout']) - (time.monotonic() - clicked) - notice['at']
            ctx.note('the click was made %.1f s after the banner came; %s' % (made, _how_long(ctx, notice)))
        ctx.blocked('Budgie did not report a click on "%s"' % words)


def _place_of(lines, words, *, alone):
    """The rectangle of WORDS in the first of LINES that has them one after the other, in any case, or None. ALONE: the line says nothing else.

    A line that is read can go on into what lies beside the words, so its middle may be somewhere else. What has no letter or digit is no word,
    an underscore neither: Aurora's wallpaper beside the title was read as one, "_ Upload complete" (2026-12-23)."""
    plain = lambda text: ' '.join(filter(None, (re.sub(r'^[\W_]+|[\W_]+$', '', word) for word in text.casefold().split())))
    for line in lines:
        read = [(plain(word), rect) for word, rect in line.get('words') or [(line['text'], line['rect'])] if plain(word)]
        for first in range(len(read)):
            for last in range(first + 1, len(read) + 1):
                if ' '.join(word for word, _ in read[first:last]) == plain(words) and (not alone or last - first == len(read)):
                    boxes = [rect for _, rect in read[first:last]]
                    x, y = min(b[0] for b in boxes), min(b[1] for b in boxes)
                    return [x, y, max(b[0] + b[2] for b in boxes) - x, max(b[1] + b[3] for b in boxes) - y]
    return None


def _banner_frames(ctx, image):
    """Where KWin has Plasma's banners in IMAGE, the topmost first; none if it can't be asked. Aurora's wallpaper has black lines right
    beside the banner. In the corner of the screen they were read with its title, and one look took up to four seconds of the ten that
    it stays; inside the frame every way of reading had the title, in a quarter of a second (three pictures of 2026-12-23, #3695)."""
    if not ctx.profile.get('compositor'):
        return []
    try:
        windows = ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']
    except Stopped:
        raise
    except RecipeBlocked as error:
        ctx.note('KWin did not say where the banners are: ' + str(error)[:160])
        return []
    scale = next((s.get('scale', 1) for s in ctx.profile.get('screens', []) if s.get('head', 0) == 0), 1)
    frames = [[round(v * scale) for v in w['frame']] for w in windows if w.get('notification') and not w.get('hidden')]
    return sorted((f for f in frames if min(f[2:]) > 0 and f[0] >= 0 and f[1] >= 0 and f[0] + f[2] <= image.width and f[1] + f[3] <= image.height),
                  key=lambda f: f[1])


def _click_title(ctx, summary, button='left', beside=False, above=False, still=lambda: True, rest=0):
    """A click on the banner that says SUMMARY, found by its words on the screen. BUTTON None only rests the pointer there.
    BESIDE: just below the words, where the pointer covers none of them. That is still on the button or banner that has them; to the
    right a long label or the banner's × leaves no room. ABOVE: in the line above the title of a banner of Plasma's.
    STILL raises when the banner is gone: it is asked at each look and just before the input.
    REST: so many seconds the pointer lies on the words before the button goes down. Then only STILL is asked: the pointer hides a letter.
    """
    # Read as rows, Plasma's banner lost its button where it lay over the review window (Kubuntu, 2026-12-23), and all of its
    # words on Debian's wallpaper, which is darker than the words and lighter than the banner (the same day).
    # On NixOS's wallpaper of two greys nothing at all was read as rows; place by place the whole banner was (the same day).
    scattered = {'layout': 11, 'uneven': True}
    mako = ctx.profile.get('notification_server') == 'mako'
    ways = [{}, {'layout': 11}, scattered] if _plasma(ctx) else [{}, scattered] if mako else [{}]

    def banner(image):
        if _budgie(ctx):
            return _words_on_card(ctx, image, summary)
        frames = _banner_frames(ctx, image) if _plasma(ctx) else []
        for x, y, w, h in frames:
            for how in ways:
                if found := _place_of(_ocr(ctx, image.crop((x, y, x + w, y + h)), **how), summary, alone=True):
                    return [found[0] + x, found[1] + y, *found[2:]]
        if frames:
            return None
        width = (ctx.profile['notifications'].get('ocr_area') or {'width': 500})['width']
        top, bottom = (image.height // 2, image.height) if _plasma(ctx) else (30, image.height // 2)
        for how in list(ways):
            # The strip of the real NixOS begins two pixels beside the banner, and place by place "Album link copied" was read there as
            # "lbum lin". With 30 pixels more it was right in all four pictures of that run (2026-12-24).
            left = image.width - (342 if mako and how else width)
            lines = _ocr(ctx, image.crop((left, top, image.width, bottom)), **how)
            # Mint's font: "Save diagnostics for this upload" is read with a large F in "for" (2026-12-23). On Plasma other windows and
            # banners are read too: a click on a longer line with "show" in it went past the banner (Kubuntu, the same day).
            # Words read place by place come from them as well.
            found = _place_of(lines, summary, alone=True) or (None if _plasma(ctx) or how else _place_of(lines, summary, alone=False))
            if found:
                if mako:        # it closes its banner after ten seconds: the look before the click begins with what read it
                    ways.sort(key=lambda way: way != how)
                return [found[0] + left, found[1] + top, *found[2:]]
        return None
    looked = []

    def look():
        if not still():
            return None
        looked[:] = [ctx.target.capture_image(0)]
        return banner(looked[0])
    try:
        place = ctx.wait(look, 'the banner is on the screen', timeout=6)
    except DriverFailed:    # nothing goes on after the time limit, not even a picture
        raise
    except RecipeFailed:
        if looked and button:       # the pictures kept before and after it had the words, or no banner any more (NixOS, 2026-12-24)
            with beside_the_failure(ctx, 'what the screen showed'):
                in_turn.picture(ctx, 'words-not-read', looked[0])
        raise
    for again in 2, 1, 0:
        x, y, w, h = place
        middle = x + w / 2, y + h / 2
        x, y = x + w / 2, y + h + 3 if beside else y - 1.7 * h if above else y + h / 2
        moved = []

        def there(image):
            ctx._clicked_on = image         # for a click that nobody reports
            now = banner(image) if button else place
            if not still():     # reading takes a while; that the banner closed says more than that its words are gone or have moved
                return False
            # When a banner below it closes, Plasma moves this one down, and the click went to the bare desktop (Debian, 2026-12-23, #3670).
            if now and not (now[0] <= middle[0] <= now[0] + now[2] and now[1] <= middle[1] <= now[1] + now[3]):
                moved.append(now)
            return now is not None and not moved
        try:
            if rest:
                ctx.click_drawn(x, y, 0, there, button=None)
                time.sleep(rest)
            ctx.click_drawn(x, y, 0, (lambda image: still()) if rest else there, button=button)
            return round(x), round(y)
        except RecipeBlocked:
            if not moved or not again:
                raise
            ctx.note('the banner moved from %d,%d to %d,%d before the input; its words are read again' % (*place[:2], *moved[-1][:2]))
            place = moved[-1]


def _pointer_away(ctx):
    """The middle of the screen: no desktop shows its banners there. While the pointer rests on a banner it stays, and the next one waits behind it.

    It comes from beside that place, so that it moves also when it is there already. GNOME lets a banner go only when somebody was
    active since it came up: the second banner stayed for good, and the album's behind it never came (Fedora, three times of three).
    """
    width, height = ctx.target.capture_image(0).size
    for beside in 40, 0:
        ctx.click_drawn(width // 2 + beside, height // 2, 0, lambda image: True, button=None)


def _next_banner_can_come(ctx, notice):
    """Move the pointer away and, on GNOME, wait until the banner of NOTICE is gone. Only then is the next one sent.

    Without a graphics card, as in the lab's guests, GNOME runs without animations. Then MessageTray._updateState() of GNOME 50 ends the
    hiding of a banner inside itself, and its look for the next one is skipped: one that already waits only comes when something else
    happens. The album's never did (Fedora four times, Ubuntu once, #3342)."""
    _pointer_away(ctx)
    policy = ctx.profile.get('notifications', {}).get('accessible') or {}
    if not str(policy.get('application', '')).startswith('gnome-shell'):
        return
    name = ctx.profile['notifications'].get('title_name_glob', '{summary}').replace('{summary}', glob.escape(notice['summary']))
    ctx.wait(lambda: not ctx.accessible({**policy, 'name': name, 'visible': True, 'showing': True}),
             'the banner "%s" leaves the screen' % notice['summary'], timeout=20)


def _pointer_on_banner(ctx, notice):
    """Plasma takes a banner away after ten seconds, but not while the pointer rests on it. A banner that can't be read is noted only.

    It rests above the title, in the line with put.gd's name. On the title it hid a letter, and the click a moment later found only
    "Upload camplete" (Aurora, 2026-12-23). Just below it, it became the bar for marking text and hid some of both lines (Debian, the same day)."""
    try:
        _click_title(ctx, ' '.join(notice['summary'].split()), button=None, above=True)
    except Stopped:
        raise
    except (RecipeFailed, RecipeBlocked) as error:
        ctx.note('the pointer could not rest on the banner: ' + str(error))


def _click_unreported(ctx, notice, place, clicked):
    """What there is to see when the desktop reports no click: when it was made, at time.time() CLICKED, where it went, and the screen."""
    with beside_the_failure(ctx, 'how long the banner was there'):
        ctx.note('the click was sent %.1f s after the banner; %s' % (clicked - (notice.get('at') or clicked), _how_long(ctx, notice)))
    with beside_the_failure(ctx, 'where the click went'):
        if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
            ctx.note('it was sent to %d,%d, and Hyprland has the pointer at %s' % (*place, ctx.shell('hyprctl cursorpos')['stdout'].strip() or 'no place it tells'))
        else:
            ctx.note('it was sent to %d,%d' % place)
    if getattr(ctx, '_clicked_on', None):
        with beside_the_failure(ctx, 'what the screen showed before the click'):
            in_turn.picture(ctx, 'before-the-click', ctx._clicked_on)
    with beside_the_failure(ctx, 'what the screen showed then'):
        _frame(ctx, 'click-not-reported')


def _card_clicked(ctx, notice, desktop='Omarchy'):
    """Omarchy's cards tell screen readers nothing: the click goes where the title is read."""
    place, clicked = _click_title(ctx, ' '.join(notice['summary'].split()), still=lambda: _banner_open(ctx, notice)), time.time()
    try:
        ctx.wait(lambda: any(e['action'] == 'default' for n in ctx.notifications() if n['id'] == notice['id']
                             for e in n.get('action_events', [])), desktop + ' reports the click', timeout=5)
    except DriverFailed:    # covered input or the time limit is an answer of its own
        raise
    except RecipeFailed:
        _click_unreported(ctx, notice, place, clicked)
        ctx.blocked(desktop + ' did not report a click on this card')


def _banner_open(ctx, notice):
    """This very banner is open: no click goes to a place where one that closed or was replaced has been.

    The check fails when put.gd itself closed or replaced it, and couldn't run when its time was up or somebody else did."""
    this = [n for n in ctx.notifications() if n['id'] == notice['id'] and all(n.get(k) == notice.get(k) for k in ('at', 'sender', 'server'))]
    if sum(not n.get('closed') for n in this) != 1:
        if any((n.get('closed') or {}).get('by') == 'put.gd' for n in this):
            ctx.expect(False, 'put.gd leaves its banner there until it is clicked; ' + _how_long(ctx, notice))
        ctx.blocked('the banner closed or was replaced before the click; ' + _how_long(ctx, notice))
    return True


def _action(ctx, notice, action):
    if ctx.profile.get('notification_server') == 'mako':
        _mako_action(ctx, notice, action)
    elif _cut_short(ctx) and action == 'default':
        _card_clicked(ctx, notice)
    elif _budgie(ctx) and not ctx.recipe.name.startswith('outcomes'):
        _budgie_clicked(ctx, notice, action)
    else:
        if _plasma(ctx) and not ctx.recipe.name.startswith('outcomes'):
            _pointer_on_banner(ctx, notice)     # one look through Plasma's tree can take half of the banner's ten seconds
        try:
            ctx.notification_action(notice['id'], action)
        except (DriverFailed, RecipeBlocked) as error:
            # Cinnamon once named another part of its screen at the title of a banner that lay there uncovered,
            # and Plasma's tree once didn't have a banner that lay there in full. Omarchy's cards tell screen readers nothing at all.
            known = 'did not pick the expected notification control' in str(error) or \
                (_plasma(ctx) or _cut_short(ctx)) and 'not uniquely drawn' in str(error)
            offered = dict(zip(notice.get('actions', [])[::2], notice.get('actions', [])[1::2]))
            words = notice['summary'] if action == 'default' else offered.get(action)
            if ctx.recipe.name.startswith('outcomes') or not known or not words:
                raise
            ctx.note('the click goes where "' + words + '" is read on the screen: ' + str(error))
            if _cut_short(ctx):
                _pointer_away(ctx)      # left on the last card's button, it lay over the words of this one: "Show in _older"
            still = lambda: _banner_open(ctx, notice)
            still()
            words = ' '.join(words.split())
            if not _plasma(ctx) and not _cut_short(ctx):
                # Cinnamon counts a click only where it already knows of the pointer. Sent together with it, the click on
                # "Upload complete" did nothing (Mint, 2026-12-23). A picture of a real desktop has the pointer in it, so it rests
                # below the words. The banner may move under it: they are read again.
                _same_words_away(ctx, notice, words)
                _click_title(ctx, words, button=None, beside=True, still=still)
                time.sleep(.25)
                # From there to the words the press still came with the pointer, and Cinnamon heard only the release (Mint, the same day).
                place, clicked = _click_title(ctx, words, still=still, rest=.25), time.time()
            else:
                place, clicked = _click_title(ctx, words, still=still), time.time()
            try:
                ctx.wait(lambda: any(e['action'] == action for n in ctx.notifications() if n['id'] == notice['id']
                                     for e in n.get('action_events', [])), 'the desktop reports the click', timeout=5)
            except Stopped:
                raise
            except RecipeFailed:
                _click_unreported(ctx, notice, place, clicked)
                raise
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


BROWSERS = """python3 - <<'PY'
import json, os, signal, time
from pathlib import Path
NAMES = ('firefox', 'firefox-bin', 'firefox-esr', 'chromium', 'chromium-browse', 'chrome', 'brave', 'falkon', 'epiphany', 'konqueror')
def running():
    found = {}
    for process in Path('/proc').glob('[0-9]*'):
        try:
            if process.stat().st_uid != os.getuid() or (process / 'comm').read_text().strip() not in NAMES:
                continue
            fields = (process / 'stat').read_text().rsplit(') ', 1)[1].split()
            given = dict(pair.split('=', 1) for pair in (process / 'environ').read_text(errors='replace').split(chr(0)) if '=' in pair)
            asked = (process / 'cmdline').read_text(errors='replace').split(chr(0))
        except (FileNotFoundError, ProcessLookupError, PermissionError):
            continue
        # Another test's browser without a screen, or on another one, is not ours.
        here = any(os.environ.get(name) and given.get(name) == os.environ[name] for name in ('WAYLAND_DISPLAY', 'DISPLAY'))
        if fields[0] != 'Z' and here and not {'-headless', '--headless', '--headless=new'} & set(asked):
            found[int(process.name)] = fields[19], int(fields[1])
    return [[pid, start] for pid, (start, parent) in sorted(found.items()) if parent not in found]
keep = KEEP
if keep is not None:
    for how, seconds in ((signal.SIGTERM, 15), (signal.SIGKILL, 5)):
        for pid, start in running():
            if [pid, start] not in keep:
                os.kill(pid, how)
        until = time.monotonic() + seconds
        while any(one not in keep for one in running()) and time.monotonic() < until:
            time.sleep(.3)
print(json.dumps(running()))
PY
"""


def _browser_closed_after(ctx):
    """A browser that a click starts from here on is ended with the check, also when its time is up. One that ran before stays."""
    before = json.loads(_shell(ctx, BROWSERS.replace('KEEP', 'None')))

    def ended():
        left = json.loads(_shell(ctx, BROWSERS.replace('KEEP', repr(before))))
        if any(one not in before for one in left):
            raise RecipeBlocked('a browser that the check started is still open')
    ctx._fixture_manager.scope.defer('the browser of a clicked banner', ended, priority=600)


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
        elif reveal:
            # Before anything else is looked at: a banner doesn't stay long.
            _opens_folder(ctx, lambda: _action(ctx, result, 'show-in-folder'), folder)
        else:
            ctx.break_here()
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


def _opens_folder(ctx, press, folder):
    """PRESS opens the desktop's file manager with exactly this folder. In a red run nobody presses."""
    from tools.lab.surface_driver.recipes import settings_folders
    manager, shows = settings_folders.Folder(ctx), 'the file manager shows the folder of the package'

    def there():
        windows, right = [], False
        try:
            windows = ctx.wait(lambda: settings_folders._windows(ctx), shows, timeout=3 if getattr(ctx, 'broken', False) else 30)
            window = manager.shown(folder.rpartition('/')[2])
            # Nemo says no folder: there it has to name the package, whose name has the second in it.
            package = _shell(ctx, 'ls -- ' + shlex.quote(folder)).split('\n')[0]
            right = manager.holds(window, folder, file=package or None)
        finally:
            in_turn.found(ctx, file_manager_windows=[window.get('title') for window in windows], it_has_the_whole_path_open=right)
        ctx.expect(right, shows)
    try:
        if not ctx.red:
            press()     # a red run would look first, and the banner is gone after that
        in_turn.look(ctx, lambda: None, there, shows=shows)
        _frame(ctx, 'folder')
    finally:
        manager.close()


@recipe('notification.save-diagnostics', desktop_drawn=True, red=_package_gone)
def save_diagnostics(ctx):
    _diagnostics(ctx)


def _last_banner_gone(ctx):
    """Red run: the desktop takes the banner away as soon as it comes."""
    _banners_gone(ctx)


@recipe('notification.diagnostics-saved', desktop_drawn=True, red=_last_banner_gone)
def diagnostics_saved(ctx):
    _diagnostics(ctx, read=True)


@recipe('notification.show-in-folder', desktop_drawn=True, red=in_turn.red)
@in_turn.check
def show_in_folder(ctx):
    """Show in folder in the banner opens the desktop's file manager with the folder that has the package."""
    _diagnostics(ctx, reveal=True)
    in_turn.end(ctx)


def _put_gd_frozen(ctx):
    """Red run: put.gd stands still, so it can't close the banner that was used."""
    ctx._fixture_manager.scope.defer('put.gd goes on', lambda: _put_gd_goes_on(ctx), priority=2000)     # before anything that asks it
    ctx.shell('kill -STOP %d' % ctx._tray_pid)


def _put_gd_goes_on(ctx):
    """Also after the check's time is up. One that wasn't stopped takes no notice."""
    ctx.shell('kill -CONT %d' % ctx._tray_pid, cleanup=True)


@recipe('notification.resident-close', desktop_drawn=True, red=_put_gd_frozen)
def resident_close(ctx):
    """A banner with a button stays until it is used, off GNOME and Plasma; then put.gd closes it."""
    if not _profile(ctx)['resident_notifications']:
        # GNOME closes a used banner by itself, so nothing there can show that put.gd did. put.gd doesn't ask it to keep one either.
        # put.gd does ask Budgie, which closes a used banner all the same.
        ctx.blocked('this desktop closes a used banner by itself')
    with _local(ctx, failure=True, notification_only=True) as root:
        _shell(ctx, 'mkdir -m 700 -- ' + shlex.quote(root + '/diagnostics'))
        _patch(ctx, {'preferences': {'diagnostics': {'debugLogging': False, 'packageFolder': root + '/diagnostics'}}})
        _local_input(ctx, notification_only=True)
        notice = _notice(ctx, 'Local save failed')
        ctx.expect(bool(notice.get('hints', {}).get('resident')), 'put.gd asks the desktop to keep the banner')
        ctx.expect(notice.get('timeout') == 0, 'the banner has no end of its own')
        _frame(ctx, 'banner')
        ctx._tray_pid = ctx.tray()[0]['pid']
        try:
            ctx.break_here()
            _action(ctx, notice, 'save-diagnostics')
            # Only if put.gd asked for it: a desktop that closes a used banner by itself shows nothing about put.gd.
            closed = lambda: next((n['closed'] for n in ctx.notifications() if n.get('id') == notice['id']
                                   and (n.get('closed') or {}).get('by') == 'put.gd'), None)
            ctx.note('closed=%s' % json.dumps(ctx.wait(closed, 'the used banner is closed', timeout=6)))
        finally:
            _put_gd_goes_on(ctx)
        _notice(ctx, 'Diagnostics saved')
        _frame(ctx, 'after')


@recipe('notification.diagnostics-not-saved', desktop_drawn=True, red=_folder_open)
def diagnostics_not_saved(ctx):
    """A folder that can't be written to: Diagnostics not saved. A package that is gone: Show in folder failed."""
    _diagnostics(ctx, denied=True)
    # GNOME shows one banner at a time: the next one waits behind this warning.
    _banners_off(ctx, 'the desktop still shows the first warning, and the next banner waits behind it')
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


@recipe('notification.recording-stopped', desktop_drawn=True, timeout=240, red=_banners_gone)
def recording_stopped(ctx):
    from tools.lab.surface_driver.fixtures import recordings
    if _plasma(ctx):
        _earlier_banners_away(ctx)
    _banners_on(ctx)
    ctx.fixture('destination')      # remembers the settings, and puts them back
    scene, scope = ctx.fixture('events.recording-source'), ctx._fixture_manager.scope
    scope.patch({'limits': {'maxFileBytes': 65 * 1024 ** 2}})
    recording = recordings.started(scope, scene)
    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        # Hyprland gives the review the place of a full-screen window that it covers, and a full-screen window covers the banners.
        scene.command('small')
    ctx.wait(lambda: ctx.call('recording.inspect', {'id': recording})['state'] == 'reviewing', 'the recording stops at the limit', timeout=75)
    notice = _notice(ctx, 'Recording stopped', body='Largest file')
    _drawn_notice(ctx, notice)
    state = ctx.call('recording.inspect', {'id': recording})
    ctx.expect(state['state'] == 'reviewing' and state.get('stopReason') == 'budget',
               'budget stop retains the exact recording for private review')
    _frame(ctx, 'after')


@recipe('notification.incomplete-uploads', desktop_drawn=True, timeout=300, red=_banners_gone)
def incomplete_uploads(ctx):
    _banners_on(ctx)
    fixture = ctx.fixture('upload-incomplete')
    incomplete_notice(ctx)
    state = ctx.call('operation.inspect', {'id': fixture.operationId})
    ctx.expect(state['state'] in ('failed', 'partial'), 'multipart failure retained its exact operation')
    _frame(ctx, 'after')


# Runs in the guest: V is [the files, put.gd's socket, its storage profile, whether the notification server stands still, the logs].
BURST = """
import glob, json, os, signal, subprocess, sys, time
import gi
from gi.repository import Gio, GLib
files, socket, profile, still, logs = V
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
ask = lambda method, name, kind: bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', method,
                                               GLib.Variant('(s)', (name,)), GLib.VariantType(kind), 0, 5000, None).unpack()[0]
try:
    server = ask('GetConnectionUnixProcessID', ask('GetNameOwner', 'org.freedesktop.Notifications', '(s)'), '(u)')
except GLib.Error:
    print(json.dumps(dict(missing=True)))
    raise SystemExit
START = '''def started(pid):
    try:
        return open('/proc/%d/stat' % pid).read().rpartition(')')[2].split()[19]
    except OSError:
        return None
'''
exec(START)
same = started(server)
def go_on():
    if started(server) == same:     # another program can have its number by now
        os.kill(server, signal.SIGCONT)
helper = None
size = lambda: {p: os.path.getsize(p) for p in glob.glob(logs + '/*.jsonl')}
before = size()
if still:
    # It goes on after eight seconds in any case, also when this program or the whole check is stopped.
    later = START + 'import os, signal, time\\ntime.sleep(8)\\nif started(%d) == %r:\\n    os.kill(%d, signal.SIGCONT)\\n' % (server, same, server)
    helper = subprocess.Popen([sys.executable, '-c', later], start_new_session=True, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    os.kill(server, signal.SIGSTOP)
try:
    calls = []
    for path in files:
        call = subprocess.Popen(['putgd-cli', '--socket', socket, '--params-stdin', 'upload.files'], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        call.stdin.write(json.dumps(dict(paths=[path], profileId=profile)).encode())
        call.stdin.close()
        calls.append(call)
        if not still:
            time.sleep(.3)      # a server that answers keeps up with these, so nothing but its silence can hold notices back
    time.sleep(4)
    state = open('/proc/%d/stat' % server).read().rpartition(')')[2].split()[0]
finally:
    if still:
        go_on()
        helper.kill()
        helper.wait()
said, last, ended = [], [], [call.poll() for call in calls]
for path, had in ((p, before.get(p, 0)) for p in sorted(size())):
    with open(path, 'rb') as log:
        log.seek(had)
        lines = list(map(json.loads, log))
        said += [line for line in lines if line.get('message') == 'Notification shown']
        last += ['%s %s' % (line.get('time', '')[17:23], line.get('message')) for line in lines[-6:]]
def why(call, code):
    try:
        error = json.loads(call.stdout.read())['error']
        return '%s: %s %s' % (error['code'], error['message'], error.get('details'))
    except (KeyError, TypeError, ValueError):
        return 'ended with %s' % code
print(json.dumps(dict(server=open('/proc/%d/comm' % server).read().strip(), state=state, said=said, last=last, taken=ended.count(0),
                      refused=[why(call, code) for call, code in zip(calls, ended) if code], unanswered=ended.count(None))))
"""


def _all_banners_away(ctx):
    """Up to thirteen warnings came. Those of GNOME stay until they are closed, one behind the other."""
    _earlier_banners_away(ctx)
    no_banner(ctx, most=16)


def _server_answers(ctx):
    """Red run: the notification server goes on answering, so put.gd has no reason to hold anything back."""
    ctx._server_answers = True


def _uploads_are_taken(ctx, path):
    """put.gd refuses every upload with "initializing" until it has read its saved credentials. ctx.call waits for that; putgd-cli
    does not. The upload asked for here names a destination that does not exist, so it leaves no notice and nothing in History."""
    try:
        ctx.call('upload.files', {'paths': [path], 'profileId': 'no-such-destination'})
    except DriverFailed as error:
        if str(error).endswith(': profile_not_found'):
            return
        raise
    ctx.expect(False, 'put.gd refuses an upload to a destination that does not exist')


@recipe('notification.in-flight-limit', desktop_drawn=True, timeout=300, red=_server_answers)
def in_flight_limit(ctx):
    """The desktop's own notification server hangs while twelve uploads fail at once: put.gd sends it eight notices and waits. Once it
    answers again, the next notice comes as always."""
    if ctx.placement != 'guest':
        ctx.blocked("the check stops the desktop's notification server for a moment, so it only runs in a virtual machine")
    _begin(ctx)
    server = ctx.fixture('loopback-s3')
    _patch(ctx, {'limits': {'pendingOperations': 64, 'concurrentUploads': 8}, 'preferences': {'notifications': True}})
    folder = ctx.target.root + '/files'
    paths = [folder + '/refused-%02d.txt' % n for n in range(1, 13)]
    _shell(ctx, 'mkdir -p -m 700 -- %s && for f in %s; do echo "$f" > "$f"; done' % (shlex.quote(folder), ' '.join(map(shlex.quote, paths))))
    failed = 'Finished with errors'
    sent = lambda: [n for n in ctx.notifications() if n.get('summary') == failed]
    ctx._fixture_manager.scope.defer('the banners', lambda: _all_banners_away(ctx), priority=-1)
    _uploads_are_taken(ctx, paths[0])
    server.control(failWrites=True)
    try:
        ctx.break_here()
        still = not getattr(ctx, '_server_answers', False)
        code = 'V = %r\n' % ([paths, ctx.target.socket, server.profile_id, still, ctx.target.root + '/state/putgd/logs'],) + BURST
        done = json.loads(_shell(ctx, 'python3 -c ' + shlex.quote(code)))
        if done.get('missing'):
            ctx.blocked('no notification server runs on this desktop')
        times = [datetime.fromisoformat(line['time'].replace('Z', '+00:00')).timestamp() for line in done['said'] if line.get('fields', {}).get('title') == failed]
        took = round(max(times) - min(times), 2) if times else None
        in_turn.found(ctx, notification_server=done['server'], stood_still=done['state'] == 'T', notices_put_gd_had=len(times),
                      seconds_from_the_first_to_the_last=took, notices_sent=len(sent()),
                      uploads_put_gd_took=done['taken'], uploads_it_refused=done['refused'], uploads_without_an_answer=done['unanswered'], last_lines_of_its_log=done['last'])
        # put.gd gives up on an unanswered notice after 1.5 seconds and then may send another.
        if (done['state'] == 'T') is not still or len(times) != len(paths) or still and took > 1.3:
            ctx.blocked('the twelve uploads did not all fail within 1.3 seconds' if (done['state'] == 'T') is still else 'the notification server did not stand still')
        with proves(ctx, 'notification.in-flight-limit', 'put.gd has at most eight notices on their way', in_turn.FOUND):
            ctx.expect(len(sent()) == 8, 'put.gd has at most eight notices on their way')
        before = len(sent())
        ctx.call('upload.files', {'paths': paths[:1], 'profileId': server.profile_id})
        ctx.wait(lambda: len(sent()) == before + 1, 'the next notice is sent as always', timeout=15)
        _frame(ctx, 'after')
    finally:
        server.control()


def incomplete_notice(ctx, body=None):
    """The desktop shows put.gd's notice about uploads that it could not take back."""
    notice = _notice(ctx, 'Incomplete uploads left', body=body)
    if ctx.profile.get('notification_server') == 'cinnamon':    # the banner of the failed upload stays, and this one waits behind it
        _close_warning(ctx, {'*' + glob.escape(n['summary']) + '*' for n in ctx.notifications()
                             if n['summary'] != notice['summary'] and n.get('timeout') == 0 and not n.get('closed')})
    _drawn_notice(ctx, notice)
    return notice


def _left_click(ctx):
    """Red run: the icon does react, as it does to a left click: History opens."""
    _icon_input(ctx)
    ctx.shell('sleep 1')


@contextmanager
def _asked_of_icon(ctx):
    """Yields a function: what the bar has passed on to put.gd's icon since (Activate, SecondaryActivate, Scroll, ...)."""
    owner, scope = ctx.tray()[0]['owner'], ctx._fixture_manager.scope
    listener = scope.launch(['busctl', '--user', '--json=short', '--match=' + "type='method_call',interface='org.kde.StatusNotifierItem',destination='" + owner + "'",
                             'monitor'], name='icon-calls')      # the scope also ends it when the check's time is up
    ctx.shell('sleep 1')
    yield lambda: re.findall(r'"member":"(\w+)"', _shell(ctx, 'cat -- ' + shlex.quote(scope.root + '/icon-calls.log')))
    scope.stop(listener)


@recipe('tray.scroll-noop', desktop_drawn=True, timeout=300, red=_left_click)
def scroll_noop(ctx):
    """The bar passes a middle click and the wheel on to put.gd's icon, and nothing happens."""
    _begin(ctx)
    _page(ctx, 'Settings')
    before = {o['id'] for o in _recent(ctx)}
    _watch_for_menu(ctx)
    _frame(ctx, 'before')
    with _asked_of_icon(ctx) as asked:
        _icon_input(ctx, button='middle')
        _icon_input(ctx, wheel=2)
        _icon_input(ctx, wheel=-2)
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


@recipe('tray.icon-idle', desktop_drawn=True, timeout=360, checks=('start.tray',), red=in_turn.red)
@in_turn.check
def idle(ctx):
    """The bar shows put.gd's own icon in the colour of the bar's other icons, and its menu has no warning."""
    lifecycle = ctx.fixture('resident-lifecycle')
    _begin(ctx, show_ui=not _profile(ctx).get('menu_prepare_background'))
    ctx.expect(all(o['state'] in TERMINAL for o in _recent(ctx)), 'resident has no active operation')
    glyphs, _ = _published_glyphs(ctx)
    _, panel, _ = _on_bar(ctx, glyphs)
    ctx.note('what put.gd takes the bar for: ' + json.dumps(ctx.call('ui.snapshot').get('diagnostics', {}).get('trayTint')))

    def icon():
        def drawn():
            try:
                return tray_pixels.locate(seen.screen(ctx), panel, glyphs)
            except tray_pixels.NoMatch:
                return None
        ctx.wait(drawn, "the bar has put.gd's own icon", timeout=8)

    def away():
        lifecycle.quit()
        ctx.wait(lifecycle.stopped, 'put.gd has quit')
        # The bar takes the icon away a moment after the desktop has forgotten it.
        ctx.wait(lambda: not ctx.tray(), 'the desktop has no icon of put.gd any more')
        time.sleep(2)

    def again():
        lifecycle.launch()
        _ready(ctx)
    in_turn.look(ctx, away, icon, again, shows="the bar has put.gd's own icon", names=['start.tray'], kept=in_turn.SCREEN)

    def open_menu(showing):
        in_turn.look(ctx, lambda: _click_beside(ctx), showing, shows='the menu is on the screen', names=['start.tray'], kept=in_turn.SCREEN)
        if not ctx.red:
            _menu_frame(ctx, 'menu')
    if _by_pixels(ctx):
        with _drawn_menu(ctx) as opened:
            open_menu(lambda: ctx.expect(opened['showing'](ctx.target.capture_image(0)) is not None, 'the menu is on the screen'))
    else:
        def by_name():
            ctx.expect(all(_nodes(ctx, name, 'menu item') for name in ('Open put.gd', 'Quit put.gd')), 'the menu is on the screen')
            # put.gd was started for this check, so there is no earlier warning to clear.
            for name in ('Cancel upload', 'Local save failed', 'Destination error', 'Capture failed', 'Action failed'):
                ctx.expect(not _nodes(ctx, name, 'menu item'), 'the menu of an idle put.gd has no row: ' + name)
        _menu(ctx)
        open_menu(by_name)
        if not ctx.red:
            _dismiss_menu(ctx)
    width, height = ctx.target.capture_image(0).size
    ctx.click_drawn(width // 2, height // 2, 0, lambda image: True, button=None)      # a pointer on the icon can light it up
    ctx.shell('sleep 1')
    box, panel, image = _on_bar(ctx, glyphs)        # started anew it can have another place

    def plain():
        look, other = _look(ctx, box, 'idle'), tray_look.neighbours_colour(image, panel, box)
        ctx.note('icon colour %s, its neighbours %s' % (look.main_colour(), other))
        ctx.expect(look.share('plain') > .95, 'the icon has no status colour')
        ctx.expect(other and max(abs(a - b) for a, b in zip(look.main_colour(), other)) <= 64,
                   "the icon has the colour of the bar's other icons")

    def busy():
        ctx.fixture('tray-offline')
        ctx.wait(lambda: _look(ctx, box).share('plain') < .5, 'the icon shows the upload', timeout=10)
    in_turn.look(ctx, busy, plain, shows='the icon has no status colour', names=['tray.icon-idle'], kept=in_turn.SCREEN)
    _frame(ctx, 'after')
    in_turn.end(ctx)


def _earlier_banners_away(ctx):
    """Plasma keeps a notice of an error on the screen, just where the tray menu opens and a new banner comes up (2026-12-23: two of an
    earlier check on Debian, four on Aurora)."""
    ctx.clear_screen()
    if _plasma(ctx) and ctx.profile.get('compositor'):      # without it nothing lists the desktop's own windows
        ctx.wait(lambda: not any(w.get('notification') for w in ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']),
                 'the banners of earlier checks are gone', timeout=15)


def _hotkeys_drawn(ctx, menu, actions):
    """{action: what stands to the right of its row in the open MENU}, read off the screen."""
    _, lines = menu._lines()
    plain = lambda text: ''.join(text.lower().split())
    middle = lambda line: line['rect'][1] + line['rect'][3] / 2
    read = {}
    for action in actions:
        label = plain(LABELS[action])
        for row in lines:
            text = plain(row['text'])
            # "Capture region" is a row of its own beside "Capture region & edit".
            if text != label and not re.match(re.escape(label) + 'ctrl', text):
                continue
            beside = [line for line in lines if line is not row and line['rect'][0] > row['rect'][0] and abs(middle(line) - middle(row)) < row['rect'][3] / 2]
            read[action] = text[len(label):] + ''.join(plain(line['text']) for line in sorted(beside, key=lambda line: line['rect'][0]))
    return read


def _starts_with_chord(text, chord):
    """TEXT was read off the screen: l, i and 1 look alike there, and behind a row of the submenu comes the menu's own row."""
    alike = str.maketrans('i1|', 'lll')
    return text.lower().translate(alike).startswith(chord.lower().translate(alike))


@recipe('tray.menu-shortcut-suffix', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def shortcut_suffix(ctx):
    """The tray menu shows the hotkey of each action beside its row, on a desktop that draws them."""
    from .monitors import _tray
    words = 'each row shows the hotkey of its action'

    def hotkeys(chords):
        _patch(ctx, {'actions': {action: {'shortcut': chord} for action, chord in chords.items()}})
        bindings = lambda: ctx.call('ui.snapshot')['diagnostics'].get('shortcuts', {}).get('bindings', {})
        ctx.wait(lambda: all(bindings().get(action, {}).get('bound') and bindings()[action].get('requested') == chord for action, chord in chords.items()),
                 'the desktop has the new hotkeys', timeout=15, interval=.5)
    with _local(ctx, desktop_menu=True):
        def shown():
            _earlier_banners_away(ctx)
            with _tray(ctx) as menu:
                read = _hotkeys_drawn(ctx, menu, ('region', 'edit', 'record', 'clipboard'))
                _menu_frame(ctx, 'menu')
                # Plasma opens the submenu under a resting pointer; the click after that closed the whole menu on Debian (2026-12-23).
                menu.press('Other captures', opens=_plasma(ctx) or menu.told)
                read.update(_hotkeys_drawn(ctx, menu, ('window', 'desktop')))
                _menu_frame(ctx, 'submenu')
                for _ in range(2):      # the submenu, then the menu
                    ctx.target.key(['esc'])
                    time.sleep(.3)
            in_turn.found(ctx, beside_the_rows=read)
            if not any('ctrl' in text for text in read.values()):
                ctx.blocked('this desktop draws no hotkeys in the tray menu', 670)
            wrong = [action for action, chord in CHORDS.items() if not _starts_with_chord(read.get(action) or '', chord)]
            ctx.expect(not wrong, words)
        # Red: each action has another hotkey, and one that no action had before. With traded ones four rows had none
        # afterwards (Kubuntu, 2026-12-22 23:35Z).
        in_turn.look(ctx, lambda: hotkeys({action: 'Ctrl+Shift+F%d' % n for n, action in enumerate(CHORDS, 2)}), shown,
                     lambda: hotkeys(CHORDS), shows=words)
    in_turn.end(ctx)


BIG = 60 * 1024 * 1024       # above 64 MiB put.gd sends it in parts


def _received(ctx, server):
    """How many bytes of the upload the storage server has."""
    return int(_shell(ctx, 'python3 -c ' + shlex.quote(
        'import urllib.request;print(urllib.request.urlopen("http://127.0.0.1:%d/__received",timeout=5).read().decode())' % server['port'])))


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
    has = lambda: _received(ctx, server)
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
        box = _moved(ctx, box)
        got = has() / BIG
        look = _look(ctx, box, 'at-%d-percent' % (got * 100))
        level = look.filled()
        ctx.note('the server has %.0f%%, the icon is filled to %s; put.gd says %s' % (got * 100, level, json.dumps(
            [i.get('uploadProgress') for i in ctx.call('operation.inspect', {'id': ctx._tray_uploads[0]}).get('items', [])])))
        ctx.expect(level is not None and look.tinted() > .85, 'the icon is green below and blue above')
        ctx.expect(abs(level - got) <= .15, 'the green has climbed as far as the upload has got')
        levels.append(level)
        _frame(ctx, 'uploading-%d' % (share * 100))
    ctx.expect(levels[1] > levels[0], 'the green climbs')
    ctx.call('operation.cancel', {'id': ctx._tray_uploads[0]})
    box = _moved(ctx, box)
    ctx.wait(lambda: _look(ctx, box).share('plain') > .95, 'the icon is plain again after the upload', timeout=15)
    _look(ctx, box, 'after')
    _frame(ctx, 'after')


@recipe('tray.menu-upload-status', desktop_drawn=True, timeout=300, red=_uploads_over)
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
        try:
            _row_read(ctx, 'Uploading 1 file*')
        except Stopped:
            raise
        except RecipeFailed:
            # NixOS, eight times (2026-12-23): "Cancel upload" was read and this row was not, and no picture showed the menu.
            with beside_the_failure(ctx, 'what the open menu showed', seconds=15):
                ctx.frame('menu-without-row')
                if _profile(ctx).get('menu', {}).get('names_can_be_old'):
                    # NixOS: AT-SPI finds the rows, so there is no _tray_drawn. These are the words that _row_read compares.
                    said = [said for _, said in _rows_said(ctx)]
                elif drawn := getattr(ctx, '_tray_drawn', None):
                    said = [line['text'] for line in drawn._lines()[1]]
                else:
                    said = None
                if said is not None:
                    ctx.note('the open menu reads: ' + (' | '.join(said)[:400] or 'no rows'))
            raise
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


WATCH_SECONDS = 14
WATCH_WORDS = '''import subprocess,sys,time
folder,item=sys.argv[1],sys.argv[2:4]
end=time.time()+float(sys.argv[4])
with open(folder+'/words.log','w') as log:
    while time.time()<end:
        begun=time.time()
        says=subprocess.run(['busctl','--user','get-property',*item,'org.kde.StatusNotifierItem','ToolTip'],stdout=subprocess.PIPE,universal_newlines=True).stdout
        log.write('%.3f %.3f %d\\n'%(begun,time.time(),'"Upload complete"' in says));log.flush()
        time.sleep(.02)
'''


def _green(picture):
    return sum(count for count, (r, g, b) in picture.getcolors(1 << 24) if g > 110 and g > r + 35 and g > b + 20)


def _looks(pictures, words, unsure):
    """[(when, green, said)] for each of the PICTURES (begun, done, green), dated by the desktop's clock give or take UNSURE.

    WORDS are the readings (begun, done, said) of what put.gd says. A picture counts only if all readings from before it was begun until
    after it was done say the same.
    """
    looks = []
    for begun, done, green in pictures:
        begun, done = begun - unsure, done + unsure
        near = [said for start, end, said in words if end >= begun and start <= done]
        before = [said for start, end, said in words if end < begun][-1:]
        after = [said for start, end, said in words if start > done][:1]
        around = {*before, *near, *after}
        if before and after and len(around) == 1:
            looks.append(((begun + done) / 2, green, around.pop()))
    return looks


def _watched_from_outside(ctx, box, item, folder, finish):
    """What put.gd says is read on the desktop, and the icon is looked at in pictures of the whole screen, where no program may take them itself."""
    screen = (ctx.profile.get('screens') or [{}])[0]
    x, y, w, h = box

    def picture():
        begun, image = time.time(), ctx.target.capture_image(0).convert('RGB')
        by = 1 if ctx.profile.get('session') == 'x11' else image.width / screen.get('width', image.width)
        left, top = (x - screen.get('x', 0)) * by, (y - screen.get('y', 0)) * by
        # Plasma's clipboard icon comes up beside put.gd's when the link is copied, and pushes it one place on (Debian, 2026-12-23).
        reach = (2 * w + 8) * by if _plasma(ctx) else 0
        icon = image.crop(tuple(map(round, (left - reach, top, left + w * by + reach, top + h * by))))
        # The bar around it as well, for a person who wants to know why no green was found.
        around.append((begun, image.crop(tuple(map(round, (left - 60 * by, top, left + (w + 60) * by, top + h * by))))))
        return begun, time.time(), _green(icon) > 12
    around = []
    clocks = []
    for _ in range(5):
        begun, there = time.time(), float(_shell(ctx, 'date +%s.%N'))
        clocks.append((time.time() - begun, there - (begun + time.time()) / 2))
    took, ahead = min(clocks)
    _shell(ctx, 'nohup python3 -c %s %s %s %s %s >/dev/null 2>&1 &' % tuple(map(shlex.quote, (
        WATCH_WORDS, folder, item['owner'], item['path'], str(WATCH_SECONDS + 4)))))
    ctx.shell('sleep 1')
    finish()
    pictures, end = [], time.time() + WATCH_SECONDS
    while time.time() < end:
        pictures.append(picture())
    time.sleep(3)
    words = [line.split() for line in _shell(ctx, 'cat -- ' + shlex.quote(folder + '/words.log')).splitlines()]
    looks = _looks([(begun + ahead, done + ahead, green) for begun, done, green in pictures],
                   [(float(begun), float(done), said == '1') for begun, done, said in words], took / 2)
    ctx.note('%d pictures of the screen, %d with one answer of put.gd around them; the clocks agree to %.0f ms' % (len(pictures), len(looks), took * 500))
    said = [at for at, _, done in looks if done]
    if said and not any(green for _, green, done in looks if done):
        from .monitors import _save
        shown = [bar for at, bar in around if said[0] - 1 <= at + ahead <= said[-1] + 1]
        sheet = image_modules()[0].new('RGB', (shown[0].width, sum(bar.height + 2 for bar in shown)))
        for row, bar in enumerate(shown):
            sheet.paste(bar, (0, row * (bar.height + 2)))
        _save(ctx, 'the-icon-from-a-second-before-to-a-second-after', sheet)
    return looks


@recipe('tray.icon-complete', desktop_drawn=True, timeout=240, red=_uploads_over)
def icon_complete(ctx):
    """While put.gd says "Upload complete" its icon is green; a moment later it is plain again."""
    if ctx.shell('command -v busctl')['returncode']:
        ctx.blocked('Needs busctl to read what put.gd says many times a second')
    # GNOME and KDE let no program take a picture of the screen without asking, and on X11 there is no grim.
    outside = ctx.profile.get('session') != 'wayland' or any(name in ctx.desktop for name in ('gnome', 'kde')) or ctx.shell('command -v grim')['returncode']
    upload = ctx.fixture('tray-offline')
    ctx.view('ui.show', {'view': 'settings'})
    rect = _icon(ctx)['rect']
    x, y, w, h = (rect[k] for k in ('x', 'y', 'width', 'height')) if isinstance(rect, dict) else rect
    item, = ctx.tray()
    folder = ctx.target.root + '/files/icon'
    _shell(ctx, 'mkdir -p -m 700 -- ' + shlex.quote(folder))
    ctx._tray_uploads = [upload.operation_id]

    def finish():
        ctx.break_here()
        ctx.fixture('loopback-s3').control()
    if outside:
        looks = _watched_from_outside(ctx, (x, y, w, h), item, folder, finish)
        done = _settled(ctx, {'id': upload.operation_id})
    else:
        _shell(ctx, 'nohup python3 -c %s %s %s %s %s >/dev/null 2>&1 &' % tuple(map(shlex.quote, (
            WATCH_ICON, '%d,%d %dx%d' % (x, y, w, h), folder, item['owner'], item['path']))))
        ctx.shell('sleep 1.5')
        finish()
        done = _settled(ctx, {'id': upload.operation_id})
        ctx.shell('sleep 14')
        rows = [line.split() for line in _shell(ctx, 'cat -- ' + shlex.quote(folder + '/icon.log')).splitlines()]
        looks = [(float(at), int(green) > 12, said == '1') for at, green, said in rows]
    if not looks:
        ctx.blocked('no picture of the icon could be matched with what put.gd said')
    over = [(at, green) for at, green, said in looks if said]
    ctx.note('%d looks at the icon; "Upload complete" in %d, green in %d of them, for %.2f s; at the end %s'
             % (len(looks), len(over), sum(green for _, green in over), over[-1][0] - over[0][0] if over else 0, looks[-1][1:]))
    if outside and 0 < len(over) < 3:
        ctx.blocked('the screen could be looked at only %d times while put.gd said it' % len(over))
    ctx.expect(len(over) > (2 if outside else 5) and sum(green for _, green in over) >= .8 * len(over),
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
    _banners_on(ctx)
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


CLICK = 'Click to open in browser.'
# Ubuntu has no curl.
ASKED = "python3 -c 'import sys, urllib.request; print(urllib.request.urlopen(sys.argv[1], timeout=5).read().decode())' %s\n"


@recipe('notification.upload-complete', desktop_drawn=True, timeout=480, red=in_turn.red)
@in_turn.check
def upload_complete(ctx):
    """The banner for one file, for three and for an album: its words on the screen, and the click after which a browser fetches the link that was copied.

    Three files have three links, so their banner offers no click.
    """
    _ready(ctx)
    _banners_on(ctx)
    _browser_closed_after(ctx)
    from tools.lab.surface_driver.recipes import albums
    albums.tested(ctx, ctx.fixture('loopback-s3'))      # put.gd shares an album only where its test has passed
    server, folder, seen_before = ctx.fixture('loopback-s3'), ctx.target.root + '/files/', set()
    shown, image = 'the words of the banner are on the screen', ctx.fixture('image').path

    def asked(links):
        """How often anyone asked the server for one of these."""
        wanted = {unquote(urlsplit(link).path).lstrip('/') for link in links}
        events = json.loads(_shell(ctx, ASKED % shlex.quote(server.endpoint + '/__events')))
        return sum(event['method'] == 'GET' and event['object'] in wanted for event in events)

    pair = []

    def album():
        pair[:] = pair or [{'historyId': row['id']} for row in ctx.call('history.list', {'limit': 10})['records'][:2]]
        ctx.call('page.share', {'items': pair, 'title': 'Synthetic album', 'profileId': server.profile_id})

    def banner(begins, frame, ends=('copied to clipboard.', CLICK), title='Upload complete', send=lambda: ctx.call('upload.files', {'paths': [image], 'profileId': server.profile_id})):
        notice, place = [], []

        def comes():
            try:    # as long as an upload may take: three files or an album are not up in ten seconds on every guest
                notice[:] = [_notice(ctx, title, body=begins, exclude=seen_before, timeout=30)]
            except RecipeFailed:
                in_turn.found(ctx, banner_of=frame, no_banner_after='30 s', titles_since=[n.get('summary') for n in ctx.notifications() if n['id'] not in seen_before], the_newest_operations=[o.get('state') for o in _recent(ctx)][:3])
                raise
            seen_before.update(n['id'] for n in ctx.notifications())
            ctx.expect(notice[0]['body'].startswith(begins) and all(words in notice[0]['body'] for words in ends), 'the banner begins with: ' + begins)

        def drawn():
            missing = None
            if _plasma(ctx) and not _aurora(ctx):    # reading its words and asking the server took all of its ten seconds (Debian and Aurora, 2026-12-23)
                _pointer_on_banner(ctx, notice[0])
            try:
                if _aurora(ctx):
                    place[:] = _seen_as_it_came(ctx, notice[0])
                else:
                    _drawn_notice(ctx, notice[0])
                    _words_drawn(ctx, begins, *ends)
            except RecipeFailed as error:
                missing = str(error)
            in_turn.found(ctx, banner_of=frame, the_card=_how_long(ctx, notice[0]), on_the_screen=missing or ('as much as this desktop shows of a message' if _cut_short(ctx) else 'all of it'))
            ctx.expect(not missing, shown + ('; ' + missing if missing else ''))

        def another():
            if not _cut_short(ctx):
                _next_banner_can_come(ctx, notice[0])
            send()
            comes()
        comes()
        if _aurora(ctx) and _age(ctx, notice[0]) > 3:      # the pictures begin when the banner does
            ctx.clear_screen()      # the older one has the same title
            another()
        if frame == 'one':
            # Red: the desktop never shows it, as in its do-not-disturb mode.
            in_turn.look(ctx, lambda: _banners_gone(ctx), drawn, another, shows=shown)
        else:
            drawn()
        _frame(ctx, frame)
        links = (ctx.clipboard_text() or '').split()
        ctx.expect(links and all(link.startswith('http') for link in links), 'the links are on the clipboard')
        if ends[-1] != CLICK:
            _next_banner_can_come(ctx, notice[0])
            return
        clicked, opens = [], 'after a click on the banner of ' + frame + ' a browser fetches what the copied link leads to'

        def fresh():
            """Omarchy and NixOS show a banner for ten seconds, and reading it took most of them: the click gets a banner of its own, with a link of its own.
            On NixOS it was gone when the click came (#3403), and on Mint too (2026-12-23). Aurora's guest reads slower still (#3161)."""
            if _soon_gone(ctx) or _aurora(ctx):
                ctx.clear_screen()
                another()
                links[:] = ctx.clipboard_text().split()
        fresh()
        before = asked(links)

        def click():
            if (_soon_gone(ctx) or _aurora(ctx)) and ctx.red:     # the red run waited before this click
                fresh()
            clicked.append(True)
            if _aurora(ctx):
                # The one before lay at the same place. Under the pointer Plasma leaves it there while its words are read once more.
                _slid_in(ctx, notice[0])
                x, y, w, h = place
                ctx.click_drawn(x + w / 2, y - 1.7 * h, 0, lambda image: True, button=None)
                _card_clicked(ctx, notice[0], 'Plasma')
            else:
                _action(ctx, notice[0], 'default')

        def fetched():
            try:
                ctx.wait(lambda: asked(links) > before, opens, timeout=45 if clicked else 4)
            finally:
                in_turn.found(ctx, banner_of=frame, links_copied=len(links), times_the_server_was_asked_for_them=asked(links) - before)
        with _other_windows(ctx):
            in_turn.act(ctx, click, fetched, shows=opens)
            _host_opened(ctx, 'notification-link', notice[0].get('at', 0))
        _pointer_away(ctx)      # GNOME kept the banner that came up under the pointer, and the album's never came (Ubuntu and Fedora)
    # Where nobody chose a browser, the link opens in the first program that says it takes http, and on two of the real desktops that is no
    # browser (2026-12-23). On Hyprland the window of the desktop's own browser is looked for and closed (_other_windows).
    hyprland = (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl'
    with nullcontext() if hyprland else default_browser(ctx, 'firefox', on_click=True):
        first = ctx.fixture('upload')       # last: its banner is there for a few seconds only
        ctx.expect(first.state['state'] == 'completed', 'loopback publication completed')
        banner('Uploaded.', 'one')
        names = [folder + 'n%d.png' % i for i in range(3)]
        _shell(ctx, 'mkdir -p -m 700 -- %s && for f in %s; do cp -- %s "$f"; done' % (
            shlex.quote(folder), ' '.join(map(shlex.quote, names)), shlex.quote(image)))
        three = lambda: ctx.call('upload.files', {'paths': names, 'profileId': server.profile_id})
        three()
        banner('3 files uploaded.', 'three', ends=('3 links copied to clipboard.',), send=three)
        album()
        banner('Album uploaded.', 'album', title='Album link copied', send=album)
    in_turn.end(ctx)


def banner_opens_browser(ctx, names):
    """A click on the Mako banner shows the uploaded picture in the desktop's own browser."""
    _ready(ctx)
    notice, clicked = _notice(ctx, 'Upload complete'), []

    def click():
        clicked.append(True)
        _action(ctx, notice, 'default')
    with _other_windows(ctx) as opened:
        def picture():
            browser = next(iter(opened()), None)
            if not browser:
                return False
            (x, y), (w, h) = browser['at'], browser['size']
            page = ctx.target.capture_image(0).convert('RGB').crop((x, y + 90, x + w, y + h))
            counts = page.getcolors(1 << 24)
            return all(sum(n for n, c in counts if max(abs(a - b) for a, b in zip(c, wanted)) <= seen.NEAR) >= 5000
                       for wanted in lab.FIXTURE_RGB)
        # Red: it is looked for before the click.
        in_turn.act(ctx, click, lambda: ctx.wait(picture, 'the browser shows the uploaded picture', timeout=50 if clicked else 5),
                    shows='the browser shows the uploaded picture', names=names, kept=in_turn.SCREEN)


@recipe('notification.link-copy-result', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def banner_link_copied(ctx):
    """The banner of one upload is on the screen and says that the link is on the clipboard, and it is."""
    _ready(ctx)
    _banners_on(ctx)
    upload, server, image = ctx.fixture('upload'), ctx.fixture('loopback-s3'), ctx.fixture('image').path
    says, seen_before, now = 'Link copied to clipboard.', set(), {'link': upload.link}

    def comes():
        now['notice'] = _notice(ctx, 'Upload complete', exclude=seen_before)
        seen_before.update(n['id'] for n in ctx.notifications())

    def files(*paths):
        sent = ctx.call('upload.files', {'paths': list(paths), 'profileId': server.profile_id})
        done = _settled(ctx, {'id': sent.get('operationId') or sent['id']})
        ctx.expect(done['state'] == 'completed', 'the upload is complete')
        comes()
        return next(row for row in ctx.call('history.list', {'limit': 10})['records'] if row.get('operationId') == done['id'])['receipt']['directUrl']

    def one():
        now['link'] = files(image)

    def two():
        """put.gd's own banner with another sentence: 2 links copied to clipboard."""
        second = ctx.target.root + '/files/second.png'
        _shell(ctx, 'mkdir -p -m 700 -- %s && cp -- %s %s' % tuple(map(shlex.quote, (ctx.target.root + '/files', image, second))))
        files(image, second)

    def told():
        body = now['notice'].get('body', '')
        in_turn.found(ctx, the_banner_says=body)
        ctx.expect(says in body, 'the banner says the link was copied')

    def drawn():
        missing = None
        try:
            _drawn_notice(ctx, now['notice'])
            _words_drawn(ctx, says)
        except RecipeFailed as error:
            missing = str(error)
        in_turn.found(ctx, on_the_screen=missing or 'the banner')
        ctx.expect(not missing, 'the banner is on the screen' + ('; ' + missing if missing else ''))

    def copied():
        right = (ctx.clipboard_text() or '').strip() == now['link']
        in_turn.found(ctx, on_the_clipboard='the link of this upload' if right else 'something else')
        ctx.expect(right, 'the clipboard has the link of this upload')
    comes()
    # Red, one after the other: the desktop never shows the banner, it is the banner of two files, and something else is on the clipboard.
    in_turn.look(ctx, lambda: _banners_gone(ctx), drawn, one, shows='the banner is on the screen')
    _frame(ctx, 'after')
    in_turn.look(ctx, two, told, one, shows='the banner says the link was copied')
    in_turn.look(ctx, lambda: _clipboard(ctx), copied, one, shows='the clipboard has the link of this upload')
    in_turn.end(ctx)


def _how_long(ctx, notice):
    """How long put.gd asked the desktop to show this notice, and when and by whom it was closed."""
    row = next((n for n in ctx.notifications() if n.get('id') == notice['id'] and n.get('at') == notice.get('at')), notice)
    closed = row.get('closed')
    by = {1: 'its time was up', 2: 'somebody closed it', 3: 'a program closed it, not put.gd', 'replaced': 'another notice took its number'}
    putgd = {3: 'put.gd closed it', 'replaced': 'put.gd replaced it'}
    return 'put.gd asked for %s ms; %s' % (row.get('timeout'), 'not closed so far' if not closed else 'closed after %.1f s: %s' % (
        closed['at'] - row['at'], (putgd if closed.get('by') == 'put.gd' else by).get(closed['reason'], closed['reason'])))


def _cut_short(ctx):
    """Omarchy's cards show two lines of a message and end it with "…": the last sentence of a long one is never on the screen."""
    return ctx.profile.get('notification_server') == 'quickshell'


def _quiet_under_a_full_screen(ctx):
    """Plasma holds banners back while a full-screen window has the focus. Omarchy never shows one that came while a full-screen window
    was on the monitor (quietReason in its shell/plugins/notifications/Delivery.js, read 2026-12-23); a maximized window doesn't count."""
    return _plasma(ctx) or _cut_short(ctx)


def _aurora(ctx):
    return getattr(ctx, 'desktop', None) == 'aurora-kde-wayland'


def _age(ctx, notice):
    """How many seconds ago this notice came. Its time is the guest's own, and so is this clock."""
    return float(_shell(ctx, 'date +%s.%N')) - notice['at']


def _slid_in(ctx, notice, seconds=2):
    """Wait until this banner of Plasma's has slid to its place: it moves for a moment after it came."""
    time.sleep(min(seconds, max(0, seconds - _age(ctx, notice))))


def _seen_as_it_came(ctx, notice):
    """Where the title of this banner of Plasma's lies. The pictures are taken first, while it is there, and read afterwards.

    In Aurora's guest the banner was read while it was on the screen, and its ten seconds were over before the first reading was
    done; the first picture that was kept came 36 seconds after it (2026-12-23, #3161)."""
    summary, pictures, began = ' '.join(notice['summary'].split()), [], time.monotonic()
    while not pictures or len(pictures) < 6 and time.monotonic() - began < 6:
        pictures.append((time.monotonic() - began, ctx.target.capture_image(0).convert('RGB')))
        time.sleep(.7)
    for _, image in reversed(pictures):     # it slides in: the last ones have it at its place
        left, top = image.width - 500, image.height // 2
        corner = image.crop((left, top, image.width, image.height))
        for how in {}, {'layout': 11}, {'layout': 11, 'uneven': True}:      # as before a click, see _click_title
            if found := _place_of(_ocr(ctx, corner, **how), summary, alone=True):
                in_turn.picture(ctx, 'banner', corner)
                return [found[0] + left, found[1] + top, *found[2:]]
    for after, image in pictures:
        in_turn.picture(ctx, 'screen-%d-ms-after-the-first-look' % (after * 1000), image)
    with beside_the_failure(ctx, 'how long after the banner the first picture was taken'):
        in_turn.found(ctx, not_on_the_screen=summary, first_picture_after_the_banner_was_sent_s=round(_age(ctx, notice) - (time.monotonic() - began), 1))
    raise RecipeFailed('drawn shell popup: ' + summary)


def _soon_gone(ctx):
    """Mako and Omarchy close put.gd's banner after the ten seconds it asked for, also while the pointer rests on it.
    Cinnamon puts it away in its panel after a few seconds, and doesn't call it closed."""
    return ctx.profile.get('notification_server') in ('mako', 'quickshell', 'cinnamon')


def _words_drawn(ctx, *sentences):
    """The banner's sentences, read on the screen where the desktop puts its banners; elsewhere its title is all that was read."""
    area = ctx.profile.get('notifications', {}).get('ocr_area')
    if area:
        if _cut_short(ctx) and len(sentences) > 2:
            sentences = sentences[:-1]
        missing = list(sentences)
        title, read = [ctx.__dict__.pop('_banner_read', None)], []

        def all_read():
            # One picture for all of them, first the one that showed the title: the card is there for some seconds only, and each reading takes one or two.
            first = title.pop() if title and title[0] else (_ocr_area(ctx, area, missing), ctx._area_read)
            if not read:
                in_turn.picture(ctx, 'banner', first[1])
            read.append(first[0])
            missing[:] = [words for words in missing if ' '.join(words.split()) not in read[-1]]
            return not missing
        try:
            ctx.wait(all_read, 'read on the screen: ' + ' '.join(sentences), timeout=5)
        except RecipeFailed:
            ctx.note('not read on the screen: ' + ' | '.join(missing) + '; what was read there, one picture after the other: ' + json.dumps(read))
            raise


def _ocr_notice(ctx, notice, area):
    """The banner's summary read from the screen's notification area (head 0), for a shell whose
    notification cards export nothing to AT-SPI (Omarchy's quickshell)."""
    text = _ocr_area(ctx, area, [notice['summary']])
    ctx._banner_read = text, ctx._area_read
    return ' '.join(notice['summary'].split()) in text


def _ocr_area(ctx, area, wanted=()):
    """What stands in the screen's notification area (head 0), as one line."""
    import base64
    import io

    def words(image):
        stream = io.BytesIO()
        image.resize((image.width * 2, image.height * 2)).save(stream, format='PNG')
        read = ctx.shell('printf %s ' + shlex.quote(base64.b64encode(stream.getvalue()).decode())
                         + ' | base64 -d | tesseract stdin - --psm 6 2>/dev/null')
        if read['returncode']:
            ctx.blocked('tesseract could not read the notification area')
        return ' '.join(read['stdout'].split())
    image = ctx.target.capture_image(0).convert('RGB')
    width, height = image.size
    w = int(area['width']) if area['width'] > 1 else int(width * area['width'])
    h = int(area['height']) if area['height'] > 1 else int(height * area['height'])
    x = width - w if area.get('anchor', 'top-right').endswith('right') else 0
    y = height - h if area.get('anchor', 'top-right').startswith('bottom') else 0
    ctx._area_read = image.crop((x, y, x + w, y + h))
    text = words(ctx._area_read)
    if (ctx.profile.get('notification_server') == 'mako' and not ctx.recipe.name.startswith('outcomes')
            and any(' '.join(said.split()) not in text for said in wanted)):
        # The lines of NixOS's wallpaper below a banner cost the reader the whole banner (2026-12-22): the same picture again, without them and without the bar.
        text += ' ' + words(ctx._area_read.crop((0, 31, w, 200)))
    return text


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
    picture = shlex.quote(base64.b64encode(stream.getvalue()).decode())
    # On Debian's wallpaper the banner is read only where light and dark are told place by place, as before a click (_click_title, 2026-12-23).
    for how in ('6', '11', '11 -c thresholding_method=1') if _plasma(ctx) else ('6',):
        read = ctx.shell('printf %s ' + picture + ' | base64 -d | tesseract stdin - --psm ' + how + ' 2>/dev/null')
        # Scattered words may come from anywhere in the corner: there one line has to say it all.
        said = [read['stdout']] if how == '6' else read['stdout'].splitlines()
        if not read['returncode'] and any(wanted in ' '.join(text.split()) for text in said):
            return True
    return False


def _drawn_notice(ctx, notice, *, by_body=False):
    tier1 = ctx.recipe.name.startswith('outcomes')   # what Tier 1 does before it reads Mako's banner stays as it was
    if not tier1:
        _older_banners_away(ctx, notice)
    if ctx.recipe.red is _banners_gone:
        ctx.break_here()
    area = ctx.profile.get('notifications', {}).get('ocr_area')
    if area and not by_body:
        if ctx.profile.get('notification_server') in ('mako', 'quickshell') and not tier1:
            # A pointer left on the tray icon opens its tooltip, which is drawn over the banner. One left where the last
            # card was clicked lies over the title of the next.
            width, height = ctx.target.capture_image(0).size
            ctx.click_drawn(width // 2, height - 40, 0, lambda image: True, button=None)
        ctx.wait(lambda: _ocr_notice(ctx, notice, area), 'drawn shell popup (read on screen): ' + notice['summary'],
                 timeout=ctx.profile.get('notifications', {}).get('draw_seconds', 3))
        return
    policy = ctx.profile.get('notifications', {}).get('accessible')
    if not policy:
        ctx.blocked('Notification profile has no shell ownership selector', 670)
    gnome, places, began = str(policy.get('application', '')).startswith('gnome-shell'), [], time.monotonic()

    def drawn():
        if gnome and not tier1:
            # Its banners come one after the other at the top. If this one never does, the pictures say what was there meanwhile (#3342).
            screen = ctx.target.capture_image(0)
            place = screen.crop((screen.width // 3, 0, screen.width * 2 // 3, 160)).convert('RGB')
            if not places or place.tobytes() != places[-1][1].tobytes():
                places.append((time.monotonic() - began, place))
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
        if not tier1 and str(policy.get('application', '')).startswith('plasmashell'):
            # Plasma shows it for five seconds, and on a slow guest one look at the screen readers' tree takes as long. Debian's tells
            # them nothing at all. So its words in the corner of the screen come first.
            width, height = ctx.target.capture_image(0).size
            if _ocr_frame(ctx, notice, (width - 480, height // 2, 480, height // 2), by_body):
                return True
        for field in ('text', 'name') if by_body else ('name',):
            nodes = ctx.accessible({**policy, field: name, 'visible': True, 'showing': True})
            if any(on_screen(n) for n in nodes):
                return True
        return False
    # On a slow guest one look at the screen readers' tree takes longer than three seconds.
    try:
        ctx.wait(drawn, 'drawn shell popup: ' + notice['summary'],
                 timeout=ctx.profile.get('notifications', {}).get('draw_seconds', 3) + (0 if tier1 else 5))
    except Stopped:
        raise
    except RecipeFailed:
        if not tier1:       # a desktop may still show another one, or keep this one back
            with beside_the_failure(ctx, 'what was sent to the desktop'):
                in_turn.found(ctx, not_on_the_screen=notice['summary'], sent_to_the_desktop=[
                    {key: n.get(key) for key in ('id', 'replaces_id', 'summary', 'at', 'timeout', 'closed')} for n in ctx.notifications()])
            with beside_the_failure(ctx, 'what the top of the screen showed'):
                for after, place in places[-10:]:
                    in_turn.picture(ctx, 'top-after-%d-ms' % (after * 1000), place)
        raise


WAITS_FOR_REVIEW = 'Your recording is waiting for review.'


def kept_back(ctx):
    """The issue when the review window stays where it is although a click asked for it."""
    # As it comes, Hyprland gives no window the keyboard because a program asks for it. Omarchy turns that on.
    if ctx.desktop == 'nixos-hyprland-wayland':
        return 3550
    # 26.1222.9898 and older don't hand the click's permission on to the review window.
    return None if ctx.profile.get('session') == 'x11' else 3156


def _kept_behind(ctx, press):
    """The hotkey is PRESSed. put.gd's message that the desktop keeps the review window behind the one in use, or None.

    put.gd asks for the window and looks a second later whether it has the keyboard. Many Wayland desktops let a window come
    forward only after a click, so there put.gd says that the recording waits, and its Show brings the window (#3156, #3193).
    """
    known = [(n['id'], n['at']) for n in ctx.notifications()]
    press()
    until = time.monotonic() + 4
    while time.monotonic() < until:
        for n in ctx.notifications():
            if n.get('body') == WAITS_FOR_REVIEW and n.get('summary') and n.get('id') and (n['id'], n['at']) not in known and not n.get('closed'):
                return n
        time.sleep(.25)
    return None


def _gnome_shell(ctx):
    policy = ctx.profile.get('notifications', {}).get('accessible') or {}
    return str(policy.get('application', '')).startswith('gnome-shell')


def _shown_by_the_message(ctx, notice, press):
    """The person's way when the window stays behind: the message is on the screen, and its Show is clicked."""
    def has_show(notice):
        ctx.expect(notice.get('actions', [])[:2] == ['show-recording', 'Show'], 'the message about the waiting recording has the button Show')
    has_show(notice)
    if _gnome_shell(ctx):
        policy = ctx.profile['notifications']['accessible']
        # GNOME has a banner of its own for the first press, "... is ready", and puts put.gd's straight in its list. From the second press on it shows put.gd's.
        # It lets a banner go only when somebody was active since it came up.
        _pointer_away(ctx)
        ctx.wait(lambda: not ctx.accessible({**policy, 'name': '*is ready*', 'visible': True, 'showing': True}), "GNOME's own banner leaves the screen", timeout=20)
        notice = _kept_behind(ctx, press)
        ctx.expect(notice is not None, 'the next press says again that the recording waits')
        has_show(notice)
    ctx.note('the desktop keeps the review window behind, and put.gd says that the recording waits')
    _drawn_notice(ctx, notice)
    _frame(ctx, 'recording-waits')
    _action(ctx, notice, 'show-recording')


def _record_toggle(ctx):
    active = ctx.fixture('tray-active-recording')
    if (ctx.profile.get('compositor') or {}).get('kind') == 'toplevel-pixels':
        active.freeze()     # Budgie: a window is found by its pixels, and too many of these change from one look to the next (#3418)
        time.sleep(.5)
    try:
        ctx.focus('trayFixture', raise_window=True)
    except DriverFailed as error:
        # On KDE the recording's own controls keep the keyboard; the hotkey is the desktop's, so it is pressed there.
        if not str(error).startswith("input target 'trayFixture' is obscured by 'putgd-record'"):
            raise
        ctx.focus('bar', raise_window=False)
    ctx.keys(CHORDS['record'])
    ctx.wait(lambda: active.inspect().get('state') == 'reviewing', 'record shortcut stops the same recording', timeout=40)
    # put.gd says reviewing a moment before its window is there. One that only opens now would come to the front without the hotkey.
    ctx.wait(lambda: ctx.windows({'title': ctx.profile['window_titles']['review']}), 'the review window is open', timeout=20)
    previous = {o['id'] for o in _recent(ctx)}
    other = ctx.fixture('settings-focus-loss')
    from tools.lab.surface_driver.recipes import outcomes
    outcomes._show_banners(ctx, ctx._fixture_manager.scope)
    if _gnome_shell(ctx):
        # GNOME shows no banner while a full-screen window is on the monitor, also one that others cover (Ubuntu, 2026-12-23). The recording is over.
        active.small()
        time.sleep(1)
    other.focus()
    press = lambda: ctx.keys(CHORDS['record'])
    # Before the first look at the window: put.gd's message stays only for a few seconds.
    notice = _kept_behind(ctx, press)
    if notice:
        _shown_by_the_message(ctx, notice, press)

    # Validate activation without raising the review window ourselves; the desktop may take a moment to bring it forward.
    def in_front():
        try:
            ctx.focus('review', looks_only=True)
        except (DriverFailed, RecipeBlocked) as error:
            # On X11 put.gd takes the window off the screen for a moment to bring it to the front (Mint, 2026-12-23).
            if not (str(error).startswith("input target 'review' is obscured by ") or
                    ctx.profile.get('session') == 'x11' and 'live window match is missing or ambiguous (0 matches)' in str(error)):
                raise
            ctx.note('not yet: ' + str(error)[:200])
            return False
        return True

    ctx.wait(in_front, 'Show brings the review window to the front' if notice else 'the hotkey brings the review window to the front', timeout=8,
             known=lambda: kept_back(ctx) if notice else None)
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
    box = _moved(ctx, box)      # Plasma shows an icon of its own while the screen is recorded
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
    box = _moved(ctx, box)
    ctx.wait(lambda: _look(ctx, box).share('plain') > .95, 'the icon is plain again after the recording', timeout=10)
    _look(ctx, box, 'after')
    _frame(ctx, 'after')


def _cancel_window(ctx):
    """The window that asks. Mint's Qt tells it as an alert, not as a dialog, so there it goes by its title."""
    return 'historyCancelAllConfirmation' if ctx.profile.get('at_spi', {}).get('object_names') is False else 'confirm'


def _cancel_all(ctx):
    """The button that cancels them all has their number on it, and Mint's Qt gives it no id."""
    nodes = ctx.accessible({'pid': ctx.geometry(_cancel_window(ctx))['pid'], 'visible': True, 'showing': True})
    return 'historyConfirmCancelAll' if any(n['objectName'] for n in nodes) else 'text-glob:Cancel * uploads'


@recipe('tray.menu-cancel-upload', desktop_drawn=True, timeout=420, red=in_turn.red)
@in_turn.check
def cancel_uploads(ctx):
    """One upload is cancelled at once from the menu; for two, Cancel all uploads… asks first and then cancels both."""
    one = ctx.fixture('tray-offline').operation_id
    _begin(ctx, show_ui=False)
    def over(words, *operations):
        def seen_over():
            states = lambda: [_recent_state(ctx, operation) for operation in operations]
            try:
                ctx.wait(lambda: set(states()) == {'cancelled'}, words, timeout=4 if getattr(ctx, 'broken', False) else 75)
            finally:
                in_turn.found(ctx, uploads=len(operations), they_are=states())
        return seen_over

    def press_one():
        _menu(ctx)
        _menu_frame(ctx, 'one')
        _press(ctx, 'trayCancelUpload', 'menu item')
    ctx.expect(_recent_state(ctx, one) not in TERMINAL, 'the upload is active')
    in_turn.act(ctx, press_one, over('the upload was cancelled', one), shows='the upload was cancelled')
    active = ctx.fixture('tray-two-uploads')
    expected = set(active.operation_ids)
    ctx.expect(len(expected) == 2 and all(o['state'] not in TERMINAL for o in active.inspect()), 'two independent uploads are active')
    _menu(ctx)
    _press(ctx, 'Cancel all uploads…', 'menu item')

    def asked():
        try:
            state = ctx.call('ui.history', {'action': 'inspect'})
        except DriverFailed as error:
            if not str(error).endswith(': ui_view_closed'):
                raise
            return None     # the question opens put.gd's window first, if it isn't open yet
        return state if state.get('cancelAllConfirmation', {}).get('open') else None
    state = ctx.wait(asked, 'native cancel-all confirmation')
    ctx.expect(set(state['cancelAllConfirmation']['operationIds']) == expected, 'confirmation identifies exactly the two owned uploads')
    _frame(ctx, 'confirmation')

    def confirm():
        _focus(ctx, _cancel_window(ctx))
        ctx.click(_cancel_all(ctx), window=_cancel_window(ctx))
    in_turn.act(ctx, confirm, over('both confirmed uploads cancelled', *expected), shows='both confirmed uploads cancelled')
    _frame(ctx, 'cancelled')
    in_turn.end(ctx)


def _opens_updates(ctx, version):
    """The menu names VERSION. A click on that row takes the window from History to the settings with the updates."""
    ctx._tray_target = 'settings'
    ctx.view('ui.show', {'view': 'history'})
    _page(ctx, 'History')
    _menu(ctx)
    _menu_frame(ctx, 'before')
    _press(ctx, 'Update: ' + version, 'menu item')
    _page(ctx, 'Settings')
    ctx.break_here()
    _page(ctx, 'Settings')
    ctx.wait(lambda: ctx.call('ui.viewState').get('settings', {}).get('section') == 'General', 'the row opens the page with the updates')
    _frame(ctx, 'after')


@recipe('tray.menu-update-available', desktop_drawn=True, timeout=240, red=_somewhere_else)
def update_available(ctx):
    ctx.fixture('tray-update-available')
    _begin(ctx, show_ui=False)
    _opens_updates(ctx, ctx.call('update.status')['result']['latest'])


def _runs_again(ctx):
    """Red run: put.gd is started again, as if Quit had left it running."""
    ctx._tray_lifecycle.launch()


@recipe('tray.menu-quit', desktop_drawn=True, timeout=300, checks=('lifecycle.quit',), red=_runs_again)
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


@recipe('tray.qt-fallback', desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def qt_fallback(ctx):
    """put.gd with Qt's own tray icon: its notices have no buttons, and a click on the icon opens History."""
    graphical = ctx.fixture('tray-qt-fallback')
    ctx.expect(graphical.graphical and graphical.native_session == ctx.profile['session'], 'real QApplication preserves native desktop')
    qt, there = ctx.target.app_executable, lambda: ctx.wait(lambda: len(ctx.tray()) == 1, 'graphical Qt tray item registered before its toast')

    def started(executable):
        ctx.target.app_executable = executable
        ctx._fixture_manager.scope.restart({})
        there()
    there()
    with _local(ctx, failure=True, notification_only=True):
        def plain():
            in_turn.found(ctx, clipboard_hotkey_registered_within_ten_seconds=_registered(ctx, 'clipboard'))
            known = {n.get('id') for n in ctx.notifications()}
            _clipboard(ctx)
            previous = {o['id'] for o in _recent(ctx)}
            ctx.call('action.invoke', {'action': 'clipboard'})      # the check is about the notice; hotkeys have checks of their own
            notice = _notice(ctx, 'Local save failed', exclude=known)
            in_turn.found(ctx, buttons_of_the_notice=notice.get('actions', []))
            _drawn_notice(ctx, notice)
            _settled(ctx, _new_operation(ctx, previous, 'clipboard'))
            ctx.expect('save-diagnostics' not in notice.get('actions', []), 'the notice has no button for diagnostics')
        # Red: put.gd with its ordinary tray icon, whose notice has that button.
        in_turn.look(ctx, lambda: started(graphical.executable), plain, lambda: started(qt), shows='the notice has no button for diagnostics')
        _frame(ctx, 'toast')

        icon = _profile(ctx).get('icon')
        if icon:        # with Qt's own icon the desktop has the program's name for it, not put.gd's
            ctx._fixture_manager.scope.defer('the name of the icon', lambda name=icon['name']: icon.update(name=name), priority=600)
            if icon['name'] != '*':     # NixOS's bar gives its icons no name
                icon['name'] = ctx.tray()[0].get('title') or icon['name']
            ctx.note('the name of the icon: ' + icon['name'])

        def click():
            if _profile(ctx).get('activation_clicks', 1) == 2:
                _icon(ctx)
                ctx.double_click_accessible(_profile(ctx)['icon'])
            else:
                _icon_input(ctx)

        def history():
            from tools.lab.surface_driver.recipes.history import _selected_page     # Mint's Qt 6.4 doesn't say which tab is chosen
            ctx.wait(lambda: _nodes(ctx, 'History', 'page tab') and _selected_page(ctx, 'History'), 'a click on the tray icon opens History')
        # Red: looked at before the click.
        in_turn.act(ctx, click, history, shows='a click on the tray icon opens History', kept=in_turn.SCREEN)
    in_turn.end(ctx)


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

        def cancelled():
            if _recent_state(ctx, operation['id']) not in TERMINAL:
                ctx.call('operation.cancel', {'id': operation['id']})
        ctx._fixture_manager.scope.defer('the selector', cancelled, priority=600)
        ctx.break_here()
        ctx.wait(lambda: _recent_state(ctx, operation['id']) not in TERMINAL and _selector(ctx),
                 'the selector is on the screen', timeout=8)
        _frame(ctx, 'after')
        _focus(ctx, 'region')
        ctx.keys('Esc')
        ctx.expect(_settled(ctx, operation)['state'] == 'cancelled', 'the selector has the keyboard: Escape cancels it')


@recipe('shortcut.over-open-menu', desktop_drawn=True, red=_undone)
def other_client_menu(ctx):
    # Not blocked() here: a check whose own last word that is counts as never finished, and is started nowhere (suite.never_passes).
    (_over_grabbed_menu if ctx.profile.get('session') == 'wayland' else _over_x11_popup)(ctx)


other_client_menu.made_for = lambda desktop, having: not desktop.endswith('-x11')   # suite.py asks. There it can only stop: see below


def _over_x11_popup(ctx):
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
    """While Settings records a hotkey, the desktop itself has none of put.gd's, and afterwards all of them again."""
    recorder = ctx.fixture('shortcut-settings-recorder')
    _patch(ctx, {'actions': {name: {'shortcut': chord} for name, chord in CHORDS.items()}})

    # put.gd's own word first: X11 and GNOME are asked by taking the key for a moment, which must not meet put.gd taking it.
    def bound():
        return all(recorder.status()['bindings'].get(name, {}).get('bound') for name in CHORDS)

    def paused():
        return all(recorder.status()['bindings'].get(name, {}).get('state') == 'recording' for name in CHORDS)

    def desktop(actions, words):
        ctx.wait(lambda: hotkeys.held(ctx, CHORDS) == actions, words, timeout=20)

    ctx.wait(bound, 'native bindings ready before shortcut recording')
    desktop(set(CHORDS), "the desktop holds put.gd's hotkeys before recording")
    recorder.start('region')
    ctx.wait(paused, 'put.gd says its hotkeys are paused')
    ctx._tray_recorder = recorder
    ctx.break_here()
    desktop(set(), "the desktop holds none of put.gd's hotkeys during recording")
    _frame(ctx, 'recording')
    ctx.expect(paused() and bool(recorder.recording()), 'Settings still records the hotkey')
    recorder.cancel()
    ctx.wait(bound, 'put.gd says its hotkeys are back')
    desktop(set(CHORDS), "the desktop holds put.gd's hotkeys again after recording")
    _frame(ctx, 'restored')


@recipe('shortcut.layout-change', desktop_drawn=True, timeout=240, red=in_turn.red)
@in_turn.check
def keyboard_layout_change(ctx):
    """The hotkey Ctrl+Shift+Y stays on the letter: on a German layout that is another key, and back on the first layout the old one."""
    with _local(ctx):
        _patch(ctx, {'actions': {'clipboard': {'shortcut': 'Ctrl+Shift+Y'}}})
        _clipboard(ctx)
        german = []

        def bound(layout, words):
            ctx.wait(lambda: layout.shortcuts()['bindings']['clipboard'].get('bound'), words)

        def to_german():
            german.append(ctx.fixture('shortcut-keyboard-layout', layout='de'))
            bound(german[0], 'letter shortcut rebound on German layout')

        def back():
            german[0].restore()
            bound(german[0], 'binding restored with original map')

        def uploads(key, words):
            previous = {o['id'] for o in _recent(ctx)}
            ctx.keys(key)
            mine = lambda: [o for o in _recent(ctx) if o['id'] not in previous and o['action'] == 'clipboard']
            try:
                ctx.wait(mine, words, timeout=6)
            finally:
                in_turn.found(ctx, pressed=key + ' of a US keyboard', uploads_begun=len(mine()))
            ctx.expect(_settled(ctx, mine()[0])['state'] == 'completed', 'the upload is completed')
        # The key names are those of a US keyboard, where Y and Z are the other way round than on a German one.
        # Red: each key is pressed while the other layout is still there.
        for change, key, words in ((to_german, 'Ctrl+Shift+Z', 'the key that types Y on the German layout uploads the clipboard'),
                                   (back, 'Ctrl+Shift+Y', 'on the first layout the key that types Y there uploads the clipboard')):
            in_turn.act(ctx, change, lambda: uploads(key, words), shows=words)
        _frame(ctx, 'after')
    in_turn.end(ctx)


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


FAILED_ROW = 'Failed uploads (1)'


def _sent(ctx, server, name, *, refused):
    """One small file goes to the storage server, which takes it or refuses it."""
    path = ctx.target.root + '/files/' + name
    _shell(ctx, 'mkdir -p -m 700 -- %s && echo lantern > %s' % (shlex.quote(ctx.target.root + '/files'), shlex.quote(path)))
    server.control(failWrites=refused)
    try:
        sent = ctx.call('upload.files', {'paths': [path], 'profileId': server.profile_id})
        done = _settled(ctx, {'id': sent.get('operationId') or sent['id']})
    finally:
        server.control()
    if [item.get('uploadStatus') for item in done.get('items', [])] != ['failed' if refused else 'uploaded']:
        ctx.blocked('the upload of %s did not end as the check needs it' % name)


def _said(look):
    """Whether LOOK said yes. Only a wait that ran out says no. Everything else that goes wrong ends the run."""
    try:
        look()
    except RecipeFailed as error:
        if not error.expected:
            raise
        return False
    return True


def _activity(ctx):
    return ctx.call('ui.snapshot')['diagnostics']['trayIcon']['activity']


def _badge_over(ctx):
    ctx.wait(lambda: _activity(ctx) != 'failed', 'put.gd says that the failure was shown long enough', timeout=15)


def _in_menu(ctx, name, right, words, label):
    """The menu is opened, and it has the row NAME, or hasn't it if RIGHT is False."""
    # The badge of a failure goes after eight seconds, also between the look at put.gd's icon and the search for it on the bar. Then put.gd's
    # button in the window list was the nearest to it and got the click (Mint, 2026-12-24). The row stays longer than the badge.
    _badge_over(ctx)
    _menu(ctx)
    try:
        # The second row stands at the top too: Omarchy's menu isn't scrolled for it, and the picture has both.
        row, whole = _said(lambda: _row_read(ctx, name)), _said(lambda: _row_read(ctx, 'Capture region'))
        _menu_frame(ctx, label)
    finally:
        _dismiss_menu(ctx)
    if not whole:
        ctx.blocked('the menu closed while it was read')
    ctx.expect(row is right, words)


@recipe('tray.menu-failed-uploads', desktop_drawn=True, timeout=900, red=in_turn.red)
@in_turn.check
def failed_uploads_row(ctx):
    """A failed upload leaves a row in the menu. The row opens History, which lists that upload and not the one that went well. Then the row is gone."""
    from .history import _listed_names
    _begin(ctx)
    server = ctx.fixture('loopback-s3')
    _patch(ctx, {'preferences': {'notifications': False}})      # a banner can lie over the menu
    _earlier_banners_away(ctx)
    _sent(ctx, server, 'taken.txt', refused=False)

    def refuse():
        _sent(ctx, server, 'refused.txt', refused=True)
        try:        # the icon can still say for a moment that it uploads
            ctx.wait(lambda: _activity(ctx) == 'failed', 'put.gd has seen the failure', timeout=15, interval=.1)
        except RecipeFailed:
            ctx.blocked('put.gd did not show the failed upload on its icon')

    def press():
        _menu(ctx)
        _press(ctx, FAILED_ROW, 'menu item')
        time.sleep(1)

    def opened():
        right = _said(lambda: _page(ctx, 'History'))
        _frame(ctx, 'history')
        ctx.expect(right, 'the row opens History')

    def listed():
        def right():
            state, rows = ctx.call('ui.history', {'action': 'inspect'}), _listed_names(ctx)
            return not state['busy'] and state['query']['uploadStatus'] == 'failed' and len(rows) == 1 and 'refused.txt' in rows[0]
        ctx.wait(right, 'the list has the failed upload and no other')
        _frame(ctx, 'failed-uploads')

    def every_upload():
        ctx.view('ui.history', {'action': 'showCategory', 'category': 'all'})
        time.sleep(1)   # the list follows a moment later, and the check must see the changed one
    there, gone = 'the menu has the row ' + FAILED_ROW, 'the row is gone once it was opened'
    in_turn.act(ctx, refuse, lambda: _in_menu(ctx, FAILED_ROW, True, there, 'with-the-row'), shows=there, kept='with-the-row')
    ctx.view('ui.show', {'view': 'settings'})
    in_turn.act(ctx, press, opened, shows='the row opens History', kept='history')
    in_turn.look(ctx, every_upload, listed, lambda: ctx.view('ui.history', {'action': 'showCategory', 'category': 'failed'}),
                 shows='the list has the failed upload and no other', kept='failed-uploads')
    # With any number behind it, it is still the row.
    in_turn.look(ctx, refuse, lambda: _in_menu(ctx, 'Failed uploads*', False, gone, 'without-the-row'), press, shows=gone, kept='without-the-row')
    in_turn.end(ctx)


def picture_box(geometry):
    """Where a window's GEOMETRY is in its monitor's picture. A Wayland desktop places windows in its own units, over all monitors."""
    left, top, scale = geometry['x'] - geometry.get('screen_x', 0), geometry['y'] - geometry.get('screen_y', 0), geometry.get('scale', 1)
    return tuple(round(n * scale) for n in (left, top, left + geometry['width'], top + geometry['height']))


@recipe('shortcut.locked-session', desktop_drawn=True, timeout=240, red=in_turn.red)
@in_turn.check
def locked_session(ctx):
    """While the screen is locked, put.gd's hotkey starts nothing and no picture is saved. Once it is unlocked, the same key takes one.

    On Mint, with X11, put.gd itself gets the key and has to drop it, and it says that it did. On Wayland the desktop keeps the keys to
    itself while the screen is locked: there this shows only that nothing is captured, not that put.gd refused anything.
    """
    if ctx.placement != 'guest':
        ctx.blocked('the check locks the screen, so it only runs in a virtual machine')
    from . import monitors
    chord = next((keys for name, keys in monitors.LOCK.items() if name in ctx.environment['desktop']), None)
    with _local(ctx) as root:
        ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings']['desktop'].get('bound'), 'the hotkey is registered')
        _frame(ctx, 'before')
        box = ctx.geometry('settings')
        place, head = picture_box(box), box.get('head', 0)
        part = lambda: ctx.target.capture_image(head).convert('RGB').crop(place)
        window = part()

        def lock():
            ctx.target.key(qcodes(chord))
            try:
                ctx.wait(lambda: monitors._locked(ctx), 'the screen locked', timeout=8)
            except DriverFailed:
                raise
            except RecipeFailed:
                monitors._no_lock(ctx, chord)
            # The session says so a moment before the lock screen covers everything.
            try:
                ctx.wait(lambda: seen.alike(window, part()) < .5, "the lock screen covers put.gd's window", timeout=15)
            except DriverFailed:
                raise
            except RecipeFailed:
                ctx.blocked("the lock screen did not cover put.gd's window")
            time.sleep(1)

        def unlock():
            if monitors._locked(ctx):
                monitors._unlock(ctx)
                time.sleep(2)

        def pictures():
            return int(_shell(ctx, 'find ' + shlex.quote(root + '/out') + " -name '*.png' -size +0 | wc -l"))

        def press():
            """What the hotkey does within three seconds: the captures it started, and how many pictures came into the folder."""
            before = pictures()
            known = {o['id'] for o in _recent(ctx)}
            ctx.target.key(qcodes(CHORDS['desktop']))
            time.sleep(3)
            started = [_settled(ctx, o) for o in _recent(ctx) if o['id'] not in known]
            return started, pictures() - before

        def nothing():
            locked = monitors._locked(ctx)
            _frame(ctx, 'locked' if locked else 'not-locked')
            last_key = lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts'].get('keyPaths', {}).get('lastActivation') or {}
            earlier = last_key().get('sequence', 0)
            started, files = press()
            if locked and not monitors._locked(ctx):
                ctx.blocked('the screen did not stay locked')
            last = last_key()
            in_turn.found(ctx, screen_locked=locked, captures_started=len(started), new_files=files, put_gd_about_the_key=last)
            ctx.expect(not started and not files, 'the hotkey takes no picture while the screen is locked')
            if ctx.profile['session'] == 'x11':
                ctx.expect(last.get('sequence', 0) > earlier and last.get('suppressed') == 'session_locked', 'put.gd got the key and dropped it because the screen is locked')

        def one():
            started, files = press()
            in_turn.found(ctx, screen_locked=monitors._locked(ctx), captures_started=len(started), new_files=files)
            ctx.expect([o['state'] for o in started] == ['completed'] and files == 1, 'once the screen is unlocked the same key takes a picture')
        with monitors._put_back(ctx, 'lock screen', unlock):
            lock()
            # Red: the screen isn't locked any more; then, the key is pressed before it is unlocked.
            in_turn.look(ctx, unlock, nothing, lock, shows='the hotkey takes no picture while the screen is locked')
            in_turn.act(ctx, unlock, one, shows='once the screen is unlocked the same key takes a picture')
        _frame(ctx, 'after')
    in_turn.end(ctx)


# Explicit declarations are independent rows, so unavailable scenarios never
# silently disappear from a lane run. Issue numbers are filled by the follow-up
# tracker; no provider session is borrowed to cover an offline-only campaign.
BLOCKED = {}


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
