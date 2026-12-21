"""The C++ tests wait only through tests/fixtures/Waits.h, whose budgets scale with
PUTGD_TEST_TIME_SCALE. A bare QTRY_* or qWait keeps Qt's fixed 5 s budget, so it times out on
a slow hosted runner and CI reports a flake instead of the cause."""
import importlib.util
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('check_test_waits', ROOT / 'tools/ci/check_test_waits.py')
waits = importlib.util.module_from_spec(spec)
spec.loader.exec_module(waits)


def test_repository_tests_use_scaled_waits():
    assert waits.check(waits.scan(), waits.load_allowlist()) == []


def test_each_unscaled_wait_is_caught_and_comments_are_not():
    text = '\n'.join([
        'QTest::qWait(10);', 'QTest::qWaitFor([]{ return true; });', 'QTRY_VERIFY(done);',
        'spy.wait(100);', 'QTest::qWaitForWindowExposed(&w);', 'settle(5); QVERIFY(x);',
        '// QTRY_COMPARE(a, b);', 'auto s = "qWait(1)";', 'PUTGD_TRY_VERIFY(done);',
    ])
    assert {rule: list(lines) for rule, lines in waits.scan_text(text).items()} == {
        'qwait': [1], 'qwaitfor': [2], 'qtry': [3], 'spy-wait': [4], 'window-wait': [5], 'settle-assert': [6]}
