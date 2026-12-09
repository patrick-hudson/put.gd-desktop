#!/usr/bin/env python3
"""The string catalog's tools: tools/strings/generate.py, migrate.py and substitute.py.

A catalog the generator lets through with a hole in it (an undeclared placeholder, a
missing plural form, two entries one C macro) shows people broken text or fails a
consumer's build far from the cause; outputs that differ between runs rebuild the whole
tree and make en.cat's fingerprint useless. The non-Qt consumers must fill a placeholder
once, as the C++ lookup does. migrate.py rewrites source files by file + text +
occurrence, so it must stop, not guess, when an occurrence could name another literal,
and leave every glued, plural or self-parsed site to a person. check_identical.py and
compare_renders.py are the migration's proof that no English and no pixel changed.
"""
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/strings"))
import build_worklists  # noqa: E402
import check_identical  # noqa: E402
import compare_renders  # noqa: E402
import generate  # noqa: E402
import migrate  # noqa: E402
import substitute  # noqa: E402

# ByteSize::fileSummary's labels (src/core/ByteSize.h): halves round up, as Qt's
# QString::number does. tests/unit/test_strings.cpp checks the C++ side of the same ties.
SIZES = [(0, "0 KB"), (102, "<0.1 KB"), (103, "0.1 KB"), (1075, "1.0 KB"), (2304, "2.3 KB"), (10239, "10.0 KB"),
         (10240, "10 KB"), (10752, "11 KB"), (1048575, "1024 KB"), (1048576, "1 MB"), (1053819, "1.01 MB"),
         (1572864, "1.5 MB"), (1073741823, "1024 MB"), (1078984704, "1 GB"), (5368709120, "5 GB")]
CONSUMERS = '''
[demo.files.cleared]
one = "Cleared %{count} file from %{place}."
other = "Cleared %{count} files from %{place}."
count = "count"
params = {count = "int", place = "string"}
used_by = ["gnome", "shell", "c", "mcp"]
context = "Fixture."

[demo.files.size]
text = "Uses %{size}."
params = {size = "size"}
used_by = ["gnome", "mcp"]
context = "Fixture."
'''


class Catalog(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def load(self, text):
        path = Path(self.tmp.name) / "en.toml"
        path.write_text(text, encoding="utf-8")
        return generate.load(path)

    def test_refuses_catalogs_with_holes(self):
        ok = 'context = "c"\n'
        cases = {
            '[a.b]\ntext = "Hi"\n' + ok: "three or more",
            '[a.B.c]\ntext = "Hi"\n' + ok: "three or more",
            '[a.delete.c]\ntext = "Hi"\n' + ok: "reserved word",
            '[a.b.c]\ntext = "Hi"\n' + ok + '[a.b.c]\ntext = "Ho"\n' + ok: "duplicate id",
            '[a.b.c]\ntext = "Hi %{name}"\n' + ok: "undeclared %{name}",
            '[a.b.c]\ntext = "Hi"\nparams = {name = "string"}\n' + ok: "declared but not used",
            '[a.b.c]\ntext = "Hi %{n}"\nparams = {n = "float"}\n' + ok: "has type 'float'",
            '[a.b.c]\none = "One"\n' + ok: "one and other together",
            '[a.b.c]\none = "One"\nother = "Many"\n' + ok: "count =",
            '[a.b.c]\none = "%{n} one"\nother = "%{n} many"\ncount = "n"\nparams = {n = "int"}\ntranslate = false\n' + ok:
                "translate = false takes text",
            '[a.b.c]\none = "%{n} one"\nother = "%{n}"\ncount = "n"\nparams = {n = "string"}\n' + ok: "declared int or number param",
            '[a.b.c]\ntext = "%{n} items"\nparams = {n = "number"}\nused_by = ["cpp", "gnome"]\n' + ok: "number params",
            '[a.b.c]\none = "One in %{p}"\nother = "%{n} files"\ncount = "n"\nparams = {n = "int", p = "path"}\n' + ok:
                "other doesn't use %{p}",
            '[a.b.c]\ntext = "Rename to {filename}"\n' + ok: "has no %",
            '[a.b.c]\ntext = "Saved %1"\n' + ok: "Qt placeholder %1",
            '[a.b.c]\ntext = "Saved %{x"\nparams = {x = "string"}\n' + ok: "unterminated",
            '[a.b.c]\ntext = "Hi "\n' + ok: "whitespace",
            '[a.b.c]\ntext = "Hi"\n': "context",
            '[a.b.c]\ntext = "Hi"\ncolour = "red"\n' + ok: "unknown field colour",
            '[a.b.c]\ntext = "Hi %{n}"\nparams = "n"\n' + ok: "params is a table",
            '[a.b.c]\ntext = 3\n' + ok: "non-empty string",
            '[a.b.c]\ntext = "Hi"\nused_by = "gnome"\n' + ok: "used_by must list",
            '[a.b.c]\ntext = "Hi"\n' + ok + '[a.b.c.d]\ntext = "Ho"\n' + ok: "prefix of another id",
            '[a.b.c]\ntext = "%{s}"\nparams = {s = "size"}\nused_by = ["shell"]\n' + ok: "size params",
            '[a.b_c.d]\ntext = "Hi"\nused_by = ["c"]\n' + ok + '[a.b.c_d]\ntext = "Ho"\nused_by = ["c"]\n' + ok: "C macro",
        }
        for text, error in cases.items():
            with self.subTest(error=error), self.assertRaises(generate.CatalogError) as caught:
                self.load(text)
            self.assertIn(error, str(caught.exception))

    def test_outputs_are_the_same_bytes_every_run(self):
        out = Path(self.tmp.name)
        args = ["--catalog", str(ROOT / "src/strings/en")]
        for run in ("one", "two"):
            names = {"catalog-cpp": "catalog.cpp", "cat": "en.cat", "js": "strings.js", "sh": "strings.sh",
                     "c-header": "putgd-strings.h", "python": "strings.py"}
            options = [x for option, name in names.items() for x in ("--" + option, str(out / run / name))]
            self.assertEqual(generate.main(args + ["--headers", str(out / run)] + options), 0)
        one = {p.relative_to(out / "one"): p.read_bytes() for p in (out / "one").rglob("*") if p.is_file()}
        two = {p.relative_to(out / "two"): p.read_bytes() for p in (out / "two").rglob("*") if p.is_file()}
        self.assertEqual(one, two)
        self.assertIn(Path("putgd/strings/tray.h"), one)
        # An area file with no C++ entries still gets its header: CMake names them from the file list.
        self.assertIn(Path("putgd/strings/history.h"), one)

    def write_areas(self, files):
        folder = Path(self.tmp.name) / "en"
        folder.mkdir()
        for name, text in files.items():
            (folder / name).write_text(text, encoding="utf-8")
        return folder

    def test_area_files_read_as_one_catalog(self):
        ok = 'context = "c"\n'
        folder = self.write_areas({"tray.toml": '[tray.a.b]\ntext = "Hi"\n' + ok,
                                   "history.toml": '[history.a.b]\ntext = "Ho"\n' + ok, "ui.toml": "# none yet\n"})
        entries = generate.load(folder)
        self.assertEqual([e.id for e in entries], ["history.a.b", "tray.a.b"])
        self.assertEqual(generate.areas(folder), ["history", "tray", "ui"])
        headers = generate.outputs(entries, generate.areas(folder))["headers"]
        self.assertEqual(sorted(headers), ["history", "tray", "ui"])
        self.assertNotIn("namespace putgd::strings::ui", headers["ui"])

    def test_refuses_ids_outside_their_area_file(self):
        ok = 'context = "c"\n'
        cases = {
            "ids in tray.toml start with tray.": {"tray.toml": '[history.a.b]\ntext = "Hi"\n' + ok},
            "an area file is named": {"Tray-menu.toml": '[tray.a.b]\ntext = "Hi"\n' + ok},
            "no area files": {},
        }
        for error, files in cases.items():
            with self.subTest(error=error):
                folder = self.write_areas(files)
                with self.assertRaises(generate.CatalogError) as caught:
                    generate.load(folder)
                self.assertIn(error, str(caught.exception))
                for child in folder.iterdir():
                    child.unlink()
                folder.rmdir()

    def test_en_cat_layout_and_fingerprint(self):
        entries = self.load('[a.b.c]\ntext = "Hi"\ncontext = "c"\n[a.b.d]\none = "%{n} file"\nother = "%{n} files"\n'
                            'count = "n"\nparams = {n = "int"}\ncontext = "c"\n[a.b.e]\ntext = "put.gd"\n'
                            'translate = false\ncontext = "c"\n')
        cat = generate.outputs(entries)["cat"]
        magic, version, count, fingerprint, blob_size, _ = generate.HEADER.unpack_from(cat)
        self.assertEqual((magic, version, count), (b"PUTGDSTR", 1, 3))  # translate=false has no slot
        offsets = struct.unpack_from(f"<{count + 1}I", cat, generate.HEADER.size)
        blob = cat[generate.HEADER.size + 4 * (count + 1):-32]
        self.assertEqual([blob[a:b] for a, b in zip(offsets, offsets[1:])], [b"Hi", b"%{n} file", b"%{n} files"])
        self.assertEqual(cat[-32:], hashlib.sha256(cat[:-32]).digest())
        # Wording and placeholders are the build's identity; a context note is not.
        reworded = self.load('[a.b.c]\ntext = "Hello"\ncontext = "c"\n')
        noted = self.load('[a.b.c]\ntext = "Hi"\ncontext = "Another note"\n')
        original = self.load('[a.b.c]\ntext = "Hi"\ncontext = "c"\n')
        fingerprint = lambda e: generate.fingerprint(generate.layout(e)[2])
        self.assertNotEqual(fingerprint(reworded), fingerprint(original))
        self.assertEqual(fingerprint(noted), fingerprint(original))


class Consumers(unittest.TestCase):
    """Each consumer fills a placeholder once: a value holding %{place} stays as it is."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.dir = Path(cls.tmp.name)
        (cls.dir / "en.toml").write_text(CONSUMERS, encoding="utf-8")
        cls.out = generate.outputs(generate.load(cls.dir / "en.toml"))
        for name, key in (("strings.js", "js"), ("strings.sh", "sh"), ("putgd-strings.h", "c_header"), ("strings.py", "python")):
            (cls.dir / name).write_text(cls.out[key], encoding="utf-8")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_python(self):
        spec = importlib.util.spec_from_file_location("putgd_strings_fixture", self.dir / "strings.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.assertEqual(module.text("demo.files.cleared", count=1, place="%{count}"), "Cleared 1 file from %{count}.")
        self.assertEqual(module.text("demo.files.cleared", count=3, place="History"), "Cleared 3 files from History.")
        self.assertEqual([module.size(n) for n, _ in SIZES], [label for _, label in SIZES])

    def test_shell(self):
        script = f'. "{self.dir / "strings.sh"}"; putgd_str demo.files.cleared count=1 "place=%{{count}} \'q\'"; echo; ' \
                 f'putgd_str demo.files.cleared count=12 place=History; echo'
        result = subprocess.run(["sh", "-c", script], capture_output=True, text=True, check=True)
        self.assertEqual(result.stdout, "Cleared 1 file from %{count} 'q'.\nCleared 12 files from History.\n")
        self.assertNotIn("demo.files.size", self.out["sh"])

    @unittest.skipUnless(shutil.which("node"), "node is not installed")
    def test_javascript(self):
        script = (f"import {{str}} from '{(self.dir / 'strings.js').as_uri()}';\n"
                  "console.log(JSON.stringify([str('demo.files.cleared', {count: 1, place: '%{count}'}), "
                  f"str('demo.files.cleared', {{count: 2, place: 'History'}}), {json.dumps([n for n, _ in SIZES])}"
                  ".map(n => str('demo.files.size', {size: n}))]));\n")
        (self.dir / "check.mjs").write_text(script, encoding="utf-8")
        result = subprocess.run(["node", str(self.dir / "check.mjs")], capture_output=True, text=True, check=True)
        one, other, sizes = json.loads(result.stdout)
        self.assertEqual((one, other), ("Cleared 1 file from %{count}.", "Cleared 2 files from History."))
        self.assertEqual(sizes, [f"Uses {label}." for _, label in SIZES])

    @unittest.skipUnless(shutil.which("cc"), "no C compiler")
    def test_c(self):
        program = self.dir / "check.c"
        program.write_text('#include <stdio.h>\n#include "putgd-strings.h"\nint main(void) {\n'
                           '    const char *names[] = {"count", "place"}, *values[] = {"1", "%{count}"};\n'
                           '    char out[64], small[8];\n'
                           '    int fits = putgd_str_format(out, sizeof out, PUTGD_STR_DEMO_FILES_CLEARED_ONE, names, values, 2);\n'
                           '    int cut = putgd_str_format(small, sizeof small, PUTGD_STR_DEMO_FILES_CLEARED_ONE, names, values, 2);\n'
                           '    printf("%d %s|%d %s", fits, out, cut, small);\n    return 0;\n}\n', encoding="utf-8")
        subprocess.run(["cc", "-std=c99", "-Wall", "-Werror", "-o", str(self.dir / "check"), str(program)], check=True)
        result = subprocess.run([str(self.dir / "check")], capture_output=True, text=True, check=True)
        self.assertEqual(result.stdout, "0 Cleared 1 file from %{count}.|-1 Cleared")


FIXTURE = '''#include "ui/Fixture.h"

void Fixture::show(QLabel* a, QLabel* b, int n) {
    a->setText(QStringLiteral("Upload finished"));
    b->setText("Upload finished");
    qCWarning(logUi) << "Upload finished in the log";
    a->setToolTip(tr("Open the folder"));
}
'''

# One site of each kind --plan proposes, and each kind it leaves to a person.
SITES = '''#include "ui/Fixture.h"
#include <QLabel>

void Fixture::sites(QLabel* a, const Item& item, int n, bool paused) {
    a->setText(QStringLiteral("Couldn't save %1: %2.").arg(item.path(), m_reason));
    a->setText(QString("%2 of %1 sent").arg(total).arg(item.size()));
    a->setToolTip(paused ? QStringLiteral("Resume recording") : tr("Pause recording"));
    error = {QStringLiteral("save_failed"), QStringLiteral("Couldn't save the picture.")};
    a->setText(QStringLiteral("Uploaded ") + item.name());
    a->setText(QStringLiteral("%1 %2 waiting").arg(n).arg(n == 1 ? "file" : "files"));
    a->setText(QStringLiteral("Cleared %1 item(s) from History").arg(n));
    if (a->text() == QStringLiteral("Paused recording")) return;
    a->setText(QStringLiteral("Step %1 of %2").arg(n, 2, 10, QLatin1Char('0')).arg(total));
    a->setText(QStringLiteral("Saved to the folder").toUpper());
    static const char* label = "Saved to the folder";
    a->setText(QStringLiteral("%1 copied to clipboard").arg(item.name()));
}
'''


class Substitute(unittest.TestCase):
    """A standalone script (packaging/install.sh) gets its English at build time: the script
    it makes must run the text as words, never as shell, and a marker that can't be filled
    must stop the build rather than publish a hole."""
    CATALOG = '''
[demo.script.plain]
text = "Don't stop; it's $HOME's `job`"
used_by = ["shell"]
context = "Fixture."

[demo.script.filled]
text = "Missing %{tool} in \\"$PATH\\""
params = {tool = "code"}
used_by = ["shell"]
context = "Fixture."

[demo.script.help]
text = "Usage: demo [--x]\\nNothing else."
used_by = ["shell"]
context = "Fixture."

[demo.script.cpp_only]
text = "Not for scripts"
context = "Fixture."
'''

    def entries(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "demo.toml"
            path.write_text(self.CATALOG)
            return {e.id: e for e in generate.load(path)}

    def test_markers_become_shell_words_that_print_the_english(self):
        template = ("#!/bin/sh\n#@ a template note\ntool=sha256sum\nprintf '%s\\n' @'demo.script.plain'@\n"
                    "printf '%s\\n' @\"demo.script.filled tool=$tool\"@\ncat <<'X'\n@=demo.script.help@\nX\n")
        script = substitute.substitute(template, self.entries())
        self.assertNotIn("#@", script)
        self.assertEqual(substitute.ids(template), ["demo.script.plain", "demo.script.filled", "demo.script.help"])
        out = subprocess.run(["sh", "-c", script], capture_output=True, text=True, check=True).stdout
        self.assertEqual(out, "Don't stop; it's $HOME's `job`\nMissing sha256sum in \"$PATH\"\nUsage: demo [--x]\nNothing else.\n")

    def test_a_marker_that_cant_be_filled_stops(self):
        entries = self.entries()
        for template in ("@'demo.script.cpp_only'@", "@'demo.script.missing'@", "@'demo.script.filled'@",
                         "@\"demo.script.filled\"@", "@\"demo.script.filled tool=$t other=$o\"@", "@=demo.script.filled@",
                         "@\"demo.script.filled tool=$t'@"):
            with self.subTest(template=template), self.assertRaises(substitute.SubstituteError):
                substitute.substitute(template, entries)


class Migrate(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        (self.root / "src/ui").mkdir(parents=True)
        (self.root / "src/strings/en").mkdir(parents=True)
        (self.root / "tools/strings").mkdir(parents=True)
        self.source = self.root / "src/ui/Fixture.cpp"
        self.source.write_text(FIXTURE, encoding="utf-8")
        (self.root / "src/strings/en/ui.toml").write_text("", encoding="utf-8")
        self.inventory = self.root / "tools/strings/inventory.json"

    def run_migrate(self, mode, *paths):
        if mode in ("plan", "rebase"):
            return migrate.main(["--" + mode, *(paths or ["src"]), "--root", str(self.root)])
        return migrate.main(["--" + mode, "--root", str(self.root)])

    def entries(self):
        return json.loads(self.inventory.read_text())["entries"]

    def test_plans_and_rewrites_each_occurrence(self):
        self.assertEqual(self.run_migrate("plan"), 0)
        planned = self.entries()
        self.assertEqual(sorted((e["text"], e["occurrence"], e["count"]) for e in planned),
                         [("Open the folder", 1, 1), ("Upload finished", 1, 2), ("Upload finished", 2, 2)])
        # The same text in one file shares an id; ids are area.<file stem>.<slug>.
        self.assertEqual(sorted({e["id"] for e in planned}), ["ui.fixture.open_the_folder", "ui.fixture.upload_finished"])
        self.assertEqual(self.run_migrate("check"), 0)
        self.assertEqual(self.run_migrate("apply"), 0)
        source = self.source.read_text()
        self.assertIn("a->setText(putgd::strings::ui::fixture::upload_finished());", source)
        self.assertIn("b->setText(putgd::strings::ui::fixture::upload_finished());", source)
        self.assertIn("a->setToolTip(putgd::strings::ui::fixture::open_the_folder());", source)
        self.assertIn('"Upload finished in the log"', source)
        self.assertIn('#include "ui/Fixture.h"\n#include "putgd/strings/ui.h"\n', source)
        catalog = generate.load(self.root / "src/strings/en")
        self.assertEqual(sorted(e.text for e in catalog), ["Open the folder", "Upload finished"])
        self.assertEqual(self.entries(), [])
        dump = json.loads((self.root / "tools/strings/text-dump/ui.json").read_text())
        self.assertEqual(dump["ids"], {"ui.fixture.open_the_folder": "Open the folder",
                                       "ui.fixture.upload_finished": "Upload finished"})
        self.assertEqual(len(dump["sources"]), 3)

    def test_ids_are_stable_across_runs(self):
        self.run_migrate("plan")
        first = self.entries()
        self.inventory.unlink()
        self.run_migrate("plan")
        self.assertEqual(self.entries(), first)

    def test_stops_when_an_occurrence_could_name_another_literal(self):
        self.run_migrate("plan")
        moved = FIXTURE.replace("void Fixture::show", 'static const char* banner = "Upload finished";\nvoid Fixture::show')
        self.source.write_text(moved, encoding="utf-8")
        self.assertEqual(self.run_migrate("check"), 1)
        self.assertEqual(self.run_migrate("apply"), 1)
        self.assertEqual(self.source.read_text(), moved)
        self.assertEqual((self.root / "src/strings/en/ui.toml").read_text(), "")

    def test_apply_puts_the_include_at_file_level(self):
        # Not inside extern "C", not inside #if/#else, not after Qt's .moc include.
        self.source.write_text('#include "ui/Fixture.h"\nextern "C" {\n#include <x11.h>\n}\n#if HAVE_X\n#include "x.h"\n'
                               '#else\n#include "y.h"\n#endif\n#include <QLabel>\n\n'
                               'void Fixture::show(QLabel* a) {\n    a->setText(QStringLiteral("Upload finished"));\n}\n'
                               '#include "Fixture.moc"\n', encoding="utf-8")
        self.assertEqual(self.run_migrate("plan"), 0)
        self.assertEqual(self.run_migrate("apply"), 0)
        lines = self.source.read_text().splitlines()
        self.assertEqual(lines[lines.index("#include <QLabel>") + 1], '#include "putgd/strings/ui.h"')
        self.assertEqual(lines[-1], '#include "Fixture.moc"')
        # A header with an include guard: inside the guard, after its last file-level include.
        header = self.root / "src/ui/Fixture.h"
        header.write_text('#ifndef FIXTURE_H\n#define FIXTURE_H\n#include <QString>\n#ifdef Q_OS_LINUX\n#include <unistd.h>\n#endif\n'
                          'inline QString title() { return QStringLiteral("Open the folder"); }\n#endif\n', encoding="utf-8")
        self.inventory.unlink()
        self.assertEqual(self.run_migrate("plan", "src/ui/Fixture.h"), 0)
        self.assertEqual(self.run_migrate("apply"), 0)
        lines = header.read_text().splitlines()
        self.assertEqual(lines[3], '#include "putgd/strings/ui.h"')

    def test_ids_never_end_in_an_entry_field(self):
        self.source.write_text('void Fixture::show(QLabel* a, QLabel* b) {\n    a->setText(QStringLiteral("Text"));\n'
                               '    b->setText(QStringLiteral("Other"));\n}\n', encoding="utf-8")
        self.assertEqual(self.run_migrate("plan"), 0)
        ids = sorted(e["id"] for e in self.entries())
        self.assertEqual(ids, ["ui.fixture.other_label", "ui.fixture.text_label"])
        self.assertEqual(self.run_migrate("apply"), 0)
        self.assertEqual(sorted(e.id for e in generate.load(self.root / "src/strings/en")), ids)
        # A file named after a field gets a topic that isn't one.
        self.assertEqual(migrate._topic("src/ui/Text.cpp"), "f_text")

    def test_rebase_keeps_ids_and_plans_new_literals(self):
        self.run_migrate("plan")
        before = {(e["text"], e["occurrence"]): e["id"] for e in self.entries()}
        self.source.write_text(FIXTURE.replace("}\n", '    b->setToolTip(tr("Copy the link"));\n}\n'), encoding="utf-8")
        self.assertEqual(self.run_migrate("rebase"), 0)
        after = {(e["text"], e["occurrence"]): e["id"] for e in self.entries()}
        self.assertEqual({k: after[k] for k in before}, before)
        self.assertIn(("Copy the link", 1), after)

    def plan_sites(self):
        self.source.write_text(SITES, encoding="utf-8")
        self.assertEqual(self.run_migrate("plan", "src/ui/Fixture.cpp"), 0)
        return {(e["text"], e["occurrence"]): e for e in self.entries()}

    def test_plan_names_placeholders_and_refuses_what_needs_a_person(self):
        planned = self.plan_sites()
        saved = planned["Couldn't save %1: %2.", 1]
        self.assertEqual(saved["english"], "Couldn't save %{path}: %{reason}.")
        self.assertEqual([(p["name"], p["expr"], p["qt"]) for p in saved["params"]],
                         [("path", "item.path()", "%1"), ("reason", "m_reason", "%2")])
        sent = planned["%2 of %1 sent", 1]
        # .arg() fills the lowest number first: %1 is total, %2 the size.
        self.assertEqual(sent["english"], "%{size} of %{total} sent")
        self.assertEqual([(p["name"], p["type"]) for p in sent["params"]], [("total", "int"), ("size", "int")])
        for text in ("Couldn't save %1: %2.", "%2 of %1 sent", "Resume recording", "Pause recording",
                     "Couldn't save the picture.", "%1 copied to clipboard"):
            self.assertNotIn("refuse", planned[text, 1], text)
        refused = {text: planned[text, 1]["refuse"] for text in (
            "Uploaded ", "file", "%1 %2 waiting", "Cleared %1 item(s) from History", "Paused recording", "Step %1 of %2")}
        self.assertIn("glued", refused["Uploaded "])
        self.assertIn("glued", refused["file"])
        self.assertIn("plural", refused["%1 %2 waiting"])
        self.assertIn("plural", planned["%1 %2 waiting", 1]["flags"])
        self.assertIn("plural", refused["Cleared %1 item(s) from History"])
        self.assertIn("compared", refused["Paused recording"])
        self.assertIn("field width", refused["Step %1 of %2"])
        self.assertIn("re-cased", planned["Saved to the folder", 1]["refuse"])
        self.assertIn("char string", planned["Saved to the folder", 2]["refuse"])
        self.assertNotIn(("save_failed", 1), planned)

    def test_apply_turns_arg_chains_into_one_call_and_leaves_the_rest(self):
        self.plan_sites()
        self.assertEqual(self.run_migrate("apply"), 0)
        source = self.source.read_text()
        self.assertIn("a->setText(putgd::strings::ui::fixture::couldnt_save_path_reason(item.path(), m_reason));", source)
        self.assertIn("a->setText(putgd::strings::ui::fixture::size_of_total_sent(total, item.size()));", source)
        self.assertIn("paused ? putgd::strings::ui::fixture::resume_recording() : "
                      "putgd::strings::ui::fixture::pause_recording()", source)
        self.assertIn("error = {QStringLiteral(\"save_failed\"), putgd::strings::ui::fixture::couldnt_save_the_picture()};",
                      source)
        for untouched in ('QStringLiteral("Uploaded ") + item.name()', '.arg(n == 1 ? "file" : "files")',
                          'QStringLiteral("Paused recording")', 'static const char* label = "Saved to the folder";'):
            self.assertIn(untouched, source)
        entries = {e.id: e for e in generate.load(self.root / "src/strings/en")}
        self.assertEqual(entries["ui.fixture.size_of_total_sent"].text, "%{size} of %{total} sent")
        self.assertEqual(entries["ui.fixture.size_of_total_sent"].params, {"total": "int", "size": "int"})
        left = self.entries()
        self.assertTrue(left and all(e.get("refuse") for e in left))

    def test_check_identical_proves_the_english_or_lists_it(self):
        subprocess.run(["git", "init", "-q", str(self.root)], check=True)
        self.source.write_text(SITES, encoding="utf-8")
        git = ["git", "-C", str(self.root), "-c", "user.name=t", "-c", "user.email=t@example.invalid"]
        subprocess.run(git + ["add", "-A"], check=True)
        subprocess.run(git + ["commit", "-q", "-m", "baseline"], check=True)
        self.run_migrate("plan", "src/ui/Fixture.cpp")
        self.run_migrate("apply")
        report = check_identical.check(self.root, "HEAD", self.root / "src/strings/en")
        self.assertEqual((report["differs"], report["missing"], report["unsourced"]), ([], [], []))
        self.assertGreaterEqual(report["identical"], 6)
        toml = self.root / "src/strings/en/ui.toml"
        toml.write_text(toml.read_text().replace('"%{size} of %{total} sent"', '"%{size} of %{total} sent."')
                        + '\n[ui.fixture.hand]\ntext = "Uploaded %{name}"\nparams = {name = "string"}\ncontext = "c"\n')
        report = check_identical.check(self.root, "HEAD", self.root / "src/strings/en")
        self.assertEqual([d["id"] for d in report["differs"]], ["ui.fixture.size_of_total_sent"])
        self.assertEqual([d["id"] for d in report["unsourced"]], ["ui.fixture.hand"])
        (self.root / "tools/strings/justified").mkdir()
        (self.root / "tools/strings/justified/ui.tsv").write_text("ui.fixture.hand\tglued sentence made whole\n")
        report = check_identical.check(self.root, "HEAD", self.root / "src/strings/en")
        self.assertEqual(report["unsourced"], [])
        self.assertEqual([j["id"] for j in report["justified"]], ["ui.fixture.hand"])

    def test_check_identical_reads_the_non_qt_consumers_baselines(self):
        # JS, shell and Python sources are read as scan.py reads them: a JS template's ${...} is "${}".
        subprocess.run(["git", "init", "-q", str(self.root)], check=True)
        extension = self.root / "integrations/gnome/extension.js"
        extension.parent.mkdir(parents=True)
        extension.write_text("const a = `Capturing in ${n} · Click to cancel`;\nconst b = 'Capture countdown';\n")
        git = ["git", "-C", str(self.root), "-c", "user.name=t", "-c", "user.email=t@example.invalid"]
        subprocess.run(git + ["add", "-A"], check=True)
        subprocess.run(git + ["commit", "-q", "-m", "baseline"], check=True)
        catalog = self.root / "src/strings/en"
        catalog.mkdir(parents=True, exist_ok=True)
        (catalog / "gnome.toml").write_text(
            '[gnome.countdown.label]\ntext = "Capturing in %{remaining} · Click to cancel"\nparams = {remaining = "int"}\n'
            'used_by = ["gnome"]\ncontext = "c"\n\n[gnome.countdown.name]\ntext = "Capture countdown"\nused_by = ["gnome"]\ncontext = "c"\n')
        dump = self.root / "tools/strings/text-dump/gnome.json"
        dump.parent.mkdir(parents=True, exist_ok=True)
        rel = "integrations/gnome/extension.js"
        dump.write_text(json.dumps({"version": 1, "ids": {}, "sources": [
            {"file": rel, "text": "Capturing in ${} · Click to cancel", "occurrence": 1, "id": "gnome.countdown.label", "qt": {"remaining": "${}"}},
            {"file": rel, "text": "Capture countdown", "occurrence": 1, "id": "gnome.countdown.name"}]}))
        report = check_identical.check(self.root, "HEAD", catalog)
        self.assertEqual((report["identical"], report["differs"], report["missing"], report["unsourced"]), (2, [], [], []))


def png(width, height, pixels, filters=0):
    # A truecolour PNG, every row written with one filter type, as encoders vary.
    raw, previous = b"", bytes(width * 3)
    for y in range(height):
        row = bytes(c for x in range(width) for c in pixels(x, y))
        if filters == 1:
            encoded = bytes((row[i] - (row[i - 3] if i >= 3 else 0)) & 0xFF for i in range(len(row)))
        elif filters == 2:
            encoded = bytes((row[i] - previous[i]) & 0xFF for i in range(len(row)))
        else:
            encoded = row
        raw += bytes([filters]) + encoded
        previous = row

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    return (compare_renders.PNG_SIGNATURE + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


class CompareRenders(unittest.TestCase):
    def test_lists_each_differing_image_and_string(self):
        with tempfile.TemporaryDirectory() as tmp:
            base, new = Path(tmp) / "base/dark", Path(tmp) / "new/dark"
            base.mkdir(parents=True)
            new.mkdir(parents=True)
            plain = lambda x, y: (x * 10, y * 10, 7)
            (base / "same.png").write_bytes(png(4, 3, plain))
            (new / "same.png").write_bytes(png(4, 3, plain, filters=2))  # other bytes, same pixels
            (base / "moved.png").write_bytes(png(4, 3, plain))
            (new / "moved.png").write_bytes(png(4, 3, lambda x, y: (0, 0, 0) if (x, y) in ((1, 1), (3, 2)) else plain(x, y),
                                                filters=1))
            (base / "gone.png").write_bytes(png(1, 1, plain))
            # A file in another run's temporary folder is the same text.
            (base / "same.text.json").write_text(json.dumps({"widgets": [
                {"path": "QLabel[0]", "text": "Upload", "toolTip": "/tmp/putgd-ui-catalog-eVayFs/copy.png"}]}))
            (new / "same.text.json").write_text(json.dumps({"widgets": [
                {"path": "QLabel[0]", "text": "Upload.", "toolTip": "/tmp/pgb.lAhI1r/putgd-ui-catalog-bYQGCo/copy.png"}]}))
            report = compare_renders.compare(Path(tmp) / "base", Path(tmp) / "new")
            self.assertEqual(report["images"], [{"image": "dark/moved.png", "pixels": 2, "size": "4x3 at 1,1-3,2"}])
            self.assertEqual(report["onlyBaseline"], ["dark/gone.png"])
            self.assertEqual([(t["scene"], t["before"], t["after"]) for t in report["texts"]],
                             [("dark/same", "Upload", "Upload.")])
            self.assertEqual(compare_renders.main([str(Path(tmp) / "base"), str(Path(tmp) / "base")]), 0)
            self.assertEqual(compare_renders.main([str(Path(tmp) / "base"), str(Path(tmp) / "new")]), 1)


class Worklists(unittest.TestCase):
    def test_reanchors_the_map_and_the_council_by_file_and_text(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "src/ui").mkdir(parents=True)
            (root / "src/ui/TrayMenu.cpp").write_text(
                'void f(QLabel* a, bool n) {\n\n    a->setText("Upload finished");\n'
                '    a->setText(QStringLiteral("%1 %2 left").arg(n).arg(n == 1 ? "file" : "files"));\n'
                '    if (phase == "now uploading") return;\n    a->setText("Written since the map");\n}\n')
            old = [{"file": "src/ui/TrayMenu.cpp", "line": 2, "text": "Upload finished", "category": "user", "concat": False,
                    "plural": False, "reason": "prose"},
                   {"file": "src/ui/TrayMenu.cpp", "line": 3, "text": "%1 %2 left", "category": "user", "concat": True,
                    "plural": True, "reason": "council: sol"},
                   {"file": "src/ui/TrayMenu.cpp", "line": 4, "text": "now uploading", "category": "user", "concat": False,
                    "plural": False, "reason": "prose"},
                   {"file": "src/ui/TrayMenu.cpp", "line": 9, "text": "Reworded since", "category": "user", "concat": False,
                    "plural": False, "reason": "prose"}]
            findings = [{"member": "opus", "round": "r2", "section": "selfparse", "file": "src/ui/TrayMenu.cpp",
                         "lines": [4], "texts": ["now uploading"], "category": "selfparse", "note": "compares the phase"},
                        {"member": "sol", "round": "r1", "section": "falsepos", "file": "src/ui/TrayMenu.cpp",
                         "lines": [5], "texts": ["Written since the map"], "category": "dev", "note": "a test label"}]
            areas = build_worklists.build(root, old, findings)
            rows = {r["text"]: r for r in areas["tray"]["rows"]}
            self.assertEqual(rows["Upload finished"]["line"], 3)
            self.assertEqual(rows["%1 %2 left"]["flags"], ["council", "glued", "plural"])
            self.assertIn("selfparse", rows["now uploading"]["flags"])
            self.assertEqual([r["text"] for r in areas["tray"]["excluded"]], ["Written since the map"])
            self.assertEqual([r["text"] for r in areas["tray"]["unanchored"]], ["Reworded since"])


if __name__ == "__main__":
    unittest.main()
