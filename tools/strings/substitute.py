#!/usr/bin/env python3
"""Fill a standalone shell script's text from the catalog, src/strings/en/.

Some shell scripts are published or written out on their own, so they can't source the
generated strings.sh at run time: packaging/install.sh, which put.gd-site serves as
https://app.put.gd/install straight from this repository. Each is generated from a
template beside it (packaging/install.sh.in) and committed; tests/ci/test_strings.py
checks the committed script is what its template and the catalog make now. Edit the
template, then run:

  python3 tools/strings/substitute.py --catalog src/strings/en packaging/install.sh.in packaging/install.sh

A template is the script with each piece of text replaced by a marker naming a shell
entry (used_by = ["shell"]) of the catalog:

  @'area.topic.name'@                    the English as one single-quoted shell word
  @"area.topic.name name=expr ..."@      the English as one double-quoted shell word, each
                                         %{name} replaced by the shell expression expr
                                         (no spaces, quotes or @), such as $1 or $HOME/x
  @=area.topic.name@                     the English as it is, for a quoted here-document

Lines that start with #@ are the template's own notes; the script leaves them out.
--check FILE fails unless FILE is what the template generates.
"""
import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate  # noqa: E402

MARKER = re.compile(r"""@(?:'(?P<single>[a-z0-9_.]+)'|"(?P<double>[a-z0-9_.]+)(?P<params>(?: [a-z][a-z0-9_]*=[^\s"'@]+)*)"|=(?P<raw>[a-z0-9_.]+))@""")
IDS = re.compile(r"""@['"=]([a-z0-9_.]+)""")


class SubstituteError(Exception):
    pass


def _english(entries, ident):
    entry = entries.get(ident)
    if entry is None or not entry.uses("shell"):
        raise SubstituteError(f"{ident} is not a shell entry of the catalog")
    if entry.plural:
        raise SubstituteError(f"{ident} is a plural; a substituted script has no count to pick a form")
    return entry


def _single(text):
    return "'" + text.replace("'", "'\\''") + "'"


def _double(entry, params):
    values = dict(pair.split("=", 1) for pair in params.split())
    names = set(re.findall(r"%\{([a-z0-9_]+)\}", entry.text))
    if set(values) != names or set(values) != set(entry.params):
        raise SubstituteError(f"{entry.id} takes {sorted(entry.params)}, the marker gives {sorted(values)}")
    out = []
    for index, piece in enumerate(re.split(r"%\{([a-z0-9_]+)\}", entry.text)):
        # Odd pieces are param names: their shell expression goes in as it is.
        out.append(values[piece] if index % 2 else re.sub(r'([\\"$`])', r"\\\1", piece))
    return '"' + "".join(out) + '"'


def substitute(template, entries):
    """The script the template makes with this catalog's English."""
    def fill(match):
        if match.group("single"):
            entry = _english(entries, match.group("single"))
            if entry.params:
                raise SubstituteError(f"{entry.id} has params: use the @\"...\"@ form")
            return _single(entry.text)
        if match.group("double"):
            return _double(_english(entries, match.group("double")), match.group("params"))
        entry = _english(entries, match.group("raw"))
        if entry.params:
            raise SubstituteError(f"{entry.id} has params, which a here-document can't fill")
        return entry.text
    lines = [line for line in template.splitlines(keepends=True) if not line.startswith("#@")]
    script = MARKER.sub(fill, "".join(lines))
    left = IDS.search(script)
    if left:
        raise SubstituteError(f"a marker for {left.group(1)} isn't one of the three forms")
    return script


def ids(template):
    """The catalog ids a template names."""
    return [m.group("single") or m.group("double") or m.group("raw") for m in MARKER.finditer(template)]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--catalog", required=True, type=Path, help="src/strings/en")
    parser.add_argument("--check", action="store_true", help="fail unless OUTPUT is current")
    parser.add_argument("template", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args(argv)
    try:
        entries = {e.id: e for e in generate.load(args.catalog)}
        script = substitute(args.template.read_text(encoding="utf-8"), entries)
    except (generate.CatalogError, SubstituteError) as error:
        print(error, file=sys.stderr)
        return 1
    if args.check:
        if not args.output.is_file() or args.output.read_text(encoding="utf-8") != script:
            print(f"{args.output} is out of date: edit {args.template}, then run tools/strings/substitute.py "
                  f"--catalog {args.catalog} {args.template} {args.output}", file=sys.stderr)
            return 1
        return 0
    mode = args.output.stat().st_mode if args.output.exists() else None
    generate.write(args.output, script)
    if mode is not None:
        args.output.chmod(mode & 0o7777)
    return 0


if __name__ == "__main__":
    sys.exit(main())
