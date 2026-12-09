#!/usr/bin/env python3
"""Prove the migrated catalog's English is byte-identical to the literals it replaced.

tools/strings/migrate.py --apply records each rewrite in tools/strings/text-dump/<area>.json:
the source literal (file, text, occurrence) and the id it became, with the Qt
placeholder each %{name} replaced (for the JS, shell and Python consumers, the text that stood
there: "${}" for a JS template's ${...}). This reads every recorded literal from the baseline
commit's source, rebuilds the Qt form of the catalog's current English for its id and
compares the two byte for byte. It lists

  differs     a rewritten literal whose catalog English is no longer its baseline text
  missing     a recorded literal the baseline commit doesn't have (wrong baseline, or
              the dump was edited by hand)
  unsourced   a catalog id no recorded literal maps to: a hand rewrite (a glued
              sentence made whole, a plural), or text added on purpose

and exits 1 while any of them isn't justified. A source with "wrap": "<id>" is a literal that is now the
wrapping entry with this entry as its %{topic} (a window title, core.window.title around its topic), and is
compared as that whole. A hand rewrite is justified one by one in
tools/strings/justified/<area>.tsv, as id<TAB>why its English differs or has no single
baseline literal.

  check_identical.py --baseline COMMIT [--json REPORT]

COMMIT is any commit that holds the recorded literals: the migration's base (ac785af31), or the
nightly a rebased branch sits on, once the dumps record what that nightly changed.
"""
import argparse
import json
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate  # noqa: E402
import scan  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
PLACEHOLDER = re.compile(r"%\{([a-z0-9_]+)\}")


def baseline_literals(root, revision, rel, cache):
    if rel not in cache:
        result = subprocess.run(["git", "-C", str(root), "show", f"{revision}:{rel}"], capture_output=True)
        if result.returncode:
            cache[rel] = None
        else:
            seen, found = Counter(), {}
            source = result.stdout.decode("utf-8", errors="replace")
            # C++ through its own lexer; the non-Qt consumers (JS, shell, Python) as scan.py reads them.
            if rel.endswith((".cpp", ".h", ".hpp", ".c")):
                literals = [(line, text) for _, line, text, *_ in scan.lex_cpp(source)]
            else:
                literals = [(r.line, r.text) for r in scan.scan_source(rel, source)]
            for line, text in literals:
                seen[text] += 1
                found[(text, seen[text])] = line
            cache[rel] = (found, seen)
    return cache[rel]


def justified(root):
    out = {}
    for path in sorted((root / "tools/strings/justified").glob("*.tsv")):
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if not line.strip() or line.startswith("#"):
                continue
            fields = line.split("\t")
            if len(fields) != 2 or not fields[1].strip():
                raise SystemExit(f"{path}:{number}: want id<TAB>why")
            out[fields[0]] = fields[1]
    return out


def qt_form(text, qt):
    """The catalog text with each %{name} back in its Qt %N form, or None when a name has none."""
    missing = [name for name in PLACEHOLDER.findall(text) if name not in qt]
    if missing:
        return None
    return PLACEHOLDER.sub(lambda m: qt[m.group(1)], text)


def check(root, revision, catalog):
    entries = {e.id: e for e in generate.load(catalog)}
    report = {"identical": 0, "differs": [], "missing": [], "unsourced": [], "justified": []}
    cache, sourced = {}, set()
    for dump_path in sorted((root / "tools/strings/text-dump").glob("*.json")):
        dump = json.loads(dump_path.read_text(encoding="utf-8"))
        for source in dump.get("sources", []):
            ident = source["id"]
            sourced.add(ident)
            where = f"{source['file']} occurrence {source['occurrence']} of {source['text']!r}"
            base = baseline_literals(root, revision, source["file"], cache)
            if base is None or (source["text"], source["occurrence"]) not in base[0]:
                report["missing"].append({"id": ident, "source": where})
                continue
            entry = entries.get(ident)
            if entry is None:
                report["differs"].append({"id": ident, "source": where, "baseline": source["text"], "catalog": None})
                continue
            if entry.plural:
                report["differs"].append({"id": ident, "source": where, "baseline": source["text"],
                                          "catalog": {"one": entry.one, "other": entry.other}})
                continue
            text = entry.text
            if source.get("wrap"):
                # A window title: the literal is the wrapping entry (core.window.title) around this topic entry.
                wrap = entries.get(source["wrap"])
                text = wrap.text.replace("%{topic}", text) if wrap and not wrap.plural and "%{topic}" in wrap.text else None
            rebuilt = qt_form(text, source.get("qt", {})) if text is not None else None
            if rebuilt is None or rebuilt.encode() != source["text"].encode():
                report["differs"].append({"id": ident, "source": where, "baseline": source["text"], "catalog": entry.text})
            else:
                report["identical"] += 1
    for ident in sorted(set(entries) - sourced):
        report["unsourced"].append({"id": ident, "catalog": entries[ident].text or entries[ident].other})
    reasons = justified(root)
    for kind in ("differs", "missing", "unsourced"):
        kept = []
        for item in report[kind]:
            if item["id"] in reasons:
                report["justified"].append(dict(item, kind=kind, why=reasons[item["id"]]))
            else:
                kept.append(item)
        report[kind] = kept
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--baseline", required=True, help="the commit the literals were planned at")
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--catalog", type=Path, help="default: <root>/src/strings/en")
    parser.add_argument("--json", type=Path, help="also write the report as JSON")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    try:
        report = check(root, args.baseline, args.catalog or root / "src/strings/en")
    except generate.CatalogError as error:
        print(error, file=sys.stderr)
        return 1
    if args.json:
        args.json.write_text(json.dumps(report, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
    for item in report["differs"]:
        print(f"differs\t{item['id']}\t{item['source']}\tcatalog: {item['catalog']!r}")
    for item in report["missing"]:
        print(f"missing\t{item['id']}\t{item['source']}")
    for item in report["unsourced"]:
        print(f"unsourced\t{item['id']}\t{item['catalog']!r}")
    print(f"{report['identical']} identical, {len(report['differs'])} differ, {len(report['missing'])} missing at "
          f"{args.baseline}, {len(report['unsourced'])} unsourced, {len(report['justified'])} justified", file=sys.stderr)
    return 1 if report["differs"] or report["missing"] or report["unsourced"] else 0


if __name__ == "__main__":
    sys.exit(main())
