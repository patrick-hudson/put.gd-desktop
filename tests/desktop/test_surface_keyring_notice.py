"""Which notices tell a person that the keyring is locked and has to be unlocked."""
import sys
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked  # noqa: E402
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

    def test_the_wallet_of_the_check_before_is_not_put_back_twice(self):
        for wallet, does in (('/', 'opened()'), ('/org/freedesktop/secrets/collection/kdewallet', 'SetAlias')):
            scope, ctx = mock.Mock(), SimpleNamespace(wallet=wallet)
            keyring.restore(ctx, scope, True)
            self.assertIn(does, scope.python.call_args.args[0].removeprefix(keyring.WALLET))
            self.assertIsNone(ctx.wallet)


if __name__ == '__main__':
    unittest.main()
