"""Things people do every day: drag an item of History into another program, use the buttons under its filmstrip, and press the Error log's next steps."""
from __future__ import annotations

import contextlib
import glob
import json
import shlex

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import recipe
from . import error_log, history, in_turn, settings, settings_effects
from .albums import beside
from .breaks import python, write_clipboard
from .destinations_effects import _asked
from .history_copy_delete import _another_item, _copied, _delete
from .settings_input import click as live_click

LIST, STRIP, DESTINATIONS = 'History items and upload activity', 'Filmstrip view', 'Destinations'
DROP, DROP_TITLE = 'drop-target', 'putgd drop target'
# An ordinary GTK program that takes files. It knows nothing of put.gd: it opens what it was given and says what it read.
TARGET = '''import hashlib, json, os, sys
import gi
gi.require_version('Gtk', '3.0'); gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, Gio, GLib, Gtk
def say(**row): print(json.dumps(row), flush=True)
def dropped(_window, _context, _x, _y, data, _info, _time):
    files = []
    for uri in data.get_uris() or []:
        path = Gio.File.new_for_uri(uri).get_path()
        try:
            with open(path, 'rb') as file: read = file.read()
            files.append({'sha256': hashlib.sha256(read).hexdigest(), 'bytes': len(read)})
        except (OSError, TypeError) as error:
            files.append({'sha256': None, 'error': type(error).__name__})
    say(state='dropped', files=files)
GLib.set_prgname('putgd-drop-target')
window = Gtk.Window(title=TITLE)
window.set_decorated(False)
window.set_default_size(700, 500)
# Budgie tells nobody where a window is, so the driver looks for what it shows: lines that all differ, at the left where put.gd doesn't cover them.
lines = Gtk.Label(label='\\n'.join(hashlib.sha256(bytes([n])).hexdigest()[:20] for n in range(16)), valign=Gtk.Align.START, margin=8)
page = Gtk.Box()
page.pack_start(lines, False, False, 0)
page.pack_start(Gtk.Label(label='Drop files here'), True, True, 0)
window.add(page)
window.drag_dest_set(Gtk.DestDefaults.ALL, [Gtk.TargetEntry.new('text/uri-list', 0, 0)], Gdk.DragAction.COPY)
window.connect('drag-data-received', dropped)
window.connect('destroy', Gtk.main_quit)
if 'Hyprland' not in os.environ.get('XDG_CURRENT_DESKTOP', ''): window.maximize()    # there it gets a tile beside put.gd's window
window.show_all()
say(state='ready')
Gtk.main()
'''


def _drop_target(ctx):
    """Another program's window, behind put.gd's and larger. Gives what it received up to now, one list of files for each drop."""
    scope = ctx._fixture_manager.scope
    script, log = scope.root + '/drop_target.py', scope.root + '/drop-target.log'
    scope.write(script, TARGET.replace('TITLE', repr(DROP_TITLE)).encode())
    # labwc names a window's program but not its process: the driver compares this variable, as for the proof windows.
    scope.launch(['python3', script], name='drop-target', environment={'GTK_USE_PORTAL': '0', 'MOZ_APP_REMOTINGNAME': 'putgd-drop-target'})
    ctx.profile['windows'] = {**ctx.profile.get('windows', {}), DROP: {'title': '^' + DROP_TITLE + '$'}}

    def drops():
        rows = []
        for line in ctx.shell('cat ' + shlex.quote(log))['stdout'].splitlines():
            try:
                rows.append(json.loads(line))
            except ValueError:      # a warning of GTK's
                continue
        return [row['files'] for row in rows if row.get('state') == 'dropped']
    history._wait_window(ctx, DROP)
    return drops


def _shown_item(ctx, view, name):
    """The middle of the item NAME in the list or the filmstrip, for the pointer, and the monitor it is on."""
    box = ctx.geometry('history')
    ours = {'owned': True, 'visible': True, 'showing': True, 'pid': box['pid']}

    def one():
        # The button that shows the filmstrip has the filmstrip's name too, and is much smaller.
        views = [node['rect'] for node in ctx.accessible({**ours, 'name': view}) if node.get('rect') and node['rect'][2] > 200]
        if len(views) != 1:
            return None
        x, y, width, height = views[0]
        # Mint's Qt also lists the items of the views that aren't shown, and those stick out of this one.
        items = [node for node in ctx.accessible({**ours, 'role': 'list item', 'name': '*' + glob.escape(name) + '*', 'within': views[0]})
                 if (at := node.get('rect')) and at[0] >= x and at[1] >= y and at[0] + at[2] <= x + width and at[1] + at[3] <= y + height]
        return items[0] if len(items) == 1 else None
    node = ctx.wait(one, 'the item is shown once in the ' + ('list' if view == LIST else 'filmstrip'))
    return history._node_point(ctx, box, node), box.get('head', 0)


@recipe('history.drag-out', needs=('history-row',), timeout=480, red=in_turn.red)
@in_turn.check
def drag_out(ctx):
    """An item dragged out of History's list, and one out of its filmstrip, onto another program: that program gets the saved file, byte for byte."""
    row = ctx.fixture('history-row').row
    detail = lambda identity: history._result(ctx.call('history.detail', {'id': identity}))
    first = detail(row['id'])
    second = detail(_another_item(ctx, first['local']['path']))
    digest = lambda item: (ctx.shell('sha256sum < ' + shlex.quote(item['local']['path']))['stdout'].split() or ['gone'])[0]
    files = {digest(item): item for item in (first, second)}
    ctx.expect(len(files) == 2 and first['name'] != second['name'], 'History has two items with different names and files')
    wanted, other = files
    drops = _drop_target(ctx)
    history._open(ctx)
    take = [wanted]

    def carry(view):
        ctx.focus('history', raise_window=True)
        start, head = _shown_item(ctx, view, files[take[0]]['name'])
        target, box = ctx.geometry(DROP), ctx.geometry('history')
        free = beside(target, box)
        if not free:
            ctx.blocked("put.gd's window covers the whole other window")
        scale = 1 if ctx.profile['session'] == 'x11' else target.get('scale', 1)
        end = tuple(round((value - target.get(origin, 0)) * scale) for value, origin in zip(free, ('screen_x', 'screen_y')))
        ctx.drag(start, end, steps=40, head=head, leaves=True, held=lambda: in_turn.picture(ctx, 'just-before-the-drop', seen.screen(ctx)))

    for view, where in ((LIST, 'list'), (STRIP, 'filmstrip')):
        ctx.focus('history', raise_window=True)     # Plasma brings the program that took the file to the front
        if view == STRIP:
            history._click_history_node(ctx, {'name': STRIP})
            ctx.wait(lambda: history._state(ctx)['view'] == 'filmstrip', 'History shows the filmstrip')
        shows = 'the file dragged out of the %s is in the other program, byte for byte, and nothing else' % where

        def received():
            before = len(drops())
            carry(view)
            got = lambda: [file['sha256'] for drop in drops()[before:] for file in drop]
            try:
                ctx.wait(lambda: got() == [wanted], shows)
            finally:
                in_turn.found(ctx, dragged_out_of_the=where, the_other_program_received=[
                    {wanted: 'the right file', other: 'the other item'}.get(one, 'something else') for one in got()])
        # Red: the hand takes the other item.
        in_turn.look(ctx, lambda: take.__setitem__(0, other), received, lambda: take.__setitem__(0, wanted), shows=shows)
        ctx.frame('dropped-from-the-' + where)
        ctx.expect(digest(files[wanted]) == wanted, "put.gd's own copy is still there, unchanged")
    in_turn.end(ctx)


# --- The buttons under the filmstrip

LARGER = '1.4'      # at the usual text size the details fit beside the filmstrip, and these buttons aren't there


def _button(ctx, name, window='history'):
    """Press this button of this window. One that the window doesn't show, or shows disabled, is a failure of put.gd's."""
    query = {'name': name, 'role': 'push button', 'window': glob.escape(ctx.geometry(window)['name'])}   # one behind it may have the same button
    buttons = lambda: ctx.accessible({**query, 'owned': True, 'visible': True, 'showing': True, 'enabled': True, 'pid': ctx.geometry(window)['pid']})
    ctx.wait(lambda: len(buttons()) == 1, 'there is one button to press: ' + name)
    history._click_window_node(ctx, window, query)


@contextlib.contextmanager
def _narrow(ctx):
    """put.gd's window so narrow that the details don't fit beside the items."""
    from .shell_menus import _as_wide_as, _tiled
    box = ctx.geometry('history')
    if _tiled(ctx):
        _as_wide_as(ctx, 1060)
    else:
        edge = history._resize_point(ctx, box)
        ctx.drag(edge, (edge[0] - 600, edge[1] - 500))
    ctx.wait(lambda: history._state(ctx)['layout'] == 'compact', "the details don't fit beside the items any more")
    try:
        yield
    finally:
        if _tiled(ctx):
            _as_wide_as(ctx, box['width'])
        else:
            ctx.drag(history._resize_point(ctx, ctx.geometry('history')), edge)


@recipe('history.filmstrip-action', 'history.filmstrip-details', needs=('diagnostics-upload',), timeout=600, red=in_turn.red)
@in_turn.check
def filmstrip_buttons(ctx):
    """Under the filmstrip of a narrow window: Copy link gives the link of the chosen item, Details shows its details, and on a failed upload the first button uploads it."""
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    settings.patch(ctx, {'preferences': {'unlockCredentialsAtStartup': True}})   # put.gd starts again below, and uploads after that
    ctx._fixture_manager.scope.restart({'PUTGD_TEXT_SCALE': LARGER})
    server, detail = ctx.fixture('loopback-s3'), lambda identity: history._result(ctx.call('history.detail', {'id': identity}))
    upload = lambda state='completed', **file: detail(settings_effects._upload(ctx, settings_effects._files(ctx, 'strip', **file), state=state)['items'][0]['artifact']['id'])
    items = {'the chosen item': upload(harbour__png=1), 'the other item': upload(meadow__png=2)}
    server.control(failWrites=True)
    items['the failed one'] = upload(None, lantern__png=3)
    server.control()
    ctx.expect([item['uploadStatus'] for item in items.values()] == ['uploaded', 'uploaded', 'failed'], 'two files are uploaded and one was refused')
    links = {items[name]['receipt']['directUrl']: name for name in ('the chosen item', 'the other item')}
    history._open(ctx)
    take = ['the chosen item']
    breaks, repair = lambda: take.__setitem__(0, 'the other item'), lambda: take.__setitem__(0, 'the chosen item')

    def choose(name):
        ctx.focus('history', raise_window=False)
        point, head = _shown_item(ctx, STRIP, items[name]['name'])
        ctx.click_at(*point, head=head)
        ctx.wait(lambda: history._state(ctx)['selectedIds'] == [items[name]['id']], 'the click chooses the item')
    with _narrow(ctx):
        history._click_history_node(ctx, {'name': STRIP})
        ctx.wait(lambda: history._state(ctx)['view'] == 'filmstrip', 'History shows the filmstrip')
        copies = 'Copy link under the filmstrip puts the link of the chosen item on the clipboard'

        def copied():
            choose(take[0])
            write_clipboard(ctx, 'text from before')
            _button(ctx, 'Copy link')
            try:
                ctx.wait(lambda: links.get(ctx.clipboard_text()) == 'the chosen item', copies)
            finally:
                in_turn.found(ctx, pressed='Copy link', on_the_clipboard='the link of ' + links.get(ctx.clipboard_text(), 'nothing'))
        in_turn.look(ctx, breaks, copied, repair, shows=copies, names=['history.filmstrip-action'])
        ctx.frame('link-copied', window='history')
        tells = 'Details under the filmstrip shows the details of the chosen item and of no other'

        def shown():
            choose(take[0])
            _button(ctx, 'Details')
            ctx.wait(lambda: history._state(ctx)['detailsOpen'], 'the details open')
            # The filmstrip is gone now, so a name that can be read is one in the details.
            named = lambda: [name for name, item in items.items() if history._nodes(ctx, name='*' + glob.escape(item['name']) + '*')]
            try:
                ctx.wait(lambda: named() == ['the chosen item'], tells)
            finally:
                in_turn.found(ctx, pressed='Details', the_details_name=named())
                ctx.frame('details-of-' + take[0].replace(' ', '-'), window='history')
                _button(ctx, 'Back to *')
                ctx.wait(lambda: not history._state(ctx)['detailsOpen'], 'the way back closes the details')
        in_turn.look(ctx, breaks, shown, repair, shows=tells, names=['history.filmstrip-details'])
        failed, retries = items['the failed one'], 'Retry upload under the filmstrip uploads the failed file'

        def uploaded():
            now = lambda: detail(failed['id'])
            try:
                ctx.wait(lambda: now()['uploadStatus'] == 'uploaded', retries, timeout=30)
                ctx.expect(history._object(ctx, now()) == 'same', 'the server has the same file')
            finally:
                in_turn.found(ctx, pressed='Retry upload', the_failed_upload_is_now=now()['uploadStatus'])
        choose('the failed one')
        ctx.frame('failed-one', window='history')
        in_turn.act(ctx, lambda: _button(ctx, 'Retry upload'), uploaded,
                    shows=retries, names=['history.filmstrip-action'])
    in_turn.end(ctx)


# --- The Error log's next steps

def _entry(ctx, kind, name=None, of=1):
    """Choose the one entry of this kind, or the one of the file NAME, in the open Error log. Of several (OF) the newest, which is the first."""
    def one():
        rows = [row for row in error_log._rows(ctx) if kind in (words := [cell['name'] for cell in row]) and (name is None or name in words)]
        return rows[0] if len(rows) == of else None
    spot = ctx.wait(one, 'the Error log lists the failure once: ' + kind)[0]['bounds']
    ctx.click_at(spot['x'] + spot['width'] // 2, spot['y'] + spot['height'] // 2)


def _press(ctx, step, label, opens=None):
    """Press a next step of the chosen entry. OPENS is the window it opens, if any."""
    ctx.wait(lambda: len(error_log._nodes(ctx, name=label, role='push button', enabled=True)) == 1, 'the entry offers ' + label)
    ctx.frame('offers-' + step.replace('_', '-'), window='settings')
    options = ctx.profile.get('settings', {})
    if options.get('live_controls'):    # Mint's Qt keeps the names of the controls to itself, so there it is found by what it says
        ctx.profile['settings'] = {**options, 'live_controls': {**options['live_controls'], 'errorLogStep_' + step: {'name': label, 'role': 'push button'}}}
    try:
        live_click(ctx, 'errorLogStep_' + step, after_window=opens)
    finally:
        if options:
            ctx.profile['settings'] = options


def _chosen(ctx, page, view, items):
    """Which of ITEMS, words by name, are chosen in the list VIEW of this page, or that another page is open."""
    if not history._selected_page(ctx, page):
        return ['another page is open']
    lists = [node['rect'] for node in history._nodes(ctx, name=view) if node.get('rect')]
    rows = [node.get('name') or '' for rect in lists for node in history._nodes(ctx, role='list item', states={'selected': True}, within=rect)]
    return sorted({said for name, said in items.items() for row in rows if name in row})


def _settled(ctx, kind):
    ctx.wait(lambda: any(word.startswith('Resolved') for word in error_log._words([error_log._row(ctx, kind)])[0]), 'the entry says Resolved', timeout=30)
    ctx.frame('resolved', window='settings')


@recipe('errors.retry-deletion', needs=('history_delete',), destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def retry_deletion(ctx):
    """The server refused to delete a file. Retry deletion in the entry of the Error log deletes it."""
    row, server = history._row(ctx, 'history_delete'), ctx.fixture('loopback-s3')
    before = history._result(ctx.call('history.detail', {'id': row['id']}))
    server.control(failDeletes=True)
    _delete(ctx)
    ctx.wait(lambda: history._result(ctx.call('history.detail', {'id': row['id']}))['remoteStatus'] in ('failed', 'unknown'), 'the deletion failed', timeout=60)
    server.control()
    on_server, shows = lambda: history._object(ctx, before), 'after Retry deletion the server has no such file'
    ctx.expect(on_server() == 'same', 'the server still has the file')
    error_log._open(ctx)
    _entry(ctx, 'Deletion')

    def gone():
        try:
            ctx.wait(lambda: on_server() == 'gone', shows, timeout=20)
        finally:
            in_turn.found(ctx, the_file_on_the_server=on_server())
    in_turn.act(ctx, lambda: _press(ctx, 'retry', 'Retry deletion'), gone, shows=shows)
    _settled(ctx, 'Deletion')
    in_turn.end(ctx)


@recipe('errors.test-again', needs=('loopback-s3',), destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def test_again(ctx):
    """A connection test failed because the server took no file. Test connection again in its entry tests anew: the server gets a file, gives it out and removes it."""
    ctx.server = server = ctx.fixture('loopback-s3')
    server.control(failWrites=True)
    job = settings.call(ctx, 'setup.testDestination', {'profileId': server.profile_id, 'expectedRevision': settings.get(ctx)['metadata']['observedRevision']})['setupId']
    ended = ctx.wait(lambda: (state if (state := ctx.call('setup.inspect', {'id': job})['state']) != 'running' else None), 'the test ends', timeout=60)
    ctx.expect(ended == 'failed', 'the connection test failed')
    server.control()
    error_log._open(ctx)
    _entry(ctx, 'Destination test')
    before, shows = len(_asked(ctx)), 'after Test connection again the server got a file, gave it out by its link and removed it'

    def steps():
        events = [event for event in _asked(ctx)[before:] if event['method'] not in ('GET', 'HEAD') or not event['signed']]
        sent = next((event['object'] for event in events if event['method'] == 'PUT'), None)
        return [event['method'] for event in events if sent and event['object'] == sent]

    def tested():
        def in_order():
            asked = iter(steps())
            return all(any(method in wanted for method in asked) for wanted in (('PUT',), ('GET', 'HEAD'), ('DELETE',)))
        try:
            ctx.wait(in_order, shows, timeout=20)
        finally:
            in_turn.found(ctx, the_server_was_asked_for_the_test_file=steps())
    in_turn.act(ctx, lambda: _press(ctx, 'retry', 'Test connection again'), tested, shows=shows)
    _settled(ctx, 'Destination test')
    in_turn.end(ctx)


@recipe('errors.copy-again', needs=('history-row',), timeout=420, red=in_turn.red)
@in_turn.check
def copy_again(ctx):
    """A picture couldn't be copied because its file held something else. With the file as it was, Copy again puts the picture on the clipboard."""
    row = ctx.fixture('history-row').row
    path = history._result(ctx.call('history.detail', {'id': row['id']}))['local']['path']
    # put.gd copies from its own store as long as the picture is there, and from the saved file after that.
    scope = ctx._fixture_manager.scope
    kept = scope.root + '/kept.png'
    spoil = python(ctx, """import os, shutil
root, path, kept = sys.argv[1:]
with open(path, 'rb') as file: right = file.read()
same = {path}
for folder, _, names in os.walk(root):
    for name in names:
        file = os.path.join(folder, name)
        try:
            if os.path.isfile(file) and not os.path.islink(file) and os.path.getsize(file) == len(right):
                with open(file, 'rb') as one:
                    if one.read() == right: same.add(file)
        except OSError: continue       # gone meanwhile
shutil.copyfile(path, kept)
for file in same:
    os.chmod(file, 0o600)
    with open(file, 'wb') as one: one.write(b'not this picture')
print(json.dumps(sorted(same)))
""", ctx.target.root, path, kept)
    if spoil['returncode']:
        ctx.blocked('the saved file could not be spoiled: ' + spoil['stderr'].strip().split('\n')[-1][:200])
    spoiled = json.loads(spoil['stdout'])
    ctx.call('operation.copy', {'id': row['operationId']})
    ctx.wait(lambda: ctx.call('operation.inspect', {'id': row['operationId']}).get('copyStatus') == 'failed', 'the copy failed', timeout=30)
    if python(ctx, 'import shutil\nfor file in sys.argv[2:]: shutil.copyfile(sys.argv[1], file)', kept, *spoiled)['returncode']:
        ctx.blocked('the saved file could not be put back')
    write_clipboard(ctx, 'text from before')
    error_log._open(ctx)
    _entry(ctx, 'Copy')
    shows = 'after Copy again the clipboard holds the same pixels as the saved picture'

    def copied():
        try:
            ctx.wait(lambda: _copied(ctx, path) == 'same', shows)
        finally:
            in_turn.found(ctx, picture_on_the_clipboard=_copied(ctx, path))
    in_turn.act(ctx, lambda: _press(ctx, 'retry', 'Copy again'), copied, shows=shows)
    _settled(ctx, 'Copy')
    in_turn.end(ctx)


@recipe('errors.show-in-history', needs=('history_retry_upload', 'upload-failed'), destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def show_in_history(ctx):
    """Two uploads failed. Show in History in the entry of one opens History with that item chosen."""
    items = {'the chosen one': ctx.fixture('history_retry_upload'), 'the other one': ctx.fixture('upload-failed')}
    ctx.expect(items['the chosen one']['name'] != items['the other one']['name'], 'the two files have different names')
    take, shows = ['the chosen one'], 'Show in History opens History with the item of this entry chosen, and no other'

    def opened():
        error_log._open(ctx)
        _entry(ctx, 'Upload', items[take[0]]['name'])
        _press(ctx, 'show_in_history', 'Show in History')
        history._wait_window(ctx, 'history')
        chosen = lambda: _chosen(ctx, 'History', LIST, {item['name']: name for name, item in items.items()})
        try:
            ctx.wait(lambda: chosen() == ['the chosen one'], shows)
        finally:
            in_turn.found(ctx, chosen_in_History=chosen())
    in_turn.look(ctx, lambda: take.__setitem__(0, 'the other one'), opened, lambda: take.__setitem__(0, 'the chosen one'), shows=shows)
    ctx.frame('shown', window='history')
    in_turn.end(ctx)


@recipe('errors.retry-local-copy', needs=('history_retry_local',), destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def retry_local_copy(ctx):
    """A local copy couldn't be saved. With the folder in order again, Retry local copy in its entry saves the file."""
    row = ctx.fixture('history_retry_local')
    detail = lambda: history._result(ctx.call('history.detail', {'id': row['id']}))
    wanted, shows = detail()['sha256'], 'after Retry local copy the file is in the folder, byte for byte'
    ctx.expect(detail()['local']['status'] != 'saved', 'there is no local copy yet')
    folder = settings.get(ctx)['document']['archive']['root']
    error_log._open(ctx)
    _entry(ctx, 'Local copy')
    # The folder itself is asked, not put.gd.
    held = lambda: ctx.shell('find ' + shlex.quote(folder) + ' -type f -exec sha256sum {} +')['stdout'].split()[::2]

    def saved():
        try:
            ctx.wait(lambda: held() == [wanted], shows, timeout=20)
        finally:
            in_turn.found(ctx, files_in_the_folder=len(held()), this_file_is_there=wanted in held())
    in_turn.act(ctx, lambda: _press(ctx, 'retry', 'Retry local copy'), saved, shows=shows)
    _settled(ctx, 'Local copy')
    in_turn.end(ctx)


PACKAGE = '''import hashlib, json, sys, zipfile
from pathlib import Path
files, right = sorted(Path(sys.argv[1]).rglob('putgd-diagnostics-*.zip')), 0
for file in files:
    with zipfile.ZipFile(file) as package:
        manifest = json.loads(package.read('manifest.json'))
        whole = all(hashlib.sha256(package.read(one['path'])).hexdigest() == one['sha256'] for one in manifest['files'])
        right += whole and manifest['operations'] == 1 and manifest['scope']['operationId'] == sys.argv[2]
print(json.dumps([len(files), right]))
'''


@recipe('errors.save-diagnostics', needs=('history_retry_upload', 'app-profile'), destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def save_diagnostics(ctx):
    """Save diagnostics in the entry of a failed upload writes a package about this upload, and every file in it is whole."""
    row, folder = ctx.fixture('history_retry_upload'), ctx.fixture('app-profile').output_dir
    error_log._open(ctx)
    _entry(ctx, 'Upload')
    shows = 'after Save diagnostics there is one package, about this upload, and every file in it is whole'

    def packages():
        reply = python(ctx, PACKAGE, folder, row['operation_id'])
        return json.loads(reply['stdout']) if reply['returncode'] == 0 else ['one that is not whole', 0]     # it is still being written

    def saved():
        try:
            ctx.wait(lambda: packages() == [1, 1], shows, timeout=30)
        finally:
            in_turn.found(ctx, packages_and_how_many_are_about_this_upload=packages())
    in_turn.act(ctx, lambda: _press(ctx, 'save_diagnostics', 'Save diagnostics for this error'), saved, shows=shows)
    ctx.frame('saved', window='settings')
    in_turn.end(ctx)


@recipe('errors.open-destination', needs=('history_retry_upload',), destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def open_destination(ctx):
    """Open destination settings in the entry of a failed upload opens Destinations with that destination chosen, and not the other one."""
    ctx.fixture('history_retry_upload')
    profile = ctx.fixture('loopback-s3').profile
    other = {**json.loads(json.dumps(profile)), 'id': 'surface-another', 'label': 'Another destination'}
    settings.patch(ctx, {'profiles': [other, profile]})
    error_log._open(ctx)
    _entry(ctx, 'Upload')
    shows = 'Destinations is open with the destination of the failed upload chosen'

    chosen = lambda: _chosen(ctx, 'Destinations', DESTINATIONS, {profile['label']: 'the one of the upload', other['label']: 'the other one'})

    def opened():
        try:
            ctx.wait(lambda: chosen() == ['the one of the upload'], shows)
        finally:
            in_turn.found(ctx, chosen_in_Destinations=chosen())
    in_turn.act(ctx, lambda: _press(ctx, 'open_destination', 'Open destination settings'), opened, shows=shows, kept=in_turn.SCREEN)
    in_turn.end(ctx)


@recipe('errors.remove-from-history', needs=('history_delete',), destinations=('local',), timeout=480, red=in_turn.red)
@in_turn.check
def remove_from_history(ctx):
    """A deletion failed because the saved login wasn't loaded, and then the destination was removed. Remove from History only takes the item out of History, and the file stays on the server."""
    scope = ctx._fixture_manager.scope
    ctx.fixture('history_delete')
    scope.restart({})       # the login is gone from memory, so put.gd sends the server nothing: after a deletion it sent, it keeps the item
    row = history._row(ctx, 'history_delete')
    detail = lambda: history._result(ctx.call('history.detail', {'id': row['id']}))
    failures = lambda: [entry for entry in error_log._entries(ctx).values() if entry['kind'] == 'deletion']
    before = detail()
    _delete(ctx)
    ctx.wait(failures, 'the deletion failed', timeout=60)
    ctx.expect(history._object(ctx, before) == 'same', 'the server still has the file')
    local = {'destination': 'local', 'profileId': None, 'publicationMode': 'default'}
    settings.patch(ctx, {'profiles': [], 'actions': {'edit': local}, 'captureDefaults': local})
    ctx.cli('delete.retry', json.dumps({'id': detail()['deleteOperationId']}))     # refused at once or a moment later, the log has it
    ctx.wait(lambda: any(entry['code'] == 'destination_removed' for entry in failures()), 'the log says that the destination was removed', timeout=20)
    error_log._open(ctx)
    _entry(ctx, 'Deletion', of=len(failures()))
    listed = lambda: [item['id'] for item in history._result(ctx.call('history.list', {'limit': 50}))['records']]
    shows = 'the item is gone from History, and the file is still on the server'

    def removed():
        state = lambda: (row['id'] in listed(), history._object(ctx, before))
        try:
            ctx.wait(lambda: state() == (False, 'same'), shows, timeout=20)
        finally:
            in_turn.found(ctx, History_lists_it=state()[0], the_file_on_the_server=state()[1])

    question = 'destination-removed'
    ctx.profile['windows'] = {**ctx.profile.get('windows', {}), question: {'title': '^Destination removed \u2014 put\\.gd$'}}

    def remove():
        _press(ctx, 'remove_from_history', 'Remove from History only', opens=question)
        opened = lambda: ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'role': 'dialog', 'name': 'Destination removed*'})
        ctx.wait(opened, 'the question opens')
        history._wait_window(ctx, question)
        ctx.frame('question', window=question)
        _button(ctx, 'Remove from History only*', question)
    in_turn.act(ctx, remove, removed, shows=shows)
    ctx.frame('removed', window='settings')
    in_turn.end(ctx)
