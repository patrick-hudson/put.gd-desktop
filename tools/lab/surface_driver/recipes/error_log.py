"""Settings, Error log: what it says about uploads that really failed, and how a person gets rid of it."""
from __future__ import annotations

import re

from ..api import recipe
from . import destinations, history, in_turn, settings_effects
from .settings import call, choose, get, opened, page, replace, visible
from .settings_input import click as live_click
from .settings_pages import _menu

CELLS = ('table cell', 'tree item', 'list item', 'tree table cell')
UPLOAD, LOCAL = 'Upload', 'Local copy'      # what the column Action says
FAILED = ('history_retry_upload', 'history_retry_local')


def _nodes(ctx, **query):
    return ctx.accessible(dict(owned=True, visible=True, showing=True, pid=ctx.geometry('settings')['pid'], **query))


def _rows(ctx):
    """What the table says, row by row, each from left to right, as a screen reader finds it."""
    table = _nodes(ctx, name='Error log entries, newest first')
    if len(table) != 1:
        return []       # put.gd hides an empty table
    lines = {}
    for cell in _nodes(ctx, within=table[0]['rect']):
        if cell.get('role') in CELLS and cell.get('name') and cell.get('bounds'):
            lines.setdefault(cell['bounds']['y'], []).append(cell)
    return [sorted(lines[y], key=lambda cell: cell['bounds']['x']) for y in sorted(lines)]


def _words(rows):
    return [[cell['name'] for cell in row] for row in rows]


def _table(ctx, **files):
    """What the table says, for the file that is kept. An uploaded file's name is part of its link, and no link may be kept: it is called what it is."""
    known = {row['name']: 'the file of the ' + what.replace('_', ' ') for what, row in files.items()}
    return [[known.get(word, word) for word in row] for row in _words(_rows(ctx))]


def _row(ctx, action):
    """The one row of this action."""
    rows = [row for row in _rows(ctx) if action in [cell['name'] for cell in row]]
    return rows[0] if len(rows) == 1 else []


def _actions(ctx):
    return sorted(word for row in _words(_rows(ctx)) for word in row if word in (UPLOAD, LOCAL))


def _says(ctx):
    """Everything that can be read in the window."""
    return {node.get('name') for node in _nodes(ctx)} | {node.get('text') for node in _nodes(ctx)}


def _why(ctx, row, local=False):
    """Why it failed, from the upload itself and not from the Error log."""
    item, = call(ctx, 'operation.inspect', {'id': row['operation_id']})['items']
    return (item['local'] if local else item)['error']['message']


def _failed(ctx):
    """An upload that the server refused and a local copy that couldn't be saved, and the page that lists both."""
    upload, local = (ctx.fixture(name) for name in FAILED)
    _open(ctx)
    ctx.wait(lambda: _actions(ctx) == [LOCAL, UPLOAD], 'the log lists the two failures and nothing else')
    return upload, local


def _open(ctx):
    opened(ctx, 0)
    live_click(ctx, 'settingsSection6')
    ctx.wait(lambda: page(ctx) == 'Errors', 'the Error log is open')


def _filter(ctx, kind='', search='', resolved=True):
    """The filters are set without the pointer: to break something, or to begin again."""
    ctx.view('ui.errorLog', {'action': 'setFilter', 'kind': kind, 'search': search, 'showResolved': resolved})


def _uploaded(ctx, row):
    """Try the refused upload again, as History does; the server takes it now."""
    ctx.call('operation.retry', {'id': row['operation_id']})
    ctx.wait(lambda: ctx.call('history.detail', {'id': row['id']})['uploadStatus'] == 'uploaded', 'the upload works the second time', timeout=60)


def _entries(ctx):
    return {entry['id']: entry for entry in call(ctx, 'errors.list', {'limit': 100})['entries']}


@recipe('errors.table', needs=FAILED, destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def table(ctx):
    """Each failure has a row with its time, file, destination and reason. Selecting it explains it; once the retry worked it is Resolved."""
    upload, local = _failed(ctx)
    wanted = {UPLOAD: [upload['name'], 'Synthetic loopback S3', 'Open'], LOCAL: [local['name'], 'Open']}
    why = {UPLOAD: _why(ctx, upload), LOCAL: _why(ctx, local, local=True)}
    tells = 'each failure has a row with its time, file, destination, reason and that it is open'

    def told(action):
        words = [cell['name'] for cell in _row(ctx, action)]
        # A long reason is cut off in the row; below the table it is whole.
        return set(wanted[action]) <= set(words) and any(re.search(r'\d:\d\d', word) for word in words) and any(
            len(word) > 12 and why[action].startswith(word.rstrip('…')) for word in words)

    def listed():
        try:
            ctx.wait(lambda: told(UPLOAD) and told(LOCAL), tells)
        finally:
            in_turn.found(ctx, the_table_says=_table(ctx, upload=upload, local_copy=local))
    in_turn.look(ctx, lambda: _filter(ctx, kind='local_save'), listed, lambda: _filter(ctx), shows=tells)
    ctx.frame('listed', window='settings')

    explains = 'selecting the failed upload says below the table which file it was, the whole reason, and offers to try again'

    def explained():
        parts = {'which file': 'Upload: ' + upload['name'], 'the whole reason': why[UPLOAD], 'another try': 'Retry upload'}
        missing = lambda: [part for part, words in parts.items() if words not in _says(ctx)]
        try:
            ctx.wait(lambda: not missing(), explains)
        finally:
            in_turn.found(ctx, missing_below_the_table=missing())

    def select():
        spot = _row(ctx, UPLOAD)[0]['bounds']
        ctx.click_at(spot['x'] + spot['width'] // 2, spot['y'] + spot['height'] // 2)
    in_turn.act(ctx, select, explained, shows=explains)
    ctx.frame('explained', window='settings')

    settles = 'after a retry that worked the row says Resolved, and the other one still Open'

    def settled():
        states = lambda: [(_words([_row(ctx, action)])[0] or [''])[-1] for action in (UPLOAD, LOCAL)]
        try:
            ctx.wait(lambda: states() == ['Resolved: Uploaded', 'Open'], settles, timeout=30)
        finally:
            in_turn.found(ctx, upload_and_local_copy_are=states())
    in_turn.act(ctx, lambda: live_click(ctx, 'errorLogStep_retry'), settled, shows=settles)
    ctx.expect(history._object(ctx, ctx.call('history.detail', {'id': upload['id']})) == 'same',
               'the file is on the server now, byte for byte')
    ctx.frame('resolved', window='settings')
    in_turn.end(ctx)


@recipe('errors.filter', needs=FAILED, destinations=('local',), timeout=600, red=in_turn.red)
@in_turn.check
def filters(ctx):
    """Search, the kind of action and Open problems only: each leaves exactly the rows that fit."""
    upload, local = _failed(ctx)
    ctx.expect(upload['name'] != local['name'], 'the two files have different names')
    steps = [('a search for the name of the local file', lambda: replace(ctx, 'errorLogSearch', local['name']), [LOCAL]),
             ('a search for the destination', lambda: replace(ctx, 'errorLogSearch', 'Synthetic loopback'), [UPLOAD]),
             ('the kind Upload', lambda: choose(ctx, 'errorLogKind', 1), [UPLOAD]),
             ('the kind Local copy', lambda: choose(ctx, 'errorLogKind', 4), [LOCAL]),
             ('a kind that has no failure', lambda: choose(ctx, 'errorLogKind', 3), []),
             ('Open problems only', lambda: live_click(ctx, 'errorLogOpenOnly'), [LOCAL])]
    for index, (name, do, left) in enumerate(steps):
        if name == 'Open problems only':
            _uploaded(ctx, upload)
            ctx.wait(lambda: 'Resolved: Uploaded' in _words([_row(ctx, UPLOAD)])[0], 'the upload is resolved')
        shows = name + ' leaves ' + (' and '.join(left) or 'nothing, and the page says so')

        def seen():
            fits = lambda: _actions(ctx) == left and len(_rows(ctx)) == len(left) and (
                bool(left) or 'No entries match these filters.' in _says(ctx))
            try:
                in_turn.stays(ctx, fits, shows)
            finally:
                in_turn.found(ctx, filter=name, the_table_says=_table(ctx, upload=upload, local_copy=local))
        in_turn.act(ctx, do, seen, shows=shows)
        ctx.frame('filter-%d' % index, window='settings')
        _filter(ctx)
        ctx.wait(lambda: _actions(ctx) == [LOCAL, UPLOAD], 'without a filter both are listed again')
    in_turn.end(ctx)


@recipe('errors.clear', needs=(*FAILED, 'upload-failed'), destinations=('local',), timeout=480, red=in_turn.red)
@in_turn.check
def clear(ctx):
    """Clear asks first. Escape and Cancel keep everything, Clear resolved takes only what is resolved, and Clear all empties the log."""
    uploads = [ctx.fixture(name) for name in ('upload-failed', 'history_retry_upload')]
    local = ctx.fixture('history_retry_local')
    for row in uploads:
        _uploaded(ctx, row)
    _open(ctx)
    of = lambda row: next(key for key, entry in _entries(ctx).items() if entry.get('historyId') == row['id'])
    ctx.wait(lambda: sorted(entry['resolved'] for entry in _entries(ctx).values()) == [False, True, True], 'the log has two resolved failures and an open one')
    ctx.left, open_one = set(_entries(ctx)), {of(local)}

    def ask(item, answer):
        _menu(ctx, 'errorLogClear', item)
        ctx.wait(lambda: visible(ctx, '^Clear error log — put.gd$'), 'clearing asks first')
        ctx.frame('ask')
        if answer == 'Esc':
            ctx.focus('settingsConfirm', raise_window=False)
            ctx.keys('Esc')
        else:
            ctx.click('text:' + answer, window='settingsConfirm')
        ctx.wait(lambda: not visible(ctx, '^Clear error log — put.gd$'), 'the question closes')
        ctx.focus('settings')   # the next click is meant for this window again, not for the question

    def holds(wanted, shows):
        """Exactly these are left, in the log and in the table."""
        right = lambda: set(_entries(ctx)) == wanted() and len(_rows(ctx)) == len(wanted()) and (
            bool(wanted()) or 'No errors.' in _says(ctx))
        try:
            in_turn.stays(ctx, right, shows)
        finally:
            in_turn.found(ctx, looked_for=shows, the_table_says=_table(ctx, first_upload=uploads[0], second_upload=uploads[1], local_copy=local))

    keeps = 'Escape and Cancel keep every entry'

    def kept():
        for answer in ('Esc', 'Cancel'):
            ask('Clear all entries…', answer)
            holds(lambda: ctx.left, keeps)
    lost = of(uploads[0])
    # What is cleared doesn't come back, so a red run goes on without it.
    in_turn.look(ctx, lambda: call(ctx, 'errors.clear', {'ids': [lost]}), kept, lambda: ctx.left.discard(lost), shows=keeps)
    for item, answer, wanted, shows in (
            ('Clear resolved entries…', 'Clear resolved', open_one, 'Clear resolved leaves the one failure that is still open'),
            ('Clear all entries…', 'Clear all', set(), 'Clear all leaves nothing, and the page says so')):
        in_turn.act(ctx, lambda: ask(item, answer), lambda: holds(lambda: wanted, shows), shows=shows)
        ctx.frame('after-' + answer.lower().replace(' ', '-'), window='settings')
    in_turn.end(ctx)


@recipe('errors.unlock', needs=('destinations-uncached',), timeout=420, red=in_turn.red)
@in_turn.check
def unlock(ctx):
    """An upload failed because the saved login wasn't loaded. Unlock in its entry loads it, and then Retry uploads the file."""
    _, profiles = destinations._open(ctx, saved_credentials=True, fixture='destinations-uncached')
    identity = profiles[0]['id']
    destinations._uploads(ctx)
    call(ctx, 'settings.patch', {'patch': {'captureDefaults': {'destination': 'upload', 'profileId': identity}},
                                 'expectedRevision': get(ctx)['metadata']['observedRevision']})
    ctx.expect(not destinations._hint(ctx, identity)['available'], 'the saved login is not loaded')
    # An uploaded file's name is part of its link, and no part of a link may be in the name of a frame: not 'locked'.
    item, = settings_effects._refused(ctx, settings_effects._upload(ctx, settings_effects._files(ctx, 'waits', harbour__png=1), state=None))['items']
    row = item['artifact']['id']
    opened(ctx, 0, fixture='destinations-uncached')
    live_click(ctx, 'settingsSection6')
    ctx.wait(lambda: page(ctx) == 'Errors', 'the Error log is open')
    ctx.wait(lambda: _row(ctx, UPLOAD), 'the log lists the upload')
    spot = _row(ctx, UPLOAD)[0]['bounds']
    ctx.click_at(spot['x'] + spot['width'] // 2, spot['y'] + spot['height'] // 2)
    ctx.wait(lambda: 'Unlock saved credentials' in _says(ctx), 'the entry offers to unlock the saved login')
    ctx.frame('locked', window='settings')
    status = lambda: ctx.call('history.detail', {'id': row})['uploadStatus']
    shows = 'after Unlock the saved login is loaded, and the page says that a retry is next'

    def loaded():
        there = lambda: (destinations._hint(ctx, identity)['available'], 'Credentials loaded. Choose Retry upload to try again.' in _says(ctx))
        try:
            # 26.1222.9898 and older look for the login of an upload that never began, and find none.
            ctx.wait(lambda: there() == (True, True), shows, timeout=20,
                     known=lambda: 3125 if 'Destination is unavailable. Restore access to it in Destinations.' in _says(ctx) else None)
        finally:
            in_turn.found(ctx, login_loaded=there()[0], the_page_says_so=there()[1], the_upload_is=status())
    in_turn.act(ctx, lambda: live_click(ctx, 'errorLogStep_unlock_credentials'), loaded, shows=shows)
    ctx.frame('unlocked', window='settings')
    live_click(ctx, 'errorLogStep_retry')
    ctx.wait(lambda: status() == 'uploaded', 'Retry uploads the file now', timeout=60)
    ctx.wait(lambda: 'Resolved: Uploaded' in _words([_row(ctx, UPLOAD)])[0], 'the entry is resolved')
    ctx.frame('uploaded', window='settings')
    in_turn.end(ctx)
