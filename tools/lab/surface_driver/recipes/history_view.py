"""History's filters, details switch, selection header, empty list and row menu."""
from __future__ import annotations

import time

from tools.lab.surface_driver.api import recipe
from . import in_turn
from .breaks import other_clipboard, server_stops, write_clipboard
from .history import (_click_history_node, _copied_row_details, _distinct_text, _focus_items, _listed_names, _open, _result, _row,
                      _search, _searched_row_node, _state, _undone, _wait_menu)

# The first choice of each of the three, and what it must list of what the check uploads.
MATCH = {'uploadStatus': ('uploaded', ['kept.png', 'bare.png']), 'localStatus': ('saved', ['kept.png']), 'remoteStatus': ('available', ['kept.png', 'bare.png'])}
FILTERS = (('Upload state', 'uploadStatus'), ('Local-copy state', 'localStatus'), ('Remote file state', 'remoteStatus'))


def _filter(ctx, label, key, down=1):
    """Add one filter from the Filter menu, with the pointer and the keyboard."""
    ctx.click('historyFiltersExpanded', window='history')
    _wait_menu(ctx, label)
    ctx.click('text:' + label, window='historyAddFilterMenu')
    ctx.focus('history', raise_window=False)
    ctx.keys('Home', *['Down'] * down, 'Return')
    ctx.wait(lambda: _state(ctx)['query'][key] and not _state(ctx)['busy'], label + ' filters the list')
    ctx.keys('Esc')


def _chips(ctx):
    return {chip['key'] for chip in _state(ctx)['filterChips']}


@recipe('history.filters', needs=('diagnostics-upload',), timeout=420, red=in_turn.red)
@in_turn.check
def filters(ctx):
    """Uploaded, Saved and Available, each alone: the list shows exactly the items it must, and the filter's label is under the header."""
    from . import settings_effects as effects
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    # One with a copy on this computer, one without, and one that the server refused and that has no copy either.
    effects._upload(ctx, effects._files(ctx, 'filtered', kept__png=1))
    effects.patch(ctx, {'archive': {'keepUploads': False}})
    effects._upload(ctx, effects._files(ctx, 'filtered', bare__png=2))
    effects._uploads_fail(ctx)
    effects._refused(ctx, effects._upload(ctx, effects._files(ctx, 'filtered', broken__png=3), state=None))
    names = ('kept.png', 'bare.png', 'broken.png')
    _open(ctx)
    ctx.wait(lambda: len(_listed_names(ctx)) == 3, 'without a filter the list shows all three')
    ctx.frame('without-a-filter', window='history')
    for label, key in FILTERS:
        value, wanted = MATCH[key]
        shows, rows = label + ' lists exactly ' + ' and '.join(wanted), []

        def right():
            rows[:] = _listed_names(ctx)
            return len(rows) == len(wanted) and all(sum(name in row for row in rows) == 1 for name in wanted)

        def listed():
            try:
                in_turn.stays(ctx, right, shows)
            finally:
                in_turn.found(ctx, filter=label, listed=[name for name in names if any(name in row for row in rows)], number_of_rows=len(rows))
        _filter(ctx, label, key)
        ctx.expect(_state(ctx)['query'][key] == value and _chips(ctx) == {key}, 'the filter shows its own label under the header')
        # Red: the label is there, and the list is the one without the filter.
        in_turn.look(ctx, lambda: _undone(action='clearFilters', scope='all')(ctx), listed,
                     lambda: ctx.view('ui.history', {'action': 'setFilter', 'key': key, 'value': value}), shows=shows)
        ctx.frame('filtered-' + key, window='history')
        ctx.view('ui.history', {'action': 'clearFilters', 'scope': 'all'})
        ctx.wait(lambda: not _chips(ctx) and not _state(ctx)['busy'], 'no filter is left')
    in_turn.end(ctx)


@recipe('history.filter-chips', needs=('history_rows',), timeout=240, red=_undone(action='setFilter', key='localStatus', value='saved'))
def filter_chips(ctx):
    ctx.fixture('history_rows')
    _open(ctx)
    for label, key in FILTERS[:2]:
        _filter(ctx, label, key)
    ctx.frame('two-filters', window='history')
    _click_history_node(ctx, {'name': 'Remove local copy filter*', 'role': 'push button'})
    ctx.break_here()
    ctx.wait(lambda: _chips(ctx) == {'uploadStatus'} and not _state(ctx)['query']['localStatus'], 'the crossed-out filter is gone and the other stays')
    chip = _click_history_node(ctx, {'name': 'Edit filter: Upload state*', 'role': 'push button'})
    ctx.frame('editor-open', window='history')
    ctx.keys('Esc')
    # An empty list offers the same in its middle: this is the one in the row of the filters.
    box = ctx.geometry('history')
    _click_history_node(ctx, {'name': 'Clear filters', 'role': 'push button',
                              'within': [box['x'], chip['rect'][1] - 12, box['width'], chip['rect'][3] + 24]})
    ctx.wait(lambda: not _chips(ctx) and not _state(ctx)['busy'], 'Clear filters removes them all')


@recipe('history.details-toggle', needs=('history-row',), timeout=180, red=_undone(action='toggleDetails'))
def details_toggle(ctx):
    _row(ctx)
    ctx.wait(lambda: _state(ctx)['inspectorVisible'], 'details show beside the selected item')
    _toggle_details(ctx)
    ctx.break_here()
    ctx.wait(lambda: not _state(ctx)['inspectorVisible'], 'the switch closes the details')
    ctx.frame('closed', window='history')
    ctx.view('ui.show', {'view': 'settings'})
    ctx.view('ui.show', {'view': 'history'})
    ctx.expect(not _state(ctx)['inspectorVisible'], 'the details stay closed after looking elsewhere')
    _toggle_details(ctx)
    ctx.wait(lambda: _state(ctx)['inspectorVisible'], 'the switch opens the details again')


TOGGLE = ('Hide details', 'Show details', 'Details open when you select an item', 'Details stay closed')


def _toggle_details(ctx):
    """A click on the button for the details. Mint's Qt keeps put.gd's own names to itself, so there it is found by what it says now."""
    said = []
    if ctx.environment['desktop'].startswith('mint-'):
        nodes = ctx.accessible({'owned': True, 'pid': ctx.geometry('history')['pid'], 'visible': True, 'showing': True, 'name': '[HSD]*etails*'})
        said = sorted({node['name'] for node in nodes} & set(TOGGLE))
    ctx.click('text:' + said[0] if len(said) == 1 else 'historyDetailsToggle', window='history')


@recipe('history.selection-header', needs=('history_pair',), timeout=180, red=_undone(action='clearSelection'))
def selection_header(ctx):
    ctx.fixture('history_pair')
    _open(ctx)
    _toggle_details(ctx)
    ctx.wait(lambda: not _state(ctx)['detailsWanted'], 'details are closed')
    _focus_items(ctx)
    ctx.keys('Home', 'Shift+Down')
    ctx.wait(lambda: _state(ctx)['selectedRows'] == 2, 'two items are selected')
    ctx.break_here()
    pid = ctx.geometry('history')['pid']
    ctx.wait(lambda: ctx.accessible({'owned': True, 'pid': pid, 'visible': True, 'showing': True, 'name': '2 selected*'}),
             'the header says that two items are selected')
    ctx.frame('header', window='history')
    _click_history_node(ctx, {'name': 'Clear selection', 'role': 'push button'})
    ctx.wait(lambda: _state(ctx)['selectedRows'] == 0, 'Clear selection empties it')
    _toggle_details(ctx)
    ctx.wait(lambda: _state(ctx)['detailsWanted'], 'details open again for the next item')


@recipe('history.empty-states', needs=('history-row',), timeout=180, red=lambda ctx: _search(ctx, 'zq-1'))
def empty_states(ctx):
    row = ctx.fixture('history-row').row
    _open(ctx)
    text = _distinct_text(ctx, row)
    _search(ctx, 'zq-0' + text)
    pid = ctx.geometry('history')['pid']
    ctx.wait(lambda: ctx.accessible({'owned': True, 'pid': pid, 'visible': True, 'showing': True, 'name': 'No matching items'}),
             'History says that nothing matches')
    ctx.frame('no-matches', window='history', reference='43-history-no-matches')
    _click_history_node(ctx, {'name': 'Clear search', 'role': 'push button'})
    ctx.break_here()
    ctx.wait(lambda: not _state(ctx)['query']['search'] and _state(ctx)['rows'] >= 1, 'Clear search brings the items back')
    ctx.frame('back', window='history')


@recipe('history.row-menu', needs=('history-row',), timeout=180, red=other_clipboard)
def row_menu(ctx):
    row = _row(ctx)
    node = _searched_row_node(ctx)
    previous = ctx.profile.get('live_controls', {})
    ctx.profile['live_controls'] = {**previous, 'historyMenuRow': {'name': node['name'], 'role': 'list item'}}
    try:
        ctx.click('historyMenuRow', window='history', button='right')
    finally:
        ctx.profile['live_controls'] = previous
    _wait_menu(ctx, 'Copy details')
    ctx.frame('menu')
    copied = _copied_row_details(ctx, row)
    ctx.expect([record['id'] for record in copied['records']] == [row['id']], 'Copy details copies exactly this item')
    ctx.break_here()
    ctx.expect(row['id'] in ctx.clipboard_text(), 'the copied details stay on the clipboard')


@recipe('history.row-primary', needs=('history_retry_upload',), timeout=240, red=server_stops)
def row_primary(ctx):
    """Retry upload on the row itself; the destination works again by now."""
    row = _row(ctx, 'history_retry_upload')
    the_list = lambda: ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': ctx.geometry('history')['pid'], 'name': 'History items and upload activity'})
    if _state(ctx)['inspectorVisible']:
        # Beside its details a selected row has no buttons of its own.
        beside = the_list()[0]['rect'][2]
        _toggle_details(ctx)
        ctx.wait(lambda: not _state(ctx)['inspectorVisible'], 'the details are closed')
        # The list takes their room a moment later, and the button is in that room.
        ctx.wait(lambda: any(node['rect'][2] > beside for node in the_list()), 'the list takes the whole width')
    lists = the_list()
    ctx.expect(len(lists) == 1, 'one list')
    ctx.frame('row', window='history')
    ctx.break_here()
    # Qt doesn't list this button among the list's children. It can be found only while it has the keyboard, one Tab after the list.
    _focus_items(ctx)
    ctx.keys('Tab')
    _click_history_node(ctx, {'name': 'Retry upload', 'role': 'push button', 'within': lists[0]['rect']})
    detail = lambda: _result(ctx.call('history.detail', {'id': row['id']}))
    ctx.wait(lambda: detail()['uploadStatus'] == 'uploaded', 'the file is uploaded after Retry upload', timeout=30)
    ctx.frame('uploaded', window='history')


@recipe('history.copy-link', needs=('upload',), timeout=240, red=other_clipboard)
def copy_link(ctx):
    """Copy link, and the link field itself, give the link that downloads this file."""
    from .breaks import python
    upload = ctx.fixture('upload')
    _open(ctx)
    _search(ctx, _distinct_text(ctx, upload))
    ctx.view('ui.history', {'action': 'select', 'ids': [upload.id]})
    for control, keys in (('copyHistoryLink', ()), ('historyLink', ('Ctrl+A', 'Ctrl+C'))):
        write_clipboard(ctx, 'text from before')
        ctx.click(control, window='history')
        ctx.keys(*keys)
        ctx.wait(lambda: ctx.clipboard_text() == upload.link, control + ' puts the exact link on the clipboard')
        ctx.break_here()
        ctx.expect(ctx.clipboard_text() == upload.link, 'the link stays on the clipboard')
        ctx.frame('copied-' + control)
    code = ('import hashlib,sys,urllib.request\n'
            'print(hashlib.sha256(urllib.request.urlopen(sys.argv[1],timeout=10).read()).hexdigest()==hashlib.sha256(open(sys.argv[2],"rb").read()).hexdigest())')
    # Both ways put exactly this link on the clipboard.
    reply = python(ctx, code, upload.link, upload.path)
    ctx.expect(reply['stdout'].strip() == 'True', 'the copied link downloads the same file')
