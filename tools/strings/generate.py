#!/usr/bin/env python3
"""Generate put.gd's string outputs from the catalog, src/strings/en/.

The catalog is the one source of interface text: one TOML file per area,
src/strings/en/<area>.toml, read in name order as one catalog. Every id in a file
starts with that file's area, so an id is unique across files and its header is
known from the file list alone. --catalog also takes a single TOML file, which the
tests use for fixtures. docs/design/voice.md sets how each string reads.

Each entry is a table keyed `area.topic.name` (lower case, digits and single
underscores) with:
  text                 the English, or
  one + other + count  the English singular and plural, picked by the int or number param
                       `count` names
  params               {name = "string|int|number|size|path|code"}; written %{name} in the text.
                       int prints plain digits ("1234"); number prints the user's locale's
                       digits and grouping, QLocale().toString ("1,234"), for counts a window
                       shows (C++ only)
  context              who reads it and where; required
  translate = false    a brand, a code snippet or an identity read outside put.gd (Hyprland
                       bind descriptions, the recording bar's window title, XDG tokens):
                       never translated, never read from en.cat
  used_by              the consumers that get it: cpp (the default), gnome, shell, c, mcp

A literal {name} without % is refused: put it in a `code` param, since users already
see {filename} tokens in naming templates.

This script validates the catalog, then writes, byte for byte the same on every run:

  --headers DIR     putgd/strings/<area>.h: one typed accessor per C++ entry, holding
                    its constexpr English and its slot in en.cat; every area
                    file gets its header, even one with no C++ entries yet
  --catalog-cpp F   the slot bases of each area and the build fingerprint, compiled
                    into putgd_strings so a lookup can tell its own build's en.cat
  --cat F           en.cat, the catalog the runtime maps (format below)
  --js F            strings.js for the GNOME extension
  --sh F            strings.sh for shell consumers (POSIX sh)
  --c-header F      putgd-strings.h for the file-manager plugins
  --python F        strings.py for the MCP helper

A file whose bytes are unchanged is not rewritten, so the build recompiles only
what includes a changed area. --list-areas prints the C++ areas for CMake, and
--check F compares a committed output (the MCP helper's strings.py) with what
the catalog generates now.

en.cat, little-endian:
  0   8   magic "PUTGDSTR"
  8   4   format version (1)
  12  4   slot count N; a plural takes two slots, one then other
  16  32  fingerprint: SHA-256 of the C++ entries' ids, forms, params and English
  48  4   blob size B
  52  4   reserved, 0
  56  4(N+1) offsets into the blob; offsets[0] = 0, never decreasing, offsets[N] = B
  ..  B   the slots' UTF-8 text, back to back
  ..  32  SHA-256 of every byte before it
"""
import argparse
import hashlib
import json
import re
import struct
import sys
import tomllib
from pathlib import Path

FORMAT_VERSION = 1
MAGIC = b"PUTGDSTR"
HEADER = struct.Struct("<8sII32sII")
FIELDS = {"text", "one", "other", "count", "params", "context", "translate", "used_by"}
PARAM_TYPES = {"string", "int", "number", "size", "path", "code"}
COUNT_TYPES = ("int", "number")
CONSUMERS = ("cpp", "gnome", "shell", "c", "mcp")
SEGMENT = re.compile(r"[a-z][a-z0-9]*(?:_[a-z0-9]+)*")
NAME = re.compile(r"[a-z][a-z0-9]*(?:_[a-z0-9]+)*")
PLACEHOLDER = re.compile(r"%\{([^}]*)\}")
BARE_BRACE = re.compile(r"(?<!%)\{[A-Za-z_][A-Za-z0-9_]*\}")
QT_PLACEHOLDER = re.compile(r"%(?:L?\d+|n)\b")
# Words a segment or parameter can't be: they name C++ namespaces, functions and arguments.
CPP_RESERVED = frozenset("""alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t
char16_t char32_t class compl concept const consteval constexpr constinit const_cast continue co_await co_return
co_yield decltype default delete do double dynamic_cast else enum explicit export extern false float for friend goto
if inline int long mutable namespace new noexcept not not_eq nullptr operator or or_eq private protected public
register reinterpret_cast requires return short signed sizeof static static_assert static_cast struct switch
template this thread_local throw true try typedef typeid typename union unsigned using virtual void volatile
wchar_t while xor xor_eq detail emit signals slots foreach forever
stdin stdout stderr errno assert major minor linux unix offsetof setjmp""".split())
# Shell: one function, putgd_str; JS and Python look ids up in a table, so no reserved words.


class CatalogError(Exception):
    pass


class Entry:
    def __init__(self, ident, table):
        self.id = ident
        self.segments = ident.split(".")
        self.area = self.segments[0]
        self.text = table.get("text")
        self.one = table.get("one")
        self.other = table.get("other")
        self.count = table.get("count")
        params, used_by = table.get("params", {}), table.get("used_by", ["cpp"])
        self.params = params if isinstance(params, dict) else {}
        self.params_table = isinstance(params, dict)
        self.context = table.get("context", "")
        self.translate = table.get("translate", True)
        self.used_by = tuple(used_by) if isinstance(used_by, list) else ()

    @property
    def plural(self):
        return self.text is None

    @property
    def forms(self):
        """(form name, English) in slot order."""
        return [("one", self.one), ("other", self.other)] if self.plural else [("text", self.text)]

    def uses(self, consumer):
        return consumer in self.used_by


def _flatten(table, prefix, out, errors):
    """(id, table) for every entry: a table holding any entry field is an entry."""
    for key, value in table.items():
        ident = f"{prefix}.{key}" if prefix else key
        if not isinstance(value, dict):
            errors.append(f"{ident}: not an entry (a table with text, or one and other)")
        elif not FIELDS & value.keys():
            _flatten(value, ident, out, errors)
        else:
            for extra in sorted(value.keys() - FIELDS):
                if isinstance(value[extra], dict):
                    errors.append(f"{ident}: an entry can't also be the prefix of another id ({ident}.{extra})")
                else:
                    errors.append(f"{ident}: unknown field {extra}")
            out.append((ident, {k: v for k, v in value.items() if k in FIELDS}))


def _placeholders(ident, form, text, errors):
    names = []
    for match in PLACEHOLDER.finditer(text):
        if not NAME.fullmatch(match.group(1)):
            errors.append(f"{ident}: bad placeholder %{{{match.group(1)}}} in {form}")
        names.append(match.group(1))
    rest = PLACEHOLDER.sub("", text)
    if "%{" in rest:
        errors.append(f"{ident}: unterminated %{{ in {form}")
    bare = BARE_BRACE.search(text)
    if bare:
        errors.append(f"{ident}: {bare.group(0)} in {form} has no %: write %{{name}}, or pass a literal token as a code param")
    qt = QT_PLACEHOLDER.search(text)
    if qt:
        errors.append(f"{ident}: Qt placeholder {qt.group(0)} in {form}: write %{{name}}")
    return names


def _check(entry, errors):
    ident = entry.id
    if not all(SEGMENT.fullmatch(s) for s in entry.segments) or len(entry.segments) < 3:
        errors.append(f"{ident}: ids are area.topic.name: three or more lower-case segments of letters, digits and single underscores")
        return
    reserved = [s for s in entry.segments if s in CPP_RESERVED]
    if reserved:
        errors.append(f"{ident}: segment {reserved[0]!r} is a reserved word")
    if not isinstance(entry.context, str) or not entry.context.strip():
        errors.append(f"{ident}: needs a context note")
    if not isinstance(entry.translate, bool):
        errors.append(f"{ident}: translate must be true or false")
    if not entry.used_by or any(c not in CONSUMERS for c in entry.used_by) or len(set(entry.used_by)) != len(entry.used_by):
        errors.append(f"{ident}: used_by must list some of {', '.join(CONSUMERS)}, once each")
    if entry.count is not None and not isinstance(entry.count, str):
        errors.append(f"{ident}: count names a param, as a string")
        return
    if entry.text is not None and (entry.one is not None or entry.other is not None or entry.count is not None):
        errors.append(f"{ident}: has text and plural forms; use one or the other")
        return
    if entry.text is None:
        if entry.translate is False:
            errors.append(f"{ident}: translate = false takes text, not one and other: an identity has one form")
            return
        if entry.one is None or entry.other is None:
            errors.append(f"{ident}: needs text, or one and other together")
            return
        if entry.count is None:
            errors.append(f"{ident}: plural forms need count = \"<param>\"")
            return
        if entry.params.get(entry.count) not in COUNT_TYPES:
            errors.append(f"{ident}: count names {entry.count!r}, which must be a declared int or number param")
    for form, text in entry.forms:
        if not isinstance(text, str) or not text:
            errors.append(f"{ident}: {form} must be a non-empty string")
            return
        if text != text.strip():
            errors.append(f"{ident}: {form} starts or ends with whitespace; build sentences whole, not from pieces")
        if "\0" in text:
            errors.append(f"{ident}: {form} holds a NUL")
    if not entry.params_table or not all(isinstance(kind, str) for kind in entry.params.values()):
        errors.append(f"{ident}: params is a table of name = \"type\"")
        return
    for name, kind in entry.params.items():
        if not NAME.fullmatch(name) or name in CPP_RESERVED or name.startswith("putgd_"):
            errors.append(f"{ident}: bad param name {name!r}")
        if kind not in PARAM_TYPES:
            errors.append(f"{ident}: param {name} has type {kind!r}; use one of {', '.join(sorted(PARAM_TYPES))}")
        if kind == "size" and (entry.uses("shell") or entry.uses("c")):
            errors.append(f"{ident}: size params aren't formatted for shell or C consumers")
        if kind == "number" and entry.used_by != ("cpp",):
            errors.append(f"{ident}: number params are formatted for C++ only; use int")
    used_anywhere = set()
    for form, text in entry.forms:
        names = _placeholders(ident, form, text, errors)
        used_anywhere.update(names)
        undeclared = sorted(set(names) - entry.params.keys())
        if undeclared:
            errors.append(f"{ident}: {form} uses undeclared %{{{undeclared[0]}}}")
        # A count can select grammar alone ("Its parts" / "Their parts"). Other params belong in every form.
        missing = sorted(set(entry.params) - set(names) - ({entry.count} if entry.plural else set()))
        if entry.plural and missing:
            errors.append(f"{ident}: {form} doesn't use %{{{missing[0]}}}")
    unused = sorted(set(entry.params) - used_anywhere)
    if unused and not entry.plural:
        errors.append(f"{ident}: param {unused[0]} is declared but not used")


def _parse(path):
    try:
        return tomllib.loads(Path(path).read_text(encoding="utf-8"))
    except tomllib.TOMLDecodeError as error:
        # tomllib refuses a table defined twice, which is how a duplicate id shows up.
        raise CatalogError(f"{path}: {error} (a duplicate id is a table defined twice)") from None


def area_files(path):
    """(area, file) for each area file of a catalog directory, in name order."""
    return [(file.stem, file) for file in sorted(Path(path).glob("*.toml"))]


def areas(path):
    """The catalog's areas: its file names for a directory, else the areas its C++ entries use."""
    if Path(path).is_dir():
        return [area for area, _ in area_files(path)]
    return sorted({e.area for e in cpp_entries(load(path))})


def load(path):
    """Every entry of the catalog at path, a directory of area files or one TOML file."""
    path = Path(path)
    raw, errors = [], []
    if path.is_dir():
        files = area_files(path)
        if not files:
            raise CatalogError(f"{path}: no area files (<area>.toml)")
        for area, file in files:
            if not SEGMENT.fullmatch(area) or area in CPP_RESERVED:
                errors.append(f"{file.name}: an area file is named <area>.toml, the area a lower-case segment")
                continue
            found = []
            _flatten(_parse(file), "", found, errors)
            for ident, table in found:
                if ident.split(".")[0] != area:
                    errors.append(f"{file.name}: {ident}: ids in {file.name} start with {area}.")
                    continue
                raw.append((ident, table, file.name))
    else:
        found = []
        _flatten(_parse(path), "", found, errors)
        raw = [(ident, table, path.name) for ident, table in found]
    entries, seen = [], {}
    for ident, table, where in raw:
        if ident in seen:
            errors.append(f"{ident}: duplicate id ({seen[ident]} and {where})")
            continue
        seen[ident] = where
        entry = Entry(ident, table)
        _check(entry, errors)
        entries.append(entry)
    macros = {}
    for entry in entries:
        if entry.uses("c"):
            macro = c_macro(entry)
            if macro in macros:
                errors.append(f"{entry.id}: its C macro {macro} is also {macros[macro]}'s")
            macros[macro] = entry.id
    if errors:
        raise CatalogError("\n".join(f"{path}: {e}" for e in errors))
    return sorted(entries, key=lambda e: e.segments)


def c_macro(entry):
    return "PUTGD_STR_" + entry.id.replace(".", "_").upper()


# ---------------------------------------------------------------- the C++ layout

def cpp_entries(entries):
    return [e for e in entries if e.uses("cpp")]


def layout(entries, names=()):
    """Areas in order, each with its translatable entries' local slots. translate=false
    entries have no slot: they never come from en.cat. names adds areas with no C++
    entries, which still get a header."""
    areas = {name: [] for name in names}
    for entry in cpp_entries(entries):
        areas.setdefault(entry.area, [])
    slots, base, bases = [], 0, {}
    for area in sorted(areas):
        bases[area] = base
        for entry in cpp_entries(entries):
            if entry.area != area or not entry.translate:
                continue
            areas[area].append((entry, base - bases[area] + 0))
            for form, text in entry.forms:
                slots.append((entry, form, text))
                base += 1
    return areas, bases, slots


def fingerprint(slots):
    digest = hashlib.sha256(b"putgd-strings-1\n")
    for entry, form, text in slots:
        params = ",".join(f"{k}:{v}" for k, v in sorted(entry.params.items()))
        digest.update(b"\0".join(x.encode() for x in (entry.id, form, params, text)) + b"\n")
    return digest.digest()


def build_cat(slots):
    blob = b"".join(text.encode() for _, _, text in slots)
    offsets, at = [], 0
    for _, _, text in slots:
        offsets.append(at)
        at += len(text.encode())
    offsets.append(at)
    body = HEADER.pack(MAGIC, FORMAT_VERSION, len(slots), fingerprint(slots), len(blob), 0)
    body += struct.pack(f"<{len(offsets)}I", *offsets) + blob
    return body + hashlib.sha256(body).digest()


def c_string(text):
    """A C/C++ narrow literal of the UTF-8 bytes, independent of the compiler's charset."""
    out = []
    for byte in text.encode():
        ch = chr(byte)
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif 0x20 <= byte < 0x7f:
            out.append(ch)
        else:
            out.append(f"\\{byte:03o}")
    return '"' + "".join(out) + '"'


def _comment(text):
    return " ".join(text.split()).replace("*/", "* /")


CPP_TYPES = {"string": "const QString&", "path": "const QString&", "code": "const QString&",
             "int": "qint64", "number": "qint64", "size": "qint64"}
CPP_VALUE = {"string": "{0}", "path": "{0}", "code": "{0}",
             "int": "::putgd::strings::detail::number({0})",
             "number": "::putgd::strings::detail::localNumber({0})", "size": "::putgd::strings::detail::size({0})"}


def _accessor(entry, local):
    name = entry.segments[-1]
    signature = ", ".join(f"{CPP_TYPES[k]} {n}" for n, k in entry.params.items())
    lines = [f"// {entry.id}: {_comment(entry.context)}"]
    lines.append(f"inline QString {name}({signature}) {{")
    for form, text in entry.forms:
        lines.append(f"    static constexpr char putgd_{form}[] = {c_string(text)};")
    if entry.params:
        args = ", ".join(f'{{"{n}", {CPP_VALUE[k].format(n)}}}' for n, k in entry.params.items())
        lines.append(f"    const ::putgd::strings::detail::Arg putgd_args[] = {{{args}}};")
    slot = f"::putgd::strings::detail::base_{entry.area} + {local}"
    text = lambda form: f"{{putgd_{form}, sizeof putgd_{form} - 1}}"
    argv = "putgd_args, std::size(putgd_args)" if entry.params else "nullptr, 0"
    if not entry.translate:
        lines.append(f"    return ::putgd::strings::detail::fixed({text('text')}, {argv});")
    elif entry.plural:
        lines.append(f"    return ::putgd::strings::detail::plural({slot}, {text('one')}, {text('other')}, {entry.count}, {argv});")
    else:
        lines.append(f"    return ::putgd::strings::detail::lookup({slot}, {text('text')}, {argv});")
    lines.append("}")
    return lines


def area_header(area, entries, local_slots):
    out = ["// Generated by tools/strings/generate.py from src/strings/en/. Do not edit.",
           "#pragma once", '#include "core/Strings.h"', "#include <iterator>", "",
           f"namespace putgd::strings::detail {{ extern const quint32 base_{area}; }}", ""]
    slots = {e.id: local for e, local in local_slots}
    open_path = []
    for entry in (e for e in cpp_entries(entries) if e.area == area):
        path = entry.segments[:-1]
        common = 0
        while common < min(len(path), len(open_path)) and path[common] == open_path[common]:
            common += 1
        for _ in range(len(open_path) - common):
            out.append("}")
        if len(open_path) > common:
            out.append("")
        for depth in range(common, len(path)):
            out.append(f"namespace {'putgd::strings::' if depth == 0 else ''}{path[depth]} {{")
        open_path = path
        out.extend(_accessor(entry, slots.get(entry.id, 0)))
    out.extend("}" for _ in open_path)
    return "\n".join(out) + "\n"


def catalog_cpp(entries, bases, slots):
    digest = fingerprint(slots)
    out = ["// Generated by tools/strings/generate.py from src/strings/en/. Do not edit.",
           '#include "core/Strings.h"', "", "namespace putgd::strings::detail {",
           f"extern const quint32 slotCount = {len(slots)};",
           "extern const unsigned char expectedFingerprint[32] = {" + ", ".join(f"0x{b:02x}" for b in digest) + "};"]
    for area, base in sorted(bases.items()):
        out.append(f"extern const quint32 base_{area} = {base};")
    out.append("}")
    return "\n".join(out) + "\n"


# ---------------------------------------------------------------- other consumers

def _subset(entries, consumer):
    return [e for e in entries if e.uses(consumer)]


def _table(entries):
    table = {}
    for entry in entries:
        value = {"params": entry.params} if entry.params else {}
        if entry.plural:
            value.update(one=entry.one, other=entry.other, count=entry.count)
        else:
            value["text"] = entry.text
        table[entry.id] = value
    return table


def js_module(entries):
    table = json.dumps(_table(_subset(entries, "gnome")), ensure_ascii=False, indent=4, sort_keys=True)
    return f"""// Generated by tools/strings/generate.py from src/strings/en/. Do not edit.
// put.gd's English for the GNOME Shell extension: str('area.topic.name', {{param: value}}).

const STRINGS = {table};

// put.gd's 1024-based size labels, as ByteSize::fileSummary writes them.
function size(bytes) {{
    if (bytes <= 0)
        return str('core.byte_size.zero_kb');
    if (bytes <= 102)
        return str('core.byte_size.under_tenth_kb');
    const mib = 1024 * 1024, gib = 1024 * mib;
    // Halves round up, as Qt's QString::number does.
    if (bytes < mib) {{
        if (bytes < 10 * 1024) {{
            const tenths = Math.floor((bytes * 10 + 512) / 1024);
            return str('core.byte_size.kb', {{amount: `${{Math.floor(tenths / 10)}}.${{tenths % 10}}`}});
        }}
        return str('core.byte_size.kb', {{amount: Math.floor((bytes + 512) / 1024)}});
    }}
    const unit = bytes >= gib ? gib : mib;
    let whole = Math.floor(bytes / unit);
    let hundredths = Math.floor(((bytes % unit) * 100 + Math.floor(unit / 2)) / unit);
    if (hundredths === 100) {{
        whole += 1;
        hundredths = 0;
    }}
    let fraction = hundredths ? `.${{String(hundredths).padStart(2, '0')}}`.replace(/0+$/, '') : '';
    return str(bytes >= gib ? 'core.byte_size.gb' : 'core.byte_size.mb', {{amount: `${{whole}}${{fraction}}`}});
}}

// The English for id, with each %{{name}} filled once from params; a value is never scanned again.
export function str(id, params = {{}}) {{
    if (!Object.hasOwn(STRINGS, id))
        return id;
    const entry = STRINGS[id];
    const types = entry.params ?? {{}};
    const template = entry.text ?? (Object.hasOwn(params, entry.count) && Number(params[entry.count]) === 1 ? entry.one : entry.other);
    return template.replace(/%\\{{([a-z0-9_]+)\\}}/g, (match, name) => {{
        if (!Object.hasOwn(types, name) || !Object.hasOwn(params, name))
            return match;
        return types[name] === 'size' ? size(Number(params[name])) : String(params[name]);
    }});
}}
"""


def _sh_quote(text):
    return "'" + text.replace("'", "'\\''") + "'"


def sh_module(entries):
    cases = []
    for entry in _subset(entries, "shell"):
        if entry.plural:
            cases.append(f"    {entry.id}) _putgd_str_count={entry.count}\n"
                         f"        _putgd_str_one={_sh_quote(entry.one)}\n"
                         f"        _putgd_str_t={_sh_quote(entry.other)} ;;")
        else:
            cases.append(f"    {entry.id}) _putgd_str_t={_sh_quote(entry.text)} ;;")
    return """# Generated by tools/strings/generate.py from src/strings/en/. Do not edit.
# put.gd's English for shell consumers (POSIX sh). Source it, then:
#   putgd_str area.topic.name [name=value ...]
# prints the English with each %{name} filled once; a value is never scanned again.

putgd_str() {
    _putgd_str_id=$1
    shift
    _putgd_str_count= _putgd_str_one= _putgd_str_t=
    case $_putgd_str_id in
""" + "\n".join(cases) + """
    *) printf '%s' "$_putgd_str_id"; return 0 ;;
    esac
    if [ -n "$_putgd_str_count" ]; then
        for _putgd_str_arg in "$@"; do
            if [ "${_putgd_str_arg%%=*}" = "$_putgd_str_count" ] && [ "${_putgd_str_arg#*=}" = 1 ]; then
                _putgd_str_t=$_putgd_str_one
            fi
        done
    fi
    _putgd_str_out=
    while :; do
        case $_putgd_str_t in
        *'%{'*'}'*) ;;
        *) break ;;
        esac
        _putgd_str_out=$_putgd_str_out${_putgd_str_t%%'%{'*}
        _putgd_str_t=${_putgd_str_t#*'%{'}
        _putgd_str_name=${_putgd_str_t%%'}'*}
        _putgd_str_t=${_putgd_str_t#*'}'}
        _putgd_str_value="%{$_putgd_str_name}"
        for _putgd_str_arg in "$@"; do
            if [ "${_putgd_str_arg%%=*}" = "$_putgd_str_name" ]; then
                _putgd_str_value=${_putgd_str_arg#*=}
            fi
        done
        _putgd_str_out=$_putgd_str_out$_putgd_str_value
    done
    printf '%s' "$_putgd_str_out$_putgd_str_t"
}
"""


def c_header(entries):
    out = ["/* Generated by tools/strings/generate.py from src/strings/en/. Do not edit.",
           " * put.gd's English for the file-manager plugins. A string with params is a template:",
           " * fill it with putgd_str_format(). */",
           "#ifndef PUTGD_STRINGS_H", "#define PUTGD_STRINGS_H", "#include <stddef.h>", "#include <string.h>", ""]
    for entry in _subset(entries, "c"):
        macro = c_macro(entry)
        out.append(f"/* {entry.id}: {_comment(entry.context)} */")
        if entry.plural:
            out.append(f"#define {macro}_ONE {c_string(entry.one)}")
            out.append(f"#define {macro}_OTHER {c_string(entry.other)}")
        else:
            out.append(f"#define {macro} {c_string(entry.text)}")
    out.append("""
/* Writes template into out (size bytes, always NUL-terminated) with each %{name} replaced
 * once by the value of the same index in names/values; a value is never scanned again.
 * Returns 0, or -1 when the result didn't fit and was cut. */
static inline int putgd_str_format(char *out, size_t size, const char *template_text,
                                   const char *const *names, const char *const *values, size_t count)
{
    size_t used = 0;
    int cut = 0;
    const char *p = template_text;
    if (!size)
        return -1;
    while (*p) {
        const char *value = NULL;
        size_t length = 1;
        if (p[0] == '%' && p[1] == '{') {
            const char *end = strchr(p + 2, '}');
            if (end) {
                size_t i;
                for (i = 0; i < count; ++i) {
                    if (strlen(names[i]) == (size_t)(end - p - 2) && !strncmp(names[i], p + 2, (size_t)(end - p - 2))) {
                        value = values[i];
                        length = (size_t)(end - p) + 1;
                        break;
                    }
                }
            }
        }
        {
            const char *from = value ? value : p;
            size_t n = value ? strlen(value) : 1;
            if (used + n >= size) {
                n = size - 1 - used;
                cut = 1;
            }
            memcpy(out + used, from, n);
            used += n;
        }
        if (cut)
            break;
        p += length;
    }
    out[used] = '\\0';
    return cut ? -1 : 0;
}

#endif""")
    return "\n".join(out) + "\n"


def py_module(entries):
    table = json.dumps(_table(_subset(entries, "mcp")), ensure_ascii=False, indent=4, sort_keys=True)
    return f'''# Generated by tools/strings/generate.py from src/strings/en/. Do not edit.
# put.gd's English for the MCP helper: text('area.topic.name', param=value). The helper runs
# from source, so this copy is committed. Use the generator's --check option to verify it.
import re

STRINGS = {table}

_PLACEHOLDER = re.compile(r"%\\{{([a-z0-9_]+)\\}}")


def size(value: int) -> str:
    """put.gd's 1024-based size label, as ByteSize::fileSummary writes it."""
    if value <= 0:
        return text("core.byte_size.zero_kb")
    if value <= 102:
        return text("core.byte_size.under_tenth_kb")
    mib, gib = 1024 * 1024, 1024 * 1024 * 1024
    if value < mib:
        # Halves round up, as Qt's QString::number does.
        if value < 10 * 1024:
            tenths = (value * 10 + 512) // 1024
            return text("core.byte_size.kb", amount=f"{{tenths // 10}}.{{tenths % 10}}")
        return text("core.byte_size.kb", amount=(value + 512) // 1024)
    unit = gib if value >= gib else mib
    whole, hundredths = value // unit, ((value % unit) * 100 + unit // 2) // unit
    if hundredths == 100:
        whole, hundredths = whole + 1, 0
    fraction = f".{{hundredths:02d}}".rstrip("0") if hundredths else ""
    return text("core.byte_size.gb" if value >= gib else "core.byte_size.mb", amount=f"{{whole}}{{fraction}}")


def text(ident: str, **params) -> str:
    """The English for ident with each %{{name}} filled once; a value is never scanned again."""
    entry = STRINGS.get(ident)
    if entry is None:
        return ident
    types = entry.get("params", {{}})
    template = entry.get("text") or (entry["one"] if params.get(entry["count"]) == 1 else entry["other"])

    def fill(match):
        name = match.group(1)
        if name not in types or name not in params:
            return match.group(0)
        return size(int(params[name])) if types[name] == "size" else str(params[name])
    return _PLACEHOLDER.sub(fill, template)
'''


# ---------------------------------------------------------------- driver

def write(path, data):
    path = Path(path)
    data = data.encode() if isinstance(data, str) else data
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_bytes(data)
    temporary.replace(path)


def outputs(entries, names=()):
    """Every output's bytes, keyed by option, with headers keyed by area; names are the
    catalog's areas, each of which gets a header."""
    areas, bases, slots = layout(entries, names)
    return {
        "headers": {area: area_header(area, entries, local) for area, local in areas.items()},
        "catalog_cpp": catalog_cpp(entries, bases, slots),
        "cat": build_cat(slots),
        "js": js_module(entries),
        "sh": sh_module(entries),
        "c_header": c_header(entries),
        "python": py_module(entries),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--catalog", required=True, type=Path, help="src/strings/en, or one TOML file")
    parser.add_argument("--list-areas", action="store_true", help="print the areas, one per line, and stop")
    parser.add_argument("--headers", type=Path)
    for option in ("catalog-cpp", "cat", "js", "sh", "c-header", "python"):
        parser.add_argument("--" + option, type=Path)
    parser.add_argument("--check", type=Path, metavar="FILE",
                        help="fail unless FILE (the committed MCP strings.py) is what the catalog generates")
    args = parser.parse_args(argv)
    try:
        entries = load(args.catalog)
    except CatalogError as error:
        print(error, file=sys.stderr)
        return 1
    names = areas(args.catalog)
    if args.list_areas:
        print("\n".join(names))
        return 0
    result = outputs(entries, names)
    if args.check:
        if not args.check.is_file() or args.check.read_text(encoding="utf-8") != result["python"]:
            print(f"{args.check} is out of date: run tools/strings/generate.py --catalog {args.catalog} "
                  f"--python {args.check}", file=sys.stderr)
            return 1
    if args.headers:
        for area, text in result["headers"].items():
            write(args.headers / "putgd" / "strings" / f"{area}.h", text)
    for option in ("catalog_cpp", "cat", "js", "sh", "c_header", "python"):
        target = getattr(args, option)
        if target:
            write(target, result[option])
    return 0


if __name__ == "__main__":
    sys.exit(main())
