"""History and shared shell recipes; no input, runner or fixture implementation.

Fixture requests (all data is synthetic, private and reset before each recipe):
* history-row: core descriptor with id, history_id, operation_id, row.
* launcher: requires ctx.cli to dispatch leading flags to putgd (core request).
* history_rows: {image: {id, name}, category_counts: {category: count}}. The
  image name uniquely matches one row, backed by a retained PNG/local copy.
* history_pair: {ids: [id, id], bytes: int}; exactly two separate operations.
* history_paging: {total: int}; >50 separate rows, default page size 50.
* history_retry_upload / history_retry_local: {id, name, operation_id}; use the
  tray_progress.py failed-upload/local-save setup, with the fault removed.
* history_active_uploads: {operation_ids: [id, id]}; stalled loopback S3 uploads.
* history_delete: {id, name}; disposable loopback S3 receipt with an unchanged local copy.
* history_saved_copy: {id, name, save, same}; save(file name) completes a save-as in the private profile, same(path) compares that copy.

Each mutating fixture must be fresh per recipe, not merely cached across a run.
No live endpoint, Proton account, user history or secret is accepted here.
Missing fixtures must block in the core; do not emulate their success.
"""
from __future__ import annotations

import json
import html
import itertools
import re
import shlex
import time
from contextlib import contextmanager, nullcontext
from decimal import Decimal, ROUND_HALF_UP
from urllib.parse import quote

from tools.lab.map_suite.proof import proves
from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, Stopped, beside_the_failure, recipe
from . import in_turn
from .breaks import other_clipboard, python, settings_not_saved, write_clipboard

LIST = '01-history-list'
GALLERY = '02-history-gallery'
COMPACT = '10-history-compact'


def _result(value):
    """Resident/MCP replies may be envelopes; never discard a reported failure."""
    if 'ok' in value:
        if value['ok'] is not True:
            raise RecipeFailed('resident/MCP request failed: ' + value.get('error', {}).get('code', 'unknown'))
        return value['result']
    return value


def _state(ctx):
    return _result(ctx.call('ui.history', {'action': 'inspect'}))


def _frame(ctx, label, reference=LIST, window='history'):
    if window:
        _wait_window(ctx, window)
    ctx.frame(label, window=window, reference=reference)


def _undone(**command):
    """Red run: History ends up in another state than the one the person asked for."""
    def broken(ctx):
        time.sleep(1)
        ctx.view('ui.history', command)
        time.sleep(1)   # the list follows a moment later, and the check must see the changed one
        _settled(ctx, 'History shows the other state')
    return broken


def _history_shown(ctx):
    """Red run: put.gd's window is on History, whatever the click asked for."""
    time.sleep(1)
    ctx.view('ui.show', {'view': 'history'})


def _settled(ctx, what):
    return ctx.wait(lambda: (state if not (state := _state(ctx))['busy'] else None), what)


def _open(ctx):
    """Reset History: list view, no search or filters, nothing selected, preview
    closed, and details wanted, so the wide list's pane follows the selection.

    closeDetails is a remembered choice in the wide list (#1396): it would keep
    the pane closed for every later selection. The reset therefore turns the
    choice back on instead; an overlay pane (gallery, compact) closes on List view.
    """
    # view() shows History before each setup action.
    ctx.view('ui.history', {'action': 'clearFilters', 'scope': 'all'})
    state = _settled(ctx, 'cleared History query settles before selection changes')
    if state['previewExpanded']:
        ctx.view('ui.history', {'action': 'closePreview'})
    if state['selectedRows']:
        ctx.view('ui.history', {'action': 'clearSelection'})
    ctx.click('historyListMode', window='history')
    state = _settled(ctx, 'History query settles')
    if not state['detailsWanted']:
        # With nothing selected, the details switch toggles the remembered
        # choice in every layout.
        state = _result(ctx.view('ui.history', {'action': 'toggleDetails'}))
    ctx.expect(not state['gridMode'], 'known list view')
    ctx.expect(state['detailsWanted'] and not state['detailsOpen'] and not state['previewExpanded']
               and not state['selectedIds'] and not state['activeFilters'] and not state['query']['search'],
               'known History state: details wanted, nothing selected, no preview, search or filters')


def _distinct_text(ctx, row):
    """The shortest tail of the row's own name that the resident's search
    matches for this row alone, as a person types part of a name.

    Typing a whole generated name costs most of a recipe's budget on a physical
    desktop, where every character is a separately guarded VNC key (~1.7 s).
    """
    name = row['name']
    for size in [*range(min(8, len(name)), len(name), 3), len(name)]:
        text = name[-size:]
        records = _result(ctx.call('history.list', {'search': text, 'limit': 2}))['records']
        if [record['id'] for record in records] == [row['id']]:
            return text
    raise RecipeFailed('the resident search for the full fixture name does not find exactly that row')


def _search(ctx, text):
    ctx.click('historySearch', window='history')
    ctx.keys('Ctrl+A')
    if text:
        ctx.type_text(text)
    else:
        ctx.keys('Backspace')
    ctx.keys('Return')
    ctx.wait(lambda: not _state(ctx)['busy'] and _state(ctx)['query']['search'] == text,
             'search is applied by real input')


def _focus_items(ctx):
    """Tab to the list and observe widget focus before sending list shortcuts."""
    query = {'owned': True, 'visible': True, 'showing': True,
             'pid': ctx.geometry('history')['pid'], 'name': 'History items and upload activity',
             'states': {'focused': True}}
    for _ in range(20):
        nodes = ctx.accessible(query)
        if len(nodes) == 1:
            ctx.note('History list keyboard focus verified through native accessibility')
            return
        if len(nodes) > 1:
            ctx.blocked('History list has ambiguous native keyboard-focus witnesses.', issue=820)
        ctx.keys('Tab')
    ctx.blocked('History list did not acquire verified native keyboard focus within 20 Tab steps.', issue=820)


def _wait_window(ctx, window):
    """A click can return before an asynchronous dialog or popup settles."""
    def observed():
        try:
            return ctx.geometry(window)
        except RecipeBlocked as error:
            if 'live window match is missing or ambiguous' not in error.reason:
                raise
            return None
    try:
        return ctx.wait(observed, 'live ' + window + ' window settles')
    except RecipeFailed:
        ctx.blocked('No unambiguous live geometry after waiting for ' + window + '.', issue=820)


def _window_node(ctx, window, query, there=None):
    """Click one app child through its bounds and its own window's guard. THERE says whether put.gd still shows it: once it doesn't, the wait ends."""
    box = _wait_window(ctx, window)
    query = dict(query)
    query.setdefault('within', [box[k] for k in ('x', 'y', 'width', 'height')])
    def observed():
        nodes = ctx.accessible(dict(query, owned=True, visible=True, showing=True, enabled=True, pid=box['pid']))
        if len(nodes) == 1 and nodes[0].get('rect'):
            return nodes[0]
        if there and not there():
            ctx.blocked('put.gd took the control away while the check looked for it')
    try:
        node = ctx.wait(observed, 'one enabled History child acquires live bounds')
    except RecipeFailed:
        ctx.blocked('History input requires one owned, enabled native child with live bounds after waiting.', issue=820)
    return box, node, _node_point(ctx, box, node)


def _node_point(ctx, box, node):
    """The middle of NODE for click_at(). It has to lie inside the window BOX."""
    x, y, width, height = node['rect']
    point = (x + width / 2, y + height / 2)
    if (min(width, height) <= 0 or node.get('coordinate_space') == 'window-relative'
            or not box['x'] <= point[0] < box['x'] + box['width']
            or not box['y'] <= point[1] < box['y'] + box['height']):
        ctx.blocked('History child has no verified desktop point inside its live window.', issue=820)
    # accessible() returns desktop coordinates; click_at() takes head pixels.
    scale = 1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1)
    return tuple(round((value - box.get(origin, 0)) * scale)
                 for value, origin in zip(point, ('screen_x', 'screen_y')))


def _click_window_node(ctx, window, query):
    box, node, point = _window_node(ctx, window, query)
    ctx.focus(window, raise_window=False)
    ctx.click_at(*point, head=box.get('head', 0))
    return node


def _hover_history_node(ctx, query):
    box, node, point = _window_node(ctx, 'history', query)
    ctx.focus('history', raise_window=False)
    ctx.hover(*point, head=box.get('head', 0))
    return node


def _searched_row_node(ctx):
    box = ctx.geometry('history')
    lists = rows = ()

    def one():
        nonlocal lists, rows
        lists = ctx.accessible({'owned': True, 'pid': box['pid'], 'visible': True, 'showing': True,
                                'name': 'History items and upload activity'})
        rows = () if len(lists) != 1 or not lists[0].get('rect') else ctx.accessible(
            {'owned': True, 'pid': box['pid'], 'visible': True, 'showing': True, 'role': 'list item', 'within': lists[0]['rect']})
        if len(rows) > 1 and len({row.get('name') for row in rows}) == 1:
            # Mint's Qt also lists the same item of the hidden gallery, and that one sticks out of the list.
            x, y, w, h = lists[0]['rect']
            inside = [row for row in rows if (at := row.get('rect')) and at[0] >= x and at[1] >= y and at[0] + at[2] <= x + w and at[1] + at[3] <= y + h]
            rows = inside if len(inside) == 1 else rows
        return len(rows) == 1 and rows[0].get('name')
    try:
        # The details open beside the row that was just selected, and for a moment the list and the row have different sizes.
        ctx.wait(one, 'the searched row is listed once', timeout=10)
    except RecipeFailed:
        if len(lists) != 1 or not lists[0].get('rect'):
            ctx.blocked('Double-click requires one live History list before resolving its unique row.', issue=820)
        ctx.note('the list and its rows: ' + json.dumps([[node.get('name'), node.get('rect')] for node in (*lists, *rows)])[:1500])
        ctx.blocked('Double-click requires a uniquely searched native row with its exact accessible name.', issue=820)
    return rows[0]


def _searched_row(ctx, button='left', double=False):
    """Click the searched row at the place it was found. Asked for again by its name, Mint gives the hidden gallery's item too."""
    node = _searched_row_node(ctx)
    box = _wait_window(ctx, 'history')
    point = _node_point(ctx, box, node)
    ctx.focus('history', raise_window=False)
    if double:
        ctx.double_click_at(*point, head=box.get('head', 0))
    else:
        ctx.click_at(*point, button=button, head=box.get('head', 0))


def _click_history_node(ctx, query):
    return _click_window_node(ctx, 'history', query)


def _close_window(ctx, window):
    """Close a window of put.gd's: with the button it draws itself, and with Esc where the desktop draws the title bar."""
    box = ctx.geometry(window)
    if ctx.accessible({'role': 'push button', 'name': 'Close window', 'pid': box['pid'], 'owned': True, 'visible': True, 'showing': True}):
        ctx.click('text:Close window', window=window)
    else:
        ctx.focus(window, raise_window=False)
        ctx.keys('Esc')
    # Only then the next step: the window behind it is asked for its place otherwise while this one still closes.
    ctx.wait(lambda: not ctx.windows({'name': window, 'showing': True}), window + ' closes')


def _confirm_button(ctx, window, name):
    return _click_window_node(ctx, window, {'name': name, 'role': 'push button'})


def _row(ctx, fixture='history-row'):
    data = ctx.fixture(fixture)
    row = data.row if fixture == 'history-row' else data['image'] if fixture == 'history_rows' else data
    _open(ctx)
    detail = _result(ctx.call('history.detail', {'id': row['id']}))
    ctx.expect(detail['id'] == row['id'] and detail['name'] == row['name'], 'fixture has the expected identity')
    _search(ctx, _distinct_text(ctx, row))
    ctx.wait(lambda: _state(ctx)['rows'] == 1, 'unique fixture row is shown')
    pid = ctx.geometry('history')['pid']
    lists = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': pid,
                            'name': 'History items and upload activity'})
    if len(lists) != 1 or not lists[0].get('rect'):
        ctx.blocked('The uniquely searched History list has no unambiguous live bounds.', issue=820)
    # The query has exactly one row. Target its actual delegate inside the live
    # list, rather than blank viewport space or an unselected Home focus item.
    _click_history_node(ctx, {'role': 'list item', 'within': lists[0]['rect']})
    ctx.wait(lambda: row['id'] in _state(ctx)['selectedIds'], 'fixture row is selected with real input')
    _focus_items(ctx)
    return row


def _gallery(ctx):
    ctx.click('historyGridMode', window='history')
    ctx.wait(lambda: _state(ctx)['gridMode'], 'gallery mode')


def _details(ctx):
    # In split-list mode details are already beside the row; gallery provides
    # an observable open/close transition at both compact and full widths.
    _gallery(ctx)
    _focus_items(ctx)
    ctx.keys('Home', 'Ctrl+A')
    ctx.wait(lambda: _state(ctx)['selectedRows'] == 1, 'keyboard selects the unique gallery row')
    ctx.keys('Return')
    ctx.wait(lambda: _state(ctx)['detailsOpen'] and _state(ctx)['inspectorVisible'], 'selected details open')


def _size(ctx, byte_count, caption='Size'):
    # UI uses traditional labels with binary arithmetic. Assert the visible
    # accessible value as well as the authoritative byte count.
    if byte_count <= 0:
        label = '0 KB'
    elif byte_count <= 102:
        label = '<0.1 KB'
    elif byte_count < 1024:
        value = (Decimal(byte_count) / 1024).quantize(Decimal('0.1'), rounding=ROUND_HALF_UP)
        label = str(value) + ' KB'
    else:
        unit, suffix = (1024, 'KB') if byte_count < 1024**2 else ((1024**2, 'MB') if byte_count < 1024**3 else (1024**3, 'GB'))
        precision = (1 if byte_count < 10 * 1024 else 0) if suffix == 'KB' else 2
        value = (Decimal(byte_count) / unit).quantize(Decimal(10) ** -precision, rounding=ROUND_HALF_UP)
        number = str(value)
        if suffix != 'KB' and '.' in number:
            number = number.rstrip('0').rstrip('.')
        label = number + ' ' + suffix
    expected = caption + ': ' + label
    rows = ctx.wait(lambda: ctx.accessible({'owned': True, 'visible': True, 'showing': True,
                                          'pid': ctx.geometry('history')['pid'], 'name': caption + ': *'}), 'visible binary size summary')
    ctx.expect(any(row['name'] == expected or row['name'].startswith(expected + ' · ') for row in rows),
               'visible size uses 1024 arithmetic and KB/MB/GB labels: ' + expected)


def _cli(ctx, *args):
    reply = ctx.cli(*args)
    ctx.expect(reply['returncode'] == 0, 'CLI succeeded: ' + args[0])
    return _result(json.loads(reply['stdout']))


def _page_says(ctx, said):
    """The words beside Previous and Next are SAID. Mint's Qt 6.4 passes no ids on: there it is the one label that says so (#3184)."""
    if ctx.profile.get('at_spi', {}).get('object_names') is False:
        return len(_nodes(ctx, name=said)) == 1
    return any(said in (node.get('name') or node.get('text') or '') for node in _nodes(ctx, objectName='historyPagePosition'))


@recipe('history.search', needs=('diagnostics-upload',), timeout=420, red=in_turn.red)
@in_turn.check
def search(ctx):
    """Of 56 uploads, a search lists exactly the ones whose name has the text, or none. Return applies the search again: from its second page back to its first."""
    from . import settings_effects as effects
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    effects._upload(ctx, effects._files(ctx, 'found', meadow__png=1, quill_one__png=2, quill_two__txt=3, lantern__bin=4))
    effects._upload(ctx, effects._files(ctx, 'many', **{'reed_%02d__txt' % n: n for n in range(52)}))
    few = {'meadow.png', 'quill_one.png', 'quill_two.txt', 'lantern.bin'}

    def listed(wanted, what):
        def right():
            rows = _listed_names(ctx)
            return len(rows) == len(wanted) and _state(ctx)['total'] == len(wanted) and {n for n in few if any(n in row for row in rows)} == wanted
        in_turn.stays(ctx, right, what)

    def page(first, last, total, what):
        said = 'Items %d–%d of %d' % (first, last, total)
        def right():
            return (_page_says(ctx, said)
                    and all('reed_' in row for row in _listed_names(ctx)) and _state(ctx)['rows'] == last - first + 1)
        in_turn.stays(ctx, right, what)
    _open(ctx)
    ctx.wait(lambda: _state(ctx)['total'] == 56, 'History holds 56 uploads')
    _frame(ctx, 'before')
    for text, wanted, what in (('quill', {'quill_one.png', 'quill_two.txt'}, 'the search lists exactly the two names that have the text'),
                               ('lantern', {'lantern.bin'}, 'another text lists exactly its one upload'),
                               ('zq-0', set(), 'a text no name has lists nothing')):
        _search(ctx, text)
        in_turn.look(ctx, lambda: _undone(action='clearFilters', scope='all')(ctx), lambda: listed(wanted, what), lambda: _search(ctx, text), shows=what, kept=in_turn.SCREEN)
        _frame(ctx, 'search-' + text)
    _search(ctx, 'reed_')
    page(1, 50, 52, 'the search finds 52 and shows the first 50')
    ctx.click('text:Next', window='history')
    page(51, 52, 52, 'Next shows the last two')
    _frame(ctx, 'second-page')

    # The text stays as it is, so nothing but Return starts the search.
    def again():
        ctx.click('historySearch', window='history')
        ctx.keys('Return')
    again()
    in_turn.look(ctx, lambda: _undone(action='goToPage', page=2)(ctx), lambda: page(1, 50, 52, 'Return applies the search again and shows its first page'), again,
                 shows='Return applies the search again and shows its first page', kept=in_turn.SCREEN)
    _frame(ctx, 'after-return')
    _search(ctx, '')
    ctx.wait(lambda: _state(ctx)['total'] == 56, 'without a text all 56 are listed again')
    in_turn.end(ctx)


CATEGORIES = {'All items': 'all', 'Images': 'images', 'Recordings': 'videos', 'Shortened links': 'links', 'Other files': 'text+other', 'Failed uploads': 'failed'}


DEFAULT_KEYRING = """import sys
from gi.repository import Gio, GLib
Gio.bus_get_sync(Gio.BusType.SESSION, None).call_sync(sys.argv[1], '/org/freedesktop/secrets', 'org.freedesktop.Secret.Service', 'SetAlias',
    GLib.Variant('(so)', ('default', sys.argv[2])), None, Gio.DBusCallFlags.NO_AUTO_START, 5000, None)
"""


@contextmanager
def takes_new_keys(ctx):
    """The test's own Secret Service has no keyring for new keys yet, and would ask a person to make one: for now it is the test's."""
    from .settings_effects import _script
    keyring = ctx.fixture('fake-keyring')
    if keyring.bus_name == 'org.freedesktop.secrets' and ctx.placement != 'guest':
        ctx.blocked('the key would go to the keyring of this desktop')
    if keyring.bus_name == 'org.freedesktop.secrets':
        # A guest whose user never saved a password has no keyring for them, and the desktop asks for a new password (Mint, 2026-12-23).
        from . import keyring as desktops
        scope = ctx._fixture_manager.scope
        was = desktops.locked(ctx, scope)
        if was:
            desktops.unlock(ctx, scope)
        try:
            yield
        finally:
            if was:
                desktops.restore(ctx, scope, was)
        return
    _script(ctx, DEFAULT_KEYRING, keyring.bus_name, keyring.collection)
    try:
        yield
    finally:
        _script(ctx, DEFAULT_KEYRING, keyring.bus_name, '/')


def _shorten(ctx, address):
    """Shorten a copied address, with a shortener of the test's own. Its key goes to the test's own keyring."""
    from . import settings, shorteners
    from .breaks import write_clipboard
    scope = ctx._fixture_manager.scope
    server = shorteners.Shlink(ctx, scope)
    scope.write(scope.root + '/key', b'putgd-synthetic-uploader-token-not-real\n')
    settings.patch(ctx, {'shorteners': [{'id': shorteners.SHORT, 'label': 'Shlink here', 'service': 'shlink', 'baseUrl': server.url}], 'clipboardShortener': shorteners.SHORT})
    with takes_new_keys(ctx):
        shorteners._setup(ctx, 'setup.storeShortenerKey', '--key-file', scope.root + '/key')
    write_clipboard(ctx, address)
    ctx.call('action.invoke', {'action': 'shorten'})
    ctx.wait(lambda: ctx.clipboard_matches(server.url + '/tiny'), 'the copied address was shortened')


def _button_says(ctx):
    """The words on the category button, read off the screen: a screen reader hears another text."""
    return _drawn_words(ctx, 'history', 'historyCategoryMenu', 7)


def _drawn_words(ctx, window, name, layout):
    """The words of one label or button of a window, read off the screen. NAME is its object name, or a query, for Qt 6.4 tells no object
    names. LAYOUT is that of tray._ocr."""
    from PIL import ImageOps
    from . import tray
    box, node, point = _window_node(ctx, window, {'objectName': name} if isinstance(name, str) else name)
    # The point is in pixels of the picture of the window's own screen, the size of the node is not (see _node_point).
    w, h = (side * (1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1)) for side in node['rect'][2:])
    grey = ctx.target.capture_image(box.get('head', 0)).convert('L').crop(
        (round(point[0] - w / 2), round(point[1] - h / 2), round(point[0] + w / 2), round(point[1] + h / 2)))
    if sum(grey.histogram()[:128]) > grey.width * grey.height / 2:
        grey = ImageOps.invert(grey)
    page = ImageOps.expand(ImageOps.autocontrast(grey), 20, 255)
    return ' '.join(line['text'] for line in tray._ocr(ctx, page.resize((page.width * 2, page.height * 2)), layout))


def _is_whole(ctx, box, node):
    """Whether all of NODE lies inside its window BOX and on the screen: only then can a person read all of it."""
    x, y, w, h = node.get('rect') or (0, 0, 0, 0)
    if min(w, h) <= 0 or x < box['x'] or y < box['y'] or x + w > box['x'] + box['width'] or y + h > box['y'] + box['height']:
        return False
    scale = 1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1)       # as in _node_point
    left, top = ((value - box.get(origin, 0)) * scale for value, origin in ((x, 'screen_x'), (y, 'screen_y')))
    wide, high = ctx._dimensions(box.get('head', 0))
    return left >= 0 and top >= 0 and left + w * scale <= wide and top + h * scale <= high


def _label_drawn(ctx, window, name, role='label'):
    """What the label of a window with this name (* stands for any words) says on the screen; '' while none is there as a whole.
    ROLE: for a button, or None for any."""
    query = {'name': name, **({'role': role} if role else {})}
    box = ctx.geometry(window)
    if not any(_is_whole(ctx, box, node) for node in ctx.accessible(dict(query, owned=True, visible=True, showing=True, enabled=True, pid=box['pid']))):
        return ''
    # The pointer still lies where the last click was: on Aurora that was on a word of this very text (2026-12-24).
    ctx.focus(window, raise_window=False)
    ctx.hover(*_node_point(ctx, box, {'rect': [box['x'] + 8, box['y'] + box['height'] - 16, 8, 8]}), head=box.get('head', 0))
    return _drawn_words(ctx, window, query, 6)


def _has_words(read, words):
    """Whether WORDS stand in what was READ off the screen, one after the other. A longer word may have one letter wrong, a number may not."""
    from .scroll import one_letter_off
    read, words = (re.findall(r'\w+', re.sub("['’‘`]", '', text.casefold())) for text in (read, words))
    same = lambda word, other: word == other or len(word) > 3 and not re.search(r'\d', word) and one_letter_off(word, other)
    return any(all(map(same, words, read[at:])) for at in range(len(read) - len(words) + 1))


def _choose_category(ctx, label):
    """Open the category menu with a click and click the entry with this name."""
    ctx.profile['windows']['historyCategoryPopup'] = {'owner': 'history', 'popup': True}
    ctx.click('historyCategoryMenu', window='history')
    _wait_menu(ctx, *CATEGORIES)
    ctx.click('text:' + label, window='historyCategoryPopup')


def _listed_names(ctx):
    """The names of the rows in the visible list, as drawn for a person."""
    lists = _nodes(ctx, name='History items and upload activity')
    if len(lists) != 1 or not lists[0].get('rect'):
        return []
    return [node.get('name') or '' for node in _nodes(ctx, role='list item', within=lists[0]['rect'])]


@recipe('history.categories', needs=('diagnostics-upload',), timeout=600, red=in_turn.red)
@in_turn.check
def categories(ctx):
    """With a picture, a recording, a shortened link, a text, another file and a failed upload, each of the six entries of the menu lists exactly its own, and the button names it."""
    from . import settings_effects as effects
    ctx.fixture('diagnostics-upload')
    scope = ctx._fixture_manager.scope
    scope.initialize()
    effects._upload(ctx, effects._files(ctx, 'kinds', picture__png=1, film__mp4=2, words__txt=3, blob__bin=4))
    _shorten(ctx, 'https://example.com/lantern')
    effects._uploads_fail(ctx)
    effects._refused(ctx, effects._upload(ctx, effects._files(ctx, 'fails', broken__png=5), state=None))
    _open(ctx)
    _frame(ctx, 'before')
    # What each row is called: a shortened link by the short address.
    called = {'the picture': 'picture.png', 'the recording': 'film.mp4', 'the shortened link': '/tiny', 'the text': 'words.txt', 'the other file': 'blob.bin',
              'the failed picture': 'broken.png'}
    kinds = {'Images': ['the picture', 'the failed picture'], 'Recordings': ['the recording'], 'Shortened links': ['the shortened link'],
             'Other files': ['the text', 'the other file'], 'Failed uploads': ['the failed picture'], 'All items': list(called)}
    for label, wanted in kinds.items():
        rows, its_own = [], label + ' lists exactly ' + ('all six' if len(wanted) == 6 else ' and '.join(wanted))

        def right():
            rows[:] = _listed_names(ctx)
            return len(rows) == len(wanted) and all(sum(called[kind] in row for row in rows) == 1 for kind in wanted)

        def listed():
            try:
                in_turn.stays(ctx, right, its_own)
            finally:
                in_turn.found(ctx, chosen=label, listed=[kind for kind in called if any(called[kind] in row for row in rows)], number_of_rows=len(rows))

        def named():
            said = []
            try:
                # The reader may miss a space between two words.
                ctx.wait(lambda: said.append(_button_says(ctx)) or label.replace(' ', '') in said[-1].replace(' ', ''), 'the button names ' + label)
            finally:
                in_turn.found(ctx, chosen=label, the_button_says=said and said[-1])

        def instead():
            _undone(action='showCategory', category='images' if label == 'All items' else 'all')(ctx)
            _frame(ctx, 'broken-' + label.split()[0].lower())
        for seen, shows in ((listed, its_own), (named, 'the button names ' + label)):
            _choose_category(ctx, label)
            in_turn.look(ctx, instead, seen, lambda: _choose_category(ctx, label), shows=shows)
        _frame(ctx, label.split()[0].lower())
    in_turn.end(ctx)


@recipe('history.clear-filters', needs=('history_rows',), red=_undone(action='setFilter', key='uploadStatus', value='failed'))
def clear_filters(ctx):
    row = _row(ctx, 'history_rows')
    # _row searched a distinctive part of the fixture name by real typing.
    searched = _state(ctx)['query']['search']
    ctx.expect(bool(searched) and searched in row['name'], 'fixture search is applied before filtering')
    listed = _state(ctx)['total']
    _frame(ctx, 'before')
    ctx.click('historyFiltersExpanded', window='history')
    ctx.click('text:Upload state', window='historyAddFilterMenu')
    # Filter opens the add-filter menu directly; the chosen filter's own editor
    # opens under it inside the window with its control focused. Bind the
    # owning window, then prove that focus by the resulting query change.
    ctx.focus('history', raise_window=False)
    _frame(ctx, 'filter-revealed', None)
    ctx.keys('Home', 'Down', 'Return')
    ctx.wait(lambda: bool(_state(ctx)['query']['uploadStatus']) and not _state(ctx)['busy'], 'upload filter applied')
    # Return opens this noneditable combo on some Qt styles. Dismiss its grab
    # before clicking the underlying Clear filters button.
    ctx.keys('Esc')
    ctx.expect(bool(_state(ctx)['query']['uploadStatus']), 'dismissing the combo retains the applied filter')
    _frame(ctx, 'filtered', '40-history-filters-active')
    clear = _click_history_node(ctx, {'name': 'Clear filters', 'role': 'push button'})
    ctx.note('Clear filters clicked through owned native bounds: ' + json.dumps(clear['rect']))
    _frame(ctx, 'clear-click', None)
    ctx.break_here()
    _settled(ctx, 'History settles after Clear filters')
    ctx.wait(lambda: not _state(ctx)['activeFilters'] and not _state(ctx)['query']['uploadStatus'], 'advanced filters cleared')
    ctx.wait(lambda: _state(ctx)['total'] == listed, 'every item the search finds is listed again')
    ctx.expect(_state(ctx)['query']['search'] == searched, 'Clear filters preserves search')
    _frame(ctx, 'after')






def _click_preview(ctx, button=False):
    # Both are exposed as buttons. The large image accepts keyboard focus;
    # its small expand glyph deliberately has Qt::NoFocus.
    _click_history_node(ctx, {'name': 'Expand preview', 'states': {'focusable': not button}})


def _preview_fails(ctx, path):
    """put.gd starts again with a saved picture that cannot be read, and without its previews and its own copy of the picture.
    The spoiled file keeps its size: a file of another size counts as gone, and then there is nothing to retry."""
    from .settings_effects import _data     # the fixture gives put.gd a data folder of its own, not the one of the shell
    command = ('set -eu; p=%s; d=%s; same=$(sha256sum "$p" | cut -d" " -f1); cp -- "$p" "$p.good"; head -c "$(stat -c %%s "$p.good")" /dev/zero > "$p"; '
               'find "$d/previews" -name "*.png" -type f -print -delete; '
               'find "$d/artifacts" -type f -print | while read -r f; do '
               '[ "$(sha256sum "$f" | cut -d" " -f1)" != "$same" ] || { chmod u+w "$(dirname "$f")"; rm -- "$f"; }; done') % (
                   shlex.quote(path), shlex.quote(_data(ctx) + '/putgd'))
    def spoil():
        reply = ctx.shell(command)
        ctx.expect(reply['returncode'] == 0, 'the saved picture is spoiled and the kept preview, if there is one, is gone')
    ctx._fixture_manager.scope.restart({}, before=spoil)
    ctx.wait(lambda: _result(ctx.call('ui.snapshot')).get('operationsReady'), 'put.gd has started')


def _retried(ctx, path, shown, names):
    """Retry preview is pressed with the picture readable again. put.gd also loads it by itself some seconds later, and on Budgie the driver
    needs those to find the button and to see that nothing lies over it (2026-12-23): so both come first and only the click is left. The button
    still has to be offered then."""
    box, _, point = _window_node(ctx, 'history', {'name': 'Retry preview', 'role': 'push button'})
    ctx.focus('history', raise_window=False)
    ctx.hover(*point, head=box.get('head', 0))      # looks at what is under the pointer

    def readable():
        ctx.expect(ctx.shell('mv -- ' + shlex.quote(path + '.good') + ' ' + shlex.quote(path))['returncode'] == 0, 'the picture can be read again')

    def press():
        if not ctx.red:
            readable()
        itself = 'put.gd showed the picture by itself before Retry preview was pressed'
        if not _state(ctx)['canRetryPreview']:
            ctx.blocked(itself)
        ctx._pointer_click(*point, 'left', box.get('head', 0), guarded=True)
        time.sleep(.5)
        if _state(ctx)['previewExpanded']:      # the picture had come back under the pointer, and that was clicked
            ctx.blocked(itself)
    if ctx.red:
        readable()      # a red run looks before the click, and only the click may be missing
    in_turn.act(ctx, press, shown, shows='Retry preview shows the picture itself', names=names, kept=in_turn.SCREEN)


def _enlarged(ctx):
    """The large preview is open, as a window of its own on the desktop."""
    return _state(ctx)['previewExpanded'] and len(ctx.windows({'name': 'Preview: *', 'visible': True, 'showing': True})) == 1


def _shut(ctx):
    return not _state(ctx)['previewExpanded'] and not ctx.windows({'name': 'Preview: *', 'visible': True, 'showing': True})


# A red run looks at each key and button before it is used: as if it did nothing.
@recipe('history.preview', 'history.expand-preview', needs=('history-row',), timeout=1200, red=in_turn.red)
@in_turn.check
def preview(ctx):
    """Click, Space, Enter and the small button enlarge the picture; a preview that failed says so, and Retry preview shows it."""
    _row(ctx)
    ctx.wait(lambda: _state(ctx)['canExpandPreview'], 'retained image preview loads')
    _frame(ctx, 'before')

    def close_button():
        # The button is there only where the desktop draws the title bar; put.gd's own title bar closes it elsewhere.
        drawn = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'role': 'push button', 'name': 'Close preview'})
        ctx.click('text:Close ' + ('preview' if drawn else 'window'), window='historyExpandedPreview')

    def escape():
        ctx.focus('historyExpandedPreview', raise_window=False)
        ctx.keys('Esc')
    # The focus is on the picture after the click, and Space and Enter need it there.
    # The small button is a name of its own; closing belongs to the other.
    first = ['history.preview']
    from .history_copy_delete import _another_item, _shown_picture, _shows_another
    path = _result(ctx.call('history.detail', {'id': ctx.fixture('history-row').row['id']}))['local']['path']
    large = lambda same: _shown_picture(ctx, path, same, 'historyExpandedPreview', {'name': 'Expanded preview of *'}, 'previewExpanded')
    others = []

    def enlarged(show):
        escape()
        ctx.wait(lambda: _shut(ctx), 'the large preview closes')
        show()
        _click_preview(ctx)
        ctx.wait(lambda: _enlarged(ctx), 'the large preview is open')

    def another():
        if not others:
            others.append(_another_item(ctx, path))
        _shows_another(ctx, others[0])
    for how, larger, closing, smaller in (('A click', lambda: _click_preview(ctx), 'Esc', escape), ('Space', lambda: ctx.keys('Space'), 'Close preview', close_button),
                                          ('Enter', lambda: ctx.keys('Return'), 'Esc', escape), ('The small button', lambda: _click_preview(ctx, button=True), 'Esc', escape)):
        ctx.focus('history', raise_window=False)
        opening = ['history.expand-preview'] if how == 'The small button' else first
        in_turn.act(ctx, larger, lambda: in_turn.stays(ctx, lambda: _enlarged(ctx), how + ' opens the large preview'), shows=how + ' opens the large preview',
                    names=opening, kept=in_turn.SCREEN)
        same = how + ' shows the picture itself, large'     # words of its own for each name
        # Red: the large preview is the one of another item.
        in_turn.look(ctx, lambda: enlarged(another), lambda: large(same), lambda: enlarged(lambda: _row(ctx)), shows=same, names=opening, kept=in_turn.SCREEN)
        _frame(ctx, 'expanded-' + how.split()[-1].lower(), '68-history-expanded-preview', 'historyExpandedPreview')
        in_turn.act(ctx, smaller, lambda: in_turn.stays(ctx, lambda: _shut(ctx), closing + ' closes it'), shows=closing + ' closes it', names=first, kept=in_turn.SCREEN)
    _preview_fails(ctx, path)
    _row(ctx)
    ctx.wait(lambda: _state(ctx)['canRetryPreview'] and not _state(ctx)['canExpandPreview'], 'the preview failed and offers Retry preview')
    _frame(ctx, 'failed')
    _retried(ctx, path, lambda: _shown_picture(ctx, path, 'Retry preview shows the picture itself'), first)
    _frame(ctx, 'retried')
    in_turn.end(ctx)


def _previewed(ctx, broken=lambda: None):
    _row(ctx)
    ctx.wait(lambda: _state(ctx)['canExpandPreview'], 'retained image preview loads')
    _frame(ctx, 'before')
    _click_preview(ctx)
    broken()
    ctx.wait(lambda: _state(ctx)['previewExpanded'], 'preview click expands')
    _frame(ctx, 'expanded-click', '68-history-expanded-preview', 'historyExpandedPreview')
    ctx.focus('historyExpandedPreview', raise_window=False)
    ctx.keys('Esc')
    ctx.focus('history', raise_window=False)
    ctx.wait(lambda: not _state(ctx)['previewExpanded'], 'Escape closes preview')
    ctx.keys('Space')
    ctx.wait(lambda: _state(ctx)['previewExpanded'], 'Space on focused preview expands')
    # The button is there only where the desktop draws the title bar; put.gd's own title bar closes it elsewhere.
    drawn = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'role': 'push button', 'name': 'Close preview'})
    ctx.click('text:Close ' + ('preview' if drawn else 'window'), window='historyExpandedPreview')
    ctx.wait(lambda: not _state(ctx)['previewExpanded'], 'Close preview closes dialog')
    ctx.focus('history', raise_window=False)
    _click_preview(ctx, button=True)
    ctx.wait(lambda: _state(ctx)['previewExpanded'], 'expand glyph opens preview')
    ctx.focus('historyExpandedPreview', raise_window=False)
    ctx.keys('Esc')
    ctx.focus('history', raise_window=False)
    _frame(ctx, 'after')


RECEIPT_TOGGLE = {'name': 'Show advanced receipt details'}
RECEIPT_FIELD = {'name': 'Advanced original receipt details'}
PREVIEW = {'name': 'Expand preview', 'states': {'focusable': True}}


def _wheel_point(ctx, anchors):
    """The first anchor showing in the window, as a point for wheel input."""
    box = ctx.geometry('history')
    for anchor in anchors:
        nodes = ctx.accessible(dict(anchor, owned=True, visible=True, showing=True, enabled=True, pid=box['pid'],
                                    within=[box[k] for k in ('x', 'y', 'width', 'height')]))
        if len(nodes) == 1 and nodes[0].get('rect'):
            return _window_node(ctx, 'history', anchor)
    ctx.blocked('No visible part of the details pane to scroll over.', issue=820)


def _scroll_details_to_end(ctx, query, anchors):
    """Wheel the details pane to its end, as a person scrolls to the receipt or
    to Delete from destination… at the bottom of the pane.

    The driver clicks only a control whose whole native rectangle lies inside
    every ancestor; on a small screen these start below the pane's visible end.
    Scrolling stops when the control no longer moves, so it ends inside the pane
    wherever the pane ends. The wheel goes over the first anchor in view (never
    the receipt text, which would scroll its own lines instead of the pane).
    """
    previous = None
    for _ in range(16):
        # Below the pane's visible end the control is visible but not showing;
        # on Wayland a control reaching past its window has no placed rect yet.
        nodes = ctx.accessible(dict(query, owned=True, visible=True, pid=ctx.geometry('history')['pid']))
        if len(nodes) != 1 or not (nodes[0].get('rect') or nodes[0].get('coordinate_error')):
            ctx.note('Scroll target witness: ' + json.dumps([{k: n.get(k) for k in (
                'role', 'rect', 'coordinate_error', 'states')} for n in nodes]))
            ctx.blocked('Scrolling requires one owned visible ' + query['name'] + ' with live bounds.', issue=820)
        if nodes[0].get('rect') and nodes[0]['rect'] == previous:
            return nodes[0]
        previous = nodes[0].get('rect')
        box, _, point = _wheel_point(ctx, anchors)
        ctx.scroll(*point, -4, head=box.get('head', 0))
    ctx.blocked(query['name'] + ' kept moving after repeated wheel input.', issue=820)


@recipe('history.receipt-details', needs=('history_delete',), destinations=('local', 's3'), timeout=300, red=lambda ctx: ctx.click('historyReceiptExpanded', window='history'))
def receipt_details(ctx):
    """Advanced file details shows the receipt of the item, and after a deletion the link that worked before."""
    from .history_copy_delete import _delete
    row = _row(ctx, 'history_delete')
    link = _result(ctx.call('history.detail', {'id': row['id']}))['receipt']['directUrl']
    _frame(ctx, 'before')
    _scroll_details_to_end(ctx, RECEIPT_TOGGLE, (RECEIPT_TOGGLE, PREVIEW))
    ctx.click('historyReceiptExpanded', window='history')
    _scroll_details_to_end(ctx, RECEIPT_FIELD, (RECEIPT_TOGGLE, PREVIEW))
    ctx.break_here()
    ctx.wait(lambda: _nodes(ctx, **RECEIPT_FIELD), 'the receipt shows')
    write_clipboard(ctx, '{}')
    ctx.click('text:Advanced original receipt details', window='history')
    ctx.keys('Ctrl+A', 'Ctrl+C')
    authoritative = _result(ctx.call('history.detail', {'id': row['id']}))
    detail = json.loads(ctx.clipboard_text(expected_json=authoritative))
    ctx.expect(detail['id'] == row['id'], 'displayed advanced receipt has exact history identity')
    ctx.expect(detail['bytes'] == authoritative['bytes'], 'advanced receipt byte count matches history detail')
    _size(ctx, authoritative['bytes'])
    _frame(ctx, 'after', '60-history-previous-link-details')
    previous = lambda: [node.get('text') or node.get('name') or '' for node in _nodes(ctx, objectName='historyPreviousLink')]
    ctx.expect(not previous(), 'a link that works is not called a previous link')
    _delete(ctx)
    ctx.wait(lambda: _result(ctx.call('history.detail', {'id': row['id']}))['remoteStatus'] == 'removed', 'the upload is deleted', timeout=60)
    ctx.wait(lambda: any(link in text for text in previous()), 'the details now show the previous link')
    _frame(ctx, 'previous-link', '60-history-previous-link-details')


@recipe('history.multi-select', needs=('history_pair',), red=_undone(action='clearSelection'))
def multi_select(ctx):
    data = ctx.fixture('history_pair')
    _open(ctx)
    ctx.expect(_state(ctx)['rows'] == 2, 'fixture has two separate operation rows')
    _frame(ctx, 'before')
    _focus_items(ctx)
    ctx.keys('Home', 'Shift+Down')
    ctx.break_here()
    state = ctx.wait(lambda: _state(ctx) if _state(ctx)['selectedRows'] == 2 else None, 'Shift selects both rows')
    ctx.expect(set(state['selectedIds']) == set(data['ids']), 'only exact two fixture IDs selected')
    ctx.expect(state['selectionSummary']['bytes'] == data['bytes'], 'selection summary adds bytes exactly')
    _size(ctx, data['bytes'], 'Total size')
    _frame(ctx, 'selected', '41a-history-selection-inspector')
    ctx.click('text:More selection actions', window='history')
    ctx.click('text:Clear selection', window='historySelectionMore')
    ctx.wait(lambda: _state(ctx)['selectedRows'] == 0, 'Clear selection menu clears both rows')
    _frame(ctx, 'after')


@recipe('history.paging', needs=('history_paging',), red=_undone(action='goToPage', page=1))
def paging(ctx):
    _open(ctx)
    before = _state(ctx)
    ctx.expect(before['query']['offset'] == 0 and before['query']['limit'] == 50, 'known first page')
    ctx.expect(before['total'] == ctx.fixture('history_paging')['total'] > 50, 'fixture spans pages')
    total = before['total']

    def shows(first, last, how):
        said = 'Items %d–%d of %d' % (first, last, total)
        ctx.wait(lambda: not _state(ctx)['busy'] and _page_says(ctx, said),
                 how + ' shows ' + said)
        ctx.expect(_state(ctx)['rows'] == last - first + 1, 'the list holds exactly these items')
    shows(1, 50, 'History')
    _frame(ctx, 'before')
    ctx.click('text:Next', window='history')
    ctx.break_here()
    shows(51, total, 'Next')
    _frame(ctx, 'next')
    ctx.click('text:Previous', window='history')
    shows(1, 50, 'Previous')
    _focus_items(ctx)
    ctx.keys('Alt+Right')
    shows(51, total, 'Alt+Right')
    ctx.keys('Alt+Left')
    shows(1, 50, 'Alt+Left')
    _frame(ctx, 'after')


@recipe('history.key-menu', needs=('history-row',), red=lambda ctx: ctx.keys('Esc'))   # as if the key had opened nothing
def key_menu(ctx):
    row = _row(ctx)
    _frame(ctx, 'before')
    for key in ('Shift+F10', 'Menu'):
        # A real delegate click establishes both selection and currentIndex.
        # Home on an already-current row need not restore a cleared selection.
        box = ctx.geometry('history')
        lists = ctx.accessible({'owned': True, 'pid': box['pid'], 'visible': True, 'showing': True,
                                'name': 'History items and upload activity'})
        ctx.expect(len(lists) == 1 and bool(lists[0].get('rect')), 'one live History list before keyboard row binding')
        query = {'role': 'list item', 'within': lists[0]['rect']}
        _click_history_node(ctx, query)
        _focus_items(ctx)
        ctx.wait(lambda: _state(ctx)['selectedIds'] == [row['id']] and len(ctx.accessible(dict(
            query, owned=True, pid=box['pid'], visible=True, showing=True, states={'focused': True}))) == 1,
            'real delegate click establishes the exact selected current keyboard row')
        _frame(ctx, 'selected-' + key)
        ctx.keys(key)
        ctx.break_here()
        _wait_menu(ctx, 'Copy details')
        _frame(ctx, 'menu-' + key, None)
        _copied_row_details(ctx, row)
    _frame(ctx, 'after')


# A red run looks before each button is used: as if it did nothing.
@recipe('history.inspector-more', needs=('history-row', 'file-dialog-fallback'), timeout=300, red=in_turn.red)
@in_turn.check
def inspector_more(ctx):
    """More file actions: Save a copy… writes the same bytes where the person says, and Copy image gives the same pixels."""
    from .history_copy_delete import _copied, _copy_image
    from .settings_input import enter_text
    row = _row(ctx)
    detail = _result(ctx.call('history.detail', {'id': row['id']}))
    copy = ctx._fixture_manager.scope.root + '/out/my copy.png'
    _frame(ctx, 'before')

    def save():
        ctx.click('historyInspectorMore', window='history')
        ctx.frame('menu')
        ctx.click('text:Save a copy…', window='historyInspectorMenu')
        # The resident reports the chooser request before its native window maps.
        _wait_window(ctx, 'historySaveDialog')
        ctx.focus('historySaveDialog', raise_window=False)
        ctx.keys('Ctrl+L')
        enter_text(ctx, copy)
        ctx.keys('Return')
        ctx.wait(lambda: _state(ctx).get('savedPath') == copy, 'Save a copy finishes', timeout=30)
    same = lambda: ctx.shell('cmp -- ' + shlex.quote(detail['local']['path']) + ' ' + shlex.quote(copy))['returncode'] == 0

    def saved():
        try:
            ctx.wait(same, 'Save a copy wrote the same bytes to the chosen file')
        finally:
            in_turn.found(ctx, after='Save a copy', the_chosen_file_has_the_bytes_of_the_original=same())
    in_turn.act(ctx, save, saved, shows='Save a copy wrote the same bytes to the chosen file')
    ctx.focus('history', raise_window=False)
    _frame(ctx, 'saved')
    ctx.expect(_copied(ctx, detail['local']['path']) != 'same', 'the picture is not on the clipboard yet')

    def copied():
        in_turn.found(ctx, after='Copy image', the_clipboard_compared_with_the_original=_copied(ctx, detail['local']['path']))
        ctx.wait(lambda: _copied(ctx, detail['local']['path']) == 'same', 'after Copy image the clipboard holds the same pixels')
    in_turn.act(ctx, lambda: _copy_image(ctx, detail), copied, shows='after Copy image the clipboard holds the same pixels')
    _frame(ctx, 'after')
    in_turn.end(ctx)


# A red run looks before each of the three buttons is used, as if it did nothing. Then the pointer isn't on the strip, x is pressed, and the pointer stays.
@recipe('history.saved-copy-strip', needs=('history_saved_copy',), timeout=600, red=in_turn.red)
@in_turn.check
def saved_copy_strip(ctx):
    """Copy path copies the path of the copy, Show in folder opens its folder in the file manager, and dismiss takes the strip away but not the copy.
    With the pointer on it the strip stays. Left alone it goes away by itself, but not at once."""
    from .settings_folders import Folder
    data = _row(ctx, 'history_saved_copy')
    words = ctx.profile.get('live_controls', {})        # Mint: Qt tells no object names there
    button = lambda name: words.get(name, {'objectName': name})
    strip = lambda: [node for name in ('copyHistorySavedPath', 'showHistorySavedCopy') for node in _nodes(ctx, **button(name))]

    numbers = itertools.count(1)

    def shown(since):
        """Is the strip there? put.gd takes it away after 10 seconds: one that is gone 9 seconds after SINCE says nothing."""
        there = _state(ctx)['savedCopyVisible']
        return True if there else None if time.monotonic() - since > 9 else False

    away = lambda: _hover_history_node(ctx, {'name': 'History items and upload activity'})

    def saved():
        """A copy made just now, with the pointer on its strip. A slow desktop gets there too late, and then another copy is made."""
        for _ in range(3):
            path, since = data['save']('saved-copy-%d.png' % next(numbers))
            there = shown(since)
            ctx.expect(there is not False and _state(ctx)['savedPath'] == path, 'known completed saved copy')
            if there:
                try:
                    box, _, (x, y) = _window_node(ctx, 'history', button('copyHistorySavedPath'), lambda: _state(ctx)['savedCopyVisible'])
                except RecipeBlocked:
                    if _state(ctx)['savedCopyVisible']:
                        raise
                else:
                    ctx.focus('history', raise_window=False)
                    for beside in (6, 3, 0):        # Qt takes no notice of a first move on Plasma
                        ctx.hover(x - beside, y, head=box.get('head', 0))
                        time.sleep(.1)
                there = shown(since)
                ctx.expect(there is not False, 'known completed saved copy')
            if there:
                data['same'](path)
                return path
            away()      # the next copy's strip must not appear under the pointer
        ctx.blocked('the strip was gone three times before the pointer got there')
    path = saved()
    _frame(ctx, 'before', '69-history-saved-copy')
    write_clipboard(ctx, 'text from before')

    def path_copied():
        try:
            ctx.wait(lambda: ctx.clipboard_text() == path, 'Copy path copies the path of the copy')
        finally:
            in_turn.found(ctx, on_the_clipboard='the path of the copy' if ctx.clipboard_text() == path else 'something else')
    in_turn.act(ctx, lambda: ctx.click('copyHistorySavedPath', window='history'),
                path_copied, shows='Copy path copies the path of the copy')
    folder = Folder(ctx)
    try:
        name = path.rstrip('/').split('/')[-2]
        in_turn.act(ctx, lambda: ctx.click('showHistorySavedCopy', window='history'), lambda: folder.shown(name),
                    shows='the file manager shows the folder ' + name, kept=in_turn.SCREEN)
        ctx.frame('folder')
    finally:
        folder.close()   # only the window that this click opened
    path = saved()        # while the file manager was in front, nothing held the first one's strip
    ctx.expect(len(strip()) == 2, 'the strip shows its buttons')
    in_turn.act(ctx, lambda: ctx.click('dismissHistorySavedCopy', window='history'),
                lambda: in_turn.stays(ctx, lambda: not _state(ctx)['savedCopyVisible'] and not strip(), 'dismiss takes the strip away'),
                shows='dismiss takes the strip away', kept=in_turn.SCREEN)
    ctx.expect(ctx.shell('test -s ' + shlex.quote(path))['returncode'] == 0, 'the saved copy is still there')
    _frame(ctx, 'after', '69b-history-dismissed-copy')
    _focus_items(ctx)       # the keyboard's focus on the strip would hold it too
    away()      # from the x: put.gd never starts to count for a strip that appears under the pointer, and the pointer has to stop it
    saved()
    leave = [away]

    def held():
        if any(node['states'].get('focused') for node in (*strip(), *_nodes(ctx, **button('dismissHistorySavedCopy')))):
            ctx.blocked('the keyboard is on the strip, so this says nothing about the pointer')
        time.sleep(12)
        ctx.expect(_state(ctx)['savedCopyVisible'], 'with the pointer on it the strip stays')
    in_turn.look(ctx, away, held, saved, shows='with the pointer on it the strip stays', kept=in_turn.SCREEN)

    def left():
        since = time.monotonic()
        leave[0]()
        time.sleep(3)
        there = shown(since)
        if there is None:
            ctx.blocked('it took too long to look whether the strip is still there')
        ctx.expect(there, 'three seconds after the pointer left the strip is still there')

    def pressed():
        leave[0] = lambda: ctx.click('dismissHistorySavedCopy', window='history')

    def again():
        leave[0] = away
        away()
        saved()
    in_turn.look(ctx, pressed, left, again, shows='three seconds after the pointer left the strip is still there', kept=in_turn.SCREEN)
    gone = lambda: ctx.wait(lambda: not _state(ctx)['savedCopyVisible'] and not strip(), 'left alone, the strip goes away by itself', timeout=20)
    in_turn.look(ctx, saved, gone, away, shows='left alone, the strip goes away by itself', kept=in_turn.SCREEN)
    in_turn.end(ctx)


def _retry(ctx, fixture, local=False):
    row = _row(ctx, fixture)
    before = _result(ctx.call('operation.inspect', {'id': row['operation_id']}))
    _frame(ctx, 'local-before' if local else 'before', '50a-history-failure-inspector')
    ctx.click('text:Retry local save' if local else 'text:Retry upload', window='history')
    def saved():
        detail = _result(ctx.call('history.detail', {'id': row['id']}))
        return detail if (detail['local']['status'] == 'saved' if local else detail['uploadStatus'] == 'uploaded') else None
    detail = ctx.wait(saved, 'retry settles on original history ID', timeout=60)
    terminal = ('completed', 'partial', 'failed', 'cancelled', 'interrupted') if local else ('completed', 'partial')
    after = ctx.wait(lambda: (op if (op := _result(ctx.call('operation.inspect', {'id': row['operation_id']})))['state'] in terminal else None),
                     'retried stage leaves its running observation', timeout=30)
    if local:
        ctx.expect(after['state'] == before['state'], 'local save retry preserves its durable operation result')
    ctx.expect(after['id'] == before['id'], 'retry preserves operation identity')
    ctx.expect(detail['id'] == row['id'], 'retry preserves history identity')
    if not local:
        ctx.break_here()
        ctx.expect(_object(ctx, detail) == 'same', 'the retried object on the server is the saved file, byte for byte')
    _frame(ctx, 'after' if local else 'upload-after')


def _object(ctx, detail, *, replace=False):
    """Read what the loopback server really holds for this row, without asking put.gd: 'same' as the saved
    file, 'different' or 'gone'. replace=True puts other bytes there first."""
    result = python(ctx, '''
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import Request, urlopen
url, path, replace = sys.argv[1:]
assert urlsplit(url).hostname == '127.0.0.1'
if replace == '1':
    urlopen(Request(url, data=b'other bytes', method='PUT'), timeout=10).close()
try:
    with urlopen(url, timeout=10) as reply, open(path, 'rb') as saved:
        print('same' if reply.read() == saved.read() else 'different')
except HTTPError as error:
    assert error.code == 404
    print('gone')
''', detail['receipt']['directUrl'], detail['local']['path'], '1' if replace else '0')
    ctx.expect(result['returncode'] == 0, 'the loopback server answers for the object')
    return result['stdout'].strip()


def _replace_object(ctx):
    """Red run: the server ends up with other bytes than put.gd saved."""
    row = ctx.fixture('history_retry_upload')
    _object(ctx, _result(ctx.call('history.detail', {'id': row['id']})), replace=True)


@recipe('history.retry-upload', needs=('history_retry_upload', 'history_retry_local'), destinations=('local',), timeout=180,
        red=_replace_object)
def retry_upload(ctx):
    _retry(ctx, 'history_retry_upload')
    _retry(ctx, 'history_retry_local', local=True)


@recipe('history.active-banner', needs=('history_active_uploads',), destinations=('local', 's3'), timeout=180, red=_undone(action='clearFilters', scope='all'))
def active_banner(ctx):
    data = ctx.fixture('history_active_uploads')
    _open(ctx)
    ctx.expect(_state(ctx)['activeOperationCount'] == len(data['operation_ids']) >= 2, 'known stalled loopback operations')
    _frame(ctx, 'before', 'history-many-active')
    ctx.click('text-glob:* more active', window='history')
    ctx.break_here()
    ctx.wait(lambda: _state(ctx)['query']['uploadStatus'] == 'uploading', 'More active filters running uploads')
    ctx.click('text-glob:Cancel this upload:*', window='history')
    ctx.wait(lambda: _state(ctx)['activeOperationCount'] < len(data['operation_ids']), 'Cancel this upload stops an active operation', timeout=75)
    states = [_result(ctx.call('operation.inspect', {'id': item})) for item in data['operation_ids']]
    ctx.expect(any(item['state'] == 'cancelled' for item in states), 'one exact fixture operation canceled')
    _frame(ctx, 'after', 'history-many-active')


@recipe('history.cancel-all-dialog', 'confirm.history-cancel-all', needs=('history_active_uploads',), destinations=('local', 's3'), timeout=420, red=in_turn.red)
@in_turn.check
def cancel_all(ctx):
    """Cancel all asks first. Keep uploading leaves every upload alone; Cancel 2 uploads cancels them all."""
    from ..fixtures.uploads import submit
    ids = list(ctx.fixture('history_active_uploads')['operation_ids'])
    state_of = lambda item: _result(ctx.call('operation.inspect', {'id': item}))['state']
    goes_on, all_over = 'Keep uploading leaves all operations active', 'all confirmed uploads cancel'
    _open(ctx)
    _frame(ctx, 'before', 'history-many-active')
    ctx.click('text-glob:Cancel all (*)…', window='history')
    state = ctx.wait(lambda: (s if (s := _state(ctx))['cancelAllConfirmation']['open'] else None), 'cancel-all confirmation opens')['cancelAllConfirmation']
    _wait_window(ctx, 'historyCancelAllConfirmation')
    _frame(ctx, 'keep-question', 'history-cancel-all-confirmation', 'historyCancelAllConfirmation')
    ctx.expect(state['open'] and set(state['operationIds']) == set(ids), 'confirmation captures exact active identities')
    _confirm_button(ctx, 'historyCancelAllConfirmation', 'Keep uploading')
    ctx.wait(lambda: not _state(ctx)['cancelAllConfirmation']['open'], 'Keep uploading dismisses confirmation')
    time.sleep(1)

    def kept():
        count = lambda: _state(ctx)['activeOperationCount']
        try:
            ctx.wait(lambda: count() == len(ids), goes_on, timeout=5)
        finally:
            in_turn.found(ctx, uploads=len(ids), still_active=count())

    def one_stops():
        ctx.call('operation.cancel', {'id': ids[0]})
        ctx.wait(lambda: state_of(ids[0]) == 'cancelled', 'one upload cancelled', timeout=60)

    def another():
        ids[0] = submit(ctx._fixture_manager.scope, remote=True, active=True).operation_id
        _open(ctx)
    # Red: one upload is cancelled although the person chose Keep uploading. Another one takes its place.
    in_turn.look(ctx, one_stops, kept, another, shows=goes_on, names=['confirm.history-cancel-all'])

    def confirm():
        ctx.click('text-glob:Cancel all (*)…', window='history')
        second = ctx.wait(lambda: (s if (s := _state(ctx))['cancelAllConfirmation']['open'] else None), 'second cancel-all confirmation opens')
        ctx.expect(set(second['cancelAllConfirmation']['operationIds']) == set(ids), 'second confirmation captures same identities')
        _confirm_button(ctx, 'historyCancelAllConfirmation', 'Cancel ' + str(len(ids)) + ' uploads')

    def cancelled():
        states = lambda: [state_of(item) for item in ids]
        try:
            ctx.wait(lambda: set(states()) == {'cancelled'}, all_over, timeout=4 if getattr(ctx, 'broken', False) else 75)
        finally:
            in_turn.found(ctx, uploads=len(ids), they_are=states())
    in_turn.act(ctx, confirm, cancelled, shows=all_over, names=['history.cancel-all-dialog'])
    ctx.wait(lambda: _state(ctx)['activeOperationCount'] == 0, 'banner clears canceled uploads')
    _frame(ctx, 'after')
    in_turn.end(ctx)


DELETE_BUTTON = {'name': 'Delete from destination…', 'role': 'push button'}


def _object_comes_back(ctx):
    """Red run: the server still has the object."""
    _object(ctx, _result(ctx.call('history.detail', {'id': ctx.fixture('history_delete')['id']})), replace=True)


@recipe('history.delete-remote', 'confirm.history-delete', needs=('history_delete',), destinations=('local',), timeout=360, red=_object_comes_back)
def delete_remote(ctx):
    row = _row(ctx, 'history_delete')
    original = _result(ctx.call('history.detail', {'id': row['id']}))
    _frame(ctx, 'before')
    _scroll_details_to_end(ctx, DELETE_BUTTON, (DELETE_BUTTON, RECEIPT_TOGGLE, PREVIEW))
    ctx.click('text:Delete from destination…', window='history')
    _wait_window(ctx, 'historyConfirmAction')
    ctx.frame('question', window='historyConfirmAction')
    ctx.click('text:Show the full deletion preparation', window='historyConfirmAction')
    _wait_window(ctx, 'Deletion technical details — put.gd')
    ctx.click('text:Copy technical details', window='Deletion technical details — put.gd')
    expected = _result(ctx.call('delete.prepare', {'ids': [row['id']]}))
    preparation = json.loads(ctx.clipboard_text(expected_json=expected))
    ctx.frame('technical-details', window='Deletion technical details — put.gd')
    ctx.expect([target['historyId'] for target in preparation['targets']] == [row['id']], 'dialog prepares only exact fixture identity')
    # Not with Esc: a key that is held a moment too long closes the question as well.
    _close_window(ctx, 'Deletion technical details — put.gd')
    ctx.note('the technical details are closed')
    _confirm_button(ctx, 'historyConfirmAction', 'Cancel')
    ctx.wait(lambda: not ctx.windows({'name': 'Delete from destination*', 'showing': True}), 'Cancel closes the question')
    ctx.note('the question was answered with Cancel')
    ctx.expect(_result(ctx.call('history.detail', {'id': row['id']}))['remoteStatus'] == original['remoteStatus'], 'Cancel preserves remote state')
    _wait_window(ctx, 'history')    # for a moment after its question closes, GNOME gives it no place
    ctx.focus('history')            # the wheel goes to the window of the last click otherwise, and that question is closed
    _scroll_details_to_end(ctx, DELETE_BUTTON, (DELETE_BUTTON, RECEIPT_TOGGLE, PREVIEW))
    ctx.click('text:Delete from destination…', window='history')
    _wait_window(ctx, 'historyConfirmAction')
    ctx.note('the question is open again')
    _confirm_button(ctx, 'historyConfirmAction', 'Delete * file*')
    final = ctx.wait(lambda: (d if (d := _result(ctx.call('history.detail', {'id': row['id']})))['remoteStatus'] in ('removed', 'already_missing') else None), 'recorded loopback object deleted', timeout=60)
    ctx.expect(final['id'] == original['id'] and final['local'] == original['local'], 'deletion preserves history and local copy')
    ctx.break_here()
    ctx.expect(_object(ctx, original) == 'gone', 'the object is gone from the server')
    _frame(ctx, 'after', '48-history-deletion-recovery')


def _history_cleared(ctx):
    """Red run: the records are gone although the person chose Cancel."""
    ctx.call('history.clear')
    time.sleep(2)


KEPT_PREVIEWS = """import pathlib, sys
folder = pathlib.Path(sys.argv[1], 'putgd', 'previews')
print(*sorted('%s %d' % (p.relative_to(folder), p.stat().st_mtime_ns) for p in folder.rglob('*.png')), sep='\\n')
"""


@recipe('history.more-menu', 'confirm.history-clear', needs=('history_rows',), timeout=360, red=in_turn.red)
@in_turn.check
def clear_history(ctx):
    """Clear temporary files removes the large previews and nothing else, not even the list's small pictures; Clear history records empties the list. Cancel does neither."""
    from .settings_effects import _data     # the fixture gives put.gd a data folder of its own, not the one of the shell
    menu, question = 'history.more-menu', 'confirm.history-clear'
    _open(ctx)
    image = ctx.fixture('history_rows')['image']['id']
    ctx.view('ui.history', {'action': 'select', 'ids': [image]})
    ctx.wait(lambda: _state(ctx)['canExpandPreview'], 'retained image preview loads')
    detail = lambda: _result(ctx.call('history.detail', {'id': image}))
    total, local_before = [_state(ctx)['total']], detail()['local']
    folder = shlex.quote(_data(ctx) + '/putgd/previews')

    def previews():
        # A preview that put.gd draws again has another time, so it is not the one of before.
        reply = ctx.shell('python3 -c ' + shlex.quote(KEPT_PREVIEWS) + ' ' + shlex.quote(_data(ctx)))
        if reply['returncode']:
            ctx.blocked('the folder of the kept previews could not be read')
        return set(reply['stdout'].split('\n')) - {''}
    kept = previews()
    large = {name for name in kept if name.startswith('detail/')}
    ctx.expect(total[0] > 0 and large and kept - large, 'the list has items with small pictures, and a large preview is kept')
    _frame(ctx, 'before')

    def shell(command):
        ctx.expect(ctx.shell(command)['returncode'] == 0, 'the previews are changed behind put.gd')

    def ask(action, answer):
        ctx.click('historyManagementExpanded', window='history')
        ctx.frame('more-menu-' + action.split()[1])
        ctx.click('text:' + action + '…', window='historyManagementMenu')
        _wait_window(ctx, 'historyConfirmAction')
        ctx.frame('question-' + action.split()[1], window='historyConfirmAction')
        _confirm_button(ctx, 'historyConfirmAction', answer)
        ctx.wait(lambda: not _state(ctx)['busy'], 'History is ready again')
        time.sleep(1)

    def files_kept():
        there = previews()
        in_turn.found(ctx, after='Cancel', previews_of_before_still_kept=len(kept & there), previews_before=len(kept))
        ctx.expect(kept <= there, 'Cancel keeps the temporary files')

    def items_kept():
        now = _state(ctx)['total']
        in_turn.found(ctx, after='Cancel', items_in_the_list=now, items_before=total[0])
        ctx.expect(now == total[0], 'Cancel keeps the history')
    ask('Clear temporary files', 'Cancel')
    in_turn.look(ctx, lambda: shell('mv -- %s %s.away && mkdir -m 700 -- %s' % (folder, folder, folder)), files_kept,
                 lambda: shell('mv -- %s %s.empty && mv -- %s.away %s' % (folder, folder, folder, folder)), shows='Cancel keeps the temporary files', names=[question])
    ask('Clear history records', 'Cancel')

    def one_less():
        ctx.call('history.forget', {'ids': [i for i in ctx.fixture('history_rows')['ids'] if i != image][:1]})
        ctx.wait(lambda: _state(ctx)['total'] == total[0] - 1, 'one item is forgotten')

    def go_on():
        # The previews of the forgotten item are gone with it.
        total[0] = _state(ctx)['total']
        for names in (kept, large):
            names.intersection_update(previews())
    in_turn.look(ctx, one_less, items_kept, go_on, shows='Cancel keeps the history', names=[question])

    clears = 'Clear temporary files removes the large previews and keeps the small pictures of the list'

    def gone():
        # Settings keep the small pictures for as long as the history itself, unless the person turns that off.
        try:
            ctx.wait(lambda: kept & previews() == kept - large, clears)
        finally:
            there = previews()
            in_turn.found(ctx, asked_for='Clear temporary files', large_previews_still_kept=len(large & there), large_previews_before=len(large),
                          small_pictures_still_kept=len((kept - large) & there), small_pictures_before=len(kept - large))
    in_turn.act(ctx, lambda: ask('Clear temporary files', 'Clear temporary files'), gone, shows=clears, names=[menu])
    ctx.expect(_state(ctx)['total'] == total[0], 'cache cleanup preserves history records')
    ctx.expect(detail()['local'] == local_before and ctx.shell('test -s ' + shlex.quote(local_before['path']))['returncode'] == 0, 'cache cleanup preserves the local copy')

    def empty():
        try:
            ctx.wait(lambda: not _state(ctx)['busy'] and _state(ctx)['total'] == 0 and not _listed_names(ctx), 'Clear history records empties the list')
        finally:
            in_turn.found(ctx, asked_for='Clear history records', rows_on_the_screen=len(_listed_names(ctx)))
    in_turn.act(ctx, lambda: ask('Clear history records', 'Clear history records'), empty, shows='Clear history records empties the list', names=[menu])
    _frame(ctx, 'after')
    in_turn.end(ctx)


def _header_point(ctx, box):
    """Find blank chrome from live accessible controls, on either display server."""
    query = {'owned': True, 'visible': True, 'pid': box['pid'],
             'within': [box[k] for k in ('x', 'y', 'width', 'height')]}
    def layout():
        nodes = ctx.accessible(query)
        anchors = [n for n in nodes if n.get('name') == 'Application menu' and n.get('rect')]
        if len(anchors) > 1:
            ctx.blocked('History has ambiguous live Application menu anchors.', issue=820)
        return (nodes, anchors[0]) if anchors else None
    nodes, anchor = ctx.wait(layout, 'accessible History header')
    _, top, _, height = anchor['rect']
    y = top + height / 2
    intervals = [(box['x'] + 2, box['x'] + box['width'] - 2)]
    for node in nodes:
        rect = node.get('rect')
        if not rect or node.get('role') in ('frame', 'panel', 'filler', 'root pane', 'application'):
            continue
        x, top, width, height = rect
        if top <= y < top + height:
            intervals = [part for left, right in intervals
                         for part in ((left, min(right, x - 2)), (max(left, x + width + 2), right))
                         if part[1] > part[0]]
    if not intervals or max(right - left for left, right in intervals) < 16:
        ctx.blocked('History has no verified blank header drag target.', issue=820)
    left, right = max(intervals, key=lambda v: v[1] - v[0])
    point = ((left + right) / 2, y)
    return tuple(round((point[i] - box.get(('screen_x', 'screen_y')[i], 0))
                       * box.get('scale', 1)) for i in (0, 1))


def _menu_names(ctx):
    return {n.get('name') for n in ctx.accessible({'owned': True, 'visible': True, 'role': 'menu item'})}


def _wait_menu(ctx, *names):
    # Runtime menus are resolved by click() through their owner. geometry()
    # deliberately addresses toplevel windows and cannot locate an untitled
    # QMenu as an independent native window.
    pid = ctx.geometry('history')['pid']
    return ctx.wait(lambda: set(names) <= {n.get('name') for n in ctx.accessible(
        {'owned': True, 'pid': pid, 'visible': True, 'showing': True, 'enabled': True, 'role': 'menu item'})},
        'owned runtime menu actions are visible: ' + ', '.join(names))


def _copied_row_details(ctx, row):
    ctx.click('text:Copy details', window='historyRowMenu')
    ctx.break_here()
    def copied():
        try:
            value = json.loads(ctx.clipboard_text())
        except (ValueError, TypeError):
            return None
        return value if isinstance(value, dict) and any(r.get('id') == row['id'] for r in value.get('records', [])) else None
    return ctx.wait(copied, 'keyboard row menu copies selected receipt')


def _application_menu(ctx):
    ctx.click('applicationMenu', window='history')
    expected = {'How capture actions work', 'Check for updates', 'About put.gd', 'Quit put.gd'}
    ctx.wait(lambda: expected <= _menu_names(ctx), 'application menu exposes all four commands')


def _about_closed(ctx):
    """Red run: About goes away again."""
    ctx.wait(lambda: ctx.windows({'name': 'About put.gd', 'visible': True, 'showing': True}), 'About opened')
    ctx.focus('about')
    ctx.keys('Esc')


@recipe('shell.app-menu', needs=('history-row',), red=_about_closed)
def application_menu(ctx):
    """The menu lists its four entries, Esc closes it, and About put.gd opens About. The other three have a check each."""
    row = _row(ctx)
    _frame(ctx, 'before')
    _application_menu(ctx)
    ctx.frame('menu')
    ctx.keys('Esc')
    ctx.wait(lambda: 'Quit put.gd' not in _menu_names(ctx), 'Escape dismisses application menu')
    ctx.expect(_result(ctx.call('history.detail', {'id': row['id']}))['id'] == row['id'],
               'dismissing menu preserves history and resident')
    _application_menu(ctx)
    ctx.click('text:About put.gd', window='applicationMenuPopup')
    ctx.break_here()
    time.sleep(1)
    ctx.wait(lambda: ctx.windows({'name': 'About put.gd', 'visible': True, 'showing': True}), 'About put.gd opens About')
    ctx.frame('after')
    ctx.focus('about')
    ctx.keys('Esc')


def _help_opens_again(ctx):
    _application_menu(ctx)
    ctx.click('text:How capture actions work', window='applicationMenuPopup')
    time.sleep(1)


def _help_closed(ctx):
    ctx.click('text:Close', window='captureHelp')
    time.sleep(1)


@recipe('shell.app-menu-capture-help', needs=('history-row',), red=_help_closed)
def capture_help(ctx):
    """The menu entry opens the help."""
    _row(ctx)
    _frame(ctx, 'before')
    _application_menu(ctx)
    ctx.click('text:How capture actions work', window='applicationMenuPopup')
    help_text = {'owned': True, 'visible': True, 'name': 'How capture actions work'}
    ctx.wait(lambda: ctx.accessible(help_text), 'How capture actions work help is visible')
    ctx.frame('help', window='captureHelp')
    ctx.break_here()
    ctx.expect(ctx.accessible(help_text), 'the help stays open')
    ctx.click('text:Close', window='captureHelp')


@recipe('confirm.setting-help', needs=('history-row',), red=_help_opens_again)
def capture_help_close(ctx):
    """Close closes the help."""
    _row(ctx)
    _frame(ctx, 'before')
    _application_menu(ctx)
    ctx.click('text:How capture actions work', window='applicationMenuPopup')
    ctx.wait(lambda: ctx.accessible({'owned': True, 'visible': True, 'name': 'How capture actions work'}),
             'How capture actions work help is visible')
    ctx.frame('help', window='captureHelp')
    ctx.click('text:Close', window='captureHelp')
    ctx.break_here()
    ctx.wait(lambda: not ctx.accessible({'owned': True, 'visible': True, 'name': 'Help'}),
             'Close dismisses capture help')
    ctx.call('ui.viewState')
    _frame(ctx, 'after')


def _header_menu(ctx, entry):
    """Right-click the header and use this entry of its menu."""
    ctx.click_at(*_header_point(ctx, ctx.geometry('history')), button='right')
    ctx.wait(lambda: {'Minimize', 'Close'} <= _menu_names(ctx) and _menu_names(ctx) & {'Maximize', 'Restore'},
             'header context menu exposes the native window commands')
    ctx.frame('menu-' + entry)
    ctx.click('text:' + entry, window='captureOutputMenu')   # any menu that History's window owns


def _restore_name(ctx):
    """Hyprland never tells a window whether it is maximized, so Maximize switches both ways there (#3250)."""
    return 'Maximize' if '-hyprland-' in ctx.profile['desktop'] else 'Restore'


def _off_its_tile(ctx):
    """A lone tile already fills the space that Maximize would give it, and a drag puts it back in its row: on Hyprland the window floats first."""
    from .shell_menus import _as_wide_as, _tiled
    if _tiled(ctx):
        _as_wide_as(ctx, 1440, 880)


def _ignores_maximize(ctx):
    """Whether this Hyprland is told to ignore Maximize from every app: Omarchy's own configuration says so, and Hyprland's example does."""
    if (ctx.profile.get('compositor') or {}).get('kind') != 'hyprctl':
        return False
    found = ctx.shell('omarchy=$(tr "\\0" "\\n" < /proc/$(pidof -s Hyprland)/environ | sed -n "s/^OMARCHY_PATH=//p"); '
                      'cat "${omarchy:-/usr/share/omarchy}"/default/hypr/*.lua ~/.config/hypr/*.lua 2>/dev/null')['stdout']
    # Comments go, strings stay. What is left is read call by call, and only a rule for every window counts.
    found = re.sub(r'("(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\')|--\[\[.*?\]\]|--[^\n]*', lambda part: part[1] or '', found, flags=re.S)
    everyone = re.compile(r'o\.window\(\s*"\.\*"\s*,|hl\.window_rule\((?=.*\bmatch\s*=\s*\{\s*class\s*=\s*"\.\*"\s*,?\s*\})', re.S)
    if not any(everyone.match(call) and re.search(r'\bsuppress_event\s*=\s*"[^"]*\bmaximize\b', call)
               for call in re.split(r'\b(?=(?:o|hl)\.\w+\s*\()', found)):
        return False
    ctx.note('Hyprland is told here to ignore Maximize from every app')
    return True


def _menu_undone(ctx):
    """Red run: what the last entry did is undone."""
    if _main_windows(ctx):
        return _header_menu(ctx, _restore_name(ctx))
    ctx.view('ui.show', {'view': 'history'})
    _wait_window(ctx, 'history')


@recipe('shell.header-context-menu', needs=('history-row',), timeout=300, red=_menu_undone)
def header_context_menu(ctx):
    """Maximize, Restore, Minimize and Close in the menu of the header do that to the window."""
    _row(ctx)
    _off_its_tile(ctx)
    _window_buttons_ready(ctx)
    before = ctx.geometry('history')
    _frame(ctx, 'before')
    if _ignores_maximize(ctx):
        ctx.note('Maximize and Restore were not tried')
        _header_menu(ctx, 'Close')
        ctx.wait(lambda: not _main_windows(ctx), 'Close closes the window')     # before a red run brings it back
        ctx.break_here()
    else:
        _header_menu(ctx, 'Maximize')
        ctx.break_here()
        time.sleep(1)
        ctx.wait(lambda: ctx.geometry('history')['width'] > before['width'], 'Maximize enlarges the window')
        _header_menu(ctx, _restore_name(ctx))
        ctx.wait(lambda: ctx.geometry('history') == before, 'Restore brings the old size back')
        _header_menu(ctx, 'Close')
    ctx.wait(lambda: not _main_windows(ctx), 'Close closes the window')
    ctx.frame('closed')
    ctx.view('ui.show', {'view': 'history'})
    _wait_window(ctx, 'history')
    if '-hyprland-' in ctx.profile['desktop']:
        ctx.note('Hyprland has no minimized windows, so Minimize was not tried')
        return
    # Last: GNOME doesn't let a program bring back a minimized window of its own.
    _header_menu(ctx, 'Minimize')
    ctx.wait(lambda: _minimized(ctx), 'Minimize minimizes the window')
    ctx.frame('minimized')


def _dragged_back(ctx):
    """Red run: the window is dragged back to where it was."""
    ctx.drag(_beside(ctx.dragged[1]), _beside(ctx.dragged[0]))


def _beside(point):
    """Where a second drag of the header begins or ends: 3 pixels to the left of POINT, which is still blank header.

    After a window was dragged, Hyprland gives the pointer back to it with the next movement only. A second drag that began right where the
    first had ended came without one: its button press reached no window (Omarchy, 2026-12-23, #3628). A person's hand is never that still.
    """
    return point[0] - 3, point[1]


def _large_again(ctx):
    """Red run: the window has its old size again. It stops at its smallest size, so its corner is not where the pointer let go."""
    before = ctx.old_box
    small = ctx.wait(lambda: (g if (g := ctx.geometry('history'))['width'] != before['width'] and g == ctx.geometry('history') else None),
                     'the window has stopped at another size')
    ctx.drag(_resize_point(ctx, small), _resize_point(ctx, before))
    ctx.wait(lambda: (now := ctx.geometry('history')) and (now['width'], now['height']) == (before['width'], before['height']), 'the window is as large as before')


def _dragged_home(ctx, box, moved, drag):
    """DRAG, a second drag, takes the window from MOVED to its old rectangle BOX. Returns where it stands then."""
    # labwc keeps a window's place in whole pixels and cuts off the rest, and a guest's pointer is never quite on one. Two drags lose
    # up to two pixels, always to the left and up (Budgie, 2026-12-23: 240,82 became 239,81).
    lost = 2 if (ctx.profile.get('compositor') or {}).get('kind') == 'toplevel-pixels' else 0

    def home():
        now = ctx.geometry('history')
        return now if (all(now[key] == box[key] for key in ('width', 'height'))
                       and all(0 <= box[key] - now[key] <= lost for key in ('x', 'y'))) else None
    drag()
    try:
        return ctx.wait(home, 'header drag restores original rectangle')
    except DriverFailed:
        raise
    except RecipeFailed:
        # On Omarchy the window stayed where the first drag had put it (2026-12-23). Whether a third one moves it tells more.
        with beside_the_failure(ctx, 'where the second drag left the window'):
            place = lambda g: '%d,%d %dx%d' % tuple(g[key] for key in ('x', 'y', 'width', 'height'))
            left = ctx.geometry('history')
            ctx.note('the window was at %s, the first drag took it to %s, the second to %s' % (place(box), place(moved), place(left)))
            if (left['x'], left['y']) == (moved['x'], moved['y']):
                drag()
                time.sleep(1)
                ctx.note('a third drag took it to ' + place(ctx.geometry('history')))
        raise


@recipe('shell.header-drag', needs=('history-row',), timeout=180, red=_dragged_back)
def header_drag(ctx):
    _row(ctx)
    _off_its_tile(ctx)
    box = ctx.geometry('history')
    _frame(ctx, 'before')
    start = _header_point(ctx, box)
    ctx.expect(box['x'] <= start[0] < box['x'] + box['width']
               and box['y'] <= start[1] < box['y'] + box['height'], 'header hit point is inside shell')
    ctx.dragged = start, (start[0] + 64, start[1] + 48)
    ctx.drag(*ctx.dragged)
    ctx.break_here()
    moved = ctx.wait(lambda: (g if ((g := ctx.geometry('history'))['x'], g['y']) != (box['x'], box['y']) else None), 'real header drag moves window')
    ctx.expect((moved['width'], moved['height']) == (box['width'], box['height']), 'drag preserves size')
    ctx.call('ui.viewState')
    _frame(ctx, 'after')
    # As far back as it was dragged before. Mint's window only follows after the first few points, so it had gone a little less far than the pointer.
    begin = _beside((start[0] + moved['x'] - box['x'], start[1] + moved['y'] - box['y']))
    box = _dragged_home(ctx, box, moved, lambda: ctx.drag(begin, (begin[0] - 64, begin[1] - 48)))
    if _ignores_maximize(ctx):
        return
    ctx.double_click_at(*_header_point(ctx, ctx.geometry('history')))
    ctx.wait(lambda: ctx.geometry('history')['width'] > box['width'], 'a double click on the header maximizes the window')
    _frame(ctx, 'maximized')
    ctx.double_click_at(*_header_point(ctx, ctx.geometry('history')))
    # Hyprland ends maximized for the first of the two presses, which starts a move there, and puts the window around the pointer (#3327).
    keys = ('width', 'height') if '-hyprland-' in ctx.profile['desktop'] else tuple(box)
    ctx.wait(lambda: (now := ctx.geometry('history')) and all(now.get(key) == box[key] for key in keys), 'another double click restores it')


def _resize_point(ctx, box):
    # Ui::WindowEdges has 10x10 corner grips. Their center is inside the live
    # client even when the outermost corner pixel is rounded/transparent.
    scale = 1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1)
    return tuple(round((box[axis] + box[extent] - 5 - box.get(origin, 0)) * scale)
                 for axis, extent, origin in (('x', 'width', 'screen_x'), ('y', 'height', 'screen_y')))


def _not_the_minimum(ctx):
    """Red run: the window stands at another size than the smallest one."""
    box = ctx.geometry('history')
    edge = _resize_point(ctx, box)
    ctx.drag(edge, (edge[0] + 120, edge[1] + 90))


def _in_default_size(ctx):
    """The place of the window, which put.gd opens at 1440 by 880. On Hyprland it is given that size here."""
    from .shell_menus import _as_wide_as, _tiled
    tiled = _tiled(ctx)
    if tiled:
        # A tile has the size that the desktop gives it, and no edges to drag. Out of its row the window has both.
        _as_wide_as(ctx, 1440, 880)
        ctx.note('the desktop opens windows as tiles, so the size that put.gd asks for was not looked at')
    box = ctx.geometry('history')
    ctx.expect((box['width'], box['height']) == tuple(round(size * box.get('scale', 1)) for size in (1440, 880)),
               'the window is 1440 by 880' if tiled else 'the window opens in its default size, 1440 by 880')
    return box


@recipe('shell.minimum-size', needs=('history-row',), timeout=180, red=_not_the_minimum)
def minimum_size(ctx):
    """The window opens at 1440 by 880, and dragged far inwards it stops at 1060 by 680."""
    _row(ctx)
    box = _in_default_size(ctx)
    scale = box.get('scale', 1)
    _frame(ctx, 'before')
    edge = _resize_point(ctx, box)
    ctx.drag(edge, (edge[0] - 600, edge[1] - 500))
    ctx.wait(lambda: ctx.geometry('history')['width'] != box['width'], 'edge drag resizes shell')
    ctx.break_here()
    small = ctx.wait(lambda: (g if ((g := ctx.geometry('history'))['width'], g['height']) == (round(1060 * scale), round(680 * scale)) else None),
                     'shell respects 1060 by 680 logical minimum')
    _frame(ctx, 'after', COMPACT)
    ctx.drag(_resize_point(ctx, small), edge)


@recipe('shell.edge-resize', needs=('history-row',), timeout=180, red=_large_again)
def edge_resize(ctx):
    _row(ctx)
    box = _in_default_size(ctx)
    _frame(ctx, 'before')
    edge = _resize_point(ctx, box)
    ctx.old_box = box
    ctx.drag(edge, (edge[0] - 600, edge[1] - 500))
    ctx.break_here()
    resized = ctx.wait(lambda: (g if ((g := ctx.geometry('history'))['width'], g['height']) != (box['width'], box['height']) else None), 'edge drag resizes shell')
    scale = box.get('scale', 1)
    ctx.expect(resized['width'] == round(1060 * scale) and resized['height'] == round(680 * scale), 'shell respects 1060 by 680 logical minimum')
    ctx.call('ui.viewState')
    _frame(ctx, 'after', COMPACT)
    new_edge = _resize_point(ctx, resized)
    ctx.drag(new_edge, edge)


def _window_buttons_ready(ctx):
    anchor = ctx.profile.get('history_window_anchor')
    if not anchor:
        return
    box = ctx.geometry('history')
    tolerance = ctx.profile.get('history_window_anchor_tolerance', 0)
    def in_pose(geometry):
        return all(max(0, anchor[k] - tolerance) <= geometry[k] <= anchor[k] + tolerance for k in ('x', 'y'))
    if in_pose(box):
        return
    # Keep chrome outside the desktop's right-aligned notification column.
    # Move by a live blank header point; every gesture retains the normal guard.
    start = _header_point(ctx, box)
    scale = 1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1)
    end = tuple(round(start[i] + (anchor[k] - box[k]) * scale) for i, k in enumerate(('x', 'y')))
    ctx.drag(start, end)
    moved = ctx.wait(lambda: (g if in_pose(g := ctx.geometry('history')) else None),
                     'main window moved clear of notification column')
    ctx.expect(all(moved[k] == box[k] for k in ('width', 'height')), 'placement preserves the exact window size')
    ctx.note('History chrome setup pose: ' + json.dumps({k: moved[k] for k in ('x', 'y', 'width', 'height')}))



@contextmanager
def _all_window_buttons(ctx):
    """GNOME by itself shows no button but Close, and put.gd's window does as the desktop does. In a guest the desktop gets the others
    for the check, as with GNOME's own Tweaks."""
    from . import shell_window
    if '-gnome-' not in ctx.profile['desktop'] or ctx.placement != 'guest' or {'Minimize', 'Maximize'} <= set(sum(shell_window._buttons(ctx), [])):
        yield
        return
    key = ' org.gnome.desktop.wm.preferences button-layout '
    with shell_window._guest(ctx) as scope:
        old = ctx.shell(shell_window.NATIVE + 'get' + key)
        ctx.expect(old['returncode'] == 0 and ':' in old['stdout'], 'the desktop says where its window buttons are')
        scope.defer("the desktop's window buttons", lambda: shell_window._done(
            ctx, shell_window.NATIVE + 'set' + key + shlex.quote(old['stdout'].strip()), 'the buttons of the desktop are back', cleanup=True), priority=10, guest_only=True)
        with shell_window._session_settings(ctx, scope):
            shell_window._done(ctx, shell_window.NATIVE + 'set' + key + "':minimize,maximize,close'", 'the desktop has all three window buttons')
            shell_window._new_window(ctx)
            ctx.wait(lambda: shell_window._buttons(ctx) == [[], ['Minimize', 'Maximize', 'Close window']], "put.gd's window has all three buttons")
            yield


@recipe('shell.window-maximize', needs=('history-row',), red=lambda ctx: _click_history_node(ctx, {'name': _restore_name(ctx), 'role': 'push button'}))
def maximize(ctx):
    _row(ctx)
    _off_its_tile(ctx)
    if _ignores_maximize(ctx):
        ctx.blocked('Maximize does nothing here for any app')
    with _all_window_buttons(ctx):
        _window_buttons_ready(ctx)
        original = ctx.geometry('history')
        _frame(ctx, 'before')
        _click_history_node(ctx, {'name': 'Maximize', 'role': 'push button'})
        ctx.break_here()
        enlarged = ctx.wait(lambda: (g if (g := ctx.geometry('history'))['width'] > original['width'] else None), 'Maximize enlarges shell')
        ctx.expect(enlarged['height'] >= original['height'], 'maximized height grows')
        ctx.call('ui.viewState')
        _frame(ctx, 'maximized')
        _click_history_node(ctx, {'name': _restore_name(ctx), 'role': 'push button'})
        ctx.wait(lambda: ctx.geometry('history') == original, 'Restore returns exact original geometry')
        _frame(ctx, 'after')


def _main_windows(ctx, include_hidden=False):
    """Inspect only the private family's exact main-window title."""
    key = 'history_hidden_window_query' if include_hidden else 'history_window_query'
    query = ctx.profile.get(key, {'title': r'^put\.gd$', 'include_hidden': include_hidden})
    observed, departed = {}, []
    def inventory():
        try:
            observed['rows'] = ctx.windows(query)
            return True  # A successfully read empty inventory is meaningful.
        except RecipeBlocked as error:
            if ('accessibility walk incomplete' not in error.reason
                    or 'Message recipient disconnected from message bus' not in error.reason):
                raise
            departed.append(error)
            return False
    try:
        ctx.wait(inventory, 'native window inventory settles after departed AT-SPI client', timeout=10)
    except RecipeFailed:
        if departed:
            raise departed[-1]
        raise
    if departed:
        ctx.note('Native window inventory was re-read successfully after a departed AT-SPI client; no absence inferred from the refused query.')
    return observed['rows']


def _minimized(ctx):
    """The desktop says that put.gd's window is minimized. On Wayland only its own list of windows knows that, not AT-SPI."""
    compositor = ctx.profile.get('compositor')
    if compositor and ctx.profile.get('session') == 'wayland':
        rows = [w for w in ctx._probe('compositor_windows', {'compositor': compositor})['windows'] if w.get('title') == 'put.gd' and 'minimized' in w]
        if rows:
            return all(w['minimized'] for w in rows)
    states = [w.get('states', {}) for w in _main_windows(ctx, True)]
    return any(s.get('minimized') or s.get('iconified') for s in states)


@recipe('shell.window-minimize', needs=('history-row',), timeout=300, red=in_turn.red)
@in_turn.check
def minimize(ctx):
    """Minimize with the chrome button and observe the compositor state."""
    if '-hyprland-' in ctx.profile['desktop']:
        ctx.blocked('Hyprland has no minimized windows')
    row = _row(ctx)
    with _all_window_buttons(ctx):
        _window_buttons_ready(ctx)
        _frame(ctx, 'before')
        says = 'window manager confirms minimized shell'
        try:
            in_turn.act(ctx, lambda: _click_history_node(ctx, {'name': 'Minimize', 'role': 'push button'}),
                        lambda: in_turn.stays(ctx, lambda: _minimized(ctx), says), shows=says, kept=in_turn.SCREEN)
        finally:
            ctx.view('ui.show', {'view': 'history'})
        ctx.expect(_result(ctx.call('history.detail', {'id': row['id']}))['id'] == row['id'],
                   'resident and history survive minimize')
        if '-gnome-' not in ctx.profile['desktop']:     # GNOME doesn't let a program bring back a minimized window of its own
            ctx.wait(lambda: _main_windows(ctx) and not _minimized(ctx), 'resident restores the minimized window')
            _frame(ctx, 'after')
    in_turn.end(ctx)


@recipe('shell.window-close', needs=('history-row',), red=_history_shown)
def close_window(ctx):
    """Close the shell and prove the resident still serves its original row."""
    row = _row(ctx)
    _window_buttons_ready(ctx)
    _frame(ctx, 'before')
    _click_history_node(ctx, {'name': 'Close window', 'role': 'push button'})
    ctx.break_here()
    try:
        ctx.wait(lambda: not _main_windows(ctx), 'closed shell has no visible main window')
        ctx.expect(_result(ctx.call('history.detail', {'id': row['id']}))['id'] == row['id'],
                   'resident remains available after window Close')
        ctx.frame('closed')
    finally:
        ctx.view('ui.show', {'view': 'history'})
    ctx.wait(lambda: _main_windows(ctx), 'resident reopens the closed shell')
    _frame(ctx, 'after')


def _launcher(ctx, flag):
    # The public shell runs in Target's owned private XDG environment. Launcher
    # flags are literal, nonsecret commands; JSON method parameters stay on the
    # core's params-stdin CLI path. No alternate transport/backend is created.
    import shlex
    ctx.expect(flag in ('--version', '--version-json', '--history', '--activity'), 'supported launcher flag')
    recipe_of, other = getattr(ctx, '_other_launcher', (None, None))
    executable = other if recipe_of is ctx.recipe else ctx.fixture('launcher').executable
    return ctx.shell(shlex.quote(executable) + ' ' + flag)


def _launcher_identity(ctx):
    return _launcher(ctx, '--version')


def _older_launcher(ctx):
    """Red run: the installed launcher is one of another version."""
    path = ctx.target.root + '/files/older-launcher'
    script = '#!/bin/sh\necho \'{"version": "26.101.1"}\'\n'
    made = ctx.shell('printf %s ' + shlex.quote(script) + ' > ' + path + ' && chmod 700 ' + path)
    ctx.expect(made['returncode'] == 0, 'another launcher was put in place')
    ctx._other_launcher = ctx.recipe, path      # the next check of the run has the real one


def _on_settings(ctx):
    """Red run: put.gd's window is on Settings, whatever was asked for."""
    ctx.call('ui.show', {'view': 'settings'})
    ctx.shell('sleep .5')


@recipe('cli.version', needs=('launcher',), red=_older_launcher)
def cli_version(ctx):
    ctx.view('ui.show', {'view': 'history'})
    ctx.wait(lambda: _result(ctx.call('ui.viewState'))['state'] == 'ready', 'History helper ready')
    _frame(ctx, 'before')
    text = _launcher_identity(ctx)
    ctx.expect(text['returncode'] == 0 and text['stdout'].startswith('putgd '), 'launcher prints version')
    ctx.break_here()
    reply = _launcher(ctx, '--version-json')
    ctx.expect(reply['returncode'] == 0, 'launcher version JSON succeeds')
    version = json.loads(reply['stdout'])
    authoritative = _result(ctx.call('ui.snapshot'))['build']
    in_turn.found(ctx, the_launcher_says=version.get('version'), put_gd_itself_says=authoritative.get('version'), the_whole_answer_is_the_same=version == authoritative)
    ctx.expect(version == authoritative, 'version JSON matches exact resident build')
    _frame(ctx, 'after')


def _pointer_moves(ctx):
    """The window has just opened under the pointer, which still rests where Close was clicked. A hand moves the mouse before the next click.

    Hyprland 0.57 doesn't tell a new window about a pointer that was on a surface of the desktop's own, such as a wallpaper, until
    the pointer moves (CInputManager::sendMotionEventsToFocused). On Omarchy the click on Close was lost that way (#3443).
    """
    if (ctx.profile.get('compositor') or {}).get('kind') != 'hyprctl':
        return
    box, _, (x, y) = _window_node(ctx, 'history', {'name': 'Close window', 'role': 'push button'})
    for at in ((x - 160, y + 120), (x, y)):
        ctx.hover(*at, head=box.get('head', 0))
        time.sleep(.5)
    ctx.note('the pointer moved off Close and back before the click, because Hyprland tells a new window of no pointer that rests')


def _close_after_moving(ctx):
    """The click on Close did nothing. On Omarchy the window had opened under the pointer, which had not moved since (#3443):
    say whether the button notices a pointer that comes back, and a click then. The check has failed either way."""
    closed = None
    with beside_the_failure(ctx, 'whether a click on Close works after the pointer has moved', seconds=20):     # its pauses alone take three
        box, _, (x, y) = _window_node(ctx, 'history', {'name': 'Close window', 'role': 'push button'})
        head = box.get('head', 0)
        ctx.hover(x - 160, y + 120, head=head)
        time.sleep(.5)
        ctx.frame('pointer-away')
        ctx.hover(x, y, head=head)
        time.sleep(.5)
        ctx.frame('pointer-back')
        ctx.click_at(x, y, head=head)
        time.sleep(2)
        left = _main_windows(ctx)
        ctx.note('after the pointer had moved away and back, a click on Close ' + ('did nothing' if left else 'closed the window'))
        closed = None if left else (x, y, head)
    if closed and (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        _close_without_animations(ctx, *closed)      # with its own time, on a slow guest as well


def _close_without_animations(ctx, x, y, head):
    """The window opens once more under a pointer that stands still, this time at once in its place. If the click works now, it was
    lost because Hyprland had told put.gd where the pointer is while the window still moved (#3443)."""
    with beside_the_failure(ctx, 'whether a click on Close works without animations', seconds=20):
        def animations(on):
            return ctx.shell('hyprctl -i 0 eval ' + shlex.quote('hl.config({ animations = { enabled = %s } })' % on), cleanup=on == 'true')['stdout'].strip()
        option = json.loads(ctx.shell('hyprctl -i 0 -j getoption animations:enabled')['stdout'])
        if option.get('bool', option.get('int')) not in (True, 1):
            return ctx.note('Hyprland had no animations')
        try:
            said = animations('false')
            if said != 'ok':
                return ctx.note('Hyprland did not switch its animations off: ' + said)
            _launcher(ctx, '--history')
            _wait_window(ctx, 'history')
            time.sleep(2)
            ctx.frame('open-without-animations')
            ctx.click_at(x, y, head=head)
            time.sleep(2)
            ctx.note('without animations and without a move of the pointer, a click on Close ' + ('did nothing' if _main_windows(ctx) else 'closed the window'))
        finally:
            animations('true')


@recipe('cli.launcher-history', 'cli.second-launch', needs=('history-row', 'launcher'), timeout=240, red=_on_settings)
def launcher_history(ctx):
    _launcher_identity(ctx)
    _row(ctx)
    _frame(ctx, 'before')
    epoch = _result(ctx.call('ui.snapshot'))['residentEpoch']
    for flag in ('--history', '--activity'):
        _window_buttons_ready(ctx)
        if flag == '--activity':
            _pointer_moves(ctx)
        _click_history_node(ctx, {'name': 'Close window', 'role': 'push button'})
        try:
            ctx.wait(lambda: not _main_windows(ctx), 'shell is hidden before second launcher')
        except Stopped:
            raise
        except RecipeFailed:
            _close_after_moving(ctx)
            raise
        ctx.frame('closed-' + flag)
        reply = _launcher(ctx, flag)
        ctx.expect(reply['returncode'] == 0, 'second launcher forwards ' + flag)
        ctx.wait(lambda: _result(ctx.call('ui.viewState'))['state'] == 'ready', 'existing resident shows History')
        _wait_window(ctx, 'history')
        ctx.break_here()
        ctx.wait(lambda: _selected_page(ctx, 'History'), 'forwarded launcher selects History')
        ctx.expect(_result(ctx.call('ui.snapshot'))['residentEpoch'] == epoch, 'second launch forwards to the same resident')
        ctx.wait(lambda: not _state(ctx)['busy'] and _state(ctx)['total'] >= 1, 'forwarded launch retains settled history')
    _frame(ctx, 'after')


def _leaves(value, path=()):
    """Every single value of a nested answer, by where it stands."""
    if isinstance(value, dict) and value:
        return {k: v for key, item in value.items() for k, v in _leaves(item, path + (key,)).items()}
    if isinstance(value, list) and value:
        return {k: v for i, item in enumerate(value) for k, v in _leaves(item, path + (i,)).items()}
    return {path: value}


def _setting_changes(ctx):
    """Red run: a setting is another one than MCP says, as if its answer were made up or old."""
    current = _result(ctx.call('settings.get'))
    ctx.call('settings.patch', {'expectedRevision': current['metadata']['observedRevision'], 'patch': {
        'preferences': {'notifications': not current['document']['preferences']['notifications']}}})


@recipe('mcp.inspect', red=_setting_changes)
def mcp_inspect(ctx):
    """What MCP's inspect says is what put.gd itself says, value by value."""
    ctx.view('ui.show', {'view': 'history'})
    ctx.wait(lambda: _result(ctx.call('ui.viewState'))['state'] == 'ready', 'History helper ready')
    _frame(ctx, 'before')
    methods = {'capabilities': 'capabilities', 'diagnostics': 'diagnostics', 'configuration': 'settings.get'}
    read = lambda: {name: _leaves(_result(ctx.call(method))) for name, method in methods.items()}
    before = read()
    inspection = _result(ctx.mcp('inspect'))
    ctx.break_here()
    after = read()
    ctx.expect(set(inspection) == set(methods), 'MCP inspect returns three sections')
    for name in methods:
        said = _leaves(_result(inspection[name]))
        # Counters and clocks move between two looks. A setting does not: only the free disk space that is told beside the settings.
        if name == 'configuration':
            moving = {('effectiveLimits', 'disk', key) for key in ('availableBytes', 'freeBytes')}
        else:
            moving = {k for k in before[name].keys() | after[name].keys() if before[name].get(k) != after[name].get(k)}
            # put.gd gives memory back on its own, so these can change for a moment between the two looks and read the same in both.
            moving |= {k for k in after[name] if k[0] == 'memory' and k != ('memory', 'allocatorReclamationSupported')}
        wrong = sorted('.'.join(map(str, k)) for k in (said.keys() | after[name].keys()) - moving if k not in said or
                       k not in after[name] or said[k] != after[name][k])
        ctx.note('%s: %d values, %d of them moving%s' % (name, len(said), len(moving), ': ' + ', '.join(
            sorted('.'.join(map(str, k)) for k in moving)[:12]) if moving else ''))
        ctx.expect(len(said) > 20 and len(moving) < len(said) / 4, name + ' holds real values')
        ctx.expect(not wrong, name + ' is what put.gd says itself; different: ' + ', '.join(wrong[:8]))
    view = _result(ctx.mcp('get_view_state'))
    ctx.expect(view == _result(ctx.call('ui.viewState')), 'MCP view-state matches resident')
    ctx.expect(_selected_page(ctx, 'History'), 'the window on the screen shows the page MCP was asked about')
    _frame(ctx, 'after')


@recipe('history.view-gallery', needs=('history-row',), timeout=240, red=_undone(action='setView', view='list'))
def view_gallery(ctx):
    """The button shows the items as pictures, and a single click there opens the details."""
    row = _row(ctx)
    _frame(ctx, 'before')
    ctx.click('historyGridMode', window='history')
    ctx.break_here()
    time.sleep(1)
    ctx.wait(lambda: _state(ctx)['gridMode'], 'the gallery shows')
    _frame(ctx, 'gallery', GALLERY)
    _details(ctx)
    ctx.expect(row['id'] in _state(ctx)['selectedIds'], 'gallery keeps exact row identity')
    _frame(ctx, 'gallery-details', '55-history-gallery-details')


@recipe('history.view-list', needs=('history-row',), timeout=240, red=_undone(action='setView', view='gallery'))
def view_list(ctx):
    """From the gallery, the other button shows the list again."""
    _row(ctx)
    _gallery(ctx)
    _frame(ctx, 'before', GALLERY)
    ctx.click('historyListMode', window='history')
    ctx.break_here()
    time.sleep(1)
    ctx.wait(lambda: not _state(ctx)['gridMode'], 'List button restores list')
    _frame(ctx, 'after')


@recipe('history.key-enter', needs=('history-row',), timeout=180, red=_undone(action='closeDetails'))
def enter_details(ctx):
    row = _row(ctx)
    _gallery(ctx)
    _frame(ctx, 'before', GALLERY)
    _focus_items(ctx)
    ctx.keys('Home', 'Ctrl+A')
    ctx.wait(lambda: _state(ctx)['selectedRows'] == 1, 'keyboard selects the unique gallery row')
    ctx.keys('Return')
    ctx.break_here()
    ctx.wait(lambda: _state(ctx)['detailsOpen'], 'Return opens single selected row details')
    ctx.expect(row['id'] in _state(ctx)['selectedIds'], 'details belong to selected history ID')
    _frame(ctx, 'after', '55-history-gallery-details')
    ctx.keys('Esc')



@recipe('history.key-esc', needs=('history-row',), timeout=180, red=_undone(action='openDetails'))
def escape_details(ctx):
    _previewed(ctx)
    _details(ctx)
    ctx.keys('Esc')
    ctx.break_here()
    ctx.wait(lambda: not _state(ctx)['detailsOpen'], 'Escape without expanded preview closes details')
    _frame(ctx, 'after', GALLERY)





@recipe('shell.autosave-status', needs=('settings-save-failure',), timeout=240, red=settings_not_saved)
def autosave_status(ctx):
    fault = ctx.fixture('settings-save-failure')
    ctx.view('ui.show', {'view': 'settings'})
    _click_history_node(ctx, {'name': 'General', 'role': 'list item'})
    ctx.wait(lambda: _result(ctx.call('ui.viewState'))['settings']['section'] == 'General', 'General settings selected')
    before = _result(ctx.call('settings.get'))
    enabled = before['document']['preferences']['notifications']
    _frame(ctx, 'before', None)
    _click_history_node(ctx, {'name': 'Show desktop notifications', 'role': 'check box'})
    def retry_visible():
        return _nodes(ctx, name='Retry saving', role='push button')
    ctx.wait(lambda: retry_visible() and 'Retry saving' in _result(ctx.call('ui.diagnostics', {'action': 'inspect'}))['autosave'],
             'Settings explains the refused save and offers Retry saving')
    ctx.expect(_result(ctx.call('settings.get'))['document'] == before['document'],
               'refused write preserves the accepted configuration')
    ctx.frame('changes-not-saved')
    fault.restore()
    ctx.break_here()
    _click_history_node(ctx, {'name': 'Retry saving', 'role': 'push button'})
    ctx.wait(lambda: _result(ctx.call('settings.get'))['document']['preferences']['notifications'] != enabled,
             'real Retry saving commits the pending edit')
    ctx.wait(lambda: not retry_visible() and not _result(ctx.call('ui.diagnostics', {'action': 'inspect'}))['autosave'],
             'accepted save clears the Settings failure banner')
    _frame(ctx, 'after', None)
    ctx.review('Check the Settings error banner and Retry saving button disappear after the successful retry.')


COMMAND_LABELS = {'region': 'Capture region', 'window': 'Capture window', 'desktop': 'Capture desktop',
                  'edit': 'Capture region & edit', 'record': 'Record screen', 'clipboard': 'Upload clipboard'}


def _show_command(ctx, action):
    # Promote secondary scopes through the real setting before testing their
    # button, including disabled-output tooltips and shortcut descriptions.
    if action in ('region', 'window', 'desktop'):
        from .settings import patch
        patch(ctx, {'preferences': {'mainCaptureAction': action}})
    return _command_control(action)


def _command_control(action):
    # A command with a ▾ menu (Capture region, Capture region & edit, Upload
    # clipboard since #2300) is a split QToolButton. Qt 6.10 exports it over
    # AT-SPI as "push button menu" (seen on Plasma Wayland), older Qt as
    # "menu", never as a push button. Any command can gain a menu, so no role
    # is assumed: the unique native name, owned PID, enabled state and live
    # bounds inside History's window still bind the input.
    return {'name': 'Capture region*edit' if action == 'edit' else COMMAND_LABELS[action]}


def _output_again(ctx):
    """Red run: captures have an output again, so nothing is unavailable."""
    from .settings import patch
    patch(ctx, {'archive': {'keepUploads': True}})


@recipe('shell.command-tooltips', needs=('app-profile',), timeout=600, red=_output_again)
def command_tooltips(ctx):
    labels = COMMAND_LABELS
    for unavailable in (False, True):
        if unavailable:
            ctx.fixture('settings-no-output')
            ctx.break_here()
        _open(ctx)
        _window_buttons_ready(ctx)
        if not unavailable:
            _frame(ctx, 'before')
        config = _result(ctx.call('settings.get'))['document']
        for action, label in labels.items():
            wanted = _show_command(ctx, action)
            # The main button keeps its place when it becomes another command: come to it anew, or no tooltip is asked for.
            box, _, point = _window_node(ctx, 'history', wanted)
            ctx.hover(point[0], point[1] + round(200 * (1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1))), head=box.get('head', 0))
            time.sleep(.5)
            node = _hover_history_node(ctx, wanted)
            def tooltip():
                rows = _nodes(ctx, role='tool tip')
                texts = [html.unescape(n.get('text') or n.get('name', '')) for n in rows]
                return next((text for text in texts if label in text or node.get('name', label) in text), None)
            text = ctx.wait(tooltip, 'owned tooltip for ' + action)
            ctx.expect('Output' in text or 'local' in text.lower() or 'Nothing is saved or uploaded' in text,
                       'command tooltip includes actual output behavior')
            shortcut = config['actions'][action].get('shortcut', '')
            if shortcut:
                ctx.expect(shortcut in text, 'tooltip includes configured shortcut')
            if unavailable:
                ctx.expect('New captures have no output' in text, 'tooltip includes unavailability reason')
            _frame(ctx, 'tooltip-' + action + ('-unavailable' if unavailable else '-local'), None)
            ctx.keys('Esc')
        # The pointer leaves the last button: its tooltip would lie over the list's own buttons, which come next.
        ctx.hover(point[0], point[1] + round(200 * (1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1))), head=box.get('head', 0))
        time.sleep(1)
    _frame(ctx, 'after')


def _package_spoiled(ctx):
    folder = ctx.fixture('app-profile').output_dir + '/diagnostics'
    ctx.expect(ctx.shell('sleep 5; for f in ' + shlex.quote(folder) + '/putgd-diagnostics-*.zip; do printf broken > "$f"; done')['returncode'] == 0,
               'saved package replaced')


@recipe('history.save-diagnostics', needs=('history_retry_upload', 'app-profile'), timeout=240, red=_package_spoiled)
def save_diagnostics(ctx):
    row = _row(ctx, 'history_retry_upload')
    root = ctx.fixture('app-profile').output_dir
    _frame(ctx, 'before')
    _click_history_node(ctx, {'name': 'Save diagnostics for this upload', 'role': 'push button'})
    ctx.break_here()
    import shlex
    code = """import hashlib,json,zipfile
from pathlib import Path
root=Path(ROOT)/'diagnostics'
files=list(root.glob('putgd-diagnostics-*.zip')) if root.exists() else []
assert len(files)<=1
if files:
 p=files[0];assert p.is_file() and not p.is_symlink()
 names=[]
 try:
  with zipfile.ZipFile(p) as z:
   names=z.namelist()
   manifest=json.loads(z.read('manifest.json'))
   assert manifest['scope']['operationId']==OPERATION and manifest['operations']==1
   for entry in manifest['files']:
    data=z.read(entry['path'])
    assert len(data)==entry['bytes'] and hashlib.sha256(data).hexdigest()==entry['sha256']
 except Exception:
  print(json.dumps({'valid':False,'names':names}));raise SystemExit(1)
 print(json.dumps({'valid':True,'names':names}))
else:print('{}')
""".replace('ROOT', repr(root)).replace('OPERATION', repr(row['operation_id']))
    def saved():
        reply = ctx.shell('python3 -c ' + shlex.quote(code))
        said = json.loads(reply['stdout'] or '{}')
        if 'names' in said:
            in_turn.found(ctx, in_the_saved_package=said['names'], it_is_about_this_upload_and_every_file_is_whole=said['valid'])
        ctx.expect(reply['returncode'] == 0, 'diagnostics ZIP manifest, scope and every entry hash validate')
        return said.get('valid')
    ctx.wait(saved, 'row diagnostics written to private archive', timeout=30)
    ctx.expect(_result(ctx.call('history.detail', {'id': row['id']}))['id'] == row['id'],
               'saving diagnostics preserves the failed receipt')
    _frame(ctx, 'after')


@recipe('history.local-copy-settings', needs=('history_retry_local',), timeout=240, red=_history_shown)
def local_copy_settings(ctx):
    row = _row(ctx, 'history_retry_local')
    detail = _result(ctx.call('history.detail', {'id': row['id']}))
    ctx.expect(detail['local']['status'] != 'saved', 'fixture has no successfully retained local copy')
    _frame(ctx, 'before')
    _click_history_node(ctx, {'name': 'Local-copy settings', 'role': 'push button'})
    ctx.break_here()
    _capture_settings(ctx)
    _frame(ctx, 'after', None)


@recipe('history.compact', needs=('history-row',), timeout=180, red=_undone(action='openDetails'))
def compact_details(ctx):
    """With larger text the smallest window has no room for list and details beside each other: the details take the list's place, with a way back."""
    ctx.fixture('history-row')
    # At the usual text size both still fit at 1060 by 680.
    ctx._fixture_manager.scope.restart({'PUTGD_TEXT_SCALE': '1.4'})
    ctx.wait(lambda: _result(ctx.call('ui.snapshot')).get('operationsReady'), 'put.gd has started')
    row = _row(ctx)
    from .shell_menus import _as_wide_as, _tiled
    box = ctx.geometry('history')
    _frame(ctx, 'before')
    if _tiled(ctx):
        _as_wide_as(ctx, 1060)
    else:
        edge = _resize_point(ctx, box)
        ctx.drag(edge, (edge[0] - 600, edge[1] - 500))
    ctx.wait(lambda: _state(ctx)['layout'] == 'compact', 'real resize enters compact History layout')
    try:
        for grid, back in ((False, 'Back to list'), (True, 'Back to gallery')):
            ctx.click('historyGridMode' if grid else 'historyListMode', window='history')
            _focus_items(ctx)
            ctx.keys('Home', 'Return')
            ctx.wait(lambda: _state(ctx)['detailsOpen'] and _state(ctx)['inspectorVisible'], 'compact details replace the list')
            ctx.expect(_state(ctx)['selectedIds'] == [row['id']], 'compact details retain exact history identity')
            ctx.expect(not _nodes(ctx, name='History items and upload activity'), 'details hide the compact list')
            _frame(ctx, 'compact-' + str(grid), None)
            # One button whose words change; GNOME can still tell the old ones.
            _click_history_node(ctx, {'name': 'Back to *', 'role': 'push button'})
            ctx.break_here()
            ctx.wait(lambda: not _state(ctx)['detailsOpen'], back + ' restores browsing')
            ctx.expect(bool(_nodes(ctx, name='History items and upload activity')), 'Back restores the native list')
    finally:
        if _tiled(ctx):
            _as_wide_as(ctx, box['width'])
        else:
            now = ctx.geometry('history')
            ctx.drag(_resize_point(ctx, now), edge)
    ctx.click('historyListMode', window='history')
    _frame(ctx, 'after')

# Composite rows use production inspection plus real input. Fixture setup and
# cleanup stay in core; no fake resident replies or injected Qt events.
def _nodes(ctx, **query):
    return ctx.accessible(dict(owned=True, visible=True, showing=True,
                               pid=ctx.geometry('history')['pid'], **query))


def _selected_page(ctx, label):
    if any(n.get('states', {}).get('selected') for n in _nodes(ctx, role='page tab', name=label)):
        return True
    # Some Qt versions omit the native tab's selected projection. Require one
    # unambiguous visible page container instead. Qt 6.4 can retain SHOWING on
    # virtual QListWidget items after their actual container becomes hidden.
    witnesses = {'History': {'name': 'Show history items'},
                 'Destinations': {'name': 'Add destination', 'role': 'push button'},
                 'Settings': {'name': 'Settings categories', 'role': 'list'}}
    visible = {page: len(_nodes(ctx, **query)) == 1 for page, query in witnesses.items()}
    return visible.get(label, False) and sum(visible.values()) == 1


def _capture_settings(ctx):
    ctx.wait(lambda: _selected_page(ctx, 'Settings'), 'Settings navigation tab selected')
    ctx.wait(lambda: _result(ctx.call('ui.viewState')).get('settings', {}).get('section') == 'Output',
             'resident reports Settings Save & share section')


@recipe('shell.nav', needs=('app-profile',), timeout=240, red=_history_shown)
def navigation(ctx):
    _open(ctx)
    _frame(ctx, 'before')
    for page in ('Destinations', 'Settings', 'History'):
        _click_history_node(ctx, {'role': 'page tab', 'name': page})
        ctx.break_here()
        # Preserve the actual transition when a desktop omits a page witness.
        # Only fixed public landmark names, states and rectangles are logged.
        tabs = _nodes(ctx, role='page tab', name=page)
        landmarks = {'historyList': ('History items and upload activity', 'list'),
                     'settingsRow': ('General', 'list item'),
                     'settingsList': ('Settings categories', 'list'),
                     'destinationButton': ('Add destination', 'push button')}
        counts = {key: len(_nodes(ctx, name=name, role=role)) for key, (name, role) in landmarks.items()}
        ctx.note('Navigation witness ' + page + ': ' + json.dumps({
            'tabs': [{'rect': n.get('rect'), 'states': n.get('states')} for n in tabs],
            'landmarkCounts': counts}))
        _frame(ctx, 'pointer-' + page, None)
        ctx.wait(lambda: _selected_page(ctx, page), page + ' selected after pointer input')
    # The segmented tab bar implements native arrow-key navigation.
    for key, page in (('Right', 'Destinations'), ('Right', 'Settings'), ('Left', 'Destinations'), ('Left', 'History')):
        ctx.keys(key)
        ctx.wait(lambda: _selected_page(ctx, page), page + ' selected after ' + key)
    ctx.call('ui.viewState')
    _frame(ctx, 'after')


@recipe('shell.app-menu-quit', needs=('resident-lifecycle',), timeout=240, red=lambda ctx: (time.sleep(3), ctx.fixture('resident-lifecycle').launch()))
def quit_application(ctx):
    lifecycle = ctx.fixture('resident-lifecycle')
    _open(ctx)
    _frame(ctx, 'before')
    ctx.click('applicationMenu', window='history')
    _wait_menu(ctx, 'Quit put.gd')
    ctx.click('text:Quit put.gd', window='applicationMenuPopup')
    ctx.break_here()
    ctx.wait(lifecycle.stopped, 'private resident socket removed after real Quit')
    ctx.frame('quit')
    new = lifecycle.launch()
    ctx.expect(new != lifecycle.initial, 'relaunch has a new authenticated resident identity')
    _open(ctx)
    _frame(ctx, 'after')


@recipe('shell.output-summary', needs=('app-profile','settings-action-routes'), timeout=240, red=_history_shown)
def output_summary(ctx):
    routes = ctx.fixture('settings-action-routes')
    routes.add('clipboard', routes.profile_ids[1])
    _open(ctx)
    _frame(ctx, 'before')
    # This fixture adds a clipboard route different from the default. The
    # live summary name changes with that configuration, unlike the catalog.
    box, _, point = _window_node(ctx, 'history', _command_control('region'))
    ctx.click_at(*point, button='right', head=box.get('head', 0))
    ctx.wait(lambda: _nodes(ctx, name='Mixed outputs'), 'capture menu exposes the output submenu')
    ctx.hover_accessible({'owned': True, 'pid': box['pid'], 'name': 'Mixed outputs'})
    _wait_menu(ctx, 'Change output')
    pid = ctx.geometry('history')['pid']
    actions = ctx.accessible({'owned': True, 'pid': pid, 'visible': True, 'showing': True,
                              'role': 'menu item', 'name': 'Change output'})
    ctx.expect(len(actions) == 1 and bool(actions[0].get('popup'))
               and actions[0].get('coordinate_space') == 'desktop'
               and actions[0].get('rect') and min(actions[0]['rect'][2:]) > 0
               and not actions[0].get('coordinate_error'), 'one placed owned output-menu action')
    menus = [a for a in actions[0].get('ancestors', [])
             if a.get('pid') == pid and a.get('role', '').lower().replace('_', ' ').replace('-', ' ')
             in ('menu', 'popup menu') and a.get('rect') and min(a['rect'][2:]) > 0]
    ctx.expect(bool(menus), 'output action has a native menu ancestor with live desktop bounds')
    # Read native label/widget-action text inside the placed menu ancestor.
    # An untitled QMenu is not an independent geometry() window.
    rows = ctx.accessible({'owned': True, 'visible': True, 'showing': True,
                           'pid': pid, 'within': menus[-1]['rect']})
    labels = [line.strip() for node in rows for field in ('name', 'text')
              for line in (node.get(field) or '').splitlines()]
    default_prefixes = ('Default: ', 'Default output: ')
    if not any(n.startswith(default_prefixes) for n in labels):
        # Fixed synthetic captions only: distinguish missing popup descendants
        # from an incorrectly scoped menu rectangle without dumping a tree.
        public = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': pid})
        public = [node for node in public if any((node.get(field) or '').startswith(
            default_prefixes + ('Upload clipboard: ',)) for field in ('name', 'text'))
                  or node.get('name') in ('Exceptions', 'Change output')]
        ctx.note('Output popup witness=' + json.dumps({
            'menuBounds': menus[-1]['rect'],
            'scopedLabels': [name for name in labels if name.startswith(default_prefixes + ('Upload clipboard: ',))],
            'publicNodes': [{key: node.get(key) for key in (
                'name', 'text', 'role', 'rect', 'popup', 'coordinate_space', 'coordinate_error', 'objectName')}
                for node in public]}, sort_keys=True))
    ctx.expect(any(n.startswith(default_prefixes) for n in labels), 'popup exposes inherited output')
    ctx.expect(any(n.startswith('Upload clipboard: ') and 'Synthetic 1' in n for n in labels),
               'popup exposes the exact clipboard exception destination')
    ctx.frame('output-popup')
    ctx.click('text:Change output', window='captureOutputMenu')
    ctx.break_here()
    _capture_settings(ctx)
    _frame(ctx, 'after', None)


@recipe('shell.output-warning', needs=('settings-no-output',), timeout=240, red=_history_shown)
def output_warning(ctx):
    ctx.fixture('settings-no-output')
    _open(ctx)
    _frame(ctx, 'before')
    ctx.expect(bool(_nodes(ctx, name='New captures have no output. Choose a destination or turn on Keep a local copy.')),
               'accepted no-output configuration produces the actual warning strip')
    _click_history_node(ctx, {'name': 'Change output', 'role': 'push button'})
    ctx.break_here()
    _capture_settings(ctx)
    ctx.expect(not _nodes(ctx, objectName='chooseCommandOutput'), 'Capture page owns recovery after navigation')
    _frame(ctx, 'after', None)


@recipe('shell.first-launch', timeout=240, red=in_turn.red)
@in_turn.check
def first_launch(ctx):
    """Without a settings file put.gd opens on Settings by itself and says that no output is chosen; its button leads there."""
    profile = ctx.fixture('app-profile', first_launch=True)
    ctx.expect(profile.first_launch, 'core restarted without a configuration file')
    first, there = 'first launch selects Settings without a show command', 'Change output leads to the choice'

    def on_settings():
        try:
            ctx.wait(lambda: _selected_page(ctx, 'Settings'), first)
        finally:
            in_turn.found(ctx, pages_shown_as_selected=[page for page in ('History', 'Destinations', 'Settings') if _selected_page(ctx, page)])
    # Red: put.gd opened on History.
    in_turn.look(ctx, lambda: _history_shown(ctx), on_settings, lambda: ctx.view('ui.show', {'view': 'settings'}), shows=first)
    ctx.call('ui.viewState')
    _frame(ctx, 'before', None)
    ctx.expect(bool(_nodes(ctx, name='New captures have no output. Choose a destination or turn on Keep a local copy.')),
               'first launch explains that no output is configured')
    _click_history_node(ctx, {'name': 'Change output', 'role': 'push button'})
    # Red: put.gd's window is on History after the click.
    in_turn.look(ctx, lambda: _history_shown(ctx), lambda: ctx.wait(lambda: _selected_page(ctx, 'Settings') and _result(ctx.call('ui.viewState')).get('settings', {}).get('section') == 'Output', there), shows=there, kept=in_turn.SCREEN)
    _frame(ctx, 'after', None)
    in_turn.end(ctx)


@recipe('history.list', needs=('history_rows',), timeout=240, red=other_clipboard)
def list_gestures(ctx):
    data = ctx.fixture('history_rows')
    row = _row(ctx, 'history_rows')
    _frame(ctx, 'before')
    # Compact details have an explicit inspectable open/closed state; list at
    # full width already shows its inspector. Gallery uses the same delegates.
    _gallery(ctx)
    _details(ctx)
    ctx.keys('Esc')
    ctx.wait(lambda: not _state(ctx)['detailsOpen'], 'Escape closes Enter details')
    _searched_row(ctx, double=True)
    ctx.wait(lambda: _state(ctx)['detailsOpen'], 'double-click opens exact selected delegate')
    ctx.expect(_state(ctx)['selectedIds'] == [row['id']], 'double-click preserves receipt identity')
    ctx.keys('Esc')
    ctx.click('historyListMode', window='history')
    _search(ctx, '')
    _focus_items(ctx)
    ctx.keys('Home', 'Ctrl+A')
    ctx.wait(lambda: set(_state(ctx)['selectedIds']) == set(data.ids), 'extended selection contains every independent fixture receipt')
    # Context menu at a native row point, with the native menu's Copy details
    # proving the clicked row rather than optimistic menu visibility alone.
    _search(ctx, _distinct_text(ctx, row))
    _focus_items(ctx)
    ctx.keys('Home')
    _searched_row(ctx, button='right')
    _wait_menu(ctx, 'Copy details')
    ctx.frame('context-menu')
    copied = _copied_row_details(ctx, row)
    ctx.expect([r['id'] for r in copied['records']] == [row['id']], 'right-click menu acts on exact row')
    _frame(ctx, 'after')


def _recent(ctx):
    return _result(ctx.call('operation.recent'))['operations']


def _new_operation(ctx, previous, action):
    def observed():
        matches = [o for o in _recent(ctx) if o['id'] not in previous and o['action'] == action]
        ctx.expect(len(matches) <= 1, 'one operation admitted for one command')
        return matches[0] if matches else None
    value = ctx.wait(observed, 'new ' + action + ' operation')
    ctx.note('operationId=' + value['id'] + ' action=' + action)
    return value


def _settle(ctx, identity):
    return ctx.wait(lambda: (v if (v := _result(ctx.call('operation.inspect', {'id': identity})))['state']
                            in ('completed', 'cancelled', 'failed', 'partial', 'interrupted') else None),
                    'owned operation settles', timeout=45)


def _end(ctx, identity):
    """Cancel an operation that may already have ended by itself."""
    try:
        ctx.call('operation.cancel', {'id': identity})
    except DriverFailed as error:
        if not str(error).endswith('operation_inactive'):
            raise


AS_SHOWN, AS_CAPTURED = 'the saved picture is what was on the screen', 'the-saved-picture'


def _as_shown(ctx, action):
    """The saved picture has, pixel by pixel, what the still page shows: all of it, or for a window the part where the window is."""
    scene = ctx.fixture('selector-desktop')
    scene.command('raise')
    time.sleep(1)
    saved, shown = seen.picture(ctx, ctx.made), seen.screen(ctx)
    in_turn.picture(ctx, AS_CAPTURED, saved)
    first = scene.screens[0]
    places = [(min(s[0] for s in scene.screens) - first[0], min(s[1] for s in scene.screens) - first[1])]
    if action == 'window':
        # put.gd hides its own windows, so the window in use is the one with the test picture.
        box = ctx.geometry('trayFixture')
        scale = box.get('scale', 1)
        # Where the desktop draws the title bar (Plasma), the box is the window without it and the picture has it.
        title = saved.height - box['height'] * scale
        ctx.expect(abs(box['width'] * scale - saved.width) <= 4 and -4 <= title <= 60 * scale, 'the picture has the size of the window')
        left, top = ((box[k] - box.get('screen_' + k, 0)) * scale for k in ('x', 'y'))
        # Debian's Plasma draws a line round the window as well, one pixel wide (2026-12-23): the picture has it at the sides and the foot.
        side = (saved.width - box['width'] * scale) / 2
        places = [(round(left), round(top)), (round(left), round(top - title)), (round(left - side), round(top - title + side))]

    def share(x, y, screen):
        # The middle of the picture: panels, banners and the edge of a window change by themselves.
        left, top = max(saved.width // 4, -x), max(saved.height // 4, -y)
        right, bottom = min(3 * saved.width // 4, screen.width - x), min(3 * saved.height // 4, screen.height - y)
        if action != 'window':
            right, bottom = min(right, 3 * screen.width // 4 - x), min(bottom, 3 * screen.height // 4 - y)
        if right - left < 20 or bottom - top < 20:
            return 0
        return seen.alike(saved.crop((left, top, right, bottom)), screen.crop((left + x, top + y, right + x, bottom + y)))
    best = max(share(x, y, shown) for x, y in places)
    ctx.note('%s: %.2f%% of the pixels match' % (AS_SHOWN, best * 100))
    with proves(ctx, ctx.recipe.interactions, AS_SHOWN, AS_CAPTURED):
        ctx.expect(best >= seen.SHARE, AS_SHOWN)


def _spoiled(ctx):
    """Red run: the saved picture is an older one, for the page has moved on since; the saved text, the open editor or the open selector is lost."""
    if ctx.made and ctx.made.endswith('.png'):
        scene = ctx.fixture('selector-desktop')
        scene.command('raise')
        time.sleep(1)
        before = seen.screen(ctx)
        scene.command('resume')
        time.sleep(1.3)
        scene.command('freeze')
        time.sleep(.5)
        # One window is a small part of the screen.
        ctx.expect(seen.alike(seen.screen(ctx), before) < .97, 'the page shows something else now')
    elif ctx.made:
        ctx.expect(ctx.shell('printf broken > ' + shlex.quote(ctx.made))['returncode'] == 0, 'the saved file is replaced')
    else:
        ctx.call('operation.cancel', {'id': ctx.operation})


def _is_picture(ctx, path):
    code = ("import struct,sys\ndata=open(sys.argv[1],'rb').read()\n"
            "assert data[:8]==b'\\x89PNG\\r\\n\\x1a\\n' and data[-8:-4]==b'IEND'\n"
            "print(*struct.unpack('!II',data[16:24]))")
    reply = ctx.shell('python3 -c ' + shlex.quote(code) + ' ' + shlex.quote(path))
    ctx.expect(reply['returncode'] == 0, 'the saved file is a whole picture')
    return tuple(map(int, reply['stdout'].split()))


def _selector_opens(ctx, window, action):
    """put.gd's selector is on the screen. If it never comes, that is put.gd's failure and not the lab's."""
    try:
        there = bool(ctx.geometry(window))      # waits for it
    except RecipeFailed as error:
        if not getattr(error, 'expected', False):
            raise
        there = False
    ctx.frame('selector-' + action)
    ctx.expect(there, SELECTOR)


SELECTOR = 'the command opens the selector'


def _exercise_command(ctx, action, dispatch, *, external_focus=True, take=False):
    proven = lambda words, picture: proves(ctx, ctx.recipe.interactions, words, picture) if take else nullcontext()
    if action == 'clipboard':
        source = ctx.fixture('events.clipboard')
        ctx.wait(lambda: ctx.clipboard_text() == source.text, 'synthetic text clipboard acquired')
    elif action == 'window' and external_focus:
        scene = ctx.fixture('selector-desktop')
        scene.command('raise')
        ctx.focus('historyFixture', raise_window=False)
    previous = {v['id'] for v in _recent(ctx)}
    if take and action in ('region', 'window', 'desktop'):
        ctx.fixture('selector-desktop').command('freeze')     # so that the picture and a later look at the screen can be compared
        time.sleep(.5)
    dispatch(action)
    operation = _new_operation(ctx, previous, action)
    identity = ctx.operation = operation['id']
    ctx.made = None
    try:
        if take and action in ('region', 'edit'):
            _selector_opens(ctx, 'region', action)
            ctx.focus('region', raise_window=False)
            ctx.keys('Return')
            if action == 'edit':
                ctx.wait(lambda: _result(ctx.call('operation.inspect', {'id': identity}))['state'] == 'editing',
                         'the captured picture opens in the editor')
                # put.gd says "editing" before its window is there, and would say it without one too.
                window = lambda: bool(ctx.windows({'title': ctx.profile['window_titles']['editor']}))
                ctx.wait(window, "the editor's window opens", timeout=30)
                ctx.break_here()
                time.sleep(1)
                with proven('the editor stays open', 'editor'):
                    ctx.frame('editor')
                    ctx.expect(window() and _result(ctx.call('operation.inspect', {'id': identity}))['state'] == 'editing', 'the editor stays open')
            else:
                state = _settle(ctx, identity)
                ctx.expect(state['state'] == 'completed' and len(state.get('items', [])) == 1, 'one picture is saved')
                ctx.made = state['items'][0]['local']['path']
                ctx.break_here()
                _is_picture(ctx, ctx.made)
                _as_shown(ctx, action)
        elif action in ('region', 'edit', 'record'):
            if take:
                ctx.break_here()
                time.sleep(1)
            window = 'recsel' if action == 'record' else 'region'
            with proven(SELECTOR, 'selector-' + action):
                _selector_opens(ctx, window, action)
            ctx.expect(operation['state'] not in ('failed', 'interrupted'), 'command reached its real selector')
            ctx.focus(window, raise_window=False)
            ctx.keys('Esc')
            ctx.expect(_settle(ctx, identity)['state'] == 'cancelled', 'real Escape cancels the new selector')
        else:
            state = _settle(ctx, identity)
            ctx.expect(state['state'] == 'completed' and bool(state.get('items')), 'local command completed')
            ctx.expect(all(i['uploadStatus'] == 'local_only' and i['local']['status'] == 'saved' for i in state['items']),
                       'every artifact saved locally without publication')
            ctx.made = state['items'][0]['local']['path']
            if take:
                ctx.break_here()
                if action != 'clipboard':
                    width, height = _is_picture(ctx, ctx.made)
                    screen = ctx.fixture('selector-desktop').screens[0][2:]
                    ctx.expect((width >= screen[0] and height >= screen[1]) == (action == 'desktop'),
                               'the picture is ' + ('the whole screen' if action == 'desktop' else 'one window, not the whole screen'))
                    _as_shown(ctx, action)
            if action == 'clipboard':
                # Read only these operation-owned local paths. No existing
                # clipboard payload or arbitrary user file is inspected.
                import shlex
                path = state['items'][0]['local']['path']
                ctx._saved_text = shlex.quote(path)
                ctx.break_here()
                script = 'python3 -c ' + shlex.quote('from pathlib import Path;assert Path(' + repr(path) + ').read_text() == ' + repr(source.text))
                words = 'saved clipboard bytes match the synthetic source'
                with proven(words, in_turn.FOUND):
                    same = ctx.shell(script)['returncode'] == 0
                    in_turn.found(ctx, the_saved_file_has='the text that was copied' if same else 'another text')
                    ctx.expect(same, words)
        ctx.frame('completed-' + action)
    except (RecipeBlocked, RecipeFailed):
        if action in ('region', 'edit', 'record'):
            # Retain only the owned operation's status and fixed selector names.
            # These diagnostics distinguish a failed backend from a missing
            # native placement/focus witness without reading foreign windows.
            try:
                state = _result(ctx.call('operation.inspect', {'id': identity}))
                captions = ('Capture region', 'Recording region')
                nodes = [node for caption in captions for node in ctx.accessible(
                    {'owned': True, 'name': caption, 'visible': True, 'showing': True})]
                ctx.note('selector failure diagnostic=' + json.dumps({
                    'state': state.get('state'), 'phase': state.get('phase'),
                    'errorCode': (state.get('error') or {}).get('code'),
                    'itemErrorCodes': [(item.get('error') or {}).get('code') for item in state.get('items', [])],
                    'nativeSelectors': [{key: node.get(key) for key in (
                        'name', 'role', 'rect', 'coordinate_space', 'coordinate_error', 'owned', 'pid')}
                        for node in nodes]}, sort_keys=True))
            except Exception as diagnostic_error:
                ctx.note('selector failure diagnostic unavailable: ' + type(diagnostic_error).__name__)
        raise
    finally:
        _end(ctx, identity)


def _shell_command_recipe(interaction, action):
    def command(ctx):
        ctx.fixture('app-profile')
        if action != 'clipboard':
            scene = ctx.fixture('selector-desktop')
            scene.command('raise')
            if action == 'window':
                scene.command('small')      # or a picture of the whole screen would do for one of the window
        _open(ctx)
        _window_buttons_ready(ctx)
        _frame(ctx, 'before')
        _exercise_command(ctx, action, lambda _: _click_history_node(ctx, _show_command(ctx, action)),
                          external_focus=False, take=True)
        # The initial query is already known. Reopen only for the saved result
        # frame; resetting every browsing control adds unrelated native input.
        ctx.view('ui.show', {'view': 'history'})
        _frame(ctx, 'after')
    command.__name__ = 'command_' + action
    recipe(interaction, needs=('app-profile', 'events.clipboard') if action == 'clipboard'
           else ('app-profile', 'selector-desktop'), timeout=360, red=_spoiled)(command)
    return command


for _action in ('region', 'window', 'desktop', 'edit', 'record', 'clipboard'):
    _shell_command_recipe('shell.command-' + {'edit': 'capture-edit', 'record': 'record', 'clipboard': 'upload-clipboard'}.get(_action, 'capture-' + _action), _action)


def _action_matrix(ctx, dispatch):
    """Each action asked for from outside: the saved picture is what the screen showed, the saved text is what was copied, and a selector opens.
    A red run breaks each of the six: an older picture, another text, no selector."""
    ctx.fixture('app-profile')
    scene, source = ctx.fixture('selector-desktop'), ctx.fixture('events.clipboard')
    _open(ctx)
    _frame(ctx, 'before')
    # Capture results replace the native clipboard owner; exercise the owned
    # text source first, before any completed screenshot changes it.
    ctx.wait(lambda: ctx.clipboard_text() == source.text, 'synthetic text clipboard acquired')
    for action in ('clipboard', 'region', 'desktop', 'window', 'edit', 'record'):
        if action == 'desktop':
            # What is captured lies under put.gd's own window. The command doesn't need that one.
            _click_history_node(ctx, {'name': 'Close window', 'role': 'push button'})
            ctx.wait(lambda: not _main_windows(ctx), "put.gd's window is out of the way")
        if action in ('desktop', 'window'):
            scene.command('raise')
            scene.command('resume')
            if action == 'window':
                scene.command('small')      # or a picture of the whole screen would do for one of the window
            scene.command('freeze')         # so that the picture and a later look at the screen can be compared
            time.sleep(1)
            ctx.focus('historyFixture', raise_window=False)
        previous = {operation['id'] for operation in _recent(ctx)}
        dispatch(action)
        ctx.made, ctx.operation = None, _new_operation(ctx, previous, action)['id']
        try:
            if action in ('region', 'edit', 'record'):
                window = 'recsel' if action == 'record' else 'region'
                in_turn.look(ctx, lambda: (_spoiled(ctx), time.sleep(1)), lambda: _selector_opens(ctx, window, action), shows=SELECTOR, kept='selector-' + action)
                if not ctx.red:     # a red run has just taken the selector away
                    ctx.focus(window, raise_window=False)
                    ctx.keys('Esc')
                    ctx.expect(_settle(ctx, ctx.operation)['state'] == 'cancelled', 'real Escape cancels the new selector')
                continue
            state = _settle(ctx, ctx.operation)
            ctx.expect(state['state'] == 'completed' and len(state.get('items', [])) == 1, 'local command completed')
            item = state['items'][0]
            ctx.expect(item['uploadStatus'] == 'local_only' and item['local']['status'] == 'saved', 'the artifact is saved locally without publication')
            ctx.made = item['local']['path']
            if action == 'clipboard':
                in_turn.look(ctx, lambda: _spoiled(ctx), lambda: _as_copied(ctx, source.text), shows=AS_COPIED)
                continue
            width, height = _is_picture(ctx, ctx.made)
            screen = scene.screens[0][2:]
            ctx.expect((width >= screen[0] and height >= screen[1]) == (action == 'desktop'),
                       'the picture is ' + ('the whole screen' if action == 'desktop' else 'one window, not the whole screen'))
            in_turn.look(ctx, lambda: _spoiled(ctx), lambda: _as_shown(ctx, action), shows=AS_SHOWN, kept=AS_CAPTURED)
        finally:
            _end(ctx, ctx.operation)
    ctx.view('ui.show', {'view': 'history'})
    _frame(ctx, 'after')


AS_COPIED = 'the saved file has the text that was copied'


def _as_copied(ctx, text):
    # Only the file that this operation made is read.
    same = ctx.shell('python3 -c ' + shlex.quote('from pathlib import Path;assert Path(' + repr(ctx.made) + ').read_text() == ' + repr(text)))['returncode'] == 0
    in_turn.found(ctx, the_saved_file_has='the text that was copied' if same else 'another text')
    ctx.expect(same, AS_COPIED)


@recipe('cli.action-invoke', needs=('app-profile', 'selector-desktop', 'events.clipboard'), timeout=600, red=in_turn.red)
@in_turn.check
def cli_actions(ctx):
    _action_matrix(ctx, lambda action: _cli(ctx, 'action.invoke', json.dumps({'action': action})))
    in_turn.end(ctx)


@recipe('mcp.perform-action', needs=('app-profile', 'selector-desktop', 'events.clipboard'), timeout=600, red=in_turn.red)
@in_turn.check
def mcp_actions(ctx):
    _action_matrix(ctx, lambda action: _result(ctx.mcp('perform_action', {'action': action})))
    in_turn.end(ctx)


def _local_digest(ctx, path):
    import shlex
    code = ('from pathlib import Path;import hashlib,json;print(json.dumps({"sha256":'
            'hashlib.sha256(Path(' + repr(path) + ').read_bytes()).hexdigest()}))')
    result = ctx.shell('python3 -c ' + shlex.quote(code))
    ctx.expect(result['returncode'] == 0, 'retained synthetic source readable')
    return json.loads(result['stdout'])['sha256']


def _editor_gone(ctx):
    """Red run: the editor closes right after it opened."""
    ctx.call('editor.cancel', {'id': ctx.operation})


@recipe('history.edit-again', needs=('history-row',), timeout=240, red=_editor_gone)
def edit_again(ctx):
    row = _row(ctx)
    detail = _result(ctx.call('history.detail', {'id': row['id']}))
    path = detail['local']['path']
    before = _local_digest(ctx, path)
    _frame(ctx, 'before')
    previous = {o['id'] for o in _recent(ctx)}
    _click_history_node(ctx, {'name': 'Edit image…', 'role': 'push button'})
    operation = _new_operation(ctx, previous, 'edit')
    identity = ctx.operation = operation['id']
    try:
        ctx.break_here()
        def ready():
            reply = ctx.cli('editor.inspect', json.dumps({'id': identity}))
            value = json.loads(reply['stdout'])
            return _result(value) if value.get('ok') is not False else None
        state = ctx.wait(ready, 'new editor session ready')
        ctx.expect(state['phase'] == 'editing' and [state['width'], state['height']] == [640, 320],
                   'History Edit opens an independent editor on the retained fixture')
        ctx.frame('editor')
    finally:
        if not getattr(ctx, 'broken', False):
            ctx.call('editor.cancel', {'id': identity})
    ctx.expect(_local_digest(ctx, path) == before, 'editing and cancelling preserve immutable history source bytes')
    ctx.expect(_result(ctx.call('history.detail', {'id': row['id']}))['id'] == row['id'], 'original receipt survives Edit')
    _open(ctx)
    _frame(ctx, 'after')


@recipe('shell.edit-chooser-failure', needs=('file-dialog-portal', 'chooser-failure'), desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def edit_chooser_failure(ctx):
    """The desktop's dialog answers "Edit an image file…" with a file on a server: a line in the window says why it can't be. The cross closes the line, and Try again asks once more."""
    from .dialogs import _backend, _editor_ready, _failure_shown, _files
    from .shell_menus import EDIT, _pick
    _backend(ctx, 'portal')
    dialog, files = ctx.fixture('chooser-failure'), _files(ctx)
    ctx.view('ui.show', {'view': 'history'})
    elsewhere, shown = 'sftp://files.example/photo.png', lambda: _failure_shown(ctx, 'file')
    edits = lambda: [op['id'] for op in ctx.call('operation.recent')['operations'] if op['action'] == 'edit']
    before = edits()

    def choose():
        asked = len(dialog.asked())
        dialog.answers(elsewhere)
        _pick(ctx, EDIT, 'Edit an image file…')
        ctx.wait(lambda: len(dialog.asked()) > asked, 'the desktop was asked for a picture')

    def said():
        ctx.wait(shown, 'the window says that the chosen place is not a local file')
        ctx.expect(edits() == before, 'no editor was opened')

    def gone():
        ctx.wait(lambda: not shown(), 'the cross closes the line')

    def again():
        dialog.answers('file://' + quote(files['image']))
        ctx.click('retryEditImageChooser', window='history')

    def edited():
        try:
            ctx.wait(lambda: len(edits()) > len(before), 'Try again opens the editor with the picture chosen then')
            state = _editor_ready(ctx, next(one for one in edits() if one not in before))
            ctx.expect([state['width'], state['height']] == [32, 24] and not shown(), 'the editor has the picture chosen then, and the line is gone')
        finally:
            in_turn.found(ctx, editors_opened=len(edits()) - len(before), the_line='there' if shown() else 'gone')
    try:
        # Red: each is looked at before the step that brings it.
        in_turn.act(ctx, choose, said, shows='the window says that the chosen place is not a local file', kept=in_turn.SCREEN)
        in_turn.act(ctx, lambda: ctx.click('dismissEditImageChooserFailure', window='history'), gone, shows='the cross closes the line', kept=in_turn.SCREEN)
        choose()
        said()
        in_turn.act(ctx, again, edited, shows='Try again opens the editor with the picture chosen then')
        ctx.frame('after')
    finally:
        for one in edits():
            if one not in before:
                ctx.call('editor.cancel', {'id': one})
    in_turn.end(ctx)


# Explicit declarations, rather than optimistic click-and-review passes. These
# remain functional=blocked until the named setup/oracle exists. Each reason is
# independently included in the per-ID acceptance table generated from REGISTRY.
BLOCKED = {
    'cli.launcher-background': 'Private resident lifecycle exists; no isolated absent-tray fixture exposes the required 10-second Settings fallback after --background.',
}


def _declare_blocked(interaction, reason):
    def declaration(ctx):
        ctx.blocked(reason, issue=820)
    declaration.__name__ = 'blocked_' + interaction.replace('.', '_').replace('-', '_')
    recipe(interaction)(declaration)


for _interaction, _reason in BLOCKED.items():
    _declare_blocked(_interaction, _reason)
