#!/usr/bin/env python3
"""Surface map: every surface and interaction of put.gd, coloured by acceptance coverage.

  surface_map.py build --catalog DIR --coverage FILE... --output DIR [--results DIR] [--label TEXT] [--index] [--open] [--watch]
  surface_map.py mark INTERACTION --coverage FILE --desktop ID --package deb|rpm|appimage|arch|nix|source
                 [--functional passed|failed|blocked] [--visual frames|reviewed-ok|reviewed-wrong]
                 [--receipt PATH] [--issue N] [--note TEXT]
                 [--host ID] [--placement native|guest|boat] [--guest NAME]
                 [--destination local|s3|b2|proton] [--review-reason TEXT]
  surface_map.py import --coverage FILE [--desktop ID] [--package PKG] RECEIPT...
    Import defaults are optional when receipt rows carry desktop and package.
  surface_map.py checklist --coverage FILE... [--desktop ID]
  surface_map.py check [--catalog DIR]

The inventory is `model.json` beside this file: desktops, surfaces, interactions
(buttons, menu items, keys, global shortcuts, CLI/MCP entries, OS events, edges
between surfaces) and how lab receipts map onto them. Pictures and hotspot
rectangles come from a `putgd-ui-catalog` output directory (`*.controls.json`);
coverage comes from campaign files written by `mark` and `import`, from stable
releases' acceptance records (`release_checks.py`) and from automated runs
(`automated.py`). The newest stable and the automated runs since then win wherever they
have a result; everything else is drawn as an earlier build's. The page is
a single offline HTML file next to copies of the captures it shows. Nothing
here touches a desktop, a resident or a network; it reads receipts and draws.

The page is public: it names no lab machine, and shows no text of a result that looks private.
"""
import argparse
import base64
import datetime as dt
import fnmatch
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT))
from tools.lab.surface_map import automated, evidence_results, link_keys  # noqa: E402
from tools.lab.surface_map.release_checks import PRIVATE  # noqa: E402

MODEL_PATH = HERE / 'model.json'
TEMPLATE_PATH = HERE / 'surface_map.html'

KINDS = ('button', 'menu-item', 'field', 'key', 'shortcut', 'gesture', 'state', 'cli', 'mcp', 'event', 'edge')
FUNCTIONAL = ('passed', 'failed', 'blocked')
VISUAL = ('frames', 'reviewed-ok', 'reviewed-wrong')
PACKAGES = ('deb', 'rpm', 'appimage', 'arch', 'nix', 'source')
CHECK_RESULTS = ('passed', 'failed', 'not-run')
HOSTS = ('m74', 'f44', 'd69', 'k72', 'aurora-amd', 'nixos66', 'boat')
PLACEMENTS = ('native', 'guest', 'boat')
DESTINATIONS = ('local', 's3', 'b2', 'proton')
ROW_FIELDS = ('host', 'placement', 'guest', 'destination', 'review', 'review_reason',
              'frames', 'recipe', 'build')
# Synthetic captures putgd-ui-catalog draws only offscreen (tests/gui/ui_catalog.cpp).
OFFSCREEN_ONLY_CAPTURES = {
    '00-tray-upload-status', '00-tray-menu-idle', '00-tray-menu-uploading',
    '00-tray-menu-proton-busy', '00-tray-output-submenu', '00-tray-edit-submenu',
    '00-tray-other-captures-submenu', '00-tray-copy-submenu', '00-tray-files-albums-submenu',
}


class ModelError(ValueError):
    pass


# ---------------------------------------------------------------- model

def load_model(path=MODEL_PATH):
    model = json.loads(Path(path).read_text(encoding='utf-8'))
    validate_model(model)
    return model


def validate_model(model):
    problems = []
    if model.get('schemaVersion') != 1:
        problems.append('schemaVersion must be 1')
    desktops = {d['id'] for d in model.get('desktops', [])}
    for desktop in model.get('desktops', []):
        for row in desktop.get('rows', []):
            validate_row(row)
            if not row.get('host') or not row.get('placement'):
                problems.append(desktop['id'] + ': rows need host and placement')
    if desktops & dropped_desktops(model):
        problems.append('desktops and droppedDesktops overlap')
    surfaces = {}
    for surface in model.get('surfaces', []):
        if surface['id'] in surfaces:
            problems.append('duplicate surface ' + surface['id'])
        surfaces[surface['id']] = surface
    ids = set()
    for item in model.get('interactions', []):
        iid = item.get('id', '')
        if not re.fullmatch(r'[a-z0-9]+(?:[.-][a-z0-9]+)*', iid):
            problems.append('bad interaction id %r' % iid)
        if iid in ids:
            problems.append('duplicate interaction ' + iid)
        ids.add(iid)
        if item.get('surface') not in surfaces:
            problems.append('%s: unknown surface %r' % (iid, item.get('surface')))
        if item.get('kind') not in KINDS:
            problems.append('%s: unknown kind %r' % (iid, item.get('kind')))
        if item.get('to') and item['to'] not in surfaces:
            problems.append('%s: unknown target surface %r' % (iid, item['to']))
        if not item.get('label'):
            problems.append(iid + ': missing label')
        if not re.fullmatch(r'\d{4}-\d\d-\d\d', item.get('titleSince', '2026-01-01')):
            problems.append(iid + ': titleSince must be a date')
        if 'visual' in item and not isinstance(item['visual'], bool):
            problems.append(iid + ': visual must be a boolean')
        for key in item.get('keys', []):
            if not isinstance(key, str) or not key:
                problems.append(iid + ': keys must be non-empty strings')
        if 'capture' in item:
            captures = item['capture'] if isinstance(item['capture'], list) else [item['capture']]
            if not captures or any(not isinstance(c, str) or not re.fullmatch(r'[a-zA-Z0-9_.-]+', c) for c in captures):
                problems.append(iid + ': capture must be a non-empty name or list of names')
        for selector in selectors(item):
            if not isinstance(selector, str) or not selector:
                problems.append(iid + ': control selectors must be non-empty strings')
    for source, mapping in model.get('receipts', {}).items():
        for selector, targets in mapping.items():
            for target in targets:
                if target not in ids:
                    problems.append('receipts.%s.%s: unknown interaction %s' % (source, selector, target))
    if not desktops:
        problems.append('no desktops')
    if problems:
        raise ModelError('\n'.join(problems))


def dropped_desktops(model):
    return {d['id'] for d in model.get('droppedDesktops', [])}


def drivers_by_interaction(model):
    """interaction id -> sorted receipt sources (lab drivers) that can report it."""
    out = {}
    for source, mapping in model.get('receipts', {}).items():
        for targets in mapping.values():
            for target in targets:
                out.setdefault(target, set()).add(source)
    return {k: sorted(v) for k, v in out.items()}


def interaction_visual(item):
    """Whether a visual (frames + human review) result applies to this interaction."""
    if 'visual' in item:
        return item['visual']
    return item['kind'] not in ('cli', 'mcp')


# ------------------------------------------------------------- coverage

def load_coverage(paths, model=None):
    entries = []
    for path in paths:
        path = Path(path)
        if not path.exists():
            continue
        doc = json.loads(path.read_text(encoding='utf-8'))
        if doc.get('schemaVersion') not in (1, 2):
            raise ModelError('%s: schemaVersion must be 1 or 2' % path)
        for index, entry in enumerate(doc.get('entries', []), 1):
            entry = dict(entry)
            validate_row(entry, require_placement=False)
            if entry.get('host') and not entry.get('placement'):
                if model is None:
                    model = load_model()
                native = [r for d in model['desktops'] if d['id'] == entry.get('desktop')
                          for r in d.get('rows', [])
                          if r['host'] == entry['host'] and r['placement'] == 'native']
                if len(native) == 1 and entry.get('guest') is None:
                    # Inferred on every load from the current model; never written back.
                    entry['placement'] = 'native'
                    entry['_inferred_placement'] = True
                else:
                    entry['_desktop_only'] = True
                    print('%s: entry %d (%s, %s, host %s): missing placement; '
                          'keeping desktop rollup only' %
                          (path, index, entry.get('interaction'), entry.get('desktop'), entry['host']),
                          file=sys.stderr)
            entry.setdefault('campaign', doc.get('campaign', path.stem))
            entry['_file'] = path.as_posix()
            entries.append(entry)
    return entries


def load_releases(paths, model):
    """Stable releases' acceptance records among the coverage files, oldest first.

    A check on a desktop that is no longer tested stays in its release's list and totals,
    marked `dropped`, and colours nothing on the map.
    """
    interactions = {i['id'] for i in model['interactions']}
    dropped = dropped_desktops(model)
    desktops = {d['id'] for d in model['desktops']} | dropped
    releases = []
    for path in map(Path, paths):
        doc = json.loads(path.read_text(encoding='utf-8')) if path.exists() else {}
        if 'release' not in doc:
            continue
        for check in doc['checks']:
            if (check['result'] not in CHECK_RESULTS or check.get('package', 'deb') not in PACKAGES
                    or not interactions.issuperset(check.get('interactions', []))
                    or check.get('desktop', model['desktops'][0]['id']) not in desktops
                    or ('interactions' in check and not {'desktop', 'package'} <= set(check))):
                raise ModelError('%s: check %s does not fit the model' % (path, check['id']))
        checks = [{**{k: v for k, v in c.items() if k != 'interactions'}, 'dropped': True}
                  if c.get('desktop') in dropped else c for c in doc['checks']]
        releases.append({**doc['release'], 'checks': checks})
    return sorted(releases, key=lambda r: r['at'])


def load_runs(paths, model, recorded=()):
    """Rows of the automated runs among the coverage files; like the other loaders it skips a missing file."""
    return automated.load([p for p in paths if Path(p).exists()], model, recorded,
                          lambda rows: evidence_results.current(evidence_results.set_apart(rows)))


def write_coverage(path, campaign, entries):
    path = Path(path)
    if path.exists() and 'checks' in json.loads(path.read_text(encoding='utf-8')):
        raise ModelError("%s holds the results of a stable release or an automated run; record others in another file" % path)
    doc = {'schemaVersion': 2, 'campaign': campaign,
           'entries': [{k: v for k, v in e.items()
                        if not k.startswith('_') and not (k == 'placement' and e.get('_inferred_placement'))}
                       for e in entries]}
    tmp = path.with_suffix(path.suffix + '.tmp')
    tmp.write_text(json.dumps(doc, indent=1, sort_keys=True) + '\n', encoding='utf-8')
    os.replace(tmp, path)


def validate_row(row, require_placement=True):
    if require_placement and row.get('host') and not row.get('placement'):
        raise ModelError('host requires placement')
    if row.get('placement') == 'native' and row.get('guest') is not None:
        raise ModelError('guest cannot be used with native placement')
    for field, choices in (('host', HOSTS), ('placement', PLACEMENTS),
                           ('destination', DESTINATIONS), ('package', PACKAGES),
                           ('functional', FUNCTIONAL), ('visual', VISUAL)):
        if row.get(field) is not None and row[field] not in choices:
            raise ModelError('%s must be one of %s' % (field, ', '.join(choices)))
    if 'review' in row and not isinstance(row['review'], bool):
        raise ModelError('review must be a boolean')
    for field in ('guest', 'review_reason', 'recipe', 'build'):
        if row.get(field) is not None and not isinstance(row[field], str):
            raise ModelError(field + ' must be a string')
    if 'frames' in row:
        if not isinstance(row['frames'], list) or any(
                not isinstance(f, dict) or not isinstance(f.get('label'), str)
                or not isinstance(f.get('path'), str) for f in row['frames']):
            raise ModelError('frames must be objects with label and path strings')


def make_entry(interaction, desktop, package, functional=None, visual=None, receipt=None,
               issue=None, note=None, source='mark', at=None, **metadata):
    if functional is not None and functional not in FUNCTIONAL:
        raise ModelError('functional must be one of ' + ', '.join(FUNCTIONAL))
    if visual is not None and visual not in VISUAL:
        raise ModelError('visual must be one of ' + ', '.join(VISUAL))
    if package not in PACKAGES:
        raise ModelError('package must be one of ' + ', '.join(PACKAGES))
    entry = {'interaction': interaction, 'desktop': desktop, 'package': package, 'source': source,
             'at': at or dt.datetime.now(dt.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')}
    for key, value in (('functional', functional), ('visual', visual), ('receipt', receipt),
                       ('issue', issue), ('note', note)):
        if value not in (None, ''):
            entry[key] = value
    entry.update({k: v for k, v in metadata.items() if k in ROW_FIELDS and v is not None})
    validate_row(entry)
    return entry


def cell_key(entry):
    return tuple(entry.get(k) for k in ('desktop', 'host', 'placement', 'guest'))


def latest_run_entries(entries):
    """Current metadata per cell; only an identified run can supply missing fields."""
    latest = {}
    for entry in sorted(entries, key=lambda e: e.get('at', '')):
        key = (entry['interaction'], cell_key(entry))
        previous = latest.get(key, {})
        same_run = any(entry.get(k) and entry[k] == previous.get(k)
                       for k in ('build', 'receipt'))
        carry = ('build', 'recipe', 'frames')
        # Only a verdict or explicit review update supersedes a same-run request;
        # saved frames alone do not mean anyone reviewed them.
        verdict = entry.get('functional') in FUNCTIONAL or entry.get('visual') in ('reviewed-ok', 'reviewed-wrong')
        if not verdict and entry.get('review') is None:
            carry += ('review', 'review_reason')
        current = {k: previous[k] for k in carry if same_run and k in previous}
        current.update({k: v for k, v in entry.items() if v is not None})
        latest[key] = current
    return list(latest.values())


def latest_per_cell(entries, by_host=False):
    """Newest nonempty verdict per dimension; historical evidence stays available."""
    cells = {}
    for entry in sorted(entries, key=lambda e: e.get('at', '')):
        if by_host and entry.get('_desktop_only'):
            continue
        key = cell_key(entry) if by_host else entry['desktop']
        cell = cells.setdefault(entry['interaction'], {}).setdefault(key, {
            'functional': None, 'visual': None, 'packages': set(), 'receipts': [], 'issues': [], 'notes': []})
        if entry.get('functional'):
            cell['functional'] = entry['functional']
        if entry.get('visual'):
            cell['visual'] = entry['visual']
        cell['packages'].add(entry['package'])
        if entry.get('receipt'):
            cell['receipts'].append(entry['receipt'])
        if entry.get('issue'):
            cell['issues'].append(entry['issue'])
        if entry.get('note'):
            cell['notes'].append(entry['note'])
        if by_host:
            cell.setdefault('destinations', set())
            if entry.get('destination'):
                cell['destinations'].add(entry['destination'])
    if by_host:
        for entry in latest_run_entries(entries):
            if entry.get('_desktop_only'):
                continue
            cells[entry['interaction']][cell_key(entry)].update(
                {k: entry[k] for k in ROW_FIELDS if k != 'destination' and k in entry})
    return cells


def aggregate_functional(states):
    states = [s for s in states if s]
    if not states:
        return 'untested'
    if 'failed' in states:
        return 'failed'
    # A pass without a kept proof adds nothing to the others, and shows only where nothing else has run.
    if 'no-proof' in states:
        states = [s for s in states if s != 'no-proof']
        if not {'passed', 'partial'} & set(states):
            return 'no-proof'
    if all(s == 'passed' for s in states):
        return 'passed'
    if 'blocked' in states and not {'passed', 'partial'} & set(states):
        return 'blocked'
    return 'partial'


def aggregate_visual(states, applies):
    if not applies:
        return 'n/a'
    states = [s for s in states if s]
    if not states:
        return 'none'
    if 'reviewed-wrong' in states:
        return 'reviewed-wrong'
    if all(s == 'reviewed-ok' for s in states):
        return 'reviewed-ok'
    return 'frames'


def build_name(model, build):
    """What a reader can recognise: a release tag, else a short commit."""
    for commit, tag in model.get('builds', {}).items():
        if build and build.startswith(commit):
            return tag
    return 'development build ' + build[:9] if build else 'an earlier build'


def check_state(results):
    """One desktop's state from the checks that used an interaction there; a failure always shows."""
    if 'failed' in results:
        return 'failed'
    if 'passed' not in results:
        return 'no-proof' if 'no-proof' in results else 'not-run'
    return 'partial' if {'not-run', 'no-proof'} & set(results) else 'passed'


OLDER = ('functional', 'builds', 'packages', 'receipts', 'issues', 'notes')


def only_in_part(item, cell):
    """A pass from before the day this interaction's title began to name more (`titleSince`) covers only a part of it."""
    for found in (cell, cell.get('older') or {}):
        if found.get('functional') == 'passed' and all(date < item.get('titleSince', '') for _, date in found['builds']):
            found.update(functional='partial', notes=found['notes'] + ['Passed when the title named less than it does now.'])


def apply_results(model, entries, releases, rows, summary):
    """Lay each stable's results over what was recorded before, and then every automated run that counts today.

    How long an automated result counts is for evidence_results.current to say; a stable ends none.
    A cell with a verdict from the newest stable or from an automated run shows that
    verdict and keeps the one it replaced under `older`. Any other cell keeps its earlier
    verdict, marked `old`. A check that was not run, or a run that couldn't, replaces nothing.
    Pictures come only from the entries, so they keep their own builds and dates.
    """
    recorded = {}
    for entry in sorted(entries, key=lambda e: e.get('at', '')):
        for side in ('functional', 'visual'):
            if entry.get(side):
                # The newest result of each lab host counts, so one desktop can rest on two builds.
                recorded.setdefault((entry['interaction'], entry['desktop'], side), {})[cell_key(entry)] = (
                    build_name(model, entry.get('build')), entry.get('at', '')[:10])
    for iid, item in summary.items():
        for desktop, cell in item['desktops'].items():
            for side, field in (('functional', 'builds'), ('visual', 'visualBuilds')):
                cell[field] = list(dict.fromkeys(recorded.get((iid, desktop, side), {}).values()))
            cell['old'] = True
    failed = {}     # (action, desktop) -> (check, package, scale) -> the check that failed in a stable and in no later one passed
    for release in releases:
        for item in summary.values():
            for cell in item['desktops'].values():
                cell['old'] = True
                cell.pop('checks', None)
        used = {}
        for check in release['checks']:
            for iid in check.get('interactions', []):
                used.setdefault((iid, check['desktop']), []).append(check)
        for (iid, desktop), checks in used.items():
            cells = summary[iid]['desktops']
            before = cells.get(desktop) or {}
            pictures = {k: before.get(k) for k in ('visual', 'visualBuilds')}
            still = failed.setdefault((iid, desktop), {})
            for check in sorted(checks, key=lambda c: c['result'] == 'failed'):
                if check['result'] == 'passed':
                    still.pop(same_check(check), None)
                elif check['result'] == 'failed':
                    still[same_check(check)] = {**check, 'tag': release['tag'], 'at': release['at']}
            state = check_state([c['result'] for c in checks])
            if state == 'not-run':
                cells.setdefault(desktop, {'functional': None, **pictures, 'packages': [], 'receipts': [],
                                           'issues': [], 'notes': [], 'old': True})
                cells[desktop]['checks'] = [c['id'] for c in checks]
                continue
            cells[desktop] = {
                'functional': 'failed' if still else state, **pictures, 'old': False,
                'builds': list(dict.fromkeys((c['tag'], c['at'][:10]) for c in (release, *still.values()))),
                'packages': sorted({c['package'] for c in (*checks, *still.values()) if c['result'] != 'not-run'}), 'receipts': [], 'notes': [],
                'issues': sorted({c['issue'] for c in (*checks, *still.values()) if 'issue' in c}),
                'checks': [c['id'] for c in checks]}
            if before.get('functional'):
                cells[desktop]['older'] = {k: before[k] for k in OLDER}
    apply_automated(releases[-1] if releases else {'checks': []}, rows, summary, failed)
    for item in model['interactions']:
        for cell in summary[item['id']]['desktops'].values():
            only_in_part(item, cell)
    required = [d['id'] for d in model['desktops'] if d.get('required', True)]
    for iid, item in summary.items():
        cells = item['desktops']
        current = {d: c['functional'] for d, c in cells.items() if not c['old']}
        verdicts = current or {d: c['functional'] for d, c in cells.items() if c['functional']}
        item['old'] = bool(verdicts) and not current
        # What failed in a stable and wasn't looked at since still counts beside newer results of other desktops.
        verdicts |= {d: 'failed' for d, c in cells.items() if c['functional'] == 'failed' and failed.get((iid, d))}
        if verdicts:
            # Optional desktops count too: a stable's failure there must not disappear.
            state = aggregate_functional(verdicts.values())
            item['functional'] = 'partial' if state == 'passed' and not all(
                verdicts.get(d, 'no-proof') != 'no-proof' for d in required) else state
        elif any(c.get('checks') for c in cells.values()):
            item['functional'] = 'not-run'
        elif any(c.get('automated') for c in cells.values()):
            item['functional'] = 'couldnt-run'
    return summary


def same_check(check):
    """What two results of one check have in common, whichever stable or run they come from."""
    return check.get('key'), check.get('package'), check.get('scale') or check_scale(check)


def check_scale(check):
    """The display scale in percent that a release check names, else 100."""
    found = re.search(r' at (\d+)%', check.get('on_desktop', ''))
    return int(found.group(1)) if found else 100


def apply_automated(release, rows, summary, failed):
    """Add the automated runs to what the checks of the newest stable said.

    A row takes the place of a release check only for the same check, desktop and package. What
    failed in a stable (`failed`) stays until a run later than that stable gave a result, however many
    stables follow. Every other release check on that desktop still counts, so a pass cannot
    hide a failure it did not look at.
    """
    by_id = {c['id']: c for c in release['checks']}
    facts = automated.newest(
        [{**row, 'interaction': iid} for row in rows for iid in row.get('interactions', [])],
        lambda r: (r['interaction'], r['desktop'], r['package'], r.get('key') or r.get('recipe'), r.get('scale'), r.get('placement')))
    cells = {}
    for (iid, desktop, *_), fact in facts.items():
        cells.setdefault((iid, desktop), []).append(fact)
    for (iid, desktop), found in cells.items():
        cell = summary[iid]['desktops'].setdefault(desktop, {
            'functional': None, 'visual': None, 'builds': [], 'visualBuilds': [], 'packages': [], 'receipts': [],
            'issues': [], 'notes': [], 'old': True})
        cell['automated'] = [{k: v for k, v in f.items() if k not in ('interactions', 'interaction', 'commit')} for f in found]
        real = [f for f in found if f['result'] != 'couldnt-run']
        bare = [f for f in real if f['result'] == 'no-proof']
        if not real or bare == real and cell['functional'] not in (None, 'blocked'):
            continue
        real = [f for f in real if f not in bare] or bare
        replaced = {same_check(f): f['at'] for f in sorted(real, key=lambda f: f['at']) if 'key' in f}
        kept = [c for c in map(by_id.get, cell.get('checks', [])) if c['result'] != 'failed' and same_check(c) not in replaced]
        kept += [c for what, c in failed.get((iid, desktop), {}).items() if real is bare or replaced.get(what, '') < c['at']]
        if cell['old'] and cell['functional']:
            cell['older'] = {k: cell[k] for k in OLDER}
        ran = [c for c in kept if c['result'] != 'not-run']
        cell.update(
            functional=check_state([c['result'] for c in kept + real]), old=False, receipts=[], notes=[],
            builds=list(dict.fromkeys((cell['builds'] if ran and not cell['old'] else []) + [(c['tag'], c['at'][:10]) for c in ran if 'tag' in c]
                                      + [(f['build'], f['at'][:10]) for f in real])),
            packages=sorted({c['package'] for c in ran + real}), issues=sorted({c['issue'] for c in ran + real if 'issue' in c}))


def summarise(model, entries, releases=(), rows=()):
    """Per interaction: per-desktop cells and an aggregate across required desktops."""
    cells = latest_per_cell(entries)
    host_cells = latest_per_cell(entries, by_host=True)
    desktop_only = latest_per_cell([e for e in entries if e.get('_desktop_only')])
    required = [d['id'] for d in model['desktops'] if d.get('required', True)]
    out = {}
    for item in model['interactions']:
        per_desktop = cells.get(item['id'], {})
        applies = interaction_visual(item)
        hosted = host_cells.get(item['id'], {})
        # A newer pass on another builder must not hide this builder's failure.
        for desktop in per_desktop:
            siblings = [c for key, c in hosted.items() if key[0] == desktop]
            unplaced = desktop_only.get(item['id'], {}).get(desktop)
            if unplaced:
                siblings.append(unplaced)
            if any(key[0] == desktop and any(key[1:]) for key in hosted):
                fs, vs = [c['functional'] for c in siblings], [c['visual'] for c in siblings]
                f, v = aggregate_functional(fs), aggregate_visual(vs, applies)
                per_desktop[desktop]['functional'] = ('partial' if f == 'passed' and not all(fs) else f) if any(fs) else None
                per_desktop[desktop]['visual'] = ('frames' if v == 'reviewed-ok' and not all(vs) else v) if any(vs) else None
        # A required desktop without a result for a dimension counts as missing for that
        # dimension, even when it has an entry for the other one.
        functional_states = [per_desktop.get(d, {}).get('functional') for d in required]
        functional = aggregate_functional(functional_states)
        if functional == 'passed' and not all(s not in (None, 'no-proof') for s in functional_states):
            functional = 'partial'
        visual_states = [per_desktop.get(d, {}).get('visual') for d in required]
        visual = aggregate_visual(visual_states, applies)
        if visual == 'reviewed-ok' and not all(visual_states):
            visual = 'frames'
        out[item['id']] = {
            'functional': functional, 'visual': visual,
            'desktops': {d: {**c, 'packages': sorted(c['packages'])} for d, c in per_desktop.items()}}
    return apply_results(model, entries, releases, rows, out)


# -------------------------------------------------------------- catalog

def interaction_captures(item, surface):
    """Explicit state(s) override the surface default; old models need no changes."""
    capture = item.get('capture', surface.get('capture'))
    return capture if isinstance(capture, list) else ([capture] if capture else [])


def surface_captures(surface, items):
    return list(dict.fromkeys(([surface['capture']] if surface.get('capture') else []) +
                             [c for item in items for c in interaction_captures(item, surface)]))


def load_controls(catalog, capture):
    if not catalog or not capture:
        return None
    path = Path(catalog) / (capture + '.controls.json')
    if not path.exists():
        return None
    return json.loads(path.read_text(encoding='utf-8'))


def plain_label(text):
    """A Qt label without mnemonics: `&&` is a literal ampersand, a lone `&` marks a mnemonic."""
    return (text or '').replace('&&', '\0').replace('&', '').replace('\0', '&')


def selectors(item):
    """An interaction's control selectors: `control` may be one string or a list."""
    control = item.get('control')
    if not control:
        return []
    return list(control) if isinstance(control, list) else [control]


def control_matches(control, selector):
    """Selector forms: objectName, `text:LABEL`, `text-glob:LABEL*`, `class:QtClass`, `glob:objectName*`."""
    if selector.startswith('text:'):
        return plain_label(control.get('text')) == selector[5:]
    if selector.startswith('text-glob:'):
        return fnmatch.fnmatchcase(plain_label(control.get('text')), selector[10:])
    if selector.startswith('class:'):
        return control.get('class') == selector[6:]
    if selector.startswith('glob:'):
        return bool(control.get('name')) and fnmatch.fnmatchcase(control['name'], selector[5:])
    return control.get('name') == selector


def match_control(controls, selector):
    """The first control a selector names, or None."""
    if not controls or not selector:
        return None
    for control in controls.get('controls', []):
        if control_matches(control, selector):
            return control
    return None


# Key names Qt reports for the same binding, or platform StandardKey aliases the
# app registers beside the explicit chord (QKeySequence::Undo beside Ctrl+Z).
KEY_ALIASES = {
    'Enter': 'Return', 'Ctrl+Enter': 'Ctrl+Return', 'Ctrl++': 'Ctrl+=', 'Zoom In': 'Ctrl+=', 'Zoom Out': 'Ctrl+-',
    'Undo': 'Ctrl+Z', 'Alt+Backspace': 'Ctrl+Z', 'Redo': 'Ctrl+Shift+Z', 'Alt+Shift+Backspace': 'Ctrl+Shift+Z',
    'Save': 'Ctrl+S', 'Del': 'Delete', 'Backtab': 'Shift+Tab', 'Shift+Backtab': 'Shift+Tab',
}


def canonical_key(key):
    return KEY_ALIASES.get(key, key)


def unmodelled(controls, interactions):
    """Controls and keys the build shows that no interaction (of any surface) claims.

    Claims are global: the main window's chrome appears in every page capture and
    is claimed once, by the shell. Arrow families (`Arrows`, `Ctrl+Arrows`) claim
    the four arrow keys with that modifier.
    """
    claimed_selectors, claimed_keys = [], set()
    for item in interactions:
        claimed_selectors.extend(selectors(item))
        for key in item.get('keys', []):
            if key.endswith('Arrows'):
                prefix = key[:-len('Arrows')]
                claimed_keys.update(prefix + arrow for arrow in ('Left', 'Right', 'Up', 'Down'))
            claimed_keys.add(canonical_key(key))
    missing_controls = []
    for control in controls.get('controls', []) if controls else []:
        name = control.get('name') or ''
        text = plain_label(control.get('text'))
        if control.get('kind') in ('list', 'focusable', 'text-area') and not name:
            continue
        if not name and not text:
            continue
        if any(control_matches(control, selector) for selector in claimed_selectors):
            continue
        missing_controls.append({'name': name, 'text': text, 'kind': control.get('kind'), 'rect': control.get('rect')})
    missing_keys = []
    for binding in controls.get('keys', []) if controls else []:
        keys = binding.get('keys', [])
        if any(canonical_key(key) in claimed_keys for key in keys):
            continue
        missing_keys.append({'keys': ' / '.join(keys), 'text': binding.get('text') or binding.get('name') or ''})
    return missing_controls, missing_keys


# ----------------------------------------------------------------- page

def public_text(text):
    """A result's free text as the page may show it, or None when it looks private."""
    text = re.sub(r'\(distance=([\d.]+), tolerance=[\d.]+\): actual=\S+ reference=\S+', '', text or '').strip()
    return text if text and not PRIVATE.search(text) and not link_keys.find(text) else None


def public_link(path):
    """Evidence a reader can open: a web address or a file of this repository."""
    return path if re.match(r'https://|(docs|tools|tests)/', path or '') and not PRIVATE.search(path) and not link_keys.find(path) else None


def public_cell(cell):
    """A desktop's result without lab paths and lab notes."""
    out = {**cell, 'receipts': list(filter(None, map(public_link, cell['receipts']))),
           'notes': list(filter(None, map(public_text, cell['notes'])))}
    return {**out, 'older': public_cell(cell['older'])} if 'older' in cell else out


def public_review(model, entry):
    """A row that asks for a person's eye, naming its desktop and kind of machine only."""
    row = {k: entry[k] for k in ('interaction', 'desktop', 'package', 'placement', 'destination', 'recipe', 'at') if k in entry}
    frames = [{k: f.get(k) for k in ('label', 'path', 'distance', 'tolerance')} for f in entry.get('frames', []) if public_link(f['path'])]
    return {**row, 'buildName': build_name(model, entry.get('build')), 'frames': frames,
            'review_reason': public_text(entry.get('review_reason')), 'receipt': public_link(entry.get('receipt'))}


def automation(model, entries, releases, rows):
    """How each interaction, and each line of the newest stable's list of checks, is run."""
    rules = automated.read('release/checks.json')['checks']
    plan, (by_interaction, by_check) = automated.plan(model, rules), automated.recipes()
    real = [r for r in rows if r['result'] in ('passed', 'failed') and not r.get('red')]
    red = automated.seen_to_fail(rows)
    ran = {i for r in rows if r['result'] != 'couldnt-run' and not r.get('red') for i in r.get('interactions', [])} | {
        e['interaction'] for e in entries if e.get('recipe') and e.get('functional') in ('passed', 'failed')}
    latest = automated.newest(real, lambda r: tuple(r.get(k) for k in ('key', 'recipe', 'desktop', 'package', 'scale', 'placement'))).values()
    shown = {i for r in latest for i in r.get('interactions', []) if automated.can_fail(r, i, red)}

    def answer(state, why):
        return {'state': state, **({'why': why} if why else {})}
    interactions = {i['id']: answer(*automated.how(
        plan['interactions'].get(i['id'], {}), by_interaction.get(i['id']), i['id'] in ran, i['id'] in shown))
        for i in model['interactions']}
    checks, seen = {}, set()
    for check in releases[-1]['checks'] if releases else ():
        key = check.get('key')
        if check.get('dropped') or key not in plan['checks']:
            continue
        # The release may have used a real and a virtual machine of one desktop; one of them is enough here.
        line = (key, re.sub(r', (physical|virtual) machine$', '', check['on_desktop']), check.get('package'))
        if line in seen:
            continue
        seen.add(line)
        entry, mine = plan['checks'][key], [r for r in rows if r.get('key') == key and r['result'] != 'couldnt-run' and not r.get('red')]
        here = [r for r in mine if all(r.get(k) == check[k] for k in ('desktop', 'package') if k in check)
                and r.get('scale', 100) == check_scale(check)]
        counted = [r for r in here if r in real]
        state, why = automated.how(entry, by_check.get(key), bool(here), bool(counted) and automated.can_fail(counted[-1], key, red))
        if mine and not here:
            state, why = 'script', 'It runs by itself on another desktop, package or display scale, not yet here.'
        checks[check['id']] = {**answer(state, why), 'group': entry['group']}
    results = automated.newest([r for r in rows if 'key' in r], lambda r: (r['key'], r.get('desktop'), r.get('package'), r.get('scale'), r.get('placement')))
    last = {}
    for row in rows:
        if not row.get('red') and 'desktop' in row:  # a check of the update servers has none
            last[row['desktop']] = {k: row[k] for k in ('at', 'build', 'placement')}
    return {'interactions': interactions, 'checks': checks, 'lastRuns': last,
            'results': [{k: v for k, v in r.items() if k not in ('interactions', 'commit')} for r in results.values()]}


def without_proof(entries, releases):
    """These results as the map counts them. Neither format has room for a proof, so a pass in them is not a proven one."""
    def bare(rows, field):
        return [{**row, field: 'no-proof'} if row.get(field) == 'passed' else row for row in rows]
    return bare(entries, 'functional'), [{**release, 'checks': bare(release['checks'], 'result')} for release in releases]


def add_earlier_passes(entries, summary):
    """Note the newest pass of each action and desktop from before the stable releases, so that it stays beside a newer result."""
    for entry in sorted(entries, key=lambda e: e.get('at', '')):
        cell = summary.get(entry['interaction'], {'desktops': {}})['desktops'].get(entry['desktop'])    # None: no longer on the map
        if cell and entry.get('functional'):
            cell.pop('passedBefore', None)
            if entry['functional'] == 'passed':
                cell['passedBefore'] = {'at': entry.get('at', '')[:10], 'package': entry['package']}


def build_page_data(model, entries, catalog, output, embed=False, label='', releases=(), rows=(), recorded_at=None):
    summary = summarise(model, *without_proof(entries, releases), rows)
    add_earlier_passes(entries, summary)
    runs = automation(model, entries, releases, rows)
    by_surface = {}
    for item in model['interactions']:
        by_surface.setdefault(item['surface'], []).append(item)
    captures_dir = Path(output) / 'captures'
    surfaces = []
    for surface in model['surfaces']:
        items = by_surface.get(surface['id'], [])
        states = []
        for capture in surface_captures(surface, items):
            controls = load_controls(catalog, capture)
            image = None
            if catalog and capture:
                source = Path(catalog) / (capture + '.png')
                if source.exists():
                    if embed:
                        image = 'data:image/png;base64,' + base64.b64encode(source.read_bytes()).decode('ascii')
                    else:
                        captures_dir.mkdir(parents=True, exist_ok=True)
                        # Content-hashed name: a changed capture gets a new URL, so a cached
                        # old picture never sits under new hotspots.
                        digest = hashlib.sha256(source.read_bytes()).hexdigest()[:12]
                        name = '%s.%s.png' % (source.stem, digest)
                        shutil.copyfile(source, captures_dir / name)
                        image = 'captures/' + name
            hotspots = []
            for item in items:
                if capture not in interaction_captures(item, surface):
                    continue
                for selector in selectors(item):
                    for control in (controls or {}).get('controls', []):
                        if control_matches(control, selector) and not any(h['interaction'] == item['id'] and h['rect'] == control['rect'] for h in hotspots):
                            hotspots.append({'interaction': item['id'], 'rect': control['rect'], 'text': control.get('text', '')})
            missing_controls, missing_keys = unmodelled(controls, model['interactions'])
            states.append({
                'capture': capture, 'image': image, 'placeholder': surface.get('placeholder'),
                'imageSize': [controls['width'], controls['height']] if controls else None,
                'hotspots': hotspots, 'unmodelledControls': missing_controls,
                'unmodelledKeys': missing_keys, 'hasControls': controls is not None,
            })
        default = states[0] if states else dict(image=None, imageSize=None, hotspots=[],
                                               unmodelledControls=[], unmodelledKeys=[], hasControls=False)
        surfaces.append({**surface, **default, 'captures': states})
    interactions = []
    for item in model['interactions']:
        result = summary[item['id']]
        interactions.append({**item, 'how': runs['interactions'][item['id']], 'visualApplies': interaction_visual(item),
                             **result, 'desktops': {d: public_cell(c) for d, c in result['desktops'].items()}})
    counts = {'total': len(interactions)}
    for state in ('passed', 'partial', 'failed', 'blocked', 'not-run', 'couldnt-run', 'no-proof', 'untested'):
        counts[state] = sum(1 for i in interactions if i['functional'] == state)
    for state in ('frames', 'reviewed-ok', 'reviewed-wrong', 'none'):
        counts['visual-' + state] = sum(1 for i in interactions if i['visual'] == state)
    return {
        'generated': dt.datetime.now(dt.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
        'label': label,
        'release': releases[-1] if releases else None,
        'desktops': [{k: d[k] for k in ('id', 'label', 'required')} for d in model['desktops']],
        'automation': {**{k: runs[k] for k in ('checks', 'lastRuns', 'results')}, 'source': recorded_at},
        'reviews': [public_review(model, e) for e in latest_run_entries(entries) if e.get('review') is True],
        'surfaces': surfaces,
        'interactions': interactions,
        'counts': counts,
    }


def render(data, template_path=TEMPLATE_PATH):
    template = Path(template_path).read_text(encoding='utf-8')
    # No "<" at all: "</script" and "<!--<script" in a text would both change where the data ends.
    payload = json.dumps(data, separators=(',', ':')).replace('<', '\\u003c')
    return template.replace('/*__DATA__*/null', payload).replace('__GENERATED__', html.escape(data['generated'])) \
        .replace('__LABEL__', html.escape(data.get('label') or ''))


def front_page(data, output):
    """The text of the front page, or None with a warning. Nothing wrong with it may stop a nightly."""
    try:
        from tools.lab.surface_map.towers import build as towers
        return towers.page(data, output)
    except Exception as error:
        evidence_results.warn('the front page could not be drawn, so the detailed map takes its place: %s: %s' % (type(error).__name__, error))
        return None


def refuse_link_keys(texts):
    """Better no new map than one with a link that gives access by itself."""
    for name, text in texts.items():
        if found := link_keys.find(text):
            raise automated.ResultError('%s would hold %s, so nothing was written' % (name, ', '.join(found)))


def build(args):
    model = load_model(args.model)
    entries = load_coverage(args.coverage, model)
    output = Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    recorded, source = evidence_results.load(args.results, model) if getattr(args, 'results', None) else ((), None)
    if source and getattr(args, 'rules', ''):
        source = {**source, 'rules': args.rules}
    data = build_page_data(model, entries, args.catalog, output, embed=args.embed, label=getattr(args, 'label', '') or '',
                           releases=load_releases(args.coverage, model), rows=load_runs(args.coverage, model, recorded), recorded_at=source)
    detailed, index = render(data), getattr(args, 'index', False)
    texts = {'map.json': json.dumps(data, indent=1, sort_keys=True), 'details.html' if index else 'map.html': detailed}
    refuse_link_keys(texts)     # before the front page is drawn: when that fails, the detailed map takes its place
    if index:
        texts['index.html'] = front_page(data, output) or detailed
        refuse_link_keys(texts)
    for name, text in texts.items():
        (output / name).write_text(text, encoding='utf-8')
    page = output / ('index.html' if index else 'map.html')
    if getattr(args, 'open', False) and not getattr(args, '_opened', False):
        open_in_browser(page)
        args._opened = True
    return data


def open_in_browser(path):
    """Open the page in the desktop's browser; file:// is enough, nothing is served."""
    import subprocess
    import webbrowser
    url = Path(path).resolve().as_uri()
    try:
        subprocess.Popen(['xdg-open', url], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except OSError:
        webbrowser.open(url)


def watch(args):
    """Rebuild whenever a coverage file, the model or the catalog changes. Polling, no daemon."""
    tracked = [Path(args.model), TEMPLATE_PATH] + [Path(p) for p in args.coverage]
    if args.catalog:
        tracked.append(Path(args.catalog) / 'manifest.json')

    def stamp():
        return tuple((p.stat().st_mtime_ns if p.exists() else None) for p in tracked)

    last = None
    while True:
        current = stamp()
        if current != last:
            try:
                data = build(args)
                counts = data['counts']
                print('%s rebuilt: %d interactions, %d passed, %d partial, %d failed, %d untested' % (
                    data['generated'], counts['total'], counts['passed'], counts['partial'],
                    counts['failed'], counts['untested']), flush=True)
            except (ModelError, automated.ResultError, json.JSONDecodeError) as error:
                print('not rebuilt: %s' % error, file=sys.stderr, flush=True)
            last = current
        time.sleep(args.interval)


# -------------------------------------------------------------- receipts

def classify_receipt(doc):
    """Which lab driver wrote this receipt, from its content alone."""
    if not isinstance(doc, dict):
        return None
    if doc.get('scenario') == 'edit-region-independent-paste' and isinstance(doc.get('checks'), dict):
        return 'edit_acceptance'
    if doc.get('scenario') == 'mcp-editor-e2e' and isinstance(doc.get('checks'), dict):
        return 'mcp_editor_e2e'
    if doc.get('scenario') == 'editor-tools-1362' and isinstance(doc.get('checks'), dict):
        return 'editor_tools_check'
    if 'testId' in doc and str(doc.get('scenario', '')).endswith('-independent-paste'):
        return 'lab_run'
    if 'protocolPassed' in doc and ('coverage' in doc or 'witnesses' in doc):
        return 'tray_progress'
    if 'driverSha256' in doc and 'command' in doc:
        return 'native_acceptance'
    if isinstance(doc.get('rounds'), list) and 'builds' in doc:
        return 'record_run'
    if isinstance(doc.get('interactions'), list):
        return 'surface_map'
    return None


def import_receipt(model, path, desktop=None, package=None):
    """Coverage entries for one receipt file, through the model's receipt mapping."""
    path = Path(path)
    doc = json.loads(path.read_text(encoding='utf-8'))
    source = classify_receipt(doc)
    if source is None:
        raise ModelError('%s: not a receipt this importer knows' % path)
    if source != 'surface_map' and (desktop is None or package is None):
        raise ModelError('legacy receipts require --desktop and --package')
    mapping = model.get('receipts', {}).get(source, {})
    at = doc.get('finishedAt') or doc.get('at') or dt.datetime.fromtimestamp(
        path.stat().st_mtime, dt.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')
    entries = []
    if source in ('edit_acceptance', 'mcp_editor_e2e', 'editor_tools_check'):
        frames = 'frames' if doc.get('witnesses') and source == 'edit_acceptance' else None
        for check, result in doc.get('checks', {}).items():
            for target in mapping.get('checks.' + check, []):
                ok = result.get('ok') if isinstance(result, dict) else bool(result)
                entries.append(make_entry(target, desktop, package, 'passed' if ok else 'failed', frames,
                                          path.as_posix(), source=source, at=at))
    elif source == 'lab_run':
        scenario = str(doc.get('scenario', ''))[:-len('-independent-paste')]
        state = 'passed' if doc.get('ok') else 'failed'
        for target in mapping.get('scenario:' + scenario, []):
            entries.append(make_entry(target, desktop, package, state, 'frames' if doc.get('witness') else None,
                                      path.as_posix(), source='lab_run', at=at))
    elif source == 'tray_progress':
        passed = doc.get('protocolPassed')
        state = 'passed' if passed else 'failed'
        for target in mapping.get('protocolPassed', []):
            entries.append(make_entry(target, desktop, package, state, 'frames', path.as_posix(),
                                      source='tray_progress', at=at))
        coverage = doc.get('coverage') or {}
        for scenario in (coverage.keys() if isinstance(coverage, dict) else coverage):
            for target in mapping.get('scenario:' + str(scenario), []):
                entries.append(make_entry(target, desktop, package, state, 'frames', path.as_posix(),
                                          source='tray_progress', at=at))
        for item in doc.get('attention', []) or []:
            opened = item.get('openedBy')
            if not opened:
                continue
            blocked = opened != 'visible-menu'
            for target in mapping.get('attention:' + opened, []):
                entries.append(make_entry(target, desktop, package, 'blocked' if blocked else state, 'frames',
                                          path.as_posix(), note='opened through the D-Bus fallback' if blocked else None,
                                          source='tray_progress', at=at))
    elif source == 'native_acceptance':
        command = str(doc.get('command') or '')
        result = doc.get('result') if isinstance(doc.get('result'), dict) else {}
        candidates = {command}
        if result.get('action'):
            candidates.add(command + ' ' + str(result['action']))
        if isinstance(doc.get('argv'), list):
            candidates.add(' '.join(str(a) for a in doc['argv']))
        ok = bool(doc.get('ok')) and not doc.get('error')
        for candidate in candidates:
            for target in mapping.get('command:' + candidate, []):
                entries.append(make_entry(target, desktop, package, 'passed' if ok else 'failed', None,
                                          path.as_posix(), source='native_acceptance', at=at))
    elif source == 'record_run':
        rounds = doc.get('rounds') or []
        ok = bool(rounds) and not doc.get('error') and all(not r.get('error') for r in rounds)
        for target in mapping.get('rounds', []):
            entries.append(make_entry(target, desktop, package, 'passed' if ok else 'failed',
                                      'frames' if any(r.get('frame') for r in rounds) else None,
                                      path.as_posix(), source='record_run', at=at))
    elif source == 'surface_map':
        # A driver that already speaks this tool's language.
        for row in doc['interactions']:
            row_desktop, row_package = row.get('desktop') or desktop, row.get('package') or package
            if row_desktop not in {d['id'] for d in model['desktops']}:
                raise ModelError('unknown desktop %s' % row_desktop)
            if row['interaction'] not in {i['id'] for i in model['interactions']}:
                raise ModelError('unknown interaction %s' % row['interaction'])
            entries.append(make_entry(row['interaction'], row_desktop, row_package,
                                      row.get('functional'), row.get('visual'), row.get('receipt', path.as_posix()),
                                      row.get('issue'), row.get('note'), source=row.get('source', 'driver'), at=row.get('at') or at,
                                      **{k: row[k] for k in ROW_FIELDS if k in row}))
    return entries


def do_import(args):
    model = load_model(args.model)
    existing = load_coverage([args.coverage], model)
    campaign = args.campaign or (existing[0]['campaign'] if existing else Path(args.coverage).stem)
    added = []
    for receipt in args.receipts:
        added.extend(import_receipt(model, receipt, args.desktop, args.package))
    if not added:
        print('no interactions mapped; check model receipts for these receipt kinds', file=sys.stderr)
        return 1
    write_coverage(args.coverage, campaign, existing + added)
    print('%d entries added to %s' % (len(added), args.coverage))
    return 0


def do_mark(args):
    model = load_model(args.model)
    ids = {i['id'] for i in model['interactions']}
    desktops = {d['id'] for d in model['desktops']}
    if args.interaction not in ids:
        raise ModelError('unknown interaction %s' % args.interaction)
    if args.desktop not in desktops:
        raise ModelError('unknown desktop %s; known: %s' % (args.desktop, ', '.join(sorted(desktops))))
    if not args.functional and not args.visual and not args.review_reason:
        raise ModelError('give --functional, --visual and/or --review-reason')
    existing = load_coverage([args.coverage], model)
    campaign = args.campaign or (existing[0]['campaign'] if existing else Path(args.coverage).stem)
    entry = make_entry(args.interaction, args.desktop, args.package, args.functional, args.visual,
                       args.receipt, args.issue, args.note, host=args.host, placement=args.placement,
                       guest=args.guest, destination=args.destination,
                       review=True if args.review_reason else None, review_reason=args.review_reason)
    write_coverage(args.coverage, campaign, existing + [entry])
    print(json.dumps(entry))
    return 0


def checklist(args):
    model = load_model(args.model)
    entries = load_coverage(args.coverage, model)
    summary = summarise(model, *without_proof(entries, load_releases(args.coverage, model)), load_runs(args.coverage, model))
    required = [d for d in model['desktops'] if d.get('required', True)]
    if args.desktop:
        required = [d for d in required if d['id'] == args.desktop]
    surfaces = {s['id']: s for s in model['surfaces']}
    drivers = drivers_by_interaction(model)
    lines = ['# Surface map checklist', '']
    for desktop in required:
        rows = []
        for item in model['interactions']:
            cell = summary[item['id']]['desktops'].get(desktop['id'], {})
            functional = cell.get('functional') or 'untested'
            visual = cell.get('visual') or ('n/a' if not interaction_visual(item) else 'none')
            if cell.get('old') and cell.get('functional'):
                functional += ' on ' + ' and '.join(build for build, _ in cell['builds'])
            if functional == 'passed' and visual in ('reviewed-ok', 'n/a'):
                continue
            rows.append('- [ ] %s · %s (%s) — functional: %s, visual: %s%s' % (
                surfaces[item['surface']]['label'], item['label'], item['kind'], functional, visual,
                ' · driver: ' + ', '.join(drivers[item['id']]) if drivers.get(item['id']) else ' · manual'))
        lines += ['## %s (%d open)' % (desktop['label'], len(rows)), ''] + (rows or ['- nothing open']) + ['']
    text = '\n'.join(lines)
    if args.output:
        Path(args.output).write_text(text, encoding='utf-8')
    else:
        print(text)
    return 0


def check(args):
    model = load_model(args.model)
    print('model ok: %d desktops, %d surfaces, %d interactions' % (
        len(model['desktops']), len(model['surfaces']), len(model['interactions'])))
    unlisted = automated.unlisted(automated.recipes()[1], automated.plan(model, automated.read('release/checks.json')['checks']))
    if unlisted:
        print('automation.json has no such check, or does not list all its recipes under "recipes": ' + ', '.join(unlisted), file=sys.stderr)
        return 1
    coverage = sorted((HERE / 'coverage').glob('[0-9]*.json'))
    print('results ok: %d stable releases, %d results of automated runs' % (
        len(load_releases(coverage, model)), len(automated.load(coverage, model))))
    if args.catalog:
        # putgd-ui-catalog always finishes by writing manifest.json; without it the run did
        # not complete (or this is not a catalog), so nothing below can be trusted.
        manifest = Path(args.catalog) / 'manifest.json'
        if not manifest.is_file():
            print('not a complete putgd-ui-catalog output (no manifest.json): ' + args.catalog, file=sys.stderr)
            return 1
        meta = json.loads(manifest.read_text(encoding='utf-8'))
        if meta.get('kind') != 'synthetic-ui-catalog' or not meta.get('captures'):
            print('catalog manifest lists no captures: ' + args.catalog, file=sys.stderr)
            return 1
        # Every capture the producer declares with a controls sidecar must have it: without the
        # sidecar, selector validation and hotspots silently disappear for that capture.
        lost = [c['controls'] for c in meta['captures'] if c.get('controls')
                and not (Path(args.catalog) / c['controls']).is_file()]
        if lost:
            print('declared controls files missing from catalog: ' + ', '.join(lost), file=sys.stderr)
            return 1
        platform = meta.get('platform')
        missing = sorted({c for s in model['surfaces']
                          for c in surface_captures(s, [i for i in model['interactions'] if i['surface'] == s['id']])
                          if not (Path(args.catalog) / (c + '.png')).exists()})
        # Only the documented offscreen-only synthetic states may be absent, and only from a
        # native (PUTGD_CATALOG_HANDSHAKE) catalog; the map shows them as placeholders.
        allowed = OFFSCREEN_ONLY_CAPTURES if platform != 'offscreen' else set()
        unexpected = [c for c in missing if c not in allowed]
        if unexpected:
            print('captures missing from the %s catalog: %s' % (platform, ', '.join(unexpected)), file=sys.stderr)
            return 1
        if missing:
            print('offscreen-only captures not in this %s catalog (placeholders): %s' % (platform, ', '.join(missing)))
        # A control missing from the surface's own capture but present in another
        # state is fine (no hotspot, listed as an action); one found nowhere is drift.
        everywhere = [json.loads(p.read_text(encoding='utf-8')) for p in sorted(Path(args.catalog).glob('*.controls.json'))]
        elsewhere, nowhere = [], []
        for surface in model['surfaces']:
            for item in model['interactions']:
                if item['surface'] != surface['id']:
                    continue
                states = interaction_captures(item, surface)
                controls = [load_controls(args.catalog, c) for c in states]
                if 'capture' in item and selectors(item):
                    absent = [name for name, inventory in zip(states, controls) if inventory is None and name not in allowed]
                    if absent:
                        nowhere.append(item['id'] + ': missing controls for ' + ', '.join(absent))
                if not any(c is not None for c in controls):
                    continue
                for selector in selectors(item):
                    if any(match_control(c, selector) for c in controls):
                        continue
                    if 'capture' not in item and any(match_control(other, selector) for other in everywhere):
                        elsewhere.append('%s -> %s' % (item['id'], selector))
                    else:
                        nowhere.append('%s -> %s' % (item['id'], selector))
        if elsewhere:
            print('controls only in other states (no hotspot): ' + ', '.join(elsewhere))
        if nowhere:
            print('controls found in no capture:\n  ' + '\n  '.join(nowhere), file=sys.stderr)
            return 1
        print('catalog ok: %d captures with controls' % len(everywhere))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--model', default=str(MODEL_PATH))
    sub = parser.add_subparsers(dest='command', required=True)

    p = sub.add_parser('build', help='write map.html and map.json')
    p.add_argument('--catalog', help='putgd-ui-catalog output directory')
    p.add_argument('--coverage', nargs='*', default=[], help='campaign coverage files')
    p.add_argument('--results', help='results of automated runs that evidence_results.py fetched; bad ones are skipped with a warning')
    p.add_argument('--output', required=True)
    p.add_argument('--embed', action='store_true', help='inline the pictures (one portable file)')
    p.add_argument('--open', action='store_true', help='open the page in the browser after building')
    p.add_argument('--label', default='', help='what this map describes, shown in the header (a nightly tag)')
    p.add_argument('--rules', default='', help='the commit whose rules and signatures judged the results; map.json names it')
    p.add_argument('--index', action='store_true', help='for a web root: the front page as index.html and this map as details.html')
    p.add_argument('--watch', action='store_true', help='rebuild when the inputs change')
    p.add_argument('--interval', type=float, default=2.0)

    p = sub.add_parser('mark', help='record a manual result')
    p.add_argument('interaction')
    p.add_argument('--coverage', required=True)
    p.add_argument('--campaign')
    p.add_argument('--desktop', required=True)
    p.add_argument('--package', required=True, choices=PACKAGES)
    p.add_argument('--functional', choices=FUNCTIONAL)
    p.add_argument('--visual', choices=VISUAL)
    p.add_argument('--receipt')
    p.add_argument('--issue', type=int)
    p.add_argument('--note')
    p.add_argument('--host', choices=HOSTS)
    p.add_argument('--placement', choices=PLACEMENTS)
    p.add_argument('--guest')
    p.add_argument('--destination', choices=DESTINATIONS)
    p.add_argument('--review-reason')

    p = sub.add_parser('import', help='map lab receipts onto interactions')
    p.add_argument('receipts', nargs='+')
    p.add_argument('--coverage', required=True)
    p.add_argument('--campaign')
    p.add_argument('--desktop', help='fallback for receipts without a desktop')
    p.add_argument('--package', choices=PACKAGES, help='fallback for receipts without a package')

    p = sub.add_parser('checklist', help='what is still open, per desktop, as markdown')
    p.add_argument('--coverage', nargs='*', default=[])
    p.add_argument('--desktop')
    p.add_argument('--output')

    p = sub.add_parser('check', help='validate the model, and the catalog against it')
    p.add_argument('--catalog')

    args = parser.parse_args(argv)
    try:
        if args.command == 'build':
            if args.watch:
                watch(args)
                return 0
            data = build(args)
            counts = data['counts']
            print('%s/%s: %d interactions, %d passed, %d partial, %d failed, %d blocked, %d without a kept proof, %d untested' % (
                args.output, 'index.html' if args.index else 'map.html', counts['total'], counts['passed'], counts['partial'], counts['failed'],
                counts['blocked'], counts['no-proof'], counts['untested'] + counts['not-run'] + counts['couldnt-run']))
            return 0
        if args.command == 'mark':
            return do_mark(args)
        if args.command == 'import':
            return do_import(args)
        if args.command == 'checklist':
            return checklist(args)
        if args.command == 'check':
            return check(args)
    except (ModelError, automated.ResultError) as error:
        print('error: %s' % error, file=sys.stderr)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main())
