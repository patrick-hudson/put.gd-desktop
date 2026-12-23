"""History copies a picture and deletes an upload: the release check, and Copy image by itself."""
from __future__ import annotations

import json
import re
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import history, in_turn, settings
from .breaks import other_clipboard, python, write_clipboard

SAME_PICTURE = '''import io, subprocess, sys
from PIL import Image, UnidentifiedImageError
reader = {'wayland': ['wl-paste', '--type', 'image/png'], 'x11': ['xclip', '-selection', 'clipboard', '-o', '-t', 'image/png']}[sys.argv[2]]
reply = subprocess.run(reader, capture_output=True, timeout=10)
if reply.returncode or not reply.stdout:
    raise SystemExit(print('no picture'))
try:
    copied = Image.open(io.BytesIO(reply.stdout)).convert('RGBA')
except UnidentifiedImageError:
    raise SystemExit(print('no picture'))   # xclip on Mint hands out the text it holds, whatever it is asked for
saved = Image.open(sys.argv[1]).convert('RGBA')
print('same' if copied.size == saved.size and copied.tobytes() == saved.tobytes() else 'different')
'''


def _copied(ctx, path):
    """What the desktop clipboard holds compared with a saved picture: 'same', 'different' or 'no picture'."""
    reply = ctx.shell('python3 - ' + shlex.quote(path) + ' ' + ctx.profile['session'] + " <<'PICTURE'\n" + SAME_PICTURE + 'PICTURE', timeout=20)
    if reply['returncode']:
        ctx.blocked('the desktop clipboard could not be compared with the saved picture')
    return reply['stdout'].strip()


def _copy_image(ctx, detail):
    write_clipboard(ctx, 'text from before')
    ctx.expect(_copied(ctx, detail['local']['path']) == 'no picture', 'no picture is on the clipboard yet')
    ctx.click('historyInspectorMore', window='history')
    history._wait_menu(ctx, 'Copy image')
    ctx.click('text:Copy image', window='historyInspectorMenu')
    ctx.wait(lambda: _copied(ctx, detail['local']['path']) == 'same', 'the clipboard holds the same pixels as the saved picture')


@recipe('history.inspector-more', needs=('history-row',), timeout=180, red=other_clipboard)
def copy_image(ctx):
    row = history._row(ctx)
    detail = history._result(ctx.call('history.detail', {'id': row['id']}))
    _copy_image(ctx, detail)
    ctx.break_here()
    ctx.expect(_copied(ctx, detail['local']['path']) == 'same', 'the picture stays on the clipboard')
    ctx.frame('copied', window='history')


def _delete(ctx, answer='Delete * file*'):
    """Delete from destination…, answered."""
    ctx.focus('history', raise_window=False)   # an earlier question may have been the window in use
    history._scroll_details_to_end(ctx, history.DELETE_BUTTON, (history.DELETE_BUTTON, history.RECEIPT_TOGGLE, history.PREVIEW))
    ctx.click('text:Delete from destination…', window='history')
    history._wait_window(ctx, 'historyConfirmAction')
    ctx.frame('question', window='historyConfirmAction')
    history._confirm_button(ctx, 'historyConfirmAction', answer)


def _opposite(ctx, path):
    """For a red run: a picture of the same size as this one, in the opposite colours."""
    other = ctx._fixture_manager.scope.root + '/other.png'
    ctx.expect(ctx.shell("python3 -c 'from PIL import Image; import sys; a = Image.open(sys.argv[1]).convert(\"RGB\"); a.point(lambda v: 255 - v).save(sys.argv[2])' "
                         + shlex.quote(path) + ' ' + shlex.quote(other))['returncode'] == 0, 'a picture in the opposite colours is made')
    return other


def _another_item(ctx, path):
    """For a red run: put.gd has a second item, whose picture has the opposite colours of this one. Its ID."""
    from ..fixtures.uploads import TERMINAL, track
    operation = history._result(ctx.call('editor.open', {'source': 'file', 'path': _opposite(ctx, path)}))['operationId']
    track(ctx._fixture_manager.scope, 'editor.cancel', operation)
    ctx.wait(lambda: ctx.call('editor.inspect', {'id': operation}), 'the editor has the other picture', timeout=30)
    ctx.call('editor.submit', {'id': operation})
    ctx.wait(lambda: history._result(ctx.call('operation.inspect', {'id': operation}))['state'] in TERMINAL, 'the other picture is saved', timeout=60)
    return next(record['id'] for record in history._result(ctx.call('history.list', {'limit': 100}))['records'] if record.get('operationId') == operation)


def _shows_another(ctx, identity):
    """Red: History shows this item instead of the one it should."""
    history._open(ctx)
    ctx.view('ui.history', {'action': 'select', 'ids': [identity]})
    ctx.wait(lambda: history._state(ctx)['selectedIds'] == [identity] and history._state(ctx)['canExpandPreview'], 'History shows the other item')


def _shown_picture(ctx, path, what='History draws the uploaded picture itself', window='history', query=None, ready='canExpandPreview'):
    """History draws this picture: the drawn preview, or QUERY in WINDOW, has the colours of the file at 32 places."""
    reply = ctx.shell('python3 - ' + shlex.quote(path) + """ <<'POINTS'
import json, sys
from PIL import Image
im = Image.open(sys.argv[1]).convert('RGB')
print(json.dumps([im.size, [im.getpixel((int((c + .5) / 8 * im.width), int((r + .5) / 4 * im.height))) for r in range(4) for c in range(8)]]))
POINTS""")
    if reply['returncode']:
        ctx.blocked('the saved picture could not be read')
    size, wanted = json.loads(reply['stdout'])

    def drawn():
        if not history._state(ctx)[ready]:
            return False
        box, node, _ = history._window_node(ctx, window, query or history.PREVIEW)
        scale = box.get('scale', 1)
        x, y, w, h = ((node['rect'][0] - box.get('screen_x', 0)) * scale, (node['rect'][1] - box.get('screen_y', 0)) * scale,
                      node['rect'][2] * scale, node['rect'][3] * scale)
        fit = min(w / size[0], h / size[1])
        left, top = x + (w - size[0] * fit) / 2, y + (h - size[1] * fit) / 2
        screen = ctx.target.capture_image(box.get('head', 0)).convert('RGB')
        seen = [screen.getpixel((round(left + (c + .5) / 8 * size[0] * fit), round(top + (r + .5) / 4 * size[1] * fit)))
                for r in range(4) for c in range(8)]
        return all(abs(a - b) <= 24 for one, other in zip(seen, wanted) for a, b in zip(one, other))
    ctx.wait(drawn, what, timeout=20)


def _technical_details(ctx):
    """The technical details of the question are on the clipboard."""
    ctx.click('text:Show the full deletion preparation', window='historyConfirmAction')
    title = 'Deletion technical details — put.gd'
    history._wait_window(ctx, title)
    ctx.click('text:Copy technical details', window=title)
    ctx.frame('technical-details', window=title)
    copied = ctx.wait(lambda: (t if (t := settings.clipboard_text(ctx)).lstrip().startswith('{') else None), 'the technical details are copied')
    ctx.click('text:Close window', window=title)
    # Asked of the window manager on X11: Mint's Qt goes on telling screen readers that the closed window is showing.
    ctx.wait(lambda: not settings.visible(ctx, '^' + title + '$'), 'the technical details close')
    return copied


def _put(ctx, detail, data=None):
    """Red: the server holds DATA for this upload, or without it the saved file again."""
    reply = python(ctx, """
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import Request, urlopen
url, path, data = sys.argv[1:]
assert urlsplit(url).hostname == '127.0.0.1'
try:   # its metadata stays, or put.gd rightly refuses to delete what it didn't upload
    with urlopen(Request(url, method='HEAD'), timeout=10) as there:
        kept = {name: value for name, value in there.headers.items() if name.lower().startswith('x-amz-') or name.lower() == 'content-type'}
except HTTPError:
    kept = {}
urlopen(Request(url, data=data.encode() or open(path, 'rb').read(), headers=kept, method='PUT'), timeout=10).close()
""", detail['receipt']['directUrl'], detail['local']['path'], data or '')
    ctx.expect(reply['returncode'] == 0, 'the server holds other bytes' if data else 'the server holds the file again')


# Red: Copy image and Delete are looked at before they are used, as if they did nothing; Cancel is broken as if it had not kept the file.
@recipe('history.delete-remote', needs=('history_delete',), destinations=('local',),
        checks=('history.copy-delete',), timeout=540, red=in_turn.red)
@in_turn.check
def copy_and_delete(ctx):
    """An uploaded picture shows in History, Copy image gives its pixels, and Delete removes the uploaded file, but only when confirmed."""
    row, copying = history._row(ctx, 'history_delete'), ['history.copy-delete']
    deleting = ['history.delete-remote', *copying]
    detail = lambda: history._result(ctx.call('history.detail', {'id': row['id']}))
    before = detail()
    on_server = lambda: history._object(ctx, before)
    ctx.expect(before['uploadStatus'] == 'uploaded' and on_server() == 'same', 'the server holds the uploaded picture')
    # Both are compared with the saved picture: 'same', 'different', or not there.
    told = lambda after: in_turn.found(ctx, after=after, picture_on_the_clipboard=_copied(ctx, before['local']['path']), file_on_the_server=on_server())
    saved_copy = lambda: ctx.shell('sha256sum < ' + shlex.quote(before['local']['path']))['stdout']     # the file itself, not put.gd's word
    whole_copy = saved_copy()
    # Red: History shows another upload.
    in_turn.look(ctx, lambda: _shows_another(ctx, _another_item(ctx, before['local']['path'])), lambda: _shown_picture(ctx, before['local']['path']),
                 lambda: history._row(ctx, 'history_delete'),
                 shows='History draws the uploaded picture itself', names=copying, kept=in_turn.SCREEN)
    ctx.frame('preview', window='history')
    ctx.expect(_copied(ctx, before['local']['path']) != 'same', 'the picture is not on the clipboard yet')
    in_turn.act(ctx, lambda: _copy_image(ctx, before),
                lambda: told('Copy image') or ctx.wait(lambda: _copied(ctx, before['local']['path']) == 'same', 'after Copy image the clipboard holds the same pixels'),
                shows='after Copy image the clipboard holds the same pixels', names=copying)
    history._scroll_details_to_end(ctx, history.DELETE_BUTTON, (history.DELETE_BUTTON, history.RECEIPT_TOGGLE, history.PREVIEW))
    ctx.click('text:Delete from destination…', window='history')
    history._wait_window(ctx, 'historyConfirmAction')
    details = _technical_details(ctx)

    def names_it():
        named = [target['historyId'] for target in json.loads(settings.clipboard_text(ctx))['targets']]
        in_turn.found(ctx, uploads_in_the_technical_details=len(named), this_one_is_among_them=row['id'] in named)
        ctx.expect(named == [row['id']], 'the technical details name this upload and no other')

    def one_more():
        more = json.loads(details)
        write_clipboard(ctx, json.dumps({**more, 'targets': [*more['targets'], {**more['targets'][0], 'historyId': 'another upload'}]}))
    # Red: the details that were copied name a second upload.
    in_turn.look(ctx, one_more, names_it, lambda: write_clipboard(ctx, details), shows='the technical details name this upload and no other', names=deleting)
    history._confirm_button(ctx, 'historyConfirmAction', 'Cancel')
    time.sleep(2)
    in_turn.look(ctx, lambda: _put(ctx, before, 'other bytes'),
                 lambda: told('Delete, answered with Cancel') or ctx.expect(detail()['remoteStatus'] == before['remoteStatus'] and on_server() == 'same', 'Cancel deletes nothing'),
                 lambda: _put(ctx, before), shows='Cancel deletes nothing', names=deleting)
    ctx.frame('cancelled', window='history')

    def gone():
        ctx.wait(lambda: detail()['remoteStatus'] == 'removed', 'History says the file was deleted', timeout=30)
        in_turn.stays(ctx, lambda: on_server() == 'gone', 'the file is gone from the server')
    in_turn.act(ctx, lambda: _delete(ctx), gone, shows='History says the file was deleted', names=deleting, kept=in_turn.SCREEN)

    def kept():
        in_turn.found(ctx, after='Delete, confirmed', the_file_on_this_computer='the same' if saved_copy() == whole_copy else 'another or gone')
        ctx.expect(detail()['local'] == before['local'] and saved_copy() == whole_copy, 'the copy on this computer is kept')
    # Red: the file on this computer is gone too.
    local = shlex.quote(before['local']['path'])
    moved = lambda *names: ctx.expect(ctx.shell('mv -n -- %s %s' % names)['returncode'] == 0, 'the file on this computer is moved')
    in_turn.look(ctx, lambda: moved(local, local + '.away'), kept, lambda: moved(local + '.away', local),
                 shows='the copy on this computer is kept', names=deleting)
    # Red once more: put.gd says deleted, but the server has the file.
    in_turn.look(ctx, lambda: _put(ctx, before), lambda: told('Delete, confirmed') or ctx.expect(on_server() == 'gone', 'after Delete the server has no such file'),
                 shows='after Delete the server has no such file', names=deleting)
    ctx.frame('deleted', window='history')
    in_turn.end(ctx)


@recipe('history.retry-deletion', needs=('history_delete',), destinations=('local',), timeout=480, red=in_turn.red)
@in_turn.check
def retry_deletion(ctx):
    """Retry deletion deletes a file that the server refused to delete before. Cancel deletion, while the first of two files is being
    deleted, leaves the second on the server."""
    from .agents import _fetch
    from .settings_effects import _files, _finished, begin_upload
    row = history._row(ctx, 'history_delete')
    server = ctx.fixture('loopback-s3')
    detail = lambda: history._result(ctx.call('history.detail', {'id': row['id']}))
    before = detail()
    server.control(failDeletes=True)
    _delete(ctx)
    ctx.wait(lambda: detail()['remoteStatus'] in ('failed', 'unknown'), 'History says the file was not deleted', timeout=60)
    ctx.wait(lambda: history._nodes(ctx, objectName='retryHistoryDeletion'), 'Retry deletion is offered')
    ctx.expect(history._object(ctx, before) == 'same', 'the server still has the file')
    ctx.frame('refused', window='history')
    server.control()

    def retried():
        try:
            ctx.wait(lambda: history._object(ctx, before) == 'gone', 'after Retry deletion the server has no such file', timeout=20)
        finally:
            in_turn.found(ctx, after='Retry deletion', the_file_on_the_server=history._object(ctx, before), History_says=detail()['remoteStatus'])
        ctx.wait(lambda: detail()['remoteStatus'] in ('removed', 'already_missing'), 'History says the file is gone', timeout=30)
    in_turn.act(ctx, lambda: history._click_history_node(ctx, {'name': 'Retry deletion*', 'role': 'push button'}), retried,
                shows='after Retry deletion the server has no such file')
    ctx.frame('deleted', window='history')

    turn, press = iter(range(1, 20)), [True]

    def cancelled():
        """Two new files. The server keeps the first deletion waiting, and meanwhile the second one is cancelled in its details."""
        n = next(turn)
        operation = begin_upload(ctx, paths=_files(ctx, 'pair%d' % n, **{'first%d__txt' % n: n, 'second%d__txt' % n: n + 20}), profileId=server.profile_id)
        _finished(ctx, operation)
        rows = {'first' if item['name'].startswith('first') else 'second': item['id'] for item in history._result(ctx.call('history.list', {'limit': 50}))['records']
                if item.get('operationId') == operation}
        ctx.expect(set(rows) == {'first', 'second'}, 'History has both files')
        links = {name: history._result(ctx.call('history.detail', {'id': identity}))['receipt']['directUrl'] for name, identity in rows.items()}
        there = lambda: {name: _fetch(ctx, link)['status'] == 200 for name, link in links.items()}
        ctx.expect(there() == {'first': True, 'second': True}, 'the server has both files')
        history._open(ctx)
        ctx.view('ui.history', {'action': 'select', 'ids': [rows['second']]})
        ids = [rows['first'], rows['second']]
        ready = history._result(ctx.call('delete.prepare', {'ids': ids}))
        server.control(stallDeletes=True)
        try:
            job = history._result(ctx.call('delete.confirm', {'ids': ids, 'acknowledgement': ready['acknowledgement']}))['deleteOperationId']
            ctx.wait(lambda: history._nodes(ctx, objectName='cancelHistoryDeletion'), 'Cancel deletion is offered')
            if press[0]:
                history._click_history_node(ctx, {'name': 'Cancel deletion*', 'role': 'push button'})
                time.sleep(1)
            ctx.frame('two-deletions-%d' % n, window='history')
        finally:
            server.control()
        ctx.wait(lambda: history._result(ctx.call('delete.inspect', {'id': job}))['state'] not in ('running', 'accepted'), 'the deletion has ended', timeout=40)
        left = there()
        in_turn.found(ctx, Cancel_deletion_pressed=press[0], first_file_still_on_the_server=left['first'], second_file_still_on_the_server=left['second'])
        ctx.expect(left['second'], 'after Cancel deletion the server still has the second file')
    # Red: as if the button did nothing.
    in_turn.look(ctx, lambda: press.__setitem__(0, False), cancelled, lambda: press.__setitem__(0, True),
                 shows='after Cancel deletion the server still has the second file')
    in_turn.end(ctx)


# AGED moves an upload's day, but the list shows the date inside the item's own record.
SHOWN_DAY = '''
for item, created, data in db.execute('SELECT id, created, data FROM history').fetchall():
    data = json.loads(data)
    data['created'] = created
    db.execute('UPDATE history SET data=? WHERE id=?', (json.dumps(data, separators=(',', ':')).encode(), item))
db.commit()
'''


@recipe('history.day-sections', needs=('diagnostics-upload',), timeout=360, red=in_turn.red)
@in_turn.check
def day_sections(ctx):
    """Two uploads of today and one of yesterday: the list has a heading for each day with its number of items, as drawn on the screen."""
    from .settings_effects import AGED, _data, _files, _script, _upload
    from .tray import _ocr
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    old, *_ = [_upload(ctx, _files(ctx, 'day%d' % n, **{'day%d__txt' % n: n}))['id'] for n in (1, 2, 3)]
    words = 'the headings say Today with 2 items and Yesterday with 1 item'

    def yesterday(days):
        ctx._fixture_manager.scope.restart({}, before=lambda: _script(ctx, AGED + SHOWN_DAY, json.dumps({old: days}), _data(ctx)))
        ctx.view('ui.show', {'view': 'history'})

    def seen():
        lines = []

        def drawn():
            box = ctx.geometry('history')
            left, top = (round((box[k] - box.get('screen_' + k, 0)) * box.get('scale', 1)) for k in ('x', 'y'))
            image = ctx.target.capture_image(box.get('head', 0)).crop((left, top, left + 700, top + round(box['height'] * box.get('scale', 1))))
            lines[:] = [line['text'] for line in _ocr(ctx, image) if re.search(r'\b(Today|Yesterday)\b', line['text'])]
            return any(re.search(r'\bToday\b.*\b2\s*items\b', line) for line in lines) and any(re.search(r'\bYesterday\b.*[1Il|]\s*item\b', line) for line in lines)
        try:
            ctx.wait(drawn, words, timeout=20)
        finally:
            in_turn.found(ctx, headings_on_the_screen=lines)
    yesterday(1)
    in_turn.look(ctx, lambda: yesterday(0), seen, lambda: yesterday(1), shows=words)
    ctx.frame('days', window='history')
    in_turn.end(ctx)
