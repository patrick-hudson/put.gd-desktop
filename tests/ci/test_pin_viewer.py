"""tools/encrypt/pin_viewer.py refuses a viewer that names an outside address (#2079, #2179).

The viewer decrypts and shows shared files in the recipient's browser; an address in it is a place
an edit could send them. The CSP's own base64 hashes may hold "//", so the scan leaves out exactly
that one validated tag, and nothing else that merely looks like a hash.
"""
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/encrypt"))
import pin_viewer  # noqa: E402

VIEWER = (ROOT / "src/encrypt/viewer.html").read_text(encoding="utf-8")


def refused(page: str) -> bool:
    try:
        pin_viewer.pinned(page)
    except SystemExit:
        return True
    return False


class PinViewerRefusals(unittest.TestCase):
    def test_current_viewer_is_pinned_as_it_is(self):
        self.assertEqual(pin_viewer.pinned(VIEWER), VIEWER)

    def test_addresses_in_the_script_are_refused(self):
        for added in ("const x='//evilhost/a';", "const x='sha256-//evilhost/a';", "const x='https://evilhost/a';",
                      "const x='https:\\/\\/evilhost/a';", "const x='\\/\\/evilhost/a';",
                      "const x='https:\\u{00002f}\\u{00002F}evilhost/a';", "const x='https:\\u{2f}/evilhost/a';",
                      "const x='https\\u003a\\x2f\\x2fevilhost/a';", "const x='https\\u{3a}\\u002f\\u002fevilhost/a';",
                      "const x='https:\\\\evilhost/a';", "const x='https:\\u005c\\u005cevilhost/a';"):
            with self.subTest(added=added):
                self.assertTrue(refused(VIEWER.replace('"use strict";', '"use strict";' + added, 1)))

    def test_text_around_the_policy_tag_never_joins_into_an_address(self):
        tag = pin_viewer.CSP.search(VIEWER)
        page = VIEWER[:tag.start()] + "/" + VIEWER[tag.start():tag.end()] + "//evilhost" + VIEWER[tag.end():]
        self.assertTrue(refused(page))


if __name__ == "__main__":
    unittest.main()
