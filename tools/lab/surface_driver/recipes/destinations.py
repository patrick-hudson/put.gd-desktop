"""Destinations real-input recipes; no live provider accounts.

Uses the core's owned guest loopback server and fake keyring fixture. No live
provider accounts enter this lane. Synthetic credential values stay in memory
and use the core secret-safe typing and frame-masking contracts.
"""
from __future__ import annotations

from copy import deepcopy
from functools import wraps
import hashlib
import ipaddress
import json
import time
from pathlib import PurePosixPath
from urllib.parse import urlsplit

from tools.lab.surface_driver.api import RecipeBlocked, recipe
from . import in_turn
from .breaks import python, settings_not_saved
from .settings_input import enter_text

REFERENCE = '04-destinations-s3'
CORE_ISSUE = 666
NEEDS = ()


def _result(value):
    return value.get('result', value)


def _get(ctx):
    return _result(ctx.call('settings.get'))


def _fixture(ctx, name='destinations'):
    f = ctx.fixture(name)
    if not isinstance(f, dict) or f.get('private') is not True:
        ctx.blocked('Need a clean private destinations resident fixture (#666).', issue=CORE_ISSUE)
    path = PurePosixPath(f.get('config_path', ''))
    if not path.is_absolute() or path.name != 'config.json':
        ctx.blocked('Private fixture must identify its exact config.json.', issue=CORE_ISSUE)
    p = deepcopy(f.get('profile', {}))
    endpoint = urlsplit(p.get('settings', {}).get('endpoint', ''))
    try:
        loopback = ipaddress.ip_address(endpoint.hostname or '').is_loopback
    except ValueError:
        loopback = False
    if (p.get('provider') != 's3' or not loopback or endpoint.scheme != 'http'
            or endpoint.username or endpoint.password or endpoint.query or endpoint.fragment):
        ctx.blocked('Only a loopback S3 fixture is allowed in this lane.', issue=CORE_ISSUE)
    ctx.expect(_get(ctx)['metadata']['path'] == str(path), 'resident uses the exact private config')
    script = """import json,os,stat
from pathlib import Path
p=Path(PATH)
root=Path(os.environ['XDG_CONFIG_HOME'])
s=root.lstat()
ok=(root.is_absolute() and root.resolve()==root and root!=Path.home()/'.config'
    and stat.S_ISDIR(s.st_mode) and s.st_uid==os.getuid() and not s.st_mode & 0o077
    and p==root/'putgd/config.json' and p.resolve()==p)
print(json.dumps({'privateConfig':ok}))
""".replace('PATH', repr(str(path)))
    checked = ctx.shell("python3 - <<'PY'\n" + script + '\nPY\n')
    if checked['returncode'] != 0 or json.loads(checked['stdout']) != {'privateConfig': True}:
        ctx.blocked('Target XDG config must be private, owned and isolated from the user config.', issue=CORE_ISSUE)
    return f, p


def _patch(ctx, patch):
    current = _get(ctx)
    reply = ctx.call('settings.patch', {
        'expectedRevision': current['metadata']['observedRevision'], 'patch': patch})
    ctx.expect(not reply.get('error'), 'non-secret fixture settings patch accepted')


def _frame(ctx, label, reference=REFERENCE):
    return ctx.frame(label, window='destinations', reference=reference)


def _failure_frame(function):
    """Retain a referenced after-frame on refusal/failure, preserving its cause.

    The core masks declared secret controls before writing any frame, including
    failures during synthetic credential entry or reveal.
    """
    @wraps(function)
    def capture(ctx):
        try:
            return function(ctx)
        except Exception as error:
            try:
                _frame(ctx, 'after-failure')
            except Exception:
                pass  # The core also retains a full-screen failure witness.
            raise
    return capture


def _open(ctx, count=1, *, saved_credentials=False, fixture='destinations'):
    f, p = _fixture(ctx, fixture)
    profiles = []
    for index in range(count):
        item = deepcopy(p)
        # The fixture's resident cache is keyed by profile ID and reference.
        # Keep that identity when exercising its pre-unlocked credentials.
        if not (saved_credentials and index == 0):
            item['id'] = 'surface-destination-' + str(index + 1)
        item['label'] = 'Surface destination ' + str(index + 1)
        if not saved_credentials:
            item['credentials'] = {'mode': 'session', 'reference': None}
        profiles.append(item)
    # This is setup, never the interaction claimed by the recipe. Remove old
    # profile references too, including the optional recording route.
    actions = {name: {'destination': 'local', 'profileId': None,
                      'publicationMode': 'default', 'shortcut': ''}
               for name in ('region', 'window', 'desktop', 'clipboard', 'edit', 'record')}
    _patch(ctx, {'profiles': profiles, 'actions': actions,
                 'captureDefaults': {'destination': 'local', 'profileId': None,
                                     'publicationMode': 'default'},
                 'archive': {'keepUploads': True},
                 'preferences': {'unlockCredentialsAtStartup': False,
                                 'appearance': {'theme': 'dark'}}})
    ctx.view('ui.show', {'view': 'destinations'})
    if ctx.profile.get('settings', {}).get('foreground_script'):
        from .settings_input import prepare
        prepare(ctx)
    _saved(ctx, lambda doc: doc['profiles'] == profiles, 'known destination fixture')
    ctx.use_catalog('destinations', REFERENCE)
    _wheel(ctx, 30)
    # The clean fixture opens its first profile. Rail selection is exercised
    # by the list/reorder recipes themselves, not as unrelated setup input.
    _frame(ctx, 'before')
    return f, profiles


def _saved(ctx, predicate, what):
    accepted = ctx.wait(lambda: (value if predicate(value['document']) else None)
                        if (value := _get(ctx)) else None, what)
    # An independent disk assertion. Output contains booleans only, never the
    # document, keyring values, user paths or raw input.
    path = accepted['metadata']['path']
    expected = hashlib.sha256(json.dumps(accepted['document'], sort_keys=True, separators=(',', ':'), ensure_ascii=True).encode()).hexdigest()
    script = """import hashlib,json,os,stat
from pathlib import Path
p=Path(PATH)
s=p.lstat()
ok=stat.S_ISREG(s.st_mode) and s.st_uid==os.getuid() and not s.st_mode & 0o077
raw=p.read_text()
doc=json.loads(raw)
# put.gd leaves an action the user never set out of the file (#2803); settings.get lists it as an empty hotkey.
for name in UNSET: doc['actions'].setdefault(name,{'shortcut':''})
forbidden={'accessKey','secretKey','sessionToken','password'}
def clean(x):
    if isinstance(x,dict): return not forbidden.intersection(x) and all(clean(v) for v in x.values())
    if isinstance(x,list): return all(clean(v) for v in x)
    return True
print(json.dumps({'matches':ok and hashlib.sha256(json.dumps(doc,sort_keys=True,separators=(',', ':'),ensure_ascii=True).encode()).hexdigest()==EXPECTED,'referencesOnly':clean(doc)}))
""".replace('PATH', repr(path)).replace('EXPECTED', repr(expected)).replace(
        'UNSET', repr([name for name, action in accepted['document']['actions'].items() if action == {'shortcut': ''}]))
    disk = ctx.shell('python3 - <<\'PY\'\n' + script + '\nPY\n')
    ctx.expect(disk['returncode'] == 0, 'private config inspected without printing contents')
    flags = json.loads(disk['stdout'])
    ctx.expect(flags == {'matches': True, 'referencesOnly': True}, 'disk matches accepted config and contains references only')
    return accepted['document']


def _wheel(ctx, clicks):
    geometry = ctx.geometry('destinations')
    scale = geometry.get('scale', 1)
    ctx.scroll(round((geometry['x'] - geometry.get('screen_x', 0) + geometry['width'] - 24) * scale),
               round((geometry['y'] - geometry.get('screen_y', 0) + geometry['height']/2) * scale),
               clicks, head=geometry.get('head', 0), search=True)


def _click(ctx, control, *, window='destinations'):
    options = ctx.profile.get('settings', {})
    fixed = control in ('destinationList', 'addS3Destination', 'destinationActions',
                        'makeDefaultDestination', 'reloadDestinationConflict', 'text:Retry saving')
    if window == 'destinations' and ((ctx.profile.get('session') == 'wayland' and not fixed) or
            (options.get('foreground_script') and control in options.get('live_controls', {}))):
        from .settings_input import click
        return click(ctx, control)
    if window != 'destinations' and not ctx.profile.get('windows', {}).get(window, {}).get('popup'):
        _question(ctx, window)      # it was asked for a moment ago; a menu has no window that could be waited for
    for attempt in range(12 if window == 'destinations' else 1):
        try:
            return ctx.click(control, window=window)
        except RecipeBlocked as error:
            if window != 'destinations' or not any(reason in str(error) for reason in
                    ('0 matches', 'falls outside compositor frame', 'clipped')):
                raise
            _wheel(ctx, 40 if attempt == 0 else -3)
    ctx.blocked('Destination control remains outside its live viewport: ' + control, issue=856)


def _edit(ctx, control, text):
    if ctx.profile.get('session') == 'wayland':
        from .settings_input import field_click
        field_click(ctx, control)
    else:
        _click(ctx, control)
    ctx.keys('Ctrl+A')
    enter_text(ctx, text)
    ctx.keys('Tab')


def _choose(ctx, control, index):
    _click(ctx, control)
    ctx.keys('Esc', 'Alt+Down', 'Home', *(['Down'] * index), 'Return', 'Tab')


def _selected(ctx, index):
    _click(ctx, 'destinationList')
    ctx.keys('Home', *(['Down'] * index))


def _accessible(ctx, control):
    query = {'owned': True, 'visible': True, 'objectName': control}
    rows = ctx.accessible(query)
    if not rows:
        # Qt 6.4 omits exported IDs; use the profile's exact accessible label
        # and role. Geometry and foreground still come from core witnesses.
        alias = ctx.profile.get('live_controls', {}).get(control)
        if alias:
            rows = ctx.accessible({'owned': True, 'visible': True, **alias})
            if not rows and alias.get('role') == 'password text':
                # After Show the same field is an ordinary one to a screen reader (Mint, 2026-12-23).
                rows = ctx.accessible({'owned': True, 'visible': True, **alias, 'role': 'text'})
    if len(rows) != 1 or not isinstance(rows[0], dict):
        ctx.blocked('Need one current non-secret accessible control: ' + control, issue=856)
    return rows[0]


def _rows(ctx):
    """The destinations in the list on the left, from top to bottom."""
    rail = _accessible(ctx, 'destinationList')
    return sorted(ctx.accessible({'owned': True, 'role': 'list item', 'within': rail['rect'], 'visible': True, 'showing': True}),
                  key=lambda row: row['bounds']['y'])


def _listed(ctx, labels, what):
    ctx.wait(lambda: [row['name'].split('\n')[0] for row in _rows(ctx)] == labels, what)


def _confirmation_capture(ctx, window):
    if not ctx.profile.get('catalog_windows', {}).get(window):
        ctx.blocked('Need an actual destination confirmation capture with a controls inventory (#722).', issue=722)


def _question(ctx, window):
    # QMenu delivery and modal creation are asynchronous. Observe the actual
    # owned dialog before asking the evidence layer to crop it, or clicking in it.
    def ready():
        try:
            return ctx.geometry(window)
        except RecipeBlocked:
            return None
    ctx.wait(ready, 'owned destination confirmation is visible: ' + window)


def _confirmation_frame(ctx, window):
    _question(ctx, window)
    reference = ctx.profile['catalog_windows'][window][0]
    ctx.frame('confirmation', window=window, reference=reference)


def _state(ctx, control, key):
    if control == 'destinationConflictBanner' and key == 'visible':
        # Draft/conflict flags deliberately stay in the helper. Its public
        # diagnostics expose the actual, nonsecret autosave footer instead.
        return ctx.call('ui.diagnostics', {'action': 'inspect'}).get('autosave') == 'Settings changed elsewhere — reload to continue.'
    if control == 's3BucketError' and key == 'text':
        rows = ctx.accessible({'owned': True, 'visible': True, 'objectName': control})
        if rows:
            ctx.expect(len(rows) == 1, 'one owned bucket validation label')
            row = rows[0]
            if not row.get('visible', True):
                return ''
            if text := row.get('text') or row.get('name', ''):
                return text
        description = _accessible(ctx, 's3Bucket').get('description', '')
        if '\n' in description:
            return description.rsplit('\n', 1)[1]
        # What is refused while put.gd saves by itself is said only at the foot of the page, on purpose: nothing appears
        # under a value that somebody is still typing (SettingsWindow.cpp, "the footer says why").
        said = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'name': 'Invalid S3 settings: *'})
        return said[0]['name'] if said else ''
    row = _accessible(ctx, control)
    if key in ('focused', 'checked', 'expanded'):
        row = row.get('states', {})
    if key not in row:
        ctx.blocked('Accessible control lacks required non-secret state: ' + control + '/' + key, issue=CORE_ISSUE)
    return row[key]


@recipe('destinations.add-credentials', needs=NEEDS, destinations=('local',), red=lambda ctx: _click(ctx, 's3Bucket'))
@_failure_frame
def add_credentials(ctx):
    _open(ctx)
    ctx.wait(lambda: _state(ctx, 'addDestinationCredentials', 'visible'), 'missing credential action appears')
    _click(ctx, 'addDestinationCredentials', window='destinations')
    ctx.break_here()
    ctx.expect(_state(ctx, 'credentialAccessKey', 'focused') is True, 'the access key field has the keyboard')
    _saved(ctx, lambda doc: doc['profiles'][0]['credentials'] == {'mode': 'session', 'reference': None}, 'focus action preserves credential reference')
    _frame(ctx, 'after', '18-destination-credentials-compact')


@recipe('destinations.rename', needs=NEEDS, destinations=('local',), red=settings_not_saved)
@_failure_frame
def rename(ctx):
    _, profiles = _open(ctx)
    ctx.break_here()
    _click(ctx, 'destinationActions', window='destinations')
    _click(ctx, 'text:Rename destination', window='destinationActionsMenu')
    _edit(ctx, 'destinationLabel', 'Renamed surface destination')
    _saved(ctx, lambda doc: doc['profiles'][0]['label'] == 'Renamed surface destination'
           and doc['profiles'][0]['id'] == profiles[0]['id'], 'rename autosaved without changing identity')
    _listed(ctx, ['Renamed surface destination'], 'the list shows the new name')
    _frame(ctx, 'after')


@recipe('destinations.actions-menu', needs=NEEDS, destinations=('local',), timeout=600, red=in_turn.red)
@in_turn.check
@_failure_frame
def actions_menu(ctx):
    """Every entry of the ⋯ menu, for the middle one of three destinations: a new name, another service, up, down, its details, and remove."""
    from . import settings
    from .breaks import write_clipboard
    first, middle, last = (p['label'] for p in _open(ctx, 3)[1])
    named = lambda label: next((p for p in _get(ctx)['document']['profiles'] if p['label'] == label), None)
    order = lambda: [p['label'] for p in _get(ctx)['document']['profiles']]
    old, new = named(middle), 'Renamed by hand'
    _selected(ctx, 1)
    ctx.wait(lambda: _accessible(ctx, 'destinationLabel').get('text') == middle, 'the middle destination is open')

    def pick(*entries):
        _click(ctx, 'destinationActions', window='destinations')
        for index, entry in enumerate(entries):
            item = {'owned': True, 'pid': ctx.geometry('destinations')['pid'], 'name': entry, 'visible': True, 'showing': True}
            ctx.wait(lambda: any(node['role'] in ('menu', 'menu item') for node in ctx.accessible(item)), 'the menu shows ' + entry)
            if index + 1 < len(entries):
                ctx.hover_accessible(item)
        ctx.frame('menu-' + entries[-1].strip('…').replace(' ', '-').lower())
        _click(ctx, 'text:' + entries[-1], window='destinationActionsMenu')

    def step(entry, do, right, shows):
        """RIGHT looks at the file that put.gd saved; the list on the screen has to agree with it."""
        listed = lambda: [row['name'].split('\n')[0] for row in _rows(ctx)]

        def seen():
            try:
                in_turn.stays(ctx, lambda: right() and listed() == order(), shows)
            finally:
                in_turn.found(ctx, picked=entry, names_in_the_file=order(), names_in_the_list=listed())
        in_turn.act(ctx, do, seen, shows=shows)
        ctx.focus('destinations')
        _frame(ctx, 'after-' + entry.replace(' ', '-').lower())

    def rename_it():
        pick('Rename destination')
        ctx.wait(lambda: _state(ctx, 'destinationLabel', 'focused') is True, 'the cursor is in the name')
        ctx.type_text(new)      # the old name is selected, so this replaces it
        ctx.keys('Tab')
    step('Rename destination', rename_it, lambda: named(new) == dict(old, label=new), 'Rename destination: what is typed is the new name, and nothing else changes')
    step('Move up', lambda: pick('Move up'), lambda: order() == [new, first, last], 'Move up puts it before the first one')

    def down_twice():
        pick('Move down')
        ctx.wait(lambda: order() == [first, new, last], 'one place down')
        pick('Move down')
    step('Move down', down_twice, lambda: order() == [first, last, new], 'Move down, twice, puts it after the last one')

    write_clipboard(ctx, 'text from before')
    copies = 'Copy details copies this destination, without a key'

    def copied():
        def there():
            try:
                value = json.loads(settings.clipboard_text(ctx))
            except (ValueError, TypeError):
                return False, False
            secret = {'accessKey', 'secretKey', 'sessionToken', 'password'}
            clean = lambda part: all(map(clean, part)) if isinstance(part, list) else not isinstance(part, dict) or (
                not secret & set(part) and all(map(clean, part.values())))
            return isinstance(value, dict) and all(value.get(key) == named(new)[key] for key in ('id', 'label', 'provider', 'settings')), clean(value)
        try:
            ctx.wait(lambda: there() == (True, True), copies)
        finally:
            in_turn.found(ctx, picked='Copy details', **dict(zip(('it_is_this_destination', 'no_key_in_it'), there())))
    in_turn.act(ctx, lambda: pick('Copy details'), copied, shows=copies)

    def other_service():
        pick('Storage service', 'Backblaze B2')
        _edit(ctx, 's3Bucket', 'surface-other-service')     # put.gd saves it once what the new service needs is there
    step('Storage service', other_service, lambda: named(new)['provider'] == 'backblaze-b2' and named(new)['id'] == old['id'],
         'Storage service, Backblaze B2 makes it a Backblaze destination')

    asks, three, asked = 'Remove destination asks first, and Cancel keeps it', _get(ctx)['document']['profiles'], []

    def ask():
        pick('Remove destination…')
        _confirmation_frame(ctx, 'confirmDestinationRemove')
        asked.append(True)
        _click(ctx, 'text:Cancel', window='confirmDestinationRemove')

    def kept():
        now = _get(ctx)['document']['profiles']
        in_turn.found(ctx, picked='Remove destination', it_asked=bool(asked), all_three_are_left=now == three)
        ctx.expect(asked and now == three, asks)
    in_turn.act(ctx, ask, kept, shows=asks)
    in_turn.end(ctx)


@recipe('destinations.s3-service', needs=NEEDS, destinations=('local',), timeout=240, red=in_turn.red)
@in_turn.check
@_failure_frame
def service(ctx):
    """Amazon S3 saves Amazon's own address for the region. Other brings the old address and region back. Nothing is uploaded or tested."""
    _, profiles = _open(ctx)
    old = profiles[0]['settings']
    for index, name, endpoint in ((0, 'Amazon S3', 'https://s3.%s.amazonaws.com' % old['region']), (1, 'Other S3-compatible', old['endpoint'])):
        shows = name + ' saves ' + ("Amazon's address for the region" if index == 0 else 'the old address and region again')

        def seen():
            try:
                _saved(ctx, lambda doc: all(doc['profiles'][0]['settings'][key] == value
                                            for key, value in (('endpoint', endpoint), ('region', old['region']))), shows)
            finally:
                now = _get(ctx)['document']['profiles'][0]['settings']
                in_turn.found(ctx, picked=name, the_address_is_the_right_one=now['endpoint'] == endpoint, the_region_is_the_right_one=now['region'] == old['region'])
        in_turn.act(ctx, lambda: _choose(ctx, 's3Service', index), seen, shows=shows)
        _frame(ctx, 'picked-%d' % index)
    in_turn.end(ctx)


BUCKET_IN_THE_FILE = """import pathlib
path, name = pathlib.Path(sys.argv[1]), sys.argv[2]
document = json.loads(path.read_text())
if name:
    document['profiles'][0]['settings']['bucket'] = name
    path.write_text(json.dumps(document))
print(json.dumps(document['profiles'][0]['settings']['bucket']))
"""


# Red: the file is looked at before the valid name is typed; the invalid one is written into it.
@recipe('destinations.autosave', needs=NEEDS, destinations=('local',), timeout=240, red=in_turn.red)
@in_turn.check
@_failure_frame
def autosave_validation(ctx):
    """A valid bucket name is saved by itself. An invalid one stays on the page, which says why, and never gets into the file."""
    _open(ctx)
    valid, invalid = 'surface-valid-bucket', 'invalid bucket with spaces'
    file = _get(ctx)['metadata']['path']

    def in_the_file(name=''):
        """The bucket that the settings file itself has, or writes another NAME into it."""
        reply = python(ctx, BUCKET_IN_THE_FILE, file, name)
        ctx.expect(reply['returncode'] == 0, "put.gd's settings file can be read")
        return json.loads(reply['stdout'])
    saves, stays = 'a valid bucket name is in the file by itself', 'an invalid bucket name is not in the file'

    def saved():
        try:
            ctx.wait(lambda: in_the_file() == valid, saves)
        finally:
            in_turn.found(ctx, typed=valid, the_file_has=in_the_file())
    in_turn.act(ctx, lambda: _edit(ctx, 's3Bucket', valid), saved, shows=saves)
    _saved(ctx, lambda doc: doc['profiles'][0]['settings']['bucket'] == valid, 'put.gd has the same')
    _frame(ctx, 'saved')

    _edit(ctx, 's3Bucket', invalid)
    ctx.wait(lambda: _state(ctx, 's3BucketError', 'text'), 'the page says what is wrong with the bucket name')
    _frame(ctx, 'invalid')

    def kept_out():
        time.sleep(2)       # put.gd saves 0.4 seconds after the last key, so the message may come before that
        has = in_the_file()
        in_turn.found(ctx, typed=invalid, the_page_shows=_state(ctx, 's3Bucket', 'text'), the_file_has=has)
        ctx.expect(has == valid, stays)
    # Last, and nothing is put back: the profile belongs to this check alone.
    in_turn.look(ctx, lambda: in_the_file(invalid), kept_out, shows=stays)
    in_turn.end(ctx)


def _order_back(ctx):
    """Red run: the destinations are in their old order again."""
    time.sleep(1)
    _patch(ctx, {'profiles': ctx.old_order})


@recipe('destinations.key-move', needs=NEEDS, destinations=('local',), red=_order_back)
@_failure_frame
def select_and_key_reorder(ctx):
    _, profiles = _open(ctx, 3)
    ctx.old_order = profiles
    names = [profile['label'] for profile in profiles]
    _selected(ctx, 1)
    ctx.wait(lambda: _state(ctx, 'destinationLabel', 'text') == names[1], 'rail selection changes editor')
    ctx.keys('Alt+Up')
    ctx.break_here()
    _saved(ctx, lambda doc: [p['id'] for p in doc['profiles']] ==
           [profiles[i]['id'] for i in (1, 0, 2)], 'Alt+Up persists order')
    _listed(ctx, [names[1], names[0], names[2]], 'the list shows the second destination first')
    _frame(ctx, 'moved')
    ctx.keys('Alt+Down')
    _saved(ctx, lambda doc: doc['profiles'] == profiles, 'Alt+Down restores order')
    _listed(ctx, names, 'the list shows the old order')
    _frame(ctx, 'after')


@recipe('destinations.list', 'destinations.drag-reorder', needs=NEEDS, destinations=('local',), timeout=240, red=in_turn.red)
@in_turn.check
@_failure_frame
def drag_reorder(ctx):
    """A click selects a destination and opens it. Dragging the first one to the end moves it there."""
    _, profiles = _open(ctx, 3)
    names = [profile['label'] for profile in profiles]
    rows = _rows(ctx)
    if len(rows) != 3 or any('bounds' not in row for row in rows):
        ctx.blocked('Need rendered destination row bounds for QMP drag (#666).', issue=CORE_ISSUE)
    box = ctx.geometry('destinations')
    scale, head = 1 if ctx.profile.get('session') == 'x11' else box.get('scale', 1), box.get('head', 0)

    def point(row, above_its_end=None):
        """The middle of a row, or this far above its lower edge, in pixels of the monitor."""
        at = row['bounds']
        y = at['height'] / 2 if above_its_end is None else at['height'] - above_its_end
        return round((at['x'] + at['width'] / 2 - box.get('screen_x', 0)) * scale), round((at['y'] + y - box.get('screen_y', 0)) * scale)
    for index, which in ((2, 'last'), (0, 'first')):
        opens = 'a click on the ' + which + ' destination of the list opens it'

        def opened():
            shown = lambda: _state(ctx, 'destinationLabel', 'text')
            try:
                ctx.wait(lambda: shown() == names[index], opens)
            finally:
                in_turn.found(ctx, clicked=names[index], the_page_shows=shown())
        in_turn.act(ctx, lambda: ctx.click_at(*point(rows[index]), head=head), opened, shows=opens, names=['destinations.list'])
    lasts = 'the first destination, dragged to the end, is the last one in the file and in the list'

    def moved():
        try:
            _saved(ctx, lambda doc: [p['id'] for p in doc['profiles']] == [profiles[i]['id'] for i in (1, 2, 0)], lasts)
            _listed(ctx, [names[1], names[2], names[0]], lasts)
        finally:
            in_turn.found(ctx, names_in_the_file=[p['label'] for p in _get(ctx)['document']['profiles']],
                          names_in_the_list=[row['name'].split('\n')[0] for row in _rows(ctx)])
    in_turn.act(ctx, lambda: ctx.drag(point(rows[0]), point(rows[2], above_its_end=2), head=head), moved, shows=lasts, names=['destinations.drag-reorder'])
    _frame(ctx, 'after')
    in_turn.end(ctx)


@recipe('destinations.add', 'confirm.add-destination-name', needs=NEEDS, destinations=('local',), timeout=300, red=in_turn.red)
@in_turn.check
@_failure_frame
def add(ctx):
    """Each of the two adds a destination of its kind, in the file and in the list, with the name that was typed."""
    _, profiles = _open(ctx)
    _confirmation_capture(ctx, 'confirmDestinationName')
    for menu_label, provider, label in (('Amazon S3 / S3-compatible', 's3', 'Added S3'),
                                        ('Backblaze B2', 'backblaze-b2', 'Added B2')):
        before = len(_get(ctx)['document']['profiles'])

        def put():
            _click(ctx, 'addS3Destination', window='destinations')
            _click(ctx, 'text:' + menu_label, window='destinationAddMenu')
            _confirmation_frame(ctx, 'confirmDestinationName')
            _click(ctx, 'class:QLineEdit', window='confirmDestinationName')
            ctx.keys('Ctrl+A')
            ctx.type_text(label)
            ctx.keys('Return')
            # The name dialog is gone; the X11 field helper's guarded point must
            # target the main window rather than the last modal selected by click.
            ctx.focus('destinations')
            # A new destination stays provisional until its required bucket is valid. If put.gd then says that it
            # couldn't save, that is a failure: nobody presses Retry saving here.
            _edit(ctx, 's3Bucket', 'surface-added-bucket')

        def new():
            return _get(ctx)['document']['profiles'][before:]
        is_added = 'the file and the list have one more destination, of the kind ' + provider

        def added():
            try:
                _saved(ctx, lambda doc: [p['provider'] for p in doc['profiles'][before:]] == [provider], is_added)
                ctx.wait(lambda: len(_rows(ctx)) == before + 1, is_added)
            finally:
                in_turn.found(ctx, added=[p['provider'] for p in new()], rows_in_the_list=len(_rows(ctx)),
                              put_gd_says=ctx.call('ui.diagnostics', {'action': 'inspect'}).get('autosave'))
        in_turn.act(ctx, put, added, shows=is_added, names=['destinations.add'])
        is_named = 'the ' + provider + ' destination has the name that was typed'

        def named():
            listed = lambda: [row['name'].split('\n')[0] for row in _rows(ctx)][before:]
            try:
                _saved(ctx, lambda doc: [p['label'] for p in doc['profiles'][before:]] == [label], is_named)
                ctx.wait(lambda: listed() == [label], is_named)
            finally:
                in_turn.found(ctx, typed=label, name_in_the_file=[p['label'] for p in new()], name_in_the_list=listed())
        now = _get(ctx)['document']['profiles']
        in_turn.setting(ctx, {'profiles': [*now[:-1], dict(now[-1], label='Some other name')]}, named, shows=is_named,
                        names=['confirm.add-destination-name'])
        _frame(ctx, 'added-' + provider)
    _saved(ctx, lambda doc: doc['profiles'][:1] == profiles, 'the first destination is as it was')
    _frame(ctx, 'after')
    in_turn.end(ctx)


@recipe('destinations.remove', needs=NEEDS, destinations=('local',), red=settings_not_saved)
@_failure_frame
def remove(ctx):
    _, profiles = _open(ctx)
    _confirmation_capture(ctx, 'confirmDestinationRemove')
    # Resolve the actual live menu item before requesting its confirmation.
    def request():
        _click(ctx, 'destinationActions', window='destinations')
        _click(ctx, 'text:Remove destination…', window='destinationActionsMenu')
    request()
    _confirmation_frame(ctx, 'confirmDestinationRemove')
    _click(ctx, 'text:Cancel', window='confirmDestinationRemove')
    _saved(ctx, lambda doc: doc['profiles'] == profiles, 'cancel removal retains destination')
    ctx.break_here()
    request()
    _click(ctx, 'confirmDiscard', window='confirmDestinationRemove')
    _saved(ctx, lambda doc: doc['profiles'] == [], 'confirm removal leaves no profiles')
    ctx.expect(_state(ctx, 'destinationsEmpty', 'visible') is True, 'empty destination state visible')
    _frame(ctx, 'after')


def _ask_to_remove(ctx, index):
    """Choose a destination in the list, and Remove destination… in its menu. The question is open then."""
    _selected(ctx, index)
    label = _get(ctx)['document']['profiles'][index]['label']
    ctx.wait(lambda: _accessible(ctx, 'destinationLabel').get('text') == label, 'the chosen destination is open')
    _click(ctx, 'destinationActions')
    _click(ctx, 'text:Remove destination…', window='destinationActionsMenu')
    _confirmation_frame(ctx, 'confirmDestinationRemove')


@recipe('confirm.remove-destination', needs=NEEDS, destinations=('local',), timeout=600, red=in_turn.red)
@in_turn.check
@_failure_frame
def remove_question(ctx):
    """The middle one of three destinations: the question names it, Cancel keeps it, and Remove destination removes it and nothing else."""
    from . import history
    question, three = 'confirmDestinationRemove', _open(ctx, 3)[1]
    _confirmation_capture(ctx, question)
    first, middle, last = three
    rest = lambda: {key: value for key, value in _get(ctx)['document'].items() if key != 'profiles'}
    settings_before = rest()
    cancel = lambda: _click(ctx, 'text:Cancel', window=question)

    names_it = 'the question names the destination that was chosen'

    def named():
        read = []
        try:
            ctx.wait(lambda: read.append(history._label_drawn(ctx, question, 'Remove *from Destinations*'))
                     or history._has_words(read[-1], 'Remove "%s" from Destinations?' % middle['label']), names_it, timeout=10)
        finally:
            in_turn.found(ctx, chosen=middle['label'], the_question_on_the_screen=read[-1:])

    def about(index):
        cancel()
        _ask_to_remove(ctx, index)
    _ask_to_remove(ctx, 1)
    in_turn.look(ctx, lambda: about(0), named, lambda: about(1), shows=names_it)

    def left(profiles, shows):
        """The file that put.gd saved and the list on the page have these destinations, and every other setting is as it was."""
        labels = [p['label'] for p in profiles]
        listed = lambda: [row['name'].split('\n')[0] for row in _rows(ctx)]
        in_file = lambda: _get(ctx)['document']['profiles']

        def seen():
            try:
                in_turn.stays(ctx, lambda: in_file() == profiles and listed() == labels and rest() == settings_before, shows)
            finally:
                in_turn.found(ctx, names_in_the_file=[p['label'] for p in in_file()], names_in_the_list=listed(),
                              other_settings_are_as_before=rest() == settings_before)
        return seen
    cancel()
    keeps = 'Cancel keeps all three destinations'
    in_turn.look(ctx, lambda: _patch(ctx, {'profiles': [first, last]}), left(three, keeps), lambda: _patch(ctx, {'profiles': three}), shows=keeps)
    ctx.focus('destinations')
    _frame(ctx, 'after-cancel')

    def remove_it():
        _ask_to_remove(ctx, 1)
        _click(ctx, 'confirmDiscard', window=question)
    removes = 'Remove destination removes this one, from the page and from the settings, and nothing else'
    in_turn.act(ctx, remove_it, left([first, last], removes), shows=removes)
    _saved(ctx, lambda doc: doc['profiles'] == [first, last], 'the settings file on the disk says the same')
    _frame(ctx, 'after-remove')
    in_turn.end(ctx)


@recipe('destinations.empty', needs=NEEDS, destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
@_failure_frame
def none_left(ctx):
    """Once the last destination is removed the page asks where captures should go. Add destination opens the list of services there, and
    Local copy settings the part of Settings about local copies."""
    from . import history
    _open(ctx)
    title, local, note = 'Where should captures go?', 'Local copy settings', 'Connect storage to upload captures and share links, or keep files on this computer.'
    asks = 'without a destination the page asks where captures should go, and says what can be done'

    def remove_it():
        _ask_to_remove(ctx, 0)
        _click(ctx, 'confirmDiscard', window='confirmDestinationRemove')

    def asked():
        read = {}

        def drawn():
            read.update({words: history._label_drawn(ctx, 'destinations', words, role)
                         for words, role in ((title, 'label'), (note, 'label'), ('Add destination', None), (local, None))})
            return all(history._has_words(read[words], words) for words in read)
        try:
            ctx.wait(drawn, asks, timeout=20)
        finally:
            in_turn.found(ctx, destinations_in_the_file=len(_get(ctx)['document']['profiles']), on_the_screen=list(read.values()))
    in_turn.act(ctx, remove_it, asked, shows=asks)
    ctx.focus('destinations')
    ctx.frame('no-destination', window='destinations')

    offers, services = 'Add destination on this page opens the list of services', ('Amazon S3 / S3-compatible', 'Backblaze B2')

    def offered():
        there = lambda: [name for name in services if ctx.accessible({'owned': True, 'pid': ctx.geometry('destinations')['pid'], 'name': name,
                                                                      'role': 'menu item', 'visible': True, 'showing': True})]
        try:
            ctx.wait(lambda: there() == list(services), offers, timeout=10)
        finally:
            in_turn.found(ctx, services_in_the_list=there())
    in_turn.act(ctx, lambda: history._click_window_node(ctx, 'destinations', {'name': 'Add destination'}), offered, shows=offers)
    ctx.frame('services')
    ctx.keys('Esc')

    opens = 'Local copy settings on this page opens the part of Settings about local copies'

    def opened():
        read = []
        try:
            ctx.wait(lambda: read.append(history._label_drawn(ctx, 'settings', 'Local copies')) or history._has_words(read[-1], 'Local copies'), opens, timeout=10)
        finally:
            in_turn.found(ctx, the_heading_on_the_screen=read[-1:])
    in_turn.act(ctx, lambda: history._click_window_node(ctx, 'destinations', {'name': local}), opened, shows=opens)
    ctx.frame('local-copies', window='settings')
    in_turn.end(ctx)


def _uploads(ctx):
    """The page's own server from now on, which refuses every upload that isn't made with the made-up keys."""
    ctx._fixture_manager.scope.initialize()
    ctx.server, ctx.uploads = ctx.fixture('loopback-s3'), 0
    ctx.server.control(checksKeys=True)


def _works_with_the_keys(ctx, identity, **told):
    """Upload a file. It gets a link only if put.gd has the right keys: the server judges them."""
    from .destinations_effects import _upload
    item, event, _ = _upload(ctx, identity, state=None)
    works = bool(item.get('link')) and item.get('uploadStatus') == 'uploaded' and bool(event) and all(event['madeWith'].values())
    in_turn.found(ctx, **told, the_upload=item.get('uploadStatus'), the_server_got_the_right_keys=bool(event) and all(event['madeWith'].values()))
    return works


def _unlocked_after_a_restart(ctx, identity):
    """Start put.gd again and ask it to unlock this destination's saved keys. Says whether it could."""
    from . import settings
    _forget_credentials(ctx)
    ctx.wait(lambda: settings.call(ctx, 'ui.snapshot').get('operationsReady'), 'put.gd has started')
    said = _ask(ctx, 'setup.unlockCredentials', {'profileId': identity, 'expectedRevision': _get(ctx)['metadata']['observedRevision']})
    if not said['ok']:
        return False
    return ctx.wait(lambda: (state if (state := ctx.call('setup.inspect', {'id': said['setupId']})['state']) != 'running' else None),
                    'the unlock ends', timeout=30) == 'completed'


@recipe('destinations.credential-mode', needs=NEEDS, destinations=('local',), timeout=600, red=in_turn.red)
@in_turn.check
@_failure_frame
def credential_mode(ctx):
    """With System keychain put.gd can use the saved keys again after a restart. With This session only they are gone.
    The keychain item is put there by the check, as if saved before: Save to keychain isn't pressed here."""
    fixture, for_session = _open(ctx)
    identity = for_session[0]['id']
    values = _synthetic_credentials(ctx, fixture)   # first: from here on all three are in the file that the keychain item is made from
    _uploads(ctx)
    _choose(ctx, 'credentialMode', 0)
    in_keychain = _saved(ctx, lambda doc: doc['profiles'][0]['credentials']['mode'] == 'keychain'
                         and doc['profiles'][0]['credentials']['reference'], 'System keychain is saved')['profiles']
    fixture.keyring.keep_as(in_keychain[0]['credentials']['reference'])
    kept, gone = 'after a restart the keys from the keychain work', 'after a restart the keys for this session are gone'

    def works(what):
        unlocked = _unlocked_after_a_restart(ctx, identity)
        return _works_with_the_keys(ctx, identity, chosen=what, unlocked_after_a_restart=unlocked)
    in_turn.setting(ctx, {'profiles': for_session}, lambda: ctx.expect(works('System keychain'), kept), shows=kept)
    ctx.view('ui.show', {'view': 'destinations'})
    ctx.use_catalog('destinations', REFERENCE)
    _choose(ctx, 'credentialMode', 1)
    _saved(ctx, lambda doc: doc['profiles'][0]['credentials'] == {'mode': 'session', 'reference': None}, 'This session only is saved')
    _type_credentials(ctx, values)
    _click(ctx, 'storeCredentials')
    ctx.wait(lambda: _hint(ctx, identity).get('available'), 'the typed keys are taken for this session')
    ctx.expect(_works_with_the_keys(ctx, identity, chosen='This session only', before_a_restart=True), 'the typed keys work in this session')
    in_turn.setting(ctx, {'profiles': in_keychain}, lambda: ctx.expect(not works('This session only'), gone), shows=gone)
    ctx.view('ui.show', {'view': 'destinations'})
    _frame(ctx, 'after', '60-credential-storage-replacement')
    in_turn.end(ctx)


ASK = '''import json,socket
from pathlib import Path
where,method,params,keys,wrong=json.loads(V)
if keys:
    given=json.loads(Path(keys).read_text())
    if wrong:given=dict(accessKey=given['secretKey'],secretKey=given['accessKey'],sessionToken=given['sessionToken'][::-1])
    params['credentials']=given
with socket.socket(socket.AF_UNIX) as peer:
    peer.settimeout(20);peer.connect(where)
    peer.sendall(json.dumps(dict(schemaVersion=1,requestId='surface',session=where,method=method,params=params)).encode()+b'\\n')
    said=json.loads(peer.makefile('rb').readline())
print(json.dumps(dict(ok=said['ok'],code=(said.get('error') or {}).get('code'),setupId=(said.get('result') or {}).get('setupId'))))
'''


def _ask(ctx, method, params, keys=None, wrong=False):
    """Ask put.gd itself, past putgd-cli. KEYS is the file with the made-up keys, which only this script reads; WRONG swaps them.
    Says whether it agreed, the error's code and the number of the job, and nothing else."""
    script = ASK.replace('V)', repr(json.dumps([ctx.target.socket, method, params, keys, wrong])) + ')', 1)
    reply = ctx.shell("python3 - <<'SD_ASK'\n" + script + '\nSD_ASK\n')
    if reply['returncode']:
        ctx.blocked('put.gd did not answer the check itself: ' + method)
    return json.loads(reply['stdout'])


def _destination_added(ctx):
    """Red run: the refused command changed the destinations after all."""
    first = _get(ctx)['document']['profiles'][0]
    _patch(ctx, {'profiles': [first, dict(first, id=first['id'] + '-2', label='Second')]})


@recipe('cli.credentials-refused', needs=NEEDS, destinations=('local',), timeout=240, red=in_turn.red)
@in_turn.check
@_failure_frame
def cli_credentials_refused(ctx):
    """putgd-cli refuses the three commands itself. In a red run the same request goes to put.gd past it, which answers something else."""
    _, profiles = _open(ctx)
    for method, what in (('setup.storeCredentials', 'to store access keys'), ('setup.storeSharePassword', 'to store the word that protects links'),
                         ('setup.revealCredentialSecret', 'to show a stored key')):
        past, shows = [], 'putgd-cli itself refuses ' + what     # a public list can't have the names of the methods

        def seen():
            if past:
                code = _ask(ctx, method, {})['code']
            else:
                reply = ctx.cli(method, '{}')  # No secret, even in a rejected command.
                said = json.loads(reply['stdout'].strip().splitlines()[-1])
                ctx.expect(reply['returncode'] != 0 and said.get('ok') is False, 'the command fails: ' + method)
                code = said['error']['code']
            in_turn.found(ctx, command=method, sent='past putgd-cli' if past else 'with putgd-cli', refused_with=code)
            ctx.expect(code == 'credentials_require_settings', shows)
        in_turn.look(ctx, lambda: past.append(True), seen, past.clear, shows=shows)
    shows = 'the refused commands change no destination'

    def unchanged():
        in_turn.found(ctx, destinations_now=len(_get(ctx)['document']['profiles']))
        _saved(ctx, lambda doc: doc['profiles'] == profiles, shows)
    in_turn.look(ctx, lambda: _destination_added(ctx), unchanged, lambda: _patch(ctx, {'profiles': profiles}), shows=shows)
    _frame(ctx, 'after')
    in_turn.end(ctx)


@recipe('destinations.help-toggles', needs=NEEDS, destinations=('local',), red=lambda ctx: _click(ctx, 's3AclModeHelp'))
@_failure_frame
def help_toggles(ctx):
    _open(ctx)
    _click(ctx, 's3AclModeHelp', window='destinations')
    ctx.expect(_state(ctx, 's3AclModeHelp', 'expanded') is True, 'bucket explanation expanded')
    _frame(ctx, 'expanded')
    _click(ctx, 's3AclModeHelp', window='destinations')
    ctx.break_here()
    ctx.expect(_state(ctx, 's3AclModeHelp', 'expanded') is False, 'bucket explanation collapsed')
    _saved(ctx, lambda doc: len(doc['profiles']) == 1, 'help leaves configuration intact')
    _frame(ctx, 'after')


def _synthetic_credentials(ctx, fixture):
    path = PurePosixPath(fixture.get('credentials_file', ''))
    root = PurePosixPath(fixture['config_path']).parents[2]
    if not (fixture.get('loopback') is True and path.is_absolute()
            and path.is_relative_to(root) and path.name == 'fake-input.json'):
        ctx.blocked('Credential entry requires the owned synthetic loopback input file.', issue=666)
    # This output travels only in the core's memory channel. Evidence.command
    # retains lengths/presence; the credential-shaped JSON is registered before
    # returning. No value is interpolated into shell text, argv or notes.
    script = """import json,os,stat,secrets
from pathlib import Path
p=Path(PATH)
s=p.lstat()
assert p.resolve()==p and stat.S_ISREG(s.st_mode) and s.st_uid==os.getuid() and not s.st_mode & 0o077
with os.fdopen(os.open(p,os.O_RDWR|os.O_NOFOLLOW),'r+') as f:
    value=json.load(f)
    # The server beside this file judges the token too, so it has to be in there.
    if not value.get('sessionToken'):
        value['sessionToken']=secrets.token_hex(16)
        f.seek(0);json.dump(value,f);f.truncate()
assert set(value)=={'accessKey','secretKey','sessionToken'}
assert value['accessKey'] and value['secretKey']
print(json.dumps(value))
""".replace('PATH', repr(str(path)))
    reply = ctx.shell("python3 - <<'SD_SYNTHETIC_INPUT'\n" + script + '\nSD_SYNTHETIC_INPUT\n')
    ctx.expect(reply['returncode'] == 0, 'owned synthetic input is available')
    values = json.loads(reply['stdout'])
    return {key: ctx.sensitive(value) for key, value in values.items()}


def _type_credentials(ctx, values):
    ctx.use_catalog('destinations', '09-stored-credential-hint')
    for control, key in (('credentialAccessKey', 'accessKey'), ('credentialSecretKey', 'secretKey'),
                         ('credentialSessionToken', 'sessionToken')):
        if ctx.profile.get('session') == 'wayland':
            from .settings_input import field_click
            field_click(ctx, control)
        else:
            _click(ctx, control)
            ctx.expect(_state(ctx, control, 'focused') is True, 'synthetic credential field has focus')
        ctx.keys('Ctrl+A')
        ctx.type_text(values[key])
        ctx.keys('Tab')


def _enter_credentials(ctx):
    fixture, profiles = _open(ctx)
    _type_credentials(ctx, _synthetic_credentials(ctx, fixture))
    _saved(ctx, lambda doc: doc['profiles'] == profiles, 'typing secrets preserves reference-only config')
    _frame(ctx, 'entered-masked', '09-stored-credential-hint')
    return profiles


def _forget_credentials(ctx):
    """put.gd restarts, so what it was given for this session is gone."""
    time.sleep(2)
    ctx.fixture('destinations').reset_credentials()


def _hint(ctx, identity):
    return ctx.call('setup.credentialHint', {'profileId': identity,
                    'expectedRevision': _get(ctx)['metadata']['observedRevision']})


@recipe('destinations.show-secret', needs=NEEDS, destinations=('local',), timeout=240, red=in_turn.red)
@in_turn.check
@_failure_frame
def show_secret(ctx):
    """Show puts the saved secret into the field, Hide covers it again. The check compares it in memory and keeps only yes or no."""
    fixture, _ = _open(ctx, saved_credentials=True)
    secret = _synthetic_credentials(ctx, fixture)['secretKey']
    ctx.use_catalog('destinations', '09-stored-credential-hint')

    def field():
        row = _accessible(ctx, 'credentialSecretKey')
        return 'the saved secret' if secret == (row.get('text') or '') else 'covered' if row.get('protected') else 'something else'

    def says(wanted, shows):
        try:
            ctx.wait(lambda: field() == wanted, shows)
        finally:
            in_turn.found(ctx, the_field_shows=field())
    for button, wanted, shows in (('Show', 'the saved secret', 'after Show the field shows the saved secret'),
                                  ('Hide', 'covered', 'after Hide the field is covered again')):
        in_turn.act(ctx, lambda: _click(ctx, 'text:' + button + ' secret access key'), lambda: says(wanted, shows), shows=shows)
        _frame(ctx, 'after-' + button.lower(), '09-stored-credential-hint')     # the driver masks the field
    in_turn.end(ctx)


@recipe('destinations.unlock-credentials', needs=NEEDS, destinations=('local',), timeout=300, red=in_turn.red)
@in_turn.check
@_failure_frame
def unlock_credentials(ctx):
    """Before Unlock an upload has no keys. After it an upload works, and the server got the saved ones."""
    _, profiles = _open(ctx, saved_credentials=True, fixture='destinations-uncached')
    identity = profiles[0]['id']
    _uploads(ctx)
    ctx.expect(not _hint(ctx, identity)['available'], 'uncached fixture has no resident credential cache')
    # Keychain profiles can be ready-to-test while still locked, so their
    # header Add credentials action is hidden. Scroll to the real unlock row.
    _wheel(ctx, -30)
    ctx.use_catalog('destinations', '09-stored-credential-hint')

    def unlock():
        _click(ctx, 'text:Unlock saved credentials', window='destinations')
        ctx.wait(lambda: _hint(ctx, identity)['available'], 'explicit unlock loads the owned fake keyring item')
    shows = 'after Unlock an upload works with the saved keys'
    in_turn.act(ctx, unlock, lambda: ctx.expect(_works_with_the_keys(ctx, identity), shows), shows=shows)
    _saved(ctx, lambda doc: doc['profiles'] == profiles, 'unlock preserves credential references')
    _frame(ctx, 'after', '09-stored-credential-hint')
    in_turn.end(ctx)


@recipe('destinations.test', needs=NEEDS, destinations=('local',), timeout=240, red=in_turn.red)
@in_turn.check
@_failure_frame
def test_connection(ctx):
    """Test sends a file to the server, opens its link and removes it again; then the list says Connected."""
    from .destinations_effects import _asked
    # The fixture pre-unlocks the owned reference. That setup is never
    # counted as a GUI unlock or connection-test interaction.
    _, profiles = _open(ctx, saved_credentials=True)
    _uploads(ctx)
    # Keychain profiles can be ready-to-test while still locked, so their
    # header Add credentials action is hidden. Scroll to the real unlock row.
    _wheel(ctx, -30)
    ctx.use_catalog('destinations', '09-stored-credential-hint')
    ctx.expect(_hint(ctx, profiles[0]['id'])['available'], 'loopback fixture supplied cached fake credentials')
    before = [len(_asked(ctx))]

    def steps():
        """What the server did with the first file that it got since then, in that order. Only a visitor's question, without
        any signature, counts as opening the link: put.gd's own signed one would say nothing about it."""
        events = [event for event in _asked(ctx)[before[0]:] if event['method'] not in ('GET', 'HEAD') or not event['signed']]
        sent = next((event['object'] for event in events if event['method'] == 'PUT'), None)
        return [event['method'] for event in events if sent and event['object'] == sent]

    def in_order():
        asked = iter(steps())
        return all(any(method in wanted for method in asked) for wanted in (('PUT',), ('GET', 'HEAD'), ('DELETE',)))
    shows = 'the server got a file, gave it out by its link and removed it'

    def seen():
        try:
            ctx.wait(in_order, shows)
        finally:
            in_turn.found(ctx, the_server_was_asked_for_the_test_file=steps())

    def test():
        _click(ctx, 'testDestination', window='destinations')
        # The status QLabel has an explicit accessible name; older Qt exposes no
        # Text interface for its message. The rendered rail's Connected state is
        # set only after this exact destination passes the GUI-initiated test.
        ctx.wait(lambda: len(ctx.accessible({'owned': True, 'role': 'list item', 'name': profiles[0]['label'] + '\nConnected',
                                             'visible': True, 'showing': True})) == 1, 'the list says Connected', timeout=45)
    in_turn.act(ctx, test, seen, shows=shows)

    def once_more():
        before[0] = len(_asked(ctx))
        _click(ctx, 'testDestination', window='destinations')
        seen()
    in_turn.look(ctx, lambda: ctx.server.control(checksKeys=True, onlySigned=True), once_more,
                 lambda: ctx.server.control(checksKeys=True), shows=shows)
    _saved(ctx, lambda doc: doc['profiles'] == profiles, 'test preserves destination settings')
    _frame(ctx, 'after')
    in_turn.end(ctx)


@recipe('destinations.conflict', needs=NEEDS, destinations=('local',), timeout=300, red=in_turn.red)
@in_turn.check
@_failure_frame
def conflict(ctx):
    """Another program changes the file while something typed isn't saved. Reload shows what the file has; Retry saving keeps both changes."""
    _, profiles = _open(ctx)
    _confirmation_capture(ctx, 'confirmDestinationReload')
    old, draft = profiles[0]['settings']['bucket'], 'invalid unsaved draft'
    bucket = lambda: _state(ctx, 's3Bucket', 'text')
    banner = lambda: _state(ctx, 'destinationConflictBanner', 'visible')

    def another_program():
        """It changes the notifications, while the page has a bucket name that can't be saved."""
        ctx.use_catalog('destinations', REFERENCE)
        _edit(ctx, 's3Bucket', draft)
        ctx.wait(lambda: _state(ctx, 's3BucketError', 'text'), 'invalid draft retained')
        changed = not _get(ctx)['document']['preferences'].get('notifications', True)
        _patch(ctx, {'preferences': {'notifications': changed}})
        ctx.wait(banner, 'external edit raises conflict banner')
        return changed
    another_program()
    ctx.use_catalog('destinations', '52-destinations-conflict')
    _frame(ctx, 'conflict', '52-destinations-conflict')
    _click(ctx, 'reloadDestinationConflict', window='destinations')
    _confirmation_frame(ctx, 'confirmDestinationReload')
    _click(ctx, 'text:Cancel', window='confirmDestinationReload')
    ctx.expect(banner() is True and bucket() == draft, 'cancel reload keeps local draft')

    def reload():
        _click(ctx, 'reloadDestinationConflict', window='destinations')
        _click(ctx, 'confirmDiscard', window='confirmDestinationReload')
        ctx.wait(lambda: not banner(), 'confirmed reload clears conflict')
    reloads = 'after Reload from file the page shows the bucket of the file'

    def from_file():
        try:
            ctx.wait(lambda: bucket() == old, reloads)
        finally:
            in_turn.found(ctx, the_page_shows=bucket(), the_file_has=_get(ctx)['document']['profiles'][0]['settings']['bucket'])
    in_turn.act(ctx, reload, from_file, shows=reloads)
    _saved(ctx, lambda doc: doc['profiles'] == profiles, 'reload discards invalid draft and preserves accepted settings')
    _frame(ctx, 'reloaded')

    elsewhere, retries = another_program(), 'after Retry saving the file has the typed bucket and the other change'
    _edit(ctx, 's3Bucket', 'surface-typed-bucket')

    def both():
        now = lambda doc: (doc['profiles'][0]['settings']['bucket'], doc['preferences'].get('notifications', True))
        try:
            _saved(ctx, lambda doc: now(doc) == ('surface-typed-bucket', elsewhere), retries)
        finally:
            has = now(_get(ctx)['document'])
            in_turn.found(ctx, typed='surface-typed-bucket', bucket_in_the_file=has[0], the_other_change_is_still_there=has[1] == elsewhere)
    in_turn.act(ctx, lambda: _click(ctx, 'text:Retry saving'), both, shows=retries)
    ctx.wait(lambda: not banner(), 'the conflict is over')
    _frame(ctx, 'after')
    in_turn.end(ctx)
