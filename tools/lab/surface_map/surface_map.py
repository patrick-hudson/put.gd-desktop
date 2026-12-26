#!/usr/bin/env python3
"""Surface map: every surface and interaction of put.gd, with the results of its automated tests.

  surface_map.py build --catalog DIR --coverage FILE... --output DIR [--results DIR] [--label TEXT] [--index] [--open] [--watch]
  surface_map.py check [--catalog DIR]

The inventory is `model.json` beside this file: desktops, surfaces and interactions
(buttons, menu items, keys, global shortcuts, CLI/MCP entries, OS events, edges
between surfaces). Pictures and hotspot rectangles come from a `putgd-ui-catalog`
output directory (`*.controls.json`). An interaction shows only what automated runs
(`automated.py`) say today. The checks of the newest stable release
(`release_checks.py`) are a list of their own. The older records in `coverage/`
stay in the repository, and nothing reads them. The page is a single offline HTML
file next to copies of the captures it shows. Nothing here touches a desktop, a
resident or a network.

The page is public: it names no lab machine, and shows no text of a result that looks private.
"""
import argparse
import base64
import datetime as dt
import fnmatch
import hashlib
import html
import json
from pathlib import Path
import re
import shutil
import sys
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT))
from tools.lab.surface_map import automated, evidence_results, link_keys, proven  # noqa: E402
from tools.lab.surface_map.release_checks import dropped_desktops  # noqa: E402

MODEL_PATH = HERE / 'model.json'
TEMPLATE_PATH = HERE / 'surface_map.html'

KINDS = ('button', 'menu-item', 'field', 'key', 'shortcut', 'gesture', 'state', 'cli', 'mcp', 'event', 'edge')
PACKAGES = ('deb', 'rpm', 'appimage', 'arch', 'nix', 'source')
CHECK_RESULTS = ('passed', 'failed', 'not-run')
# What automated runs say, the one that decides first. `elsewhere` is a pass whose test was shown to catch the fault on another desktop.
RESULTS = ('failed', 'passed', 'elsewhere', 'couldnt-run')
FIRST_BUILD = 'v26.1221.9027'     # what an older build did says nothing about the app of today, so it isn't shown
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
            if not row.get('host') or not row.get('placement'):
                problems.append(desktop['id'] + ': rows need host and placement')
    if desktops & {d['id'] for d in model.get('droppedDesktops', [])}:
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


# -------------------------------------------------------------- results


def load_releases(paths, model):
    """Stable releases' acceptance records among the coverage files, oldest first.

    A check on a desktop that is no longer tested stays in its release's list and totals,
    marked `dropped`.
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
    """(rows, open failures) of the automated runs among the coverage files; like the other loaders it skips a missing file."""
    failures = []

    def keep(rows):
        rows = evidence_results.set_apart(rows)
        failures.extend(evidence_results.open_failures(rows))
        return evidence_results.current(rows)
    return automated.load([p for p in paths if Path(p).exists()], model, recorded, keep), failures


def check_scale(check):
    """The display scale in percent that a release check names, else 100."""
    found = re.search(r' at (\d+)%', check.get('on_desktop', ''))
    return int(found.group(1)) if found else 100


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


def automation(model, releases, rows):
    """How each interaction, and each line of the newest stable's list of checks, is run."""
    rules = automated.read('release/checks.json')['checks']
    plan, (by_interaction, by_check) = automated.plan(model, rules), automated.recipes()
    ran = {i for r in rows if r['result'] != 'couldnt-run' and not r.get('red') for i in r.get('interactions', [])}

    def answer(state, why):
        return {'state': state, **({'why': why} if why else {})}
    interactions = {i['id']: answer(*automated.how(
        plan['interactions'].get(i['id'], {}), by_interaction.get(i['id']), i['id'] in ran))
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
        state, why = automated.how(entry, by_check.get(key), bool(here))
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


def verdict(results):
    """What several results say together. A failure always shows, and a pass of one place is a pass."""
    return next((state for state in RESULTS if state in results), 'untested')


def summarise(model, rows):
    """Each interaction with what the automated runs say of it, on every desktop where one ran."""
    out = {i['id']: {'functional': 'untested', 'desktops': {}} for i in model['interactions']}
    facts = automated.newest(
        [{**row, 'interaction': iid} for row in rows for iid in row.get('interactions', [])],
        lambda r: (r['interaction'], r['desktop'], r['package'], r.get('key') or r.get('recipe'), r.get('scale'), r.get('placement')))
    for (iid, desktop, *_), fact in facts.items():
        out[iid]['desktops'].setdefault(desktop, {'automated': []})['automated'].append(
            {k: v for k, v in fact.items() if k not in ('interactions', 'interaction', 'commit')})
    for item in out.values():
        for cell in item['desktops'].values():
            cell['functional'] = verdict({automated.state(r) for r in cell['automated']})
        found = {c['functional'] for c in item['desktops'].values()}
        # It has passed if there is a desktop where it passed and nothing of it failed. A failure on another one is said beside it.
        item.update(functional=verdict(found), passed=next((s for s in ('passed', 'elsewhere') if s in found), ''))
    return out


def of_today(build):
    return automated.order(build) >= automated.order(FIRST_BUILD)


def places_without(recipes, not_here):
    """desktop -> why an action or a check with these RECIPES has nothing to look at there. Not where another one of them still has. The
    recipes of hyprland.py are about nothing but Hyprland."""
    found = {}
    for entry in (e for e in not_here if e['recipe'] in recipes):
        desktop, package = entry['desktop'], entry.get('package')
        without = {e['recipe'] for e in not_here if e['desktop'] == desktop and e.get('package') in (None, package)}
        if all(r in without or r.startswith('hyprland.') and 'hyprland' not in desktop for r in recipes):
            note, notes = {'why': entry['notHere'], **({'package': package} if package else {})}, found.setdefault(desktop, [])
            notes += [note] if note not in notes else []
    return found


def say_with(model, rows):
    """The rows, whose passes also say what people have to install themselves for them. A failure says enough without it."""
    plan, surface = automated.read('automation.json'), {i['id']: i['surface'] for i in model['interactions']}
    surfaces = {recipe: {surface[name] for name in names if name in surface} for recipe, names in automated.claims().items()}

    def said(row):
        # The result of a check that several recipes prove together names none of them.
        recipes = [row['recipe']] if 'recipe' in row else plan['checks'].get(row.get('key'), {}).get('recipes', ())
        return [e['with'] for e in plan['with'] if ('desktops' not in e or row.get('desktop') in e['desktops'])
                and any(r in e.get('recipes', ()) or e.get('surface') in surfaces.get(r, ()) for r in recipes)]
    return [{**row, 'sentence': '; '.join([*filter(None, [row.get('sentence', '').rstrip('.')]), *more])} if row['result'] == 'passed' and (more := said(row)) else row
            for row in rows]


def check_warnings(failures):
    """The latest open attempt per check and place, separate from the release and automated results."""
    keys, found = automated.public_names()['key'], {}
    where = 'desktop', 'package', 'scale', 'placement'
    for row in sorted(failures, key=lambda r: (r['at'], bool(r.get('issue')))):
        # open_failures leaves only the names still open. Two checks can use the same action.
        for key in row.get('interactions', ()):
            if key in keys:
                place = tuple(map(row.get, where))
                found.setdefault(key, {})[place] = {k: row[k] for k in (*where, 'build', 'at', 'issue') if k in row}
    return {key: list(places.values()) for key, places in found.items()}


def build_page_data(model, catalog, output, embed=False, label='', releases=(), rows=(), recorded_at=None, failures=()):
    """FAILURES: as evidence_results.open_failures finds them."""
    # A result that isn't proven, or was taken back, is on the map again once a new run proves it.
    open_, today = [f for f in failures if of_today(f['build'])], [row for row in rows if of_today(row['build'])]
    if open_:
        named = sorted({'%s on %s' % (r.get('recipe') or r.get('key') or ', '.join(r['interactions']), r.get('desktop', 'no single desktop'))
                        for r in open_})
        evidence_results.warn('Unconfirmed failures excluded from result totals: ' + '; '.join(named))
    rows = [{k: v for k, v in row.items() if k != 'shownOn' or not automated.shown_here(row)} for row in today if row['result'] != 'no-proof']
    not_here, rows = proven.not_here(rows, open_)
    rows = say_with(model, proven.with_limits(rows))
    summary, runs = summarise(model, rows), automation(model, releases, rows)
    of_actions, of_checks = automated.recipes() if not_here else ({}, {})
    of_guests = {}      # an action that only checks in guests show
    for check, names in automated.of_the_guests() if not_here else ():
        for name in names:
            of_guests.setdefault(name, []).append(check)
    for name in summary:
        if places := places_without(of_actions.get(name) or of_guests.get(name, ()), not_here):
            summary[name]['notHere'] = places
    for row in open_:       # open_failures has already ruled out a later pass of the same check in the same place
        for name in row.get('interactions', ()):
            if name in summary and 'desktop' in row:
                said = summary[name].setdefault('unexplained', {})
                said[row['desktop']] = said.get(row['desktop']) or row.get('issue')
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
        interactions.append({**item, 'how': runs['interactions'][item['id']], **summary[item['id']]})
    counts = {'total': len(interactions)}
    for state in (*RESULTS, 'untested'):
        counts[state] = sum(1 for i in interactions if i['functional'] == state)
    desktops = [{k: d[k] for k in ('id', 'label', 'required')} for d in model['desktops']]
    containers = {r.get('desktop') for r in (*rows, *open_) if r.get('placement') == 'container' and not r.get('red')}
    desktops.extend(dict(id=name, label=label, required=False, containerOnly=True)
                    for name, label in automated.container_desktops(model).items() if name in containers)
    return {
        'generated': dt.datetime.now(dt.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
        'label': label,
        'release': releases[-1] if releases else None,
        'desktops': desktops,
        'automation': {**{k: runs[k] for k in ('checks', 'lastRuns', 'results')}, 'source': recorded_at},
        # Said on the sheet of a check: some, like the one of GNOME's login, belong to no action.
        'checksNotHere': {key: places for key, recipes in of_checks.items() if (places := places_without(recipes, not_here))},
        'checksUnexplained': check_warnings(open_),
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
    output = Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    recorded, source, failures = evidence_results.load(args.results, model) if getattr(args, 'results', None) else ((), None, [])
    rows, more = load_runs(args.coverage, model, recorded)
    if source and getattr(args, 'rules', ''):
        source = {**source, 'rules': args.rules}
    data = build_page_data(model, args.catalog, output, embed=args.embed, label=getattr(args, 'label', '') or '',
                           releases=load_releases(args.coverage, model), rows=rows, recorded_at=source, failures=failures + more)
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
                print('%s rebuilt: %d interactions, %d passed, %d failed, %d untested' % (
                    data['generated'], counts['total'], counts['passed'], counts['failed'], counts['untested']), flush=True)
            except (ModelError, automated.ResultError, json.JSONDecodeError) as error:
                print('not rebuilt: %s' % error, file=sys.stderr, flush=True)
            last = current
        time.sleep(args.interval)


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
    p.add_argument('--coverage', nargs='*', default=[], help='records of stable releases and results of automated runs')
    p.add_argument('--results', help='results of automated runs that evidence_results.py fetched; bad ones are skipped with a warning')
    p.add_argument('--output', required=True)
    p.add_argument('--embed', action='store_true', help='inline the pictures (one portable file)')
    p.add_argument('--open', action='store_true', help='open the page in the browser after building')
    p.add_argument('--label', default='', help='what this map describes, shown in the header (a nightly tag)')
    p.add_argument('--rules', default='', help='the commit whose rules and signatures judged the results; map.json names it')
    p.add_argument('--index', action='store_true', help='for a web root: the front page as index.html and this map as details.html')
    p.add_argument('--watch', action='store_true', help='rebuild when the inputs change')
    p.add_argument('--interval', type=float, default=2.0)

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
            print('%s/%s: %d interactions, %d passed, %d failed, %d couldn\'t run, %d untested' % (
                args.output, 'index.html' if args.index else 'map.html', counts['total'], counts['passed'], counts['failed'],
                counts['couldnt-run'], counts['untested']))
            return 0
        if args.command == 'check':
            return check(args)
    except (ModelError, automated.ResultError) as error:
        print('error: %s' % error, file=sys.stderr)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main())
