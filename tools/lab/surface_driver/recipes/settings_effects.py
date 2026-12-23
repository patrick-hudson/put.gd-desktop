"""Settings that change what put.gd does: change one by hand, then use put.gd and look at what came out.

A red run puts the old value back behind the Settings page, so the setting has no effect.
"""
from __future__ import annotations

from collections import Counter
import contextlib
from hashlib import sha256
import html
import json
import re
import shlex
import time

from tools.lab.surface_driver import leftovers, marker
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, recipe
from . import breaks, destinations, history, in_turn, settings
from .breaks import write_clipboard
from .settings import call, choose, frame, get, opened, patch, replace, saved
from .settings_input import click as live_click, collapse

OUTPUT = ('diagnostics-upload',)
ASKED = """import sys, urllib.request
print(urllib.request.urlopen(sys.argv[1] + '/__events', timeout=5).read().decode())
"""
KINDS = ('images', 'videos', 'text', 'other')
SERVED = '''import json, sys, urllib.request
from hashlib import sha256
from pathlib import Path
digest = lambda data: sha256(data).hexdigest()
paths, links = json.loads(sys.argv[1])
print(json.dumps([{p: digest(Path(p).read_bytes()) if Path(p).is_file() else None for p in paths},
                  {u: digest(urllib.request.urlopen(u, timeout=10).read()) for u in links}]))
'''
MAKE = '''import json, shutil, struct, subprocess, sys, zlib
from pathlib import Path
folder, names = sys.argv[1], json.loads(sys.argv[2])
Path(folder).mkdir(mode=0o700, parents=True, exist_ok=True)
for name, seed in names.items():
    path = Path(folder, name)
    if name.endswith('.png'):
        chunk = lambda kind, data: struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
        rows = b''.join(b'\\0' + bytes((x * 3 + seed * 40, y * 5, seed * 60)[c] % 256 for x in range(64) for c in range(3)) for y in range(40))
        path.write_bytes(b'\\x89PNG\\r\\n\\x1a\\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', 64, 40, 8, 2, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))
    elif name.endswith('.mp4'):
        subprocess.run([shutil.which('ffmpeg-full') or 'ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc=size=160x90:rate=10', '-t', '1', '-pix_fmt', 'yuv420p', str(path)], check=True)
    else:
        path.write_bytes(('synthetic %s %d\\n' % (name, seed)).encode() + (b'\\0\\xff\\1' * 9 if name.endswith('.bin') else b''))
'''


def no_effect(ctx):
    """Red: the page shows and saved the new choice, but put.gd goes on with the old one."""
    patch(ctx, ctx.old_setting)


def _changed(ctx, old):
    """The change is saved. From here on a red run takes its effect away."""
    ctx.old_setting = old
    ctx.break_here()


def _script(ctx, code, *arguments):
    reply = breaks.python(ctx, code, *arguments, timeout=40)
    if reply['returncode']:
        ctx.blocked('the desktop could not run a step of this check: ' + reply['stderr'].strip().split('\n')[-1][:120])
    return reply['stdout']


def _files(ctx, folder='in', **names):
    """New files to upload, by name; the number makes the contents differ."""
    root = ctx._fixture_manager.scope.root + '/' + folder
    names = {key.replace('__', '.'): seed for key, seed in names.items()}
    _script(ctx, MAKE, root, json.dumps(names))
    return [root + '/' + name for name in names]


def _digests(ctx, paths=(), links=()):
    """What is on the disk and what the server gives out."""
    return json.loads(_script(ctx, SERVED, json.dumps([list(paths), list(links)])))


def _finished(ctx, identity, state='completed'):
    done = ctx.wait(lambda: (o if (o := call(ctx, 'operation.inspect', {'id': identity}))['state'] in (
        'completed', 'failed', 'partial', 'cancelled') and o.get('copyStatus') != 'pending' else None), 'it ends', timeout=60)
    if state not in (None, done['state']):
        ctx.note('it ended as %s: %s' % (done['state'], json.dumps([done.get('error'), *[[i.get('uploadStatus'), i.get('error')] for i in done.get('items', [])]])))
    ctx.expect(state is None or done['state'] == state, 'it ends as ' + str(state or done['state']))
    return done


def begin_upload(ctx, **what):
    """Hand files to put.gd and say which operation it is."""
    begun = []
    def accepted():
        # Until put.gd has read its saved credentials it refuses, and nothing has started: ask again, as its own upload command does.
        try:
            begun.append(call(ctx, 'upload.files', what)['operationId'])
        except DriverFailed as error:
            if not str(error).endswith(': initializing'):
                raise
        return bool(begun)
    ctx.wait(accepted, 'put.gd takes the upload')
    return begun[0]


def _upload(ctx, paths, state='completed'):
    """Upload files as the file manager's menu entry does, and wait for the end."""
    ctx.wait(lambda: call(ctx, 'ui.snapshot').get('operationsReady'), 'put.gd has started')
    return _finished(ctx, begin_upload(ctx, paths=paths), state)


def _told(ctx, words, times=1):
    """The desktop showed a notification with exactly these words."""
    said = lambda: [html.unescape(n['body']) for n in ctx.notifications()]
    try:
        ctx.wait(lambda: said().count(words) == times, 'the desktop says: ' + words)
    finally:
        in_turn.found(ctx, the_desktop_said=said())


def _output_page(ctx):
    opened(ctx, 4, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    frame(ctx, 'before', 4)


def _clipboard_is(ctx, wanted, what):
    ctx.wait(lambda: settings.clipboard_text(ctx) == wanted, what, timeout=10)


# --- After an upload

@recipe('capture.after-upload', needs=OUTPUT, timeout=300, red=in_turn.red)
@in_turn.check
def capture_after_upload(ctx):
    """Two files at once: one list holds both links in order, or each link is copied as its file finishes."""
    _output_page(ctx)
    log, turn, server = _watch_clipboard(ctx), iter(range(1, 20)), ctx.fixture('loopback-s3')

    def two():
        n = next(turn)
        with _read_again_and_again(ctx, n):
            return [item['link'] for item in _upload(ctx, _files(ctx, 'two%d' % n, **{'a%d__png' % n: n, 'b%d__png' % n: n + 20}))['items']]

    def told(chosen, links):
        time.sleep(2)
        name = lambda text: ['link of file %d' % (links.index(line) + 1) if line in links else 'something else' for line in text.split('\n')]
        known = {_digest(text): name(text) for text in (*links, '\n'.join(links), '\n'.join(reversed(links)))}
        in_turn.found(ctx, chosen=chosen, on_the_clipboard_at_the_end=name(settings.clipboard_text(ctx)),
                      each_text_that_was_on_it=[known[digest] for digest in log() if digest in known])

    def one_list():
        links = two()
        told('one list', links)
        _clipboard_is(ctx, '\n'.join(links), 'the clipboard holds one list with both links, in the order of the files')
        if _digest('\n'.join(links)) not in log():
            ctx.blocked('the check did not hear of the list on the clipboard, so it cannot say what else was on it')
        ctx.expect(not set(map(_digest, links)) & set(log()), 'neither link was copied by itself')

    def each_link():
        # Two that end in the same moment change the clipboard twice in a row, and who watches it can miss the first link.
        server.control(apart=2)
        links = two()
        server.control()
        told('each link', links)
        ctx.wait(lambda: set(map(_digest, links)) <= set(log()), 'each of the two links was on the clipboard by itself', timeout=10)
        ctx.expect(settings.clipboard_text(ctx) in links, 'the last link stays on the clipboard')
    for index, value, other, seen, shows in ((1, 'list', 'each_link', one_list, 'the clipboard holds one list with both links, in the order of the files'),
                                             (0, 'each_link', 'list', each_link, 'each of the two links was on the clipboard by itself')):
        choose(ctx, 'uploadClipboardBehavior', index)
        saved(ctx, 'preferences.uploadClipboardBehavior', value, 4)
        in_turn.setting(ctx, {'preferences': {'uploadClipboardBehavior': other}}, seen, shows=shows)
        ctx.frame(value, window='settings')
    in_turn.end(ctx)


def _digest(text):
    return sha256(text.encode()).hexdigest()


WATCH_X11 = '''import gi, hashlib
gi.require_version('Gdk', '3.0')
gi.require_version('Gtk', '3.0')
from gi.repository import Gdk, Gtk
def tell(board, text):
    if text is not None:
        print(hashlib.sha256(text.encode()).hexdigest(), flush=True)
board = Gtk.Clipboard.get(Gdk.SELECTION_CLIPBOARD)
board.connect('owner-change', lambda *_: board.request_text(tell))
Gtk.main()
'''


def _watch_clipboard(ctx):
    """The digest of everything the clipboard holds from now on, one for each change: what was on it before is nobody's business."""
    scope = ctx._fixture_manager.scope
    scope.launch(['wl-paste', '--watch', 'sha256sum'] if ctx.profile['session'] == 'wayland' else ['python3', '-c', WATCH_X11], name='clipboard-watch')
    return lambda: ctx.shell('cat ' + shlex.quote(scope.root) + '/clipboard-*.log')['stdout'].split()


@contextlib.contextmanager
def _read_again_and_again(ctx, turn):
    """The digest of each text on the clipboard meanwhile, where wl-paste cannot watch it: GNOME, and Kubuntu 26.04 (2026-12-23: not even
    the list that was on it was heard of). Reading takes the keyboard for a moment on GNOME, so it goes on only while nothing is typed."""
    if ctx.profile['session'] != 'wayland' or not ('gnome' in ctx.desktop or ctx.desktop.startswith('kubuntu')):
        yield
        return
    scope, reader = ctx._fixture_manager.scope, shlex.join(ctx._clipboard_reader()[0])
    reading = scope.launch(['sh', '-c', 'while :; do now=$(LC_ALL=C timeout 2 ' + reader + ' 2>/dev/null) && [ "$now" != "$old" ] && '
                            'printf %s "$now" | sha256sum && old=$now; sleep .2; done'], name='clipboard-read-%d' % turn)
    try:
        yield
        time.sleep(1.5)     # the last link is copied a moment after its file is there
    finally:
        scope.stop(reading)


@recipe('capture.link-format', needs=OUTPUT, timeout=300, red=in_turn.red)
@in_turn.check
def capture_link_format(ctx):
    """Each link format: the clipboard holds exactly that text for the uploaded picture."""
    _output_page(ctx)
    forms, turn = {'markdown': '![{0}]({1})', 'html': '<img src="{1}" alt="{0}">', 'link': '{1}'}, iter(range(1, 20))
    for index, form, other in ((1, 'markdown', 'link'), (2, 'html', 'link'), (0, 'link', 'html')):
        choose(ctx, 'linkFormat', index)
        saved(ctx, 'preferences.linkFormat', form, 4)

        def seen():
            n = next(turn)
            item = _upload(ctx, _files(ctx, 'form%d' % n, **{'picture%d__png' % n: n}))['items'][0]
            time.sleep(1)
            in_turn.found(ctx, chosen=form, on_the_clipboard=settings.clipboard_text(ctx).replace(item['link'], 'THE LINK').replace(item['artifact']['name'], 'THE NAME'))
            _clipboard_is(ctx, forms[form].format(item['artifact']['name'], item['link']), 'the clipboard holds the link as ' + form)
        in_turn.setting(ctx, {'preferences': {'linkFormat': other}}, seen, shows='the clipboard holds the link as ' + form)
        ctx.frame('format-' + form, window='settings')
    in_turn.end(ctx)


# --- Where the copies go

@recipe('capture.keep-copies', needs=OUTPUT, timeout=300, red=in_turn.red)
@in_turn.check
def capture_keep_copies(ctx):
    """Off: an upload leaves no file in the folder. On: the same file is there."""
    _output_page(ctx)
    root, turn, found = get(ctx)['document']['archive']['root'], iter(range(1, 20)), []
    for keep in (False, True):
        live_click(ctx, 'keepUploadCopies')
        saved(ctx, 'archive.keepUploads', keep, 4)

        shows = 'a copy of the upload is ' + ('kept' if keep else 'not kept') + ' in the folder'

        def seen():
            n = next(turn)
            source, before = _files(ctx, 'keep%d' % n, **{'copy%d__png' % n: n})[0], _tree(ctx, root)
            item = _upload(ctx, [source])['items'][0]
            time.sleep(2)
            files = sorted(_tree(ctx, root) - before)
            disk, served = _digests(ctx, [source, *files], [item['link']])
            same = set(disk.values()) == set(served.values())
            found.append({'Keep a local copy': keep, 'copies in the folder': len(files), 'the server and every copy hold the bytes of the file': same})
            in_turn.keep(ctx, found)
            ctx.expect(len(files) == keep, shows)
            ctx.expect(same, 'the server and the disk hold the bytes of the file')
        in_turn.setting(ctx, {'archive': {'keepUploads': not keep}}, seen, shows=shows)
        ctx.frame('copies-' + ('on' if keep else 'off'), window='settings')
    in_turn.end(ctx)


def _recording(ctx):
    """A short recording of a part of the screen, uploaded from its review."""
    from tools.lab.surface_driver.fixtures.uploads import track
    from .selectors import _inspect
    patch(ctx, {'actions': {'record': {'destination': 'upload', 'profileId': ctx.fixture('diagnostics-upload').profileId}}})
    rid = call(ctx, 'recording.prepare', {'target': {'kind': 'region', 'rect': [200, 200, 320, 240]}, 'format': 'mp4', 'codec': 'h264', 'fps': 15,
                                          'audio': {'system': False}})['recordingId']
    track(ctx._fixture_manager.scope, 'recording.cancel', rid)
    state = lambda wanted: ctx.wait(lambda: (s if (s := _inspect(ctx, rid))['state'] == wanted else None), 'the recording is ' + wanted, timeout=30)
    state('ready')
    call(ctx, 'recording.start', {'id': rid})
    ctx.wait(lambda: _inspect(ctx, rid)['durationUs'] >= 2_000_000, 'two seconds are recorded', timeout=20)
    call(ctx, 'recording.stop', {'id': rid})
    revision = state('reviewing')['edit']['revision']
    done = _finished(ctx, call(ctx, 'recording.upload', {'id': rid, 'revision': revision})['operationId'])
    ctx.view('ui.show', {'view': 'settings'})
    return done


OPENS = '''import json, shutil, subprocess, sys
def opens(path):
    """A picture is read to its last row, a recording to its last frame."""
    if path.endswith('.png'):
        from PIL import Image
        try:
            Image.open(path).load()
            return True
        except (OSError, SyntaxError):
            return False
    done = subprocess.run([shutil.which('ffmpeg-full') or 'ffmpeg', '-v', 'error', '-i', path, '-f', 'null', '-'], capture_output=True)
    return done.returncode == 0 and not done.stderr
print(json.dumps([opens(path) for path in sys.argv[1:]]))
'''


@recipe('capture.archive-root', needs=OUTPUT, timeout=600, red=in_turn.red)
@in_turn.check
def archive_root(ctx):
    """A new folder is typed in: uploaded files, a screenshot, a recording and copied text are saved there, and nothing in the old folder."""
    opened(ctx, 4, fixture='diagnostics-upload', keep_output=False)
    ctx._fixture_manager.scope.initialize()
    frame(ctx, 'before', 4)
    ctx.expect(get(ctx)['document']['archive']['keepUploads'] is True, 'local copies are on in the profile this check starts with')
    old = get(ctx)['document']['archive']['root']
    new = ctx._fixture_manager.scope.root + '/new folder'
    replace(ctx, 'archiveRoot', new)
    saved(ctx, 'archive.root', new, 4)
    ctx.frame('typed', window='settings')
    listed = lambda folder: set(ctx.shell('cd ' + shlex.quote(folder) + ' 2>/dev/null && find . -type f')['stdout'].split('\n')) - {''}

    def goes_there(what, make, count=1):
        """MAKE gives the contents that the new files must have, as digests, or None where nobody knows them: then the file must open as what it is."""
        def seen():
            before = listed(old), listed(new)
            wanted = make()
            new_files = [listed(folder) - was for folder, was in zip((old, new), before)]
            more = [sorted(name.rsplit('.')[-1].upper() for name in names) for names in new_files]
            paths = [new + name[1:] for name in sorted(new_files[1])]
            whole = sorted(_digests(ctx, paths)[0].values()) == sorted(wanted) if wanted else all(json.loads(_script(ctx, OPENS, *paths)))
            in_turn.found(ctx, made=what, new_files_in_the_old_folder=more[0], new_files_in_the_new_folder=more[1], they_are_whole=bool(paths) and whole)
            ctx.expect(not more[0] and len(more[1]) == count, what + ' in the new folder and not in the old one')
            ctx.expect(whole, what + ' saved whole')
        in_turn.setting(ctx, {'archive': {'root': old}}, seen, shows=what + ' in the new folder and not in the old one')
    turn = iter(range(1, 20))

    def files():
        n = next(turn)
        paths = _files(ctx, 'in%d' % n, moved__png=n, moved__mp4=n, moved__txt=n, moved__bin=n)
        _upload(ctx, paths)
        return list(_digests(ctx, paths)[0].values())

    def text():
        words = 'synthetic text %d' % next(turn)
        write_clipboard(ctx, words)
        _invoke(ctx, 'clipboard')
        return [sha256(words.encode()).hexdigest()]
    goes_there('uploaded files are', files, 4)
    goes_there('a screenshot is', lambda: _invoke(ctx, 'desktop') and None)
    goes_there('a recording is', lambda: _recording(ctx) and None)
    goes_there('copied text is', text)
    there = listed(old)
    live_click(ctx, 'archiveRoot')
    ctx.frame('after', window='settings')
    time.sleep(3)
    ctx.expect(listed(old) == there, 'nothing comes to the old folder later either')
    in_turn.end(ctx)


@recipe('capture.category-folders', needs=OUTPUT, timeout=420, red=in_turn.red)
@in_turn.check
def category_folders(ctx):
    """Each kind of file has its own folder, and a file of each kind is saved in it."""
    _output_page(ctx)
    ctx.expect(get(ctx)['document']['archive']['keepUploads'] is True, 'local copies are on')
    base, root, found = ctx._fixture_manager.scope.root + '/sorted/', get(ctx)['document']['archive']['root'], []
    live_click(ctx, 'categoryFoldersToggle')
    ctx.use_catalog('settings', 'settings-category-folders')
    for category in KINDS:
        replace(ctx, 'folder' + category.title(), base + category)
        saved(ctx, 'archive.folders.' + category, base + category, 4)
    frame(ctx, 'after', 4)
    turn = iter(range(1, 20))
    for category, ending in zip(KINDS, ('png', 'mp4', 'txt', 'bin')):
        shows = 'a file of the kind ' + category + ' is saved in its folder, with the same bytes'

        def seen():
            n = next(turn)
            source, before = _files(ctx, 'kind%d' % n, **{'file%d__%s' % (n, ending): n})[0], _tree(ctx, base, root)
            _upload(ctx, [source])
            time.sleep(2)
            new = sorted(_tree(ctx, base, root) - before)
            disk, _ = _digests(ctx, [source, *new])
            right = [path for path in new if path.startswith(base + category + '/')]
            found.append({'kind': category, 'new files in its own folder': len(right), 'new files anywhere': len(new), 'same bytes': bool(new) and set(disk.values()) == {disk[source]}})
            in_turn.keep(ctx, found)
            ctx.expect(len(new) == len(right) == 1 and disk[source] and disk[new[0]] == disk[source], shows)
        in_turn.setting(ctx, {'archive': {'folders': {category: None}}}, seen, shows=shows)
    collapse(ctx, 'categoryFoldersToggle')
    in_turn.end(ctx)


# --- Names

@recipe('capture.naming', needs=OUTPUT, timeout=900, red=in_turn.red)
@in_turn.check
def naming(ctx):
    """Every naming mode, every choice for a name that is taken, and each of the four patterns, by the names that come out."""
    _output_page(ctx)
    collapse(ctx, 'categoryFoldersToggle')
    default, turn, found = get(ctx)['document']['naming'], iter(range(1, 60)), []

    def told(what, **seen):   # in words: the driver keeps the names of uploaded files out of the record
        found.append({what: {name.replace('_', ' '): value for name, value in seen.items()}})
        in_turn.keep(ctx, found)

    def original():
        n = next(turn)
        name = _name(_upload(ctx, _files(ctx, 'o%d' % n, **{'holiday%d__png' % n: n})))
        told('Original', the_upload_has_the_name_of_the_file=name == 'holiday%d.png' % n)
        ctx.expect(name == 'holiday%d.png' % n, 'Original keeps the name of the file')
    in_turn.look(ctx, lambda: patch(ctx, {'naming': {'mode': 'generated'}}), original, lambda: patch(ctx, {'naming': {'mode': 'original'}}),
                 shows='Original keeps the name of the file')

    # A name that is taken: the second file has the same name and other bytes.
    server = ctx.fixture('loopback-s3').endpoint
    kept = {'overwrite': 'Overwrite puts the new file under the same link',
            'rename': 'Rename leaves the first file alone and uploads the second under another name',
            'skip': 'Skip leaves the first file alone and uploads nothing'}

    def taken(policy):
        n = next(turn)
        first = _upload(ctx, _files(ctx, 'first%d' % n, **{'same%d__png' % n: n}))['items'][0]
        source = _files(ctx, 'second%d' % n, **{'same%d__png' % n: n + 100})[0]
        before, held = _digests(ctx, [], [first['link']])[1], _held(ctx, server)
        item = _upload(ctx, [source], state=None)['items'][0]
        more = _held(ctx, server) - held
        disk, served = _digests(ctx, [source], [first['link'], *([item['link']] if item.get('link') else [])])
        told(policy, the_second_file=item['uploadStatus'], new_files_on_the_server=len(more), its_link='none' if not item.get('link') else 'the first one' if item['link'] == first['link'] else 'another one',
             the_first_link_gives='the second file' if served[first['link']] == disk[source] else 'the first file' if served[first['link']] == before[first['link']] else 'something else')
        if policy == 'overwrite':
            ctx.expect(item['link'] == first['link'] and served[first['link']] == disk[source], kept[policy])
        elif policy == 'rename':
            ctx.expect(served[first['link']] == before[first['link']] and item['link'] != first['link'] and served[item['link']] == disk[source], kept[policy])
        else:
            ctx.expect(served[first['link']] == before[first['link']] and not more, kept[policy])
    for index, policy, other in ((1, 'skip', 'rename'), (2, 'overwrite', 'rename'), (0, 'rename', 'overwrite')):
        choose(ctx, 'collisionPolicy', index)
        saved(ctx, 'naming.collisionPolicy', policy, 4)
        in_turn.setting(ctx, {'naming': {'collisionPolicy': other}}, lambda: taken(policy), shows=kept[policy])
        ctx.frame('taken-' + policy, window='settings')
    choose(ctx, 'namingMode', 1)
    saved(ctx, 'naming.mode', 'generated', 4)

    def generated():
        name = _name(_upload(ctx, _files(ctx, 'g%d' % next(turn), holiday__png=next(turn))))
        told('Generated', the_name_of_the_file_is_in_it='holiday' in name, letters=len(name), ends_with_png=name.endswith('.png'))
        ctx.expect(name.endswith('.png') and 'holiday' not in name and len(name) > 8, 'Generated gives the file a made-up name')
    in_turn.setting(ctx, {'naming': {'mode': 'original'}}, generated, shows='Generated gives the file a made-up name')
    ctx.frame('generated', window='settings')
    choose(ctx, 'namingMode', 2)
    saved(ctx, 'naming.mode', 'template', 4)
    for key, pattern in PATTERNS.items():
        replace(ctx, key, pattern)
        saved(ctx, 'naming.' + key, pattern, 4)
    frame(ctx, 'after', 4)
    day = ctx.shell('date +%Y-%m-%d')['stdout'].strip()

    def picture():
        copied = _files(ctx, 'copied%d' % next(turn), copied__png=next(turn))[0]
        # wl-copy and xclip both take -t.
        breaks._done(ctx, ctx.profile['settings']['clipboard_write_command'] + ' -t image/png < ' + shlex.quote(copied) + ' > /dev/null 2>&1')
        return _invoke(ctx, 'clipboard')

    def text():
        write_clipboard(ctx, 'synthetic text %d' % next(turn))
        return _invoke(ctx, 'clipboard')
    # A name that is taken gets a number after it, so only the beginning counts from the second time on.
    for key, what, start, ending, make in (
            ('fileTemplate', 'files', 'file-holiday-' + day, '.png', lambda: _upload(ctx, _files(ctx, 'p%d' % next(turn), holiday__png=next(turn)))),
            ('captureTemplate', 'captures', 'capture-' + day, '.png', lambda: _invoke(ctx, 'desktop')),
            ('textTemplate', 'text', 'text-' + day, '.txt', text), ('imageTemplate', 'pictures', 'image-' + day, '.png', picture)):
        def seen():
            name = _name(make())
            told('Custom pattern for ' + what, begins_as_the_pattern_says=name.startswith(start), then_comes=name[len(start):-len(ending)] if name.startswith(start) else 'something else', ends_with=name.rsplit('.', 1)[-1])
            ctx.expect(name.startswith(start) and name.endswith(ending) and re.fullmatch(r'(?:[-_ (]*\d+\)?)?', name[len(start):-len(ending)]) is not None,
                       'the pattern for ' + what + ' gives the name')
        in_turn.setting(ctx, {'naming': {key: default.get(key)}}, seen, shows='the pattern for ' + what + ' gives the name')
    in_turn.end(ctx)


def _held(ctx, server):
    """The names of the files that the server was sent, as the server tells."""
    names = {event['object'] for event in json.loads(_script(ctx, ASKED, server)) if event['method'] in ('PUT', 'POST')}
    ctx.expect(names, 'the server tells what it was sent')
    return names


PATTERNS = {'fileTemplate': 'file-{name}-{yyyy}-{MM}-{dd}.{ext}', 'captureTemplate': 'capture-{yyyy}-{MM}-{dd}.{ext}',
            'imageTemplate': 'image-{yyyy}-{MM}-{dd}.{ext}', 'textTemplate': 'text-{yyyy}-{MM}-{dd}.{ext}'}


def _name(operation):
    item = operation['items'][0]
    return (item.get('link') or item['local']['path']).rsplit('/', 1)[-1]


def _invoke(ctx, action):
    return _finished(ctx, call(ctx, 'action.invoke', {'action': action})['operationId'])


# --- What is kept, and for how long

AGED = '''import json, os, sqlite3, sys
from datetime import datetime, timedelta, timezone
from pathlib import Path
ages = json.loads(sys.argv[1])
base = Path(sys.argv[2], 'putgd', 'history.sqlite').resolve()
assert not base.is_relative_to(Path.home() / '.local')
db = sqlite3.connect(base, timeout=10)
for operation, days in ages.items():
    created = (datetime.now(timezone.utc) - timedelta(days=days, minutes=5)).strftime('%Y-%m-%dT%H:%M:%S.000Z')
    data = json.loads(db.execute('SELECT data FROM operations WHERE id=?', (operation,)).fetchone()[0])
    data['created'] = created
    db.execute('UPDATE operations SET data=? WHERE id=?', (json.dumps(data, separators=(',', ':')).encode(), operation))
    db.execute('UPDATE history SET created=? WHERE operation_id=?', (created, operation))
db.commit()
'''


def _refused(ctx, done):
    """The upload of every file failed: the operation ran, so it ends as partial, and each file says failed."""
    ctx.note('ended as ' + done['state'] + ': ' + ', '.join(item['uploadStatus'] for item in done['items']))
    ctx.expect(done['state'] == 'partial' and [item['uploadStatus'] for item in done['items']] == ['failed'] * len(done['items']),
               'the upload failed')
    return done


def _tree(ctx, *folders):
    """Every file in these folders, whatever its name."""
    return set(ctx.shell('find ' + ' '.join(map(shlex.quote, folders)) + ' -type f 2>/dev/null')['stdout'].split('\n')) - {''}


def _uploads_fail(ctx):
    """The server goes away, and no local copy is kept."""
    patch(ctx, {'archive': {'keepUploads': False}})
    breaks.server_stops(ctx)


def _data(ctx):
    """The data folder of the running put.gd; a fixture may have given it its own."""
    return ctx._fixture_manager.scope._environment.get('XDG_DATA_HOME', ctx.target.root + '/data')


def _start_again(ctx, ages=None):
    """Quit put.gd, make some uploads older while it is closed, and start it again."""
    ctx._fixture_manager.scope.restart({}, before=(lambda: _script(ctx, AGED, json.dumps(ages), _data(ctx))) if ages else None)


def _listed(ctx):
    return {row['operationId'] for row in call(ctx, 'history.list', {'limit': 100})['records']}


@recipe('advanced.history-retention', needs=OUTPUT, timeout=900, red=in_turn.red)
@in_turn.check
def advanced_history_retention(ctx):
    """Uploads of 10, 60, 200 and 500 days: each choice removes exactly those that are too old; Forever keeps even one of 900 days."""
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    made = {days: _upload(ctx, _files(ctx, 'd' + str(days), **{'d%d__txt' % days: days}))['id'] for days in (10, 60, 200, 500)}
    # After a start the saved login stays locked unless this is on, and one upload is made after a start.
    patch(ctx, {'preferences': {'unlockCredentialsAtStartup': True}})
    unlocked = lambda: ctx.call('setup.credentialHint', {'profileId': get(ctx)['document']['captureDefaults']['profileId'],
                                'expectedRevision': get(ctx)['metadata']['observedRevision']})['available']
    very_old, turn, found = [], iter(range(1, 20)), []
    for index, limit, left in ((3, 365, (10, 60, 200)), (2, 90, (10, 60)), (1, 30, (10,)), (0, None, (10,))):
        opened(ctx, 3, fixture='diagnostics-upload')
        choose(ctx, 'historyRetentionChoice', index)
        saved(ctx, 'retention.historyRetentionDays', limit, 3)
        frame(ctx, 'days-' + str(limit), 3)

        shows = 'with the limit %s days History keeps exactly the right items' % limit

        def seen():
            ages, n = {made[d]: d for d in made}, 0
            if limit is None:
                n = next(turn)
                ctx.wait(unlocked, 'after the start the saved login is unlocked', timeout=15)
                very_old[:] = [_upload(ctx, _files(ctx, 'old%d' % n, **{'old%d__txt' % n: n}))['id']]
                ages[very_old[0]] = 900
            _start_again(ctx, ages)
            wanted = {made[d] for d in left} | set(very_old)
            names = {**{identity: days for days, identity in made.items()}, **dict.fromkeys(very_old, 900)}
            called = {**{made[d]: 'd%d.txt' % d for d in made}, **dict.fromkeys(very_old, 'old%d.txt' % n if very_old else '')}
            rows = []

            def right():
                """The rows on the screen, and what put.gd holds."""
                rows[:] = history._listed_names(ctx)
                return _listed(ctx) == wanted and len(rows) == len(wanted) and all(sum(called[i] in row for row in rows) == 1 for i in wanted)
            history._open(ctx)
            try:
                in_turn.stays(ctx, right, shows)
            finally:
                found.append({'keep history for, in days': limit, 'ages in days still in History': sorted(names.get(i, 0) for i in _listed(ctx)),
                              'ages in days of the rows on the screen': sorted(names[i] for i in called if any(called[i] in row for row in rows)), 'rows on the screen': len(rows)})
                in_turn.keep(ctx, found)
            ctx.frame('history-' + str(limit), window='history')
        in_turn.setting(ctx, {'retention': {'historyRetentionDays': 365 if limit is None else None}}, seen, shows=shows)
    opened(ctx, 3, fixture='diagnostics-upload')
    frame(ctx, 'after', 3)
    in_turn.end(ctx)


@recipe('advanced.recent-limit', needs=OUTPUT, timeout=300, red=in_turn.red)
@in_turn.check
def recent_limit(ctx):
    """With five uploads, a limit of 3 lists the newest three and a limit of 100 lists all."""
    opened(ctx, 3, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    made, found = [_upload(ctx, _files(ctx, 'r' + str(n), **{'r%d__txt' % n: n}))['id'] for n in range(5)], []
    for value, other, wanted in ((3, 100, made[2:]), (100, 3, made)):
        replace(ctx, 'recentActivityLimit', str(value))
        saved(ctx, 'retention.recentActivityLimit', value, 3)

        shows = 'the recent list holds exactly the newest %d' % len(wanted)

        def seen():
            recent = lambda: [o['id'] for o in call(ctx, 'operation.recent')['operations'] if value == 3 or o['id'] in made]
            try:
                in_turn.stays(ctx, lambda: sorted(recent()) == sorted(wanted), shows)
            finally:
                found.append({'items in recent list': value, 'uploads listed, 1 is the oldest': sorted(made.index(i) + 1 for i in recent() if i in made)})
                in_turn.keep(ctx, found)
        in_turn.setting(ctx, {'retention': {'recentActivityLimit': other}}, seen, shows=shows)
        ctx.frame('limit-' + str(value), window='settings')
    in_turn.end(ctx)


# --- Hotkeys, pressed for real

HOTKEYS = {'region': 'Ctrl+Alt+Shift+F2', 'window': 'Ctrl+Alt+Shift+F3', 'desktop': 'Ctrl+Alt+Shift+F4',
           'clipboard': 'Ctrl+Alt+Shift+F5', 'edit': 'Ctrl+Alt+Shift+F6', 'record': 'Ctrl+Alt+Shift+F7'}


def _operations(ctx):
    return {o['id'] for o in call(ctx, 'operation.recent')['operations']}


def _press_starts(ctx, action, chord):
    """Press the chord on the desktop: put.gd starts this action. End it again."""
    before = _operations(ctx)
    ctx.key_drawn(chord, 0, lambda image: True)
    started = []

    def right():
        started[:] = [o for o in call(ctx, 'operation.recent')['operations'] if o['id'] not in before]
        return [o['action'] for o in started] == [action]
    try:
        ctx.wait(right, chord + ' starts ' + action, timeout=8)
    finally:
        in_turn.found(ctx, pressed=chord, it_starts=[o['action'] for o in started])
    if action in ('region', 'edit', 'record'):
        time.sleep(1)
        ctx.frame('started-' + action)
        history._end(ctx, started[0]['id'])
    _finished(ctx, started[0]['id'], state=None)


def _press_does_nothing(ctx, chord):
    before = _operations(ctx)
    ctx.key_drawn(chord, 0, lambda image: True)
    time.sleep(2)
    started = [o for o in call(ctx, 'operation.recent')['operations'] if o['id'] not in before]
    for operation in started:   # a red run goes on after this
        if operation['action'] in ('region', 'edit', 'record'):
            history._end(ctx, operation['id'])
        _finished(ctx, operation['id'], state=None)
    in_turn.found(ctx, pressed=chord, it_starts=[o['action'] for o in started])
    ctx.expect(not started, chord + ' starts nothing')


def _hotkeys_page(ctx):
    opened(ctx, 2)
    write_clipboard(ctx, 'synthetic text')
    frame(ctx, 'before', 2)
    patch(ctx, {'actions': {action: {'shortcut': ''} for action in HOTKEYS}})


def _keycap(action):
    return 'record' + action.title() + 'Shortcut'


def _record(ctx, action, chord):
    """Click the keycap and press the chord, as a person does."""
    live_click(ctx, _keycap(action))
    ctx.wait(lambda: settings.recording(ctx, action), 'the keycap waits for a chord')
    ctx.keys(chord)
    saved(ctx, 'actions.' + action + '.shortcut', chord, 2)
    settings.binding(ctx, action, chord)


def _back_in_settings(ctx):
    ctx.view('ui.show', {'view': 'settings'})
    ctx.wait(lambda: settings.page(ctx) == 'Shortcuts', 'the Hotkeys page is open')


def _waits(ctx, action):
    live_click(ctx, _keycap(action))
    ctx.wait(lambda: settings.recording(ctx, action), 'the keycap waits for a chord')


def _set_behind(ctx, action, chord):
    """The hotkey changes behind the page, and the desktop knows it."""
    patch(ctx, {'actions': {action: {'shortcut': chord}}})
    if chord:
        settings.binding(ctx, action, chord)
    else:
        _unbound(ctx, action)


def _unbound(ctx, action):
    ctx.wait(lambda: not settings.shortcut_status(ctx)['bindings'].get(action, {}).get('bound'), 'the desktop gives the chord back')
    time.sleep(1)


def _still_starts(ctx, action, chord):
    """The chord starts its action. Red: the hotkey is gone although the page showed it."""
    in_turn.look(ctx, lambda: _set_behind(ctx, action, ''), lambda: _press_starts(ctx, action, chord),
                 lambda: _set_behind(ctx, action, chord), shows=chord + ' starts ' + action)
    _back_in_settings(ctx)


def _recording_ends(ctx, action, do, what):
    def ended():
        try:
            ctx.wait(lambda: not settings.recording(ctx, action), action + ': ' + what, timeout=5)
        finally:
            in_turn.found(ctx, keycap=action, still_waits_for_a_chord=settings.recording(ctx, action))
    in_turn.act(ctx, do, ended, shows=action + ': ' + what)


@recipe('shortcuts-page.record', timeout=600, red=in_turn.red)
@in_turn.check
def shortcut_recording(ctx):
    """Every keycap records a chord that then starts its action; a second click cancels and the old chord still works."""
    _hotkeys_page(ctx)
    for action, chord in HOTKEYS.items():
        _record(ctx, action, chord)
        _waits(ctx, action)
        _recording_ends(ctx, action, lambda: live_click(ctx, _keycap(action)), 'a second click cancels')
        saved(ctx, 'actions.' + action + '.shortcut', chord, 2)
        frame(ctx, 'after-' + action, 2)
        _still_starts(ctx, action, chord)
    in_turn.end(ctx)


def _gone(ctx, action, chord, remove):
    _record(ctx, action, chord)
    _press_starts(ctx, action, chord)
    _back_in_settings(ctx)
    remove()
    saved(ctx, 'actions.' + action + '.shortcut', '', 2)
    _unbound(ctx, action)
    frame(ctx, 'after-' + action, 2)
    # Red: the page is empty, and the chord still starts it.
    in_turn.look(ctx, lambda: _set_behind(ctx, action, chord), lambda: _press_does_nothing(ctx, chord), lambda: _set_behind(ctx, action, ''),
                 shows=chord + ' starts nothing')
    _back_in_settings(ctx)
    # A keycap that still recorded would have taken that press for itself.
    ctx.expect(not settings.recording(ctx, action) and settings.persisted(ctx)['actions'][action]['shortcut'] == '', action + ': the keycap is still empty after the press')


@recipe('shortcuts-page.clear', timeout=600, red=in_turn.red)
@in_turn.check
def shortcut_clear(ctx):
    """✕ beside the keycap of six actions: the chord started its action before, and starts nothing after."""
    _hotkeys_page(ctx)
    for action, chord in HOTKEYS.items():
        _gone(ctx, action, chord, lambda: live_click(ctx, 'clear' + action.title() + 'Shortcut'))
    in_turn.end(ctx)


@recipe('shortcuts-page.key-backspace', timeout=600, red=in_turn.red)
@in_turn.check
def shortcut_backspace(ctx):
    """Backspace while a keycap records, for six actions: the chord started its action before, and starts nothing after."""
    _hotkeys_page(ctx)
    for action, chord in HOTKEYS.items():
        def erase():
            _waits(ctx, action)
            _recording_ends(ctx, action, lambda: ctx.keys('Backspace'), 'Backspace ends the recording')
        _gone(ctx, action, chord, erase)
    in_turn.end(ctx)


@recipe('shortcuts-page.key-esc', timeout=600, red=in_turn.red)
@in_turn.check
def shortcut_escape(ctx):
    """Esc while a keycap records, for six actions: nothing changes, and the chord it had still starts its action."""
    _hotkeys_page(ctx)
    for action, chord in HOTKEYS.items():
        _record(ctx, action, chord)
        _waits(ctx, action)
        _recording_ends(ctx, action, lambda: ctx.keys('Esc'), 'Esc ends the recording')
        saved(ctx, 'actions.' + action + '.shortcut', chord, 2)
        frame(ctx, 'after-' + action, 2)
        _still_starts(ctx, action, chord)
    in_turn.end(ctx)


def _row(ctx, action):
    """What the page shows beside this keycap."""
    return next(row for row in call(ctx, 'ui.hotkeys', {'action': 'inspect'})['rows'] if row['action'] == action)


@contextlib.contextmanager
def _alt_gr(ctx):
    """The right Alt key is AltGr, as on a German keyboard and most others outside the US."""
    german = ctx.fixture('shortcut-keyboard-layout', layout='de')
    try:
        yield
    finally:
        german.restore()


@recipe('shortcuts-page.chord', timeout=300, red=in_turn.red)
@in_turn.check
def shortcut_chord(ctx):
    """While a keycap records: a chord counts once every key is up, a second key beside it doesn't count, Shift with a digit keeps the digit, and AltGr is refused."""
    _hotkeys_page(ctx)
    stored = lambda: settings.persisted(ctx)['actions']['desktop']['shortcut']

    def kept(chord):
        words = 'the hotkey is saved as ' + chord
        try:
            ctx.wait(lambda: stored() == chord and not settings.recording(ctx, 'desktop'), words, timeout=6)
        finally:
            in_turn.found(ctx, the_file_has=stored(), the_keycap_shows=_row(ctx, 'desktop')['shownKey'])

    def refused(words, before):
        try:
            ctx.wait(lambda: _row(ctx, 'desktop')['bindingNote'] == words, 'the page says: ' + words, timeout=6)
        finally:
            in_turn.found(ctx, the_page_says=_row(ctx, 'desktop')['bindingNote'], the_file_has=stored())
        ctx.expect(stored() == before and settings.recording(ctx, 'desktop'), 'nothing is saved, and the keycap still waits')

    # Red: each is looked at before the step that brings it.
    _waits(ctx, 'desktop')
    with contextlib.ExitStack() as held:
        held.enter_context(ctx.held_keys('Ctrl', 'Shift'))
        ctx.keys('K')
        ctx.wait(lambda: _row(ctx, 'desktop')['key'] == 'Ctrl+Shift+K' or 'K' in _row(ctx, 'desktop')['shownKey'], 'the keycap shows the chord')
        time.sleep(1)
        ctx.expect(stored() == '' and settings.recording(ctx, 'desktop'), 'nothing is saved while Ctrl and Shift are still down')
        in_turn.act(ctx, held.close, lambda: kept('Ctrl+Shift+K'), shows='the hotkey is saved as Ctrl+Shift+K')
    _still_starts(ctx, 'desktop', 'Ctrl+Shift+K')

    second = 'Press one key with optional modifiers.'
    _waits(ctx, 'desktop')
    with contextlib.ExitStack() as held:
        held.enter_context(ctx.held_keys('Ctrl', 'Shift', 'J'))
        in_turn.act(ctx, lambda: held.enter_context(ctx.held_keys('H')), lambda: refused(second, 'Ctrl+Shift+K'), shows='the page says: ' + second)
        ctx.frame('two-keys')
    time.sleep(1)
    ctx.expect(stored() == 'Ctrl+Shift+K' and settings.recording(ctx, 'desktop'), 'nothing is saved when the two keys come up')
    # Red: the keycap still has the first chord.
    in_turn.act(ctx, lambda: ctx.keys('Ctrl+Shift+2'), lambda: kept('Ctrl+Shift+2'), shows='the hotkey is saved as Ctrl+Shift+2')
    _still_starts(ctx, 'desktop', 'Ctrl+Shift+2')

    # Neither Xorg nor Qt on Wayland (QXkbCommon::modifiers) tells put.gd about AltGr, only the character: the keycap refuses the euro sign without
    # Ctrl, Alt or Meta. The words for AltGr itself, "That key can't be a hotkey.", are there only until the E is pressed.
    level = 'Add Ctrl, Alt or Meta to €.'
    with _alt_gr(ctx):
        _back_in_settings(ctx)
        _waits(ctx, 'desktop')
        in_turn.act(ctx, lambda: ctx.keys('AltGr+E'), lambda: refused(level, 'Ctrl+Shift+2'), shows='the page says: ' + level)
        ctx.frame('alt-gr')
        ctx.keys('Esc')
        ctx.wait(lambda: not settings.recording(ctx, 'desktop'), 'Esc ends the recording')
    ctx.expect(stored() == 'Ctrl+Shift+2', 'the hotkey is the one from before')
    in_turn.end(ctx)


# --- How the desktop looks while an area is chosen

@recipe('capture.region-mode', timeout=300, red=in_turn.red)
@in_turn.check
def capture_region_mode(ctx):
    """The page changes while an area is chosen: Screenshot first goes on showing it as it was just before, Live desktop shows it as it is now."""
    opened(ctx, 1)
    frame(ctx, 'before', 1)
    for index, mode, other, shows in ((1, 'screenshot_first', 'live', 'the screen stands still while an area is chosen'),
                                      (0, 'live', 'screenshot_first', 'the screen keeps moving while an area is chosen')):
        ctx.view('ui.show', {'view': 'settings'})
        ctx.focus('settings', raise_window=True)
        choose(ctx, 'regionSelectionMode', index)
        saved(ctx, 'preferences.regionSelectionMode', mode, 1)
        ctx.frame('chosen-' + mode, window='settings')

        def seen():
            with marker.window(ctx, full=True) as page, marker.fresh(ctx, page) as mark:
                before = mark.value
                identity = call(ctx, 'action.invoke', {'action': 'region'})['operationId']
                try:
                    try:
                        ctx.geometry('region')
                    except (RecipeBlocked, RecipeFailed):
                        ctx.frame('no-area-to-choose-' + mode)
                        raise
                    time.sleep(1)
                    after = mark.change(on_screen=False)
                    time.sleep(1.5)
                    screen = ctx.target.capture_image(0).convert('RGB')
                    ctx.frame('selecting-' + mode)
                finally:
                    history._end(ctx, identity)
                    _finished(ctx, identity, state=None)
                shown = sorted(marker.read(screen))
                in_turn.found(ctx, chosen=mode, number_on_the_page_just_before=before, number_on_the_page_now=after, numbers_on_the_screen_while_an_area_is_chosen=shown)
                if mode == 'screenshot_first':
                    ctx.expect(after not in shown, shows)
                    mark.check(screen, before)
                else:
                    ctx.expect(shown == [after], shows)
                    mark.check(screen)
        in_turn.setting(ctx, {'preferences': {'regionSelectionMode': other}}, seen, shows=shows, kept='selecting-' + mode)
        if mode == 'screenshot_first':
            # Red once more: the screen shows a picture from before the page's last change.
            in_turn.look(ctx, lambda: marker.older(ctx), seen, lambda: marker.older(ctx, False), shows=marker.MARKER)
    in_turn.end(ctx)


# --- Files kept for a retry

SAME_CONTENTS = '''import json, sys
from hashlib import sha256
from pathlib import Path
digest = lambda path: sha256(path.read_bytes()).hexdigest()
wanted = {days: Path(source) for days, source in json.loads(sys.argv[2]).items()}
sizes = {source.stat().st_size for source in wanted.values()}
found = {digest(path) for path in Path(sys.argv[1]).rglob('*') if path.is_file() and not path.is_symlink() and path.stat().st_size in sizes}
print(json.dumps({days: digest(source) in found for days, source in wanted.items()}))
'''


@recipe('advanced.failed-artifact', needs=OUTPUT, timeout=1500, red=in_turn.red)
@in_turn.check
def failed_artifact(ctx):
    """Uploads that failed 2, 10 and 20 days ago: each choice removes the kept files of exactly those that are too old. Keep forever keeps one of 100 days."""
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    _uploads_fail(ctx)
    fails = lambda days: _refused(ctx, _upload(ctx, _files(ctx, 'f' + str(days), **{'f%d__png' % days: {2: 1, 10: 2, 20: 3, 100: 4}[days]}), state=None))['id']
    made, found = {days: fails(days) for days in (2, 10, 20)}, []
    # Whole files with the contents of the upload, anywhere in put.gd's data folder: a cut-off file isn't kept, a moved one isn't gone.
    sources = {days: '%s/f%d/f%d.png' % (ctx._fixture_manager.scope.root, days, days) for days in (2, 10, 20, 100)}
    kept = lambda: {days for days, there in json.loads(_script(ctx, SAME_CONTENTS, _data(ctx), json.dumps({d: sources[d] for d in made})), object_hook=lambda o: {
        int(k): v for k, v in o.items()}).items() if there}
    ctx.expect(kept() == set(made), 'the file of each failed upload is kept')
    for index, days, there, left in ((4, 14, {2, 10, 20}, {2, 10}), (3, 7, {2, 10}, {2}), (1, 1, {2}, set()), (0, 0, {100}, {100})):
        if not days:
            made[100] = fails(100)
        opened(ctx, 3, fixture='diagnostics-upload')
        choose(ctx, 'failedArtifactChoice', index)
        saved(ctx, 'retention.failedArtifactDays', days, 3)
        frame(ctx, 'days-' + str(days), 3)
        choice = '%d days' % days if days else 'forever'
        shows = 'with the choice ' + choice + ' exactly the right files are left'

        def seen():
            before = kept()
            ctx.expect(before == there, 'before the choice ' + choice + ' every file that should be there is')
            _start_again(ctx, {made[age]: age for age in made})
            # put.gd cleans up one minute after its start.
            deadline = time.monotonic() + 72
            while time.monotonic() < deadline and (kept() != left or before == left):
                time.sleep(2)
            time.sleep(8)       # what goes a moment later is gone too
            now = kept()
            found.append({'choice': choice, 'age in days of the uploads whose file was there': sorted(before), 'and is still there': sorted(now)})
            in_turn.keep(ctx, found)
            ctx.expect(now == left, shows)
        # What a wrong choice deletes doesn't come back, so Keep forever is broken last and not made whole again.
        if days:
            in_turn.setting(ctx, {'retention': {'failedArtifactDays': 0}}, seen, shows=shows)
        else:
            in_turn.look(ctx, lambda: patch(ctx, {'retention': {'failedArtifactDays': 14}}), seen, shows=shows)
    in_turn.end(ctx)


# --- What happens at the next start

@recipe('settings.unlock-at-startup', needs=('destinations-uncached',), timeout=600, red=in_turn.red)
@in_turn.check
def unlock_at_startup(ctx):
    """On: after a start the saved login works by itself. Off: it stays locked, and an upload is refused."""
    _, profiles = destinations._open(ctx, saved_credentials=True, fixture='destinations-uncached')
    unlocked = lambda: ctx.call('setup.credentialHint', {'profileId': profiles[0]['id'],
                                'expectedRevision': get(ctx)['metadata']['observedRevision']})['available']
    call(ctx, 'settings.patch', {'patch': {'captureDefaults': {'destination': 'upload', 'profileId': profiles[0]['id']}},
                                 'expectedRevision': get(ctx)['metadata']['observedRevision']})
    turn = iter(range(1, 20))
    for wanted in (True, False):
        opened(ctx, 0, fixture='destinations-uncached')
        live_click(ctx, 'unlockCredentialsAtStartup')
        saved(ctx, 'preferences.unlockCredentialsAtStartup', wanted, 0)
        frame(ctx, 'on' if wanted else 'off', 0)
        patch(ctx, {'archive': {'keepUploads': False}})   # the notification would tell of the copy too

        def seen():
            n = next(turn)
            ctx._fixture_manager.scope.restart({})
            try:
                if wanted:
                    ctx.wait(unlocked, 'after the start the saved login is unlocked by itself', timeout=15)
                else:
                    time.sleep(8)
                    ctx.expect(not unlocked(), 'after the start the saved login stays locked')
            finally:
                # Also what a red run misses.
                in_turn.found(ctx, chosen='on' if wanted else 'off', login_unlocked_after_the_start=unlocked())
            done = _upload(ctx, _files(ctx, 'start%d' % n, **{'start%d__png' % n: n}), state='completed' if wanted else None)
            if not wanted:
                _refused(ctx, done)
            item = done['items'][0]
            in_turn.found(ctx, the_upload_then=item['uploadStatus'], it_has_a_link=bool(item.get('link')))
            ctx.expect(bool(item.get('link')) == wanted, 'an upload ' + ('works' if wanted else 'is refused'))
            ctx.expect(not (item.get('local') or {}).get('path') and not ctx.shell(
                'find ' + shlex.quote(get(ctx)['document']['archive']['root']) + ' -type f -name ' + shlex.quote('start%d*' % n))['stdout'],
                'local copies are off: no copy of the upload was saved')
        in_turn.setting(ctx, {'preferences': {'unlockCredentialsAtStartup': not wanted}}, seen,
                        shows='after the start the saved login ' + ('is unlocked by itself' if wanted else 'stays locked'))
        ctx.frame('after-' + ('on' if wanted else 'off'))
    # These words since #3070.
    _told(ctx, 'Upload failed: the saved credentials are locked in the keyring and must be unlocked in Destinations.')
    in_turn.end(ctx)


STARTED = """import json, os, shlex, subprocess, sys
from pathlib import Path
entry = Path(os.environ['XDG_CONFIG_HOME'], 'autostart', 'putgd.desktop')
if not entry.is_file():
    print('null'); sys.exit()
assert not entry.resolve().is_relative_to(Path.home() / '.config')
import gi
gi.require_version('Gio', '2.0')
from gi.repository import Gio
app = Gio.DesktopAppInfo.new_from_filename(str(entry))
print(json.dumps(app.get_commandline()), flush=True)
if sys.argv[1] == 'start':
    # What it starts must not hold this script's output open.
    for number in (0, 1, 2):
        os.dup2(os.open(os.devnull, os.O_RDWR), number)
    assert app.launch([], None)
"""


@recipe('settings.launch-at-login', needs=('app-profile',), timeout=360, red=in_turn.red)
@in_turn.check
def launch_at_login(ctx):
    """On: the desktop has a startup entry, and what it names starts put.gd. Off: the entry is gone."""
    opened(ctx, 0)
    scope = ctx._fixture_manager.scope
    entry = lambda *start: json.loads(_script(ctx, STARTED, *(start or ('look',))))
    ctx.expect(entry() is None, 'at first nothing starts put.gd at a login')

    def looked(chosen):
        time.sleep(1)
        started = entry()
        in_turn.found(ctx, chosen=chosen, what_the_startup_entry_starts=started and started.rsplit('/', 1)[-1])
        return True
    live_click(ctx, 'launchAtLogin')
    saved(ctx, 'preferences.launchAtLogin', True, 0)
    in_turn.setting(ctx, {'preferences': {'launchAtLogin': False}},
                    lambda: looked('on') and in_turn.stays(ctx, lambda: bool(entry()), 'the desktop has an entry that starts put.gd at a login'),
                    shows='the desktop has an entry that starts put.gd at a login')
    frame(ctx, 'on', 0)
    socket = 'test -S ' + shlex.quote(ctx.target.socket)
    settings_open = lambda: ctx.view('ui.show', {'view': 'settings'})

    def login():
        """As the desktop does at a login: start what the entry names. put.gd answers and shows no window."""
        before = leftovers.windows(ctx)
        if before is None:
            ctx.blocked("this desktop has no list of put.gd's windows")
        entry('start')
        ctx.wait(lambda: ctx.shell(socket)['returncode'] == 0, 'the entry starts put.gd', timeout=20)
        version = call(ctx, 'ui.snapshot')['build'].get('version')
        in_turn.found(ctx, after_the_entry_was_started_as_at_a_login='put.gd answers', its_version=version)
        ctx.expect(version, 'the put.gd that it started answers')

        def quiet():
            in_turn.found(ctx, windows_that_put_gd_opened=sorted((Counter(leftovers.windows(ctx)) - Counter(before)).elements()))
            leftovers.none_new(ctx, before)
        # Red: its Settings open at the login too.
        in_turn.look(ctx, lambda: (settings_open(), ctx.wait(lambda: leftovers.windows(ctx) != before, 'Settings are open', timeout=15)),
                     quiet, lambda: ctx.click('windowClose', window='settings'), shows='no put.gd window is left open')
        call(ctx, 'ui.quit')
        ctx.wait(lambda: ctx.shell(socket)['returncode'] != 0, 'it quits again', timeout=15)
    file = '"${XDG_CONFIG_HOME:?}"/autostart/putgd.desktop'
    change = lambda command: ctx.expect(ctx.shell(command)['returncode'] == 0, 'the entry is changed')
    # Red: the entry is there, but starts something else.
    scope.restart({}, before=lambda: in_turn.look(ctx, lambda: change("cp -- %s %s.kept && sed -i 's/^Exec=.*/Exec=true/' %s" % (file, file, file)),
                                                  login, lambda: change('mv -- %s.kept %s' % (file, file)), shows='the entry starts put.gd'))
    opened(ctx, 0)
    live_click(ctx, 'launchAtLogin')
    saved(ctx, 'preferences.launchAtLogin', False, 0)
    in_turn.setting(ctx, {'preferences': {'launchAtLogin': True}}, lambda: looked('off') and in_turn.stays(ctx, lambda: entry() is None, 'the entry is gone'),
                    shows='the entry is gone')
    frame(ctx, 'off', 0)
    in_turn.end(ctx)


@recipe('settings.update-toggle', needs=('settings-update-feed',), timeout=1500, red=in_turn.red)
@in_turn.check
def update_toggle(ctx):
    """Off: the time of the check after a start passes and the update server is not asked. On: it is asked. The channel is the one of the package's repository, or the chosen one."""
    opened(ctx, 0, fixture='settings-update-feed')
    scope = ctx._fixture_manager.scope
    feed = ctx.fixture('settings-update-feed')
    if not feed.supported:
        ctx.blocked('this build does not check for updates')
    patch(ctx, {'preferences': {'updates': {'check': True}}})   # the test profile starts with it off
    ctx.wait(lambda: call(ctx, 'update.status')['nextCheckAt'], 'the time of the next check is set')
    left = lambda: float(_script(ctx, NEXT, call(ctx, 'update.status')['nextCheckAt']))
    # put.gd checks 5 to 15 minutes after a start, at random; take an early one.
    for _ in range(12):
        if left() < 420:
            break
        scope.restart({})
    due = time.monotonic() + left()
    asked = lambda: [r['channel'] for r in feed.ledger()]
    opened(ctx, 0, fixture='settings-update-feed')
    ctx.expect(not asked(), 'the server was not asked yet')
    live_click(ctx, 'checkForUpdates')
    saved(ctx, 'preferences.updates.check', False, 0)
    frame(ctx, 'off', 0)
    before = []

    def not_asked():
        while time.monotonic() < due + 10 and len(asked()) == len(before):
            time.sleep(3)
        in_turn.found(ctx, check='off', minutes_after_the_planned_time=round((time.monotonic() - due) / 60, 1), the_server_was_asked_for=asked()[len(before):])
        ctx.expect(len(asked()) == len(before), 'with the check off, the server is not asked when the time comes')

    def off_again():
        patch(ctx, {'preferences': {'updates': {'check': False}}})
        time.sleep(2)
        before[:] = asked()

    def asks_anyway():
        """put.gd's own check, as a second put.gd would make it: this one's next check keeps its time, or it would wait a day."""
        ctx.shell(' '.join('PUTGD_UPDATE_%s_URL=%s' % (name, shlex.quote(feed.url + path)) for name, path in (('FEED', ''), ('RELEASE', 'release'), ('MIRROR', 'mirror')))
                  + ' putgd-cli --check-update ' + shlex.quote(feed.channel))
    in_turn.look(ctx, asks_anyway, not_asked, off_again,
                 shows='with the check off, the server is not asked when the time comes')
    ctx.view('ui.show', {'view': 'settings'})

    def is_asked(channel, what):
        def there():
            new = asked()[len(before):]
            return channel in new if channel else new
        try:
            ctx.wait(there, what, timeout=15)
        finally:
            in_turn.found(ctx, check='on', chosen_channel=channel or 'as it was', the_server_was_asked_for=asked()[len(before):])

    def turn_on():
        live_click(ctx, 'checkForUpdates')
        saved(ctx, 'preferences.updates.check', True, 0)
    before[:] = asked()
    in_turn.act(ctx, turn_on, lambda: is_asked(None, 'with the check on, the server is asked'), shows='with the check on, the server is asked')
    if call(ctx, 'update.status')['channelSource'] == 'repository':
        _repository_channel(ctx)
    else:
        index, other = (0, 'stable') if feed.channel == 'nightly' else (1, 'nightly')
        before[:] = asked()
        in_turn.act(ctx, lambda: choose(ctx, 'updateChannel', index), lambda: is_asked(other, 'the other channel asks for its own newest version'),
                    shows='the other channel asks for its own newest version')
    frame(ctx, 'on', 0)
    in_turn.end(ctx)


def _repository_channel(ctx):
    """An installed package follows its repository: the page names that file, and shows the channel the file has."""
    from .settings_updates import _text
    said = ctx.wait(lambda: _text(ctx, 'updateChannelSource'), 'the page says where the channel comes from', timeout=10)
    named = re.fullmatch(r"Set by your system's put\.gd repository, (/etc/\S+)\.", said)
    ctx.expect(named, 'the page names the file of the repository')
    lines = ctx.shell('cat ' + shlex.quote(named[1]))['stdout'].splitlines()
    channel = next((name for name in ('stable', 'nightly') if any(
        line.startswith(('Suites:', 'baseurl=', 'Server = ')) and name in line for line in lines)), None)
    ctx.note(said + ' There: ' + str(channel))
    ctx.expect(channel and _text(ctx, 'updateChannel').lower() == channel, 'the page shows the channel of that file')


NEXT = """import sys
from datetime import datetime, timezone
print((datetime.fromisoformat(sys.argv[1].replace('Z', '+00:00')) - datetime.now(timezone.utc)).total_seconds())
"""


# --- Desktop notifications

@recipe('settings.notifications', needs=OUTPUT, timeout=300, red=in_turn.red)
@in_turn.check
def notifications(ctx):
    """Off: an upload ends and the desktop shows nothing. On: it shows Upload complete."""
    ctx.clear_screen()   # nothing from an earlier check in the pictures
    opened(ctx, 0, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    arrived = lambda: [n['summary'] for n in ctx.notifications()]    # whatever it says: off means none
    turn = iter(range(1, 20))
    for wanted in (False, True):
        ctx.view('ui.show', {'view': 'settings'})
        live_click(ctx, 'notifications')
        saved(ctx, 'preferences.notifications', wanted, 0)
        ctx.frame('switch-' + ('on' if wanted else 'off'), window='settings')

        shows = 'the desktop shows ' + ('one notification for the upload' if wanted else 'no notification')

        def seen():
            before, n = len(arrived()), next(turn)
            _upload(ctx, _files(ctx, 'notify%d' % n, **{'notify%d__png' % n: n}))
            time.sleep(5)
            new = arrived()[before:]
            in_turn.found(ctx, chosen='on' if wanted else 'off', notifications_after_the_upload=new)
            ctx.expect(new == ['Upload complete'] * wanted, shows)
        in_turn.setting(ctx, {'preferences': {'notifications': not wanted}}, seen, shows=shows)
        ctx.frame('desktop-' + ('on' if wanted else 'off'))
    in_turn.end(ctx)


# --- The diagnostics package

PACKED = '''import json, sys, zipfile
from pathlib import Path
path = Path(sys.argv[1])
if not path.is_file():
    print('null'); sys.exit()
with zipfile.ZipFile(path) as packed:
    print(json.dumps({'bad': packed.testzip(), 'names': packed.namelist(), 'empty': [i.filename for i in packed.infolist() if not i.file_size], 'told': [n for n in packed.namelist() if sys.argv[2].encode() in packed.read(n)]}))
'''
SECRET_NAME = 'holidaywithanna'


def _package_windows(ctx):
    """The package window as the desktop shows it. Its title on X11 ends in " — put.gd"; its spoken name on Wayland doesn't."""
    if ctx.profile.get('session') == 'wayland':
        return ctx.windows({'name': 'Create diagnostics package*', 'visible': True, 'showing': True})
    return ctx.windows({'title': '^Create diagnostics package'})


def _package(ctx, failed=False):
    """An upload with a name that nobody else should read, then Create… is clicked. A package tells of failed uploads only."""
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    # A banner, from here or from an earlier check, would lie over the window's buttons.
    patch(ctx, {'preferences': {'notifications': False}})
    ctx.clear_screen()
    if failed:
        _uploads_fail(ctx)
    done = _upload(ctx, _files(ctx, 'named', **{SECRET_NAME + '__png': 4}), state=None if failed else 'completed')
    if failed:
        _refused(ctx, done)
    opened(ctx, 3, fixture='diagnostics-upload')
    _package_opens(ctx)


def _package_opens(ctx):
    ctx.view('ui.show', {'view': 'settings'})
    live_click(ctx, 'createDiagnosticsPackage', after_window='diagnostics')
    ctx.use_catalog('diagnostics', '58-diagnostics-package')
    ctx.wait(lambda: (p := settings.package(ctx)).get('open') and not p.get('previewing') and not p['uploadTarget']['checking'], 'Create opens the package window', timeout=60)


def _package_saved(ctx, save=lambda ctx: settings.package_click(ctx, 'savePackage'), upload=False):
    if settings.package(ctx)['upload'] != upload:
        settings.package_click(ctx, 'uploadPackage')
    ctx.expect(settings.package(ctx)['upload'] is upload, 'the upload is ' + ('on' if upload else 'off'))
    save(ctx)
    return ctx.wait(lambda: None if (p := settings.package(ctx)).get('saving') else p.get('saved'), 'the package is saved', timeout=60)


def _packed(ctx, path):
    """What is in the ZIP on the disk, and which of its files name the upload."""
    return json.loads(_script(ctx, PACKED, path, SECRET_NAME))


def _package_closes(ctx):
    settings.package_click(ctx, 'closePackage')
    ctx.wait(lambda: not settings.package(ctx)['open'], 'the window closes')


@recipe('advanced.create-package', needs=OUTPUT, timeout=240, red=in_turn.red)
@in_turn.check
def package_create(ctx):
    """Create… opens the package window."""
    _package(ctx)
    _package_closes(ctx)
    ctx.view('ui.show', {'view': 'settings'})
    windows = lambda: _package_windows(ctx)
    in_turn.act(ctx, lambda: live_click(ctx, 'createDiagnosticsPackage', after_window='diagnostics'),
                lambda: ctx.wait(lambda: settings.package(ctx)['open'] and windows(), 'Create… opens the package window', timeout=10),
                shows='Create… opens the package window', kept=in_turn.SCREEN)
    ctx.wait(lambda: not settings.package(ctx).get('previewing'), 'the preview is ready', timeout=60)
    settings.package_frame(ctx, 'open')
    ctx.frame('open-on-the-desktop')
    _package_closes(ctx)
    in_turn.end(ctx)


@recipe('diagnostics.save', needs=OUTPUT, timeout=300, red=in_turn.red)
@in_turn.check
def package_save(ctx):
    """Save package, by click and with Return: each time a whole ZIP with the listed files, and no file names in it."""
    _package(ctx, failed=True)
    settings.package_frame(ctx, 'before')
    paths = []
    for how, save in (('a click', lambda: settings.package_click(ctx, 'savePackage')), ('Return', lambda: (ctx.focus('diagnostics'), ctx.keys('Return')))):
        if paths:
            _package_opens(ctx)
        ctx.expect(settings.package(ctx)['upload'] is False, 'the upload is off')
        listed = list(settings.package(ctx)['preview']['files'])

        def new():
            now = settings.package(ctx)
            return not now.get('saving') and now.get('saved') and now['saved']['path'] not in paths and now['saved']['path']
        paths.append(in_turn.act(ctx, save, lambda: ctx.wait(new, how + ' saves another package', timeout=15),
                                 shows=how + ' saves another package', kept=in_turn.SCREEN))
        path = shlex.quote(paths[-1])

        def whole():
            packed = _packed(ctx, paths[-1])
            in_turn.found(ctx, saved_by=how, a_whole_zip_is_on_the_disk=bool(packed) and packed['bad'] is None,
                          files_in_it=len(packed['names']) if packed else 0, files_that_the_window_listed=len(listed), empty_files_in_it=packed['empty'] if packed else 'no ZIP',
                          files_that_name_the_upload=packed['told'] if packed else 'no ZIP')
            ctx.expect(packed and packed['bad'] is None, 'the ZIP of ' + how + ' is on the disk and whole')
            ctx.expect(len(packed['empty']) < len(packed['names']), 'there is something in the files of it')
            ctx.expect(not packed['told'], 'no file in it has the name of the upload')
        in_turn.look(ctx, lambda: ctx.shell('mv -- %s %s.away' % (path, path)), whole, lambda: ctx.shell('mv -- %s.away %s' % (path, path)),
                     shows='the ZIP of ' + how + ' is on the disk and whole')

        def as_listed():
            names = _packed(ctx, paths[-1])['names']
            in_turn.found(ctx, saved_by=how, only_in_the_zip=sorted(set(names) - set(listed)), only_in_the_window=sorted(set(listed) - set(names)))
            ctx.expect(sorted(names) == sorted(listed), 'the ZIP of ' + how + ' holds exactly the files that the window listed')
        # Red: the ZIP has one file more than the window listed.
        spare = paths[-1] + '.spare'
        in_turn.look(ctx, lambda: (_copied_file(ctx, paths[-1], spare), _script(ctx, ONE_MORE, paths[-1])), as_listed, lambda: _copied_file(ctx, spare, paths[-1]),
                     shows='the ZIP of ' + how + ' holds exactly the files that the window listed')
        settings.package_frame(ctx, 'saved-by-' + how.split()[-1])
        _package_closes(ctx)
    in_turn.end(ctx)


HOLDS = '''import base64, json, sys, zipfile
from pathlib import Path
data = Path(sys.argv[2]).read_bytes()
with zipfile.ZipFile(sys.argv[1]) as packed:
    print(json.dumps([name for name in packed.namelist() if any(part in packed.read(name) for part in (data, base64.b64encode(data)))]))
'''
HIDDEN = "import sys, zipfile\nwith zipfile.ZipFile(sys.argv[1], 'a') as packed:\n    packed.write(sys.argv[2], 'attachments/0001')\n"


def _copied_file(ctx, *paths):
    ctx.expect(ctx.shell('cp -- ' + ' '.join(map(shlex.quote, paths)))['returncode'] == 0, 'the ZIP is copied')


@recipe('diagnostics.include-names', needs=OUTPUT, timeout=420, red=in_turn.red)
@in_turn.check
def package_names(ctx):
    """Include file names: the saved ZIP names the upload. The next package starts without it and doesn't."""
    _package(ctx, failed=True)
    ctx.expect(settings.package(ctx)['includeNames'] is False, 'names are left out at first')

    def click():
        settings.package_click(ctx, 'includeFileNames')
        ctx.wait(lambda: not settings.package(ctx)['previewing'], 'the preview is ready')

    source = ctx._fixture_manager.scope.root + '/named/' + SECRET_NAME + '.png'

    def zip_names(wanted, what):
        path = _package_saved(ctx)['path']
        named = _packed(ctx, path)['told']
        _package_closes(ctx)

        def no_picture():
            holds = json.loads(_script(ctx, HOLDS, path, source))
            in_turn.found(ctx, package='with names' if wanted else 'the next one', files_that_name_the_upload=named, files_that_hold_the_picture=holds)
            ctx.expect(not holds, 'the picture itself is not in the ZIP')
        ctx.expect(bool(named) is wanted, what)
        # Red: the picture lies in the ZIP under another name.
        spare = path + '.spare'
        in_turn.look(ctx, lambda: (_copied_file(ctx, path, spare), _script(ctx, HIDDEN, path, source)), no_picture, lambda: _copied_file(ctx, spare, path),
                     shows='the picture itself is not in the ZIP')
    click()
    settings.package_frame(ctx, 'names')
    in_turn.look(ctx, click, lambda: zip_names(True, 'the ZIP has the name of the upload'), lambda: (_package_opens(ctx), click()),
                 shows='the ZIP has the name of the upload')
    _package_opens(ctx)
    settings.package_frame(ctx, 'next')
    in_turn.look(ctx, click, lambda: ctx.expect(settings.package(ctx)['includeNames'] is False, 'the next package leaves names out again'), click,
                 shows='the next package leaves names out again', kept=in_turn.SCREEN)
    in_turn.look(ctx, click, lambda: zip_names(False, 'the next ZIP has no name of the upload'), lambda: _package_opens(ctx),
                 shows='the next ZIP has no name of the upload')
    in_turn.end(ctx)


@recipe('diagnostics.contents', needs=OUTPUT, timeout=300, red=in_turn.red)
@in_turn.check
def package_contents(ctx):
    """Package contents shows a list, and every file in the saved ZIP is in it."""
    _package(ctx)
    pid = ctx.geometry('diagnostics')['pid']
    shown = lambda: _contents_list(ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': pid}))
    ctx.expect(not shown(), 'the list is closed at first')
    in_turn.act(ctx, lambda: settings.package_click(ctx, 'packageContentsToggle'), lambda: ctx.wait(shown, 'the list shows', timeout=10),
                shows='the list shows', kept=in_turn.SCREEN)
    settings.package_frame(ctx, 'list')
    text = (shown()[0].get('name') or shown()[0].get('text') or '').replace('\u2011', '-')
    path = _package_saved(ctx)['path']

    def listed():
        names, lines = _packed(ctx, path)['names'], [line.split(': ', 1)[0].strip() for line in text.split('\n') if line.strip()]
        in_turn.found(ctx, the_list=text, files_in_the_package=names, not_in_the_list=sorted(set(names) - set(lines)))
        ctx.expect(names and set(names) <= set(lines), 'the list names every file in the ZIP')
    spare = path + '.spare'
    # Red: the ZIP has one file more than the window said, and its name is only a part of a name in the list.
    in_turn.look(ctx, lambda: (_copied_file(ctx, path, spare), _script(ctx, ONE_MORE, path)), listed, lambda: _copied_file(ctx, spare, path),
                 shows='the list names every file in the ZIP')
    _package_closes(ctx)
    in_turn.end(ctx)


ONE_MORE = "import sys, zipfile\nwith zipfile.ZipFile(sys.argv[1], 'a') as packed:\n    packed.writestr('logs/putgd.json', 'x')\n"


def _contents_list(nodes):
    """The list of what is in the package. Mint's Qt gives no control an id: there it is the text that names the first file."""
    if any(node.get('objectName') for node in nodes):
        return [node for node in nodes if node.get('objectName') == 'packageContents']
    return [node for node in nodes if node.get('role') == 'label' and 'manifest.json' in (node.get('name') or node.get('text') or '')]


@recipe('diagnostics.close', needs=OUTPUT, timeout=300, red=in_turn.red)
@in_turn.check
def package_close(ctx):
    """Cancel closes the window and saves nothing; Close, after saving, closes it and leaves the ZIP."""
    _package(ctx)
    folder = settings.package(ctx)['preview']['folder']
    zips = lambda: ctx.shell('ls ' + shlex.quote(folder) + ' 2>/dev/null')['stdout'].split('\n')[:-1]
    in_folder = lambda after: in_turn.found(ctx, after=after, packages_in_the_folder=zips())
    shell = lambda command: ctx.expect(ctx.shell(command)['returncode'] == 0, 'the files are changed')
    before = zips()

    def closes(name):
        def shut():
            settings.package_click(ctx, 'closePackage')
        ctx.wait(lambda: _package_windows(ctx), 'the window is seen before ' + name)
        shut()
        # Red: the window is still there after the click.
        in_turn.look(ctx, lambda: ctx.view('ui.diagnostics', {'action': 'openPackage'}),
                     lambda: in_turn.stays(ctx, lambda: not settings.package(ctx)['open'] and not _package_windows(ctx),
                                           name + ' closes the window'), shut, shows=name + ' closes the window', kept=in_turn.SCREEN)
    closes('Cancel')
    stray = shlex.quote(folder + '/putgd-diagnostics-red.zip')
    in_turn.look(ctx, lambda: shell('mkdir -p ' + shlex.quote(folder) + ' && touch ' + stray), lambda: in_folder('Cancel') or ctx.expect(zips() == before, 'Cancel saves nothing'),
                 lambda: shell('rm -- ' + stray), shows='Cancel saves nothing')
    ctx.frame('cancelled')
    _package_opens(ctx)
    path = _package_saved(ctx)['path']
    closes('Close')
    away = [shlex.quote(path), shlex.quote(path + '.away')]
    in_turn.look(ctx, lambda: shell('mv -- ' + ' '.join(away)), lambda: in_folder('Save and Close') or ctx.expect(bool(_packed(ctx, path)), 'after Close the ZIP is still there'),
                 lambda: shell('mv -- ' + ' '.join(reversed(away))), shows='after Close the ZIP is still there')
    ctx.frame('closed')
    in_turn.end(ctx)


@recipe('diagnostics.upload', 'diagnostics.save', needs=OUTPUT, destinations=('local',), timeout=300, red=in_turn.red)
@in_turn.check
def package_upload(ctx):
    """Also upload off: nothing is sent to the server. On: Save and upload puts a link on the clipboard that gives back exactly the ZIP that was saved."""
    _package(ctx)
    settings.package_frame(ctx, 'before')
    server = ctx.fixture('loopback-s3').endpoint
    sent = lambda: sum(event['method'] in ('PUT', 'POST') for event in json.loads(_script(ctx, ASKED, server)))
    before = [sent()]
    ctx.expect(before[0] > 0, 'the server tells what it was sent')
    _package_saved(ctx)
    time.sleep(6)

    def nothing_sent():
        in_turn.found(ctx, also_upload='off', files_sent_to_the_server=sent() - before[0])
        ctx.expect(sent() == before[0], 'with Also upload off nothing is sent to the server')
    # Red: put.gd uploads a file all the same.
    in_turn.look(ctx, lambda: _upload(ctx, _files(ctx, 'sent', sent__png=9)), nothing_sent, lambda: before.__setitem__(0, sent()),
                 shows='with Also upload off nothing is sent to the server', names=['diagnostics.upload'])
    settings.package_frame(ctx, 'saved-without-upload')
    _package_closes(ctx)
    _package_opens(ctx)
    write_clipboard(ctx, 'synthetic text')
    done = _package_saved(ctx, upload=True)
    ctx.expect(bool(done.get('link')) and not done.get('uploadError'), 'the package is uploaded')
    def copied():
        try:
            _clipboard_is(ctx, done['link'], 'its link is on the clipboard')
        finally:
            in_turn.found(ctx, also_upload='on', on_the_clipboard='the link' if settings.clipboard_text(ctx) == done['link'] else 'something else')
    in_turn.look(ctx, lambda: write_clipboard(ctx, 'synthetic text'), copied, lambda: write_clipboard(ctx, done['link']), shows='its link is on the clipboard',
                 names=['diagnostics.upload'])

    def same():
        disk, served = _digests(ctx, [done['path']], [done['link']])
        in_turn.found(ctx, also_upload='on', saved=disk[done['path']], the_link_gives=served[done['link']])
        ctx.expect(disk[done['path']] and disk[done['path']] == served[done['link']], 'the link gives back the ZIP that was saved')
    size = _script(ctx, 'import os, sys; print(os.path.getsize(sys.argv[1]))\n', done['path']).strip()
    shell = lambda command: ctx.expect(ctx.shell(command)['returncode'] == 0, 'the ZIP is changed')
    # Red: what the link gives is not what was saved.
    in_turn.look(ctx, lambda: shell('printf x >> ' + shlex.quote(done['path'])), same,
                 lambda: shell('truncate -s ' + size + ' ' + shlex.quote(done['path'])),
                 shows='the link gives back the ZIP that was saved', names=['diagnostics.save'])
    settings.package_frame(ctx, 'after')
    _package_closes(ctx)
    in_turn.end(ctx)


# --- The look of the window

# KDE keeps the choice in one file, which gets its own bytes back at the end.
SCHEME = """import os, shutil, subprocess, sys, time
from pathlib import Path
what, spare = sys.argv[1], Path(sys.argv[2])
home = dict(os.environ)
home.pop('XDG_CONFIG_HOME', None)
home['XDG_RUNTIME_DIR'] = '/run/user/%d' % os.getuid()    # put.gd's private one has no desktop in it
# The desktop keeps its own choice in a second folder that only its session names: without that the scheme it has now reads wrong.
for line in subprocess.run(['systemctl', '--user', 'show-environment'], env=home, capture_output=True, text=True, check=True, timeout=20).stdout.splitlines():
    if line.startswith('XDG_CONFIG_DIRS='):
        home['XDG_CONFIG_DIRS'] = line.partition('=')[2]
file = Path.home() / '.config' / 'kdeglobals'
def says():
    told = subprocess.run(['busctl', '--user', 'call', 'org.freedesktop.portal.Desktop', '/org/freedesktop/portal/desktop', 'org.freedesktop.portal.Settings',
                           'Read', 'ss', 'org.freedesktop.appearance', 'color-scheme'], capture_output=True, text=True, timeout=20).stdout
    return {'1': 'dark', '2': 'light'}.get(told.split()[-1] if told else '', told)
def scheme(name):
    subprocess.run(['plasma-apply-colorscheme', name], env=home, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
if what == 'now':
    print(next(l.split()[1] for l in subprocess.run(['plasma-apply-colorscheme', '--list-schemes'], env=home, capture_output=True, text=True, timeout=20).stdout.splitlines() if '(current' in l))
elif what == 'says':
    print(says())
elif what == 'keep':
    shutil.copy2(file, spare)
elif what == 'back':
    scheme(sys.argv[3])
    shutil.copy2(spare, file)
    for _ in range(20):
        if says() == sys.argv[4]:
            break
        time.sleep(.5)
    else:
        sys.exit('the desktop did not get its own colours back')
else:
    scheme(what)
"""

# GNOME, Cinnamon and Budgie keep it among their settings. This writes what their own page writes: Appearance in GNOME's Settings, Themes in
# Cinnamon's, and the switch "Dark theme" under Style in Budgie's, whose daemon then tells the programs. NixOS's Hyprland has no such page: its
# user gives the word that programs ask for to dconf, which has no schemas there.
STYLE = """import json, os, subprocess, sys, time
what, desktop = sys.argv[1], sys.argv[2]
os.environ['XDG_CONFIG_HOME'] = os.path.expanduser('~/.config')     # the desktop's own settings, not the ones of put.gd's private profile
os.environ['XDG_RUNTIME_DIR'] = '/run/user/%d' % os.getuid()
for line in subprocess.run(['systemctl', '--user', 'show-environment'], capture_output=True, text=True, timeout=20).stdout.splitlines():
    if line.startswith('XDG_CURRENT_DESKTOP='):       # Ubuntu's own first values depend on it
        os.environ['XDG_CURRENT_DESKTOP'] = line.partition('=')[2]
from gi.repository import Gio, GLib
face = 'org.cinnamon.desktop.interface' if desktop == 'cinnamon' else 'org.gnome.desktop.interface'
SCHEME = (face, 'color-scheme') if desktop != 'cinnamon' else ('org.x.apps.portal', 'color-scheme')
PARTS = {'gtk': (face, 'gtk-theme'), 'icons': (face, 'icon-theme')} if desktop in ('gnome', 'cinnamon') else {}
if desktop == 'cinnamon':
    PARTS.update(cinnamon=('org.cinnamon.theme', 'name'), cursor=(face, 'cursor-theme'))
SWITCH = ('com.solus-project.budgie-panel', 'dark-theme')
KEYS = [*([SWITCH] if desktop == 'budgie' else []), SCHEME, *PARTS.values()]
class Dconf:
    def __init__(self, schema):
        self.path = '/' + schema.replace('.', '/') + '/'
    def run(self, *words):
        return subprocess.run(['dconf', *words], capture_output=True, text=True, check=True, timeout=20).stdout.strip()
    def get_user_value(self, key):
        text = self.run('read', self.path + key)
        return GLib.Variant.parse(None, text) if text else None
    def set_value(self, key, value):
        self.run('write', self.path + key, value.print_(True))
        return True
    def set_string(self, key, value):
        return self.set_value(key, GLib.Variant('s', value))
    def reset(self, key):
        self.run('reset', self.path + key)
opened = {schema: (Dconf if desktop == 'nixos' else Gio.Settings.new)(schema) for schema in {schema for schema, key in KEYS}}
def says():
    told = subprocess.run(['busctl', '--user', 'call', 'org.freedesktop.portal.Desktop', '/org/freedesktop/portal/desktop', 'org.freedesktop.portal.Settings',
                           'Read', 'ss', 'org.freedesktop.appearance', 'color-scheme'], capture_output=True, text=True, timeout=20).stdout.strip()
    names = {'1': 'dark', '2': 'light'}
    if desktop == 'gnome':
        names['0'] = 'light'      # GNOME has no word of its own for light: its page writes 'default'
    return names.get(told.split()[-1] if told else '', told)
def chosen():
    values = [opened[schema].get_user_value(key) for schema, key in KEYS]
    return [None if value is None else value.print_(True) for value in values]
def write(place, value):
    if not opened[place[0]].set_string(place[1], value):
        sys.exit('the desktop did not take ' + place[1])
def cinnamon(mode):
    # As /usr/share/cinnamon/cinnamon-settings/modules/cs_themes.py does it: the same colour of the same style, or the first one of it.
    now = {part: opened[schema].get_string(key) for part, (schema, key) in PARTS.items()}
    folder, styles, active = '/usr/share/cinnamon/styles.d', [], None
    for name in sorted(os.listdir(folder)):
        if name.endswith('.styles'):
            styles += json.load(open(os.path.join(folder, name)))['styles']
    themes = lambda variant: {part: variant.get(part, variant.get('themes')) for part in PARTS}
    for style in styles:
        for variants in (style.get(m, []) for m in ('mixed', 'dark', 'light')):
            for variant in variants:
                if themes(variant) == now:
                    active = style, variant['name']
    if not active or not active[0].get(mode):
        sys.exit('the Themes page has no ' + mode + ' for the style of this desktop')
    offered = active[0][mode]
    first = next((v for v in offered if v.get('default') == 'true'), offered[0])
    write(SCHEME, 'prefer-' + mode)
    for part, theme in themes(next((v for v in offered if v['name'] == active[1]), first)).items():
        write(PARTS[part], theme)
if what == 'now':
    print(json.dumps(chosen()))
elif what == 'says':
    print(says())
elif what == 'back':
    before = json.loads(sys.argv[3])
    for _ in range(20):
        # Again where it differs: Budgie's daemon answers its switch with a word of its own to the programs, a moment later.
        for (schema, key), value, now in zip(KEYS, before, chosen()):
            if value is None and now is not None:
                opened[schema].reset(key)
            elif value != now:
                opened[schema].set_value(key, GLib.Variant.parse(None, value))
        Gio.Settings.sync()
        time.sleep(.5)
        if chosen() == before and says() == sys.argv[4]:
            break
    else:
        sys.exit('the desktop did not get its own colours back')
elif desktop == 'cinnamon':
    cinnamon(what)
elif desktop == 'budgie':
    if not opened[SWITCH[0]].set_boolean(SWITCH[1], what == 'dark'):
        sys.exit('the desktop did not take ' + SWITCH[1])
elif desktop == 'nixos':
    write(SCHEME, 'prefer-' + what)
else:
    # As the Appearance page of Settings does it. Ubuntu's own page writes the Yaru themes along with it; GNOME's page, as on Fedora, does not.
    write(SCHEME, {'dark': 'prefer-dark', 'light': 'default'}[what])
    for part in PARTS.values():
        theme = opened[part[0]].get_string(part[1]).removesuffix('-dark')
        if theme.partition('-')[0] == 'Yaru':
            write(part, theme + ('-dark' if what == 'dark' else ''))
Gio.Settings.sync()
"""


# Texts of the General page from every part of the window: the top bar, the list of pages, a heading, a row and a list to choose from.
READ = ('History', 'Destinations', 'Save & share', 'Hotkeys', 'Startup and notifications', 'Launch at login', 'Upload as a .zip')
PARTS = {'the top bar': (0, 0, 1, .07), 'the list of pages': (0, .07, .15, 1), 'the page': (.15, .07, 1, 1)}


def _contrasts(ctx, window, theme):
    """How far each text in READ stands out from what is behind it, from 0 to 255, in a picture of the window. 0: nobody can read it."""
    from PIL import ImageOps
    from . import tray
    lines = tray._ocr(ctx, ImageOps.invert(window) if theme == 'dark' else window, 11)
    found = {}
    for text in READ:
        found[text] = 0
        for line in lines:
            if line['text'] == text or line['text'].endswith(' ' + text):
                x, y, w, h = line['rect']       # its middle, without a frame or an icon that was read along with it
                low, high = window.crop((round(x + w * .4), round(y + h * .3), x + w, round(y + h * .7) + 1)).getextrema()
                found[text] = max(found[text], high - low)
    return found


def _coloured(window, theme):
    w, h = window.size
    points = [window.getpixel((round(w * (c + .5) / 20), round(h * (r + .5) / 20))) for r in range(20) for c in range(20)]
    middle, other = sorted(points)[200], sum((point < 128) == (theme == 'light') for point in points)
    return (middle > 200 if theme == 'light' else middle < 70) and other < 20    # an old toolbar alone is 27


def _painted_over(window, part):
    """The same picture, but nobody can read this part: all of it has the colour of its background."""
    w, h = window.size
    box = tuple(round(v * by) for v, by in zip(PARTS[part], (w, h, w, h)))
    window = window.copy()
    window.paste(max(window.crop(box).getcolors(1 << 24))[1], box)
    return window


def _omarchys_colours(ctx):
    """Omarchy turns light and dark with its themes. Returns a function like the two scripts above, for 'now', 'says', 'light', 'dark' and 'back'."""
    from .hyprland import OMARCHY, THEMES, theme_programs
    read, write = theme_programs()
    names = {'light' if light else 'dark': name for name, light in THEMES.items()}
    # What every program is told: Omarchy hands its theme's light or dark on to the portal.
    ask = ('busctl --user call org.freedesktop.portal.Desktop /org/freedesktop/portal/desktop org.freedesktop.portal.Settings '
           'Read ss org.freedesktop.appearance color-scheme')

    def run(script, cleanup=False):
        reply = ctx.shell(script, cleanup=cleanup)
        if reply['returncode']:
            if cleanup:
                raise RecipeFailed('the desktop did not get its own theme back')
            ctx.blocked("one of Omarchy's own commands for its theme failed")
        return reply['stdout'].strip()

    def desktop(what, *own):
        if what == 'now':
            return run(shlex.join(read))
        if what == 'says':
            told = run(OMARCHY + '{ ' + ask + '; }')
            return {'1': 'dark', '2': 'light'}.get(told.split()[-1] if told else '', told)
        if what == 'back':
            run(shlex.join([*write, own[0]]), cleanup=True)
            for _ in range(10):
                if run(shlex.join(read), cleanup=True) == own[0] and run(OMARCHY + '{ ' + ask + '; }', cleanup=True).split()[-1:] == [{'dark': '1', 'light': '2'}.get(own[1])]:
                    return
                time.sleep(.5)
            raise RecipeFailed('the desktop did not get its own theme back')
        run(shlex.join([*write, names[what]]))
    return desktop


def themes(ctx, fixture='settings', names=None):
    """NAMES: what the check that asks for this promises about the theme, where it promises more."""
    kde = ctx.profile.get('compositor', {}).get('kind') == 'kwin-script'
    other = next((name for name in ('gnome', 'cinnamon', 'omarchy', 'budgie', 'nixos') if name in ctx.desktop), None)
    if not kde and not other:
        ctx.blocked('this check knows no switch for light and dark on this desktop')
    if other and (ctx.placement not in ('boat', 'guest') or ctx.target.physical):
        ctx.blocked('this check changes the colours of the desktop, and here it does that only in a guest')
    # put.gd's private profile has no kdeglobals, so Qt would never hear of the desktop's colours. Show it the desktop's own file.
    # A link and not a copy: below the desktop changes its colours twice, and put.gd has to see each change. The file gets its own bytes back at the end.
    if kde:
        ctx.shell('ln -s "$HOME/.config/kdeglobals" "$XDG_CONFIG_HOME/kdeglobals"')
    ctx.clear_screen()   # Omarchy keeps put.gd's older banners, and a dark one lay over the light window (2026-12-23)
    opened(ctx, 0, fixture=fixture)
    scope = ctx._fixture_manager.scope
    scope.initialize()
    spare = scope.root + '/kdeglobals'
    code, its = (SCHEME, spare) if kde else (STYLE, other)
    desktop = _omarchys_colours(ctx) if other == 'omarchy' else lambda *what: _script(ctx, code, what[0], its, *what[1:]).strip()

    hidden = []

    def window():
        box = ctx.geometry('settings')
        scale = box.get('scale', 1)
        left, top = (round((box[k] - box.get('screen_' + k, 0)) * scale) for k in ('x', 'y'))
        image = ctx.target.capture_image(box.get('head', 0)).convert('L').crop((left, top, left + round(box['width'] * scale), top + round(box['height'] * scale)))
        return _painted_over(image, hidden[-1]) if hidden else image

    def readable(theme):
        def test():
            seen.append(_contrasts(ctx, window(), theme))
            return min(seen[-1].values()) >= 80
        seen = []
        try:
            ctx.wait(test, 'every text in the ' + theme + ' window can be read', timeout=6)
        finally:
            in_turn.found(ctx, theme=theme, contrast_of_each_text=seen[-1] if seen else None)

    def each_part_readable(theme):
        # Red: the picture of the window has one part after the other painted over.
        for part in PARTS if ctx.red else ('the page',):
            in_turn.look(ctx, lambda: hidden.append(part), lambda: readable(theme), hidden.clear,
                         shows='every text in the ' + theme + ' window can be read', names=names)

    def drawn(theme):
        """The window has this colour, but for its text and icons: they are 2 or 3 of 100 points. Red runs turn the whole window; an old toolbar was tried on kept pictures."""
        return _coloured(window(), theme)

    def stays(theme, what):
        """put.gd may take a colour back a moment later, so look twice."""
        in_turn.stays(ctx, lambda: drawn(theme), what)
    for theme, wrong in (('light', 'dark'), ('dark', 'light')):
        live_click(ctx, 'schemeCard_' + theme)
        saved(ctx, 'preferences.appearance.theme', theme, 0)
        time.sleep(1)
        in_turn.setting(ctx, {'preferences': {'appearance': {'theme': wrong}}}, lambda: stays(theme, 'the window is drawn ' + theme),
                        shows='the window is drawn ' + theme, names=names, kept=in_turn.SCREEN)
        each_part_readable(theme)
        ctx.frame(theme, window='settings')
    before, colours = desktop('now'), desktop('says')
    if kde:
        desktop('keep')
        scope.defer("the desktop's own colours", lambda: desktop('back', before, colours), priority=700)
    elif other == 'omarchy':
        if colours not in ('dark', 'light'):
            ctx.blocked("Omarchy doesn't tell programs whether its theme is light or dark: " + colours)
        scope.defer("the desktop's own colours", lambda: desktop('back', before, colours), priority=700, guest_only=True)
    else:
        put_back = 'python3 - ' + shlex.join(['back', other, before, colours]) + " <<'SCRIPT'\n" + STYLE + '\nSCRIPT\n'
        scope.defer("the desktop's own colours", lambda: ctx.expect(ctx.shell(put_back, cleanup=True)['returncode'] == 0, 'the desktop has its own colours back'),
                    priority=700, guest_only=True)
    live_click(ctx, 'schemeCard_system')
    saved(ctx, 'preferences.appearance.theme', 'system', 0)
    for scheme, theme in (('BreezeDark', 'dark'), ('BreezeLight', 'light')):
        desktop(scheme if kde else theme)
        deadline = time.monotonic() + 10
        while desktop('says') != theme:
            if time.monotonic() > deadline:
                ctx.blocked('the desktop itself did not turn ' + theme)
            time.sleep(.5)
        # Red: put.gd holds on to the other colour and does not follow.
        in_turn.setting(ctx, {'preferences': {'appearance': {'theme': 'light' if theme == 'dark' else 'dark'}}},
                        lambda: stays(theme, 'the desktop turns ' + theme + ', and so does the window'),
                        shows='the desktop turns ' + theme + ', and so does the window', names=names, kept=in_turn.SCREEN)
        each_part_readable(theme)
        ctx.frame('desktop-' + theme)
