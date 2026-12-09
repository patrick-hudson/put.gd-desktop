"""Interface text lives in the catalog, src/strings/en/<area>.toml (tools/strings/generate.py).

Prose written as a literal anywhere else is invisible to the catalog: it can't be found,
reviewed or translated, and code that compares or re-cases catalog output breaks when
the wording changes. This check holds the line:

- the catalog is valid and generates the same bytes every time, and the committed MCP
  helper module matches it;
- every id code uses is defined, and catalog output is never compared or re-cased;
- the scanner (tools/strings/scan.py) finds labels picked by state, words passed to
  .arg(), nested JS templates, and leaves log calls out by the call they go through;
- no prose literal sits outside the catalog unless tools/strings/allow.tsv names it by
  path and sha1 with a reason, and an allowlist entry that matches nothing fails.
"""
from pathlib import Path
import re
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/strings"))
import generate  # noqa: E402
import scan  # noqa: E402
import substitute  # noqa: E402

# Report mode. Until the migration moves the tree's literals into the catalog, the checks
# on the tree's existing prose (literals outside the catalog, ids defined but unused, code
# that reads widget text) print what they find and pass. The migration PR turns this on;
# every other check here already fails.
ENFORCE = False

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
WIDGET_TEXT = re.compile(r"(?:\b(?:text|currentText|windowTitle|toolTip|placeholderText)\(\)|\btabText\([^()]*\))"
                         r"\s*(?:[!=]=|\.\s*(?:startsWith|endsWith|contains|toLower|toUpper|section|split)\()")


def sources():
    for rel, path in scan.files(ROOT, USAGE_BASES):
        if path.suffix in (".cpp", ".h", ".c", ".js", ".py", ".sh") or path.name == "AppRun":
            if rel != "tools/mcp/share_mcp/strings.py":
                yield rel, path.read_text(encoding="utf-8", errors="replace")
    for rel in SUBSTITUTED:
        yield rel, (ROOT / rel).read_text(encoding="utf-8")


def allowlist():
    entries = []
    for number, line in enumerate(ALLOW.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        if len(fields) != 3 or not re.fullmatch(r"[0-9a-f]{40}", fields[1]) or not fields[2].strip():
            raise AssertionError(f"allow.tsv:{number}: want path<TAB>sha1<TAB>reason")
        entries.append((fields[0], fields[1], fields[2]))
    return entries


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

    def test_code_does_not_read_its_own_widget_text(self):
        found = [f"{rel}:{src.count(chr(10), 0, m.start()) + 1}: {m.group(0)[:100]}"
                 for rel, src in self.files.items() if rel.endswith((".cpp", ".h")) and rel.startswith("src/")
                 for m in WIDGET_TEXT.finditer(src)]
        if ENFORCE:
            self.assertEqual(found, [], "decide on codes and state, never on the words shown")
        else:
            report("code that compares or re-cases widget text", found)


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


class Tree(unittest.TestCase):
    def test_prose_stays_in_the_catalog(self):
        allowed = allowlist()
        prose = [r for r in scan.scan() if r.prose]
        keys = {(r.file, r.sha1) for r in prose}
        stale = [f"{path}\t{sha1}\t{reason}" for path, sha1, reason in allowed if (path, sha1) not in keys]
        self.assertEqual(stale, [], "allow.tsv entries that match no literal: delete them")
        allowed_keys = {(path, sha1) for path, sha1, _ in allowed}
        outside = [f"{r.file}:{r.line}\t{r.category}\t{r.text[:80]!r}" for r in prose if (r.file, r.sha1) not in allowed_keys]
        if ENFORCE:
            self.assertEqual(outside, [], "move these into src/strings/en/<area>.toml, or allow one in tools/strings/allow.tsv "
                                          "with its sha1 (python3 -c 'import hashlib,sys; print(hashlib.sha1(sys.argv[1]."
                                          "encode()).hexdigest())' TEXT) and why it stays")
        else:
            report("prose literals outside the catalog", outside)


if __name__ == "__main__":
    unittest.main()
