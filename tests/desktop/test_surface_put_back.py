"""What a check with two monitors changed on the desktop is put back, also when its time is up."""
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.lab.surface_driver.api import DriverFailed, RecipeFailed  # noqa: E402
from tools.lab.surface_driver.recipes import monitors  # noqa: E402


class PutBackTests(unittest.TestCase):
    def test_what_a_check_changed_is_put_back_after_its_time_is_up(self):
        def ctx():
            return SimpleNamespace(_fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda label, back: later.append(back))))
        for late in (True, False):
            later, done, answers = [], [], not late

            def back():
                if not answers:
                    raise DriverFailed('recipe deadline exceeded')
                done.append('back')
            with self.assertRaisesRegex(DriverFailed, 'what stopped the check'):
                with monitors._put_back(ctx(), 'main monitor', back):
                    raise DriverFailed('what stopped the check')
            self.assertEqual(done, [] if late else ['back'])
            answers = True
            later[0]()      # the run's clean-up
            self.assertEqual(done, ['back'])

    def test_a_check_that_was_right_fails_when_nothing_is_put_back(self):
        def back():
            raise RecipeFailed('the main monitor did not change')
        ctx = SimpleNamespace(_fixture_manager=SimpleNamespace(scope=SimpleNamespace(defer=lambda label, back: None)))
        with self.assertRaisesRegex(RecipeFailed, 'main monitor'):
            with monitors._put_back(ctx, 'main monitor', back):
                pass


if __name__ == "__main__":
    unittest.main()
