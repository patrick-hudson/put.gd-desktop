#!/usr/bin/env python3
"""Results of automated runs, and how each check and interaction is run.

  automated.py check FILE...

A run writes one coverage file, coverage/DATE-NAME.json:

  {"schemaVersion": 2, "campaign": NAME, "checks": [
    {"key": "scroll.sticky", "interactions": ["scrollbar.auto-scroll"], "recipe": "scrolling.sticky",
     "desktop": "debian-kde-wayland", "package": "deb", "placement": "physical",
     "result": "passed", "build": "v26.1222.9030-nightly", "commit": "0a1b2c3d4e5f",
     "at": "2026-12-22T09:00:00Z", "sentence": "The saved image has the header once.", "issue": 2819}]}

- `key` is a check of `release/checks.json`; `interactions` are ids of `model.json`. A row
  has one of them or both.
- `result` is passed, failed or couldnt-run. "couldn't run" is for everything that is not
  the app's fault, and never replaces an older real result.
- `placement` is physical (a machine's own desktop) or guest (a virtual machine).
- `"red": true` marks a run in which the thing under test was broken on purpose. Its result
  must be failed. It proves that the check can fail and is not shown as a result.
- `recipe`, `issue` and, on a red row, `sentence` are optional. `desktop` and `package` may be
  left out only by a check that has none, such as the one on the update servers.

`automation.json` holds what no run can tell: for a check, the group it belongs to and, until
it is automated, whether a script exists, a recipe is missing, the lab lacks something or a
person is needed, and why. Interactions are listed only when the lab lacks something or a
person is needed. Everything else on the page is worked out from the results and the recipes.
"""
import argparse
import importlib
import json
from pathlib import Path
import pkgutil
import re
import sys

HERE = Path(__file__).resolve().parent
if __name__ == '__main__':
    sys.path.insert(0, str(HERE.parents[2]))
from tools.lab.surface_map.release_checks import PRIVATE  # noqa: E402

RESULTS = ('passed', 'failed', 'couldnt-run')
PLACEMENTS = ('guest', 'physical')
STATES = ('automated', 'script', 'recipe', 'lab', 'manual')
FIELDS = {'key', 'interactions', 'recipe', 'desktop', 'package', 'placement', 'result', 'build', 'commit', 'at',
          'sentence', 'issue', 'red'}


class ResultError(ValueError):
    pass


def read(name):
    return json.loads((HERE / name).read_text(encoding='utf-8'))


def is_automated(document):
    return 'checks' in document and 'release' not in document


def problems(row, model, rules):
    """What is wrong with one row, in words."""
    known = {i['id'] for i in model['interactions']}
    keyed = [r for r in rules if r['key'] == row.get('key')]
    found = ['unknown field ' + f for f in sorted(set(row) - FIELDS)]
    if 'key' in row and not keyed:
        found.append('unknown check %r' % row['key'])
    if not row.get('key') and not row.get('interactions'):
        found.append('needs a key or interactions')
    found += ['unknown interaction %r' % i for i in row.get('interactions', []) if i not in known]
    if row.get('desktop') not in {d['id'] for d in model['desktops']} and ('desktop' in row or 'interactions' in row):
        found.append('unknown desktop %r' % row.get('desktop'))
    if row.get('package') not in ('deb', 'rpm', 'appimage', 'arch', 'nix') and ('package' in row or 'interactions' in row):
        found.append('unknown package %r' % row.get('package'))
    if row.get('result') not in RESULTS:
        found.append('unknown result %r' % row.get('result'))
    if row.get('placement') not in PLACEMENTS:
        found.append('placement must be guest or physical')
    if not re.fullmatch(r'v[\d.]+(-nightly)?', str(row.get('build'))):
        found.append('build must be a published tag, not %r' % row.get('build'))
    if not re.fullmatch(r'[0-9a-f]{7,40}', str(row.get('commit'))):
        found.append('commit must be a commit id')
    if not re.fullmatch(r'\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ', str(row.get('at'))):
        found.append('at must be a UTC time such as 2026-12-22T09:00:00Z')
    if not row.get('sentence') and not row.get('red'):
        found.append('needs a sentence')
    if row.get('red') and row.get('result') != 'failed':
        found.append('a red run must have failed')
    if 'issue' in row and type(row['issue']) is not int:
        found.append('issue must be a number')
    private = sorted({m.group(0) for m in PRIVATE.finditer(str(row.get('sentence', '')))})
    if private:
        found.append('private text: ' + ', '.join(private))
    return found


def load(paths, model):
    """Every row of the automated runs among the coverage files, oldest first."""
    rules, rows = read('release/checks.json')['checks'], []
    for path in map(Path, paths):
        document = json.loads(path.read_text(encoding='utf-8')) if path.exists() else {}
        if not is_automated(document):
            continue
        for number, row in enumerate(document['checks'], 1):
            wrong = problems(row, model, rules)
            if wrong:
                raise ResultError('%s: result %d: %s' % (path, number, '; '.join(wrong)))
            rows.append(row)
    return sorted(rows, key=lambda r: r['at'])


def newest(rows, subject):
    """The newest real result for each `subject(row)`, with `lastTry` when a later try couldn't run."""
    out = {}
    for row in rows:
        if row.get('red'):
            continue
        key = subject(row)
        if row['result'] == 'couldnt-run' and key in out and out[key]['result'] != 'couldnt-run':
            out[key] = {**out[key], 'lastTry': {k: row[k] for k in ('at', 'build', 'sentence')}}
        else:
            out[key] = row
    return out


def recipes():
    """Names of the recipes for each interaction and for each check, from the code itself."""
    from tools.lab.surface_driver import recipes as package
    from tools.lab.surface_driver.api import REGISTRY
    for module in pkgutil.iter_modules(package.__path__):
        importlib.import_module('%s.%s' % (package.__name__, module.name))
    interactions, checks = {}, {}
    for recipe in REGISTRY:
        # A `blocked_` recipe only says why its interaction cannot be driven yet.
        if recipe.name.split('.')[-1].startswith('blocked_'):
            continue
        for iid in recipe.interactions:
            interactions.setdefault(iid, []).append(recipe.name)
        for key in getattr(recipe, 'checks', ()):
            checks.setdefault(key, []).append(recipe.name)
    return interactions, checks
