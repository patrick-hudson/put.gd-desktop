"""History's filters, details switch, selection header, empty list and row menu."""
from __future__ import annotations

import time

from tools.lab.surface_driver.api import recipe
from .breaks import other_clipboard, server_stops, write_clipboard
from .history import (_click_history_node, _copied_row_details, _distinct_text, _focus_items, _open, _result, _row,
                      _search, _searched_row_node, _state, _undone, _wait_menu)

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


def _expected(ctx):
    """How many records the resident itself finds for the filters that show."""
    query = {key: value for key, value in _state(ctx)['query'].items() if value not in ('', None) and key not in ('offset', 'limit')}
    return _result(ctx.call('history.list', query))['total']


@recipe('history.filters', needs=('history_rows',), timeout=240, red=_undone(action='clearFilters', scope='all'))
def filters(ctx):
    ctx.fixture('history_rows')
    _open(ctx)
    for number, (label, key) in enumerate(FILTERS, 1):
        _filter(ctx, label, key)
        ctx.break_here()
        ctx.expect(len(_chips(ctx)) == number, 'each filter shows its own label under the header')
        ctx.expect(_state(ctx)['total'] == _expected(ctx), 'the list shows exactly the items that match')
        ctx.frame('filtered-' + key, window='history')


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
    _click_history_node(ctx, {'name': 'Upload state: *', 'role': 'push button'})
    ctx.frame('editor-open', window='history')
    ctx.keys('Esc')
    _click_history_node(ctx, {'name': 'Clear filters', 'role': 'push button'})
    ctx.wait(lambda: not _chips(ctx) and not _state(ctx)['busy'], 'Clear filters removes them all')


@recipe('history.details-toggle', needs=('history-row',), timeout=180, red=_undone(action='toggleDetails'))
def details_toggle(ctx):
    _row(ctx)
    ctx.wait(lambda: _state(ctx)['inspectorVisible'], 'details show beside the selected item')
    ctx.click('historyDetailsToggle', window='history')
    ctx.break_here()
    ctx.wait(lambda: not _state(ctx)['inspectorVisible'], 'the switch closes the details')
    ctx.frame('closed', window='history')
    ctx.view('ui.show', {'view': 'settings'})
    ctx.view('ui.show', {'view': 'history'})
    ctx.expect(not _state(ctx)['inspectorVisible'], 'the details stay closed after looking elsewhere')
    ctx.click('historyDetailsToggle', window='history')
    ctx.wait(lambda: _state(ctx)['inspectorVisible'], 'the switch opens the details again')


@recipe('history.selection-header', needs=('history_pair',), timeout=180, red=_undone(action='clearSelection'))
def selection_header(ctx):
    ctx.fixture('history_pair')
    _open(ctx)
    ctx.click('historyDetailsToggle', window='history')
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
    ctx.click('historyDetailsToggle', window='history')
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
    row = ctx.fixture('history_retry_upload')
    _open(ctx)
    _search(ctx, _distinct_text(ctx, row))
    box = ctx.geometry('history')
    lists = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': box['pid'], 'name': 'History items and upload activity'})
    x, y, width, height = _searched_row_node(ctx)['rect']
    ctx.expect(len(lists) == 1, 'one list')
    ctx.hover(round(x + width / 2), round(y + height / 2), head=box.get('head', 0))
    time.sleep(.5)
    ctx.frame('row', window='history')
    ctx.break_here()
    _click_history_node(ctx, {'name': 'Retry upload', 'role': 'push button', 'within': lists[0]['rect']})
    detail = lambda: _result(ctx.call('history.detail', {'id': row['id']}))
    ctx.wait(lambda: detail()['uploadStatus'] == 'uploaded', 'the file is uploaded after Retry upload', timeout=30)
    ctx.frame('uploaded', window='history')


@recipe('history.copy-link', 'history.link-field', needs=('upload',), timeout=240, red=other_clipboard)
def copy_link(ctx):
    """Copy link, and the link field itself, give the link that downloads this file."""
    import shlex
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
    reply = ctx.shell('python3 -c ' + shlex.quote(code) + ' "$(timeout 5 wl-paste --no-newline)" ' + shlex.quote(upload.path))
    ctx.expect(reply['stdout'].strip() == 'True', 'the copied link downloads the same file')
