"""Before the export the review window says above Upload that a video may be over its destination's limit, and Upload stays on.

put.gd estimates the size from the recording it holds, and Catbox takes up to 200 MB, so a noisy picture is recorded until that file is larger.
Catbox is a small server on this machine: what a click on Upload sends arrives there, or the exact limit speaks after the export.
"""
from __future__ import annotations

import json
import re
import shlex
import time
from contextlib import contextmanager

from tools.lab.surface_driver.api import DriverFailed, RecipeFailed, recipe
from tools.lab.surface_driver.fixtures.base import Fixture
from tools.lab.surface_driver.fixtures.recordings import actual_working, started

from . import in_turn, review, selectors, tray, upload_limit
from .upload_limit import MB

NAME = 'review.upload-limit-estimate'
LIMIT = 200 * MB        # Catbox, for a video
ENOUGH = 212 * MB       # so much is recorded, a little more than the limit
PART = 8                # an eighth of the clip is far below it
MAY_BE = 'the window says above Upload about how large the clip may be and what the destination takes, and Upload is on'
NOTHING = 'above Upload stands nothing about a limit for a clip far below it, and Upload is on'
ENDED = ('failed', 'partial', 'cancelled', 'interrupted')      # an upload that will not arrive any more
CLICKED = 'a click on Upload sends the clip, or the exact limit speaks'

# Catbox's answer to an upload, and how many bytes the file had. They are made up; nothing of them is kept, not even while they arrive.
SERVER = r"""
import json, os, sys
from http.server import BaseHTTPRequestHandler, HTTPServer
root = sys.argv[1]
def put(name, value):
    with open(root + '/' + name + '.new', 'w') as file:
        json.dump(value, file)
    os.replace(root + '/' + name + '.new', root + '/' + name)
class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *args):
        pass
    def answer(self, text):
        self.send_response(200)
        self.send_header('Content-Length', str(len(text)))
        self.end_headers()
        self.wfile.write(text)
    def do_GET(self):
        self.answer(b'made up')
    def do_POST(self):
        size = left = int(self.headers['Content-Length'])
        head = tail = b''
        while left:
            piece = self.rfile.read(min(left, 1 << 20))
            if not piece:
                return
            left -= len(piece)
            head, tail = head if len(head) > 1 << 16 else head + piece, (tail + piece)[-4096:]
        begin = head.find(b'\r\n\r\n', head.find(b'filename="')) + 4
        end = size - len(tail) + tail.rfind(b'\r\n--')
        put('arrived.json', {'bytes': end - begin, 'mp4': head[begin + 4:begin + 8] == b'ftyp'})
        self.answer(b'http://127.0.0.1:%d/abc123.mp4' % self.server.server_port)
server = HTTPServer(('127.0.0.1', 0), Handler)
put('port.json', server.server_port)
server.serve_forever()
"""


def amount(size, unit=MB):
    """BYTES as put.gd writes them: 34.12 MB. It rounds a half up."""
    return ('%.2f' % ((size * 100 + unit // 2) // unit / 100)).rstrip('0').rstrip('.')


def _reads(number, right):
    """NUMBER, read off the picture, is RIGHT. A full stop that was not read changes nothing; one that was read has to stand in its place."""
    number = re.sub(r'\s', '', number).replace(',', '.')
    return number == right or number == right.replace('.', '')


def _this_size(said, size):
    """What was read (a number, MB or GB, and the limit) is this SIZE."""
    name, unit = ('GB', 1024 * MB) if size >= 1024 * MB else ('MB', MB)
    return bool(said) and said[2].upper() == name and _reads(said[1], amount(size, unit)) and _reads(said[3], str(LIMIT // MB))


def says_about(words, size):
    """WORDS, read off the picture, give about this SIZE and the limit."""
    return _this_size(re.search(r'This clip may be about ([\d., ]+?) ?([MG]B)\b.*?Catbox accepts files up to ([\d., ]+?) ?MB\b', words, re.I), size)


def says_exactly(words, size):
    """The same after the export: it is this SIZE."""
    return _this_size(re.search(r'This clip is ([\d., ]+?) ?([MG]B)\b.*?Catbox accepts files up to ([\d., ]+?) ?MB\b', words, re.I), size)


def nothing_said(lines):
    """No line of the window has a word of that sentence. Its title and its last row, right below the place of the sentence, were read,
    so it would have been read too; the button, which is read by itself, says nothing about that."""
    words = ' '.join(line['text'] for line in lines[:-1])
    read = all(re.search(text, words, re.I) for text in ('Review recording', 'Not uploaded'))
    return read and not re.search(r'This clip|may be about|accepts files', words, re.I) and 'Upload' in lines[-1]['text'], words


def _settle(ctx, right, what, timeout):
    """Wait until RIGHT, but judge nothing: what follows reads the window in any case and decides."""
    try:
        ctx.wait(right, what, timeout=3 if ctx.broken else timeout)
    except RecipeFailed as error:
        if not getattr(error, 'expected', False):
            raise


def _bytes(ctx, path):
    listed = ctx.shell('stat -c %s ' + shlex.quote(path))['stdout'].strip()
    return int(listed) if listed.isdigit() else 0


@contextmanager
def _noisy(ctx):
    """The noisy picture of upload_limit.py, twice as often."""
    program = upload_limit.NOISE.replace('timeout_add(66,', 'timeout_add(33,')
    pid = int(ctx.shell('nohup python3 -c ' + shlex.quote(program) + ' </dev/null >/dev/null 2>&1 & echo $!')['stdout'])
    try:
        if ctx.shell('sleep 2; kill -0 %d && echo up; true' % pid)['stdout'].strip() != 'up':
            ctx.blocked('the noisy picture did not open')
        ctx.frame('noisy-picture')
        yield
    finally:
        # It calls itself to the front now and then, so what follows waits until it is gone.
        ctx.shell('kill %d; for i in $(seq 50); do kill -0 %d 2>/dev/null || break; sleep .1; done; true' % (pid, pid), cleanup=True)


def _recorded(ctx, scope):
    """A recording in review that is larger than Catbox takes, and the size of put.gd's own file of it."""
    scene = ctx.fixture('selector-desktop')
    target = {'kind': 'region', 'rect': [int(value) for value in selectors._screen(ctx)]}
    with _noisy(ctx):
        rid = started(scope, Fixture(dict(scene, command=lambda _: None, prepare=dict(scene.prepare, target=target, fps=60))))
        path, began = actual_working(scope, rid), time.monotonic()
        while _bytes(ctx, path) < ENOUGH:
            if (now := review._inspect(ctx, rid))['state'] != 'recording':
                ctx.blocked('the recording ended by itself at %s MB: %s, %s' % (amount(_bytes(ctx, path)), now['state'], now.get('stopReason')))
            if time.monotonic() - began > 900:   # a virtual machine records 18 to 25 MB a minute
                ctx.blocked('after a quarter of an hour the recording has only %s MB' % amount(_bytes(ctx, path)))
            time.sleep(3)
        ctx.call('recording.stop', {'id': rid})
    ctx.wait(lambda: review._inspect(ctx, rid)['state'] == 'reviewing', 'the recording is in review', timeout=60)
    ctx._ids['review'] = rid
    ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
    ctx.wait(lambda: review._state(ctx, rid)['visible'], 'the review window is open')
    size = _bytes(ctx, path)
    # The copy that the profile of these checks keeps of every recording is as large again, and nobody reads it here.
    ctx.shell('rm -f ' + shlex.quote(scope.root + '/working/' + rid + '.mkv'))
    ctx.note('%d seconds of recording have %d bytes' % (time.monotonic() - began, size))
    if size <= LIMIT:
        ctx.blocked('the recording has only %s MB once it is in review' % amount(size))
    return rid, size


def _keep(ctx, rid, part):
    """The first 1/PART of the clip is kept."""
    end = review._inspect(ctx, rid)['durationUs'] // part
    review._drive(ctx, rid, 'setTrim', start=0, end=end)
    # put.gd moves a cut to the nearest picture.
    ctx.wait(lambda: abs(review._state(ctx, rid)['outputDurationUs'] - end) < 100_000, 'the clip is trimmed')


def _read(ctx, rid, label):
    """The lines that a person reads in the review window. The last one is the button Upload, on or off, read by itself."""
    from PIL import Image, ImageOps
    frame = ctx.frame(label, window='review', reference='43-review-upload-limit')
    with Image.open(ctx.out / frame.path) as picture:
        grey = picture.convert('L')
    if sum(grey.histogram()[:128]) > grey.width * grey.height / 2:
        grey = ImageOps.invert(grey)
    button = upload_limit._button(ctx, grey)
    if 'Upload' not in button['text']:      # light words on a dark button, as it is while Upload is on
        button = upload_limit._button(ctx, ImageOps.invert(grey))
    return [*tray._ocr(ctx, grey, 11), button]


def _above(ctx, rid, wanted, right, words, label):
    """RIGHT accepts the lines read in the window, put.gd says the same (WANTED: a warning is there), and Upload can be clicked."""
    state = lambda: review._state(ctx, rid)['upload']
    ctx.hover(*review._video(ctx, rid))
    _settle(ctx, lambda: bool(state().get('warning')) == wanted, 'put.gd has looked at the size again', 15)
    said, read = right(_read(ctx, rid, label))
    now = state()
    in_turn.found(ctx, read_in_the_window=read, put_gd_says={k: now.get(k) for k in ('warning', 'code', 'blocked', 'uploadEnabled', 'bytes', 'estimated')})
    ctx.expect(said and bool(now.get('warning')) == wanted and now['estimated'] and not now['blocked'] and now['uploadEnabled'], words)


def _clicked(ctx, scope, rid):
    """The clip has arrived at the server, or put.gd has exported it and says in the window how large it is."""
    def answer():
        reply = ctx.shell('cat ' + shlex.quote(scope.root + '/arrived.json') + ' 2>/dev/null; true')['stdout'].strip()
        if reply:
            return {'arrived': json.loads(reply)}
        try:
            failed = review._inspect(ctx, rid).get('lastExport') or {}
        except DriverFailed as error:
            if not str(error).endswith('recording_unavailable'):
                raise
            # The clip fits and is on its way: from here on it is an upload like any other.
            upload = ctx.call('operation.inspect', {'id': rid})
            return {'ended': upload['state']} if upload['state'] in ENDED else None
        return {'refused': (failed.get('error') or {}).get('code')} if failed.get('status') == 'failed' else None
    seen = ctx.wait(answer, CLICKED, timeout=3 if ctx.broken else 900)
    if 'refused' not in seen:
        in_turn.found(ctx, after_the_click=seen)
        ctx.expect('arrived' in seen and seen['arrived']['mp4'] and 0 < seen['arrived']['bytes'] <= LIMIT, CLICKED)
        return
    if seen['refused'] != 'destination_object_too_large':
        # Any other failed export leaves no file behind, and is put.gd's own fault.
        in_turn.found(ctx, put_gd_says=seen['refused'])
        ctx.expect(False, CLICKED)
    listed = ctx.shell('find ' + shlex.quote(ctx.target.root) + " -name 'export-*.mp4' -printf '%s\\n'")['stdout'].split()
    if len(listed) != 1:
        ctx.blocked('%d exported videos are there and not one' % len(listed))
    size = int(listed[0])

    def exact():
        # The estimate is back for a moment before put.gd has the size of the exported file.
        now = review._state(ctx, rid)['upload']
        return bool(now.get('warning')) and not now['estimated'] and now['blocked'] and not now['uploadEnabled']
    _settle(ctx, exact, 'put.gd has the exact size', 15)
    ctx.hover(*review._video(ctx, rid))
    said, read = upload_limit.above_upload(_read(ctx, rid, 'the-exact-limit'), lambda words: says_exactly(words, size))
    in_turn.found(ctx, read_in_the_window=read, exported_bytes=size, put_gd_says=seen['refused'])
    ctx.expect(said and exact() and size > LIMIT, CLICKED)


@recipe(NAME, needs=('selector-desktop',), timeout=2400, red=in_turn.red)
@in_turn.check
def upload_estimate(ctx):
    """A clip that may be over 200 MB is said above Upload, an eighth of it is not, and Upload can be clicked all the same."""
    scope = ctx._fixture_manager.scope
    ctx.fixture('selector-desktop')
    scope.write(scope.root + '/catbox.py', SERVER.encode())
    scope.launch(['python3', scope.root + '/catbox.py', scope.root], name='catbox')
    port = int(ctx.wait(lambda: ctx.shell('cat ' + shlex.quote(scope.root + '/port.json') + ' 2>/dev/null; true')['stdout'].strip(), 'the small server is there'))
    catbox = upload_limit._profile('Catbox', 'catbox', {'apiUrl': 'http://127.0.0.1:%d/user/api.php' % port, 'useUserhash': False,
                                                        'connectTimeoutMs': 5000, 'requestTimeoutMs': 120000})
    scope.patch({'archive': {'keepUploads': False}, 'profiles': [catbox], 'actions': {'record': {'destination': 'upload', 'profileId': catbox['id']}}})
    rid, size = _recorded(ctx, scope)
    may_be = lambda lines: upload_limit.above_upload(lines, lambda words: says_about(words, size))
    whole, eighth = (lambda: _keep(ctx, rid, 1)), (lambda: _keep(ctx, rid, PART))
    in_turn.look(ctx, eighth, lambda: _above(ctx, rid, True, may_be, MAY_BE, 'may-be-over'), whole,
                 shows=MAY_BE, kept='may-be-over')
    eighth()
    in_turn.look(ctx, whole, lambda: _above(ctx, rid, False, nothing_said, NOTHING, 'far-below'), eighth, shows=NOTHING, kept='far-below')
    whole()
    in_turn.act(ctx, lambda: ctx.click('upload', window='review'), lambda: _clicked(ctx, scope, rid), shows=CLICKED)
    in_turn.end(ctx)
