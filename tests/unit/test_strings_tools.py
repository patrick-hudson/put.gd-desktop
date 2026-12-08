#!/usr/bin/env python3
"""The string catalog's tools: tools/strings/generate.py and tools/strings/migrate.py.

A catalog the generator lets through with a hole in it (an undeclared placeholder, a
missing plural form, two entries one C macro) shows people broken text or fails a
consumer's build far from the cause; outputs that differ between runs rebuild the whole
tree and make en.cat's fingerprint useless. The non-Qt consumers must fill a placeholder
once, as the C++ lookup does. migrate.py rewrites source files by file + text +
occurrence, so it must stop, not guess, when an occurrence could name another literal.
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

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/strings"))
import generate  # noqa: E402
import migrate  # noqa: E402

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
            '[a.b.c]\none = "%{n} one"\nother = "%{n}"\ncount = "n"\nparams = {n = "string"}\n' + ok: "declared int param",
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

    def run_migrate(self, mode):
        return migrate.main(["--" + mode, "--root", str(self.root), "--base", "src"])

    def entries(self):
        return json.loads(self.inventory.read_text())["entries"]

    def test_plans_and_rewrites_each_occurrence(self):
        self.assertEqual(self.run_migrate("plan"), 0)
        planned = self.entries()
        self.assertEqual(sorted((e["text"], e["occurrence"], e["count"]) for e in planned),
                         [("Open the folder", 1, 1), ("Upload finished", 1, 2), ("Upload finished", 2, 2)])
        self.assertEqual(len({e["id"] for e in planned}), 3)
        self.assertEqual(self.run_migrate("check"), 0)
        self.assertEqual(self.run_migrate("apply"), 0)
        ids = {(e["text"], e["occurrence"]): "putgd::strings::" + e["id"].replace(".", "::") + "()" for e in planned}
        source = self.source.read_text()
        self.assertIn(f'a->setText({ids["Upload finished", 1]});', source)
        self.assertIn(f'b->setText({ids["Upload finished", 2]});', source)
        self.assertIn(f'a->setToolTip({ids["Open the folder", 1]});', source)
        self.assertIn('"Upload finished in the log"', source)
        self.assertIn('#include "ui/Fixture.h"\n#include "putgd/strings/ui.h"\n', source)
        catalog = generate.load(self.root / "src/strings/en")
        self.assertEqual(sorted(e.text for e in catalog), ["Open the folder", "Upload finished", "Upload finished"])
        self.assertEqual(self.entries(), [])

    def test_stops_when_an_occurrence_could_name_another_literal(self):
        self.run_migrate("plan")
        moved = FIXTURE.replace("void Fixture::show", 'static const char* banner = "Upload finished";\nvoid Fixture::show')
        self.source.write_text(moved, encoding="utf-8")
        self.assertEqual(self.run_migrate("check"), 1)
        self.assertEqual(self.run_migrate("apply"), 1)
        self.assertEqual(self.source.read_text(), moved)
        self.assertEqual((self.root / "src/strings/en/ui.toml").read_text(), "")

    def test_rebase_keeps_ids_and_plans_new_literals(self):
        self.run_migrate("plan")
        before = {(e["text"], e["occurrence"]): e["id"] for e in self.entries()}
        self.source.write_text(FIXTURE.replace("}\n", '    b->setToolTip(tr("Copy the link"));\n}\n'), encoding="utf-8")
        self.assertEqual(self.run_migrate("rebase"), 0)
        after = {(e["text"], e["occurrence"]): e["id"] for e in self.entries()}
        self.assertEqual({k: after[k] for k in before}, before)
        self.assertIn(("Copy the link", 1), after)

    def test_refuses_text_with_qt_placeholders(self):
        self.source.write_text(FIXTURE.replace('"Open the folder"', '"Open %1 in the folder"'), encoding="utf-8")
        self.run_migrate("plan")
        self.assertEqual(self.run_migrate("apply"), 1)
        self.assertIn('"Open %1 in the folder"', self.source.read_text())


if __name__ == "__main__":
    unittest.main()
