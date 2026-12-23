"""Settings-only input checks; core transports remain owned by the core lane."""
import json
import shlex
import time

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
from .breaks import write_clipboard


SEARCH = -12    # wheel notches between two looks for a control: well under one screenful of the page


def controls(ctx, query, pid):
    """The named controls of this one put.gd window, read by the driver's probe: no other program is asked anything (#2999)."""
    if not ctx.profile.get('at_spi', {}).get('available'):
        ctx.blocked('Settings live controls require the profile accessibility capability.')
    try:
        return ctx._probe('live_controls', {'pid': int(pid), 'query': query})
    except RecipeBlocked as error:
        ctx.blocked('Settings private accessibility probe unavailable; input withheld: ' + error.reason)


def live_geometry(ctx):
    def ready():
        try:
            return ctx.geometry('settings')
        except RecipeBlocked:
            return None
    try:
        return ctx.wait(ready, 'owned Settings window has live geometry')
    except RecipeFailed as error:
        if 'deadline exceeded' in str(error):
            raise
        ctx.blocked('Owned Settings window geometry did not become ready; input withheld.', issue=699)


def observe(ctx, geometry, *, foreground=False):
    key = 'foreground_script' if foreground else 'input_state_script'
    script = ctx.profile.get('settings', {}).get(key)
    if not script:
        ctx.blocked('Settings input requires the profile ' + key + ' witness.')
    reply = ctx.shell('settings_window=' + shlex.quote(str(geometry['window_id'])) + '\n' + script)
    if reply['returncode']:
        ctx.blocked('Settings foreground/ownership witness failed; input withheld.', issue=699)
    witness = json.loads(reply['stdout'])
    ctx.note('settings input witness: ' + json.dumps(witness, sort_keys=True))
    if str(witness['active']) != str(geometry['window_id']):
        ctx.blocked('Settings foreground is obstructed; input withheld.', issue=699)
    return witness


def prepare(ctx):
    script = ctx.profile.get('settings', {}).get('prepare_script')
    geometry = live_geometry(ctx)
    if script:
        reply = ctx.shell('settings_window=' + shlex.quote(str(geometry['window_id'])) + '\n' + script)
        ctx.expect(reply['returncode'] == 0, 'profile prepared Settings window and accessibility')
    return geometry


def ensure_accessible(ctx):
    if not ctx.profile.get('settings', {}).get('foreground_script'):
        # Current core owns compositor verification; never apply X11 scripts to
        # a Wayland guest. Its unavailable witness must remain a blocked row.
        ctx.focus('settings')
        return
    geometry = live_geometry(ctx)
    owner = observe(ctx, geometry, foreground=True)
    query = ctx.profile['settings']['live_controls']['settingsSection0']
    if any(row.get('pid') == owner['pid'] for row in controls(ctx, query, owner['pid'])):
        return
    # Qt 6.4 reads the AT-SPI properties at helper startup and does not
    # subscribe to their changes (qtbase/src/gui/accessible/linux/dbusconnection.cpp).
    # A fresh profile may already have opened its first-launch helper. Close
    # only this foreground, private-profile window and reopen it cooperatively.
    ctx.note('Reopening the private Settings helper after enabling accessibility.')
    ctx.frame('accessibility-before-reopen')
    ctx.keys('Alt+F4')
    pid = str(int(owner['pid']))
    ctx.wait(lambda: ctx.shell('test ! -d /proc/' + pid)['returncode'] == 0,
             'previous private Settings helper exits')
    ctx.view('ui.show', {'view': 'settings'})
    def ready():
        try:
            return live_geometry(ctx)
        except RecipeBlocked:
            return None
    ctx.wait(ready, 'reopened private Settings window is visible')
    prepare(ctx)
    ctx.frame('accessibility-after-reopen')


def native_viewport(ctx, control, geometry, attempt):
    """Clip against live ancestors: Qt exports its viewport as a filler.

    Compositor containment alone allows a child behind the Settings footer.
    Desktop/application extents are excluded: AT-SPI can retain the golden's
    old desktop size after the real guest framebuffer has been resized.
    """
    query = {'owned': True, 'pid': geometry['pid'], 'visible': True}
    alias = ctx.profile.get('live_controls', {}).get(control)
    if alias:
        query.update(name=alias['name'], role=alias['role'])
    elif control.startswith('text:'):
        query['name'] = control[5:]
    else:
        query['objectName'] = control
        if hasattr(ctx, 'catalog'):
            candidates = [c for c in ctx.catalog.candidates(control, 'settings') if not c.get('elsewhere')]
            if not candidates:
                # Expanded-state captures still supply class semantics. Live
                # AT-SPI supplies all geometry and current visibility.
                candidates = [item for inventory in getattr(ctx.catalog, 'inventories', {}).values()
                              for item in inventory.get('controls', []) if item.get('name') == control]
            classes = {c.get('class') for c in candidates}
            roles = {'QPushButton': 'push button', 'QLineEdit': 'text',
                     'QSpinBox': 'spin button', 'QComboBox': 'combo box',
                     'QToolButton': 'push button'}
            if classes == {'QToolButton'} and not any(c.get('checkable') for c in candidates):
                roles = {}   # one that opens nothing can have another role
            if len(classes) == 1 and next(iter(classes)) in roles:
                query['role'] = roles[next(iter(classes))]
    rows = ctx.accessible(query)
    if not rows and query.get('objectName') and query.get('role'):
        rows = ctx.accessible({key: value for key, value in query.items() if key != 'role'})   # a button with a menu has another role
    if len(rows) > 1:
        ctx.blocked('Native Settings viewport target is ambiguous: ' + control, issue=856)
    if not rows or not rows[0].get('rect'):
        return 60 if attempt == 0 else SEARCH
    row = rows[0]
    if row.get('enabled') is False:
        ctx.blocked('Native Settings control is disabled; input withheld: ' + control, issue=681)
    parents = [a['rect'] for a in row.get('ancestors', [])
               if a.get('role') not in ('desktop frame', 'application') and
               a.get('rect') and min(a['rect'][2:]) > 0]
    if not parents:
        ctx.blocked('Native Settings viewport ancestry is unavailable; input withheld: ' + control, issue=856)
    left, top = geometry['x'], geometry['y']
    right, bottom = left + geometry['width'], top + geometry['height']
    for x, y, width, height in parents:
        left, top = max(left, x), max(top, y)
        right, bottom = min(right, x + width), min(bottom, y + height)
    x, y, width, height = row['rect']
    if left <= x and x + width <= right and top <= y and y + height <= bottom:
        ctx.note('Verified native Settings viewport: ' + json.dumps(
            {'control': control, 'rect': row['rect'], 'viewport': [left, top, right-left, bottom-top]}, sort_keys=True))
        return None
    return 3 if y < top else -3


# Controls in a part of the page that scrolls by itself: the wheel over the rest of the page never brings them into view.
SCROLLS_BY_ITSELF = {'errorLogStep_': 'errorLogDetailsScroll'}


def native_wheel(ctx, geometry, direction, control=''):
    ctx.focus('settings')
    scale = geometry.get('scale', 1)
    x, y = geometry['x'] + geometry['width'] - 24, geometry['y'] + geometry['height'] / 2
    for start, part in SCROLLS_BY_ITSELF.items():
        if control.startswith(start):
            places = [row['rect'] for row in ctx.accessible({'owned': True, 'pid': geometry['pid'], 'visible': True, 'objectName': part})
                      if row.get('rect') and min(row['rect'][2:]) > 0]
            if len(places) == 1:
                x, y = places[0][0] + places[0][2] - 24, places[0][1] + places[0][3] / 2
    ctx.scroll(round((x - geometry.get('screen_x', 0)) * scale), round((y - geometry.get('screen_y', 0)) * scale),
               direction, head=geometry.get('head'), search=True)


def click(ctx, control, *, after_window=None):
    """Resolve each click anew, including scroll/status/disclosure layout changes."""
    options = ctx.profile.get('settings', {})
    if not options.get('foreground_script') or control not in options.get('live_controls', {}):
        ctx.note('Resolving native Settings control: ' + control)
        # Qt omits fully clipped controls and the native guard refuses partly
        # clipped rectangles. Scroll the page, then resolve the control again;
        # never reuse a refused rectangle or relax compositor ownership.
        for attempt in range(20):
            try:
                if ctx.profile.get('session') == 'wayland' and not control.startswith('settingsSection'):
                    geometry = live_geometry(ctx)
                    direction = native_viewport(ctx, control, geometry, attempt)
                    if direction is not None:
                        ctx.note('Scrolling a clipped native Settings control before input: ' + control)
                        native_wheel(ctx, geometry, direction, control)
                        continue
                return ctx.click(control, window='settings')
            except RecipeBlocked as error:
                if not any(reason in error.reason for reason in
                           ('0 matches', 'falls outside compositor frame', 'clipped by ancestor')):
                    raise
                if control.startswith('settingsSection'):
                    raise
                geometry = live_geometry(ctx)
                ctx.note('Searching the native Settings page for ' + control)
                native_wheel(ctx, geometry, 60 if attempt == 0 else SEARCH, control)
        ctx.blocked('Settings control remains clipped or absent after bounded wheel search: ' + control, issue=856)
    query = options.get('live_controls', {}).get(control)
    if not query:
        ctx.blocked('Settings live control query missing: ' + control)
    geometry = live_geometry(ctx)
    owner = observe(ctx, geometry, foreground=True)
    ctx.focus('settings')       # a question or a file window that has closed since is still the target of the input otherwise
    top, bottom = options['viewport_insets']
    last = None
    for attempt in range(12):
        geometry = live_geometry(ctx)
        rows = controls(ctx, query, owner['pid'])
        if any(row.get('pid') != owner['pid'] for row in rows):
            ctx.blocked('Settings live control is missing or ambiguous: ' + control)
        matches = [row for row in rows if row.get('rect') and row['rect'][2] > 0 and row['rect'][3] > 0]
        if not matches:
            if control.startswith('settingsSection'):
                ctx.blocked('Settings live control is missing or ambiguous: ' + control)
            # Qt omits fully clipped controls from its visible accessibility
            # tree. Search the page with real wheel input, then query anew.
            ctx.note('Searching the visible Settings page for ' + control)
            ctx.scroll(geometry['x'] + geometry['width'] - 24,
                       geometry['y'] + geometry['height'] // 2,
                       40 if attempt == 0 else -3, search=True)
            continue
        if len(matches) != 1:
            ctx.blocked('Settings live control is missing or ambiguous: ' + control)
        if matches[0].get('enabled') is not True:
            ctx.blocked('Settings live control is disabled; input withheld: ' + control, issue=681)
        x, y, width, height = matches[0]['rect']
        left, upper = geometry['x'], geometry['y'] + top
        right, lower = geometry['x'] + geometry['width'], geometry['y'] + geometry['height'] - bottom
        viewport = matches[0].get('viewport')
        if viewport:
            left, upper = max(left, viewport[0]), max(upper, viewport[1])
            right, lower = min(right, viewport[0]+viewport[2]), min(lower, viewport[1]+viewport[3])
        if left <= x and x + width <= right and upper <= y and y + height <= lower:
            break
        # At the end of the page the last row can't get further away from the window's edge. All of it has to be seen, though.
        if y == last and left <= x and x + width <= right and upper <= y and y + height <= geometry['y'] + geometry['height'] and (
                not viewport or y + height <= viewport[1] + viewport[3]):
            break
        last = y
        # Scroll the page at its right edge, never over a choice or spin box.
        ctx.scroll(geometry['x'] + geometry['width'] - 24,
                   geometry['y'] + geometry['height'] // 2,
                   3 if y < upper else -3, search=True)
    else:
        # So that the next reader sees what the button is called there.
        shown = controls(ctx, {'name': '*', 'role': '*button*'}, owner['pid'])
        ctx.note('buttons of this window: ' + json.dumps([[row.get('name'), row.get('role'), row.get('rect')] for row in shown][:60]))
        ctx.blocked('Settings live control could not be brought into the viewport: ' + control)
    # The right end of a keycap contains its independent Clear button.
    point = (round(x + width / 3), round(y + height / 2))
    ctx.frame('input-before-' + control)
    ctx.note('settings live target: ' + json.dumps({'control': control, 'accessible_name': matches[0].get('name'), 'role': matches[0].get('role'),
                                                   'rect': [x, y, width, height],
                                                   'viewport': matches[0].get('viewport'),
                                                   'point': point, 'geometry': geometry}, sort_keys=True))
    observe(ctx, geometry)
    ctx.click_at(*point)
    if after_window:
        def ready():
            try:
                return ctx.geometry(after_window)
            except RecipeBlocked:
                return None
        geometry = ctx.wait(ready, 'owned dialog opened by ' + control)
    # The remote pointer can arrive a moment after the click was sent.
    for _ in range(10):
        witness = observe(ctx, geometry)
        if abs(witness['x'] - point[0]) <= 1 and abs(witness['y'] - point[1]) <= 1:
            break
        time.sleep(.2)
    ctx.expect(witness['pid'] == owner['pid'], 'input stayed in the owned Settings helper')
    ctx.expect(abs(witness['x'] - point[0]) <= 1 and abs(witness['y'] - point[1]) <= 1,
               'pointer reached the live Settings control')
    if query['role'] == 'text':
        ctx.wait(lambda: any(row.get('focused') for row in controls(ctx, query, owner['pid'])),
                 'intended Settings field has keyboard focus: ' + control)
        ctx.note('settings field keyboard focus: ' + control)
    ctx.frame('input-after-' + control)


def field_click(ctx, control):
    """Withhold native text until AT-SPI confirms the intended field's focus.

    A partly clipped field can lie inside the compositor frame while its
    parent viewport clips the hit. Scroll with real guarded input and resolve
    again; a spin box's focus proxy must belong to its exported ID path.
    """
    if ctx.profile.get('session') != 'wayland':
        return click(ctx, control)
    for _ in range(12):
        click(ctx, control)
        geometry = live_geometry(ctx)
        # Only what is on the open page: a field with the focus is visible, and the hidden pages hold thousands of controls.
        query = {'owned': True, 'pid': geometry['pid'], 'visible': True}
        rows = ctx.accessible({**query, 'states': {'focused': True}})
        if any(row.get('objectName') == control or
               control in (row.get('accessibleId') or '').split('.') for row in rows):
            ctx.note('native Settings field keyboard focus: ' + control)
            return
        ctx.note('Native field is not focused; text withheld while scrolling: ' + control)
        targets = ctx.accessible({**query, 'objectName': control})
        rectangles = [row['rect'] for row in targets if row.get('rect')]
        direction = 3 if len(rectangles) == 1 and rectangles[0][1] < geometry['y'] + geometry['height'] / 2 else -3
        scale = geometry.get('scale', 1)
        ctx.scroll(round((geometry['x'] - geometry.get('screen_x', 0) + geometry['width'] - 24) * scale),
                   round((geometry['y'] - geometry.get('screen_y', 0) + geometry['height'] / 2) * scale),
                   direction, head=geometry.get('head'), search=True)
    ctx.frame('field-focus-withheld-' + control, window='settings')
    ctx.blocked('Native Settings field did not acquire verified keyboard focus; no text sent: ' + control, issue=856)


def collapse(ctx, control):
    if control not in ctx.profile.get('settings', {}).get('live_controls', {}) or not ctx.profile.get('settings', {}).get('foreground_script'):
        disclosure = ctx.fixture('settings-observations').disclosure
        if disclosure(control).expanded:
            click(ctx, control)
            ctx.wait(lambda: not disclosure(control).expanded, 'Settings disclosure collapses: ' + control)
        return
    query = ctx.profile['settings']['live_controls'][control]
    owner = observe(ctx, live_geometry(ctx), foreground=True)
    def expanded():
        rows = controls(ctx, query, owner['pid'])
        ctx.expect(len(rows) == 1, 'one owned Settings disclosure: ' + control)
        return rows[0]['expanded']
    if expanded():
        click(ctx, control)
        ctx.wait(lambda: not expanded(), 'Settings disclosure collapses: ' + control)


def enter_text(ctx, text):
    """Type short text and paste long text such as a folder, as a person would.

    Every typed letter waits for its own input checks, close to a second on a physical desktop.
    """
    writer = ctx.profile.get('settings', {}).get('clipboard_write_command')
    if len(text) <= 20 or not writer:
        ctx.type_text(text)
        return
    write_clipboard(ctx, text)
    ctx.wait(lambda: ctx.clipboard_matches(text), 'the clipboard holds the text to paste')
    # On X11 the clipboard's new owner can clear the selection, so select again right before the paste.
    ctx.keys('Ctrl+A', 'Ctrl+V')
