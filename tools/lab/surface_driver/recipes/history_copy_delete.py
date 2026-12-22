"""History copies a picture and deletes an upload: the release check, and Copy image by itself."""
from __future__ import annotations

import json
import re
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import history, settings
from .breaks import other_clipboard, server_stops, write_clipboard

SAME_PICTURE = '''import io, subprocess, sys
from PIL import Image
reader = {'wayland': ['wl-paste', '--type', 'image/png'], 'x11': ['xclip', '-selection', 'clipboard', '-o', '-t', 'image/png']}[sys.argv[2]]
reply = subprocess.run(reader, capture_output=True, timeout=10)
if reply.returncode or not reply.stdout:
    raise SystemExit(print('no picture'))
copied, saved = (Image.open(source).convert('RGBA') for source in (io.BytesIO(reply.stdout), sys.argv[1]))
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
    history._scroll_details_to_end(ctx, history.DELETE_BUTTON, (history.DELETE_BUTTON, history.RECEIPT_TOGGLE, history.PREVIEW))
    ctx.click('text:Delete from destination…', window='history')
    history._wait_window(ctx, 'historyConfirmAction')
    ctx.frame('question', window='historyConfirmAction')
    history._confirm_button(ctx, 'historyConfirmAction', answer)


def _shown_picture(ctx, path):
    """History draws this picture: the drawn preview has the colours of the file at 32 places."""
    ctx.wait(lambda: history._state(ctx)['canExpandPreview'], 'the preview is loaded')
    box, node, _ = history._window_node(ctx, 'history', history.PREVIEW)
    scale = box.get('scale', 1)
    x, y, w, h = ((node['rect'][0] - box.get('screen_x', 0)) * scale, (node['rect'][1] - box.get('screen_y', 0)) * scale,
                  node['rect'][2] * scale, node['rect'][3] * scale)
    reply = ctx.shell('python3 - ' + shlex.quote(path) + """ <<'POINTS'
import json, sys
from PIL import Image
im = Image.open(sys.argv[1]).convert('RGB')
print(json.dumps([im.size, [im.getpixel((int((c + .5) / 8 * im.width), int((r + .5) / 4 * im.height))) for r in range(4) for c in range(8)]]))
POINTS""")
    if reply['returncode']:
        ctx.blocked('the saved picture could not be read')
    size, wanted = json.loads(reply['stdout'])
    fit = min(w / size[0], h / size[1])
    left, top = x + (w - size[0] * fit) / 2, y + (h - size[1] * fit) / 2

    def drawn():
        screen = ctx.target.capture_image(box.get('head', 0)).convert('RGB')
        seen = [screen.getpixel((round(left + (c + .5) / 8 * size[0] * fit), round(top + (r + .5) / 4 * size[1] * fit)))
                for r in range(4) for c in range(8)]
        return all(abs(a - b) <= 24 for one, other in zip(seen, wanted) for a, b in zip(one, other))
    ctx.wait(drawn, 'History draws the uploaded picture itself', timeout=10)


def _technical_details(ctx):
    """The question names exactly this upload in its technical details."""
    ctx.click('text:Show the full deletion preparation', window='historyConfirmAction')
    title = 'Deletion technical details — put.gd'
    history._wait_window(ctx, title)
    ctx.click('text:Copy technical details', window=title)
    ctx.frame('technical-details', window=title)
    copied = json.loads(ctx.wait(lambda: (t if (t := settings.clipboard_text(ctx)).lstrip().startswith('{') else None), 'the technical details are copied'))
    ctx.click('text:Close window', window=title)
    ctx.wait(lambda: not ctx.windows({'name': title, 'showing': True}), 'the technical details close')
    return [target['historyId'] for target in copied['targets']]


@recipe('history.delete-remote', 'confirm.history-delete', needs=('history_delete',), destinations=('local', 's3'),
        checks=('history.copy-delete',), timeout=360, red=history._object_comes_back)
def copy_and_delete(ctx):
    """An uploaded picture shows in History, Copy image gives its pixels, and Delete removes the uploaded file, but only when confirmed."""
    row = history._row(ctx, 'history_delete')
    detail = lambda: history._result(ctx.call('history.detail', {'id': row['id']}))
    before = detail()
    ctx.expect(before['uploadStatus'] == 'uploaded' and history._object(ctx, before) == 'same', 'the server holds the uploaded picture')
    _shown_picture(ctx, before['local']['path'])
    ctx.frame('preview', window='history')
    _copy_image(ctx, before)
    history._scroll_details_to_end(ctx, history.DELETE_BUTTON, (history.DELETE_BUTTON, history.RECEIPT_TOGGLE, history.PREVIEW))
    ctx.click('text:Delete from destination…', window='history')
    history._wait_window(ctx, 'historyConfirmAction')
    ctx.expect(_technical_details(ctx) == [row['id']], 'the technical details name this upload and no other')
    history._confirm_button(ctx, 'historyConfirmAction', 'Cancel')
    time.sleep(2)
    ctx.expect(detail()['remoteStatus'] == before['remoteStatus'] and history._object(ctx, before) == 'same', 'Cancel deletes nothing')
    _delete(ctx)
    after = ctx.wait(lambda: (d if (d := detail())['remoteStatus'] == 'removed' else None), 'History says the file was deleted', timeout=60)
    ctx.break_here()
    ctx.expect(history._object(ctx, before) == 'gone', 'the file is gone from the server')
    ctx.expect(after['local'] == before['local'], 'the copy on this computer is kept')
    ctx.frame('deleted', window='history')


@recipe('history.retry-deletion', needs=('history_delete',), destinations=('local', 's3'), timeout=300, red=server_stops)
def retry_deletion(ctx):
    """The server refuses to delete, History says so, and Retry deletion deletes once the server allows it."""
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
    ctx.break_here()
    retry = {'name': 'Retry deletion*', 'role': 'push button'}
    history._click_history_node(ctx, retry)
    ctx.wait(lambda: detail()['remoteStatus'] in ('removed', 'already_missing'), 'History says the file is gone', timeout=60)
    ctx.expect(history._object(ctx, before) == 'gone', 'the file is gone from the server')
    ctx.frame('deleted', window='history')


@recipe('history.day-sections', needs=('history_rows',), timeout=180, red=history._history_cleared)
def day_sections(ctx):
    """The list is headed by the day and how many items it holds, as drawn on the screen."""
    from .tray import _ocr
    history._open(ctx)
    entries = history._state(ctx)['total']
    ctx.expect(entries > 1, 'History holds more than one item')
    ctx.break_here()
    ctx.view('ui.show', {'view': 'history'})

    def heading():
        box = ctx.geometry('history')
        left, top = (round((box[k] - box.get('screen_' + k, 0)) * box.get('scale', 1)) for k in ('x', 'y'))
        image = ctx.target.capture_image(box.get('head', 0)).crop((left, top, left + 700, top + 300))
        lines = [line['text'] for line in _ocr(ctx, image)]
        ctx.day_lines = lines
        return any(re.search(r'\bToday\b.*\b%d items\b' % entries, line) for line in lines)
    try:
        ctx.wait(heading, 'the heading says Today and %d items' % entries)
    finally:
        ctx.note('drawn: ' + json.dumps(getattr(ctx, 'day_lines', [])))
    ctx.frame('today', window='history')
