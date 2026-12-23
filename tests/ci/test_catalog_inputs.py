"""Focused checks for missed C++ literals and inherited GNOME properties."""
from pathlib import Path
import shutil
import subprocess
import sys
import tomllib
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/strings"))
import generate
import scan


class CatalogInputs(unittest.TestCase):
    def test_short_words_and_units(self):
        source = '''{ "Open", "Go", "%1 s", "%L1h", "%ns", "%ds", "%{count}h" };
                    labels["Retry"]; spin.setSuffix(" B"); tr("%n s"); QString::number(n) + " h";
                    QString::number(n) + QStringLiteral(" s");'''
        self.assertEqual([row.text for row in scan.scan_source("src/core/Example.cpp", source) if row.prose],
                         ["Open", "Go", "%1 s", "%L1h", "%ns", "%ds", "%{count}h",
                          "Retry", " B", "%n s", " h", " s"])

    def test_log_call_does_not_hide_neighboring_text(self):
        source = '''putgd::logging::info(logApp(), "Started logging"), label.setText("Start here");
                    qCWarning(logApp).noquote() << "Message to log", label.setText("Try again");
                    auto text = logging::isOpen() ? "Write to log" : "Open log";'''
        rows = scan.scan_source("src/ui/Example.cpp", source)
        self.assertEqual([row.text for row in rows if row.category == "log"],
                         ["Started logging", "Message to log"])
        self.assertEqual([row.text for row in rows if row.prose], ["Start here", "Try again", "Write to log", "Open log"])

    def test_stream_scope_and_namespaced_logging(self):
        source = '''if (early) qCInfo(logApp).noquote() << (n ? "Early, continue" : "Late failure");
                    else qWarning() << QString::number(n, 16) << "Bad number", label.setText("Try later");
                    record::debugLog("scroll result ");'''
        rows = scan.scan_source("src/record/Example.cpp", source)
        self.assertEqual([r.text for r in rows if r.category == "log"],
                         ["Early, continue", "Late failure", "Bad number", "scroll result "])
        self.assertEqual([r.text for r in rows if r.prose], ["Try later"])

    def test_units_preserve_prose_and_identifiers(self):
        source = '''label.setText("Waited %1 s before retry"); Error{"timeout", "Timed out after %1 s."};
                    spin.setSuffix(" B"); auto ids = {"#1c1c1b", "0x", "89504e470d0a1a0a", "%3C", "%0A",
                    "^[0-9a-f]{64}$", "putgd-%1Z-%2-%3.jsonl"};'''
        rows = scan.scan_source("src/core/Example.cpp", source)
        self.assertEqual([(r.text, r.category) for r in rows if r.prose],
                         [("Waited %1 s before retry", "user"), ("Timed out after %1 s.", "message"), (" B", "user")])

    @unittest.skipUnless(shutil.which("node"), "Node.js runs the generated GNOME lookup")
    def test_lookup_uses_only_own_properties(self):
        module = generate.js_module([])
        subprocess.run(["node", "--input-type=module"], check=True, input=module + """
            import assert from 'node:assert/strict';
            for (const id of ['constructor', '__proto__', 'toString'])
                assert.equal(str(id), id);
            STRINGS.sample = {count: 'n', one: 'One', other: 'Many %{name}', params: {name: 'string'}};
            assert.equal(str('sample', Object.create({name: 'inherited', n: 1})), 'Many %{name}');
            assert.equal(str('sample', {name: 'given', n: 2}), 'Many given');
            assert.equal(str('sample', {n: 1}), 'One');
        """, text=True)

    def test_hidden_pointer_message_fits_budgie_notification(self):
        catalog = Path(__file__).resolve().parents[2] / "src/strings/en/platform.toml"
        data = tomllib.loads(catalog.read_text(encoding="utf-8"))
        text = data["platform"]["cursor_output_probe"]["the_pointer_may_be_hidden"]["text"]
        self.assertTrue(text.startswith("Move the mouse "), text)
        self.assertLessEqual(len(text), 75, text)


if __name__ == "__main__":
    unittest.main()
