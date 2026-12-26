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
  has one of them or both. Without the field `interactions` it counts for the interactions
  that check requires every time, its `on` in `release/checks.json`. With an empty list it
  proves the check and no interaction.
- `result` is passed, failed or couldnt-run. "couldn't run" is for everything that is not
  the app's fault, and never replaces an older real result. While the page is drawn there is a fourth, no-proof
  (evidence_results.set_apart), with what the run said in `was`.
- `placement` is physical (a machine's own desktop), guest (a virtual machine) or container.
- `"red": true` marks a run in which we made the test go wrong on purpose. Its result
  must be failed. It proves that the check can fail and is not shown as a result.
- `scale` is the display scale in percent, given when it is not 100: a check at 125% is another
  result than the same check at 100%.
- `proof` says how each name was shown: [{"name", "shown_by", "sha256"}], with the words of the test and the hash of
  the file that shows it. On a red row it has the tests that missed.
- `code` is the file of the check and its git blob. For checks in this repository the page says when that file has changed since.
  A confirmed failure without `code` stays red, and the page says that the version wasn't recorded.
- `source` is the version of our own code that made the result: its `commit`, whether something was `changed` on top
  of it, and `files`, a checksum of the code as it was used. For a container, the page links a clean
  source commit in putgd/test-harness and the app's separate `commit` in putgd/put.gd-desktop.
- `recipe`, `issue` and, on a red row, `sentence` are optional. `desktop` and `package` may be
  left out only by a check that has none, such as the one on the update servers.

Beside `checks`, a file published with evidence_results.py may have `"rerunning": 41`: how many earlier
results were taken out because their check changed and are being run again. The page adds up all files. It may also have
`unexplained`, the failures that nobody has looked into yet: [{"recipe", "desktop", "package", "scale", "placement", "build", "at"}],
and nothing else about them (proven.fact).

`automation.json` holds what no run can tell: for a check, the group it belongs to and, until
it is automated, whether a script exists, a recipe is missing, the lab lacks something or a
person is needed, and why. A check that several recipes prove together lists them under
`recipes`: it passed only when each of them passed on the same build. Interactions are listed only when the lab lacks something or a
person is needed. `with` lists what a test needed that people have to install themselves: for one `recipe`, or for all that show an
action of one `surface`, and for the listed `desktops` or all. The page says so with every pass there. Everything else on the page is worked
out from the results and the recipes.
"""
import argparse
import ast
import datetime as dt
import functools
import json
from pathlib import Path
import os
import re
import sys

HERE = Path(__file__).resolve().parent
if __name__ == '__main__':
    sys.path.insert(0, str(HERE.parents[2]))
from tools.lab.map_suite.api import blob, version  # noqa: E402
from tools.lab.surface_map import harness, link_keys  # noqa: E402
from tools.lab.surface_map.release_checks import ALWAYS_PRIVATE, PRIVATE, dropped_desktops  # noqa: E402

RESULTS = ('passed', 'failed', 'couldnt-run')
PLACEMENTS = ('guest', 'physical', 'container')
STATES = ('automated', 'script', 'recipe', 'lab', 'manual')
FIELDS = {'key': str, 'interactions': list, 'recipe': str, 'desktop': str, 'package': str, 'placement': str, 'result': str,
          'build': str, 'commit': str, 'at': str, 'sentence': str, 'issue': int, 'red': bool, 'scale': int, 'code': str, 'shows': str,
          'proof': list, 'run': str, 'source': dict, 'failedAt': list}
NOT_SHOWN = 'proof', 'run', 'source', 'failedAt'
TIME = '%Y-%m-%dT%H:%M:%SZ'
RECIPES = 'tools/lab/surface_driver/recipes/'
GUEST_CHECKS = 'tools/lab/map_suite/checks/'


class ResultError(ValueError):
    pass


def private_path(path):
    """The controller marks the trial root. Check both sides of a symlink, including ancestors."""
    return any(os.path.lexists(parent / marker) for root in (path.absolute(), path.resolve())
               for parent in (root, *root.parents)
               for marker in ('private-plan.json', 'private-trial.json'))


def public_bytes(path):
    """Check the original location before copying a results file into a record."""
    if private_path(path):
        raise ResultError('private controller run')
    return path.read_bytes()


def unique_fields(pairs):
    """A second recipe or results field must not hide the first one."""
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ResultError('duplicate receipt field')
    return obj


def private_recipe(name):
    """Reserved by the harness even on a published build. Other retired checks can still fail."""
    return isinstance(name, str) and (name.startswith(('scroll_pane.', 'scroll_dolphin.', 'appimage_update.'))
                                      or name == 'about_website.website_page')


def private_result(row):
    if not isinstance(row, dict):
        return False  # the format check will reject it
    build = row.get('build')
    return ('privateSource' in row or private_recipe(row.get('recipe'))
            or isinstance(build, str) and build.startswith('private-'))


def results_document(data):
    """Refuse the whole file before diagnosing a row, weighing failures or deriving facts."""
    document = json.loads(data.decode('utf-8'), object_pairs_hook=unique_fields)
    if isinstance(document, dict):
        batches = (document.get(key) for key in ('entries', 'checks', 'unexplained'))
        if 'privateSource' in document or any(private_result(row) for batch in batches if isinstance(batch, list) for row in batch):
            raise ResultError('private trial in results')
    return document


def read(name):
    return json.loads((HERE / name).read_text(encoding='utf-8'))


def is_automated(document):
    return 'checks' in document and 'release' not in document


def malformed(row):
    """What is wrong with one row in itself, in words."""
    if not isinstance(row, dict):
        return ['is not an object']
    found = ['unknown field %r' % f for f in sorted(set(row) - set(FIELDS))]
    found += ['%s has the wrong type' % f for f, kind in FIELDS.items() if f in row and type(row[f]) is not kind]
    if found:
        return found
    if any(type(i) is not str for i in row.get('interactions', [])):
        return ['interactions must be names']
    if not row.get('key') and not row.get('interactions'):
        found.append('needs a key or interactions')
    if row.get('interactions') and not row.get('desktop'):
        found.append('needs a desktop')
    if row.get('package') not in ('deb', 'rpm', 'appimage', 'arch', 'nix') and ('package' in row or row.get('interactions')):
        found.append('unknown package %r' % row.get('package'))
    if row.get('result') not in RESULTS:
        found.append('unknown result %r' % row.get('result'))
    if row.get('placement') not in PLACEMENTS:
        found.append('placement must be guest, physical or container')
    if not re.fullmatch(r'[A-Za-z0-9_.-]{1,120}', row.get('recipe', 'none')):
        found.append('recipe must be a name')
    if not re.fullmatch(r'v[0-9.]{1,40}(-nightly)?', row.get('build', '')):
        found.append('build must be a published tag, not %r' % row.get('build'))
    if not re.fullmatch(r'[0-9a-f]{7,40}', row.get('commit', '')):
        found.append('commit must be a commit id')
    try:
        # strptime alone also takes one-digit fields, which would sort wrongly as text.
        exact = dt.datetime.strptime(row.get('at', ''), TIME).strftime(TIME) == row['at']
    except ValueError:
        exact = False
    if not exact:
        found.append('at must be a UTC time such as 2026-12-22T09:00:00Z')
    if not row.get('sentence') and not row.get('red'):
        found.append('needs a sentence')
    if len(row.get('sentence', '')) > 300 or not row.get('sentence', '').isprintable():
        found.append('sentence must be one line of at most 300 characters')
    if not 0 < len(row.get('shows', 'x')) <= 300 or not row.get('shows', 'x').isprintable():
        found.append('shows must be one line of at most 300 characters')
    if row.get('red') and row.get('result') != 'failed':
        found.append('a red run must have failed')
    if not 0 < row.get('issue', 1) < 10**7:
        found.append('issue must be a number')
    if not 100 < row.get('scale', 125) <= 400:
        found.append('scale must be a percentage above 100, such as 125')
    if not re.fullmatch(r'tools/lab/[a-z0-9_/]+\.py@[0-9a-f]{40}', row.get('code', 'tools/lab/x.py@' + '0' * 40)):
        found.append('code must be the file of the check and its git blob')
    if not re.fullmatch(r'[A-Za-z0-9_.-]{1,120}', row.get('run', 'x')):
        found.append('run must be the name of a folder')
    if any(type(at) is not str or not re.fullmatch(r'[0-9TZ:-]{20}', at) for at in row.get('failedAt', [])):
        found.append('failedAt must be UTC times')
    for part in row.get('proof', []):
        if (type(part) is not dict or not {'name', 'shown_by'} <= set(part) <= {'name', 'shown_by', 'sha256'}
                or any(type(v) is not str or not 0 < len(v) <= 300 or not v.isprintable() for v in part.values())
                or not re.fullmatch(r'[0-9a-f]{64}', part.get('sha256', '0' * 64))):
            found.append('proof needs a name, the words of its test and a SHA-256')
            break
    source = row.get('source', dict(commit='0' * 40, changed=False, files='0' * 64))
    if (set(source) != {'commit', 'changed', 'files'} or type(source['changed']) is not bool
            or not re.fullmatch(r"'[0-9a-f]{40}' '[0-9a-f]{64}'", '%r %r' % (source['commit'], source['files']))):
        found.append('source must be a commit, whether something was changed, and a checksum')
    if private := private_text(row):
        found.append('private text: ' + ', '.join(private))
    return found


@functools.cache
def public_names():
    """Per field of a row, the names that this public repository gives to checks, controls and recipes."""
    interactions, checks = recipes()
    return {'key': {r['key'] for r in read('release/checks.json')['checks']},
            'interactions': {i['id'] for i in read('model.json')['interactions']},
            'recipe': {name for names in (*interactions.values(), *checks.values()) for name in names}}


def strings(value):
    """Every string in VALUE, names of fields included."""
    if type(value) is str:
        yield value
    elif type(value) in (dict, list, tuple):
        for part in [x for pair in value.items() for x in pair] if type(value) is dict else value:
            yield from strings(part)


def private_text(row):
    """What looks private in a row, or in an entry of agreed.json. Only a field's whole value that is one of our own names, such as
    destinations.add_credentials, may hold the word `credential`; everything else in it is still looked for."""
    names, rest, ours = public_names(), dict(row), []
    for field in ('key', 'recipe'):
        if type(rest.get(field)) is str and rest[field] in names[field]:
            ours.append(rest.pop(field))
    if type(rest.get('interactions')) is list:   # anything else is no list of names, and is looked at whole
        ids, rest['interactions'] = rest['interactions'], []
        for i in ids:
            (ours if type(i) is str and i in names['interactions'] else rest['interactions']).append(i)
    if type(rest.get('proof')) is list:
        rest['proof'] = [{k: v for k, v in p.items() if k != 'name' or type(v) is not str or v not in names['key'] | names['interactions']}
                         if type(p) is dict else p for p in rest['proof']]
    if type(rest.get('tests')) is dict:          # an entry of agreed.json: name -> the words of its tests
        rest['tests'] = [[name * (name not in names['key'] | names['interactions']), words] for name, words in rest['tests'].items()]
    # As it is written, and each string by itself: written, a line break before a name is the letter n. Between two strings stands a
    # line break and no zero byte, which a link's key would go on over.
    texts = json.dumps(rest, ensure_ascii=False), '\n'.join(strings(rest))
    found = [hit for text in texts for hit in PRIVATE.findall(text) + link_keys.find(text)] + [word for name in ours for word in ALWAYS_PRIVATE.findall(name)]
    return sorted(set(found))


def container_desktops(model):
    """Desktops outside the release matrix that have a container profile."""
    return {d['id']: d['containerLabel'] for d in model.get('droppedDesktops', []) if 'containerLabel' in d}


def unknown(row, model, rules):
    """The names in a well-formed row that this version of the map doesn't have, in words."""
    known = {i['id'] for i in model['interactions']}
    found = []
    if 'key' in row and row['key'] not in {r['key'] for r in rules}:
        found.append('unknown check %r' % row['key'])
    found += ['unknown interaction %r' % i for i in row.get('interactions', []) if i not in known]
    if ('desktop' in row and row['desktop'] not in {d['id'] for d in model['desktops']}
            and not (row.get('placement') == 'container' and row['desktop'] in container_desktops(model))):
        found.append('unknown desktop %r' % row['desktop'])
    return found


def load(paths, model, recorded=(), keep=list):
    """Every row of the automated runs among the coverage files that `keep` lets through, and `recorded` ones already
    checked, oldest first."""
    rules, rows = read('release/checks.json')['checks'], []
    for path in map(Path, paths):
        if not path.is_file():
            raise ResultError('%s: no such file' % path)
        document = results_document(public_bytes(path))
        if not is_automated(document):
            continue
        for number, row in enumerate(document['checks'], 1):
            wrong = malformed(row) or unknown(row, model, rules)
            if wrong:
                raise ResultError('%s: result %d: %s' % (path, number, '; '.join(wrong)))
            rows.append(row)
    rows = [{**row, 'unrecorded': True} if unrecorded(row) else row for row in (*recorded, *keep(rows))]    # before join() puts parts together
    together = {k: e['recipes'] for k, e in read('automation.json')['checks'].items() if 'recipes' in e}
    required = {r['key']: r['on'] for r in rules if r.get('on')}
    rows = [{**row, 'interactions': required[row['key']]}
            if 'interactions' not in row and row.get('key') in required and {'desktop', 'package'} <= set(row) else row
            for row in join(map(for_page, rows), together)]
    return sorted(rows, key=lambda r: r['at'])


def for_page(row):
    """Keep only public fields and the commit IDs needed for links, before combining recipes."""
    shown = {k: v for k, v in row.items() if k not in NOT_SHOWN}
    if row.get('placement') == 'container':
        shown['buildCommit'] = row['commit']
        if row.get('source') and not row['source']['changed']:
            shown['harnessCommit'] = row['source']['commit']
    return shown


def unrecorded(row):
    """Whether this is a fault of put.gd found by a check whose version nobody wrote down. It stays red all the same, and the
    page says so. A pass like that never gets here as one: proven.py asks for its version."""
    return row['result'] == 'failed' and not any(map(row.get, ('red', 'olderCheck', 'code', 'source')))


def join(rows, together):
    """One result per build for each check in `together`, from the results of its recipes."""
    out, groups = [], {}
    for row in rows:
        if row.get('key') not in together:
            out.append(row)
            continue
        group = tuple(row.get(k) for k in ('key', 'desktop', 'package', 'scale', 'placement', 'build', 'red'))
        groups.setdefault(group, []).append(row)
        if row.get('interactions'):
            out.append({k: v for k, v in row.items() if k != 'key'})
    for (key, *_), found in groups.items():
        parts = {}
        for row in sorted(found, key=lambda r: r['at']):
            keep_real(parts, row.get('recipe'), row)
        last = max(parts.values(), key=lambda r: r['at'])
        missing = [r for r in together[key] if r not in parts]
        # A failed part decides an ordinary run, but a red run proves the check only with every part.
        worst = next((r for state in (('failed', None), ('no-proof', 'failed'), ('couldnt-run', None), ('no-proof', 'passed'))
                      for r in sorted(parts.values(), key=lambda r: 'olderCheck' in r) if (r['result'], r.get('was')) == state), None)
        if last.get('red'):
            if missing:
                continue
        elif missing and not (worst and 'failed' in (worst['result'], worst.get('was'))):
            worst = {**last, 'result': 'couldnt-run', 'sentence': 'Only %d of the %d parts of this check ran.' % (
                len(together[key]) - len(missing), len(together[key]))}
        whole = {k: v for k, v in (worst or last).items() if k not in ('interactions', 'recipe', 'lastTry', 'newerFailure', 'code', 'shows', 'shownOn')}
        # A single link must describe every part of the check.
        for field in ('harnessCommit', 'buildCommit'):
            if any(r.get(field) != whole.get(field) for r in parts.values()):
                whole.pop(field, None)
        if all('code' in r for r in parts.values()):
            whole['code'] = ' '.join(sorted({r['code'] for r in parts.values()}))
        if less := [r['shows'] for r in parts.values() if 'shows' in r]:
            whole['shows'] = ' '.join(less)
        if whole['result'] == 'passed' and (shown := {r['shownOn'] for r in parts.values() if 'shownOn' in r}):
            # Each part has a sentence of its own on the page of its actions. Here the weaker one counts, for all of them.
            whole['shownOn'] = ' '.join(sorted(shown - {whole.get('desktop')} or shown))
        if any(r.get('interactions') == [] for r in parts.values()):   # a part that proves no interaction
            whole['interactions'] = []
        elif whole['result'] == 'passed' and all('interactions' in r for r in parts.values()):     # and not all that the release list wants
            whole['interactions'] = sorted({i for r in parts.values() for i in r['interactions']})
        elif 'failed' in (whole['result'], whole.get('was')) and not whole.get('red'):
            # Only what the failed parts say, or another part would turn red too.
            bad = [r for r in parts.values() if (r['result'], r.get('was')) == (whole['result'], whole.get('was'))]
            if all('interactions' in r for r in bad):
                whole['interactions'] = sorted({i for r in bad for i in r['interactions']})
        if whole['result'] != 'failed' and any('olderCheck' in r for r in parts.values()):
            whole['olderCheck'] = True
        tries = [r['lastTry'] for r in parts.values() if 'lastTry' in r and r['lastTry']['at'] > whole['at']]
        if tries and whole['result'] != 'couldnt-run':
            whole['lastTry'] = max(tries, key=lambda t: t['at'])
        failures = [r['newerFailure'] for r in parts.values() if 'newerFailure' in r]
        if failures:
            whole['newerFailure'] = max(failures, key=lambda f: f['at'])
        out.append(whole)
    return out


def plan(model, rules):
    """automation.json, checked: every check has an entry, and nothing is manual without a reason."""
    document, wrong = read('automation.json'), []
    keys, known = {r['key'] for r in rules}, {i['id'] for i in model['interactions']}
    retired = dropped_desktops(model)
    dropped = {name for name, desktop, _ in read('release/checks.json')['desktops'].values() if desktop in retired}
    wrong += ['no entry for check ' + k for k in sorted(keys - set(document['checks']))
              if next(r['title'] for r in rules if r['key'] == k) not in dropped]
    wrong += ['unknown check ' + k for k in sorted(set(document['checks']) - keys)]
    wrong += ['unknown interaction ' + i for i in sorted(set(document['interactions']) - known)]
    for name, entry in [*document['checks'].items(), *document['interactions'].items()]:
        if entry['state'] not in ('script', 'recipe', 'lab', 'manual'):
            wrong.append('%s: %r is not something a person decides' % (name, entry['state']))
        if entry['state'] in ('lab', 'manual') and not entry.get('why'):
            wrong.append(name + ': needs a reason')
        if PRIVATE.search(entry.get('why', '')):
            wrong.append(name + ': private text')
    if wrong:
        raise ResultError('automation.json: ' + '; '.join(wrong))
    return document


def how(entry, names, ran):
    """How one check or interaction is run, as (state, why). `ran`: an automated run gave it a real result."""
    if ran:
        return 'automated', None
    if names:
        return entry.get('state') if entry.get('state') in ('script', 'lab', 'manual') else 'recipe', \
            entry.get('why') or 'A recipe is written, but it has not given a result yet.'
    return entry.get('state', 'recipe'), entry.get('why')


@functools.cache
def desktop_versions():
    """Only a staged reader lives outside the desktop checkout (tools/ci/harness_tree.py)."""
    path = HERE / 'desktop-blobs.txt'
    if path.exists():
        return {line.partition('@')[0]: line for line in path.read_text(encoding='utf-8').splitlines()}


@functools.cache
def recipe_versions():
    """Use the last desktop recipe identities only after the entire package is gone."""
    versions = desktop_versions()
    if versions is not None:
        # Staging has the harness's recipes on disk. Only the desktop listing counts.
        if any(name.startswith(RECIPES) for name in versions):
            return versions
    elif any((HERE.parents[2] / RECIPES).glob('*.py')):
        return None  # Compare local changes, even missing modules. Ignore leftover bytecode.

    # git ls-tree -r --format='%(path)@%(objectname)' HEAD -- tools/lab/surface_driver/recipes
    # This snapshot is for olderCheck only. Runs must always hash the files they used.
    data = (HERE / 'guest-recipes.txt').read_bytes()
    if blob(data) != '8a26ec31bf9da246f2d1ebacc0231f9b5f6b6f1b':
        raise ResultError('Unexpected guest recipe identities')
    return {line.partition('@')[0]: line for line in data.decode('ascii').splitlines()}


@functools.cache
def guest_check_paths():
    """A staged tree also contains the pin's modules. Only the desktop listing counts there."""
    versions = desktop_versions()
    if versions is not None:
        return sorted(name for name in versions if name.startswith(GUEST_CHECKS))
    return sorted(GUEST_CHECKS + path.name for path in (HERE.parents[2] / GUEST_CHECKS).glob('*.py'))


@functools.cache
def guest_check_versions():
    """Compare to the last desktop blobs only after the whole package is gone."""
    if guest_check_paths():
        return desktop_versions()  # None means compare the actual files, including missing ones.
    data = (HERE / 'guest-checks.txt').read_bytes()
    if blob(data) != '9bf282e965a32e5d155223f7f30724ce41570194':
        raise ResultError('Unexpected guest check identities')
    return {line.partition('@')[0]: line for line in data.decode('ascii').splitlines()}


@functools.cache
def now(path):
    """The desktop version, even if the standalone harness has a file by the same name."""
    if path.startswith(GUEST_CHECKS):
        versions = guest_check_versions()
    else:
        versions = recipe_versions() if path.startswith(RECIPES) else desktop_versions()
    if versions is not None:
        return versions.get(path)
    try:
        return version(HERE.parents[2] / path)
    except OSError:
        return None


def outdated(row):
    """Only this repository's checks can be compared to this checkout."""
    return row.get('placement') != 'container' and 'code' in row and now(row['code'].partition('@')[0]) != row['code']


def order(build):
    return [int(n) for n in re.findall('[0-9]+', build)]


def state(row):
    """What the page says of a result: whether the test of a pass was shown to catch the fault there, or only on another desktop."""
    return 'elsewhere' if row['result'] == 'passed' and not shown_here(row) else row['result']


def rank(row):
    """Of two results for one place, the one with the higher rank counts. A result without a proof never takes the place of a proven
    pass, also of one that waits for a look at a newer failure, nor of a confirmed failure, and a try that couldn't run takes no
    other's. Then the newer build counts, and on one build the failure, whichever ran first; the time only after that."""
    weight = {'couldnt-run': 0, 'no-proof': 1 + ('newerFailure' in row)}.get(row['result'], 3)
    return weight, order(row['build']), row['result'] == 'failed', row['at']


def shown_here(row):
    """Whether the check of this pass was shown to catch the fault on the desktop of the pass itself."""
    return row.get('shownOn', row.get('desktop')) == row.get('desktop')


def keep_real(out, key, row):
    """Put `row`, which ran later, in `out` if it outranks what is there. A later try that couldn't run is noted there. A pass whose
    check was shown to catch the fault on another desktop never takes the place of one where that was shown here."""
    before = out.get(key)
    both = before and before['result'] == row['result'] == 'passed'
    if not before or both and shown_here(row) > shown_here(before) or rank(row) >= rank(before) and not (both and shown_here(row) < shown_here(before)):
        out[key] = row
    elif row['result'] == 'couldnt-run' != before['result']:
        out[key] = {**before, 'lastTry': {k: row[k] for k in ('at', 'build', 'sentence')}}


def newest(rows, subject):
    """The newest real result for each `subject(row)`, with `lastTry` when a later try couldn't run."""
    out = {}
    for row in rows:
        if not row.get('red'):
            keep_real(out, subject(row), row)
    return out


def guest_declarations():
    """The desktop archive's own declarations, including retired event names."""
    data = (HERE / 'guest-registry.json').read_bytes()
    if blob(data) != '8089336101e477a7c64e7e38d86a54ecfc4d0371':
        raise ResultError('Unexpected guest recipe declarations')
    return json.loads(data)


def recipe_declarations():
    """Map fields only. Never supply executable recipes or identities for new runs."""
    path = os.environ.get('PUTGD_MAP_HARNESS')
    if path is not None:
        records = harness.pinned(path)
    elif any((HERE.parents[2] / RECIPES).glob('*.py')):
        records = harness.registry()
    else:
        # An offline archive needs its own names even for the privacy check.
        return guest_declarations()
    return [(r['name'], r['interactions'], r['checks']) for r in records]


def recipes():
    """Names of the recipes for each interaction and for each check."""
    interactions, checks = {}, {}
    for name, actions, keys in recipe_declarations():
        # A `blocked_` recipe only says why its interaction cannot be driven yet.
        if name.split('.')[-1].startswith('blocked_'):
            continue
        for iid in actions:
            interactions.setdefault(iid, []).append(name)
        for key in keys:
            checks.setdefault(key, []).append(name)
    return interactions, checks


def of_the_guests():
    """Declared actions in source order. Only claims() adds release requirements."""
    paths = guest_check_paths()
    if not paths:
        data = (HERE / 'legacy-guest-claims.json').read_bytes()
        if blob(data) != 'cf1449e7e5c8b955e0e17e0a9c2d3fa467ec83b3':
            raise ResultError('Unexpected guest check declarations')
        for name, actions in json.loads(data).items():
            yield name, tuple(actions)
        return

    # Read decorators without importing guest dependencies. Never substitute a
    # different harness module for a file named in a partial desktop listing.
    versions = desktop_versions()
    for name in paths:
        if Path(name).parent != Path(GUEST_CHECKS) or not name.endswith('.py'):
            continue
        data = (HERE.parents[2] / name).read_bytes()
        if versions is not None and versions[name] != name + '@' + blob(data):
            raise ResultError('Guest check differs from desktop listing: ' + name)
        for call in (d for f in ast.parse(data.decode('utf-8')).body for d in getattr(f, 'decorator_list', ())):
            if getattr(getattr(call, 'func', None), 'id', None) == 'guest_check':
                yield ast.literal_eval(call.args[0]), next((ast.literal_eval(k.value) for k in call.keywords if k.arg == 'interactions'), ())


def claims():
    """recipe -> every action and check it declares, including historical guest checks."""
    found = {'update.feeds-agree': {'update.feeds-agree'}}      # map_suite/feeds.py
    always = {r['key']: r['on'] for r in read('release/checks.json')['checks'] if r.get('on')}
    for names in recipes():
        for name, by in names.items():
            for recipe in by:
                # One of several recipes of a check says itself which of its actions it shows.
                found.setdefault(recipe, set()).update([name, *(always.get(name, []) if len(by) == 1 else [])])
    for name, more in of_the_guests():
        found[name] = {name, *always.get(name, []), *more}
    return found


def unlisted(checks, plan):
    """Checks that recipes name but automation.json does not have, or does not list all the recipes of."""
    return [key for key, names in sorted(checks.items())
            if key not in plan['checks'] or len(names) > 1 and set(plan['checks'][key].get('recipes', ())) != set(names)]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('command', choices=['check'])
    parser.add_argument('files', nargs='+')
    args = parser.parse_args(argv)
    try:
        for path in args.files:
            print('%s: %d results ok' % (path, len(load([path], read('model.json')))))
    except ResultError as error:
        print('error: %s' % error, file=sys.stderr)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main())
