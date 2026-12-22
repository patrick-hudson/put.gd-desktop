#!/usr/bin/env python3
"""Which results may be published. A pass that isn't proven stays here, and nothing gets around that.

  proven.py check FILE...          what each result in these results files still lacks
  proven.py agree FILE... --recipe NAME [--desktop DESKTOP] --by WHO --tried "nothing found: WHAT WAS TRIED"
                                   [--package PACKAGE] [--placement guest] [--scale 125] [--no-pictures]
                                   note in agreed.json that a second agent tried to make this pass wrong

A pass goes out when, for every action and check it names:
- a test of its own showed it (map_suite/proof.py), with a file that is kept in the folder KEPT under its SHA-256;
- that same test missed in a failure made on purpose: same recipe, code, build, desktop, package, scale and placement;
- no other action of the pass has a test with the same words, because one failure would then stand for both;
- a second agent looked at this version of the check on this desktop, package, scale and placement, and wrote what it tried.
A check that looks at a captured picture also needs the marker (surface_driver/marker.py), passed and refused.

A failure goes out when agreed.json has it as put.gd's fault: {"recipe", "fault": ISSUE, "by"}. Once it is repaired, the entry
also has `fixed`, the pull request, and `builds`, the builds it was confirmed on: a failure in any other build needs a new look.
Where the issue is about only some of the actions of the check, `names` lists them. Failures made on
purpose go out with the pass they prove, if they missed one of its tests. The page asks the same of everything it reads
(evidence_results.set_apart), except for the kept files, which it doesn't have, and shows the others apart. Everything else goes
on a list, held.json beside the kept files, and the publishing step says how many. agreed.json counts for one version:
`depends` changes with the check and with every part of ours it uses, and then somebody has to look again.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
if __name__ == '__main__':
    sys.path.insert(0, str(HERE.parents[2]))
from tools.lab.map_suite.proof import MARKER  # noqa: E402
from tools.lab.surface_map import automated  # noqa: E402

AGREED = HERE / 'agreed.json'
VERSION = 'recipe', 'depends', 'desktop', 'package', 'scale', 'placement'
SAME = *VERSION, 'key', 'code', 'build'
ELSEWHERE = object()        # instead of the folder with the kept files: the page asks for a file's hash, not for the file
PRIVATE_FIELDS = 'run',      # for the list; never published


def kept_folder():
    base = Path(os.environ.get('PUTGD_MAP_SUITE_BASE', Path.home() / 'work/map-suite'))
    return Path(os.environ.get('PUTGD_MAP_KEPT', base / 'kept'))


def agreed():
    return json.loads(AGREED.read_text(encoding='utf-8'))


def is_kept(digest, kept):
    return kept is ELSEWHERE or any(hashlib.sha256(path.read_bytes()).hexdigest() == digest for path in Path(kept).glob(digest + '*'))


def required():
    """check -> the actions it uses every time."""
    return {r['key']: r['on'] for r in automated.read('release/checks.json')['checks'] if r.get('on')}


def names_of(row, required):
    """Everything this row turns green, also what the page adds by itself where `interactions` is missing."""
    return [n for n in [row.get('key'), *row.get('interactions', required.get(row.get('key'), []))] if n]


def fault(row, agreements):
    """The entry that confirms this failure as a fault of put.gd, or None. Its `names` may leave some of the row's out."""
    return next((a for a in agreements if row.get('issue') and a.get('fault') == row['issue'] and a['recipe'] == row.get('recipe')
                 and row['build'] in a.get('builds', [row['build']])), None)


def _same(one, two, fields):
    return all(one.get(f) == two.get(f) for f in fields)


def lacks(row, rows, kept, agreements, required):
    """Why this result can't go out, or None. ROWS: everything of the same run of the same check that would go out with it."""
    if row['result'] == 'couldnt-run':
        return None
    if row.get('red'):
        missed = {(p['name'], p['shown_by']) for p in row.get('proof', ())}
        return None if any(_same(row, other, SAME) and other['result'] == 'passed' and not lacks(other, rows, kept, agreements, required)
                           and missed & {(p['name'], p['shown_by']) for p in other['proof'] if p['name'] in [*names_of(other, required), MARKER]}
                           for other in rows if not other.get('red')) else 'it missed no test of a proven pass'
    if row['result'] == 'failed':
        confirmed = fault(row, agreements)
        if not confirmed:
            return 'nobody has confirmed that this failure is a fault of put.gd'
        others = set(names_of(row, required)) - set(confirmed.get('names', names_of(row, required)))
        return 'its issue is not about ' + ', '.join(sorted(others)) if others else None
    mine = [a for a in agreements if a['recipe'] == row.get('recipe')]
    if not all(row.get(f) for f in ('recipe', 'code', 'depends', 'proof')):
        return 'it has no proof'
    names = names_of(row, required)
    looks = [a for a in mine if 'fault' not in a and _same(a, row, VERSION) and set(names) <= set(a['names'])
             and a['tried'].startswith('nothing found:')]
    missed = {(p['name'], p['shown_by']) for other in rows if other.get('red') and other['result'] == 'failed' and _same(row, other, SAME)
              for p in other.get('proof', ())}
    owner = {}
    pictures = not any(a.get('pictures') is False for a in looks)
    for name in names + [MARKER] * pictures:
        tests = [p for p in row['proof'] if p['name'] == name]
        if name == MARKER and not tests:
            return 'nothing shows that its picture is new'
        if not tests:
            return 'no test of its own for ' + name
        for test in tests:
            if name != row.get('key') and owner.setdefault(test['shown_by'], name) != name:
                return 'one test for both %s and %s: %s' % (owner[test['shown_by']], name, test['shown_by'])
            if (name, test['shown_by']) not in missed:
                return 'no failure on purpose missed %s: %s' % (name, test['shown_by'])
            digest = test.get('sha256')
            if name != MARKER and not (digest and is_kept(digest, kept)):
                return 'the file that shows %s is not kept' % name
    if not looks:
        return 'no second agent has looked at this version of the check on this desktop and package'
    return None


def sift(rows, kept=None, agreements=None):
    """(may go out, [(row, why not)]) of the results ROWS, which would go out together. KEPT: a folder, or ELSEWHERE."""
    kept, agreements = kept or kept_folder(), agreed() if agreements is None else agreements
    always = required()
    out, held, together = [], [], {}
    for row in rows:
        together.setdefault(tuple(row.get(f) for f in SAME), []).append(row)
    for row in rows:
        why = lacks(row, together[tuple(row.get(f) for f in SAME)], kept, agreements, always)
        out.append(row) if why is None else held.append((row, why))
    return out, held


def public(row):
    return {k: v for k, v in row.items() if k not in PRIVATE_FIELDS}


def hold(held, kept=None):
    """Write the private list: what is held back, from which run and with which kept files. Returns what to say."""
    folder = Path(kept or kept_folder())
    folder.mkdir(parents=True, exist_ok=True)
    listed = [dict(why=why, **row) for row, why in held]
    temporary = folder / 'held.json.tmp'
    temporary.write_text(json.dumps(listed, indent=1, ensure_ascii=False) + '\n', encoding='utf-8')
    os.replace(temporary, folder / 'held.json')
    counts = [sum(r['result'] == result and bool(r.get('red')) == red for r, _ in held)
              for result, red in (('passed', False), ('failed', False), ('failed', True))]
    return '%d results are held back: %d passed, %d failed, %d failures made on purpose. See held.json beside the kept files.' % (
        len(held), *counts) if held else ''


def read(files):
    return [row for path in files for row in json.loads(Path(path).read_text(encoding='utf-8'))['checks']]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    commands.add_parser('check').add_argument('files', nargs='+')
    command = commands.add_parser('agree')
    command.add_argument('files', nargs='+')
    for name in ('--recipe', '--by', '--tried'):
        command.add_argument(name, required=True)
    command.add_argument('--desktop', help='leave it out for a check that has none')
    command.add_argument('--package')
    command.add_argument('--placement', choices=automated.PLACEMENTS)
    command.add_argument('--scale', type=int, default=100)
    command.add_argument('--no-pictures', action='store_true', help='this check looks at no captured or recorded picture')
    args = parser.parse_args(argv)
    rows = read(args.files)
    if args.command == 'check':
        out, held = sift(rows)
        for row, why in held:
            print('%-11s %s, %s: %s' % ('on purpose' if row.get('red') else row['result'], row.get('recipe'), row.get('desktop'), why))
        print('%d of %d results may go out' % (len(out), len(rows)))
        return 0
    if not args.tried.startswith('nothing found:'):
        parser.error('--tried begins with "nothing found:"; a check in which something was found gets no agreement')
    if private := automated.private_text(dict(by=args.by, tried=args.tried)):
        parser.error('this file is public, so leave out: ' + ', '.join(private))
    mine = [r for r in rows if r['result'] == 'passed' and (r.get('recipe'), r.get('desktop')) == (args.recipe, args.desktop)
            and r.get('depends') and args.package in (None, r.get('package')) and args.placement in (None, r['placement'])
            and args.scale == r.get('scale', 100)]
    versions = {tuple(r.get(f) for f in VERSION) for r in mine}
    if len(versions) != 1:
        parser.error('these files have %d versions of such a pass, not one' % len(versions))
    required = {r['key']: r['on'] for r in automated.read('release/checks.json')['checks'] if r.get('on')}
    entry = dict({f: mine[0][f] for f in VERSION if f in mine[0]}, names=sorted({n for r in mine for n in names_of(r, required)}),
                 by=args.by, tried=args.tried, **({'pictures': False} if args.no_pictures else {}))
    document = [a for a in agreed() if 'fault' in a or not _same(a, entry, VERSION)] + [entry]
    AGREED.write_text(json.dumps(document, indent=1, ensure_ascii=False) + '\n', encoding='utf-8')
    print('agreed: ' + ', '.join(entry['names']))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
