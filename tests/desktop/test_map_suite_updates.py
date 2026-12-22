"""What the update checks read from a picture of the screen."""
from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite.checks.updates import reads

SAYS = 'Updated from 26.1221.9025-nightly to 26.1222.9066-nightly with a zsync update that downloaded'
# As read from Settings: the row's name in between, one word misread, a line broken in two.
SCREEN = '''General
Install Updated from 26.1221.9025-nightly to 26.1222.9066-nightly with a
zsync updale that downloaded 957 KB on 12/21/26
Release notes'''


def test_a_sentence_is_found_among_other_words():
    assert reads(SAYS, SCREEN)
    assert reads('to 26.1222.9066-nightly with', SCREEN.replace('9066-nightly', '9066-nighily'))


def test_another_version_or_another_sentence_is_not_it():
    assert not reads(SAYS, SCREEN.replace('9066', '9025'))
    assert not reads("The update wasn't installed: The folder isn't writable.", SCREEN)
    assert not reads(SAYS, '')
