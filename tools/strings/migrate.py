#!/usr/bin/env python3
"""Move prose literals into the string catalog, by file + text + occurrence.

A plan (default tools/strings/inventory.json; one per area worker with --inventory)
names every literal to move:

  {"version": 2, "entries": [
    {"id": "tray.tray_controller.copied_to_clipboard", "file": "src/ui/TrayController.cpp",
     "line": 505, "text": "%1 copied to clipboard", "occurrence": 1, "count": 1,
     "category": "user", "english": "%{name} copied to clipboard",
     "params": [{"name": "name", "type": "string", "expr": "item.name()", "qt": "%1"}],
     "flags": [], "refuse": "why it needs a person (absent when --apply may rewrite it)"}]}

occurrence counts the literals in that file whose text is exactly this one, from 1, in
source order, and count is how many there were when it was planned. A literal is always
found by file, text and occurrence; when the file now holds a different number of that
text, occurrence could name another literal, so the run stops before a file is written,
as it does for anything else that doesn't resolve to exactly one literal.

  --plan [PATH ...]  write a proposal for every user, message, cli and agent literal in
                     the C++ files or folders named (default: everything shipped), keeping
                     the ids of entries already planned. Ids are area.<file stem>.<slug>,
                     unique, and the same on every run for the same text. Qt placeholders
                     (%1) become %{name} params named from the .arg() expressions. Glued
                     sentences (+, <<, .arg fragments), plurals, re-cased or self-parsed
                     text and contexts a QString can't go are proposed with "refuse".
                     "plural-candidate" flags a number before a plural noun ("%1 files"):
                     rewritten, but check that the count is never 1. Param types are
                     guessed (int for counts and sizes, else string): fix one in the
                     plan when the build says so.
  --apply            rewrite each planned literal that has no "refuse" as its accessor,
                     putgd::strings::<area>::<topic>::<name>(args...): the literal, any
                     QStringLiteral/tr/QString wrapper and its .arg() chain become one call.
                     Adds the entries to src/strings/en/<area>.toml, the #include, and each
                     rewrite to the text dump. A site that turns out not to be safe is left
                     as it is and listed with the refused ones, which stay in the plan.
  --rebase           on a branch: add the prose literals the plan doesn't have yet, and list
                     entries whose literal is gone
  --check            every entry resolves to one literal and has a valid id

The text dump, tools/strings/text-dump/<area>.json (one per area, so area workers don't
conflict), maps each id to its English and each rewritten source literal to its id;
tools/strings/check_identical.py proves the catalog's English matches the literals at a
baseline commit byte for byte.

Worklists (tools/strings/worklists/<area>.json) override the scanner's category and add
the council's flags: a literal flagged selfparse or glued is refused, one listed under
"excluded" isn't planned.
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
INVENTORY_VERSION = 2
CPP = (".cpp", ".h", ".hpp", ".c")
CATALOG_CATEGORIES = frozenset({"user", "message", "cli", "agent"})
# A literal's whole expression: the literal, or a wrapper call holding only it.
WRAPPED = re.compile(r"(?:\b(?:QString::fromUtf8|QString::fromLatin1|QStringLiteral|QLatin1StringView|QLatin1String"
                     r"|QStringView|QString|QObject::tr|(?:[A-Za-z_]\w*::)?tr)\s*\(\s*)$")
QT_ARG = re.compile(r"%(L?)(\d{1,2})")
# Escapes the scanner decodes; any other backslash in a literal needs a person.
DECODED_ESCAPES = frozenset('nt"\\\'')
# Methods on the text that cut, re-case or test it: sentence surgery or self-parsing.
SURGERY = frozenset("""toUpper toLower toCaseFolded left right mid chopped sliced first last section split trimmed
simplified replace remove startsWith endsWith contains compare indexOf lastIndexOf""".split())
# Calls that add the literal to text built elsewhere.
GLUE_CALLS = frozenset("append prepend insert push_back".split())
# Expression words that are no name: the call or conversion around the value.
NAME_NOISE = frozenset("""QString QStringLiteral number arg toString toLocalFile toHtmlEscaped toUtf8 fromUtf8 constData
data value get c_str static_cast qint64 int qsizetype long size_t const auto this toNativeSeparators QDir QFileInfo
QLocale toDisplayString join trimmed simplified std move first second m d p fromLatin1 str
toInt toLongLong toDouble isEmpty""".split())
INT_NAMES = re.compile(r"(?:\.(?:size|count|length)\(\)|^(?:n|i|count|total|index)$|(?:Count|count|Total|total)$)")


class MigrationError(Exception):
    pass


# ---------------------------------------------------------------- the plan file

def load_inventory(path):
    if not path.is_file():
        return []
    data = json.loads(path.read_text(encoding="utf-8"))
    if data.get("version") != INVENTORY_VERSION:
        raise MigrationError(f"{path}: plan version {data.get('version')!r}, expected {INVENTORY_VERSION}")
    return data["entries"]


def save_inventory(path, entries):
    entries = sorted(entries, key=lambda e: (e["file"], e.get("line", 0), e["text"], e["occurrence"]))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps({"version": INVENTORY_VERSION, "entries": entries}, indent=1, ensure_ascii=False) + "\n",
                    encoding="utf-8")


# ---------------------------------------------------------------- literals and their sites

def literals(root, rel):
    """(source, [literal]) for a file, each literal with its occurrence among equal texts."""
    src = (root / rel).read_text(encoding="utf-8")
    seen, out = Counter(), []
    if rel.endswith(CPP):
        for off, line, text, raw, end, call, logged in scan.lex_cpp(src):
            seen[text] += 1
            out.append({"text": text, "occurrence": seen[text], "start": off, "end": end, "line": line, "raw": raw,
                        "call": call, "logged": logged})
    return src, out


def _skip_space(src, at):
    """The offset of the next character that isn't whitespace or a comment."""
    while at < len(src):
        if src[at].isspace():
            at += 1
        elif src.startswith("//", at):
            at = src.find("\n", at)
            at = len(src) if at < 0 else at
        elif src.startswith("/*", at):
            at = src.find("*/", at + 2)
            at = len(src) if at < 0 else at + 2
        else:
            break
    return at


def _balanced(src, at):
    """For src[at] == '(': (the offset after its ')', the top-level comma-separated arguments)."""
    depth, args, start, i = 0, [], at + 1, at
    while i < len(src):
        c = src[i]
        if c in "\"'":
            j = i + 1
            while j < len(src) and src[j] != c:
                j += 2 if src[j] == "\\" else 1
            i = j + 1
            continue
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
            if depth == 0:
                args.append(src[start:i].strip())
                return i + 1, [a for a in args if a] if args != [""] else []
        elif c == "," and depth == 1:
            args.append(src[start:i].strip())
            start = i + 1
        i += 1
    raise MigrationError("unbalanced parentheses")


def _statement_before(src, start):
    at = max(src.rfind(";", 0, start), src.rfind("}", 0, start), src.rfind("{", 0, start), start - 600) + 1
    return src[at:start]


def _innermost_opener(src, start):
    """(char, offset) of the innermost unclosed ( [ { before start, ignoring literals roughly."""
    depth = {"(": 0, "[": 0, "{": 0}
    pairs = {")": "(", "]": "[", "}": "{"}
    i = start - 1
    stop = max(0, start - 4000)
    while i >= stop:
        c = src[i]
        if c in pairs:
            depth[pairs[c]] += 1
        elif c in depth:
            if depth[c] == 0:
                return c, i
            depth[c] -= 1
        i -= 1
    return "", -1


def analyse(src, lit):
    """How one literal can be rewritten: its expression span, .arg() arguments, flags and
    the reasons it needs a person."""
    refuse, flags = [], []
    start, end = lit["start"], lit["end"]
    text = lit["text"]
    if lit["raw"]:
        refuse.append("raw string literal")
    body = src[start:end]
    if re.search(r"\\(?![" + re.escape("".join(DECODED_ESCAPES)) + r"])", body.replace('\\\\', '')):
        refuse.append("escape sequence the plan can't carry byte for byte")
    # String prefixes (u8"", u"", L"") are part of the literal.
    prefix = re.search(r"(?:u8|u|U|L)$", src[max(0, start - 2):start])
    if prefix and not re.match(r"\w", src[start - len(prefix.group(0)) - 1:start - len(prefix.group(0))] or " "):
        start -= len(prefix.group(0))
        if prefix.group(0) != "u8":
            refuse.append("wide or UTF-16 literal")
    line_start = src.rfind("\n", 0, start) + 1
    if src[line_start:start].lstrip().startswith("#") or re.search(r"\\\n[^\n]*$", src[max(0, start - 400):start]):
        refuse.append("inside a preprocessor macro")
    wrapper = WRAPPED.search(src, max(0, start - 64), start)
    expr_start, expr_end = start, end
    if wrapper:
        after = _skip_space(src, end)
        if after < len(src) and src[after] == ")":
            expr_start, expr_end = wrapper.start(), after + 1
            if re.match(r"QLatin1|QStringView|QString::fromLatin1", wrapper.group(0)):
                flags.append("latin1 wrapper")
        else:
            refuse.append("wrapper call with more arguments (tr comment or plural, fromUtf8 size)")
    # The .arg() chain.
    args, at = [], _skip_space(src, expr_end)
    while True:
        m = re.compile(r"\.\s*arg\s*\(").match(src, at)
        if not m:
            break
        close, call_args = _balanced(src, m.end() - 1)
        args.append(call_args)
        at = expr_end = close
        at = _skip_space(src, at)
    # What follows the expression.
    rest = src[at:at + 40]
    method = re.match(r"\.\s*([A-Za-z_]\w*)\s*\(", rest)
    if method and method.group(1) in SURGERY:
        refuse.append(f"text is cut, re-cased or tested (.{method.group(1)}())")
    if re.match(r"\+(?![+=])|<<|%(?!=)", rest):
        refuse.append("glued: joined to what follows (+, <<, %)")
    if re.match(r"[!=]=(?!=)", rest):
        refuse.append("compared: code reads its own text")
    # What precedes it.
    before = src[max(0, expr_start - 200):expr_start]
    stripped = re.sub(r"\s+", " ", before).rstrip()
    if re.search(r"(?:\+=?|<<|%=?)$", stripped) and not stripped.endswith("++"):
        refuse.append("glued: joined to what comes before (+, +=, <<)")
    if re.search(r"[!=]=$", stripped):
        refuse.append("compared: code reads its own text")
    if lit["call"] == "arg":
        refuse.append("glued: a fragment passed to .arg()")
    if lit["call"] in GLUE_CALLS:
        refuse.append(f"glued: added to other text with {lit['call']}()")
    if lit["call"] in SURGERY:
        refuse.append(f"compared or searched with {lit['call']}()")
    statement = _statement_before(src, expr_start)
    if re.search(r"\bconstexpr\b|\bchar\s*\*|\bchar\s+\w+\s*\[|\b(?:std::string(?:_view)?|QByteArray|QLatin1String(?:View)?)"
                 r"\s+\w+\s*(?:=|\(|\{)", statement):
        refuse.append("a context that needs a constant or a char string (constexpr, const char*, QByteArray)")
    opener, opened = _innermost_opener(src, expr_start)
    if opener == "{" and re.search(r"(?:\]\s*=|\bstatic\b[^;{}]*=)\s*$", src[max(0, opened - 200):opened]):
        refuse.append("a static table entry")
    # Plurals.
    if "%n" in text or re.search(r"\(s\)|\(es\)", text):
        flags.append("plural")
    joined = " ".join(a for call in args for a in call)
    if re.search(r"[!=]=\s*1\b|>\s*1\b|<\s*2\b", joined) or re.search(r"[!=]=\s*1\s*\?\s*$", stripped):
        flags.append("plural")
    if any(re.search(r"\"", a) for call in args for a in call):
        refuse.append("glued: .arg() holds a literal fragment")
    # A number before a plural noun ("%1 files") reads wrong at 1 unless the count never is 1.
    if re.search(r"%\d+ (?:[a-z]+ )?[a-z]+s\b", text) and "plural" not in flags:
        flags.append("plural-candidate")
    # Two values side by side ("%2 %3", "%2%3") are usually words picked elsewhere.
    if re.search(r"%\d+ ?%\d+", text):
        refuse.append("glued: placeholders side by side carry sentence pieces")
    flags = sorted(set(flags))
    if "plural" in flags:
        refuse.append("plural: needs one and other forms")
    return {"start": expr_start, "end": expr_end, "args": args, "flags": flags, "refuse": refuse}


def _snake(name):
    name = re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", name).lower()
    return re.sub(r"[^a-z0-9]+", "_", name).strip("_")


def param_name(expr, taken):
    words = [w for w in re.findall(r"[A-Za-z_]\w*", expr) if w not in NAME_NOISE and not w.startswith("Q")]
    name = _snake(re.sub(r"^(?:m_|_)", "", words[-1])) if words else ""
    if not name or not generate.NAME.fullmatch(name) or name in generate.CPP_RESERVED or name.startswith("putgd_"):
        name = "value"
    candidate, n = name, 2
    while candidate in taken:
        candidate, n = f"{name}_{n}", n + 1
    taken.add(candidate)
    return candidate


def param_type(expr):
    return "int" if INT_NAMES.search(expr.strip()) else "string"


def english(text, args, refuse):
    """The catalog text and params for a source literal and its .arg() calls."""
    found = QT_ARG.findall(text)
    if any(localized for localized, _ in found):
        refuse.append("locale placeholder %L1")
    numbers = sorted({int(n) for _, n in found})
    flat = []
    for call in args:
        if len(call) > 1 and any(re.fullmatch(r"-?\d+|'.'|(?:QChar|QLatin1Char)\s*\(.*\)", a) for a in call[1:]):
            refuse.append(".arg() with a field width or fill character")
        flat.extend(call)
    if numbers and not args:
        refuse.append("placeholders filled somewhere else (no .arg() here)")
    elif len(flat) != len(numbers):
        refuse.append(f"{len(numbers)} placeholders but {len(flat)} .arg() values")
    params, taken, by_number = [], set(), {}
    if not refuse or len(flat) == len(numbers):
        for number, expr in zip(numbers, flat):
            name = param_name(expr, taken)
            by_number[number] = name
            params.append({"name": name, "type": param_type(expr), "expr": expr, "qt": f"%{number}"})
    out = QT_ARG.sub(lambda m: "%{" + by_number[int(m.group(2))] + "}" if int(m.group(2)) in by_number else m.group(0),
                     text)
    if out != out.strip():
        refuse.append("glued: starts or ends with whitespace")
    if generate.BARE_BRACE.search(out):
        refuse.append("a literal {token}: pass it as a code param")
    if "%{" in text:
        refuse.append("already holds %{")
    return out, params


# ---------------------------------------------------------------- planning

def _segment(name, fallback):
    """name as an id segment: never a C++ reserved word or an entry field (text, other, count...), which would
    make its table read as an entry, nor starting with a digit."""
    if not name:
        name = fallback
    if not name[0].isalpha():
        name = "n" + name
    return name + "_label" if name in generate.FIELDS or name in generate.CPP_RESERVED else name


def _slug(text, limit=5):
    words = re.findall(r"[a-z0-9]+", QT_ARG.sub(" ", text).lower().replace("'", ""))
    words = [w for w in words if w not in generate.CPP_RESERVED]
    return _segment("_".join(words[:limit]), "words")


def _topic(rel):
    stem = _snake(Path(rel).name.split(".")[0]) or "file"
    return stem if stem[0].isalpha() and stem not in generate.CPP_RESERVED and stem not in generate.FIELDS else "f_" + stem


_DIRECTIVE = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif|else|endif|include|define|pragma)\b(.*)$")
_EXTERN_C = re.compile(r'^\s*extern\s+"C(?:\+\+)?"\s*\{')


def include_at(src):
    """Where a new #include line goes: after the last #include at file level, never inside an #if/#ifdef
    block, an extern "C" block or after a .moc include (Qt's moc output, which goes last). A header's include
    guard (#ifndef X / #define X first) counts as file level. 0 when there is no such #include."""
    lines = src.splitlines(keepends=True)
    directives = [(i, m.group(1), m.group(2)) for i, line in enumerate(lines) if (m := _DIRECTIVE.match(line))]
    guard = (len(directives) >= 2 and directives[0][1] == "ifndef" and directives[1][1] == "define"
             and directives[0][2].split()[:1] == directives[1][2].split()[:1])
    depth, extern, braces, offset, at = 0, False, 0, 0, None
    for i, line in enumerate(lines):
        match = _DIRECTIVE.match(line)
        if extern:
            braces += line.count("{") - line.count("}")
            extern = braces > 0
        elif match is None and _EXTERN_C.match(line):
            braces = line.count("{") - line.count("}")
            extern = braces > 0
        elif match:
            kind, rest = match.group(1), match.group(2)
            if kind in ("if", "ifdef", "ifndef"):
                depth += 1
            elif kind == "endif":
                depth -= 1
            elif kind == "include" and depth == (1 if guard else 0) and ".moc" not in rest:
                at = offset + len(line)
            elif kind == "pragma" and rest.strip() == "once" and at is None:
                at = offset + len(line)
        offset += len(line)
    return at or 0


def suggest_id(rel, text, params, taken, shared):
    """area.<topic>.<slug>; equal text and params in one file share an id."""
    key = (rel, text, tuple(p["name"] for p in params))
    if key in shared:
        return shared[key]
    base = f"{scan.catalog_area(rel)}.{_topic(rel)}.{_slug(text)}"
    ident, n = base, 2
    while ident in taken:
        ident, n = f"{base}_{n}", n + 1
    taken.add(ident)
    shared[key] = ident
    return ident


def load_worklists(root):
    """{(file, text): row} for listed literals and {(file, text)} the council excluded."""
    rows, excluded = {}, set()
    for path in sorted((root / "tools/strings/worklists").glob("*.json")):
        data = json.loads(path.read_text(encoding="utf-8"))
        for row in data.get("rows", []):
            rows.setdefault((row["file"], row["text"]), row)
        for row in data.get("excluded", []):
            excluded.add((row["file"], row["text"]))
    return rows, excluded


def _paths(root, paths):
    for given in paths:
        path = (root / given)
        if path.is_dir():
            yield from (rel for rel, _ in scan.files(root, (Path(given).as_posix(),)))
        elif path.is_file():
            yield Path(given).as_posix()
        else:
            raise MigrationError(f"{given}: no such file or folder")


def plan(root, existing, paths, catalog_ids=()):
    """The plan for the named files' prose literals, keeping planned ids."""
    known = {(e["file"], e["text"], e["occurrence"]): e for e in existing}
    taken = {e["id"] for e in existing} | set(catalog_ids)
    shared = {(e["file"], e["text"], tuple(p["name"] for p in e.get("params", []))): e["id"] for e in existing}
    worklist, excluded = load_worklists(root)
    entries, found, planned_files = [], set(), set()
    for rel in _paths(root, paths):
        if not rel.endswith(CPP):
            continue
        planned_files.add(rel)
        src, lits = literals(root, rel)
        counts = Counter(lit["text"] for lit in lits)
        classified = {(r.line, r.text): r for r in scan.scan_source(rel, src)}
        for lit in lits:
            row = classified.get((lit["line"], lit["text"]))
            listed = worklist.get((rel, lit["text"]))
            category = listed["category"] if listed else (row.category if row else "ident")
            if lit["logged"] or category not in CATALOG_CATEGORIES or (rel, lit["text"]) in excluded:
                continue
            key = (rel, lit["text"], lit["occurrence"])
            found.add(key)
            if key in known:
                entry = dict(known[key])
            else:
                try:
                    site = analyse(src, lit)
                except MigrationError as error:
                    site = {"args": [], "flags": [], "refuse": [str(error)]}
                refuse = list(site["refuse"])
                text, params = english(lit["text"], site["args"], refuse)
                flags = list(site["flags"])
                for flag in (listed or {}).get("flags", []):
                    if flag not in flags:
                        flags.append(flag)
                if "selfparse" in flags:
                    refuse.append("selfparse: code reads this text; replace that with codes or state first")
                if "glued" in flags and not any(r.startswith("glued") for r in refuse):
                    refuse.append("glued: the council found this sentence built from pieces")
                if rel.endswith(".c"):
                    refuse.append("a C file: use the C header's macros")
                entry = {"id": suggest_id(rel, text, params, taken, shared), "file": rel, "line": lit["line"],
                         "text": lit["text"], "occurrence": lit["occurrence"], "category": category,
                         "english": text, "params": params, "flags": sorted(flags)}
                if refuse:
                    entry["refuse"] = "; ".join(dict.fromkeys(refuse))
            entry["count"] = counts[lit["text"]]
            entry["line"] = lit["line"]
            entries.append(entry)
    gone = [e for k, e in known.items() if k not in found and e["file"] in planned_files]
    return entries, gone, planned_files


def resolve(root, entries):
    """Each entry's literal, by file. Raises on any entry that doesn't name exactly one."""
    problems, spans = [], defaultdict(list)
    by_file = defaultdict(list)
    for entry in entries:
        by_file[entry["file"]].append(entry)
    for rel, planned in sorted(by_file.items()):
        if not (root / rel).is_file():
            problems.append(f"{rel}: file is gone ({len(planned)} entries)")
            continue
        if not rel.endswith(CPP):
            problems.append(f"{rel}: only C and C++ files are planned")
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
        doubled = [k for k, v in Counter((e["text"], e["occurrence"]) for e in planned).items() if v > 1]
        for text, occurrence in doubled:
            problems.append(f"{rel}: occurrence {occurrence} of {text!r} is planned twice")
    if problems:
        raise MigrationError("\n".join(problems))
    return spans


def check(root, entries):
    problems = []
    texts = {}
    for entry in entries:
        missing = {"id", "file", "text", "occurrence", "category"} - entry.keys()
        if missing:
            problems.append(f"{entry}: missing {', '.join(sorted(missing))}")
            continue
        segments = entry["id"].split(".")
        if len(segments) < 3 or not all(generate.SEGMENT.fullmatch(s) and s not in generate.CPP_RESERVED for s in segments):
            problems.append(f"{entry['id']}: not a valid id")
        elif segments[0] not in scan.CATALOG_AREAS:
            problems.append(f"{entry['id']}: {segments[0]} is not a catalog area")
        shape = (entry.get("english", entry["text"]), tuple((p["name"], p["type"]) for p in entry.get("params", [])))
        if texts.setdefault(entry["id"], shape) != shape:
            problems.append(f"{entry['id']}: planned with two different texts or params")
    try:
        resolve(root, entries)
    except MigrationError as error:
        problems.extend(str(error).splitlines())
    if problems:
        raise MigrationError("\n".join(problems))


# ---------------------------------------------------------------- applying

def _toml_string(text):
    return json.dumps(text, ensure_ascii=False)


def accessor(ident, values):
    return "putgd::strings::" + "::".join(ident.split(".")) + "(" + ", ".join(values) + ")"


def catalog_entry(entry):
    params = entry.get("params", [])
    context = f"{entry['category'].capitalize()} text from {entry['file']}."
    lines = [f"[{entry['id']}]", f"text = {_toml_string(entry.get('english', entry['text']))}"]
    if params:
        lines.append("params = {" + ", ".join(f"{p['name']} = {_toml_string(p['type'])}" for p in params) + "}")
    lines.append(f"context = {_toml_string(context)}")
    return "\n".join(lines) + "\n"


def _dump_path(root, area):
    return root / "tools/strings/text-dump" / f"{area}.json"


def load_dump(root, area):
    path = _dump_path(root, area)
    if path.is_file():
        return json.loads(path.read_text(encoding="utf-8"))
    return {"version": 1, "ids": {}, "sources": []}


def save_dump(root, area, dump):
    dump["sources"] = sorted(dump["sources"], key=lambda s: (s["file"], s["text"], s["occurrence"]))
    dump["ids"] = dict(sorted(dump["ids"].items()))
    path = _dump_path(root, area)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(dump, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")


def apply(root, entries, catalog):
    """Rewrite every entry without "refuse"; returns (rewritten, added ids, entries left for a person)."""
    spans = resolve(root, entries)
    existing = {e.id: e for e in generate.load(catalog)} if catalog.exists() else {}
    planned_ids = {}
    left, rewrites, additions = [], defaultdict(list), {}
    for rel, planned in sorted(spans.items()):
        src = (root / rel).read_text(encoding="utf-8")
        for entry, lit in planned:
            if entry.get("refuse"):
                left.append(entry)
                continue
            try:
                site = analyse(src, lit)
            except MigrationError as error:
                site = {"refuse": [str(error)], "args": []}
            refuse = list(site["refuse"])
            values = [a for call in site["args"] for a in call]
            params = entry.get("params", [])
            if len(values) != len(params):
                refuse.append(f"the plan has {len(params)} params, the source {len(values)} .arg() values")
            english_text = entry.get("english", entry["text"])
            shape = (english_text, tuple((p["name"], p["type"]) for p in params))
            if entry["id"] in existing:
                old = existing[entry["id"]]
                if old.plural or (old.text, tuple(old.params.items())) != shape:
                    refuse.append(f"{entry['id']} is already in the catalog with other text or params")
            elif planned_ids.setdefault(entry["id"], shape) != shape:
                refuse.append(f"{entry['id']} is planned twice with different text or params")
            if refuse:
                left.append(dict(entry, refuse="; ".join(dict.fromkeys(refuse))))
                continue
            rewrites[rel].append((entry, site, values))
            if entry["id"] not in existing:
                additions[entry["id"]] = entry
    # Check the additions as a catalog before any file is written.
    if additions:
        trial = "".join(catalog_entry(e) for e in additions.values())
        found, errors = [], []
        try:
            generate._flatten(generate.tomllib.loads(trial), "", found, errors)
            for ident, table in found:
                generate._check(generate.Entry(ident, table), errors)
        except generate.tomllib.TOMLDecodeError as error:
            errors.append(str(error))
        if errors:
            raise MigrationError("the new catalog entries are invalid:\n" + "\n".join(errors))
    dumps = {}
    for rel, items in sorted(rewrites.items()):
        path = root / rel
        src = path.read_text(encoding="utf-8")
        areas = set()
        for entry, site, values in sorted(items, key=lambda item: item[1]["start"], reverse=True):
            src = src[:site["start"]] + accessor(entry["id"], values) + src[site["end"]:]
            area = entry["id"].split(".")[0]
            areas.add(area)
            dump = dumps.setdefault(area, load_dump(root, area))
            dump["ids"][entry["id"]] = entry.get("english", entry["text"])
            dump["sources"].append({"file": rel, "text": entry["text"], "occurrence": entry["occurrence"],
                                    "count": entry.get("count", 1), "id": entry["id"],
                                    "qt": {p["name"]: p["qt"] for p in entry.get("params", []) if "qt" in p}})
        includes = [f'#include "putgd/strings/{area}.h"' for area in sorted(areas) if f'"putgd/strings/{area}.h"' not in src]
        if includes:
            at = include_at(src)
            src = src[:at] + "\n".join(includes) + "\n" + src[at:]
        path.write_text(src, encoding="utf-8")
    for ident, entry in sorted(additions.items()):
        target = catalog / (ident.split(".")[0] + ".toml") if catalog.is_dir() else catalog
        with target.open("a", encoding="utf-8") as stream:
            stream.write("\n" + catalog_entry(entry))
    for area, dump in dumps.items():
        save_dump(root, area, dump)
    if additions:
        generate.load(catalog)
    return sum(len(v) for v in rewrites.values()), len(additions), left


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--plan", nargs="*", metavar="PATH", help="C++ files or folders (default: everything shipped)")
    mode.add_argument("--rebase", nargs="*", metavar="PATH")
    mode.add_argument("--apply", action="store_true")
    mode.add_argument("--check", action="store_true")
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--inventory", type=Path, help="the plan file (default: <root>/tools/strings/inventory.json)")
    parser.add_argument("--catalog", type=Path, help="default: <root>/src/strings/en")
    parser.add_argument("--base", action="append", help="folders to plan (the same as PATH; kept for scripts)")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    inventory = args.inventory or root / "tools/strings/inventory.json"
    catalog = args.catalog or root / "src/strings/en"
    try:
        existing = load_inventory(inventory)
        if args.plan is not None or args.rebase is not None:
            paths = (args.plan if args.plan is not None else args.rebase) or args.base or list(scan.SCANNED)
            catalog_ids = {e.id for e in generate.load(catalog)} if catalog.exists() else set()
            entries, gone, planned_files = plan(root, existing, paths, catalog_ids)
            kept = [e for e in existing if e["file"] not in planned_files]
            if args.rebase is not None:
                before = {(e["file"], e["text"], e["occurrence"]) for e in existing}
                print(f"{sum((e['file'], e['text'], e['occurrence']) not in before for e in entries)} new literals planned")
            for entry in gone:
                print(f"gone: {entry['file']}: {entry['id']} {entry['text']!r}", file=sys.stderr)
            save_inventory(inventory, kept + entries)
            refused = sum(1 for e in entries if e.get("refuse"))
            print(f"{len(entries)} literals planned in {inventory}: {len(entries) - refused} to rewrite, "
                  f"{refused} need a person")
        elif args.apply:
            check(root, existing)
            rewritten, added, left = apply(root, existing, catalog)
            save_inventory(inventory, left)
            print(f"rewrote {rewritten} literals, {added} new catalog entries; {len(left)} left for a person")
            for entry in left:
                print(f"refused: {entry['file']}:{entry.get('line', '?')}: {entry['text']!r}: {entry['refuse']}",
                      file=sys.stderr)
        else:
            check(root, existing)
            print(f"{len(existing)} entries resolve")
    except (MigrationError, generate.CatalogError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
