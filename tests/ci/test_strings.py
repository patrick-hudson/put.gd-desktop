"""Interface text lives in the catalog, src/strings/en/<area>.toml (tools/strings/generate.py).

Prose written as a literal anywhere else is invisible to the catalog: it can't be found,
reviewed or translated, and code that compares or re-cases catalog output breaks when
the wording changes. This check holds the line:

- the catalog is valid and generates the same bytes every time, and the committed MCP
  helper module matches it;
- every id code uses is defined, and catalog output is never compared or re-cased;
- no message is ended as a sentence, cut at its full stop or first clause, stripped of its end
  punctuation or re-cased to sit in another (sentence surgery), except the legacy sites
  tools/strings/legacy-surgery.tsv names;
- catalog output held in a variable or returned by a function is never compared, re-cased or
  searched for in a message either, except the legacy sites tools/strings/legacy-self-parse.tsv names;
- no code decides on a widget's words: its text, tooltip or title compared with, searched for
  or cut at a string literal or a catalog accessor (a variable is fine: set-if-changed), unless
  tools/strings/allow-widget-text.tsv names it as an identity read outside put.gd;
- the scanner (tools/strings/scan.py) finds labels picked by state, words passed to
  .arg(), word fragments glued into a sentence, manual plural suffixes, markup and words set on
  widgets, nested JS templates and prose in packaging/install.sh.in, and leaves log calls out by
  the call they go through;
- no prose literal sits outside the catalog unless tools/strings/allow.tsv names it by
  path and sha1 with a reason and covers as many of them as its count says, and an allowlist
  entry that matches nothing fails.
"""
from pathlib import Path
from collections import Counter
import hashlib
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/strings"))
import generate  # noqa: E402
import scan  # noqa: E402
import substitute  # noqa: E402

# The checks on the tree's prose (literals outside the catalog, ids defined but unused, code
# that decides on widget text) fail on what they find. False only prints it (report mode),
# for a branch that hasn't moved its literals into the catalog yet.
ENFORCE = True

CATALOG = ROOT / "src/strings/en"
ALLOW = ROOT / "tools/strings/allow.tsv"
MCP_MODULE = ROOT / "tools/mcp/share_mcp/strings.py"
# Standalone scripts that can't source strings.sh: each is generated from its template and
# committed (tools/strings/substitute.py), as template -> script.
SUBSTITUTED = {"packaging/install.sh.in": "packaging/install.sh"}
USAGE_BASES = (*scan.SCANNED, "tests/unit", "tests/integration")
CPP_USE = re.compile(r"\bstrings::((?:[a-z][a-z0-9_]*::){2,}[a-z][a-z0-9_]*)\s*\(")
JS_USE = re.compile(r"\bstr\(\s*['\"]([a-z0-9_.]+)['\"]")
SH_USE = re.compile(r"\bputgd_str\s+([a-z0-9_.]+)")
PY_USE = re.compile(r"\bstrings\.text\(\s*['\"]([a-z0-9_.]+)['\"]")
C_USE = re.compile(r"\b(PUTGD_STR_[A-Z0-9_]+)")
# A call's parentheses, one level of nesting deep.
CALL = r"\((?:[^()]|\([^()]*\))*\)"
CPP_ACCESSOR = r"\bstrings::(?:[a-z][a-z0-9_]*::){2,}[a-z][a-z0-9_]*\s*" + CALL
JS_ACCESSOR = r"\bstr\(\s*['\"][a-z0-9_.]+['\"][^()]*\)"
READS_OUTPUT = (r"\s*(?:[!=]==?|\.\s*(?:startsWith|endsWith|contains|compare|localeCompare|indexOf|includes|toLower|toUpper"
                r"|toLowerCase|toUpperCase|toCaseFolded|section|split|left|right|mid|chopped|first|last|sliced|trimmed|replace)\b)")
COMPARED_OUTPUT = re.compile(rf"(?:{CPP_ACCESSOR}|{JS_ACCESSOR}){READS_OUTPUT}|[!=]==?\s*(?:putgd::)?(?:{CPP_ACCESSOR}|{JS_ACCESSOR})")
# Code that decides on the words a widget shows: its text, tooltip or title compared with,
# searched for, or cut at words written in the code (a string literal) or taken from the catalog.
# A widget's text compared with a value held in a variable (set-if-changed:
# `if (w->text() != x) w->setText(x)`, or a field still holding what put.gd put there) and text
# cut into lines at a character are not word decisions and pass.
WIDGET_GETTER = (r"(?:\b(?:text|currentText|windowTitle|toolTip|placeholderText)\(\)|\b(?:tabText|itemText)\([^()]*\))"
                 r"(?:\s*\.\s*(?:trimmed|simplified|toLower|toUpper|toCaseFolded)\(\))*")
# The words: a string literal (bare or in a Qt string wrapper) or a C++ catalog accessor call.
WORDS = (r"(?:(?:(?:QStringLiteral|QLatin1String|QLatin1StringView|QStringView|QString|QByteArrayLiteral|tr)\s*\(\s*)?"
         r"(?:u8?|L)?\"(?:[^\"\\\n]|\\.)*\"|(?:putgd::)?strings::(?:[a-z][a-z0-9_]*::){2,}[a-z][a-z0-9_]*\s*\()")
# A whole string literal on the left of a comparison: in a Qt string wrapper, or bare and not an argument.
WHOLE_LITERAL = (r"(?:(?:QStringLiteral|QLatin1String|QLatin1StringView|QStringView|QString|QByteArrayLiteral|tr)\s*\(\s*"
                 r"(?:u8?|L)?\"(?:[^\"\\\n]|\\.)*\"\s*\)|(?<![\w)])(?:u8?|L)?\"(?:[^\"\\\n]|\\.)*\"(?!\s*\)))")
WIDGET_TEXT = re.compile(
    rf"{WIDGET_GETTER}\s*(?:[!=]=\s*|\.\s*(?:startsWith|endsWith|contains|indexOf|lastIndexOf|compare|section|split)\(\s*){WORDS}"
    rf"|{WHOLE_LITERAL}\s*[!=]=\s*[^;&|?:(){{}}]*?{WIDGET_GETTER}"
    rf"|{CPP_ACCESSOR}\s*[!=]=\s*[^;&|?:(){{}}]*?{WIDGET_GETTER}")
ALLOW_WIDGET_TEXT = ROOT / "tools/strings/allow-widget-text.tsv"
# Sentence surgery: a message ended as a sentence, its full stop chopped, or its first letter
# re-cased, so it can stand in another sentence. An embedded message gets its own clause or
# sentence form in the catalog instead. What is left is legacy: text from any producer (or Qt,
# or a stored row) that has no clause form yet, each listed in tools/strings/legacy-surgery.tsv.
FULL_STOP = r"(?:'\.'|QLatin1Char\('\.'\))"
SURGERY = re.compile(
    rf"\bendSentence\s*{CALL}"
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
# Catalog output read indirectly: held in a variable, or returned by a function whose body returns an
# accessor's text, then compared, re-cased, searched or used as the words another message is searched for.
# A comparison with a widget's text or a member (set-if-changed) is not a word decision and passes.
CATALOG_VAR = re.compile(rf"\b(?:auto|QString)\s*&?\s*(\w+)\s*=\s*(?:[^;?]*\?\s*)?(?:putgd::)?{CPP_ACCESSOR}")
CATALOG_FUNC = re.compile(rf"\b(?:(\w+)::)?(\w+)\s*\([^()]*\)\s*(?:const\s*)?\{{(?:[^{{}};]*;){{0,2}}\s*return\b[^;]*?(?:putgd::)?{CPP_ACCESSOR}")
INDIRECT_READ = (r"\s*\.\s*(?:startsWith|endsWith|contains|compare|localeCompare|indexOf|lastIndexOf|toLower|toUpper|toCaseFolded"
                 r"|section|split)\b|\s*[!=]=(?!=)(?!\s*(?:\w+_\b|[\w>.-]*\b\w+\(\)\s*[;)&|?]))")
NEEDLE = r"\.(?:indexOf|lastIndexOf|startsWith|endsWith|section|split)\([^;()]*?"
LEGACY_SELF_PARSE = ROOT / "tools/strings/legacy-self-parse.tsv"


def widget_text_reads(src):
    """Each place src decides on a widget's words, as (line, matched text)."""
    return [(src.count("\n", 0, m.start()) + 1, m.group(0)) for m in WIDGET_TEXT.finditer(src)]


def surgery_sites(src):
    """Each place src re-punctuates or re-cases a message, as (line, matched text)."""
    sites = [(m.start(), m.group(0)) for m in SURGERY.finditer(src)]
    for m in UPPER_FIRST.finditer(src):
        statement = src[max(src.rfind(";", 0, m.start()), src.rfind("{", 0, m.start()), src.rfind("}", 0, m.start())) + 1:m.start()]
        if not UPPER_FIRST_IDENTITY.search(statement):
            sites.append((m.start(), m.group(0)))
    return [(src.count("\n", 0, at) + 1, text) for at, text in sorted(sites)]


def catalog_functions(files):
    """{name: {(file, class or None)}} for each function whose body returns an accessor's text."""
    found = {}
    for rel, src in files.items():
        if rel.endswith((".cpp", ".h")) and rel.startswith("src/"):
            for m in CATALOG_FUNC.finditer(src):
                found.setdefault(m.group(2), set()).add((rel, m.group(1)))
    return found


def indirect_reads(rel, src, functions):
    """Each place src reads catalog output through a variable or a function, as (line, matched text)."""
    names = []  # (pattern for the name, where its value is live)
    reachable = [name for name, places in functions.items()
                 if any(where == rel or (cls and re.search(rf"\b{cls}::{name}\s*\(", src)) for where, cls in places)]
    for name in reachable:
        names.append((rf"(?<![\w.>]){name}\s*{CALL}", 0, len(src)))
    held = [CATALOG_VAR]
    if reachable:
        calls = "|".join(reachable)
        held.append(re.compile(rf"\b(?:auto|QString)\s*&?\s*(\w+)\s*=\s*(?:[^;?]*\?\s*)?(?:\w+::)?(?:{calls})\s*\("))
    for pattern in held:
        for m in pattern.finditer(src):
            names.append((rf"(?<![\w.>:]){m.group(1)}\b", m.end(), m.end() + 1500))
    found = set()
    for name, start, stop in names:
        read = re.compile(rf"{name}(?:{INDIRECT_READ})|([\w)\]>.-]+)\s*[!=]=\s*{name}|{NEEDLE}{name}")
        for m in read.finditer(src, start, min(stop, len(src))):
            # On the left of a comparison: a widget's getter or a member holds what was set (set-if-changed).
            if m.group(1) and (m.group(1).endswith(("()", "_")) or m.group(1).endswith(")") and "(" not in m.group(1)):
                continue
            found.add((src.count("\n", 0, m.start()) + 1, m.group(0).strip()))
    return sorted(found)


def keyed_list(path):
    """A path<TAB>sha1 of the matched text<TAB>reason list (allow-widget-text.tsv, legacy-surgery.tsv)."""
    entries = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        if len(fields) != 3 or not re.fullmatch(r"[0-9a-f]{40}", fields[1]) or not fields[2].strip():
            raise AssertionError(f"{path.name}:{number}: want path<TAB>sha1<TAB>reason")
        entries.append((fields[0], fields[1], fields[2]))
    return entries


def unlisted(test, found, path, what):
    """found as (rel, line, text): fails on a list entry that matches nothing; returns what the list doesn't name."""
    listed = keyed_list(path)
    keys = {(rel, hashlib.sha1(text.encode()).hexdigest()) for rel, _, text in found}
    stale = [f"{rel}\t{sha1}\t{reason}" for rel, sha1, reason in listed if (rel, sha1) not in keys]
    test.assertEqual(stale, [], f"{path.name} entries that match no {what}: delete them")
    named = {(rel, sha1) for rel, sha1, _ in listed}
    return [f"{rel}:{line}: {text[:100]}" for rel, line, text in found
            if (rel, hashlib.sha1(text.encode()).hexdigest()) not in named]


def sources():
    for rel, path in scan.files(ROOT, USAGE_BASES):
        if path.suffix in (".cpp", ".h", ".c", ".js", ".py", ".sh") or path.name == "AppRun":
            if rel != "tools/mcp/share_mcp/strings.py":
                yield rel, path.read_text(encoding="utf-8", errors="replace")
    for rel in SUBSTITUTED:
        yield rel, (ROOT / rel).read_text(encoding="utf-8")


def allowlist():
    """(path, sha1, reason, count): count is how many literals with that text the file holds, 1 unless a
    fourth field says more, so a new literal with an allowed text still fails until it is counted."""
    entries = []
    for number, line in enumerate(ALLOW.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        if (len(fields) not in (3, 4) or not re.fullmatch(r"[0-9a-f]{40}", fields[1]) or not fields[2].strip()
                or (len(fields) == 4 and not re.fullmatch(r"[2-9]|[1-9][0-9]+", fields[3]))):
            raise AssertionError(f"allow.tsv:{number}: want path<TAB>sha1<TAB>reason[<TAB>count, 2 or more]")
        entries.append((fields[0], fields[1], fields[2], int(fields[3]) if len(fields) == 4 else 1))
    return entries


def allow_problems(allowed, prose):
    """allow.tsv entries that match no prose literal, and those whose count isn't the number they match."""
    counted = Counter((r.file, r.sha1) for r in prose)
    stale = [f"{path}\t{sha1}\t{reason}" for path, sha1, reason, _ in allowed if not counted[(path, sha1)]]
    miscounted = [f"{path}\t{sha1}\t{reason}: allows {count}, the file has {counted[(path, sha1)]}"
                  for path, sha1, reason, count in allowed if counted[(path, sha1)] and counted[(path, sha1)] != count]
    return stale, miscounted


def report(title, lines):
    print(f"\n[report mode] {title}: {len(lines)}")
    for line in lines[:20]:
        print("  " + line)
    if len(lines) > 20:
        print(f"  ... and {len(lines) - 20} more")


class Catalog(unittest.TestCase):
    def test_catalog_is_valid_and_generates_the_same_bytes(self):
        entries = generate.load(CATALOG)
        areas = generate.areas(CATALOG)
        self.assertEqual(generate.outputs(entries, areas), generate.outputs(generate.load(CATALOG), areas))

    def test_every_area_has_its_file(self):
        # The migration's areas (tools/strings/scan.py catalog_area) each have a file, so
        # their headers exist before the first entry lands.
        self.assertEqual(sorted(generate.areas(CATALOG)), sorted(scan.CATALOG_AREAS))

    def test_mcp_module_is_current(self):
        expected = generate.outputs(generate.load(CATALOG), generate.areas(CATALOG))["python"]
        self.assertEqual(MCP_MODULE.read_text(encoding="utf-8"), expected,
                         "regenerate: python3 tools/strings/generate.py --catalog src/strings/en "
                         "--python tools/mcp/share_mcp/strings.py")

    def test_substituted_scripts_are_current(self):
        entries = {e.id: e for e in generate.load(CATALOG)}
        for template, script in SUBSTITUTED.items():
            with self.subTest(script=script):
                self.assertEqual((ROOT / script).read_text(encoding="utf-8"),
                                 substitute.substitute((ROOT / template).read_text(encoding="utf-8"), entries),
                                 f"edit {template}, not {script}, then run: python3 tools/strings/substitute.py "
                                 f"--catalog src/strings/en {template} {script}")


class Usage(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.entries = generate.load(CATALOG)
        cls.files = dict(sources())

    def test_ids_in_use_are_defined(self):
        defined = {consumer: {e.id for e in self.entries if e.uses(consumer)} for consumer in generate.CONSUMERS}
        macros = {generate.c_macro(e) + suffix for e in self.entries if e.uses("c")
                  for suffix in (("_ONE", "_OTHER") if e.plural else ("",))}
        used, undefined = set(), []
        for rel, src in self.files.items():
            uses = []
            if rel.endswith((".cpp", ".h")):
                uses = [("cpp", m.replace("::", ".")) for m in CPP_USE.findall(src) if not m.startswith("detail::")]
            elif rel.endswith(".js"):
                uses = [("gnome", m) for m in JS_USE.findall(src)]
            elif rel.endswith(".sh") or rel.endswith("AppRun"):
                uses = [("shell", m) for m in SH_USE.findall(src)]
            elif rel.endswith(".py"):
                uses = [("mcp", m) for m in PY_USE.findall(src)]
            elif rel.endswith(".c"):
                uses = [("c", m) for m in C_USE.findall(src)]
            if rel in SUBSTITUTED:
                uses = [("shell", ident) for ident in substitute.ids(src)]
            for consumer, ident in uses:
                known = macros if consumer == "c" else defined[consumer]
                (used.add(ident) if ident in known else undefined.append(f"{rel}: {ident} ({consumer})"))
        self.assertEqual(undefined, [], "ids used but not defined for that consumer in src/strings/en/")
        unused = sorted(e.id for e in self.entries
                        if e.id not in used and not any(m.startswith(generate.c_macro(e)) for m in used))
        if ENFORCE:
            self.assertEqual(unused, [], "ids defined but never used")
        else:
            report("catalog ids no code uses yet", unused)

    def test_catalog_output_is_never_compared_or_recased(self):
        found = [f"{rel}:{src.count(chr(10), 0, m.start()) + 1}: {m.group(0)[:100]}"
                 for rel, src in self.files.items() if rel.endswith((".cpp", ".h", ".js"))
                 for m in COMPARED_OUTPUT.finditer(src)]
        self.assertEqual(found, [], "decide on codes and state, never on the words shown")

    def test_catalog_output_is_not_read_through_a_name(self):
        functions = catalog_functions(self.files)
        reads = [(rel, line, text) for rel, src in self.files.items() if rel.endswith((".cpp", ".h")) and rel.startswith("src/")
                 for line, text in indirect_reads(rel, src, functions)]
        found = unlisted(self, reads, LEGACY_SELF_PARSE, "read")
        self.assertEqual(found, [], "decide on codes and state, never on the words shown; legacy text from any producer "
                                    "goes in tools/strings/legacy-self-parse.tsv with the sha1 of the matched text and why")

    def test_code_does_not_read_its_own_widget_text(self):
        reads = [(rel, line, text) for rel, src in self.files.items() if rel.endswith((".cpp", ".h")) and rel.startswith("src/")
                 for line, text in widget_text_reads(src)]
        found = unlisted(self, reads, ALLOW_WIDGET_TEXT, "read")
        if ENFORCE:
            self.assertEqual(found, [], "decide on codes and state, never on the words shown; an identity read outside "
                                        "put.gd goes in tools/strings/allow-widget-text.tsv with the sha1 of the matched text")
        else:
            report("code that decides on widget text", found)

    def test_messages_are_not_cut_into_other_sentences(self):
        sites = [(rel, line, text) for rel, src in self.files.items() if rel.endswith((".cpp", ".h")) and rel.startswith("src/")
                 for line, text in surgery_sites(src)]
        found = unlisted(self, sites, LEGACY_SURGERY, "site")
        self.assertEqual(found, [], "give the embedded message a clause or sentence form in the catalog; legacy text "
                                    "from any producer goes in tools/strings/legacy-surgery.tsv with the sha1 of the "
                                    "matched text and why")


class Scanner(unittest.TestCase):
    def categories(self, path, source):
        return {(r.text, r.category) for r in scan.scan_source(path, source)}

    def test_labels_picked_by_state_are_prose(self):
        found = self.categories("src/ui/Fixture.cpp", 'void f(QLabel* l, bool paused) {\n'
                                '    l->setText(paused ? "Resume" : "Pause");\n'
                                '    l->setToolTip(paused ? QStringLiteral("Resume recording") : tr("Pause recording"));\n'
                                '    const auto mode = paused ? "region" : "window";\n}\n')
        self.assertLessEqual({("Resume", "user"), ("Pause", "user"), ("Resume recording", "user"),
                              ("Pause recording", "user"), ("region", "ident"), ("window", "ident")}, found)

    def test_words_passed_to_arg_are_prose(self):
        found = self.categories("src/ui/Fixture.cpp", 'QString f(int n) {\n'
                                '    return QString("Clear %1 %2 from the log?").arg(n).arg(n == 1 ? "entry" : "entries");\n'
                                '}\nQString g(int n) { return QStringLiteral("%1 %2").arg(n == 1 ? " is" : "s are", "it"); }\n')
        self.assertLessEqual({("Clear %1 %2 from the log?", "user"), ("entry", "user"), ("entries", "user"),
                              (" is", "user"), ("s are", "user"), ("it", "user")}, found)

    def test_nested_js_templates_are_read_whole(self):
        found = self.categories("integrations/gnome/extension.js",
                                "label.text = `Uploaded ${n} ${n === 1 ? 'file' : `files to ${dir}`}`;\n"
                                "const options = {mode: 'region', title: `Size ${w}×${h}`};\n"
                                "const re = /it's not a 'string'/;\n")
        self.assertLessEqual({("Uploaded ${} ${}", "user"), ("file", "user"), ("files to ${}", "user"),
                              ("region", "ident"), ("Size ${}×${}", "user")}, found)
        self.assertNotIn("string", {text for text, _ in found})

    def test_shell_catalog_lookups_are_not_prose(self):
        found = self.categories("packaging/appimage/AppRun",
                                'host_refusal "$(putgd_str packaging.appimage.start_refused)" \'Use Plasma 6, or install the package.\'\n')
        self.assertLessEqual({("$(putgd_str packaging.appimage.start_refused)", "ident"),
                              ("Use Plasma 6, or install the package.", "user")}, found)

    def test_log_calls_are_exempt_by_their_call(self):
        found = self.categories("src/app/Fixture.cpp", 'void f() {\n'
                                '    qCWarning(logApp) << "Upload failed for a reason";\n'
                                '    logging::info(logApp, "Saved the picture", {{"why", "the disk was full"}});\n'
                                '    error = {"save_failed", "Couldn\'t save the picture."};\n}\n')
        self.assertLessEqual({("Upload failed for a reason", "log"), ("Saved the picture", "log"),
                              ("the disk was full", "log"), ("Couldn't save the picture.", "message")}, found)
        found = self.categories("tools/mcp/share_mcp/fixture.py",
                                'import logging\nlogging.warning("Could not reach the CLI at all")\n'
                                'def f():\n    return failure("cli_unavailable", "Cannot launch the configured CLI")\n')
        self.assertLessEqual({("Could not reach the CLI at all", "log"),
                              ("Cannot launch the configured CLI", "agent")}, found)


    def test_fragments_and_markup_at_sinks_are_prose(self):
        found = self.categories("src/ui/Fixture.cpp", 'void f(QLabel* l, int n, bool shape) {\n'
                                '    l->setText(QString::number(n) + " file" + (n == 1 ? "" : "s"));\n'
                                '    l->setText(QLatin1String("<b>Saved</b>"));\n'
                                '    l->setAccessibleName(title + (shape ? " selected" : " tool"));\n'
                                '    error_ = method + " failed: " + why;\n'
                                '    l->setObjectName("row" + name);\n}\n')
        self.assertLessEqual({(" file", "user"), ("s", "user"), ("<b>Saved</b>", "user"), (" selected", "user"),
                              (" tool", "user"), (" failed: ", "user"), ("row", "ident")}, found)
        found = self.categories("integrations/gnome/extension.js", "label.text = 'save';\nconst mode = 'region';\n")
        self.assertLessEqual({("save", "user"), ("region", "ident")}, found)

    def test_the_install_template_is_scanned(self):
        self.assertIn("packaging/install.sh.in", {rel for rel, _ in scan.files(ROOT)})
        found = self.categories("packaging/install.sh.in",
                                "die @'packaging.install.missing_sudo_native'@\n"
                                "note @\"packaging.install.using_sudo manager=$manager\"@\n"
                                "die 'Some prose the catalog never sees.'\n"
                                "sudo sh -c '\n    set -eu\n    dnf install \"$1\"\n' sh \"$file\"\n")
        self.assertLessEqual({("packaging.install.missing_sudo_native", "ident"),
                              ("packaging.install.using_sudo manager=$manager", "ident"),
                              ("Some prose the catalog never sees.", "user")}, found)
        self.assertNotIn("user", {category for text, category in found if "set -eu" in text})

    def test_an_allowed_text_covers_only_its_count(self):
        prose = [scan.Literal("src/ui/A.cpp", line, "Some words here", "cpp", "user", "") for line in (1, 2)]
        sha1 = prose[0].sha1
        self.assertEqual(allow_problems([("src/ui/A.cpp", sha1, "why", 2)], prose), ([], []))
        self.assertEqual(len(allow_problems([("src/ui/A.cpp", sha1, "why", 1)], prose)[1]), 1)
        self.assertEqual(len(allow_problems([("src/ui/B.cpp", sha1, "why", 1)], prose)[0]), 1)


class IndirectOutput(unittest.TestCase):
    def reads(self, source):
        files = {"src/ui/Fixture.cpp": source}
        return [text for _, text in indirect_reads("src/ui/Fixture.cpp", source, catalog_functions(files))]

    def test_output_read_through_a_name_is_found(self):
        for source in ('void f(QString reason) { const auto none = strings::ui::w::no_output(); if (reason == none) hide(); }',
                       'QString noOutput() { return strings::ui::w::no_output(); }\nbool f(QString r) { return r == noOutput(); }',
                       'void f() { const auto label = strings::ui::w::audio(); add(label.toLower()); }',
                       'QString recovery() { return strings::h::m::retry_upload(); }\n'
                       'void f(QString text) { const auto action = recovery(); text.lastIndexOf(" Select " + action + " "); }',
                       'void f(QString reason) { static const QString prefix = strings::e::i::couldnt_save(); }\n'
                       'QString lead() { return strings::e::i::couldnt_save(); }\nvoid g(QString r) { if (r.startsWith(lead())) cut(); }'):
            with self.subTest(source=source):
                self.assertEqual(len(self.reads(source)), 1)

    def test_set_if_changed_passes(self):
        for source in ('void f() { const auto text = strings::ui::w::saving(); if (status_->text() != text) status_->setText(text); }',
                       'void f() { const auto label = strings::t::m::update(); if (label == updateLabel_) return; }',
                       'void f() { const auto text = strings::r::w::drag(); if (accessibleDescription() == text) return; }'):
            with self.subTest(source=source):
                self.assertEqual(self.reads(source), [])


class WidgetText(unittest.TestCase):
    def reads(self, source):
        return [text for _, text in widget_text_reads(source)]

    def test_words_read_from_a_widget_are_found(self):
        for source in ('if (tabs->tabText(i) == QStringLiteral("General")) return i;',
                       'if (button->text() == "&Pick Screen Color") rename(button);',
                       'if (button->text() != putgd::strings::ui::dialog::cancel()) return;',
                       'const bool failed = status_->text().startsWith(QLatin1String("Couldn\'t"));',
                       'if (row->toolTip().contains(strings::history::window::uploading())) busy = true;',
                       'const auto topic = windowTitle().section(" — ", 0, 0);',
                       'const auto parts = label->text().split(QStringLiteral(" · "));',
                       'if ("Pause" == pause_->text()) resume();',
                       'if (strings::record::bar::pause() == pause_->text()) resume();',
                       'if (field->text().trimmed().toLower() == u"keep forever") forever = true;',
                       'if (combo->currentText() == tr("Custom")) custom();'):
            with self.subTest(source=source):
                self.assertEqual(len(self.reads(source)), 1)

    def test_set_if_changed_and_line_cuts_pass(self):
        for source in ('if (w->text() != x) w->setText(x);',
                       'if (time_->text() != text) time_->setText(text);',
                       'if (field->text() == field->property("shown").toString()) field->setText(next);',
                       'if (guard->profileId_->text() != profileId) return;',
                       'first = action->isSeparator() && action->text() == item->text;',
                       'const auto label = item.text().section(\'\\n\', 0, 0);',
                       'const auto lines = list->item(row)->text().split(\'\\n\');',
                       'if (title_->text() != draft_.value("title").toString()) title_->setText(title);',
                       'if (keyFile_->text() != path) { keyFile_->setText(path); }',
                       'if (field->property("shownFor") != profileId_->text()) reveal();'):
            with self.subTest(source=source):
                self.assertEqual(self.reads(source), [])


class Surgery(unittest.TestCase):
    def sites(self, source):
        return [text for _, text in surgery_sites(source)]

    def test_re_punctuated_and_re_cased_messages_are_found(self):
        for source in ('return strings::x::y::failed(endSentence(error.message));',
                       'auto why = reason.trimmed(); if (why.endsWith(\'.\')) why.chop(1);',
                       'while (message.endsWith(\'.\')) message.chop(1);',
                       'if (!reason.isEmpty() && !reason.endsWith(\'.\')) reason += \'.\';',
                       'return text.isEmpty() || text.endsWith(\'.\') ? text : text + ".";',
                       'return message.left(1).toLower() + message.mid(1);',
                       'if (!text.isEmpty()) text[0] = text[0].toLower();',
                       'if (!QStringLiteral(".!?").contains(reason.back())) reason += \'.\';',
                       'while (!message.isEmpty() && QStringLiteral(".!?").contains(message.back())) message.chop(1);',
                       'const auto cause = message.section(". ", 0, 0);',
                       'return reason.left(1).toUpper() + reason.mid(1);'):
            with self.subTest(source=source):
                self.assertEqual(len(self.sites(source)), 1)

    def test_identifiers_and_numbers_pass(self):
        for source in ('setObjectName("shortcutRow" + action.left(1).toUpper() + action.mid(1));',
                       'const auto text = strings::x::y::sentence(reason);',
                       'if (path.endsWith(\'/\')) path.chop(1);',
                       'auto* edit = findChild<QLineEdit*>("sftp" + key.left(1).toUpper() + key.mid(1));',
                       'logging::info(logApp, noun.left(1).toUpper() + noun.mid(1) + " answered late");'):
            with self.subTest(source=source):
                self.assertEqual(self.sites(source), [])


class Tree(unittest.TestCase):
    def test_prose_stays_in_the_catalog(self):
        allowed = allowlist()
        prose = [r for r in scan.scan() if r.prose]
        keys = {(r.file, r.sha1) for r in prose}
        stale, miscounted = allow_problems(allowed, prose)
        self.assertEqual(stale, [], "allow.tsv entries that match no literal: delete them")
        self.assertEqual(miscounted, [], "an allow.tsv entry covers as many literals as its count says (a fourth field, "
                                         "1 when absent): fix the new literal, or count it with why")
        allowed_keys = {(path, sha1) for path, sha1, _, _ in allowed}
        outside = [f"{r.file}:{r.line}\t{r.category}\t{r.text[:80]!r}" for r in prose if (r.file, r.sha1) not in allowed_keys]
        if ENFORCE:
            self.assertEqual(outside, [], "move these into src/strings/en/<area>.toml, or allow one in tools/strings/allow.tsv "
                                          "with its sha1 (python3 -c 'import hashlib,sys; print(hashlib.sha1(sys.argv[1]."
                                          "encode()).hexdigest())' TEXT) and why it stays")
        else:
            report("prose literals outside the catalog", outside)


if __name__ == "__main__":
    unittest.main()
