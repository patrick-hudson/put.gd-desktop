"""Settings that change what put.gd does: change one by hand, then use put.gd and look at what came out.

A red run puts the old value back behind the Settings page, so the setting has no effect.
"""
from __future__ import annotations

import json
import re
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import breaks, destinations, history, settings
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
    ctx.wait(lambda: call(ctx, 'ui.snapshot').get('operationsReady'), 'put.gd has started')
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
        item = _upload(ctx, _files(ctx, 'form%d' % index, **{'picture%d__png' % index: index + 1}))['items'][0]
        _clipboard_is(ctx, forms[form].format(item['artifact']['name'], item['link']), 'the clipboard holds the link as ' + form)
        ctx.frame('format-%d' % index, window='settings')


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
    ctx._fixture_manager.scope.restart({}, before=(lambda: _script(ctx, AGED, json.dumps(ages))) if ages else None)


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
        history._end(ctx, started[0]['id'])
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
            history._end(ctx, identity)
        _finished(ctx, identity, state=None)


# --- Files kept for a retry

@recipe('advanced.failed-artifact', needs=OUTPUT, timeout=720, red=no_effect)
def failed_artifact(ctx):
    """Uploads that failed 2, 10 and 20 days ago: each choice removes the kept files of exactly those that are too old."""
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    breaks.server_stops(ctx)
    made = {days: _upload(ctx, _files(ctx, 'f' + str(days), **{'f%d__png' % days: days % 7}), state='failed')['id'] for days in (2, 10, 20)}
    kept = lambda: {identity for identity in made.values() if ctx.shell(
        'find "$XDG_DATA_HOME/putgd/artifacts/' + identity + '" -type f -size +0 2>/dev/null | grep .')['returncode'] == 0}
    ctx.expect(kept() == set(made.values()), 'the file of each failed upload is kept')
    # With Keep forever an upload of 100 days stays.
    for index, days, left, ages in ((4, 14, (2, 10), {made[d]: d for d in made}), (3, 7, (2,), None), (0, 0, (2,), {made[2]: 100}), (1, 1, (), None)):
        opened(ctx, 3, fixture='diagnostics-upload')
        choose(ctx, 'failedArtifactChoice', index)
        saved(ctx, 'retention.failedArtifactDays', days, 3)
        frame(ctx, 'days-' + str(days), 3)
        _changed(ctx, {'retention': {'failedArtifactDays': 0}})
        before = kept()
        _start_again(ctx, ages)
        wanted = {made[d] for d in left}
        # put.gd cleans up one minute after its start.
        deadline = time.monotonic() + 72
        while time.monotonic() < deadline and (kept() != wanted or before == wanted):
            time.sleep(2)
        ctx.expect(kept() == wanted, 'with the choice %d days exactly the right files are left' % days)


# --- What happens at the next start

@recipe('settings.unlock-at-startup', needs=('destinations-uncached',), timeout=300, red=no_effect)
def unlock_at_startup(ctx):
    """On: after a start the saved login works by itself. Off: it stays locked, and an upload is refused."""
    _, profiles = destinations._open(ctx, saved_credentials=True, fixture='destinations-uncached')
    unlocked = lambda: ctx.call('setup.credentialHint', {'profileId': profiles[0]['id'],
                                'expectedRevision': get(ctx)['metadata']['observedRevision']})['available']
    call(ctx, 'settings.patch', {'patch': {'captureDefaults': {'destination': 'upload', 'profileId': profiles[0]['id']}},
                                 'expectedRevision': get(ctx)['metadata']['observedRevision']})
    for wanted in (True, False):
        opened(ctx, 0, fixture='destinations-uncached')
        live_click(ctx, 'unlockCredentialsAtStartup')
        saved(ctx, 'preferences.unlockCredentialsAtStartup', wanted, 0)
        frame(ctx, 'on' if wanted else 'off', 0)
        _changed(ctx, {'preferences': {'unlockCredentialsAtStartup': not wanted}})
        ctx._fixture_manager.scope.restart({})
        if wanted:
            ctx.wait(unlocked, 'after the start the saved login is unlocked by itself', timeout=15)
        else:
            time.sleep(8)
            ctx.expect(not unlocked(), 'after the start the saved login stays locked')
        done = _upload(ctx, _files(ctx, 'start-' + str(wanted), **{'start%d__png' % wanted: 3 + wanted}), state='completed' if wanted else 'failed')
        ctx.expect(bool(done['items'][0].get('link')) == wanted, 'an upload ' + ('works' if wanted else 'is refused'))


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
if sys.argv[1] == 'start':
    assert app.launch([], None)
print(json.dumps(app.get_commandline()))
"""


@recipe('settings.launch-at-login', needs=('app-profile',), timeout=240, red=no_effect)
def launch_at_login(ctx):
    """On: the desktop has a startup entry, and what it names starts put.gd. Off: the entry is gone."""
    opened(ctx, 0)
    scope = ctx._fixture_manager.scope
    entry = lambda *start: json.loads(_script(ctx, STARTED, *(start or ('look',))))
    ctx.expect(entry() is None, 'at first nothing starts put.gd at a login')
    live_click(ctx, 'launchAtLogin')
    saved(ctx, 'preferences.launchAtLogin', True, 0)
    _changed(ctx, {'preferences': {'launchAtLogin': False}})
    time.sleep(2)
    ctx.expect(bool(entry()), 'the desktop has an entry that starts put.gd at a login')
    frame(ctx, 'on', 0)
    socket = 'test -S ' + shlex.quote(ctx.target.socket)

    def login():
        """As the desktop does at a login: start what the entry names."""
        entry('start')
        ctx.wait(lambda: ctx.shell(socket)['returncode'] == 0, 'the entry starts put.gd', timeout=20)
        ctx.expect(call(ctx, 'ui.snapshot')['build'].get('version'), 'the put.gd that it started answers')
        call(ctx, 'ui.quit')
        ctx.wait(lambda: ctx.shell(socket)['returncode'] != 0, 'it quits again', timeout=15)
    scope.restart({}, before=login)
    opened(ctx, 0)
    live_click(ctx, 'launchAtLogin')
    saved(ctx, 'preferences.launchAtLogin', False, 0)
    ctx.wait(lambda: entry() is None, 'the entry is gone')
    frame(ctx, 'off', 0)


@recipe('settings.update-toggle', needs=('settings-update-feed',), timeout=1200, red=no_effect)
def update_toggle(ctx):
    """Off: the time of the check after a start passes and the update server is not asked. On: it is asked, and Nightly asks for the nightly version."""
    opened(ctx, 0, fixture='settings-update-feed')
    scope = ctx._fixture_manager.scope
    feed = ctx.fixture('settings-update-feed')
    if not feed.supported:
        ctx.blocked('this build does not check for updates')
    left = lambda: _script(ctx, NEXT, call(ctx, 'update.status')['nextCheckAt'])
    # put.gd checks 5 to 15 minutes after a start, at random; take an early one.
    for _ in range(12):
        if float(left()) < 420:
            break
        scope.restart({})
    due = time.monotonic() + float(left())
    opened(ctx, 0, fixture='settings-update-feed')
    ctx.expect(not feed.ledger(), 'the server was not asked yet')
    live_click(ctx, 'checkForUpdates')
    saved(ctx, 'preferences.updates.check', False, 0)
    frame(ctx, 'off', 0)
    _changed(ctx, {'preferences': {'updates': {'check': True}}})
    while time.monotonic() < due + 10:
        time.sleep(5)
    ctx.expect(not feed.ledger(), 'with the check off, the server is not asked when the time comes')
    ctx.view('ui.show', {'view': 'settings'})
    live_click(ctx, 'checkForUpdates')
    saved(ctx, 'preferences.updates.check', True, 0)
    ctx.wait(lambda: feed.ledger(), 'with the check on, the server is asked', timeout=15)
    asked = len(feed.ledger())
    index, other = (0, 'stable') if feed.channel == 'nightly' else (1, 'nightly')
    choose(ctx, 'updateChannel', index)
    ctx.wait(lambda: any(r['channel'] == other for r in feed.ledger()[asked:]), 'the other channel asks for its own newest version', timeout=15)
    frame(ctx, 'on', 0)


NEXT = """import sys
from datetime import datetime, timezone
print((datetime.fromisoformat(sys.argv[1].replace('Z', '+00:00')) - datetime.now(timezone.utc)).total_seconds())
"""


# --- Desktop notifications

@recipe('settings.notifications', needs=OUTPUT, timeout=240, red=no_effect)
def notifications(ctx):
    """Off: an upload ends and the desktop shows nothing. On: it shows Upload complete."""
    opened(ctx, 0, fixture='diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    arrived = lambda: [n for n in ctx.notifications() if n['summary'] == 'Upload complete']
    for wanted in (False, True):
        ctx.view('ui.show', {'view': 'settings'})
        live_click(ctx, 'notifications')
        saved(ctx, 'preferences.notifications', wanted, 0)
        _changed(ctx, {'preferences': {'notifications': not wanted}})
        before = len(arrived())
        _upload(ctx, _files(ctx, 'notify-' + str(wanted), **{'notify%d__png' % wanted: 2 + wanted}))
        if wanted:
            ctx.wait(lambda: len(arrived()) == before + 1, 'the desktop shows one notification for the upload')
        else:
            time.sleep(4)
            ctx.expect(len(arrived()) == before, 'the desktop shows no notification')
        ctx.frame('on' if wanted else 'off')


# --- The diagnostics package

PACKED = '''import json, sys, zipfile
from pathlib import Path
path = Path(sys.argv[1])
if not path.is_file():
    print('null'); sys.exit()
with zipfile.ZipFile(path) as packed:
    print(json.dumps({'bad': packed.testzip(), 'names': packed.namelist(), 'told': [n for n in packed.namelist() if sys.argv[2].encode() in packed.read(n)]}))
'''
SECRET_NAME = 'holidaywithanna'


def _package(ctx, failed=False):
    """An upload with a name that nobody else should read, then Create… is clicked. A package tells of failed uploads only."""
    ctx.fixture('diagnostics-upload')
    ctx._fixture_manager.scope.initialize()
    if failed:
        breaks.server_stops(ctx)
    _upload(ctx, _files(ctx, 'named', **{SECRET_NAME + '__png': 4}), state='failed' if failed else 'completed')
    patch(ctx, {'preferences': {'notifications': False}})   # a banner would lie over the window's buttons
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


def _package_gone(ctx):
    """Red: the ZIP that put.gd says it saved is not on the disk."""
    ctx.expect(ctx.shell('rm -- ' + shlex.quote(settings.package(ctx)['saved']['path']))['returncode'] == 0, 'the ZIP is removed')


@recipe('advanced.create-package', 'diagnostics.save', needs=OUTPUT, timeout=240, red=_package_gone)
def package_save(ctx):
    """Create… and Save package, by click and with Return: each time a whole ZIP with the listed files, and no file names in it."""
    _package(ctx, failed=True)
    settings.package_frame(ctx, 'before')
    paths = []
    for how, save in (('click', lambda ctx: settings.package_click(ctx, 'savePackage')), ('Return', lambda ctx: (ctx.focus('diagnostics'), ctx.keys('Return')))):
        if paths:
            _package_opens(ctx)
        listed = settings.package(ctx)['preview']['files']
        paths.append(_package_saved(ctx, save)['path'])
        ctx.break_here()
        packed = _packed(ctx, paths[-1])
        ctx.expect(packed and packed['bad'] is None, 'the ZIP of ' + how + ' is on the disk and whole')
        ctx.expect(sorted(packed['names']) == sorted(listed), 'it holds exactly the files that the window listed')
        ctx.expect(not packed['told'], 'no file in it has the name of the upload')
        settings.package_frame(ctx, 'saved-' + how)
        settings.package_click(ctx, 'closePackage')
        ctx.wait(lambda: not settings.package(ctx)['open'], 'the window closes')
    ctx.expect(paths[0] != paths[1], 'the second package does not replace the first')


@recipe('diagnostics.include-names', needs=OUTPUT, timeout=240, red=lambda ctx: settings.package_click(ctx, 'includeFileNames'))
def package_names(ctx):
    """Include file names: the saved ZIP names the upload. The next package starts without it and doesn't."""
    _package(ctx, failed=True)
    ctx.expect(settings.package(ctx)['includeNames'] is False, 'names are left out at first')
    settings.package_click(ctx, 'includeFileNames')
    ctx.break_here()
    ctx.wait(lambda: not settings.package(ctx)['previewing'], 'the preview is ready')
    settings.package_frame(ctx, 'names')
    ctx.expect(bool(_packed(ctx, _package_saved(ctx)['path'])['told']), 'the ZIP has the name of the upload')
    settings.package_click(ctx, 'closePackage')
    _package_opens(ctx)
    ctx.expect(settings.package(ctx)['includeNames'] is False, 'the next package leaves names out again')
    ctx.expect(not _packed(ctx, _package_saved(ctx)['path'])['told'], 'the next ZIP has no name of the upload')
    settings.package_click(ctx, 'closePackage')


@recipe('diagnostics.contents', needs=OUTPUT, timeout=240, red=lambda ctx: settings.package_click(ctx, 'packageContentsToggle'))
def package_contents(ctx):
    """Package contents shows a list, and the ZIP holds exactly what the list names."""
    _package(ctx)
    shown = lambda: [node for node in ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': ctx.geometry('diagnostics')['pid']})
                     if node.get('objectName') == 'packageContents']
    ctx.expect(not shown(), 'the list is closed at first')
    settings.package_click(ctx, 'packageContentsToggle')
    ctx.break_here()
    ctx.wait(shown, 'the list shows')
    settings.package_frame(ctx, 'list')
    text = (shown()[0].get('name') or shown()[0].get('text') or '').replace('\u2011', '-')
    packed = _packed(ctx, _package_saved(ctx)['path'])
    ctx.note('the list: ' + json.dumps(text)[:1500])
    ctx.expect(all(name in text for name in packed['names']), 'the list names every file in the ZIP')
    settings.package_click(ctx, 'closePackage')


def _package_again(ctx):
    """Red: the window is still there after the click."""
    ctx.view('ui.diagnostics', {'action': 'openPackage'})


@recipe('diagnostics.close', needs=OUTPUT, timeout=240, red=_package_again)
def package_close(ctx):
    """Cancel closes the window and saves nothing; Close, after saving, closes it and leaves the ZIP."""
    _package(ctx)
    folder = settings.package(ctx)['preview']['folder']
    zips = lambda: ctx.shell('ls ' + shlex.quote(folder) + ' 2>/dev/null')['stdout'].split('\n')[:-1]
    before = zips()
    settings.package_click(ctx, 'closePackage')
    ctx.break_here()
    ctx.wait(lambda: not settings.package(ctx)['open'] and not ctx.windows({'name': 'Create diagnostics package — put.gd'}), 'Cancel closes the window')
    ctx.expect(zips() == before, 'Cancel saves nothing')
    ctx.frame('cancelled')
    _package_opens(ctx)
    path = _package_saved(ctx)['path']
    settings.package_click(ctx, 'closePackage')
    ctx.wait(lambda: not settings.package(ctx)['open'], 'Close closes the window')
    ctx.expect(_packed(ctx, path) is not None, 'the ZIP is still there')
    ctx.frame('closed')


@recipe('diagnostics.upload', needs=OUTPUT, destinations=('local',), timeout=240, red=breaks.server_stops)
def package_upload(ctx):
    """Also upload: the link on the clipboard gives back exactly the ZIP that was saved."""
    _package(ctx)
    settings.package_frame(ctx, 'before')
    ctx.break_here()
    done = _package_saved(ctx, upload=True)
    ctx.expect(bool(done.get('link')) and not done.get('uploadError'), 'the package is uploaded')
    _clipboard_is(ctx, done['link'], 'its link is on the clipboard')
    disk, served = _digests(ctx, [done['path']], [done['link']])
    ctx.expect(disk[done['path']] and disk[done['path']] == served[done['link']], 'the link gives back the ZIP that was saved')
    settings.package_frame(ctx, 'after')
    settings.package_click(ctx, 'closePackage')


# --- The look of the window

# KDE keeps the choice in one file, which gets its own bytes back at the end.
SCHEME = """import os, shutil, subprocess, sys
from pathlib import Path
what, spare = sys.argv[1], Path(sys.argv[2])
home = dict(os.environ)
home.pop('XDG_CONFIG_HOME', None)
file = Path.home() / '.config' / 'kdeglobals'
def scheme(name):
    subprocess.run(['plasma-apply-colorscheme', name], env=home, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
if what == 'now':
    print(next(l.split()[1] for l in subprocess.run(['plasma-apply-colorscheme', '--list-schemes'], env=home, capture_output=True, text=True, timeout=20).stdout.splitlines() if '(current' in l))
elif what == 'keep':
    shutil.copy2(file, spare)
elif what == 'back':
    scheme(sys.argv[3])
    shutil.copy2(spare, file)
else:
    scheme(what)
"""


@recipe('settings.theme', timeout=300, red=no_effect)
def appearance(ctx):
    """Light and Dark colour the open window, and Match the desktop follows the desktop when that changes."""
    themes(ctx)


def themes(ctx, fixture='settings'):
    if ctx.profile.get('compositor', {}).get('kind') != 'kwin-script':
        ctx.blocked('this check changes the colours of a KDE desktop')
    opened(ctx, 0, fixture=fixture)
    scope = ctx._fixture_manager.scope
    scope.initialize()
    spare = scope.root + '/kdeglobals'
    desktop = lambda *what: _script(ctx, SCHEME, what[0], spare, *what[1:]).strip()

    def colour():
        """How bright the drawn window is, from black (0) to white (255)."""
        box = ctx.geometry('settings')
        scale = box.get('scale', 1)
        left, top = ((box[k] - box.get('screen_' + k, 0)) * scale for k in ('x', 'y'))
        image = ctx.target.capture_image(box.get('head', 0)).convert('L')
        points = [image.getpixel((round(left + box['width'] * scale * (c + .5) / 20), round(top + box['height'] * scale * (r + .5) / 20))) for r in range(20) for c in range(20)]
        return sorted(points)[200]
    is_drawn = {'light': lambda: colour() > 200, 'dark': lambda: colour() < 70}
    for theme, other in (('light', 'dark'), ('dark', 'light')):
        live_click(ctx, 'schemeCard_' + theme)
        saved(ctx, 'preferences.appearance.theme', theme, 0)
        _changed(ctx, {'preferences': {'appearance': {'theme': other}}})
        time.sleep(1)
        ctx.wait(is_drawn[theme], 'the window is drawn ' + theme)
        ctx.frame(theme, window='settings')
    before = desktop('now')
    desktop('keep')
    scope.defer("the desktop's own colours", lambda: desktop('back', before), priority=700)
    live_click(ctx, 'schemeCard_system')
    saved(ctx, 'preferences.appearance.theme', 'system', 0)
    for scheme, theme in (('BreezeDark', 'dark'), ('BreezeLight', 'light')):
        desktop(scheme)
        ctx.wait(is_drawn[theme], 'the desktop turns ' + theme + ', and so does the window')
        ctx.frame('desktop-' + theme)
