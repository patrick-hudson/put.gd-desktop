"""Settings that had no recipe: capture style, sensitive text, error log, limits, logs, help."""
from __future__ import annotations

import json
import shlex
import time

from tools.lab.surface_driver.api import recipe
from .breaks import other_clipboard, settings_not_saved, write_clipboard
from .history import _nodes
from .settings import (call, choose, clipboard_text, exercise_disclosure, frame, get, open_package, opened,
                       package, package_click, page, patch,
                       persisted, recording, replace, saved, scroll_click, visible)
from .settings_input import click as live_click

KINDS = ('card', 'key', 'list', 'email', 'phone', 'ip', 'name')
ACTIONS = ('off', 'warn', 'redact')


def _menu(ctx, control, item):
    """Open a control's menu with the pointer and pick an item from it."""
    live_click(ctx, control)
    pid = ctx.geometry('settings')['pid']
    ctx.wait(lambda: any(node.get('name') == item for node in ctx.accessible(
        {'owned': True, 'pid': pid, 'visible': True, 'showing': True, 'role': 'menu item'})), 'the menu shows ' + item)
    ctx.frame('menu-' + control)
    ctx.click('text:' + item, window='settingsMenu')


# --- Text & redaction

def _sensitive(ctx):
    """The page with the check on and every kind at Warn."""
    opened(ctx, 5)
    patch(ctx, {'preferences': {'sensitiveTextCheck': {'enabled': True, 'kinds': dict.fromkeys(KINDS, 'warn')}}})
    saved(ctx, 'preferences.sensitiveTextCheck.kinds.name', 'warn', 5)


@recipe('capture.sensitive-check', red=settings_not_saved)
def sensitive_check(ctx):
    _sensitive(ctx)
    frame(ctx, 'before', 5)
    ctx.break_here()
    for value in (False, True):
        live_click(ctx, 'sensitiveTextCheck')
        saved(ctx, 'preferences.sensitiveTextCheck.enabled', value, 5)
        ctx.frame('check-' + ('on' if value else 'off'), window='settings')


@recipe('capture.sensitive-kinds', timeout=300, red=settings_not_saved)
def sensitive_kinds(ctx):
    _sensitive(ctx)
    ctx.break_here()
    for kind in KINDS:
        for index in (2, 0, 1) if kind == 'card' else (2,):
            choose(ctx, 'sensitiveTextKind_' + kind, index)
            saved(ctx, 'preferences.sensitiveTextCheck.kinds.' + kind, ACTIONS[index], 5)
    kinds = persisted(ctx)['preferences']['sensitiveTextCheck']['kinds']
    ctx.expect(kinds == {kind: 'warn' if kind == 'card' else 'redact' for kind in KINDS}, 'each kind keeps its own choice')
    ctx.frame('kinds', window='settings')


@recipe('capture.sensitive-apply-all', timeout=180, red=settings_not_saved)
def sensitive_apply_all(ctx):
    _sensitive(ctx)
    patch(ctx, {'preferences': {'sensitiveTextCheck': {'enabled': True, 'kinds': {'ip': 'off'}}}})
    saved(ctx, 'preferences.sensitiveTextCheck.kinds.ip', 'off', 5)
    ctx.break_here()
    for action, item in (('redact', 'Redact automatically'), ('off', 'Off'), ('warn', 'Warn')):
        _menu(ctx, 'sensitiveTextApplyAll', item)
        ctx.wait(lambda: persisted(ctx)['preferences']['sensitiveTextCheck'].get('kinds') == dict.fromkeys(KINDS, action),
                 'every kind is saved as ' + action)
        ctx.frame('all-' + action, window='settings')


# --- Capture style

def _style(ctx, on=True):
    opened(ctx, 1)
    if on:
        live_click(ctx, 'captureStyleEnabled')
        saved(ctx, 'preferences.captureStyle.enabled', True, 1)


def _now(ctx):
    return persisted(ctx)['preferences'].get('captureStyle', {})


@recipe('capture.capture-style', red=settings_not_saved)
def capture_style(ctx):
    _style(ctx, on=False)
    ctx.expect(not _now(ctx).get('enabled'), 'capture style is off at first')
    ctx.break_here()
    for value in (True, False):
        live_click(ctx, 'captureStyleEnabled')
        saved(ctx, 'preferences.captureStyle.enabled', value, 1)
        ctx.frame('style-' + ('on' if value else 'off'), window='settings')


@recipe('capture.capture-style-look', timeout=300, red=settings_not_saved)
def capture_style_look(ctx):
    _style(ctx)
    ctx.break_here()
    seen = []
    for index, look in ((1, 'amber'), (2, 'paper'), (3, 'clear'), (0, 'graphite')):
        before = _now(ctx).get('backdrop')
        choose(ctx, 'captureStyleLook', index)
        ctx.wait(lambda: _now(ctx).get('backdrop') != before, 'the ' + look + ' look is saved')
        seen.append(json.dumps(_now(ctx)['backdrop'], sort_keys=True))
        ctx.frame('look-' + look, window='settings')
    ctx.expect(len(set(seen)) == 4, 'the four looks save four different backdrops')
    for index, size in ((2, 'large'), (0, 'small')):
        choose(ctx, 'captureStylePadding', index)
        saved(ctx, 'preferences.captureStyle.padding', size, 1)
    for control, key in (('captureStyleCorners', 'corners'), ('captureStyleShadow', 'shadow')):
        value = not _now(ctx)[key]
        live_click(ctx, control)
        saved(ctx, 'preferences.captureStyle.' + key, value, 1)
    ctx.frame('look-after', window='settings')


@recipe('capture.capture-style-custom', timeout=240, red=settings_not_saved)
def capture_style_custom(ctx):
    _style(ctx)
    choose(ctx, 'captureStyleLook', 4)
    ctx.break_here()
    for index, kind in ((0, 'color'), (3, 'none'), (1, 'gradient')):
        choose(ctx, 'captureStyleBackdrop', index)
        saved(ctx, 'preferences.captureStyle.backdrop.kind', kind, 1)
        ctx.frame('backdrop-' + kind, window='settings')


@recipe('confirm.custom-color', timeout=240, red=settings_not_saved)
def custom_color(ctx):
    _style(ctx)
    choose(ctx, 'captureStyleLook', 4)
    choose(ctx, 'captureStyleBackdrop', 0)
    saved(ctx, 'preferences.captureStyle.backdrop.kind', 'color', 1)
    before = _now(ctx)['backdrop']
    ctx.break_here()
    for button, color in (('Cancel', '#aa1122'), ('Use color', '#22aa55')):
        live_click(ctx, 'captureStyleColor')
        ctx.wait(lambda: visible(ctx, '^Backdrop color — put.gd$'), 'the color picker opens')
        ctx.click('class:QLineEdit', window='colorPicker')
        ctx.keys('Ctrl+A')
        ctx.type_text(color)
        ctx.frame('picker-' + button)
        ctx.click('text:' + button, window='colorPicker')
        ctx.wait(lambda: not visible(ctx, '^Backdrop color — put.gd$'), button + ' closes the picker')
        if button == 'Cancel':
            time.sleep(1)
            ctx.expect(_now(ctx)['backdrop'] == before, 'Cancel changes nothing')
    ctx.wait(lambda: _now(ctx)['backdrop'].get('color') == '#22aa55', 'the picked color is saved')
    ctx.frame('picked', window='settings')


# --- Error log

ENTRIES = (('upload', 'surface_upload', 'The synthetic upload was refused'),
           ('credentials', 'surface_locked', 'The synthetic key is locked'),
           ('text_recognition', 'surface_text', 'The synthetic text could not be read'))


def _errors(ctx):
    """The Error log with three problems that put.gd was told about."""
    opened(ctx, 0)
    call(ctx, 'errors.clear')
    for kind, code, message in ENTRIES:
        call(ctx, 'errors.record', {'kind': kind, 'code': code, 'message': message})
    live_click(ctx, 'settingsSection6')
    ctx.wait(lambda: page(ctx) == 'Errors', 'the Error log is open')
    _shows(ctx, {row[2] for row in ENTRIES}, 'the log lists the three problems')


def _rows(ctx):
    """The messages the table draws, as a screen reader finds them."""
    pid = ctx.geometry('settings')['pid']
    names = {node.get('name') for node in ctx.accessible({'owned': True, 'pid': pid, 'visible': True, 'showing': True})
             if node.get('role') in ('table cell', 'tree item', 'list item', 'tree table cell')}
    return {row[2] for row in ENTRIES if any(row[2] in (name or '') for name in names)}


def _shows(ctx, messages, what):
    ctx.wait(lambda: _rows(ctx) == set(messages), what)


def _logged(ctx):
    return {row['code'] for row in call(ctx, 'errors.list')['entries']}


def _another_problem(ctx):
    """The entries are back in the log just after it was cleared."""
    time.sleep(1)
    for kind, code, message in ENTRIES:
        call(ctx, 'errors.record', {'kind': kind, 'code': code, 'message': message})


@recipe('errors.table', red=lambda ctx: call(ctx, 'errors.clear'))
def errors_table(ctx):
    _errors(ctx)
    ctx.frame('listed', window='settings')
    ctx.click('text:' + ENTRIES[1][2], window='settings')
    ctx.break_here()
    ctx.wait(lambda: any(node.get('objectName') == 'errorLogDetailMessage' and ENTRIES[1][2] in (node.get('text') or node.get('name') or '')
                         for node in ctx.accessible({'owned': True, 'visible': True, 'showing': True})), 'the selected problem is explained')
    _shows(ctx, {row[2] for row in ENTRIES}, 'the log still lists every problem')
    ctx.frame('details', window='settings')


@recipe('errors.filter', timeout=180, red=lambda ctx: call(ctx, 'errors.clear'))
def errors_filter(ctx):
    _errors(ctx)
    replace(ctx, 'errorLogSearch', 'locked')
    ctx.break_here()
    _shows(ctx, {ENTRIES[1][2]}, 'search leaves the one problem that matches')
    ctx.frame('searched', window='settings')
    live_click(ctx, 'errorLogSearch')
    ctx.keys('Ctrl+A', 'Delete')
    _shows(ctx, {row[2] for row in ENTRIES}, 'an empty search lists everything')
    choose(ctx, 'errorLogKind', 1)
    _shows(ctx, {ENTRIES[0][2]}, 'one kind of action lists only its problem')
    ctx.frame('one-kind', window='settings')
    choose(ctx, 'errorLogKind', 0)
    live_click(ctx, 'errorLogOpenOnly')
    _shows(ctx, {row[2] for row in ENTRIES}, 'open problems are all still open')


@recipe('errors.clear', timeout=180, red=_another_problem)
def errors_clear(ctx):
    _errors(ctx)
    codes = {row[1] for row in ENTRIES}
    for answer in ('Esc', None):
        _menu(ctx, 'errorLogClear', 'Clear all entries…')
        ctx.wait(lambda: visible(ctx, '^Clear error log — put.gd$') or ctx.windows({'role': 'alert'}), 'clearing asks first')
        ctx.frame('confirm-' + str(answer))
        if answer:
            ctx.keys(answer)
            ctx.wait(lambda: not ctx.windows({'role': 'alert', 'visible': True, 'showing': True}), 'the question closes')
            ctx.expect(_logged(ctx) == codes, 'Escape keeps every entry')
        else:
            ctx.click('text:Clear all', window='settingsConfirm')
    ctx.break_here()
    ctx.wait(lambda: not _logged(ctx), 'the log is empty')
    _shows(ctx, set(), 'the page lists nothing')
    ctx.frame('cleared', window='settings')


# --- Advanced

LIMITS = (('concurrentUploads', '2', 2), ('imagePixels', '50', 50000000), ('clipboardTextBytes', '8', 8 * 1024 ** 2))


@recipe('advanced.resource-limits', timeout=300, red=settings_not_saved)
def resource_limits(ctx):
    opened(ctx, 3)
    original = get(ctx)['document']['limits']
    live_click(ctx, 'resourceLimitsToggle')
    ctx.use_catalog('settings', 'settings-resource-limits-expanded')
    ctx.break_here()
    try:
        for control, text, value in LIMITS:
            replace(ctx, control, text)
            saved(ctx, 'limits.' + control, value, 3)
        choose(ctx, 'maxFileBytesChoice', 1)
        saved(ctx, 'limits.maxFileBytes', None, 3)
        choose(ctx, 'maxFileBytesChoice', 0)
        saved(ctx, 'limits.maxFileBytes', 'auto', 3)
        ctx.frame('limits', window='settings')
    finally:
        patch(ctx, {'limits': original})


@recipe('advanced.history-retention', timeout=180, red=settings_not_saved)
def history_kept_30_days(ctx):
    """Picking 30 days from the list is simply accepted: no error is logged and the field isn't marked wrong."""
    opened(ctx, 3)
    call(ctx, 'errors.clear')
    ctx.break_here()
    choose(ctx, 'historyRetentionChoice', 1)
    saved(ctx, 'retention.historyRetentionDays', 30, 3)
    time.sleep(3)
    field = _nodes(ctx, objectName='historyRetentionChoice')
    ctx.expect(len(field) == 1, 'the field shows on the page')
    # A field with the red border has the error as a second line in its description.
    wrong = field[0].get('description', '').split('\n')[1:]
    ctx.note('marked wrong: ' + json.dumps(wrong))
    ctx.frame('30-days', window='settings')
    logged = [row['message'] for row in call(ctx, 'errors.list')['entries']]
    ctx.note('logged: ' + json.dumps(logged))
    ctx.fixture('resident-lifecycle').restart()
    ctx.expect(get(ctx)['document']['retention']['historyRetentionDays'] == 30, '30 days is still set after put.gd starts again')
    ctx.expect(not logged, 'no error is logged for a choice from the list', issue=2855)
    ctx.expect(not wrong, "the field isn't marked wrong", issue=2855)


@recipe('settings.footer', needs=('settings',), timeout=180, red=settings_not_saved)
def retry_saving(ctx):
    """A change that can't be saved says so, and Retry saving saves it once the file can be written again."""
    opened(ctx, 0)
    before = get(ctx)['document']['preferences']['notifications']
    folder = ctx.fixture('settings-save-failure')
    live_click(ctx, 'notifications')
    ctx.wait(lambda: _nodes(ctx, objectName='retryAutosave'), 'Settings offers Retry saving')
    ctx.frame('not-saved', window='settings')
    ctx.expect(persisted(ctx)['preferences'].get('notifications', True) == before, 'the file still has the old value')
    folder.restore()
    ctx.break_here()
    ctx.click('retryAutosave', window='settings')
    saved(ctx, 'preferences.notifications', not before, 0)
    ctx.wait(lambda: not _nodes(ctx, objectName='retryAutosave'), 'Retry saving is gone')
    ctx.frame('saved', window='settings')


END = """import os, pathlib, signal, sys, time
runtime, socket, state = pathlib.Path(os.environ['XDG_RUNTIME_DIR']), pathlib.Path(sys.argv[1]), pathlib.Path(os.environ['XDG_STATE_HOME'])
assert socket.is_relative_to(runtime) and state.resolve() != (pathlib.Path.home()/'.local/state').resolve()
process = pathlib.Path('/proc')/sys.argv[2]
assert ('XDG_RUNTIME_DIR=' + str(runtime)).encode() in (process/'environ').read_bytes().split(b'\\0')
os.kill(int(sys.argv[2]), signal.SIGKILL)
while process.exists(): time.sleep(.05)
socket.unlink(missing_ok=True)
"""


def _no_trace(ctx):
    """Red run: the note that put.gd was running is lost before it starts again."""
    reply = ctx.shell('find "${XDG_STATE_HOME:?}" -name running.json -user "$(id -u)" -print -delete')
    ctx.expect(reply['returncode'] == 0 and reply['stdout'].count('running.json') == 1, 'the note was there')


@recipe('advanced.unclean-exit', needs=('settings',), timeout=180, red=_no_trace)
def unclean_exit(ctx):
    """After put.gd was killed, Advanced says when it last stopped unexpectedly."""
    opened(ctx, 3)
    resident = ctx.fixture('resident-lifecycle')
    pid = resident.identity()['pid']
    reply = ctx.shell('python3 -c ' + shlex.quote(END) + ' ' + shlex.quote(ctx.target.socket) + ' ' + str(int(pid)), timeout=20)
    ctx.expect(reply['returncode'] == 0, 'put.gd was killed')
    ctx.break_here()
    resident.launch()
    opened(ctx, 3)
    live_click(ctx, 'debugLogging')   # brings the Diagnostics rows into view
    ctx.wait(lambda: 'stopped unexpectedly' in call(ctx, 'ui.diagnostics', {'action': 'inspect'})['uncleanExit']['text'], 'Advanced says that put.gd stopped unexpectedly')
    ctx.frame('stopped-unexpectedly', window='settings')


LOGS = """import json, os, pathlib, sys
root = pathlib.Path(os.environ['XDG_STATE_HOME'])
assert root.is_absolute() and root.resolve() != (pathlib.Path.home()/'.local/state').resolve()
files = sorted(p for p in root.rglob('*.log*') if p.is_file() and p.parent.name == 'logs')
if sys.argv[1] == 'mark':
    with files[0].open('a') as out: out.write(sys.argv[2] + '\\n')
print(json.dumps([p.name for p in files if sys.argv[2] in p.read_text(errors='replace')]))
"""
MARK = 'synthetic line from an earlier problem'


def _logs(ctx, action='look'):
    """The log files that hold the marked line. 'mark' first adds the line to one of them."""
    reply = ctx.shell('python3 -c ' + shlex.quote(LOGS) + ' ' + action + ' ' + shlex.quote(MARK))
    ctx.expect(reply['returncode'] == 0, 'the private log folder can be read')
    return json.loads(reply['stdout'])


@recipe('advanced.clear-logs', 'confirm.clear-logs', timeout=180, red=lambda ctx: _logs(ctx, 'mark'))
def clear_logs(ctx):
    opened(ctx, 3)
    ctx.expect(bool(_logs(ctx, 'mark')), 'a log file holds a line from an earlier problem')
    for answer in ('Return', 'Esc', None):
        scroll_click(ctx, 'clearLogs', after_window='settingsConfirm')
        ctx.wait(lambda: visible(ctx, '^Clear logs — put.gd$'), 'clearing logs asks first')
        ctx.use_catalog('settingsConfirm', 'confirm-clear-logs')
        ctx.focus('settingsConfirm')
        ctx.frame('ask-' + str(answer), window='settingsConfirm', reference='confirm-clear-logs')
        if answer:
            ctx.keys(answer)
        else:
            ctx.click('confirmDiscard', window='settingsConfirm')
        ctx.wait(lambda: not visible(ctx, '^Clear logs — put.gd$'), 'the question closes')
        if answer:
            time.sleep(1)
            ctx.expect(bool(_logs(ctx)), answer + ' keeps the logs')
    time.sleep(1)
    ctx.break_here()
    ctx.wait(lambda: not _logs(ctx), 'the line is gone from every log file')
    ctx.frame('cleared', window='settings')


@recipe('confirm.message', timeout=180, red=other_clipboard)
def confirm_message(ctx):
    """A person can read the question, and select its text to pass it on."""
    opened(ctx, 3)
    write_clipboard(ctx, 'text from before')
    scroll_click(ctx, 'clearLogs', after_window='settingsConfirm')
    ctx.wait(lambda: visible(ctx, '^Clear logs — put.gd$'), 'the question opens')
    ctx.focus('settingsConfirm')
    ctx.click('text-glob:Delete every put.gd log file*', window='settingsConfirm')
    ctx.keys('Ctrl+A', 'Ctrl+C')
    ctx.break_here()
    try:
        ctx.wait(lambda: 'Delete every put.gd log file' in clipboard_text(ctx), 'the selected consequences are copied')
        ctx.frame('selected')
    finally:
        ctx.keys('Esc')


@recipe('diagnostics.folder', needs=('file-dialog-fallback',), timeout=240, red=settings_not_saved)
def package_folder(ctx):
    from . import dialogs
    dialogs._backend(ctx, 'fallback')
    files = dialogs._files(ctx)
    open_package(ctx)
    inspect = lambda: call(ctx, 'ui.fileDialog', {'dialog': 'diagnosticsFolder', 'action': 'inspect'})
    ctx.break_here()
    ctx.click('text:Choose folder…', window='diagnostics')
    dialogs._ready(ctx, inspect, 'fallback', 'folder')
    dialogs._input(ctx, 'fallback', files['folder'], 'folder', inspect)
    if inspect()['open']:
        ctx.click('text:Choose', window='putgdFileDialog')
    ctx.wait(lambda: package(ctx)['folder'].rstrip('/') == files['folder'], 'the chosen folder is where packages go')
    ctx.wait(lambda: files['folder'] in json.dumps(persisted(ctx)), 'the choice is remembered')
    ctx.frame('chosen')
    ctx.click('text:Use default', window='diagnostics')
    ctx.wait(lambda: package(ctx)['folder'].rstrip('/') != files['folder'], 'Use default goes back')
    package_click(ctx, 'closePackage')


# --- Save & share

@recipe('save-share.help-toggles', timeout=480, red=lambda ctx: live_click(ctx, 'collisionPolicyHelp'))
def save_share_help(ctx):
    opened(ctx, 4)
    before = get(ctx)['document']
    for name in ('collisionPolicyHelp', 'linkFormatHelp', 'namingModeHelp', 'uploadClipboardBehaviorHelp',
                 'customFileNamePatternToggleHelp'):
        exercise_disclosure(ctx, name, 4)
    ctx.expect(persisted(ctx) == before, 'reading help changes no setting')


# --- Hotkeys

def _records_again(ctx):
    """Red run: the hotkey is being recorded after all."""
    live_click(ctx, 'settingsSection2')
    live_click(ctx, 'recordRegionShortcut')
    ctx.wait(lambda: recording(ctx, 'region'), 'the recorder is on again')


@recipe('shortcuts-page.focus-loss', timeout=180, red=_records_again)
def recording_left(ctx):
    """Leaving the page while a hotkey is being recorded stops the recording and changes nothing."""
    opened(ctx, 2)
    before = get(ctx)['document']['actions']['region'].get('shortcut')
    live_click(ctx, 'recordRegionShortcut')
    ctx.wait(lambda: recording(ctx, 'region'), 'the hotkey is being recorded')
    ctx.frame('recording', window='settings')
    live_click(ctx, 'settingsSection0')
    ctx.break_here()
    ctx.wait(lambda: not recording(ctx, 'region'), 'leaving the page stops the recording')
    ctx.expect(get(ctx)['document']['actions']['region'].get('shortcut') == before, 'the hotkey is as it was')
    ctx.frame('left', window='settings')
