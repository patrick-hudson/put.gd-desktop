#!/usr/bin/env python3
"""Turn runs of the map suite into one results file for the surface map.

  results.py RUN [RUN...] --output tools/lab/surface_map/coverage/DATE-NAME.json

`passed` needs the driver's finished, audited receipt of that run and a picture in it. `failed`
needs an outcome the recipe saw go wrong. Everything else the lab could not observe is
`couldnt-run`. The file is public: paths, addresses and machine names are taken out of the
sentences, and the output is refused if one is still there. The format is the one
`surface_map/automated.py` reads.
"""
import argparse
import json
import os
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab.map_suite import proof  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, FAILED, PASSED, RESULTS  # noqa: E402
from tools.lab.surface_map import automated, proven  # noqa: E402
from tools.lab.surface_map.release_checks import PRIVATE  # noqa: E402


def verdict(out, recipe, commit):
    """(result, sentence) of one surface_driver run."""
    from tools.lab.surface_driver.collect import require_terminal
    try:
        receipt = json.loads((Path(out) / 'receipt.json').read_text())
        environment = receipt['environment']
        rows = [r for r in receipt['interactions'] if r['recipe'] == recipe]
        row = next((r for r in rows if r['functional'] != 'passed'), rows[0])
    except (OSError, ValueError, KeyError, IndexError):
        return COULDNT_RUN, 'the driver ended without a receipt'
    if environment.get('blocked'):
        return COULDNT_RUN, sentence(environment['blocked'])
    if row['functional'] != 'passed':
        return (FAILED if row.get('cause') == 'outcome' else COULDNT_RUN), sentence(row.get('reason') or row.get('note'))
    if environment.get('cleanup_errors'):
        return COULDNT_RUN, sentence('cleanup after it failed: ' + environment['cleanup_errors'][0])
    try:
        require_terminal(out)
    except RuntimeError:
        return COULDNT_RUN, 'the driver ended before its evidence was checked'
    if environment.get('observed_build', {}).get('gitCommit') != commit:
        return COULDNT_RUN, 'the running app was not the published build'
    if not any((Path(out) / f['path']).is_file() for f in row.get('frames', [])):
        return COULDNT_RUN, 'it left no evidence'
    return PASSED, sentence(last_words(row.get('proved') or 'every step of the check worked'))


def known_issue(out, recipe):
    """The open issue the driver named for a check that did not pass, or None."""
    try:
        found = [r.get('issue') for r in json.loads((Path(out) / 'receipt.json').read_text())['interactions']
                 if r['recipe'] == recipe and r['functional'] != 'passed']
    except (OSError, ValueError, KeyError):
        return None
    return next((n for n in found if isinstance(n, int)), None)


def last_words(proved):
    """What a check saw at its end says more than how it got there."""
    kept = []
    for part in reversed(proved.split('; ')):
        if kept and len('; '.join([part] + kept)) > 200:
            break
        kept.insert(0, part)
    return '; '.join(kept)


def sentence(text):
    """One line without paths, addresses or machine names."""
    text = re.sub(r'\s+', ' ', str(text or 'no reason was recorded')).strip()
    text = re.sub(r'(?<![\w.])(?:/[\w.@+-]+){2,}/?', 'a file', text)
    text = PRIVATE.sub('…', text)
    return text if len(text) <= 240 else text[:237].rsplit(' ', 1)[0] + '…'


def rows(folder):
    folder = Path(folder)
    plan = json.loads((folder / 'run.json').read_text())
    kept = folder / 'results.json'
    for done in json.loads(kept.read_text())['results'] if kept.exists() else []:
        red = plan['red'] or done.get('red')
        if red and done['result'] != FAILED:
            continue   # it proves nothing
        row = dict(interactions=done['interactions'], recipe=done['recipe'],
                   # The check on the update servers has neither.
                   **{k: plan[k] for k in ('desktop', 'package') if k in plan}, placement=plan['mode'], result=done['result'], build=plan['tag'],
                   commit=plan['commit'], at=done['at'], sentence=done['reason'], run=folder.name)
        if red:
            row['red'] = True
        if plan.get('scale', 100) != 100:
            row['scale'] = plan['scale']
        row.update({k: done[k] for k in ('issue', 'code', 'depends') if done.get(k)})
        out = next((f for f in (folder / 'recipes' / done.get('evidence', ''), folder / done.get('evidence', ''))
                    if proof._file(f).is_file()), None)
        shown = proof.for_row(out, done['result'] == FAILED, proven.kept_folder()) if out and done['result'] != COULDNT_RUN else []
        if done.get('source', {}).get('commit'):      # the names of changed files stay in the receipt
            row['source'] = dict(done['source'], changed=bool(done['source']['changed']))
        # One row for each check it proves; the interactions go with the first. A check of none says so in every row.
        for number, key in enumerate(done['checks'] or [None]):
            yield {**({'key': key} if key else {}), **{k: v for k, v in row.items() if k != 'interactions' or (number == 0 if v else 'desktop' in plan)},
                   **({'proof': shown} if shown else {})}


def write(folders, output, refused=None):
    """One file for these runs; a later result of the same recipe replaces an earlier one. Private text is refused:
    with a list for `refused` only the rows that hold it, whose recipes are added there, and without it the file."""
    newest = {}
    for folder in folders:
        for row in rows(folder):
            # A check may have two failures made on purpose: its own, and the one with an older picture.
            # Each stands for what it missed, so none of them replaces another.
            missed = row.get('red') and frozenset((p['name'], p['shown_by']) for p in row.get('proof', ()))
            key = (*(row.get(k) for k in ('recipe', 'key', 'desktop', 'package', 'placement', 'scale', 'red')), missed)
            if key not in newest or newest[key]['at'] <= row['at']:
                newest[key] = row
    found = sorted(newest.values(), key=lambda r: (r.get('desktop', ''), r['recipe'], r.get('key', ''), r.get('red', False)))
    if refused is not None:
        private = [row for row in found if automated.private_text(row)]
        refused += sorted({row['recipe'] for row in private})
        found = [row for row in found if row not in private]
        if not found:
            return found
    head = json.dumps({'schemaVersion': 2, 'campaign': Path(output).stem[11:] or 'map-suite'}, indent=1)[:-2]
    text = head + ',\n "checks": [\n  ' + ',\n  '.join(json.dumps(row, ensure_ascii=False) for row in found) + '\n ]\n}\n'
    if private := sorted({*PRIVATE.findall(head), *(word for row in found for word in automated.private_text(row))}):
        raise ValueError('refusing to write private text: ' + ', '.join(private))
    temporary = Path(str(output) + '.tmp')
    temporary.write_text(text, encoding='utf-8')
    os.replace(temporary, output)
    return found


def newest(coverage, desktop):
    """interaction or check -> time of its newest passed or failed result on DESKTOP in the map's files."""
    found = {}
    for path in Path(coverage).glob('[0-9]*.json'):
        document = json.loads(path.read_text(encoding='utf-8'))
        released = document.get('release', {}).get('at', '')
        for row in document.get('entries', []) + document.get('checks', []):
            if row.get('desktop') == desktop and row.get('functional', row.get('result')) in ('passed', 'failed') and not row.get('red'):
                for name in {row.get('key'), row.get('interaction'), *row.get('interactions', ())} - {None}:
                    found[name] = max(found.get(name, ''), row.get('at', released))
    return found


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args(argv)
    found = write(args.runs, args.output)
    for name in RESULTS:
        print('%-11s %d' % (name, sum(r['result'] == name and not r.get('red') for r in found)))
    print('%-11s %d' % ('red runs', sum(bool(r.get('red')) for r in found)))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
