"""Settings that had no recipe: capture style, sensitive text, error log, limits, logs, help."""
from __future__ import annotations

import json
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import in_turn
from .breaks import other_clipboard, settings_not_saved, write_clipboard
from .history import _nodes
from .settings import (call, choose, clipboard_text, exercise_disclosure, frame, get, open_package, opened,
                       package, package_click, patch,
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


# --- Advanced

LIMITS = (('concurrentUploads', '2', 2), ('imagePixels', '50', 50000000), ('clipboardTextBytes', '8', 8 * 1024 ** 2),
          ('maxFiles', '2', 2))


@recipe('advanced.resource-limits', needs=('diagnostics-upload',), timeout=480, red=in_turn.red)
@in_turn.check
def resource_limits(ctx):
    """Each limit is kept as it was typed, and put.gd keeps to one: with 2 files in a batch it takes two at once and refuses three."""
    from .settings_effects import _files, _finished, _upload
    opened(ctx, 3, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    original = get(ctx)['document']['limits']
    live_click(ctx, 'resourceLimitsToggle')
    ctx.use_catalog('settings', 'settings-resource-limits-expanded')

    def kept(control, value, change):
        def seen():
            try:
                saved(ctx, 'limits.' + control, value, 3)
            finally:
                in_turn.found(ctx, limit=control, put_gd_has=get(ctx)['document']['limits'].get(control))
        in_turn.act(ctx, change, seen, shows='limits.' + control + ' accepted by resident')

    def three_at_once():
        """What put.gd says to three files, and to two of them."""
        three = _files(ctx, 'three', a__txt=1, b__txt=2, c__txt=3)
        ctx.wait(lambda: call(ctx, 'ui.snapshot').get('operationsReady'), 'put.gd has started')
        said = []

        def answer():
            said[:] = [json.loads(ctx.cli('upload.files', json.dumps({'paths': three}))['stdout'])]
            return (said[0].get('error') or {}).get('code') != 'initializing'
        ctx.wait(answer, 'put.gd answers', timeout=30)
        error = said[0].get('error') or {}
        if said[0].get('ok'):
            _finished(ctx, said[0]['result']['operationId'], None)
        reason = 'exceeds the Files in a batch limit of 2' in error.get('message', '')
        in_turn.found(ctx, files_at_once=3, taken=bool(said[0].get('ok')), code=error.get('code'), says_that_the_limit_is_2=reason)
        ctx.expect(error.get('code') == 'input_excessive' and reason, 'three files at once are refused, for the limit of 2')
        _upload(ctx, three[:2])
    try:
        for control, text, value in LIMITS:
            kept(control, value, lambda: replace(ctx, control, text))
        for index, value in ((1, None), (0, 'auto')):
            kept('maxFileBytes', value, lambda: choose(ctx, 'maxFileBytesChoice', index))
        in_turn.setting(ctx, {'limits': {'maxFiles': 100}}, three_at_once, shows='three files at once are refused, for the limit of 2')
        ctx.frame('limits', window='settings')
    finally:
        patch(ctx, {'limits': original})
    in_turn.end(ctx)


@recipe('advanced.history-retention', needs=('diagnostics-upload',), timeout=700, red=in_turn.red)
@in_turn.check
def history_kept_30_days(ctx):
    """Picking 30 days from the list is simply accepted: no error is logged and the field isn't marked wrong. It is still set after a restart,
    and an upload of 60 days is gone then, while one of 10 days is still there."""
    from .settings_effects import _files, _listed, _start_again, _upload
    opened(ctx, 3, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    # After a start the saved login stays locked unless this is on, and a red run uploads after a start.
    patch(ctx, {'preferences': {'unlockCredentialsAtStartup': True}})
    turn = iter(range(1, 20))
    call(ctx, 'errors.clear')
    pick = lambda: choose(ctx, 'historyRetentionChoice', 1)
    is_saved = lambda: saved(ctx, 'retention.historyRetentionDays', 30, 3)

    def wrong_number():
        replace(ctx, 'historyRetentionChoice', '99999')     # put.gd takes 1 to 36500 days
        time.sleep(3)

    def pick_again():
        call(ctx, 'errors.clear')
        pick()
        is_saved()
        time.sleep(3)

    def not_marked():
        nodes = {node.get('objectName'): node for node in _nodes(ctx)}
        if not ctx.profile.get('at_spi', {}).get('object_names', True):
            # Mint's Qt passes on none of put.gd's own names: the field and the text in it stand in the row of their label.
            label = next((n['rect'] for n in _nodes(ctx) if n.get('name') == 'Keep history for' and n.get('rect')), None)
            row = [n for n in _nodes(ctx) if label and n.get('rect') and n['role'] in ('combo box', 'text')
                   and n['rect'][1] <= label[1] + label[3] / 2 <= n['rect'][1] + n['rect'][3]]
            nodes = {name: n for name, role in (('historyRetentionDays', 'text'), ('historyRetentionChoice', 'combo box')) for n in row if n['role'] == role}
        ctx.expect('historyRetentionChoice' in nodes, 'the field shows on the page')
        # put.gd marks the list (a choice it refuses, #2855) or the text field in it (a number typed there): the error is then a second
        # line in its description. A typed one also shows as a red sentence below the field.
        wrong = [line for name in ('historyRetentionChoice', 'historyRetentionDays') for line in nodes.get(name, {}).get('description', '').split('\n')[1:]]
        below = nodes.get('historyRetentionChoiceError', {})
        wrong += [text for text in (below.get('text') or below.get('name'),) if text]
        in_turn.found(ctx, marked_wrong=wrong)
        ctx.expect(not wrong, "the field isn't marked wrong", issue=2855)

    def not_logged():
        logged = [row['message'] for row in call(ctx, 'errors.list')['entries']]
        in_turn.found(ctx, logged=logged)
        ctx.expect(not logged, 'no error is logged for a choice from the list', issue=2855)

    gone = 'after a start the upload of 60 days is gone and the one of 10 days is there'

    def after_a_restart():
        ctx.wait(lambda: ctx.call('setup.credentialHint', {'profileId': get(ctx)['document']['captureDefaults']['profileId'],
                 'expectedRevision': get(ctx)['metadata']['observedRevision']})['available'], 'the saved login is unlocked', timeout=15)
        made = {}
        for days in (60, 10):
            n = next(turn)
            made[days] = _upload(ctx, _files(ctx, 'kept%d' % n, **{'kept%d__txt' % n: n}))['id']
        _start_again(ctx, {identity: days for days, identity in made.items()})
        there = lambda: [days for days, identity in made.items() if identity in _listed(ctx)]
        try:
            in_turn.stays(ctx, lambda: there() == [10], gone)
        finally:
            kept = get(ctx)['document']['retention']['historyRetentionDays']
            in_turn.found(ctx, days_after_a_restart=kept, ages_in_days_of_the_uploads_still_there=there())
        ctx.expect(kept == 30, '30 days is still set after put.gd starts again')
    in_turn.act(ctx, pick, is_saved, shows='retention.historyRetentionDays accepted by resident', kept=in_turn.SCREEN)
    time.sleep(3)
    in_turn.look(ctx, wrong_number, not_marked, pick_again, shows="the field isn't marked wrong")
    in_turn.look(ctx, wrong_number, not_logged, pick_again, shows='no error is logged for a choice from the list')
    ctx.frame('30-days', window='settings')
    days = lambda number: patch(ctx, {'retention': {'historyRetentionDays': number}})
    in_turn.look(ctx, lambda: days(90), after_a_restart, lambda: days(30), shows=gone)
    in_turn.end(ctx)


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


def killed(ctx, resident):
    pid = resident.identity()['pid']
    reply = ctx.shell('python3 -c ' + shlex.quote(END) + ' ' + shlex.quote(ctx.target.socket) + ' ' + str(int(pid)), timeout=20)
    ctx.expect(reply['returncode'] == 0, 'put.gd was killed')


def unclean_exit_shows(ctx):
    """Scroll down Advanced until the sentence about the last unclean exit is inside the window."""
    live_click(ctx, 'debugLogging')   # a little above it
    for _ in range(12):
        box, nodes = ctx.geometry('settings'), _nodes(ctx, objectName='uncleanExit')
        if len(nodes) == 1 and nodes[0].get('rect'):
            _, y, _, height = nodes[0]['rect']
            if box['y'] + 60 < y and y + height < box['y'] + box['height'] - 20:
                return
        scale = box.get('scale', 1)
        ctx.focus('settings')
        ctx.scroll(round((box['x'] - box.get('screen_x', 0) + box['width'] - 24) * scale),
                   round((box['y'] - box.get('screen_y', 0) + box['height'] / 2) * scale), -3, head=box.get('head'), search=True)
        time.sleep(.5)
    ctx.expect(False, 'the sentence about the last unclean exit can be scrolled into the window')


LOGS = """import json, os, pathlib, sys
root = pathlib.Path(os.environ['XDG_STATE_HOME'])
assert root.is_absolute() and root.resolve() != (pathlib.Path.home()/'.local/state').resolve()
files = sorted((root/'putgd'/'logs').glob('putgd-*.jsonl'))
if sys.argv[1] == 'mark':
    with files[0].open('a') as out: out.write(sys.argv[2] + '\\n')
if sys.argv[1] == 'unmark':
    for p in files:
        lines = p.read_text(errors='replace').splitlines(True)
        if any(sys.argv[2] in line for line in lines): p.write_text(''.join(line for line in lines if sys.argv[2] not in line))
print(json.dumps([p.name for p in files if sys.argv[2] in p.read_text(errors='replace')]))
"""
MARK = 'synthetic line from an earlier problem'


def _logs(ctx, action='look'):
    """The log files that hold the marked line. 'mark' first adds the line to one of them, 'unmark' takes it out."""
    reply = ctx.shell('python3 -c ' + shlex.quote(LOGS) + ' ' + action + ' ' + shlex.quote(MARK))
    ctx.expect(reply['returncode'] == 0, 'the private log folder can be read')
    return json.loads(reply['stdout'])


@recipe('advanced.clear-logs', 'confirm.clear-logs', timeout=300, red=in_turn.red)
@in_turn.check
def clear_logs(ctx):
    """Return and Esc keep the logs; only the button that says so clears them."""
    opened(ctx, 3)
    ctx.expect(bool(_logs(ctx, 'mark')), 'a log file holds a line from an earlier problem')

    def answered(answer):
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
        time.sleep(1)

    def there(words, wanted):
        try:
            ctx.wait(lambda: bool(_logs(ctx)) is wanted, words, timeout=5)
        finally:
            in_turn.found(ctx, log_files_with_the_line=len(_logs(ctx)))
    for answer in ('Return', 'Esc'):
        answered(answer)
        # Red: the line is gone although the person said no.
        in_turn.look(ctx, lambda: _logs(ctx, 'unmark'), lambda: there(answer + ' keeps the logs', True), lambda: _logs(ctx, 'mark'),
                     shows=answer + ' keeps the logs', names=['confirm.clear-logs'])
    gone = 'the line is gone from every log file'
    in_turn.act(ctx, lambda: answered(None), lambda: there(gone, False), shows=gone, names=['advanced.clear-logs'])
    ctx.frame('cleared', window='settings')
    in_turn.end(ctx)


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


@recipe('diagnostics.folder', needs=('file-dialog-fallback',), timeout=420, red=in_turn.red)
@in_turn.check
def package_folder(ctx):
    """Choose folder: the package lies in that folder, also after the window was closed. Use default goes back."""
    from . import dialogs
    from .settings_effects import _package_closes, _package_opens, _package_saved
    dialogs._backend(ctx, 'fallback')
    files = dialogs._files(ctx)
    other = files['root'] + '/Other folder'
    if ctx.shell('mkdir -m 700 -- ' + shlex.quote(other))['returncode']:
        ctx.blocked('the second folder could not be made')
    open_package(ctx)
    inspect = lambda: call(ctx, 'ui.fileDialog', {'dialog': 'diagnosticsFolder', 'action': 'inspect'})
    folder = lambda: package(ctx)['folder'].rstrip('/')

    def pick(path):
        ctx.click('text:Choose folder…', window='diagnostics')
        dialogs._ready(ctx, inspect, 'fallback', 'folder')
        dialogs._input(ctx, 'fallback', path, 'folder', inspect)
        if inspect()['open']:
            ctx.click('text:Choose', window='putgdFileDialog')
        ctx.wait(lambda: folder() == path, 'the window takes the folder')

    def reopened():
        _package_closes(ctx)
        _package_opens(ctx)

    def remembered():
        in_turn.found(ctx, the_window_names_the_chosen_folder=folder() == files['folder'])
        ctx.expect(folder() == files['folder'], 'the choice is remembered')
        ctx.expect(files['folder'] in json.dumps(persisted(ctx)), 'the choice is in the settings file')

    def lands():
        try:
            path = _package_saved(ctx)['path']
            inside = path.startswith(files['folder'] + '/') and not ctx.shell('test -s ' + shlex.quote(path))['returncode']
            in_turn.found(ctx, the_package_lies_in_the_chosen_folder=inside)
            ctx.expect(inside, 'the package lies in the chosen folder')
        finally:
            reopened()

    def default():
        in_turn.found(ctx, back_to_the_default=folder() != files['folder'])
        ctx.wait(lambda: folder() != files['folder'], 'Use default goes back')

    in_turn.act(ctx, lambda: (pick(files['folder']), reopened()), remembered, shows='the choice is remembered')
    ctx.frame('chosen')
    in_turn.look(ctx, lambda: pick(other), lands, lambda: pick(files['folder']), shows='the package lies in the chosen folder')
    in_turn.act(ctx, lambda: ctx.click('text:Use default', window='diagnostics'), default, shows='Use default goes back')
    package_click(ctx, 'closePackage')
    in_turn.end(ctx)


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
