"""Above Upload the review window says that the destination won't take a clip, and Upload to it stays off.

The size is only known exactly after an export, so the clip has to be made too large for real: a noisy picture, saved as a GIF, which
Catbox takes up to 20 MB. The destination has a dead address on this machine, so nothing could be sent even if put.gd tried.
"""
from __future__ import annotations

import re
import shlex
import time
from contextlib import contextmanager

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures.base import Fixture
from tools.lab.surface_driver.fixtures.recordings import capture, real_size

from . import in_turn, review, selectors, tray

NAME = 'review.upload-limit'
MB = 1024 * 1024
LIMIT = 20 * MB         # Catbox, for a GIF
SIZE, TYPE = ('the window says above Upload how large the clip is and what the destination takes, and Upload is off',
              'the window says above Upload that the destination does not take this type, and Upload is off')
STILL = 'the keys for Upload send nothing'

# A picture in which nothing repeats: neither a video nor a GIF of it gets small.
NOISE = r"""
import os
import cairo, gi
gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')      # or Gdk 4 is loaded where both are installed, and the program ends
from gi.repository import Gdk, GdkPixbuf, GLib, Gtk
def draw(area, paint):
    width, height = area.get_allocated_width(), area.get_allocated_height()
    across, down = width // 8 + 1, height // 8 + 1
    dots = GdkPixbuf.Pixbuf.new_from_bytes(GLib.Bytes.new(os.urandom(across * down * 3)), GdkPixbuf.Colorspace.RGB, False, 8, across, down, across * 3)
    paint.scale(8, 8)
    Gdk.cairo_set_source_pixbuf(paint, dots, 0, 0)
    paint.get_source().set_filter(cairo.FILTER_NEAREST)
    paint.paint()
window, area = Gtk.Window(title='putgd noisy picture'), Gtk.DrawingArea()
area.connect('draw', draw)
window.add(area)
window.connect('destroy', Gtk.main_quit)
window.fullscreen()
window.show_all()
GLib.timeout_add(66, lambda: area.queue_draw() or True)
GLib.timeout_add(700, lambda: window.present())      # a new window can open behind the one in use
Gtk.main()
"""


def amount(size):
    """BYTES as a person reads them: 34.12 MB."""
    return ('%.2f' % (size / MB)).rstrip('0').rstrip('.')


def digits(text):
    return re.sub(r'\D', '', text)


def says_size(words, size):
    """WORDS, read off the picture, give this SIZE and the limit. A full stop that was not read changes nothing."""
    said = re.search(r'This clip is ([\d., ]+?) ?MB\b.*?Catbox accepts .{0,2}gif files up to ([\d., ]+?) ?MB\b', words, re.I)
    return bool(said) and digits(said[1]) == digits(amount(size)) and digits(said[2]) == str(LIMIT // MB)


def says_type(words):
    return re.search(r"Images only doesn.?t accept .{0,2}mp4 files", words, re.I) is not None


def above_upload(lines, right):
    """Whether RIGHT accepts the lines above the button Upload together, and everything that was read."""
    joined = lambda some: ' '.join(line['text'] for line in some)
    buttons = [line['rect'][1] for line in lines if re.search(r'\bUpload\b', line['text'])]
    # The words may go on in the next line.
    return any(right(joined(line for line in lines if line['rect'][1] < y)) for y in buttons), joined(lines)


def _profile(name, provider, settings):
    return {'id': name.lower().replace(' ', '-'), 'label': name, 'provider': provider, 'credentials': {'mode': 'session', 'reference': None}, 'settings': settings}


# How often put.gd's own log says that the destination refused the exported clip of this recording.
REFUSALS = """import json, os, pathlib, sys
root = pathlib.Path(os.environ['XDG_STATE_HOME'])
assert root.is_absolute() and root.resolve() != (pathlib.Path.home() / '.local/state').resolve()
said = [json.loads(line) for file in (root / 'putgd' / 'logs').glob('putgd-*.jsonl') for line in file.read_text(errors='replace').splitlines()
        if 'Upload refused by its destination after export' in line and sys.argv[1] in line and line.endswith('}')]
print(len(said))
"""


# Nobody listens at port 9.
CATBOX = _profile('Catbox', 'catbox', {'apiUrl': 'http://127.0.0.1:9/user/api.php', 'useUserhash': False, 'connectTimeoutMs': 1000, 'requestTimeoutMs': 1000})
IMAGES = _profile('Images only', 'custom-http', {
    'requestUrl': 'https://127.0.0.1:9/never', 'accepts': ['image'], 'requestMethod': 'POST', 'body': 'multipart', 'fileFormName': 'file',
    'responseUrl': '{response}', 'allowInsecureHttp': False, 'dataSecret': False, 'connectTimeoutMs': 1000, 'requestTimeoutMs': 1000,
    **{name: [] for name in ('arguments', 'headers', 'parameters', 'secrets')},
    **{name: '' for name in ('data', 'deletionUrl', 'errorMessage', 'thumbnailUrl')}})


@contextmanager
def _noisy(ctx):
    pid = int(ctx.shell('nohup python3 -c ' + shlex.quote(NOISE) + ' </dev/null >/dev/null 2>&1 & echo $!')['stdout'])
    try:
        if ctx.shell('sleep 2; kill -0 %d && echo up; true' % pid)['stdout'].strip() != 'up':
            ctx.blocked('the noisy picture did not open')
        ctx.frame('noisy-picture')
        yield
    finally:
        # It calls itself to the front now and then, so what follows waits until it is gone.
        ctx.shell('kill %d; for i in $(seq 50); do kill -0 %d 2>/dev/null || break; sleep .1; done; true' % (pid, pid), cleanup=True)


def _recorded(ctx, scope, destination):
    """A new recording of the noisy picture, in review, that goes to DESTINATION."""
    scope.patch({'profiles': [destination], 'actions': {'record': {'destination': 'upload', 'profileId': destination['id']}}})
    scene = ctx.fixture('selector-desktop')
    x, y, w, h = selectors._screen(ctx)
    scale = real_size(ctx, [0, 0, 1000, 1000])[0] / 1000
    width, height = (int(min(side, most / scale)) // 8 * 8 for side, most in ((w, 1280), (h, 720)))       # a GIF may be 1280 pixels wide
    rect = [int(x + (w - width) / 2), int(y + (h - height) / 2), width, height]
    with _noisy(ctx):
        rid, _ = capture(scope, Fixture(dict(scene, command=lambda _: None, prepare=dict(scene.prepare, target={'kind': 'region', 'rect': rect}, fps=15))))
    ctx._ids['review'] = rid
    ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
    ctx.wait(lambda: review._state(ctx, rid)['visible'], 'the review window is open')
    return rid


def _button(ctx, grey):
    """Upload as the picture GREY of the review window shows it. While it is off its word is so pale that it is lost between the darker ones,
    so it is read by itself, at its own place."""
    from PIL import ImageOps
    box = ctx.geometry('review')
    nodes = [node for node in ctx.accessible({'name': 'Upload', 'role': 'push button', 'owned': True, 'visible': True, 'showing': True, 'pid': box['pid']})
             if node.get('rect')]
    if len(nodes) != 1:
        ctx.blocked('%d buttons in the review window are called Upload and not one' % len(nodes))
    scale = grey.width / box['width']
    x, y, w, h = (round(value * scale) for value in (nodes[0]['rect'][0] - box['x'], nodes[0]['rect'][1] - box['y'], *nodes[0]['rect'][2:]))
    alone = ImageOps.expand(ImageOps.autocontrast(grey.crop((x, y, x + w, y + h))), 20, 255)
    return {'text': ' '.join(line['text'] for line in tray._ocr(ctx, alone.resize((alone.width * 2, alone.height * 2)), 6)), 'rect': [x, y, w, h]}


def _refused(ctx, rid, right, words, label, code):
    """The window says it where a person sees it, and Upload can't be pressed."""
    from PIL import Image, ImageOps
    state = lambda: review._state(ctx, rid)['upload']
    ctx.hover(*review._video(ctx, rid))      # the click on Upload left the pointer on that word
    try:
        ctx.wait(lambda: state().get('warning'), words, timeout=3 if ctx.broken else 15)
    finally:
        frame = ctx.frame(label, window='review', reference='43-review-upload-limit')
    with Image.open(ctx.out / frame.path) as picture:
        grey = picture.convert('L')
    if sum(grey.histogram()[:128]) > grey.width * grey.height / 2:
        grey = ImageOps.invert(grey)
    said, read = above_upload([*tray._ocr(ctx, grey, 11), _button(ctx, grey)], right)
    now = state()
    in_turn.found(ctx, read_in_the_window=read, put_gd_says={k: now.get(k) for k in ('warning', 'code', 'blocked', 'uploadEnabled', 'bytes', 'estimated')})
    ctx.expect(said and now.get('code') == code and now['blocked'] and not now['uploadEnabled'], words)


def _refusals(ctx, rid):
    reply = ctx.shell('python3 -c %s %s' % (shlex.quote(REFUSALS), shlex.quote(rid)))
    if reply['returncode']:
        ctx.blocked("put.gd's log can't be read")
    return int(reply['stdout'])


def keys_send_nothing(ctx, rid, again):
    """Ctrl+Return starts no upload. The exported file is still there, so a second try would be refused at once with the same answer and
    leave no trace in the window: only the log tells. AGAIN: such a try is made (the deliberate failure)."""
    before, refused = review._inspect(ctx, rid)['lastExport'], _refusals(ctx, rid)
    if not refused:
        ctx.blocked("put.gd's log does not have the first refusal, so it would not tell of a second one")
    review._picture(ctx, rid)
    ctx.keys('Ctrl+Return')      # Upload by the keys
    if again:
        ctx.call('recording.upload', {'id': rid, 'revision': review._inspect(ctx, rid)['edit']['revision']})
    time.sleep(3)
    now, tries = review._inspect(ctx, rid), _refusals(ctx, rid) - refused
    in_turn.found(ctx, uploads_tried_after_the_keys=tries, state=now['state'])
    ctx.expect(not tries and now['state'] == 'reviewing' and now['lastExport'] == before, STILL)


@recipe(NAME, needs=('selector-desktop',), timeout=480, red=in_turn.red)
@in_turn.check
def upload_limit(ctx):
    """A GIF over 20 MB comes back from Upload to Catbox with its size and the limit; an MP4 is refused at once where only images are taken."""
    scope = ctx._fixture_manager.scope
    rid = _recorded(ctx, scope, CATBOX)
    review._choose_format(ctx, rid, 'gif')
    ctx.wait(lambda: review._state(ctx, rid)['upload'].get('uploadEnabled'), 'before the export the size is unknown and Upload is on')
    ctx.click('upload', window='review')
    failed = ctx.wait(lambda: (e if (s := review._inspect(ctx, rid))['state'] == 'reviewing' and (e := s.get('lastExport') or {}).get('status') == 'failed' else None),
                      'put.gd refuses the clip once it is exported', timeout=150)
    # The size of the file itself, not what put.gd says about it.
    listed = ctx.shell('find ' + shlex.quote(ctx.target.root) + " -name 'export-*.gif' -printf '%s\\n'")['stdout'].split()
    if len(listed) != 1:
        ctx.blocked('%d exported GIFs are there and not one' % len(listed))
    size = int(listed[0])
    ctx.note('the exported GIF has %d bytes; put.gd says %s' % (size, failed.get('error', {}).get('code')))
    if size <= LIMIT:
        ctx.blocked('the GIF of the noisy picture has only %s MB' % amount(size))

    def other_format():
        review._choose_format(ctx, rid, 'mp4', 'h264')
    in_turn.look(ctx, other_format, lambda: _refused(ctx, rid, lambda words: says_size(words, size), SIZE, 'over-the-limit', 'destination_object_too_large'),
                 lambda: review._choose_format(ctx, rid, 'gif'), shows=SIZE, kept='over-the-limit')

    again = []

    def in_review():
        again.clear()
        ctx.wait(lambda: review._inspect(ctx, rid)['state'] == 'reviewing' and review._state(ctx, rid)['visible'], 'the review window is back', timeout=150)
    in_turn.look(ctx, lambda: again.append(True), lambda: keys_send_nothing(ctx, rid, again), in_review, shows=STILL)
    ctx.call('recording.cancel', {'id': rid})
    ctx.wait(lambda: ctx.call('recording.capabilities').get('active') != rid, 'the first recording is gone', timeout=20)

    rid = _recorded(ctx, scope, IMAGES)

    def a_type_it_takes():
        # On Mint a list of formats that was opened as soon as the window was there did not stay open.
        review._picture(ctx, rid)
        review._choose_format(ctx, rid, 'gif')
    in_turn.look(ctx, a_type_it_takes, lambda: _refused(ctx, rid, says_type, TYPE, 'not-this-type', 'destination_type_unsupported'),
                 other_format, shows=TYPE, kept='not-this-type')
    in_turn.end(ctx)
