"""Settings lane: real controls, resident observations, and private on-disk state.

No desktop names or coordinates belong here. Fixture requirements are declared
on the recipes; missing fixtures must produce blocked receipts, never passes.
"""
from __future__ import annotations

from datetime import datetime
import json
import shlex
import time

from tools.lab.map_suite.proof import proves
from tools.lab.surface_driver.api import recipe, RecipeBlocked, RecipeFailed
from . import in_turn
from .breaks import mend_settings, settings_not_saved, write_clipboard
from .settings_input import (click as live_click, enter_text, observe as input_witness,
                             prepare as prepare_input, ensure_accessible, collapse, field_click)

CORE_ISSUE = 681

# #2151: recipes name a page by its index here; the resident reports its key.
SECTIONS = ('General', 'Capture', 'Shortcuts', 'Advanced', 'Output', 'Text', 'Errors')
REFERENCES = ('07-settings-general', '08-settings-capture',
              '06-settings-shortcuts', '05-settings-advanced',
              '08b-settings-save-share', '08c-settings-text-redaction', '05f-settings-error-log')


def result(ctx, reply):
    """Accept resident results or the CLI/MCP JSON envelope, checking errors."""
    if 'returncode' in reply:
        ctx.expect(reply['returncode'] == 0, 'command exited successfully')
        reply = json.loads(reply['stdout'])
    if 'ok' in reply:
        ctx.expect(reply['ok'] is True, 'resident accepted request: ' +
                   str(reply.get('error', {}).get('code', '')))
        return reply['result']
    return reply


def call(ctx, method, params=None):
    return result(ctx, ctx.call(method, params or {}))


def get(ctx):
    return call(ctx, 'settings.get')


def at(document, path):
    for key in path.split('.'):
        document = document[key]
    return document


# put.gd leaves a setting that is back at its default out of the file (config.schema.json names each default).
DEFAULTS = {'preferences.linkFormat': 'link', 'preferences.regionSelectionMode': 'live',
            'preferences.captureDelaySeconds': 0, 'preferences.captureStyle.enabled': False,
            'preferences.launchAtLogin': False, 'preferences.unlockCredentialsAtStartup': True,
            'preferences.updates.check': True}


def value_is(document, path, value):
    try:
        return at(document, path) == value
    except KeyError:
        # Without a known default, a field that isn't there says nothing yet.
        return path in DEFAULTS and DEFAULTS[path] == value


# Read only a private profile, and check it matches the resident's actual path.
# Never fall back to the user's real configuration directory.
PRIVATE_CONFIG = '''import json, os, pathlib, stat
root = pathlib.Path(os.environ['XDG_CONFIG_HOME'])
p = root / 'putgd' / 'config.json'
assert root.is_absolute() and root.resolve() != (pathlib.Path.home()/'.config').resolve()
s = p.parent.lstat()
assert stat.S_ISDIR(s.st_mode) and s.st_uid == os.getuid() and not s.st_mode & 0o077
assert not p.is_symlink() and p.is_file()
print(json.dumps({'path': str(p), 'document': json.loads(p.read_text())}))
'''


def persisted(ctx):
    reply = ctx.shell('python3 -c ' + shlex.quote(PRIVATE_CONFIG))
    if reply['returncode'] != 0:
        ctx.blocked('Private XDG_CONFIG_HOME/putgd/config.json is required; refusing the normal user profile.')
    data = json.loads(reply['stdout'])
    ctx.expect(get(ctx)['metadata']['path'] == data['path'],
               'resident and shell use the same private configuration')
    # put.gd leaves an action the user never set out of the file (#2803); settings.get lists it as
    # an empty hotkey. Read both the same way. A set action missing from the file still differs.
    for name, action in get(ctx)['document']['actions'].items():
        if action == {'shortcut': ''}:
            data['document']['actions'].setdefault(name, dict(action))
    return data['document']


def patch(ctx, values):
    mend_settings(ctx)
    metadata = get(ctx)['metadata']
    call(ctx, 'settings.patch', {'patch': values,
                               'expectedRevision': metadata['observedRevision']})


def state(ctx):
    return call(ctx, 'ui.viewState')


def page(ctx):
    """The Settings page that is open, or None when put.gd's window is gone."""
    return state(ctx).get('settings', {}).get('section')


def opened(ctx, section, *, fixture='settings', keep_output=True):
    if ctx.profile.get('session') == 'wayland':
        # Prove native input is available before restarting a fixture family.
        # Missing compositor coordinates/focus remain blocked, never bypassed
        # with XWayland or application-local accessibility actions.
        persisted(ctx)
        result(ctx, ctx.view('ui.show', {'view': 'settings'}))
        try:
            ctx.focus('settings')
        except RecipeBlocked as error:
            ctx.blocked('Native Wayland Settings input preflight: ' + error.reason, issue=CORE_ISSUE)
    ctx.fixture(fixture)
    persisted(ctx)  # fail closed before any mutation, including resident setup
    # The primary catalog has a working local output and the dark scheme.
    # Without local output, the resident adds a warning above the page and all
    # catalog control rectangles move. Seed only this private run's preferences.
    document = get(ctx)['document']
    baseline = {}
    if keep_output and not document['archive']['keepUploads']:
        baseline['archive'] = {'keepUploads': True}
    if document['preferences'].get('appearance', {}).get('theme', 'system') != 'dark':
        baseline['preferences'] = {'appearance': {'theme': 'dark'}}
    if baseline:
        patch(ctx, baseline)
    result(ctx, ctx.view('ui.show', {'view': 'settings'}))
    # A blocked diagnostics recipe can leave its modal dialog open. Restore
    # this private lane's known page before sending navigation or field input.
    diagnostics = call(ctx, 'ui.diagnostics', {'action': 'inspect'})
    if diagnostics['package'].get('open'):
        ctx.wait(lambda: not package(ctx).get('saving'), 'previous package save settled', timeout=90)
        call(ctx, 'ui.diagnostics', {'action': 'closePackage'})
        ctx.wait(lambda: not package(ctx)['open'], 'previous package dialog closed')
    ctx.wait(lambda: state(ctx).get('appearance', {}).get('theme') == 'dark',
             'catalog appearance applied to the UI')
    # Profile preparation also enables the live control probe. A first-launch
    # Qt 6.4 helper may need a cooperative reopen to pick that up.
    prepare_input(ctx)
    ensure_accessible(ctx)
    ctx.use_catalog('settings', REFERENCES[section])
    live_click(ctx, 'settingsSection' + str(section))
    ctx.wait(lambda: page(ctx) == SECTIONS[section],
             'Settings section ' + SECTIONS[section])


def frame(ctx, label, section):
    ctx.frame(label, window='settings', reference=REFERENCES[section])


def saved(ctx, path, value, section):
    ctx.wait(lambda: value_is(get(ctx)['document'], path, value),
             path + ' accepted by resident')
    ctx.wait(lambda: value_is(persisted(ctx), path, value), path + ' persisted')
    ctx.expect(page(ctx) == SECTIONS[section], 'expected Settings page remains active')


def scroll_click(ctx, control, window='settings', *, after_window=None):
    """Search clipped controls with real wheel input; core verifies every hit."""
    if window == 'settings':
        return live_click(ctx, control, after_window=after_window)
    for attempt in range(16):
        try:
            return ctx.click(control, window=window)
        except RecipeBlocked as error:
            if '0 matches' not in error.reason:
                raise
            geometry = ctx.geometry(window)
            ctx.focus(window)
            ctx.scroll(geometry['x'] + geometry['width'] - 24,
                       geometry['y'] + geometry['height'] // 2,
                       40 if attempt == 0 else -3, search=True)
    ctx.blocked('Live Settings control remains unavailable after scrolling: ' + control, issue=CORE_ISSUE)


def choose(ctx, control, index):
    live_click(ctx, control)
    # Open the popup so Home does not edit an editable choice's line edit.
    ctx.keys('Esc', 'Alt+Down', 'Home', *('Down',) * index, 'Return', 'Tab')
    ctx.frame('keys-after-' + control)


def clipboard_text(ctx):
    # Native clipboard writers acquire ownership asynchronously. A missing
    # owner is not a content match; let the caller's bounded wait retry it.
    try:
        return ctx.clipboard_text()
    except RecipeBlocked as error:
        if not error.reason.startswith('clipboard text unavailable'):
            raise
        return ''


def replace(ctx, control, text):
    paste = control.endswith('Template')
    if paste and not ctx.profile.get('settings', {}).get('clipboard_write_command'):
        ctx.blocked('Template input requires the profile synthetic clipboard writer.')
    field_click(ctx, control)
    ctx.keys('Ctrl+A')
    enter_text(ctx, text)
    ctx.keys('Tab')
    if control in ctx.profile.get('settings', {}).get('live_controls', {}) or paste or ctx.profile.get('session') == 'wayland':
        if ctx.profile.get('settings', {}).get('input_state_script'):
            input_witness(ctx, ctx.geometry('settings'))
        ctx.frame('keys-after-' + control, window='settings')


DETAILED = '''import json, os, pathlib
root = pathlib.Path(os.environ['XDG_STATE_HOME'])
assert root.is_absolute() and root.resolve() != (pathlib.Path.home()/'.local/state').resolve()
lines = [json.loads(line) for p in (root/'putgd'/'logs').glob('putgd-*.jsonl') for line in p.read_text(errors='replace').splitlines() if line.endswith('}')]
print(json.dumps([len(lines), sum(line.get('level') == 'debug' for line in lines)]))
'''


def _log_lines(ctx):
    """How many lines put.gd's log has, and how many of them are the detailed ones."""
    reply = ctx.shell('python3 -c ' + shlex.quote(DETAILED))
    ctx.expect(reply['returncode'] == 0, 'the private log can be read')
    return json.loads(reply['stdout'])


@recipe('advanced.debug-logging', needs=('diagnostics-upload',), timeout=480, red=in_turn.red)
@in_turn.check
def advanced_debug_logging(ctx):
    """Debug logging, never on before, goes on for 24 hours, and off again. On, an upload leaves detailed lines in the log; off, it leaves none.
    Both are saved without an error (#2816)."""
    from .settings_effects import _files, _upload
    path, turn = 'preferences.diagnostics.debugLogging', iter(range(1, 20))
    opened(ctx, 3, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    if 'debugLogging' in (persisted(ctx).get('preferences', {}).get('diagnostics') or {}):
        ctx.blocked('Debug logging was set in this profile before; #2816 only shows where it never was')
    call(ctx, 'errors.clear')
    logging = lambda: call(ctx, 'ui.diagnostics', {'action': 'inspect'})['debugLogging']

    says = {True: 'the page says until when it stays on', False: 'the page says that it is off'}

    def switched(on):
        ctx.wait(lambda: logging()['enabled'] == on and bool(logging().get('expiresAt')) == on, says[on])
        ends = logging()['expiresAt']
        left = round((datetime.fromisoformat(ends.replace('Z', '+00:00')).timestamp() - float(ctx.shell('date +%s')['stdout'])) / 3600, 1) if on else None
        in_turn.found(ctx, the_page_says=logging()['text'], hours_until_it_ends=left)
        ctx.expect(not on or 23.8 <= left <= 24, 'it stays on for 24 hours')
        saved(ctx, path, on, 3)

    writes = {True: 'while it is on, an upload leaves detailed lines in the log', False: 'after it is off, an upload leaves no detailed line in the log'}

    def detailed(on):
        time.sleep(2)
        (lines, before), n = _log_lines(ctx), next(turn)
        _upload(ctx, _files(ctx, 'logged%d' % n, **{'logged%d__png' % n: n}))
        time.sleep(3)
        now, more = _log_lines(ctx)
        in_turn.found(ctx, debug_logging='on' if on else 'off', lines_that_an_upload_leaves=now - lines, detailed_ones=more - before)
        ctx.expect((more > before) is on, writes[on])

    def behind(on):
        return lambda: patch(ctx, {'preferences': {'diagnostics': {'debugLogging': on}}})

    def no_error():
        time.sleep(2)
        messages = [row['message'] for row in call(ctx, 'errors.list')['entries']]
        in_turn.found(ctx, logged=messages)
        ctx.expect(not messages, 'the Error log stays empty', issue=2816)

    def forever_again():
        choose(ctx, 'historyRetentionChoice', 0)
        time.sleep(2)
        call(ctx, 'errors.clear')
    # Red: each time the file still has the old value, as when put.gd refuses the new one.
    in_turn.act(ctx, lambda: live_click(ctx, 'debugLogging'), lambda: switched(True), shows=says[True])
    frame(ctx, 'on', 3)
    in_turn.look(ctx, behind(False), lambda: detailed(True), behind(True), shows=writes[True])
    in_turn.act(ctx, lambda: live_click(ctx, 'debugLogging'), lambda: switched(False), shows=says[False])
    in_turn.look(ctx, behind(True), lambda: detailed(False), behind(False), shows=writes[False])
    # Red: another setting on the page is refused, and that is logged. put.gd takes 1 to 36500 days.
    in_turn.look(ctx, lambda: replace(ctx, 'historyRetentionChoice', '99999'), no_error, forever_again, shows='the Error log stays empty')
    frame(ctx, 'off-again', 3)
    in_turn.end(ctx)


# Every page, in the order of the rail: what its entry and its heading say.
HEADINGS = {'General': 'General', 'Capture': 'Capture', 'Output': 'Save & share', 'Shorteners': 'Shorteners', 'Text': 'Text & redaction',
            'Shortcuts': 'Hotkeys', 'Advanced': 'Advanced', 'Errors': 'Error log'}


# A control that only this page has.
OWN_CONTROLS = {'General': 'notifications', 'Capture': 'mainCaptureAction', 'Output': 'archiveRoot', 'Shorteners': 'shortenerAdd',
                'Text': 'textRecognitionEngine', 'Shortcuts': 'recordRegionShortcut', 'Advanced': 'recentActivityLimit', 'Errors': 'errorLogSearch'}


def _rail(ctx, nodes):
    """The entries of the rail from top to bottom, known to this check or not."""
    x, y, w, h = next((n['rect'] for n in nodes if n.get('objectName') == 'settingsNavigation' and n.get('rect')), (0, 0, 0, 0))
    if not w:
        # Debian and Ubuntu tell the entries and not the rail itself (2026-12-23): there it is all that is left of the page's heading.
        page = [n['rect'] for n in nodes if (n.get('objectName') or '').startswith('settingsPageHeading') and n.get('rect')]
        x, y, w, h = (0, 0, page[0][0], 1 << 16) if len(page) == 1 else (0, 0, 0, 0)
    return sorted((n for n in nodes if n['role'] == 'list item' and n.get('rect') and x <= n['rect'][0] < x + w and y <= n['rect'][1] < y + h),
                  key=lambda n: n['rect'][1])


def _shown_page(ctx):
    """(marked entries of the rail, headings, pages whose own control shows) of what a person sees."""
    nodes = _settings_nodes(ctx)
    names = {node.get('objectName') for node in nodes}
    return ([n['name'] for n in _rail(ctx, nodes) if n['states'].get('selected')],
            [n['name'] for n in nodes if (n.get('objectName') or '').startswith('settingsPageHeading')],
            [key for key, control in OWN_CONTROLS.items() if control in names])


def _settings_nodes(ctx):
    return ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': ctx.geometry('settings')['pid']})


@recipe('settings.nav', timeout=600, red=in_turn.red)
@in_turn.check
def navigation(ctx):
    """Each of the eight entries of the rail opens its own page: its heading, a control only that page has, and that entry alone is marked."""
    from .history import _click_window_node
    opened(ctx, 0)
    if not any(n.get('objectName') for n in _settings_nodes(ctx)):
        ctx.blocked("this desktop does not pass on the names of put.gd's controls, so the check cannot tell the pages apart")
    listed, right = [], 'the rail has these eight entries and no other'

    def eight():
        listed[:] = [n['name'] for n in _rail(ctx, _settings_nodes(ctx))]
        return listed == list(HEADINGS.values())
    try:
        # They were on the screen, and the desktop's tree had none of them yet (Debian's virtual machine, 2026-12-23).
        ctx.wait(eight, right, timeout=10)
    except RecipeFailed:
        ctx.note('told of the rail: ' + json.dumps([{k: n.get(k) for k in ('name', 'role', 'objectName', 'rect')} for n in _settings_nodes(ctx)
                                                    if n['name'] in HEADINGS.values() or n.get('objectName') == 'settingsNavigation'])[:1500])
        raise
    finally:
        in_turn.found(ctx, entries_from_top_to_bottom=listed)
    order = [*list(HEADINGS)[1:], 'General']
    press = lambda key: _click_window_node(ctx, 'settings', {'name': HEADINGS[key], 'role': 'list item'})
    for before, key in zip(('General', *order), order):
        name = HEADINGS[key]
        shown = lambda: dict(zip(('marked entry', 'heading', 'control of the page'), _shown_page(ctx)))
        right = lambda: _shown_page(ctx) == ([name], [name], [key])

        def opens():
            try:
                in_turn.stays(ctx, right, name + ' opens the page ' + name)
            finally:
                in_turn.found(ctx, clicked=name, **shown())
        press(key)
        in_turn.look(ctx, lambda: press(before), opens, lambda: press(key), shows=name + ' opens the page ' + name)
        ctx.frame('page-' + key.lower(), window='settings')
    in_turn.end(ctx)


def shortcut_status(ctx):
    diagnostics = call(ctx, 'ui.snapshot')['diagnostics']
    return diagnostics.get('shortcuts', diagnostics.get('capabilities', {}).get('source', {}).get('shortcuts', {}))


def recording(ctx, action):
    return shortcut_status(ctx).get('bindings', {}).get(action, {}).get('state') == 'recording'


def binding(ctx, action, chord):
    status = shortcut_status(ctx)
    if not status.get('available'):
        ctx.blocked('Desktop reports no global shortcut channel; binding effect cannot be asserted.')
    observed = None
    def matches():
        nonlocal observed
        entry = shortcut_status(ctx).get('bindings', {}).get(action, {})
        current = {key: entry.get(key) for key in ('state', 'bound', 'requested', 'effective', 'actual', 'error')}
        if current != observed:
            ctx.note('native shortcut binding ' + action + ': ' + json.dumps(current, sort_keys=True))
            observed = current
        actual = entry.get('actual')
        # KGlobalAccel confirms the layout-normalized sequence (for example a
        # shifted digit), while requested retains the person's saved chord.
        effective = entry.get('effective', chord)
        return (entry.get('requested', chord) == chord and bool(effective) and
                entry.get('bound') is True and not entry.get('error') and
                actual in (effective, [effective]))
    ctx.wait(matches, action + ' binding confirmed by desktop')


def shortcut_campaign(ctx, check):
    opened(ctx, 2)
    original = get(ctx)['document']['actions']
    frame(ctx, 'before', 2)
    if check != 'escape':
        ctx.break_here()
    try:
        for action in ('region', 'window', 'desktop', 'clipboard', 'edit', 'record'):
            control = 'record' + action.title() + 'Shortcut'
            chord = 'Ctrl+Alt+Shift+9'
            if check == 'record':
                # Preserve the Escape -> save -> second-click sequence that
                # exposed #731, independently of the other shortcut verdicts.
                live_click(ctx, control)
                ctx.wait(lambda: recording(ctx, action), 'recorder ready before Escape')
                ctx.keys('Esc')
                ctx.wait(lambda: not recording(ctx, action), 'Escape ends shortcut recording')
                saved(ctx, 'actions.' + action + '.shortcut', original[action]['shortcut'], 2)
            live_click(ctx, control)
            ctx.wait(lambda: recording(ctx, action), 'shortcut recorder pauses the desktop channel')
            if check == 'escape':
                ctx.keys('Esc')
                ctx.break_here()
                ctx.wait(lambda: not recording(ctx, action), 'Escape ends shortcut recording')
                saved(ctx, 'actions.' + action + '.shortcut', original[action]['shortcut'], 2)
            else:
                ctx.keys(chord)
                saved(ctx, 'actions.' + action + '.shortcut', chord, 2)
                binding(ctx, action, chord)
                if check == 'clear':
                    live_click(ctx, 'clear' + action.title() + 'Shortcut')
                    saved(ctx, 'actions.' + action + '.shortcut', '', 2)
                elif check in ('record', 'backspace'):
                    live_click(ctx, control)
                    ctx.wait(lambda: recording(ctx, action), 'recorder ready')
                    if check == 'record':
                        live_click(ctx, control)
                        try:
                            ctx.wait(lambda: not recording(ctx, action), 'second keycap click cancels recording (app issue #731)')
                        except RecipeFailed as error:
                            if 'second keycap click cancels' in str(error):
                                frame(ctx, 'shortcut-second-click-failed-' + action, 2)
                            raise
                        saved(ctx, 'actions.' + action + '.shortcut', chord, 2)
                    else:
                        ctx.keys('Backspace')
                        ctx.wait(lambda: not recording(ctx, action), 'Backspace ends shortcut recording')
                        saved(ctx, 'actions.' + action + '.shortcut', '', 2)
            frame(ctx, 'after-' + action, 2)
            patch(ctx, {'actions': {action: original[action]}})
    finally:
        if not getattr(ctx, 'broken', False):
            ctx.keys('Esc')
        patch(ctx, {'actions': original})


@recipe('shortcuts-page.field', timeout=360, red=settings_not_saved)
def shortcut_field(ctx):
    shortcut_campaign(ctx, 'field')


@recipe('advanced.desktop-support', timeout=600, red=in_turn.red)
@in_turn.check
def desktop_support(ctx):
    """Copy details puts what put.gd knows about the desktop on the clipboard, and Refresh brings the page up to what it knows now."""
    from .history import _leaves
    opened(ctx, 3)
    call(ctx, 'ui.diagnostics', {'action': 'setDesktopDetails', 'enabled': False})
    frame(ctx, 'before', 3)
    live_click(ctx, 'desktopSupportDetailsToggle')
    ctx.wait(lambda: call(ctx, 'ui.diagnostics', {'action': 'inspect'})['desktopSupport']['expanded'],
             'desktop support disclosure expands')
    ctx.use_catalog('settings', 'settings-desktop-support-expanded')
    everything = lambda: _leaves(call(ctx, 'ui.snapshot')['diagnostics'])
    # Not the log's size and the memory: they change all the time.
    knows = lambda: {path: value for path, value in everything().items() if path[0] not in ('logging', 'memory')}
    leaves = lambda text: _leaves(json.JSONDecoder().raw_decode(text)[0])

    def copy():
        write_clipboard(ctx, 'text from before')
        scroll_click(ctx, 'copyDesktopDetails')
        return ctx.wait(lambda: (text if 'capabilities' in (text := clipboard_text(ctx)) else None), 'copied desktop diagnostics')
    old = copy()
    before, known = knows(), {o['id'] for o in ctx.call('operation.recent')['operations']}
    # A selector that opens and is cancelled changes what put.gd knows.
    ctx.call('action.invoke', {'action': 'region'})
    started = ctx.wait(lambda: next((o['id'] for o in ctx.call('operation.recent')['operations'] if o['id'] not in known), None), 'a selector was asked for')
    time.sleep(3)
    ctx.call('operation.cancel', {'id': started})
    ctx.wait(lambda: call(ctx, 'operation.inspect', {'id': started})['state'] == 'cancelled', 'the selector is gone again')
    time.sleep(2)
    after = knows()
    time.sleep(2)
    again = knows()
    fresh = {path: value for path, value in after.items() if again.get(path) == value and before.get(path) != value}
    if not fresh:
        ctx.blocked('nothing changed in what put.gd knows about the desktop')
    scroll_click(ctx, 'refreshDesktopSupport')
    time.sleep(1)
    copies, copying = 'the copied details are what put.gd knows now', [True]

    def copied():
        said = {}
        try:
            said = leaves(copy() if copying else clipboard_text(ctx))
        finally:
            in_turn.found(ctx, changed_since_the_page_opened=len(fresh), as_put_gd_knows_it=sum(said.get(path) == value for path, value in fresh.items()),
                          still_as_before=sorted('.'.join(map(str, path)) for path, value in fresh.items() if said.get(path) != value)[:8])
        ctx.expect(all(said.get(path) == value for path, value in fresh.items()), copies)
    # Red: the clipboard has the details from before the selector.
    in_turn.look(ctx, lambda: (copying.clear(), write_clipboard(ctx, old)), copied, lambda: copying.append(True), shows=copies)

    # Everything else reaches the page by itself. That the log has grown is told to nobody, and only Refresh asks.
    size, refreshes = ('logging', 'bytes'), "after Refresh the copied details have the log's size of now"
    on_the_page = leaves(copy())[size]
    ctx.cli('operation.inspect', '{}')      # put.gd refuses this and writes that into its log
    now = ctx.wait(lambda: (bytes_ if (bytes_ := everything()[size]) > on_the_page else None), "put.gd's log has grown")

    def refreshed():
        said = None
        try:
            said = leaves(copy())[size]
        finally:
            in_turn.found(ctx, log_on_the_page_before=on_the_page, log_just_before_refresh=now, log_in_the_copied_details=said)
        ctx.expect(said >= now, refreshes)
    in_turn.act(ctx, lambda: (scroll_click(ctx, 'refreshDesktopSupport'), time.sleep(1)), refreshed, shows=refreshes)
    ctx.expect(persisted(ctx) == get(ctx)['document'], 'support inspection preserves configuration')
    frame(ctx, 'after', 3)
    in_turn.end(ctx)


def package(ctx):
    return call(ctx, 'ui.diagnostics', {'action': 'inspect'})['package']


def open_package(ctx):
    opened(ctx, 3)
    live_click(ctx, 'createDiagnosticsPackage', after_window='diagnostics')
    ctx.use_catalog('diagnostics', '58-diagnostics-package')
    ctx.wait(lambda: package(ctx).get('open') and not package(ctx).get('previewing'), 'diagnostics preview ready')
    ctx.expect(package(ctx)['includeNames'] is False, 'file names excluded on every new dialog')


def package_click(ctx, control):
    # Diagnostics is runtime-generated; select its actual visible labels. The
    # core still resolves the private live control and verifies foreground input.
    labels = {'includeFileNames': 'Include file names',
              'packageContentsToggle': 'Package contents',
              'uploadPackage': 'Also upload and copy a link'}
    if control == 'closePackage':
        label = 'Close' if package(ctx).get('saved') else 'Cancel'
    elif control == 'savePackage':
        label = 'Save and upload' if package(ctx).get('upload') else 'Save package'
    else:
        label = labels[control]
    ctx.click('text:' + label, window='diagnostics')


def package_frame(ctx, label):
    ctx.frame(label, window='diagnostics', reference='58-diagnostics-package')


@recipe('mcp.configuration', needs=('settings-multi-profile',), timeout=300, red=in_turn.red)
@in_turn.check
def mcp_configuration(ctx):
    """An agent changes a setting, puts the destinations in another order and moves one: each is in the file. Reload says when the file can't be read."""
    from . import breaks
    ctx.fixture('settings-multi-profile')
    opened(ctx, 0)
    frame(ctx, 'before', 0)
    old = get(ctx)
    expected = not old['document']['preferences']['notifications']
    order = [profile['id'] for profile in old['document']['profiles']]
    ctx.expect(len(order) >= 3, 'multi-profile fixture provides reorderable destinations')
    reversed_order = order[::-1]
    moved = reversed_order[:-2] + [order[0], reversed_order[-2]]
    revision = lambda: get(ctx)['metadata']['observedRevision']
    ids = lambda document: [profile['id'] for profile in document['profiles']]
    places = lambda document: [order.index(identity) + 1 if identity in order else None for identity in ids(document)]

    def notifications():
        try:
            saved(ctx, 'preferences.notifications', expected, 0)
        finally:
            in_turn.found(ctx, notifications_at_first=not expected, now=get(ctx)['document']['preferences']['notifications'])

    def in_order(wanted, words):
        def seen():
            try:
                ctx.wait(lambda: ids(get(ctx)['document']) == wanted == ids(persisted(ctx)), words)
            finally:
                in_turn.found(ctx, places_of_the_destinations_in_put_gd=places(get(ctx)['document']), in_the_file=places(persisted(ctx)))
        return seen

    # The person's own editor leaves a file that is no JSON; put.gd goes on with the settings it has.
    spoil = lambda: breaks._done(ctx, breaks.PRIVATE + 'cd ' + breaks.FOLDER + ' && [ ! -e config.json.whole ] && cp -p config.json config.json.whole && echo "{ broken" > config.json')
    mend = lambda: breaks._done(ctx, breaks.PRIVATE + 'cd ' + breaks.FOLDER + ' && { [ ! -e config.json.whole ] || mv config.json.whole config.json; }')

    def reload_says_no():
        reply = ctx.mcp('reload_configuration')
        code = (reply.get('error') or {}).get('code')
        in_turn.found(ctx, reload_accepted=reply.get('ok'), code=code)
        ctx.expect(reply.get('ok') is False and bool(code), 'reload says that the file cannot be read')
        ctx.expect(ids(get(ctx)['document']) == moved, 'put.gd goes on with the settings it had')
    # Also when the time runs out in between.
    ctx._fixture_manager.scope.defer('settings file whole again', mend, priority=600)
    try:
        in_turn.act(ctx, lambda: result(ctx, ctx.mcp('patch_configuration', {'patch': {'preferences': {'notifications': expected}}, 'expected_revision': revision()})),
                    notifications, shows='preferences.notifications accepted by resident')
        in_turn.act(ctx, lambda: result(ctx, ctx.mcp('reorder_destinations', {'order': reversed_order, 'expected_revision': revision()})),
                    in_order(reversed_order, 'the destinations are in the new order'), shows='the destinations are in the new order')
        in_turn.act(ctx, lambda: result(ctx, ctx.mcp('move_destination', {'direction': 'up', 'profile_id': order[0]})),
                    in_order(moved, 'the destination is one place higher'), shows='the destination is one place higher')
        spoil()
        in_turn.look(ctx, mend, reload_says_no, spoil, shows='reload says that the file cannot be read')
        mend()
        result(ctx, ctx.mcp('reload_configuration'))
        opened(ctx, 0)
        frame(ctx, 'after', 0)
    finally:
        mend()
        ctx.wait(lambda: get(ctx)['metadata']['validation']['ok'], 'put.gd reads the whole file again')
        call(ctx, 'settings.save', {'document': old['document'], 'expectedRevision': revision()})
    in_turn.end(ctx)


def visible(ctx, title):
    if ctx.profile.get('session') == 'wayland':
        # Native inventory uses the accessibility query contract. These lane
        # callers supply exact titles; X11 keeps its EWMH title expression.
        name = title.removeprefix('^').removesuffix('$')
        return ctx.windows({'name': name, 'visible': True, 'showing': True})
    return ctx.windows({'title': title})


def about_open(ctx):
    opened(ctx, 0)
    result(ctx, ctx.view('ui.show', {'view': 'about'}))
    ctx.wait(lambda: visible(ctx, '^About put.gd$'), 'About window is visible')
    ctx.use_catalog('about', 'about')
    ctx.focus('about', raise_window=True)
    ctx.frame('about-before', window='about', reference='about')


def _build_details_closed(ctx):
    """Red run: the list is closed again, as if the button had done nothing."""
    ctx.click('buildDetails', window='about')
    ctx.wait(lambda: not _copy_button(ctx), 'the build details are closed again')


def _nothing_copied(ctx):
    """Red run: the clipboard still has what was there before, as if Copy build details had done nothing."""
    time.sleep(1)
    write_clipboard(ctx, 'there before')


def _copy_button(ctx):
    return ctx.accessible({'owned': True, 'window': 'About put.gd', 'name': 'Copy build details', 'showing': True})


@recipe('about.build-details', red=_build_details_closed)
def about_details(ctx):
    """The button opens the list with this build's commit, and closes it again."""
    about_open(ctx)
    expected = call(ctx, 'ui.snapshot')['build']
    commit = expected.get('gitCommit') or expected.get('commit')
    try:
        ctx.expect(not _copy_button(ctx), 'the build details are closed at first')
        ctx.click('buildDetails', window='about')
        ctx.wait(lambda: _copy_button(ctx), 'the button opens the build details')
        ctx.break_here()
        ctx.frame('about-expanded', window='about', reference='about-build-details')
        facts = ctx.accessible({'owned': True, 'window': 'About put.gd', 'name': 'Commit', 'showing': True})
        ctx.expect(any(row.get('description') == commit or row.get('text') == commit[:12]
                       for row in facts), 'About shows the commit of this build')
        ctx.click('buildDetails', window='about')
        ctx.wait(lambda: not _copy_button(ctx), 'the button closes them again')
        ctx.frame('about-closed-details')
    finally:
        if visible(ctx, '^About put.gd$'):
            ctx.focus('about', raise_window=True)
            ctx.keys('Esc')


@recipe('about.copy-build-details', red=_nothing_copied)
def about_copy_details(ctx):
    write_clipboard(ctx, 'there before')
    about_open(ctx)
    expected = call(ctx, 'ui.snapshot')['build']
    try:
        ctx.click('buildDetails', window='about')
        ctx.wait(lambda: ctx.accessible({'owned': True, 'window': 'About put.gd',
                                        'name': 'Copy build details', 'showing': True}),
                 'build disclosure exposes copy action')
        ctx.use_catalog('about', 'about-build-details')
        ctx.click('copyBuildDetails', window='about')
        ctx.break_here()
        ctx.wait(lambda: clipboard_text(ctx).startswith('{'), 'build JSON copied')
        ctx.expect(json.loads(clipboard_text(ctx)) == expected, 'copied build details exactly match resident')
        ctx.frame('about-expanded', window='about', reference='about-build-details')
    finally:
        if visible(ctx, '^About put.gd$'):
            ctx.focus('about', raise_window=True)
            ctx.keys('Esc')


def _about_again(ctx):
    """Red run: About is there again, as if the key or button had done nothing."""
    result(ctx, ctx.view('ui.show', {'view': 'about'}))


def about_close_recipe(identifier, key, control='closeAbout'):
    @recipe(identifier, red=_about_again)
    def close(ctx):
        about_open(ctx)
        ctx.note('About close foreground: ' + json.dumps(ctx.focus('about', raise_window=True), sort_keys=True))
        ctx.note('About close control: ' + json.dumps(ctx.accessible(
            {'owned': True, 'window': 'About put.gd', 'name': 'Close',
             'role': 'push button', 'showing': True}), sort_keys=True))
        ctx.frame('about-before-close')
        if identifier == 'about.close':
            # Close is the default button: Return presses it.
            ctx.keys('Return')
            # 26.1222.9898 and older give Build details the keyboard, and some desktops let Return press that.
            ctx.wait(lambda: not visible(ctx, '^About put.gd$'), 'Return closes About', known=lambda: 3183 if ctx.accessible(
                {'owned': True, 'window': 'About put.gd', 'name': 'Copy build details', 'showing': True}) else None)
            about_open(ctx)
        if key:
            ctx.keys(key)
        else:
            ctx.click(control, window='about')
        ctx.frame('about-after-close')
        ctx.break_here()
        consecutive = 0
        def settled():
            nonlocal consecutive
            closed = not visible(ctx, '^About put.gd$') and bool(visible(ctx, '^put.gd$'))
            consecutive = consecutive + 1 if closed else 0
            return consecutive >= 3
        ctx.wait(settled, 'About stays closed and the main window stays visible')
        ctx.frame('about-closed')
    close.__name__ = identifier.replace('.', '_').replace('-', '_')


about_close_recipe('about.close', None)
about_close_recipe('about.key-esc', 'Esc')
about_close_recipe('about.window-close', None, 'windowClose')


def _general_again(ctx):
    """Red run: Settings shows General, as if the click on Capture had done nothing. For a moment after this click it still shows Capture."""
    live_click(ctx, 'settingsSection0')
    ctx.wait(lambda: page(ctx) == 'General', 'Settings shows General')


def _about_away(ctx):
    """About is closed again. Budgie's compositor raises no window for a program, so there About lies behind put.gd's window after
    the click in it and has no place on the screen: it goes when the check ends put.gd."""
    try:
        ctx.focus('about', raise_window=True)
    except RecipeBlocked as error:
        if ctx.profile.get('compositor', {}).get('kind') != 'toplevel-pixels' or 'no distinctive pixels' not in str(error):
            raise
        return ctx.note('About stays open behind the window')
    ctx.keys('Esc')


@recipe('about.modeless', red=_general_again)
def about_modeless(ctx):
    """The window behind About can be used while About is open."""
    about_open(ctx)
    try:
        result(ctx, ctx.view('ui.show', {'view': 'settings'}))
        live_click(ctx, 'settingsSection1')
        ctx.break_here()
        ctx.wait(lambda: page(ctx) == 'Capture', 'main window remains usable with About open')
        ctx.expect(bool(visible(ctx, '^About put.gd$')), 'About remains open during main-window input')
        ctx.frame('modeless-after')
    finally:
        _about_away(ctx)


def _nothing_selected(ctx):
    """Red run: the version is no longer selected, as if a person could not select it."""
    ctx.click('text:' + ctx._version, window='about')


@recipe('about.version', red=_nothing_selected)
def about_version(ctx):
    write_clipboard(ctx, 'there before')
    about_open(ctx)
    try:
        expected = call(ctx, 'ui.snapshot')['build']['version'].split('-')[0].split('+')[0]
        query = {'owned': True, 'window': 'About put.gd', 'name': expected,
                 'role': 'label', 'showing': True}
        rows = ctx.accessible(query)
        ctx.expect(len(rows) == 1, 'About version label matches build')
        ctx.click('text:' + expected, window='about')
        ctx.keys('Ctrl+A')
        ctx._version = expected
        ctx.break_here()
        ctx.keys('Ctrl+C')
        ctx.frame('about-version-selected', window='about', reference='about')
        ctx.wait(lambda: clipboard_text(ctx) == expected, 'version text can be selected and copied')
    finally:
        ctx.focus('about', raise_window=True)
        ctx.keys('Esc')


def _default_limits():
    return {'limits': {'maxFiles': 100, 'pendingOperations': 8, 'concurrentUploads': 3,
                          'maxFileBytes': 'auto', 'maxBatchBytes': 'auto', 'pendingArtifactBytes': 'auto',
                          'pendingImageBytes': 67108864, 'clipboardTextBytes': 16777216,
                          'imagePixels': 100000000, 'imageBytes': 536870912},
                'retention': {'failedArtifactDays': 7, 'recentActivityLimit': 100,
                              'previewCacheBytes': 1073741824, 'historyRetentionDays': None}}


def _changed_limits():
    defaults = _default_limits()
    return {'limits': {key: (1073741824 if value == 'auto' else max(1, value // 2))
                          for key, value in defaults['limits'].items()},
               'retention': {'failedArtifactDays': 3, 'recentActivityLimit': 23,
                             'previewCacheBytes': 134217728, 'historyRetentionDays': 30}}


def _reset_question(ctx, answer):
    scroll_click(ctx, 'resetAdvancedDefaults', after_window='settingsConfirm')
    ctx.wait(lambda: visible(ctx, '^Reset limits to defaults — put.gd$'), 'reset confirmation opens')
    ctx.use_catalog('settingsConfirm', 'confirm-reset-limits')
    ctx.focus('settingsConfirm')
    ctx.frame('reset-confirm-' + answer, window='settingsConfirm', reference='confirm-reset-limits')
    if answer == 'Reset limits':
        ctx.click('text:Reset limits', window='settingsConfirm')
    else:
        ctx.keys(answer)
    ctx.wait(lambda: not visible(ctx, '^Reset limits to defaults — put.gd$'), 'reset confirmation closes')


@recipe('confirm.key-esc', needs=('settings',), timeout=180, red=lambda ctx: patch(ctx, _default_limits()))
def confirm_escape(ctx):
    """Esc closes a question and does nothing else: the limits stay as they were set."""
    opened(ctx, 3)
    patch(ctx, _changed_limits())
    baseline = get(ctx)['document']
    live_click(ctx, 'resourceLimitsToggle')
    ctx.use_catalog('settings', 'settings-resource-limits-expanded')
    _reset_question(ctx, 'Esc')
    ctx.break_here()
    time.sleep(1)
    ctx.expect(persisted(ctx) == baseline and get(ctx)['document'] == baseline, 'Escape changes no setting')
    frame(ctx, 'after', 3)


@recipe('advanced.reset-limits', 'confirm.reset-limits', needs=('settings',), timeout=300, red=in_turn.red)
@in_turn.check
def reset_limits(ctx):
    """Return takes the safe answer and changes nothing. Reset limits brings every default back."""
    opened(ctx, 3)
    defaults = _default_limits()
    patch(ctx, _changed_limits())
    baseline = get(ctx)['document']
    live_click(ctx, 'resourceLimitsToggle')
    ctx.use_catalog('settings', 'settings-resource-limits-expanded')
    _reset_question(ctx, 'Return')
    time.sleep(1)
    keeps, resets = 'the safe answer keeps every setting', 'Reset limits brings every default back'

    def kept():
        same = lambda: persisted(ctx) == baseline and get(ctx)['document'] == baseline
        try:
            ctx.wait(same, keeps, timeout=5)
        finally:
            in_turn.found(ctx, answer='Return', limits=get(ctx)['document']['limits'])
    # Red: one limit is another one after the safe answer.
    in_turn.look(ctx, lambda: patch(ctx, {'limits': {'maxFiles': baseline['limits']['maxFiles'] - 1}}), kept,
                 lambda: patch(ctx, _changed_limits()), shows=keeps, names=['confirm.reset-limits'])

    def back():
        other = lambda: [group + '.' + key for group, values in defaults.items() for key, value in values.items()
                         if not all(value_is(document, group + '.' + key, value) for document in (get(ctx)['document'], persisted(ctx)))]
        try:
            ctx.wait(lambda: not other(), resets)
        finally:
            in_turn.found(ctx, answer='Reset limits', not_the_default=other())
    # Red: looked at before the button is pressed.
    in_turn.act(ctx, lambda: _reset_question(ctx, 'Reset limits'), back, shows=resets, names=['advanced.reset-limits'])
    ctx.expect(page(ctx) == SECTIONS[3], 'expected Settings page remains active')
    accepted = get(ctx)['document']
    ctx.expect(accepted['preferences'] == baseline['preferences'] and accepted['archive'] == baseline['archive'],
               'reset preserves preferences and output')
    frame(ctx, 'reset-after', 3)
    # Fixture teardown restores the complete starting document, including absent keys.
    in_turn.end(ctx)


def _conflicted(ctx):
    """The page has unsaved edits and the file has changed. ui.viewState never says so; the page's own save line does."""
    return call(ctx, 'ui.diagnostics', {'action': 'inspect'}).get('autosave') == 'Settings changed elsewhere — reload to continue.'


def _answer_cancel(ctx):
    """The question is answered with Cancel, so nothing is reloaded."""
    ctx.answer = 'Cancel'


@recipe('confirm.settings-reload', needs=('settings-conflict',), timeout=240, red=_answer_cancel)
def reload_confirmation(ctx):
    fixture = ctx.fixture('settings-conflict')
    opened(ctx, 3)
    call(ctx, 'ui.diagnostics', {'action': 'setDesktopDetails', 'enabled': False})
    live_click(ctx, 'desktopSupportDetailsToggle')
    ctx.wait(lambda: call(ctx, 'ui.diagnostics', {'action': 'inspect'})['desktopSupport']['expanded'],
             'configuration actions are disclosed')
    ctx.use_catalog('settings', 'settings-desktop-support-expanded')
    original = get(ctx)['document']['preferences']['notifications']
    # What can't be saved stays on the page while another program changes the file: put.gd takes a change over by itself otherwise.
    replace(ctx, 'recentActivityLimit', 'not-a-number')
    ctx.expect(not _conflicted(ctx), 'no conflict before the file changes')
    fixture['external_change']({'preferences': {'notifications': not original}})
    ctx.wait(lambda: _conflicted(ctx), 'the change of the file is a conflict')
    scroll_click(ctx, 'reloadSettings', after_window='settingsConfirm')
    ctx.wait(lambda: visible(ctx, '^Reload settings from file — put.gd$'), 'reload confirmation opens')
    ctx.use_catalog('settingsConfirm', '53-reload-confirm')
    ctx.focus('settingsConfirm')
    ctx.frame('reload-before', window='settingsConfirm', reference='53-reload-confirm')
    ctx.keys('Esc')
    ctx.wait(lambda: not visible(ctx, '^Reload settings from file — put.gd$'), 'reload canceled')
    ctx.expect(_conflicted(ctx), 'after Esc the conflict is still there')
    result(ctx, ctx.view('ui.show', {'view': 'settings'}))
    scroll_click(ctx, 'reloadSettings', after_window='settingsConfirm')
    ctx.focus('settingsConfirm')
    ctx.answer = 'Reload from file'
    ctx.break_here()
    ctx.click('text:' + ctx.answer, window='settingsConfirm')
    ctx.wait(lambda: not visible(ctx, '^Reload settings from file — put.gd$'), 'the question is answered')
    frame(ctx, 'reload-after', 3)
    with proves(ctx, 'confirm.settings-reload', 'reload clears conflict', 'reload-after'):
        ctx.wait(lambda: not _conflicted(ctx), 'reload clears conflict')
    saved(ctx, 'preferences.notifications', not original, 3)


def routing(ctx):
    return state(ctx)['settings']['captureRouting']


@recipe('capture.default-sharing', red=settings_not_saved)
def default_sharing(ctx):
    ctx.fixture('settings-share-destination')
    opened(ctx, 4)
    ctx.break_here()
    for index, mode in ((1, 'share'), (0, 'default')):
        choose(ctx, 'defaultCaptureSharing', index)
        saved(ctx, 'captureDefaults.publicationMode', mode, 4)
        ctx.wait(lambda: routing(ctx)['default']['publicationMode'] == mode and
                 routing(ctx)['default']['effectivePublicationMode'] == 'share',
                 'default/share publication matches the loopback destination')
        frame(ctx, 'sharing-' + mode, 4)
    # Whether a destination can keep a link private is the destination's matter; here the choice is saved and shown.
    choose(ctx, 'defaultCaptureSharing', 2)
    saved(ctx, 'captureDefaults.publicationMode', 'private', 4)
    ctx.wait(lambda: routing(ctx)['default']['effectivePublicationMode'] == 'private', 'Keep private is what a capture will do')
    frame(ctx, 'sharing-private', 4)


def exercise_disclosure(ctx, control, section):
    observe = ctx.fixture('settings-observations').disclosure
    # Bring a clipped disclosure back before inspecting its showing state.
    live_click(ctx, control)
    opened_state = observe(control)
    if not opened_state.expanded:
        live_click(ctx, control)
        opened_state = ctx.wait(lambda: (s if s.expanded else None)
                               if (s := observe(control)) else None, control + ' expands')
    description = opened_state.control.get('description', '').removeprefix('Explanation shown. ')
    ctx.expect(bool(description) and any(description in text for text in opened_state.text),
               control + ' renders its actual help description')
    # A checked glyph alone cannot prove that its help body was drawn. Bind
    # the expanded text to the actual disappearance of that body on collapse,
    # even when another caption repeats the same words.
    needle = description
    expanded_count = sum(needle in text for text in opened_state.text)
    frame(ctx, control + '-expanded', section)
    live_click(ctx, control)
    ctx.break_here()
    def collapsed():
        current = observe(control)
        return not current.expanded and sum(needle in text for text in current.text) < expanded_count
    ctx.wait(collapsed, control + ' collapses and hides its help body')
    frame(ctx, control + '-collapsed', section)


def _capture_helps(ctx):
    controls = ctx.catalog.candidates('glob:*Help', 'settings', REFERENCES[1])
    return sorted({c['name'] for c in controls if c.get('visible', True) and c.get('class') == 'QToolButton'})


def _help_opens_again(ctx):
    live_click(ctx, _capture_helps(ctx)[0])


@recipe('capture.help-toggles', timeout=480, red=_help_opens_again)
def capture_help(ctx):
    opened(ctx, 1)
    names = _capture_helps(ctx)
    ctx.expect(bool(names), 'capture catalog declares visible per-setting help')
    for name in names:
        exercise_disclosure(ctx, name, 1)


def _in_front(ctx):
    """Whether the desktop has Settings as its active window. This only looks; ctx.focus() and a click may bring it to the front."""
    own = ctx.geometry('settings')['window_id']
    if ctx.profile.get('session') == 'x11':
        return any(w['window_id'] == own and w['states'].get('active') for w in ctx.windows())
    windows = ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']
    return any(w['id'] == own and w.get('focus') for w in windows)


@recipe('shortcuts-page.refresh', timeout=240, red=in_turn.red)
@in_turn.check
def shortcut_refresh(ctx):
    """Another program had the hotkey, so the desktop refused it to put.gd: once that program is gone, Check again gets put.gd the hotkey."""
    opened(ctx, 2)
    fixture = ctx.fixture('settings-binding-conflict')
    if not fixture.controlled:
        ctx.blocked("another program already has one of put.gd's hotkeys here, and this check can't make it let go")
    # Setting that up may restart put.gd.
    opened(ctx, 2)
    before = get(ctx)['document']['actions']
    works = lambda: fixture.observe().get('bindings', {}).get('region', {}).get('bound') is True
    ctx.wait(lambda: fixture.observe().get('bindings', {}).get('region', {}).get('bound') is False,
             'external contender prevents native region binding')
    fixture.release()
    shows = 'the desktop gives put.gd the hotkey'
    # put.gd also checks by itself when its window comes to the front, and focus() or a click may do that. So that comes first, and
    # what it finds has to show before the click: a dead button would pass otherwise.
    ctx.focus('settings')
    time.sleep(3)
    ctx.wait(lambda: not (call(ctx, 'ui.hotkeys', {'action': 'inspect'})['status'] or {}).get('checking'),
             'put.gd has ended a check of its own', timeout=30)
    if works():
        ctx.blocked('put.gd has its hotkey back before anyone can click Check again')

    def click():
        # Not seen: a window that takes the focus after this look, while the button is found and scrolled to.
        if not _in_front(ctx):
            ctx.blocked('another window has the focus, and a click that brings Settings back would make put.gd check by itself')
        live_click(ctx, 'refreshShortcutSupport')

    def checked():
        try:
            ctx.wait(works, shows, timeout=15)
        finally:
            status = fixture.observe()
            in_turn.found(ctx, the_desktop_has_hotkeys_for_putgd=status.get('available'), the_region_hotkey_works=status.get('bindings', {}).get('region', {}).get('bound'))
    # Red: put.gd finds out before anyone clicks Check again, or the click does nothing.
    in_turn.act(ctx, click, checked, shows=shows)
    ctx.expect(get(ctx)['document']['actions'] == before, 'refresh preserves configured shortcuts')
    frame(ctx, 'shortcuts-refreshed', 2)
    in_turn.end(ctx)


def _old_folder(ctx):
    """Red run: put.gd goes on with the folder from before, as if none had been chosen."""
    patch(ctx, {'archive': {'root': ctx.old_folder}})


@recipe('capture.browse', timeout=240, red=_old_folder)
def browse(ctx):
    from . import dialogs
    backend = 'fallback'
    fixture = ctx.fixture('file-dialog-' + backend)
    if not fixture.available:
        ctx.blocked(fixture.reason, issue=671)
    opened(ctx, 4)
    files = dialogs._files(ctx)
    inspect = lambda: fixture.observe('outputFolder', 'root')
    original = ctx.old_folder = get(ctx)['document']['archive']['root']
    live_click(ctx, 'text:Choose default output folder')
    try:
        dialogs._ready(ctx, inspect, backend, 'folder')
        dialogs._input(ctx, backend, files['folder'], 'folder', inspect)
        # QFileDialog may navigate into an existing typed directory on Return.
        # Complete its real Choose action before asserting the exact result.
        if inspect()['open']:
            ctx.click('text:Choose', window='putgdFileDialog')
        selected = ctx.wait(lambda: (s if not s['open'] else None)
                            if (s := inspect()) else None, 'folder chooser completed')
        ctx.expect(selected['last']['status'] == 'chosen' and
                   selected['last']['path'].rstrip('/') == files['folder'], 'chooser selected the exact synthetic folder')
        ctx.break_here()
        time.sleep(1)
        saved(ctx, 'archive.root', files['folder'], 4)
        frame(ctx, 'browse-chosen', 4)
        from .settings_effects import _invoke
        path = _invoke(ctx, 'desktop')['items'][0]['local']['path']
        ctx.expect(path.startswith(files['folder'] + '/') and ctx.shell('test -s ' + shlex.quote(path))['returncode'] == 0,
                   'the next capture is saved in the chosen folder')
    finally:
        if inspect()['open']:
            call(ctx, 'ui.fileDialog', {'dialog': 'outputFolder', 'action': 'cancel', 'field': 'root'})
        mend_settings(ctx)
        patch(ctx, {'archive': {'root': original}})


# Honest declarations for edges that the current interface cannot prepare or
# observe. Each gets its own blocked receipt (and never a visual-only pass).
BLOCKED = {
    'shortcuts-page.unsupported-desktop': 'Required desktop profiles have a shortcut channel; needs an explicitly unsupported Wayland profile.',
}
for _identifier in ('settings.update-install', 'settings.update-restart'):
    BLOCKED[_identifier] = 'Needs an older AppImage and a throwaway guest: update.appimage-in-app of tools/lab/map_suite presses this button there.'


def _declare_blocked(identifier, reason):
    @recipe(identifier)
    def unavailable(ctx):
        ctx.blocked(reason, issue=671 if identifier in ('diagnostics.folder',) else CORE_ISSUE)
    unavailable.__name__ = 'blocked_' + identifier.replace('-', '_').replace('.', '_')


for _identifier, _reason in BLOCKED.items():
    _declare_blocked(_identifier, _reason)
