"""Regression guard for editing producer messages at the point of display (#2483)."""
from collections import Counter
import hashlib
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/strings"))
import scan

CALL = r"\((?:[^()]|\([^()]*\))*\)"
FULL_STOP = r"(?:'\.'|QLatin1Char\('\.'\))"
SURGERY = re.compile(
    rf"\bendSentence\s*{CALL}"
    rf"|\.endsWith\(\s*{FULL_STOP}\s*\)\s*\?\s*\"\"\s*:\s*\"\.\""
    rf"|\.endsWith\({FULL_STOP}\)[^;{{}}]*?\+=\s*{FULL_STOP}"
    r'|\.(?:lastIndexOf|replace)\(\s*(?:QStringLiteral\()?" (?:Select |Try again)'
    r"|[\w\]\[.>-]+\.left\(1\)\.toLower\(\)"
    r"|\b\w+\[0\]\s*=\s*\w+\[0\]\.to(?:Lower|Upper)\(\)"
    rf"|\b\w+\.endsWith\(\s*{FULL_STOP}\s*\)\s*\)?\s*\w+\.chop\(1\)"
    rf"|\b\w+\.endsWith\(\s*{FULL_STOP}\s*\)\s*\)?\s*\w+\s*\+=\s*{FULL_STOP}"
    rf"|\b\w+\.endsWith\(\s*{FULL_STOP}\s*\)\s*\?\s*\w+\s*:\s*\w+\s*\+\s*(?:\"\.\"|{FULL_STOP})"
    rf"|\.contains\(\w+\.back\(\)\)\)\s*\w+\s*\+=\s*{FULL_STOP}"
    # Punctuation chopped off a message's end, one character at a time.
    r"|\bwhile\s*\([^;{}]*?\.contains\(\s*(\w+)\.back\(\)\s*\)\s*\)\s*\{?\s*\1\.chop\(1\)"
    # A message cut at its first sentence or clause: .section(". ") or .section(", so ").
    r"|\.section\(\s*(?:QStringLiteral\(|QLatin1String\()?\"(?:\. |, so )\"")
# A first letter raised to start a sentence: surgery on a message, unless the text is an identifier
# (an object name), which UPPER_FIRST_IDENTITY recognises by the statement it sits in.
UPPER_FIRST = re.compile(r"[\w\]\[.>-]+\.left\(1\)\.toUpper\(\)")
UPPER_FIRST_IDENTITY = re.compile(r"\b(?:setObjectName|objectName|setProperty|property|findChildren|findChild)\s*(?:<[^<>]*>)?\s*\("
                                  r"|" + scan.CPP_LOG.pattern)
LEGACY_SURGERY = ROOT / "tools/strings/legacy-surgery.tsv"

def surgery_sites(src):
    """Each place src re-punctuates or re-cases a message, as (line, matched text)."""
    sites = [(m.start(), m.group(0)) for m in SURGERY.finditer(src)]
    for m in UPPER_FIRST.finditer(src):
        statement = src[max(src.rfind(";", 0, m.start()), src.rfind("{", 0, m.start()), src.rfind("}", 0, m.start())) + 1:m.start()]
        if not UPPER_FIRST_IDENTITY.search(statement):
            sites.append((m.start(), m.group(0)))
    return [(src.count("\n", 0, at) + 1, text) for at, text in sorted(sites)]



class Composition(unittest.TestCase):
    def test_producer_messages_are_not_rewritten(self):
        allowed = Counter()
        for line in LEGACY_SURGERY.read_text().splitlines():
            if line and not line.startswith("#"):
                path, digest, reason, *count = line.split("\t")
                self.assertTrue(reason.startswith("not prose:"))
                allowed[path, digest] += int(count[0]) if count else 1
        actual = Counter()
        for path in sorted((ROOT / "src").rglob("*")):
            if path.suffix not in {".cpp", ".h"}:
                continue
            for line, match in surgery_sites(path.read_text()):
                key = path.relative_to(ROOT).as_posix(), hashlib.sha1(match.encode()).hexdigest()
                actual[key] += 1
                self.assertLessEqual(actual[key], allowed[key], f"{path}:{line} {match}")
        self.assertEqual(actual, allowed)

    def test_known_failure_patterns(self):
        for code in ("endSentence(err.message)", "message.left(1).toLower()",
                     'text.lastIndexOf(" Select "+action)', 'message.replace(" Try again.","")',
                     'reason.section(", so ",0,0)', """if(!why.endsWith('.'))why+='.';""",
                     """if (!text.endsWith('.') && !text.endsWith('!')) text += '.';""",
                     """message.endsWith('.')?"":"." """):
            with self.subTest(code=code):
                self.assertTrue(surgery_sites(code))


if __name__ == "__main__":
    unittest.main()
