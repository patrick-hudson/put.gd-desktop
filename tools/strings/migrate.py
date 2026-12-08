#!/usr/bin/env python3
"""Move prose literals into the string catalog, by file + text + occurrence.

The inventory (tools/strings/inventory.json) names every literal to move:

  {"version": 1, "entries": [
    {"id": "tray.update.title", "file": "src/ui/TrayController.cpp",
     "text": "Update available", "occurrence": 1, "count": 1, "category": "user"}]}

occurrence counts the literals in that file whose text is exactly this one, from 1, in
source order, and count is how many there were when it was planned. A literal is always
found by file, text and occurrence; when the file now holds a different number of that
text, occurrence could name another literal, so the run stops before a file is written,
as it does for anything else that doesn't resolve to exactly one literal.

  --plan     scan the tree and write an inventory of its prose literals, keeping the ids
             of entries already planned
  --apply    rewrite each planned C++ literal as its accessor, include the area header, add
             the entry to the catalog and drop it from the inventory; text with Qt
             placeholders (%1) is refused, since its params need a person
  --rebase   on a branch: add the prose literals the inventory doesn't have yet, and list
             entries whose literal is gone
  --check    every entry resolves to one literal and has a valid, unique id

This is the skeleton the migration builds on; only C++ files are rewritten so far.
"""
import argparse
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate  # noqa: E402
import scan  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
INVENTORY_VERSION = 1
CPP = (".cpp", ".h", ".hpp", ".c")
# A literal's whole expression: the literal, or a wrapper call holding only it.
WRAPPED = re.compile(r"(?:\b(?:QStringLiteral|QLatin1String|QLatin1StringView|QString|tr|QObject::tr)\s*\(\s*)$")


class MigrationError(Exception):
    pass


def load_inventory(path):
    if not path.is_file():
        return []
    data = json.loads(path.read_text(encoding="utf-8"))
    if data.get("version") != INVENTORY_VERSION:
        raise MigrationError(f"{path}: inventory version {data.get('version')!r}, expected {INVENTORY_VERSION}")
    return data["entries"]


def save_inventory(path, entries):
    entries = sorted(entries, key=lambda e: (e["file"], e["text"], e["occurrence"]))
    path.write_text(json.dumps({"version": INVENTORY_VERSION, "entries": entries}, indent=1, ensure_ascii=False) + "\n",
                    encoding="utf-8")


def literals(root, rel):
    """(literal, start, end) for every literal of a file, with occurrence numbers."""
    src = (root / rel).read_text(encoding="utf-8")
    seen, out = Counter(), []
    if rel.endswith(CPP):
        for off, line, text, raw, end, call, logged in scan.lex_cpp(src):
            seen[text] += 1
            out.append({"text": text, "occurrence": seen[text], "start": off, "end": end, "line": line})
    return src, out


def resolve(root, entries):
    """Each entry's literal span, by file. Raises on any entry that doesn't name exactly one."""
    problems, spans = [], defaultdict(list)
    by_file = defaultdict(list)
    for entry in entries:
        by_file[entry["file"]].append(entry)
    for rel, planned in sorted(by_file.items()):
        if not (root / rel).is_file():
            problems.append(f"{rel}: file is gone ({len(planned)} entries)")
            continue
        if not rel.endswith(CPP):
            problems.append(f"{rel}: only C++ files are rewritten so far")
            continue
        src, found = literals(root, rel)
        index = {(f["text"], f["occurrence"]): f for f in found}
        counts = Counter(f["text"] for f in found)
        for entry in planned:
            match = index.get((entry["text"], entry["occurrence"]))
            if counts[entry["text"]] != entry.get("count", counts[entry["text"]]):
                problems.append(f"{rel}: {entry['id']}: planned with {entry['count']} literals {entry['text']!r}, the file "
                                f"has {counts[entry['text']]}, so occurrence {entry['occurrence']} is ambiguous: run --rebase")
                continue
            if match is None:
                problems.append(f"{rel}: {entry['id']}: occurrence {entry['occurrence']} of {entry['text']!r} not found "
                                f"(the file has {counts[entry['text']]})")
                continue
            spans[rel].append((entry, match))
        # Two entries on one literal would rewrite it twice.
        doubled = [k for k, v in Counter((e["text"], e["occurrence"]) for e in planned).items() if v > 1]
        for text, occurrence in doubled:
            problems.append(f"{rel}: occurrence {occurrence} of {text!r} is planned twice")
    if problems:
        raise MigrationError("\n".join(problems))
    return spans


def check(root, entries):
    problems = []
    ids = Counter(e["id"] for e in entries)
    for entry in entries:
        missing = {"id", "file", "text", "occurrence", "category"} - entry.keys()
        if missing:
            problems.append(f"{entry}: missing {', '.join(sorted(missing))}")
            continue
        segments = entry["id"].split(".")
        if len(segments) < 3 or not all(generate.SEGMENT.fullmatch(s) and s not in generate.CPP_RESERVED for s in segments):
            problems.append(f"{entry['id']}: not a valid id")
        if ids[entry["id"]] > 1:
            problems.append(f"{entry['id']}: used by {ids[entry['id']]} entries")
    try:
        resolve(root, entries)
    except MigrationError as error:
        problems.extend(str(error).splitlines())
    if problems:
        raise MigrationError("\n".join(problems))


# ---------------------------------------------------------------- planning

def _slug(text, limit=4):
    words = re.findall(r"[a-z0-9]+", text.lower().replace("'", ""))
    words = [w for w in words if w not in generate.CPP_RESERVED] or ["text"]
    slug = "_".join(words[:limit])
    return slug if slug[0].isalpha() else "n" + slug


def _topic(rel):
    stem = re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", Path(rel).stem).lower()
    stem = re.sub(r"[^a-z0-9]+", "_", stem).strip("_") or "file"
    return stem if stem[0].isalpha() and stem not in generate.CPP_RESERVED else "f_" + stem


def suggest_id(rel, text, taken):
    base = f"{scan.catalog_area(rel)}.{_topic(rel)}.{_slug(text)}"
    ident, n = base, 2
    while ident in taken:
        ident, n = f"{base}_{n}", n + 1
    taken.add(ident)
    return ident


def plan(root, existing, bases):
    """The inventory for the tree's prose literals, keeping planned ids."""
    known = {(e["file"], e["text"], e["occurrence"]): e for e in existing}
    taken = {e["id"] for e in existing}
    entries, gone = [], []
    found = set()
    for rel, _ in scan.files(root, bases):
        if not rel.endswith(CPP):
            continue
        src, lits = literals(root, rel)
        counts = Counter(lit["text"] for lit in lits)
        classified = {(r.line, r.text): r for r in scan.scan_source(rel, src)}
        for lit in lits:
            row = classified.get((lit["line"], lit["text"]))
            if row is None or not row.prose:
                continue
            key = (rel, lit["text"], lit["occurrence"])
            found.add(key)
            entry = dict(known.get(key) or {"id": suggest_id(rel, lit["text"], taken), "file": rel, "text": lit["text"],
                                             "occurrence": lit["occurrence"], "category": row.category})
            entry["count"] = counts[lit["text"]]
            entries.append(entry)
    gone = [e for k, e in known.items() if k not in found]
    return entries, gone


# ---------------------------------------------------------------- applying

def _toml_string(text):
    return json.dumps(text, ensure_ascii=False)


def apply(root, entries, catalog):
    spans = resolve(root, entries)
    refused = [e for e in entries if re.search(r"%(?:L?\d|n)", e["text"])]
    if refused:
        raise MigrationError("\n".join(f"{e['file']}: {e['id']}: {e['text']!r} has Qt placeholders; rewrite it by hand"
                                       for e in refused))
    defined = {e.id for e in generate.load(catalog)} if catalog.exists() else set()
    additions = []
    for rel, planned in sorted(spans.items()):
        path = root / rel
        src = path.read_text(encoding="utf-8")
        areas = set()
        for entry, lit in sorted(planned, key=lambda p: p[1]["start"], reverse=True):
            start, end = lit["start"], lit["end"]
            wrapper = WRAPPED.search(src, max(0, start - 64), start)
            if wrapper and src[end:].lstrip().startswith(")"):
                start = wrapper.start()
                end = end + src[end:].index(")") + 1
            accessor = "putgd::strings::" + "::".join(entry["id"].split(".")) + "()"
            src = src[:start] + accessor + src[end:]
            areas.add(entry["id"].split(".")[0])
            if entry["id"] not in defined:
                defined.add(entry["id"])
                additions.append(entry)
        includes = [f'#include "putgd/strings/{area}.h"' for area in sorted(areas) if f'"putgd/strings/{area}.h"' not in src]
        if includes:
            last = None
            for last in re.finditer(r"^#include .*$", src, re.M):
                pass
            at = last.end() + 1 if last else 0
            src = src[:at] + "\n".join(includes) + "\n" + src[at:]
        path.write_text(src, encoding="utf-8")
    if additions:
        for entry in sorted(additions, key=lambda e: e["id"]):
            target = catalog / (entry["id"].split(".")[0] + ".toml") if catalog.is_dir() else catalog
            with target.open("a", encoding="utf-8") as stream:
                stream.write(f"\n[{entry['id']}]\ntext = {_toml_string(entry['text'])}\n"
                             f"context = {_toml_string('Moved from ' + entry['file'] + ' (' + entry['category'] + ').')}\n")
        generate.load(catalog)
    return len(additions)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = parser.add_mutually_exclusive_group(required=True)
    for name in ("plan", "apply", "rebase", "check"):
        mode.add_argument("--" + name, action="store_true")
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--inventory", type=Path, help="default: <root>/tools/strings/inventory.json")
    parser.add_argument("--catalog", type=Path, help="default: <root>/src/strings/en")
    parser.add_argument("--base", action="append", help="folders to scan (default: the shipped ones)")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    inventory = args.inventory or root / "tools/strings/inventory.json"
    catalog = args.catalog or root / "src/strings/en"
    bases = tuple(args.base or scan.SCANNED)
    try:
        existing = load_inventory(inventory)
        if args.plan or args.rebase:
            entries, gone = plan(root, existing, bases)
            if args.rebase:
                added = len(entries) - (len(existing) - len(gone))
                print(f"{added} new literals planned")
            for entry in gone:
                print(f"gone: {entry['file']}: {entry['id']} {entry['text']!r}", file=sys.stderr)
            save_inventory(inventory, entries)
            print(f"{len(entries)} entries in {inventory}")
        elif args.apply:
            check(root, existing)
            added = apply(root, existing, catalog)
            save_inventory(inventory, [])
            print(f"rewrote {len(existing)} literals, {added} new catalog entries")
        else:
            check(root, existing)
            print(f"{len(existing)} entries resolve")
    except (MigrationError, generate.CatalogError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
