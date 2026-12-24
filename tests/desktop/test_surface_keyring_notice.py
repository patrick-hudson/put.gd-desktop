"""Which notices tell a person that the keyring is locked and has to be unlocked."""
import contextlib
import hashlib
import io
import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import REGISTRY, DriverFailed, RecipeBlocked, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import keyring, shorteners  # noqa: E402
from tools.lab.surface_driver.recipes.keyring import tells_locked  # noqa: E402


class NoticeTests(unittest.TestCase):
    def test_only_a_notice_that_names_the_lock_and_the_way_out_is_enough(self):
        for text in ("Upload failed. Your system keychain is locked, so put.gd can't read the saved Proton session. Unlock the keychain and try again.",
                     'Upload failed: the keyring is locked. Unlock it, then select Retry upload. A local copy was saved.',
                     'Upload failed: the keyring is locked and must be unlocked first. A local copy was saved.'):   # #3070
            self.assertTrue(tells_locked(text), text)
        for text in ("Upload failed: couldn't read the saved credentials from the keyring. A local copy was saved.",   # 26.1222.9554 (#3057)
                     'Upload failed. The Proton session is unavailable. Reconnect this account.',                      # with the keyring open
                     'Upload failed: the keyring is locked. A local copy was saved.',
                     'Upload failed: the keyring is unlocked now. Unlock it again later.',
                     'The screen is locked. Unlock it.'):
            self.assertFalse(tells_locked(text), text)


class SlowReading(unittest.TestCase):
    """The words of one picture can take longer to read than the check waits for the window (Fedora 44, 2026-12-24)."""

    def looks(self, reading, comes):
        """When each picture was taken, and whether the window that COMES at that second was found in time."""
        clock, taken, seen = [0], [], []

        def screen(ctx):
            taken.append(clock[0])
            clock[0] += reading
            return 'picture', 'asks' if comes is not None and taken[-1] >= comes else 'empty'

        def wait(look, what, timeout, interval):
            if not look():
                raise RecipeFailed(what)
        with mock.patch.object(keyring, '_screen', screen), mock.patch.object(keyring.time, 'monotonic', lambda: clock[0]), \
                mock.patch.object(keyring.time, 'sleep', lambda seconds: clock.__setitem__(0, clock[0] + seconds)):
            try:
                keyring._reads(SimpleNamespace(wait=wait), seen, lambda words: words == 'asks', 'the window', timeout=20)
            except RecipeFailed:
                return taken, False, seen
        return taken, True, seen

    def test_a_window_that_comes_during_the_first_reading_is_seen(self):
        self.assertEqual(self.looks(reading=30, comes=1)[:2], ([0, 31], True))

    def test_the_last_picture_is_from_when_the_time_was_up(self):
        for reading in (0, 3, 30):
            taken, found, seen = self.looks(reading, comes=None)
            self.assertFalse(found)
            self.assertGreaterEqual(taken[-1], 20)
            self.assertEqual([moment for moment in taken if moment >= 20], taken[-1:])
            self.assertEqual(seen, ['picture', 'empty'])


class PasswordWindow(unittest.TestCase):
    """The password goes into the desktop's own field or nowhere, and no picture shows it."""
    BOX = (100, 100, 300, 132)

    def picture(self, letters=0, cursor=True):
        from PIL import Image, ImageDraw
        image = Image.new('RGB', (400, 200), 'black')
        draw = ImageDraw.Draw(image)
        for n in range(letters):
            draw.ellipse((110 + 12 * n, 112, 118 + 12 * n, 120), 'white')
        if cursor:
            draw.line((110 + 12 * letters, 108, 110 + 12 * letters, 124), 'white')
        return image

    def test_a_blinking_cursor_is_no_letter(self):
        field = lambda *letters, cursor: self.picture(*letters, cursor=cursor).crop((104, 104, 296, 128))
        for before in (True, False):
            for after in (True, False):
                self.assertFalse(keyring._dot(field(cursor=before), field(cursor=after)))
                self.assertTrue(keyring._dot(field(cursor=before), field(1, cursor=after)))

    def answered(self, arrives, plain=''):
        typed, state = [], {'letters': 0}
        def key(codes):
            typed.append(codes[0])
            state['letters'] += arrives and codes != ['ret']
        def wait(look, what, timeout):
            if not look():
                raise RecipeFailed(what)
        def blocked(why):
            raise RecipeBlocked(why)
        ctx = SimpleNamespace(target=SimpleNamespace(key=key, capture_image=lambda head: self.picture(state['letters'])), click_drawn=mock.Mock(), wait=wait, blocked=blocked,
                              _frames_withheld=None)
        with mock.patch.object(keyring, '_field', return_value=self.BOX), mock.patch.object(keyring.time, 'sleep'), \
                mock.patch.object(keyring.tray, '_ocr', return_value=[{'text': plain}]):
            try:
                keyring._answer(ctx)
            except RecipeBlocked as error:
                return ''.join(typed), str(error), ctx
        return ''.join(typed), None, ctx

    def test_the_rest_follows_only_a_letter_that_came_in(self):
        typed, why, ctx = self.answered(True)
        self.assertEqual((typed, why), ('putgdminuslabret', None))
        self.assertTrue(ctx._frames_withheld)       # until the window has gone
        typed, why, ctx = self.answered(False)
        self.assertEqual(typed, 'p')
        self.assertIn('did not get the keyboard', why)

    def test_a_field_that_shows_the_letters_is_no_password_field(self):
        typed, why, ctx = self.answered(True, plain='putgd-lab')
        self.assertNotIn('ret', typed)
        self.assertIn('instead of dots', why)
        self.assertTrue(ctx._frames_withheld)

    def test_another_program_that_asks_for_a_password_never_gets_this_one(self):
        # Kubuntu, 2026-12-24: a window that asked for the password for Synaptic was open before the check began.
        def blocked(why):
            raise RecipeBlocked(why)
        ctx = SimpleNamespace(placement='guest', blocked=blocked)      # it has nothing else, so nothing was set up either
        with mock.patch.object(keyring, '_field', return_value=self.BOX), self.assertRaisesRegex(RecipeBlocked, 'another window'):
            keyring.asked_at_startup(ctx)

    def test_an_open_window_is_closed_before_the_next_check(self):
        for closes in (True, False):
            keys, asks = [], 'Authentication required. An application wants access to the keyring, but it is locked'
            ctx = SimpleNamespace(target=SimpleNamespace(key=keys.append), note=mock.Mock(), _frames_withheld='typing')
            words = lambda _: (None, '' if closes and keys else asks)
            with mock.patch.object(keyring, '_screen', words), mock.patch.object(keyring, '_field', return_value=None), mock.patch.object(keyring.time, 'sleep'):
                if closes:
                    keyring._close_question(ctx)
                    self.assertEqual((keys, ctx._frames_withheld), ([['esc']], None))
                else:
                    self.assertRaises(RecipeBlocked, keyring._close_question, ctx)
                    self.assertTrue(ctx._frames_withheld)


class PutBack(unittest.TestCase):
    """The next check in the same guest finds the settings and the keyring as they were, also when the time ran out."""
    def ctx(self, done):
        def call(method, params=None):
            if time.monotonic() > ctx._deadline:
                raise DriverFailed('recipe deadline exceeded')
            if method == 'settings.patch':
                done.append('settings')
            return {'metadata': {'observedRevision': 1}}
        def out_of_time(*_, **__):
            ctx._deadline = 0
            raise DriverFailed('recipe deadline exceeded')
        def blocked(why):
            raise RecipeBlocked(why)
        ctx = SimpleNamespace(placement='guest', profile={'guest': {}}, target=SimpleNamespace(root='/r'), _deadline=time.monotonic() + 60, red=False, fixture=mock.Mock(),
                              call=call, wait=out_of_time, blocked=blocked, clear_screen=lambda: done.append('screen'), out_of_time=out_of_time,
                              expect=lambda right, what: self.assertTrue(right, what), review=mock.Mock())
        return ctx

    def test_after_the_time_ran_out(self):
        for name, order in (('locked_keyring', ['settings', 'keyring in time', 'screen']), ('shlink', ['settings', 'keyring in time'])):
            done = []
            ctx = self.ctx(done)
            with self.subTest(name), mock.patch.object(keyring, 'locked', return_value=True), mock.patch.object(keyring, 'lock'), mock.patch.object(keyring, 'unlock'), \
                    mock.patch.object(keyring, 'restore', side_effect=lambda ctx, *_: done.append('keyring in time' if ctx._deadline > time.monotonic() else 'late')), \
                    mock.patch.object(shorteners, 'Shlink', side_effect=ctx.out_of_time), self.assertRaises(DriverFailed):
                if name == 'shlink':
                    with shorteners._shlink(ctx, 'org.freedesktop.secrets'):
                        pass
                else:
                    keyring.locked_keyring(ctx)
            self.assertEqual(done[-len(order):], order)

    def test_a_desktop_that_is_no_guest_is_left_alone(self):
        done = []
        ctx = self.ctx(done)
        ctx.placement = 'native'
        with mock.patch.object(keyring, 'locked') as asked, self.assertRaises(RecipeBlocked):
            keyring.locked_keyring(ctx)
        self.assertEqual((done, asked.call_count), ([], 0))

    def test_a_desktop_without_a_keyring_gets_one_before_it_is_locked(self):
        """Mint's guest had none. The check called that locked, and put.gd was wrong for saying that there is no login."""
        for name in ('/', '/org/freedesktop/secrets/collection/login'):
            made = name == '/'
            replies = iter(['made' if made else 'unlocked', [False, [], None, []], [True, [], None, []]])   # made, or opened with the login's password; open; locked
            scope, notes = mock.Mock(), []
            scope.json.side_effect = lambda code: next(replies)
            ctx = SimpleNamespace(placement='guest', environment={'desktop': 'mint-cinnamon-x11'}, note=notes.append, blocked=mock.Mock(side_effect=RecipeBlocked),
                                  wait=lambda ready, what: self.assertTrue(ready(), what))
            with self.subTest(name):
                keyring.lock(ctx, scope)
                self.assertIn("'Lock'", scope.python.call_args.args[0])
                self.assertEqual(bool(notes), made)
                with mock.patch.object(keyring, 'lock') as lock, mock.patch.object(keyring, 'unlock') as unlock:
                    keyring.restore(ctx, scope, True)
                self.assertEqual((lock.called, unlock.called), (not made, made))

    def test_a_keyring_with_another_password_is_left_as_it_was(self):
        """GNOME's guests have one. The check takes its own, and the desktop's is the default again afterwards."""
        theirs = '/org/freedesktop/secrets/collection/login'
        ours = '/org/freedesktop/secrets/collection/put_2egd_20check'
        replies, scope, notes = iter([[theirs, ours, 'refused'], [False, [], None, []], [True, [], None, []]]), mock.Mock(), []
        scope.json.side_effect = lambda code: next(replies)
        ctx = SimpleNamespace(placement='guest', environment={'desktop': 'fedora-gnome-wayland'}, note=notes.append,
                              wait=lambda ready, what: self.assertTrue(ready(), what))
        keyring.lock(ctx, scope)
        self.assertTrue(notes)
        with mock.patch.object(keyring, 'lock') as lock, mock.patch.object(keyring, 'unlock') as unlock:
            keyring.restore(ctx, scope, True)
        self.assertEqual((lock.called, unlock.called, ctx.refused), (False, False, None))
        # And the check's own is deleted, but never another.
        for label in ('put.gd check', 'Login'):
            did = []
            def ask(path, interface, method, args, reply):
                did.append((method, path if method == 'Delete' else args))
                return {'Get': (label,), 'Delete': ('/',), 'OpenSession': (None, '/s')}.get(method)
            names = {'ask': ask, 'root': '/', 'GLib': SimpleNamespace(Variant=lambda kind, value: value)}
            with self.subTest(label), contextlib.nullcontext() if label == 'put.gd check' else self.assertRaisesRegex(AssertionError, 'not the one of the check'):
                exec(scope.python.call_args.args[0].removeprefix(keyring.SECRETS), names)
            self.assertIn(('SetAlias', ('default', theirs)), did)
            self.assertEqual([path for method, path in did if method == 'Delete'], [ours] if label == 'put.gd check' else [])

    def test_a_keyring_made_for_one_check_is_the_next_ones_own(self):
        ctx, scope = SimpleNamespace(made_keyring=True), mock.Mock()
        with mock.patch.object(keyring, 'lock') as lock, mock.patch.object(keyring, 'unlock') as unlock:
            keyring.restore(ctx, scope, True)
            self.assertEqual((lock.called, unlock.called), (False, True))
            keyring.restore(ctx, scope, True)
            self.assertTrue(lock.called)

    def test_a_wallet_that_cannot_be_prepared_says_why(self):
        """Aurora, 2026-12-23: the receipt had only the number of a line."""
        scope, notes = mock.Mock(), []
        scope.json.side_effect = ['/', 'prepare > restart: the default wallet is still another one']
        ctx = SimpleNamespace(note=notes.append, blocked=mock.Mock(side_effect=lambda why: self.fail(why)))
        with self.assertRaisesRegex(AssertionError, 'prepare > restart: the default wallet'):
            keyring._wallet(ctx, scope)
        self.assertIn('restart', notes[0])
        for call in scope.json.call_args_list:
            compile(call.args[0], 'sent to the desktop', 'exec')

    def test_debian_keeps_its_wallets_in_the_older_service(self):
        """Debian 13 has no ksecretd: kwalletd6 has the wallets and answers for the keyring."""
        definitions = keyring.WALLET.removeprefix(keyring.SECRETS)
        for comm, path in (('ksecretd', '/ksecretd'), ('kwalletd6', '/modules/kwalletd6'), ('gnome-keyring-d', None)):
            asked, bus, GLib = [], mock.Mock(), mock.Mock()
            bus.call_sync.return_value.unpack.return_value = (77,)
            names = {'bus': bus, 'GLib': GLib, 'root': '/', 'ask': lambda at, *rest: asked.append(at)}
            exec(definitions, names)
            with self.subTest(comm), mock.patch('pathlib.Path.read_text', return_value=comm + '\n'):
                if path:
                    names['wallet']('wallets', None, '(as)')
                    self.assertEqual(asked, [path])
                else:
                    self.assertRaises(AssertionError, names['wallet'], 'wallets', None, '(as)')

    def wallets(self, has_kwallet, shut):
        """The functions sent to the desktop: KWallet's old interface there or not, and what is asked of it."""
        asked, bus, Gio = [], mock.Mock(), mock.Mock()
        def call_sync(name, path, interface, method, args, reply, flags, *_):
            if method == 'Get':     # asked while the service is starting: D-Bus must not start another
                self.assertIs(flags, Gio.DBusCallFlags.NO_AUTO_START)
            return mock.Mock(unpack=lambda: (shut.pop(0),) if method == 'Get' else (77,))
        bus.call_sync = call_sync
        class GLib:
            Variant = staticmethod(lambda kind, value: value)
            VariantType = staticmethod(lambda kind: kind)
            class Error(Exception):
                pass
        def ask(path, interface, method, args, reply):
            asked.append(method)
            if method == 'Introspect':
                return ('<interface name="org.kde.KWallet">' if has_kwallet else '<interface name="org.kde.kwalletcompat">',)
            return (['putgdlocked'],) if method == 'wallets' else (True,)
        names = {'bus': bus, 'GLib': GLib, 'Gio': Gio, 'root': '/', 'ask': ask}
        exec(keyring.WALLET.removeprefix(keyring.SECRETS), names)
        return names, asked

    def test_a_newer_kwallet_opens_its_wallet_only_at_a_login(self):
        """KWallet 6.33 (Aurora) has no org.kde.KWallet at /ksecretd."""
        for has_kwallet in (False, True):
            names, asked = self.wallets(has_kwallet, [True, True, False])
            names['login'] = lambda: asked.append('login')
            with self.subTest(has_kwallet), tempfile.TemporaryDirectory() as folder, mock.patch('time.sleep'), \
                    mock.patch('pathlib.Path.read_text', return_value='ksecretd\n'):
                names['folder'] = Path(folder)
                names['opened']()
                self.assertEqual(('login' in asked, 'pamOpen' in asked), (not has_kwallet, has_kwallet))
                asked.clear()
                names['close']()
                self.assertEqual(('Lock' in asked, 'close' in asked), (not has_kwallet, has_kwallet))

    def test_an_open_wallet_needs_no_login(self):
        names, asked = self.wallets(False, [False])
        names['login'] = lambda: self.fail('the wallet is open')
        with tempfile.TemporaryDirectory() as folder, mock.patch('pathlib.Path.read_text', return_value='ksecretd\n'):
            names['folder'] = Path(folder)
            names['opened']()

    def test_the_login_sends_the_hash_as_kwallet_pam_does(self):
        """A stand-in for ksecretd reads as its --pam-login does: 56 bytes from the pipe, then one connection until its end."""
        stand_in = """#!%s
import os, socket, sys
assert os.environ['PAM_KWALLET5_LOGIN'] and 'XDG_SESSION_ID' not in os.environ and sys.argv[1] == '--pam-login'
sent = os.read(int(sys.argv[2]), 100)
said = socket.socket(fileno=int(sys.argv[3])).accept()[0].recv(100)
print(sent.hex(), len(said))
""" % sys.executable
        with tempfile.TemporaryDirectory() as home:
            wallets = Path(home) / '.local/share/kwalletd'
            wallets.mkdir(parents=True)
            (wallets / 'putgdlocked.salt').write_bytes(b's' * 56)
            program = Path(home) / 'ksecretd'
            program.write_text(stand_in)
            program.chmod(0o700)
            ran = subprocess.run([sys.executable, '-c', keyring.LOGIN, str(program), 'putgdlocked'], env={**os.environ, 'HOME': home, 'XDG_SESSION_ID': '3'},
                                 capture_output=True, text=True, timeout=20)
        self.assertEqual(ran.stdout.split(), [hashlib.pbkdf2_hmac('sha512', b'putgd-lab', b's' * 56, 50000, dklen=56).hex(), '0'], ran.stderr)

    def test_shlink_opens_a_locked_wallet_before_its_own_keyring(self):
        """put.gd calls KWallet locked although the key went to the check's own keyring (Aurora)."""
        needs = next(recipe.needs for recipe in REGISTRY if recipe.function is shorteners.shlink)
        self.assertLess(needs.index('open-wallet'), needs.index('loopback-s3'))
        for placement, desktop, shut, opens in (('guest', 'aurora-kde-wayland', True, True), ('guest', 'kubuntu-kde-wayland', False, False),
                                                ('guest', 'fedora-gnome-wayland', True, False), ('native', 'aurora-kde-wayland', True, False)):
            scope = mock.Mock()
            scope.ctx = SimpleNamespace(placement=placement, environment={'desktop': desktop}, kwallet=True)
            scope.json.return_value = shut
            with self.subTest(desktop=desktop, placement=placement), mock.patch.object(keyring, '_wallet') as wallet:
                keyring.opened_by_the_login(scope)
            self.assertEqual((wallet.called, scope.defer.called), (opens, opens))
            for call in scope.json.call_args_list:
                compile(call.args[0], 'sent to the desktop', 'exec')
            if opens:   # after the fixture that wants the same service until its end
                self.assertLess(scope.defer.call_args.kwargs['priority'], -100)

    def test_a_keyring_that_is_only_late_is_asked_again(self):
        """In a fresh NixOS guest the first question starts the service, which three times knew no such object yet (#3432)."""
        class Error(Exception):
            message = 'No such object'

        def ask(errors, name='org.freedesktop.DBus.Error.UnknownMethod'):
            errors, clock = iter(errors), iter(range(100))
            def call_sync(*_):
                if next(errors, False):
                    raise Error()
                return SimpleNamespace(unpack=lambda: (False,))
            gio = SimpleNamespace(bus_get_sync=lambda *_: SimpleNamespace(call_sync=call_sync), BusType=SimpleNamespace(SESSION=1),
                                  DBusError=SimpleNamespace(get_remote_error=lambda error: name))
            glib = SimpleNamespace(Error=Error, Variant=lambda *_: None, VariantType=lambda *_: None)
            repository = SimpleNamespace(Gio=gio, GLib=glib)
            with mock.patch.dict('sys.modules', {'gi': SimpleNamespace(repository=repository), 'gi.repository': repository}), \
                    mock.patch('time.monotonic', lambda: next(clock)), mock.patch('time.sleep'):
                there = {}
                exec(keyring.SECRETS + 'answer = locked()', there)
            return there['answer'], there['late']
        self.assertEqual(ask([]), (False, []))
        self.assertEqual(ask([True]), (False, [2, 'No such object']))
        for errors, name in (([True] * 50, 'org.freedesktop.DBus.Error.UnknownMethod'), ([True], 'org.freedesktop.DBus.Error.NoReply')):
            with self.subTest(name), self.assertRaises(Error):
                ask(errors, name)
        scope, notes = mock.Mock(), []
        scope.json.return_value = [True, [1.4, 'No such object'], None, []]
        self.assertIs(keyring.locked(SimpleNamespace(note=notes.append), scope), True)
        self.assertIn('1.4 s; until then it said: No such object', notes[0])

    def test_a_keyring_that_refuses_the_question_says_who_and_which_question(self):
        """The run of 2026-12-23 kept only the name of the error, and two questions can end with it (#3432)."""
        class Error(Exception):
            message = 'Object does not exist at path "/org/freedesktop/secrets/aliases/default"'

        def call_sync(name, path, interface, method, *_):
            if method == 'Get' and path.endswith('default'):
                raise Error()
            return SimpleNamespace(unpack=lambda: {'ReadAlias': ('/org/freedesktop/secrets/collection/login',), 'Get': (['/org/freedesktop/secrets/collection/session'],),
                                                   'GetConnectionUnixProcessID': (os.getpid(),)}[method])
        gio = SimpleNamespace(bus_get_sync=lambda *_: SimpleNamespace(call_sync=call_sync), BusType=SimpleNamespace(SESSION=1),
                              DBusError=SimpleNamespace(get_remote_error=lambda error: 'org.freedesktop.DBus.Error.UnknownMethod'))
        repository = SimpleNamespace(Gio=gio, GLib=SimpleNamespace(Error=Error, Variant=lambda *_: None, VariantType=lambda *_: None))
        clock = iter(range(1000))

        def run(code):
            with mock.patch('builtins.open', lambda path: io.StringIO(cmdline)), mock.patch.dict('sys.modules', {'gi': SimpleNamespace(repository=repository), 'gi.repository': repository}), \
                    mock.patch('time.monotonic', lambda: next(clock)), mock.patch('time.sleep'), contextlib.redirect_stdout(io.StringIO()) as out:
                exec(code, {})
            return json.loads(out.getvalue())
        ctx = SimpleNamespace(note=self.fail, blocked=mock.Mock(side_effect=RecipeBlocked('blocked')))
        # An argument may be a path, a host or a token: only the program's name is told, or a script's.
        for cmdline, service in (('/usr/bin/gnome-keyring-daemon\0--start\0--token=made-up\0', 'gnome-keyring-daemon'), ('/usr/bin/kwalletd6\0', 'kwalletd6'),
                                 ('/usr/bin/python3.13\0/home/somebody/private/keyring.py\0made-up\0', 'keyring.py'), ('/usr/bin/python3\0-c\0made_up = 1\0', 'python3'),
                                 ('kept: made up\0', 'kept:'), ('bash\0', 'bash'), ('', '')):
            with self.subTest(cmdline=cmdline), self.assertRaises(RecipeBlocked):
                keyring.locked(ctx, SimpleNamespace(json=run))
            said = json.loads(ctx.blocked.call_args.args[0].split(': ', 1)[1])
            self.assertEqual(said, {'question': 'Get /org/freedesktop/secrets/aliases/default', 'answer': Error.message, 'service': service,
                                    'its keyrings': ['/org/freedesktop/secrets/collection/session']})

    def test_a_default_keyring_no_program_can_reach_is_replaced_for_the_check(self):
        """gnome-keyring 50 names a login keyring made after its start as the default and never puts it on the bus (NixOS, #3432)."""
        theirs, ours = '/org/freedesktop/secrets/collection/login', '/org/freedesktop/secrets/collection/ours'

        class Error(Exception):
            message = 'Object does not exist at path "%s"' % theirs

        for hidden in (True, False):
            state, did, clock = {'default': theirs}, [], iter(range(1000))

            def call_sync(name, path, interface, method, args, *_):
                did.append(method)
                target = state['default'] if path.endswith('aliases/default') else path
                if method == 'Get' and target == theirs and hidden:
                    raise Error()
                if method == 'SetAlias':
                    state['default'] = args[1]
                return SimpleNamespace(unpack=lambda: {'ReadAlias': (state['default'],), 'Get': (False,), 'OpenSession': (None, '/s'),
                                                       'CreateWithMasterPassword': (ours,)}.get(method, ()))
            gio = SimpleNamespace(bus_get_sync=lambda *_: SimpleNamespace(call_sync=call_sync), BusType=SimpleNamespace(SESSION=1),
                                  DBusError=SimpleNamespace(get_remote_error=lambda error: 'org.freedesktop.DBus.Error.UnknownMethod'))
            repository = SimpleNamespace(Gio=gio, GLib=SimpleNamespace(Error=Error, Variant=lambda _, value: value, VariantType=lambda *_: None))

            def run(code):
                with mock.patch.dict('sys.modules', {'gi': SimpleNamespace(repository=repository), 'gi.repository': repository}), \
                        mock.patch('time.monotonic', lambda: next(clock)), mock.patch('time.sleep'), contextlib.redirect_stdout(io.StringIO()) as out:
                    exec(code, {})
                return json.loads(out.getvalue())
            notes = []
            ctx = SimpleNamespace(placement='guest', environment={'desktop': 'nixos-hyprland-wayland'}, note=notes.append, blocked=self.fail,
                                  wait=lambda ready, what: self.assertTrue(ready(), what))
            with self.subTest(hidden=hidden):
                self.assertIs(keyring.locked(ctx, SimpleNamespace(json=run)), hidden)
                keyring.unlock(ctx, SimpleNamespace(json=run))
                self.assertEqual((getattr(ctx, 'refused', None), 'CreateWithMasterPassword' in did), ([theirs, ours], True) if hidden else (None, False))
                self.assertEqual(any('not there for any program' in note for note in notes), hidden)

    def test_the_wallet_of_the_check_before_is_not_put_back_twice(self):
        for wallet, does in (('/', 'opened()'), ('/org/freedesktop/secrets/collection/kdewallet', 'SetAlias')):
            scope, ctx = mock.Mock(), SimpleNamespace(wallet=wallet)
            keyring.restore(ctx, scope, True)
            self.assertIn(does, scope.python.call_args.args[0].removeprefix(keyring.WALLET))
            self.assertIsNone(ctx.wallet)


if __name__ == '__main__':
    unittest.main()
