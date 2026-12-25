"""What put.gd says when the desktop's own keyring is locked, as it is after an automatic login.

The Proton Drive destination here is made up: its account reference names a session that exists nowhere,
so nobody is signed in and nothing leaves the guest.
"""
from __future__ import annotations

from functools import partial
import json
import re
import time
from types import SimpleNamespace
import uuid

from tools.lab.surface_driver import seen
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.fixtures.base import Scope
from tools.lab.surface_driver.fixtures.keyring import OWNER

from . import monitors, tray

KEY = 'Ctrl+Shift+F7'
LOCKED = "Your system keychain is locked, so put.gd can't read the saved Proton session. Unlock the keychain and try again."
SECRETS = '''import re, time
from gi.repository import Gio, GLib
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
def ask(path, interface, method, args, reply):
    asked[:] = [method, path]
    return bus.call_sync('org.freedesktop.secrets', path, interface, method, args, GLib.VariantType(reply), 0, 5000, None).unpack()
root, late, asked, hidden = '/org/freedesktop/secrets', [], [], []
def locked():
    # The first question in a fresh guest starts the keyring service. It can be late.
    began = time.monotonic()
    while True:
        try:
            return _locked()
        except GLib.Error as error:
            if Gio.DBusError.get_remote_error(error) != 'org.freedesktop.DBus.Error.UnknownMethod':
                raise
            if time.monotonic() - began > 5:
                # GNOME's service shows on the bus only the keyrings it had when it started. A login keyring that is made
                # afterwards is the default by name, and no program can ask it anything (gnome-keyring 50, #3432).
                if asked[1] != root + '/aliases/default' or root + '/collection/' not in error.message:
                    raise
                hidden[:] = [error.message]
                return True
            late[:] = [round(time.monotonic() - began, 1), error.message]
            time.sleep(.2)
def refused(error):
    # Three checks in one guest got the same error for more than five seconds each, and nothing said from whom and to which question (#3432).
    question, who, there = ' '.join(asked), 'not known', None
    try:
        call = lambda method, args, reply: bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', method, args, GLib.VariantType(reply), 0, 5000, None).unpack()[0]
        pid = call('GetConnectionUnixProcessID', GLib.Variant('(s)', ('org.freedesktop.secrets',)), '(u)')
        with open('/proc/%d/cmdline' % pid) as line:
            words = (line.read() + '\\0').split('\\0')
        # The program's name and nothing else: what follows it may be a path, a host or a token. A script's name follows its interpreter.
        script = re.match(r'(python|perl|ruby|node|gjs|bash|dash|sh)[0-9.]*$', words[0].rsplit('/', 1)[-1]) and words[1] and not words[1].startswith('-')
        who = words[1 if script else 0].rsplit('/', 1)[-1].split(' ')[0]
        there = ask(root, 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant('(ss)', ('org.freedesktop.Secret.Service', 'Collections')), '(v)')[0]
    except (GLib.Error, OSError) as other:
        there = str(getattr(other, 'message', other))[-200:]
    return {'question': question, 'answer': error.message[-200:], 'service': who, 'its keyrings': there}
def _locked():
    if ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0] == '/':
        return True   # a new Plasma user has no wallet yet
    return ask(root + '/aliases/default', 'org.freedesktop.DBus.Properties', 'Get',
               GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Locked')), '(v)')[0]
'''

# GNOME's keyring, opened with the guest login's password.
PASSWORD = '''_, session = ask(root, 'org.freedesktop.Secret.Service', 'OpenSession', GLib.Variant('(sv)', ('plain', GLib.Variant('s', ''))), '(vo)')
inside, password = 'org.gnome.keyring.InternalUnsupportedGuiltRiddenInterface', (session, b'', b'putgd-lab', 'text/plain')
def unlock(path):
    ask(root, inside, 'UnlockWithMasterPassword', GLib.Variant('(o(oayays))', (path, password)), '()')
'''

# Starts the wallet service as a login does: it gets the password's hash through a pipe, waits for one connection that
# says nothing, and opens the default wallet with it (kwallet-pam and ksecretd's --pam-login).
LOGIN = """import hashlib, os, socket, sys
from pathlib import Path
program, name = sys.argv[1:]
salt = (Path.home() / '.local/share/kwalletd' / (name + '.salt')).read_bytes()
out, into = os.pipe()
os.write(into, hashlib.pbkdf2_hmac('sha512', b'putgd-lab', salt, 50000, dklen=56))
os.close(into)
hears, says = socket.socket(socket.AF_UNIX), socket.socket(socket.AF_UNIX)
hears.bind('')
hears.listen(1)
says.connect(hears.getsockname())
says.close()
os.set_inheritable(out, True)
hears.set_inheritable(True)
os.environ.pop('XDG_SESSION_ID', None)
os.environ['PAM_KWALLET5_LOGIN'] = '1'
os.execv(program, [program, '--pam-login', str(out), str(hears.fileno())])
"""

# Plasma: a wallet with a password, opened from the password's hash as a login does, and closed by KWallet's own call.
WALLET = SECRETS + 'LOGIN = ' + repr(LOGIN) + """
import hashlib, os, subprocess, time
from pathlib import Path
name, folder = 'putgdlocked', Path.home() / '.local/share/kwalletd'
def service():
    # Who keeps the wallets: ksecretd, or on Debian 13 (Plasma 6.3) kwalletd6 itself.
    pid = bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetConnectionUnixProcessID',
                        GLib.Variant('(s)', ('org.freedesktop.secrets',)), GLib.VariantType('(u)'), 0, 5000, None).unpack()[0]
    comm = Path('/proc/%d/comm' % pid).read_text().strip()
    assert comm in ('ksecretd', 'kwalletd6'), 'the keyring belongs to ' + comm
    return pid, comm
def wallet(method, args, reply):
    return ask('/ksecretd' if service()[1] == 'ksecretd' else '/modules/kwalletd6', 'org.kde.KWallet', method, args, reply)
def default():
    return ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0]
def end():
    pid, comm = service()
    os.kill(pid, 15)
    for _ in range(100):
        if not Path('/proc/%d' % pid).exists():
            return comm
        time.sleep(.2)
    raise SystemExit('the wallet service did not end')
def by_login():
    \"\"\"KWallet 6.33 (Plasma 6.8) opens a wallet without asking for its password only while its service starts, as at a login.\"\"\"
    return service()[1] == 'ksecretd' and '"org.kde.KWallet"' not in ask('/ksecretd', 'org.freedesktop.DBus.Introspectable', 'Introspect', None, '(s)')[0]
def shut():
    # Asked while no service runs, D-Bus would start one that knows nothing of the login.
    try:
        return bus.call_sync('org.freedesktop.secrets', root + '/collection/' + name, 'org.freedesktop.DBus.Properties', 'Get',
                             GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Locked')), GLib.VariantType('(v)'), Gio.DBusCallFlags.NO_AUTO_START, 5000, None).unpack()[0]
    except GLib.Error:
        return True     # no such wallet, or the service is only starting
def as_user(*command):
    \"\"\"The check's own folders have no way to the user's services, and the wallet service doesn't read its settings there (Aurora, 2026-12-23).\"\"\"
    env = {key: value for key, value in os.environ.items() if key not in ('XDG_CONFIG_HOME', 'XDG_DATA_HOME', 'XDG_STATE_HOME', 'XDG_CACHE_HOME')}
    env['XDG_RUNTIME_DIR'] = env.get('PIPEWIRE_RUNTIME_DIR') or env['XDG_RUNTIME_DIR']
    ran = subprocess.run(command, env=env, capture_output=True, text=True, timeout=20)
    if ran.returncode:
        raise SystemExit('%s ended with %d: %s' % (command[0], ran.returncode, ran.stderr.strip()[-120:]))
def login():
    \"\"\"It opens the default wallet, and makes it if there is none. The old service ends first: KWallet's other half keeps talking to it otherwise.\"\"\"
    program = os.readlink('/proc/%d/exe' % service()[0])
    as_user('kwriteconfig6', '--file', 'kwalletrc', '--group', 'Wallet', '--key', 'Default Wallet', name)
    end()
    as_user('systemd-run', '--user', '--collect', '--quiet', 'python3', '-c', LOGIN, program, name)
def restart(label):
    \"\"\"The default collection's own object keeps the old wallet until the wallet service starts again.\"\"\"
    def shown():
        return ask(root + '/aliases/default', 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Label')), '(v)')[0]
    if shown() == label:
        return
    comm = end()
    bus.call_sync('org.kde.secretservicecompat' if comm == 'ksecretd' else 'org.kde.kwalletd6', '/', 'org.freedesktop.DBus.Peer', 'Ping', None, None, 0, 20000, None)
    assert shown() == label, 'the default wallet is still another one'
def opened():
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    salt = folder / (name + '.salt')
    if not salt.exists():
        salt.write_bytes(os.urandom(56))
    if by_login():
        if shut():
            login()
            for _ in range(100):
                if not shut():
                    break
                time.sleep(.2)
            else:
                raise SystemExit('the wallet did not open at the login')
        return
    wallet('pamOpen', GLib.Variant('(sayi)', (name, hashlib.pbkdf2_hmac('sha512', b'putgd-lab', salt.read_bytes(), 50000, dklen=56), 0)), '()')
    for _ in range(50):
        if name in wallet('wallets', None, '(as)')[0] and wallet('isOpen', GLib.Variant('(s)', (name,)), '(b)')[0]:
            return
        time.sleep(.2)
    raise SystemExit('the wallet did not open')
def close():
    if by_login():
        ask(root, 'org.freedesktop.Secret.Service', 'Lock', GLib.Variant('(ao)', ([root + '/collection/' + name],)), '(aoo)')
    else:
        wallet('close', GLib.Variant('(sb)', (name, True)), '(i)')
"""


def _plasma(ctx, scope):
    """Whether the desktop's keyring is KDE's wallet. Debian's Plasma also has GNOME's, and that one answers (2026-12-23)."""
    if not ctx.environment['desktop'].endswith(('kde-wayland', 'kde-x11')):
        return False
    if 'kwallet' not in ctx.__dict__:
        ctx.kwallet = not (scope.json(OWNER).get('provider') or '').startswith('gnome-keyring')
    return ctx.kwallet


def _wallet(ctx, scope):
    """Plasma's own wallet has no password after an automatic login, so nothing could lock it. One that has is the default until restore()."""
    ctx.wallet = ctx.__dict__.get('wallet') or scope.json(WALLET + "import json\nprint(json.dumps(default()))\n")
    said = scope.json(WALLET + """import json, traceback
def prepare():
    opened()
    ask(root, 'org.freedesktop.Secret.Service', 'SetAlias', GLib.Variant('(so)', ('default', root + '/collection/' + name)), '()')
    restart(name)
    opened()
    # KWallet calls it unlocked once an app has asked for it. It asks nobody for the password of an open wallet.
    prompt = ask(root, 'org.freedesktop.Secret.Service', 'Unlock', GLib.Variant('(ao)', ([root + '/collection/' + name],)), '(aoo)')[1]
    if prompt != '/':
        ask(prompt, 'org.freedesktop.Secret.Prompt', 'Prompt', GLib.Variant('(s)', ('',)), '()')
said = None
try:
    prepare()
except (Exception, SystemExit) as error:
    steps = [step.name for step in traceback.extract_tb(error.__traceback__) if step.name != '<module>']
    said = ' > '.join(steps) + ': ' + (type(error).__name__ if isinstance(error, OSError) else str(error)[:200] or type(error).__name__)
print(json.dumps(said))
""")
    if said:
        ctx.note('the wallet could not be prepared: ' + said)     # restore() may fail for the same reason, and its words hide these
        ctx.blocked('the wallet could not be prepared: ' + said)


def restore(ctx, scope, was):
    """Leave the keyring as it WAS: locked or not, and on Plasma the desktop's own wallet. A user who had none
    keeps the check's, open, so that it is not in the way of the checks after this one."""
    if ctx.__dict__.get('refused'):    # it was never opened, so it is as it was
        scope.python(SECRETS + PASSWORD + '''theirs, ours = %r
ask(root, 'org.freedesktop.Secret.Service', 'SetAlias', GLib.Variant('(so)', ('default', theirs)), '()')
label = ask(ours, 'org.freedesktop.DBus.Properties', 'Get', GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Label')), '(v)')[0]
assert ours != theirs and label == 'put.gd check', 'the keyring to delete is not the one of the check'
unlock(ours)       # a locked one asks for its password before it is deleted
assert ask(ours, 'org.freedesktop.Secret.Collection', 'Delete', None, '(o)')[0] == '/', "the check's keyring was not deleted"
''' % (tuple(ctx.refused),))
        ctx.refused = None
        return
    if not ctx.__dict__.get('wallet'):
        made, ctx.made_keyring = ctx.__dict__.get('made_keyring'), False      # only this check's: the next one finds a keyring
        (lock if was and not made else unlock)(ctx, scope)
        return
    if ctx.wallet == '/':
        scope.python(WALLET + 'opened()\n')
    else:
        scope.python(WALLET + "ask(root, 'org.freedesktop.Secret.Service', 'SetAlias', GLib.Variant('(so)', ('default', %r)), '()')\nrestart(%r)\n"
                     % (ctx.wallet, ctx.wallet.rsplit('/', 1)[1]))
    ctx.wallet = None   # the next check asks again


def locked(ctx, scope):
    """Whether the desktop's own default keyring is locked."""
    said, late, refused, hidden = scope.json(SECRETS + '''import json
try:
    said, no = locked(), None
except GLib.Error as error:
    said, no = None, refused(error)
print(json.dumps([said, late, no, hidden]))
''')
    if refused:
        ctx.blocked("the desktop's keyring service doesn't say whether it is locked: " + json.dumps(refused, sort_keys=True))
    if hidden:
        ctx.note("the desktop's default keyring is not there for any program: " + hidden[0][-200:])
    elif late:
        ctx.note('the keyring service answered late, after more than %s s; until then it said: %s' % tuple(late))
    return said


def opened_by_the_login(scope):
    """Plasma's own wallet open, as a login with a password leaves it, until the other fixtures are gone.

    put.gd asks KWallet whether it is locked also when the check gives it a keyring of its own. The wallet's service may
    start again here, so this comes before the fixtures that note who runs it."""
    ctx = scope.ctx
    if ctx.placement != 'guest' or not _plasma(ctx, scope) or not scope.json(SECRETS + """import json
try:       # as put.gd asks. A user without a wallet has nothing locked.
    said = bus.call_sync('org.kde.secretservicecompat', root + '/aliases/default', 'org.freedesktop.DBus.Properties', 'Get',
                         GLib.Variant('(ss)', ('org.freedesktop.Secret.Collection', 'Locked')), GLib.VariantType('(v)'), Gio.DBusCallFlags.NO_AUTO_START, 5000, None).unpack()[0]
except GLib.Error:
    said = False
print(json.dumps(said))
"""):
        return {}
    scope.defer("the desktop's wallet", lambda: restore(ctx, scope, True), priority=-200)
    _wallet(ctx, scope)
    return {'opened': True}


def lock(ctx, scope):
    """Lock it, as the desktop's own password app does."""
    if ctx.placement != 'guest':
        ctx.blocked("only a disposable guest's own keyring is locked")
    if _plasma(ctx, scope):
        _wallet(ctx, scope)
        scope.python(WALLET + 'close()\n')
        ctx.wait(lambda: locked(ctx, scope), "the desktop's keyring is locked")
        return
    # locked() also calls a desktop locked that has no keyring at all. put.gd can't: it says that there is no login. So there has to be
    # one, and one that this check can open again.
    unlock(ctx, scope)
    scope.python(SECRETS + '''name = ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0]
if not locked():
    ask(root, 'org.freedesktop.Secret.Service', 'Lock', GLib.Variant('(ao)', ([name],)), '(aoo)')
''')
    ctx.wait(lambda: locked(ctx, scope), "the desktop's keyring is locked")


def unlock(ctx, scope):
    """Unlock it with the guest login's password, as a login with a password does."""
    if ctx.placement != 'guest':
        ctx.blocked("only a disposable guest's own keyring is unlocked")
    if _plasma(ctx, scope):
        _wallet(ctx, scope)
        ctx.wait(lambda: not locked(ctx, scope), "the desktop's keyring is unlocked")
        return
    # A guest whose user never saved a password has no keyring yet: it gets one, as the first program that saves one makes it.
    # GNOME's guests have one with another password than the login's. Nobody guesses it: the check makes a keyring of its own the
    # default until restore(), as on Plasma.
    said = scope.json(SECRETS + PASSWORD + '''import json
name, said = ask(root, 'org.freedesktop.Secret.Service', 'ReadAlias', GLib.Variant('(s)', ('default',)), '(o)')[0], 'unlocked'
def make(label):
    path = ask(root, inside, 'CreateWithMasterPassword',
               GLib.Variant('(a{sv}(oayays))', ({'org.freedesktop.Secret.Collection.Label': GLib.Variant('s', label)}, password)), '(o)')[0]
    ask(root, 'org.freedesktop.Secret.Service', 'SetAlias', GLib.Variant('(so)', ('default', path)), '()')
    return path
if name == '/':
    name, said = make('Login'), 'made'
else:
    locked()    # says whether the default is hidden
try:
    if not hidden:
        unlock(name)
except GLib.Error as error:
    if 'Denied' not in (Gio.DBusError.get_remote_error(error) or ''):
        raise
    hidden[:] = ['refused']
if hidden:
    said = [name, make('put.gd check'), hidden[0]]
    unlock(said[1])
print(json.dumps(said))
''')
    if isinstance(said, list):      # the desktop's own, and the check's
        ctx.refused, why = said[:2], said[2]
        ctx.note("the desktop's keyring %s, so the check uses one of its own" % (
            "has another password than the login's" if why == 'refused' else 'is not there for any program'))
    if said == 'made':
        ctx.made_keyring = True
        ctx.note('the desktop had no keyring yet, so the check made one')
    ctx.wait(lambda: not locked(ctx, scope), "the desktop's keyring is unlocked")


def tells_locked(text):
    """Whether TEXT says that the keyring is locked and that it has to be unlocked, in whatever words (#3057)."""
    words = set(re.findall('[a-z]+', text.lower()))
    return bool(words & {'keyring', 'keychain', 'wallet'}) and 'locked' in words and bool(words & {'unlock', 'unlocked', 'unlocking'})


def _words(ctx, image):
    """The words on a picture of the whole screen, read as monitors.Menu reads them. That can take a minute in a slow guest."""
    from PIL import ImageChops, ImageFilter
    page = image.convert('L')
    page = ImageChops.difference(page, page.filter(ImageFilter.MedianFilter(21))).point(lambda v: max(0, 255 - 2 * v))
    patient = SimpleNamespace(shell=partial(ctx.shell, timeout=120), blocked=ctx.blocked)
    return ' '.join(line['text'] for line in tray._ocr(patient, page, 11, 24))


def _screen(ctx):
    """Monitor 1, once nothing moves there, and the words on it."""
    def settled():
        one = ctx.target.capture_image(0)
        time.sleep(.3)
        two = ctx.target.capture_image(0)
        return two if monitors._still(one, two, None, True) else None
    image = ctx.wait(settled, 'the screen stands still', timeout=8)
    return image, _words(ctx, image)


def _legible(words):
    """Every desktop shows a clock, so a reading without any word or number read nothing, and says nothing about what is there."""
    return bool(re.search(r'[^\W_]{2}', words))


def _changed(one, two):
    """How many pixels of two pictures of the screen clearly differ, in whichever colour differs most: a dark notice on dark blue does too."""
    from PIL import ImageChops
    if one.size != two.size:
        return one.width * one.height
    red, green, blue = ImageChops.difference(one.convert('RGB'), two.convert('RGB')).split()
    return sum(ImageChops.lighter(ImageChops.lighter(red, green), blue).histogram()[13:])


def _same(one, two):
    """The pictures show the same, but for a cursor or a digit of the clock. In doubt they don't, and then one more is read."""
    return _changed(one, two) < 200


def _watched(ctx, seconds):
    """[(when, picture)] of what the screen showed one after the other during these SECONDS, the newest first. No picture is from later."""
    began, pictures = time.monotonic(), []
    while True:
        image = ctx.target.capture_image(0)
        at = time.monotonic() - began
        if at > seconds:
            break
        if pictures and _same(pictures[-1][1], image):
            pictures.pop()
        pictures.append((at, image))
        time.sleep(min(1, max(.05, seconds - at)))
    if not pictures:
        ctx.blocked('the screen gave no picture in time')
    return pictures[::-1]


def _shows(ctx, right, what, seconds, shown, passing=False):
    """The words on the screen are RIGHT when these SECONDS are over. PASSING: or at some time in them, for a notice that goes by itself;
    then the two pictures that differ most from the last one are read too. SHOWN gets the picture that counts and its words.

    The pictures are taken first and read afterwards, because to read one takes longer than the whole wait: 30 seconds in a Fedora 44 guest,
    where the only picture was a moment older than the window that it had to show (2026-12-24)."""
    newest, *earlier = _watched(ctx, seconds)
    earlier.sort(key=lambda row: _changed(newest[1], row[1]), reverse=True)
    read = []
    for at, image in [newest, *(earlier[:2] if passing else [])]:
        words = _words(ctx, image)
        read.append((at, image, words))
        if _legible(words) and right(words):
            break
    else:
        at, image, words = read[0]
    shown[:] = image, words
    ctx.note('%d pictures read; the one that counts is from %.0f seconds after the start of the wait' % (len(read), at))
    found = _legible(words) and right(words)
    if not found and not all(_legible(words) for _, _, words in read):
        ctx.blocked('nothing could be read on a picture of the screen')
    ctx.expect(found, what)


def _notice(ctx, there):
    """put.gd's notice about a failed upload is on the screen, or is not: the screen and its words."""
    shown = []
    _shows(ctx, lambda words: ('upload failed' in words.lower()) == there,
           "put.gd's notice about the failed upload is on the screen" if there else 'no earlier notice is on the screen', 15, shown, passing=there)
    return shown


def _upload(ctx):
    """Capture the desktop with its hotkey, to be uploaded to Proton Drive: the error it ended with."""
    before = {o['id'] for o in tray._recent(ctx)}
    ctx.key_drawn(KEY, 0, lambda image: True)
    operation = tray._settled(ctx, tray._new_operation(ctx, before, 'desktop'))
    ctx.expect(operation['state'] in ('failed', 'partial'), 'nothing was uploaded')
    return next((item['error'] for item in operation['items'] if item.get('error')), operation.get('error')) or {}


def _unlocked(ctx):
    """The keyring is open, so nothing is locked."""
    unlock(ctx, ctx.keyring)


@recipe(checks=('release.locked-keyring',), red=_unlocked, desktop_drawn=True, timeout=600)
def locked_keyring(ctx):
    """An upload to Proton Drive while the keyring is locked says so, on screen too; once it is unlocked it asks for the sign-in."""
    if ctx.placement != 'guest':
        ctx.blocked("only a disposable guest's own keyring is locked")
    ctx.fixture('app-profile')
    scope = ctx.keyring = Scope(ctx)
    was = locked(ctx, scope)
    # Put back by scope.close(), which has time of its own also when the check has used up all of its time. The last one here is the first.
    scope.defer('the screen', ctx.clear_screen, priority=-1)   # or the notice of the last upload lies over the next check's screen
    scope.defer("the desktop's keyring", lambda: restore(ctx, scope, was))
    scope.defer('the settings', lambda: scope.patch({'actions': {'desktop': {'shortcut': '', 'destination': 'local', 'profileId': None}}, 'profiles': []}))
    from . import outcomes
    try:
        outcomes._show_banners(ctx, scope)      # the lab's GNOME guests keep every banner back but an urgent one, and put.gd sends none of those
        lock(ctx, scope)
        profile = {'id': 'surface-proton', 'label': 'Proton Drive', 'provider': 'proton-drive',
                   'settings': {'accountRootUid': 'A' * 22 + '~' + 'B' * 22, 'folderUid': 'A' * 22 + '~' + 'C' * 22, 'shareByDefault': False,
                                'linkExpirationDays': 0, 'sharePasswordReference': None, 'requestTimeoutMs': 30000},
                   'credentials': {'mode': 'keychain', 'reference': 'surface-nobody-' + uuid.uuid4().hex}}
        scope.patch({'profiles': [profile], 'actions': {'desktop': {'destination': 'upload', 'profileId': profile['id'], 'shortcut': KEY}}})
        ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings'].get('desktop', {}).get('bound'), 'the desktop bound the hotkey')
        ctx.break_here()
        ctx.clear_screen()   # put.gd's notices stay until somebody closes them, also those of the run before
        try:
            _notice(ctx, False)
        except RecipeFailed as error:
            ctx.blocked(str(error))
        error = _upload(ctx)
        still = locked(ctx, scope)
        ctx.note('after the upload the keyring is ' + ('still locked' if still else 'open'))
        image, words = _notice(ctx, True)
        monitors._save(ctx, 'message', image)
        if not still and not ctx.red:     # then put.gd is right not to call it locked
            ctx.blocked('the keyring did not stay locked until the upload had ended')
        with monitors._proves(ctx, 'the notice says that the keyring is locked and to unlock it', 'message'):
            ctx.expect(tells_locked(words), 'the notice says that the keyring is locked and to unlock it' + ('' if tells_locked(words) else '; the screen reads: ' + words[:400]))
        right = error.get('code') == 'keychain_unavailable' and error['message'].startswith(LOCKED)
        ctx.expect(right, 'put.gd says that the keyring is locked' + ('' if right else ', not ' + json.dumps({key: error.get(key) for key in ('code', 'message')})))
        unlock(ctx, scope)
        error = _upload(ctx)
        right = error.get('code') == 'authentication_required'
        ctx.expect(right, 'with the keyring open put.gd asks for the sign-in' + ('' if right else ', not ' + json.dumps(error)[:300]))
    finally:
        errors = scope.close()
        ctx.expect(not errors, 'nothing of the setup is left' + (': ' + str(errors) if errors else ''))


def _asks_password(words):
    """Whether WORDS are those of a window that asks for the password of a keyring. Plasma's says password; GNOME's and Cinnamon's say
    that an application wants access to the keyring, but it is locked."""
    words = set(re.findall('[a-z]+', words.lower()))
    return bool(words & {'keyring', 'wallet'} and words & {'password', 'locked'})


PROMPTER = '''import json
from gi.repository import Gio, GLib
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
ask = lambda method: bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', method, None, GLib.VariantType('(as)'), 0, 5000, None).unpack()[0]
print(json.dumps('org.gnome.keyring.SystemPrompter' in ask('ListNames') + ask('ListActivatableNames')))
'''


def _field(ctx):
    """The desktop's one open password field, as a box in the picture of monitor 1; None without one."""
    rows = [row['rect'] for row in ctx.accessible({'role': 'password text', 'visible': True, 'showing': True})
            if not row.get('owned') and row.get('rect') and min(row['rect'][2:]) > 0]
    if len(rows) > 1:
        ctx.blocked('the desktop shows more than one password field')
    if not rows:
        return None
    x, y, width, height = rows[0]
    place = ctx._map_geometry({'x': x, 'y': y, 'coordinate_space': 'framebuffer' if ctx.profile['session'] == 'x11' else 'logical'})
    scale, left, top = place.get('scale', 1), x - place.get('screen_x', 0), y - place.get('screen_y', 0)
    return tuple(round(n * scale) for n in (left, top, left + width, top + height))


def _into_the_field(ctx, box):
    part = lambda image: image.convert('RGB').crop(box)
    before = part(ctx.target.capture_image(0))
    ctx.click_drawn((box[0] + box[2]) / 2, (box[1] + box[3]) / 2, 0, lambda image: seen.alike(before, part(image)) > .9)


def _dot(empty, now):
    """Whether a letter came into the field between these two pictures of it. A cursor that blinks changes a line of a pixel or two."""
    from PIL import ImageChops
    changed = ImageChops.difference(empty.convert('L'), now.convert('L')).point(lambda v: 255 if v > 40 else 0).getbbox()
    return bool(changed) and changed[2] - changed[0] >= max(4, empty.height // 8)


def _answer(ctx):
    """Type the password into the desktop's window. Its first letter tells nobody anything: only when it has become a dot in the field
    do the others follow, and until the window has gone no picture is kept."""
    box = _field(ctx)
    if not box:
        ctx.blocked('the field for the password was not found in the window that asks for it')
    inside = (box[0] + 4, box[1] + 4, box[2] - 4, box[3] - 4)
    look = lambda: ctx.target.capture_image(0).convert('RGB').crop(inside)
    _into_the_field(ctx, box)
    time.sleep(1)
    empty = look()
    monitors._type_login(ctx, 'p', enter=False)
    try:
        ctx.wait(lambda: _dot(empty, look()), 'the first letter is in the field', timeout=5)
    except DriverFailed:
        raise
    except RecipeFailed:
        ctx.blocked('the password field did not get the keyboard, so the password was not typed')
    ctx._frames_withheld = "a keyring's password is being typed"
    monitors._type_login(ctx, 'utgd-lab', enter=False)
    time.sleep(.5)
    if re.search('p?utgd|lab', ' '.join(line['text'] for line in tray._ocr(ctx, look())).lower()):
        ctx.blocked('the field shows the password instead of dots')
    ctx.target.key(['ret'])


def _no_question(ctx, seconds):
    """[The screen] when no window asks for a keyring's password there, else None. Within these SECONDS it may become as it was before
    put.gd started, when there was none: that needs no reading. If it doesn't, its words tell."""
    before, until = ctx.__dict__.get('screen_before'), time.monotonic() + seconds
    while before:
        image = ctx.target.capture_image(0)
        if _same(before, image):
            return [image]
        if time.monotonic() >= until:
            break
        time.sleep(.5)
    image, words = _screen(ctx)
    return [image] if _legible(words) and not _asks_password(words) else None


def _close_question(ctx):
    """No window asks for a keyring's password any more. One stays open when the keyring is unlocked in another way."""
    for left in 2, 1, 0:
        if _no_question(ctx, 2):
            ctx._frames_withheld = None
            return
        if not left:
            raise RecipeBlocked("the window that asks for the keyring's password stays open")
        try:
            if box := _field(ctx):
                _into_the_field(ctx, box)       # on Plasma it can be open without the keyboard
        except RecipeBlocked as error:
            ctx.note('the open password window: ' + str(error))
        ctx.target.key(['esc'])
        time.sleep(2)


def _starts_without(ctx):
    """Red run: "Unlock saved credentials when put.gd starts" is off, so nothing asks for the keyring."""
    ctx.keyring.patch({'preferences': {'unlockCredentialsAtStartup': False}})


@recipe('event.keyring-unlock', red=_starts_without, desktop_drawn=True, timeout=600)
def asked_at_startup(ctx):
    """put.gd starts while the keyring is locked, as after an automatic login: the desktop's own window asks for the password by itself,
    and once it is typed there, put.gd has the key that it had saved in that keyring."""
    if ctx.placement != 'guest':
        ctx.blocked("only a disposable guest's own keyring is locked")
    from . import shorteners
    if _field(ctx):     # the keyring's password must never go to another program
        ctx.blocked('another window of this desktop asks for a password already')
    ctx.fixture('app-profile')
    ctx.screen_before = None
    scope = ctx.keyring = Scope(ctx)
    was = locked(ctx, scope)
    scope.defer('the screen', ctx.clear_screen, priority=-1)
    scope.defer("the desktop's keyring", lambda: restore(ctx, scope, was))
    scope.defer('the settings', lambda: scope.patch({'preferences': {'unlockCredentialsAtStartup': True}, 'shorteners': []}))
    scope.defer('the password window', lambda: _close_question(ctx))
    # put.gd deletes the key with the shortener, and in a keyring that is still locked the desktop would ask for the password again.
    scope.defer('an open keyring', lambda: unlock(ctx, scope))
    state = lambda: ctx.call('ui.snapshot').get('shortenerStatus', {}).get(shorteners.SHORT)
    try:
        if not _plasma(ctx, scope) and not scope.json(PROMPTER):
            ctx.blocked("this desktop has no window that asks for a keyring's password")
        unlock(ctx, scope)
        scope.initialize()
        scope.write(scope.root + '/key', b'putgd-synthetic-uploader-token-not-real\n')
        # put.gd saves this key itself, in the desktop's keyring. Nobody is ever asked at this address.
        scope.patch({'shorteners': [{'id': shorteners.SHORT, 'label': 'Shlink here', 'service': 'shlink', 'baseUrl': 'http://127.0.0.1:9'}],
                     'preferences': {'unlockCredentialsAtStartup': True}})
        shorteners._setup(ctx, 'setup.storeShortenerKey', '--key-file', scope.root + '/key')
        lock(ctx, scope)
        ctx.break_here()
        ctx.clear_screen()
        before, words = _screen(ctx)
        if not _legible(words):
            ctx.blocked('nothing could be read on the screen before put.gd starts')
        if _asks_password(words):
            ctx.blocked("a window asks for a keyring's password before put.gd starts")
        ctx.screen_before, shown = before, []
        scope.restart({})
        try:
            with monitors._proves(ctx, "the desktop asks for the keyring's password by itself after the start", 'question'):
                try:
                    _shows(ctx, _asks_password, "the desktop asks for the keyring's password by itself after the start", 20, shown)
                except DriverFailed:
                    raise
                except RecipeFailed:
                    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl' and not ctx.red:
                        ctx.blocked("this desktop opened no window that asks for the keyring's password")
                    raise
                finally:
                    if shown:       # or the screen could not even be read, and that is what went wrong
                        monitors._save(ctx, 'question', shown[0])
                    ctx.note('put.gd calls the saved key %s' % state())
        finally:
            if not locked(ctx, scope):
                ctx.blocked('the keyring did not stay locked until the question')
        ctx.expect(state() == 'locked', 'until then put.gd does not have its key')
        _answer(ctx)
        ctx.wait(lambda: state() not in (None, 'locked'), 'with the password typed there put.gd has its key', timeout=15)
        ctx.expect(not locked(ctx, scope), "the desktop's keyring is open")
        after = _no_question(ctx, 10)       # the window takes a moment to go
        if not after:
            ctx.blocked('the window still asks for the password after it was typed')
        ctx._frames_withheld = None
        monitors._save(ctx, 'after', after[0])
    finally:
        errors = scope.close()
        ctx.expect(not errors, 'nothing of the setup is left' + (': ' + str(errors) if errors else ''))
