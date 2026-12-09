#!/usr/bin/env python3
"""Write the migration's per-area work lists, tools/strings/worklists/<area>.json.

The scanner (tools/strings/scan.py) finds every literal at a commit; the phase-1 map
(map_r3.json) carries the categories two reading passes and a three-round council
corrected, and findings.json the council's flags. Both were made at an older commit, so
their rows are re-anchored here by file + text, occurrence by occurrence, to the line
numbers the scanner sees now. Each area's file holds:

  rows       literals to move: file, line, occurrence, text, category (user, message,
             cli, agent, or review where nobody placed the sink), flags and the
             council's notes. Flags: glued (a sentence built from pieces), plural (a
             manual plural), selfparse (code reads, compares or rewrites this text),
             new (not in the map: written since), council (a council member changed it)
  excluded   literals the scanner calls prose but the map or council placed as
             identifiers, log or dev text; migrate.py --plan skips them
  unanchored map rows with a catalog category whose file + text the commit no longer
             has (reworded, moved, or a file kind the scanner doesn't read)

  build_worklists.py --source DIR --map map_r3.json --findings findings.json [--out DIR]

DIR is a checkout (or git archive) of the commit to anchor to.
"""
import argparse
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import scan  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
CATALOG = ("user", "message", "cli", "agent", "review")


def norm(text):
    return re.sub(r"\s+", " ", text.replace('\\"', '"')).strip()


def build(source, map_rows, findings):
    rows = scan.scan(root=source)
    by_key = defaultdict(list)
    for row in rows:
        by_key[(row.file, row.text)].append(row)
    mapped = defaultdict(list)
    for row in map_rows:
        mapped[(row["file"], row["text"])].append(row)
    # Council flags by file and normalized text.
    flagged = defaultdict(lambda: defaultdict(set))
    notes = defaultdict(lambda: defaultdict(list))
    overrides = defaultdict(dict)
    for finding in findings:
        texts = [norm(t).strip(" .") for t in finding.get("texts", []) if norm(t).strip(" .")]
        for text in texts:
            section = finding["section"]
            note = finding.get("note", "").strip(" —")
            if section == "selfparse" or finding.get("category") == "selfparse":
                flagged[finding["file"]][text].add("selfparse")
            elif section == "fragment":
                flagged[finding["file"]][text].add("glued")
                if "plural" in note.lower():
                    flagged[finding["file"]][text].add("plural")
            elif finding.get("category") and section in ("miss", "falsepos"):
                overrides[finding["file"]][text] = finding["category"]
            if note:
                notes[finding["file"]][text].append(f"{finding['member']} {finding['round']}: {note[:240]}")
    areas = defaultdict(lambda: {"rows": [], "excluded": [], "unanchored": []})
    used = set()
    for key, found in by_key.items():
        previous = mapped.get(key, [])
        for occurrence, row in enumerate(found, 1):
            old = previous[occurrence - 1] if occurrence <= len(previous) else (previous[0] if previous else None)
            if previous:
                used.add(key)
            nt = norm(row.text).strip(" .")
            category = old["category"] if old else row.category
            category = overrides[row.file].get(nt, category)
            flags = set(flagged[row.file].get(nt, set()))
            if old:
                if old.get("concat"):
                    flags.add("glued")
                if old.get("plural"):
                    flags.add("plural")
                if old.get("selfparse"):
                    flags.add("selfparse")
                if old.get("reason", "").startswith(("council", "read")):
                    flags.add("council")
            else:
                flags.add("new")
            item = {"file": row.file, "line": row.line, "occurrence": occurrence, "text": row.text,
                    "category": category, "flags": sorted(flags)}
            if row.call:
                item["call"] = row.call
            if notes[row.file].get(nt):
                item["notes"] = notes[row.file][nt]
            area = scan.catalog_area(row.file)
            if category in CATALOG or "selfparse" in flags:
                areas[area]["rows"].append(item)
            elif row.prose:
                item["scanner"] = row.category
                areas[area]["excluded"].append(item)
    for key, old_rows in mapped.items():
        if key in used:
            continue
        for old in old_rows:
            if old["category"] in CATALOG:
                areas[scan.catalog_area(old["file"])]["unanchored"].append(
                    {"file": old["file"], "oldLine": old["line"], "text": old["text"], "category": old["category"],
                     "kind": old.get("kind", "")})
    for data in areas.values():
        for name in ("rows", "excluded", "unanchored"):
            data[name].sort(key=lambda r: (r["file"], r.get("line", r.get("oldLine", 0)), r["text"]))
    return areas


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--map", type=Path, required=True)
    parser.add_argument("--findings", type=Path, required=True)
    parser.add_argument("--commit", default="", help="recorded in each file")
    parser.add_argument("--out", type=Path, default=ROOT / "tools/strings/worklists")
    args = parser.parse_args(argv)
    areas = build(args.source, json.loads(args.map.read_text()), json.loads(args.findings.read_text()))
    args.out.mkdir(parents=True, exist_ok=True)
    print(f"{'area':12} {'rows':>6} {'user':>6} {'message':>7} {'cli':>4} {'agent':>5} {'review':>6} {'glued':>6} "
          f"{'plural':>6} {'selfp':>5} {'excl':>5} {'unanch':>6}")
    for area in scan.CATALOG_AREAS:
        data = areas.get(area, {"rows": [], "excluded": [], "unanchored": []})
        categories = Counter(r["category"] for r in data["rows"])
        flags = Counter(f for r in data["rows"] for f in r["flags"])
        summary = {"rows": len(data["rows"]), "categories": dict(sorted(categories.items())),
                   "flags": dict(sorted(flags.items())), "excluded": len(data["excluded"]),
                   "unanchored": len(data["unanchored"])}
        (args.out / f"{area}.json").write_text(json.dumps({"version": 1, "area": area, "commit": args.commit,
                                                           "summary": summary, **data}, indent=1, ensure_ascii=False)
                                               + "\n", encoding="utf-8")
        print(f"{area:12} {len(data['rows']):6} {categories['user']:6} {categories['message']:7} {categories['cli']:4} "
              f"{categories['agent']:5} {categories['review']:6} {flags['glued']:6} {flags['plural']:6} "
              f"{flags['selfparse']:5} {len(data['excluded']):5} {len(data['unanchored']):6}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
