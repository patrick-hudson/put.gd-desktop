"""Settings that change what put.gd does: change one by hand, then use put.gd and look at what came out.

A red run puts the old value back behind the Settings page, so the setting has no effect.
"""
from __future__ import annotations

import json
import re
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import breaks, settings
from .breaks import write_clipboard
from .settings import at, call, choose, frame, get, opened, patch, replace, saved
from .settings_input import click as live_click, collapse

OUTPUT = ('diagnostics-upload',)
KINDS = ('images', 'videos', 'text', 'other')
SERVED = '''import json, sys, urllib.request
from hashlib import sha256
from pathlib import Path
digest = lambda data: sha256(data).hexdigest()
paths, links = json.loads(sys.argv[1])
print(json.dumps([{p: digest(Path(p).read_bytes()) if Path(p).is_file() else None for p in paths},
                  {u: digest(urllib.request.urlopen(u, timeout=10).read()) for u in links}]))
'''
MAKE = '''import json, struct, subprocess, sys, zlib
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
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc=size=160x90:rate=10', '-t', '1', '-pix_fmt', 'yuv420p', str(path)], check=True)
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
    reply = ctx.shell('python3 - ' + ' '.join(map(shlex.quote, arguments)) + " <<'SCRIPT'\n" + code + 'SCRIPT\n', timeout=40)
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
    ctx.expect(state is None or done['state'] == state, 'it ends as ' + str(state or done['state']))
    return done


def _upload(ctx, paths, state='completed'):
    """Upload files as the file manager's menu entry does, and wait for the end."""
    return _finished(ctx, call(ctx, 'upload.files', {'paths': paths})['operationId'], state)


def _output_page(ctx):
    opened(ctx, 4, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    frame(ctx, 'before', 4)


def _clipboard_is(ctx, wanted, what):
    ctx.wait(lambda: settings.clipboard_text(ctx) == wanted, what, timeout=10)


# --- After an upload

@recipe('capture.after-upload', needs=OUTPUT, timeout=240, red=no_effect)
def capture_after_upload(ctx):
    """Two files at once: one list holds both links in order, or each link is copied as its file finishes."""
    _output_page(ctx)
    log = _watch_clipboard(ctx)
    choose(ctx, 'uploadClipboardBehavior', 1)
    saved(ctx, 'preferences.uploadClipboardBehavior', 'list', 4)
    _changed(ctx, {'preferences': {'uploadClipboardBehavior': 'each_link'}})
    links = [item['link'] for item in _upload(ctx, _files(ctx, first__png=1, second__png=2))['items']]
    _clipboard_is(ctx, '\n'.join(links), 'the clipboard holds one list with both links, in the order of the files')
    ctx.expect(not set(links) & set(log()), 'neither link was copied by itself')
    choose(ctx, 'uploadClipboardBehavior', 0)
    saved(ctx, 'preferences.uploadClipboardBehavior', 'each_link', 4)
    links = [item['link'] for item in _upload(ctx, _files(ctx, 'in2', third__png=3, fourth__png=4))['items']]
    ctx.wait(lambda: set(links) <= set(log()), 'each of the two links was on the clipboard by itself', timeout=10)
    ctx.expect(settings.clipboard_text(ctx) in links, 'the last link stays on the clipboard')
    ctx.frame('each-link', window='settings')


def _watch_clipboard(ctx):
    """Everything the clipboard held from now on, one entry for each change."""
    if ctx.profile['session'] != 'wayland':
        ctx.blocked('this check watches the clipboard with wl-paste, which this desktop does not have')
    scope = ctx._fixture_manager.scope
    scope.launch(['wl-paste', '--watch', 'sh', '-c', 'cat; printf "\\n--\\n"'], name='clipboard-watch')
    return lambda: ctx.shell('cat ' + shlex.quote(scope.root + '/clipboard-watch.log'))['stdout'].split('\n--\n')


@recipe('capture.link-format', needs=OUTPUT, timeout=240, red=no_effect)
def capture_link_format(ctx):
    """Each link format: the clipboard holds exactly that text for the uploaded picture."""
    _output_page(ctx)
    forms = {'markdown': '![{0}]({1})', 'html': '<img src="{1}" alt="{0}">', 'link': '{1}'}
    for index, form in ((1, 'markdown'), (2, 'html'), (0, 'link')):
        choose(ctx, 'linkFormat', index)
        saved(ctx, 'preferences.linkFormat', form, 4)
        _changed(ctx, {'preferences': {'linkFormat': 'link'}})
        item = _upload(ctx, _files(ctx, form, **{form + '__png': index + 1}))['items'][0]
        _clipboard_is(ctx, forms[form].format(item['artifact']['name'], item['link']), 'the clipboard holds the link as ' + form)
        ctx.frame('copied-' + form, window='settings')


# --- Where the copies go

@recipe('capture.keep-copies', needs=OUTPUT, timeout=240, red=no_effect)
def capture_keep_copies(ctx):
    """Off: an upload leaves no file in the folder. On: the same file is there."""
    _output_page(ctx)
    root = get(ctx)['document']['archive']['root']
    for keep in (False, True):
        live_click(ctx, 'keepUploadCopies')
        saved(ctx, 'archive.keepUploads', keep, 4)
        _changed(ctx, {'archive': {'keepUploads': not keep}})
        source = _files(ctx, 'keep-' + str(keep), **{'kept__png' if keep else 'gone__png': 5 + keep})[0]
        item = _upload(ctx, [source])['items'][0]
        found = ctx.shell('find ' + shlex.quote(root) + ' -type f -name ' + shlex.quote(item['artifact']['name']))['stdout'].split('\n')[:-1]
        ctx.expect(len(found) == keep, 'a copy of the upload is ' + ('kept' if keep else 'not kept') + ' in the folder')
        disk, served = _digests(ctx, [source, *found], [item['link']])
        ctx.expect(set(disk.values()) == set(served.values()), 'the server and the disk hold the bytes of the file')
        ctx.frame('copies-' + ('on' if keep else 'off'), window='settings')


@recipe('capture.archive-root', needs=OUTPUT, timeout=240, red=no_effect)
def archive_root(ctx):
    """A new folder is typed in, and the next file is saved there and not in the old one."""
    _output_page(ctx)
    old = get(ctx)['document']['archive']['root']
    new = ctx._fixture_manager.scope.root + '/new folder'
    replace(ctx, 'archiveRoot', new)
    saved(ctx, 'archive.root', new, 4)
    _changed(ctx, {'archive': {'root': old}})
    source = _files(ctx, moved__png=6)[0]
    path = _upload(ctx, [source])['items'][0]['local']['path']
    ctx.expect(path.startswith(new + '/'), 'the file is saved in the new folder')
    disk, _ = _digests(ctx, [source, path])
    ctx.expect(disk[path] and disk[path] == disk[source], 'the saved file holds the same bytes')
    ctx.expect(not ctx.shell('find ' + shlex.quote(old) + ' -type f -name moved.png')['stdout'], 'nothing is saved in the old folder')
    ctx.frame('after', window='settings')


@recipe('capture.category-folders', needs=OUTPUT, timeout=300, red=no_effect)
def category_folders(ctx):
    """Each kind of file has its own folder, and a file of each kind is saved in it."""
    _output_page(ctx)
    base = ctx._fixture_manager.scope.root + '/sorted/'
    live_click(ctx, 'categoryFoldersToggle')
    ctx.use_catalog('settings', 'settings-category-folders')
    for category in KINDS:
        replace(ctx, 'folder' + category.title(), base + category)
        saved(ctx, 'archive.folders.' + category, base + category, 4)
    frame(ctx, 'after', 4)
    _changed(ctx, {'archive': {'folders': dict.fromkeys(KINDS)}})
    sources = _files(ctx, a__png=1, b__mp4=2, c__txt=3, d__bin=4)
    paths = [item['local']['path'] for item in _upload(ctx, sources)['items']]
    for path, category in zip(paths, KINDS):
        ctx.expect(path.startswith(base + category + '/'), 'the file of the kind ' + category + ' is saved in its folder')
    disk, _ = _digests(ctx, sources + paths)
    ctx.expect(all(disk[a] and disk[a] == disk[b] for a, b in zip(sources, paths)), 'every saved file holds the same bytes')
    collapse(ctx, 'categoryFoldersToggle')


# --- Names

@recipe('capture.naming', needs=OUTPUT, timeout=420, red=no_effect)
def naming(ctx):
    """Every naming mode, every choice for a name that is taken, and each of the four patterns, by the names that come out."""
    _output_page(ctx)
    collapse(ctx, 'categoryFoldersToggle')
    old = {'naming': get(ctx)['document']['naming']}
    # A name that is taken: the second file has the same name and other bytes.
    first = _upload(ctx, _files(ctx, 'first', same__png=1))['items'][0]
    ctx.expect(first['artifact']['name'] == 'same.png', 'Original keeps the name of the file')
    for index, policy in ((1, 'skip'), (2, 'overwrite'), (0, 'rename')):
        choose(ctx, 'collisionPolicy', index)
        saved(ctx, 'naming.collisionPolicy', policy, 4)
        _changed(ctx, old)
        source = _files(ctx, policy, same__png=index + 2)[0]
        before = _digests(ctx, [], [first['link']])[1]
        done = _upload(ctx, [source], state=None)
        item = done['items'][0]
        disk, served = _digests(ctx, [source], [first['link']])
        ctx.note(policy + ': ' + json.dumps({'state': done['state'], 'name': item['artifact']['name'], 'uploadStatus': item['uploadStatus'],
                                             'error': (item.get('error') or {}).get('code'), 'link': (item.get('link') or '').rsplit('/', 1)[-1]}))
        if policy == 'overwrite':
            ctx.expect(item['link'] == first['link'] and served[first['link']] == disk[source], 'Overwrite puts the new file under the same link')
        else:
            ctx.expect(served == before, policy.title() + ' leaves the first file alone')
            if policy == 'rename':
                ctx.expect(item['link'] != first['link'] and _digests(ctx, [], [item['link']])[1][item['link']] == disk[source],
                           'Rename uploads the second file under another name')
            else:
                ctx.expect(item['uploadStatus'] != 'uploaded', 'Skip uploads nothing')
    choose(ctx, 'namingMode', 1)
    saved(ctx, 'naming.mode', 'generated', 4)
    name = _name(_upload(ctx, _files(ctx, 'generated', holiday__png=8)))
    ctx.expect(name.endswith('.png') and 'holiday' not in name and len(name) > 8, 'Generated gives the file a made-up name')
    choose(ctx, 'namingMode', 2)
    saved(ctx, 'naming.mode', 'template', 4)
    for key, pattern in PATTERNS.items():
        replace(ctx, key, pattern)
        saved(ctx, 'naming.' + key, pattern, 4)
    frame(ctx, 'after', 4)
    day = ctx.shell('date +%Y-%m-%d')['stdout'].strip()
    ctx.expect(_name(_upload(ctx, _files(ctx, 'pattern', holiday__png=9))) == 'file-holiday-' + day + '.png', 'the pattern for files names the file')
    ctx.expect(_name(_invoke(ctx, 'desktop')) == 'capture-' + day + '.png', 'the pattern for captures names a screenshot')
    write_clipboard(ctx, 'synthetic text')
    ctx.expect(_name(_invoke(ctx, 'clipboard')) == 'text-' + day + '.txt', 'the pattern for text names copied text')
    picture = _files(ctx, 'copied', copied__png=10)[0]
    # wl-copy and xclip both take -t.
    breaks._done(ctx, ctx.profile['settings']['clipboard_write_command'] + ' -t image/png < ' + shlex.quote(picture) + ' > /dev/null 2>&1')
    ctx.expect(_name(_invoke(ctx, 'clipboard')) == 'image-' + day + '.png', 'the pattern for pictures names a copied picture')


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
base = Path(os.environ['XDG_DATA_HOME'], 'putgd', 'history.sqlite').resolve()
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


def _start_again(ctx, ages=None):
    """Quit put.gd, make some uploads older while it is closed, and start it again."""
    ctx._fixture_manager.scope.restart(before=(lambda: _script(ctx, AGED, json.dumps(ages))) if ages else None)


def _listed(ctx):
    return {row['operationId'] for row in call(ctx, 'history.list', {'limit': 100})['records']}


@recipe('advanced.history-retention', needs=OUTPUT, timeout=360, red=no_effect)
def advanced_history_retention(ctx):
    """Uploads of 10, 60, 200 and 500 days: each choice removes exactly those that are too old."""
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    made = {days: _upload(ctx, _files(ctx, 'd' + str(days), **{'d%d__txt' % days: days}))['id'] for days in (10, 60, 200, 500)}
    for step, (index, limit, left) in enumerate(((3, 365, (10, 60, 200)), (2, 90, (10, 60)), (1, 30, (10,)), (0, None, (10,)))):
        opened(ctx, 3, fixture='diagnostics-upload')
        choose(ctx, 'historyRetentionChoice', index)
        saved(ctx, 'retention.historyRetentionDays', limit, 3)
        _changed(ctx, {'retention': {'historyRetentionDays': None}})
        # The last choice, never, keeps even an item that is 900 days old.
        _start_again(ctx, {made[10]: 900} if limit is None else {made[d]: d for d in made} if not step else None)
        wanted = {made[d] for d in left}
        ctx.wait(lambda: _listed(ctx) == wanted, 'with the limit %s days History keeps exactly the right items' % limit, timeout=15)
        time.sleep(2)
        ctx.expect(_listed(ctx) == wanted, 'and it stays that way')
    opened(ctx, 3, fixture='diagnostics-upload')
    frame(ctx, 'after', 3)


@recipe('advanced.recent-limit', needs=OUTPUT, timeout=240, red=no_effect)
def recent_limit(ctx):
    """With five uploads, a limit of 3 lists the newest three and a limit of 100 lists all."""
    opened(ctx, 3, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    made = [_upload(ctx, _files(ctx, 'r' + str(n), **{'r%d__txt' % n: n}))['id'] for n in range(5)]
    for value, wanted in ((3, made[2:]), (100, made)):
        replace(ctx, 'recentActivityLimit', str(value))
        saved(ctx, 'retention.recentActivityLimit', value, 3)
        _changed(ctx, {'retention': {'recentActivityLimit': 100}})
        recent = lambda: [o['id'] for o in call(ctx, 'operation.recent')['operations'] if value == 3 or o['id'] in made]
        ctx.wait(lambda: sorted(recent()) == sorted(wanted), 'the recent list holds exactly the newest %d' % len(wanted), timeout=10)
        ctx.frame('limit-' + str(value), window='settings')


# --- Hotkeys, pressed for real

HOTKEYS = {'region': 'Ctrl+Alt+Shift+F2', 'window': 'Ctrl+Alt+Shift+F3', 'desktop': 'Ctrl+Alt+Shift+F4',
           'clipboard': 'Ctrl+Alt+Shift+F5', 'edit': 'Ctrl+Alt+Shift+F6', 'record': 'Ctrl+Alt+Shift+F7'}


def _operations(ctx):
    return {o['id'] for o in call(ctx, 'operation.recent')['operations']}


def _press_starts(ctx, action, chord):
    """Press the chord on the desktop: put.gd starts this action. End it again."""
    before = _operations(ctx)
    ctx.key_drawn(chord, 0, lambda image: True)
    started = ctx.wait(lambda: [o for o in call(ctx, 'operation.recent')['operations'] if o['id'] not in before] or None,
                       chord + ' starts something', timeout=8)
    ctx.expect([o['action'] for o in started] == [action], chord + ' starts ' + action)
    if action in ('region', 'edit', 'record'):
        time.sleep(1)
        ctx.frame('started-' + action)
        call(ctx, 'operation.cancel', {'id': started[0]['id']})
    _finished(ctx, started[0]['id'], state=None)


def _press_does_nothing(ctx, chord):
    before = _operations(ctx)
    ctx.key_drawn(chord, 0, lambda image: True)
    time.sleep(2)
    ctx.expect(_operations(ctx) == before, chord + ' starts nothing')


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


@recipe('shortcuts-page.record', timeout=420, red=no_effect)
def shortcut_recording(ctx):
    """Every keycap records a chord that then starts its action; a second click cancels and the old chord still works."""
    _hotkeys_page(ctx)
    for action, chord in HOTKEYS.items():
        _record(ctx, action, chord)
        _changed(ctx, {'actions': {action: {'shortcut': ''}}})
        live_click(ctx, _keycap(action))
        ctx.wait(lambda: settings.recording(ctx, action), 'the keycap waits for a chord')
        live_click(ctx, _keycap(action))
        ctx.wait(lambda: not settings.recording(ctx, action), 'a second click cancels')
        frame(ctx, 'after-' + action, 2)
        _press_starts(ctx, action, chord)
        _back_in_settings(ctx)


def _gone(ctx, action, chord, remove):
    _record(ctx, action, chord)
    _press_starts(ctx, action, chord)
    _back_in_settings(ctx)
    remove()
    saved(ctx, 'actions.' + action + '.shortcut', '', 2)
    _changed(ctx, {'actions': {action: {'shortcut': chord}}})
    ctx.wait(lambda: not settings.shortcut_status(ctx)['bindings'].get(action, {}).get('bound') or ctx.broken, 'the desktop gives the chord back')
    frame(ctx, 'after-' + action, 2)
    time.sleep(1)
    _press_does_nothing(ctx, chord)


@recipe('shortcuts-page.clear', timeout=420, red=no_effect)
def shortcut_clear(ctx):
    """✕ beside every keycap: the chord started its action before, and starts nothing after."""
    _hotkeys_page(ctx)
    for action, chord in HOTKEYS.items():
        _gone(ctx, action, chord, lambda: live_click(ctx, 'clear' + action.title() + 'Shortcut'))


@recipe('shortcuts-page.key-backspace', timeout=420, red=no_effect)
def shortcut_backspace(ctx):
    """Backspace while a keycap records: the chord started its action before, and starts nothing after."""
    _hotkeys_page(ctx)
    for action, chord in HOTKEYS.items():
        def remove():
            live_click(ctx, _keycap(action))
            ctx.wait(lambda: settings.recording(ctx, action), 'the keycap waits for a chord')
            ctx.keys('Backspace')
        _gone(ctx, action, chord, remove)


@recipe('shortcuts-page.key-esc', timeout=420, red=no_effect)
def shortcut_escape(ctx):
    """Esc while a keycap records: nothing changes, and the chord it had still starts its action."""
    _hotkeys_page(ctx)
    for action, chord in HOTKEYS.items():
        _record(ctx, action, chord)
        live_click(ctx, _keycap(action))
        ctx.wait(lambda: settings.recording(ctx, action), 'the keycap waits for a chord')
        ctx.keys('Esc')
        ctx.wait(lambda: not settings.recording(ctx, action), 'Esc ends the recording')
        saved(ctx, 'actions.' + action + '.shortcut', chord, 2)
        _changed(ctx, {'actions': {action: {'shortcut': ''}}})
        frame(ctx, 'after-' + action, 2)
        settings.binding(ctx, action, chord) if not ctx.broken else time.sleep(1)
        _press_starts(ctx, action, chord)
        _back_in_settings(ctx)


# --- How the desktop looks while an area is chosen

@recipe('capture.region-mode', needs=('selector-desktop',), timeout=240, red=no_effect)
def capture_region_mode(ctx):
    """Something moves on the screen while an area is chosen: it stands still with Screenshot first and moves with Live desktop."""
    scene = ctx.fixture('selector-desktop')
    opened(ctx, 1)
    frame(ctx, 'before', 1)
    for index, mode in ((1, 'screenshot_first'), (0, 'live')):
        ctx.view('ui.show', {'view': 'settings'})
        choose(ctx, 'regionSelectionMode', index)
        saved(ctx, 'preferences.regionSelectionMode', mode, 1)
        _changed(ctx, {'preferences': {'regionSelectionMode': 'live'}})
        scene.command('raise')
        time.sleep(1)
        identity = call(ctx, 'action.invoke', {'action': 'region'})['operationId']
        try:
            ctx.geometry('region')
            time.sleep(1.5)
            x, y, w, h = map(int, scene['rect'])
            looks = []
            for _ in range(3):
                looks.append(ctx.target.capture_image(0).convert('RGB').crop((x, y, x + w, y + h)).tobytes())
                time.sleep(.5)
            ctx.frame('selecting-' + mode)
            ctx.expect((len(set(looks)) == 1) == (mode == 'screenshot_first'),
                       'the screen ' + ('stands still' if mode == 'screenshot_first' else 'keeps moving') + ' while an area is chosen')
        finally:
            call(ctx, 'operation.cancel', {'id': identity})
        _finished(ctx, identity, state=None)
