#!/usr/bin/env python3
"""Turn runs of the map suite into a results file that holds only what happened, for publishing without a signature.

  plain.py RUN [RUN...] --output FILE.json

One row for each check, place and build: its newest pass, every failure, and a try that couldn't run where there is nothing else. Which
failure a later pass ends is for the page to say, never for this file. Nothing of the run's own words, pictures or proofs is in it: the
sentence is the title of the check, or for a try that couldn't run one of REASONS. Failures made on purpose and builds that were never
published are left out. evidence_results.py publishes the file as any other, so a failure without a confirmed issue goes out only as a
fact.
"""
import argparse
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab.map_suite import results  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, FAILED, PASSED  # noqa: E402
from tools.lab.surface_map import automated, evidence_results, proven  # noqa: E402

# The first that fits the run's own reason. What fits none gets OTHER.
REASONS = (
    (r'graphics chip was reset', 'The machine’s graphics chip was reset, so what its screen showed says nothing about put.gd.'),
    (r'only for |this check is about|this desktop (closes|draws)|^only |on x11 only|this package|kwin leaves|knows no setting', 'This check isn’t for this desktop or package.'),
    (r'not installed|there is no browser|ffmpeg|tesseract|needs grim|wl-clipboard|wl-paste|clipboard writer', 'A program or data file that the test needs isn’t on this machine.'),
    (r'two monitors|disposable|guest qmp only', 'The test needs another setup, such as a second monitor or a virtual machine of its own.'),
    (r'too little|host (is|was) busy|deadline exceeded|exceeded its', 'The machine was too busy, or short of memory or disk space.'),
    (r'the recording (itself|made)|could not be compared|sound output', 'The test’s own recording or picture was no good, so nothing could be judged.'),
    (r'control|geometry|obscured|target|selector|window|pointer|focus|accessib|placement|input|wheel|page|menu', 'The test couldn’t find or reach something on the screen.'))
OTHER = 'The test stopped before it could judge anything.'
FIELDS = ('key', 'interactions', 'recipe', 'desktop', 'package', 'placement', 'scale', 'result', 'build', 'commit', 'at', 'issue', 'code',
          'source', 'failedAt')      # of a run's row; the sentence is written here


def reason(words):
    return next((said for pattern, said in REASONS if re.search(pattern, words, re.IGNORECASE)), OTHER)


def titles():
    """check or action -> its title."""
    return {**{i['id']: i['label'] for i in automated.read('model.json')['interactions']},
            **{r['key']: r['title'] for r in automated.read('release/checks.json')['checks']}}


def plain(rows):
    """(what goes into the file, the names of the checks that are left out because their row looks private)"""
    rows = list(rows)
    if any(map(automated.private_result, rows)):
        return [], []
    named, claims, required, passes, failures, tries = titles(), automated.claims(), proven.required(), {}, [], {}
    place = lambda row: (row.get('key'), *(row.get(f) for f in proven.SUBJECT))
    for row in sorted(rows, key=lambda row: row['at']):
        if row.get('red') or not re.fullmatch(r'v[0-9.]{1,40}(-nightly)?', row['build']):      # a build of our own has no such tag
            continue
        if row['result'] == FAILED:
            failures.append(row)
        elif proven.undated(row) or proven.void(row):
            continue
        elif row['result'] == PASSED:
            if row := evidence_results.still_claimed(row, claims, required):
                passes[place(row), row['build']] = row
        else:
            tries[place(row)] = row
    known = {p for p, _ in passes} | {place(f) for f in failures}
    found, private = [], set()
    for row in (*passes.values(), *failures, *(row for p, row in tries.items() if p not in known)):
        title = next((named[n] for n in proven.names_of(row, required) if n in named), row['recipe']).replace(';', ',')
        row = {**{f: row[f] for f in FIELDS if f in row}, 'sentence': reason(row['sentence']) if row['result'] == COULDNT_RUN else title[:300]}
        if automated.private_text(row) and row['result'] != COULDNT_RUN:      # a title may hold a word such as `credentials`
            row['sentence'] = 'The check %s.' % row['result']
        if words := automated.private_text(row):
            if row['result'] == FAILED:
                raise automated.ResultError('a failure of %s holds private words, and a failure is never left out: %s' % (row['recipe'], ', '.join(words)))
            private.add(row['recipe'])
        else:
            found.append(row)
    return sorted(found, key=lambda r: (r.get('desktop', ''), r['recipe'], r.get('key', ''), r['at'])), sorted(private)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args(argv)
    folders = {run.resolve() for run in args.runs if not automated.private_path(run)}
    found, private = plain(row for folder in sorted(folders) for row in results.rows(folder, None))
    if not found:
        print('nothing to publish' + ('; left out as private: ' + ', '.join(private) if private else ''))
        return 1
    data = ('{"schemaVersion": 2, "campaign": "map-suite", "checks": [\n %s\n]}\n' % ',\n '.join(json.dumps(r, ensure_ascii=False) for r in found)).encode()
    evidence_results.parse(data)
    args.output.write_bytes(data)
    print(', '.join('%d %s' % (sum(r['result'] == name for r in found), name) for name in automated.RESULTS) + ('; left out as private: ' + ', '.join(private) if private else ''))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
