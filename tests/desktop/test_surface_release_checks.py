"""The public map must not show a stable release's result as better, newer or more private than it is."""
from collections import Counter
import json
import os
import re
import shutil
from struct import pack
import subprocess
import sys
import threading
from unittest import mock
import zlib

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.surface_map import automated, evidence_results, proven, release_checks, surface_map
from tools.lab.surface_map.towers import build as towers

MODEL = surface_map.load_model()
RECORDS = sorted((surface_map.HERE / 'coverage').glob('*-v[0-9]*.json'))
TAG = 'v1.2.3'
THEME, OTHER = 'settings.theme', 'settings.update-toggle'
MINT, FEDORA = 'mint-cinnamon-x11', 'fedora-gnome-wayland'
BARE, REPAIRED = 'Nobody kept the picture.', 'It was repaired later.'


def record(*rows):
    counts = {}
    rows = [{'id': n, 'profile': 'updates', 'requirement': requirement, 'desktop': 'x', 'status': status, 'issue': issue}
            for n, (requirement, status, issue) in enumerate(rows)]
    for row in rows:
        counts[row['status']] = counts.get(row['status'], 0) + 1
    return {'tag': TAG, 'rows': rows, 'counts': counts, 'publicationDecision': {'time': '2026-12-21T00:00:00Z'}}


KNOWN = {'areas': {'updates': ['Updates', 'deb']}, 'desktops': {'x': ['Mint', MINT, None]},
         'checks': [{'profile': 'updates', 'starts': 'Theme and updates', 'title': 'Theme', 'on': [THEME, OTHER]}]}


def test_a_failed_check_colours_only_what_its_issue_broke():
    doc = record(('Theme and updates', 'failed', 'https://github.com/putgd/put.gd-desktop/issues/7'))
    warnings = []
    unplaced = release_checks.convert(doc, KNOWN, {}, MODEL, warnings.append)['checks'][0]
    assert 'interactions' not in unplaced and unplaced['issue'] == 7 and warnings
    placed = release_checks.convert(doc, KNOWN, {'failures': {'7': [THEME]}}, MODEL)['checks'][0]
    assert placed['interactions'] == [THEME]


@pytest.mark.parametrize('text', ['/home/someone/run.log', '~/work/run', 'root@host.example', '10.0.0.7', 's3://bucket', 'on m74'])
def test_private_text_stops_the_conversion(text):
    doc = release_checks.convert(record((text, 'passed', None)), KNOWN, {}, MODEL)
    with pytest.raises(release_checks.RecordError):
        release_checks.dump(doc)


@pytest.mark.parametrize('path', RECORDS, ids=lambda p: p.stem)
def test_committed_records_add_up_and_hold_only_public_fields(path):
    doc = json.loads(path.read_text(encoding='utf-8'))
    results = [c['result'] for c in doc['checks']]
    assert {r: results.count(r) for r in doc['release']['counts']} == doc['release']['counts']
    assert sum(doc['release']['counts'].values()) == len(results) == len({c['id'] for c in doc['checks']})
    assert set().union(*doc['checks']) <= {'id', 'key', 'area', 'check', 'on_desktop', 'result', 'package', 'issue',
                                           'build', 'desktop', 'interactions'}
    assert not release_checks.PRIVATE.search(path.read_text(encoding='utf-8'))
    assert all(re.fullmatch(r'v[\d.]+(-nightly)?', c['build']) for c in doc['checks'] if 'build' in c)
    assert surface_map.load_releases([path], MODEL)


def test_a_dropped_desktop_stays_in_the_release_but_colours_nothing(tmp_path):
    dropped = sorted(surface_map.dropped_desktops(MODEL))[0]
    path = tmp_path / 'release.json'
    path.write_text(json.dumps({'schemaVersion': 2, 'release': {'tag': TAG, 'at': '2026-12-21T00:00:00Z'}, 'checks': [
        {'id': 1, 'result': 'failed', 'desktop': dropped, 'package': 'deb', 'interactions': [THEME]},
        {'id': 2, 'result': 'passed', 'desktop': MINT, 'package': 'deb', 'interactions': [THEME]}]}), encoding='utf-8')
    releases = surface_map.load_releases([path], MODEL)
    assert [(c['id'], c.get('dropped', False)) for c in releases[0]['checks']] == [(1, True), (2, False)]
    data = surface_map.build_page_data(MODEL, None, '.', releases=releases)
    assert len(data['release']['checks']) == 2 and data['counts']['untested'] == len(MODEL['interactions'])


AUTO = {'desktop': MINT, 'package': 'deb', 'placement': 'physical', 'build': 'v26.1222.1-nightly', 'commit': '0a1b2c3',
        'at': '2026-12-22T00:00:00Z', 'sentence': 'It works.'}
STICKY, SCROLL = 'scroll.sticky', 'scrollbar.auto-scroll'


def auto(result, **more):
    return {**AUTO, 'result': result, **more}


def stable(*checks):
    return {'tag': TAG, 'at': '2026-12-21T00:00:00Z', 'checks': [
        {'id': n, 'key': key, 'check': key, 'on_desktop': 'Mint', 'result': result, 'desktop': MINT, 'package': 'deb',
         'interactions': [SCROLL]} for n, (key, result) in enumerate(checks)]}


def cell(rows):
    return surface_map.summarise(MODEL, rows)[SCROLL]['desktops'][MINT]


def test_the_map_shows_only_what_a_proven_run_said_of_the_app_of_today(tmp_path, capsys):
    """No older record, no result without a proof and no check of a release gives an action a result."""
    def page(*rows, checks=(), failures=()):
        data = surface_map.build_page_data(MODEL, None, '.', releases=[stable(*checks)], rows=list(rows), failures=failures)
        return data, {i['id']: i for i in data['interactions']}
    failed = auto('no-proof', was='failed', recipe='x.w', interactions=[OTHER])
    data, items = page(auto('no-proof', was='passed', recipe='x.y', interactions=[OTHER]), failed, auto('failed', recipe='x.z', interactions=[THEME], build='v26.1221.9025-nightly'),
                       checks=[(STICKY, 'passed'), (STICKY, 'failed')], failures=[failed])
    assert data['counts'] == {'total': len(items), 'failed': 0, 'passed': 0, 'elsewhere': 0, 'couldnt-run': 0, 'untested': len(items)}
    assert not any(i['desktops'] for i in items.values()) and [c['result'] for c in data['release']['checks']] == ['passed', 'failed']
    assert 'Unconfirmed failures excluded from result totals: x.w on ' + MINT in ''.join(capsys.readouterr()), 'the build says so'
    # An action says once where a failure is still open, even alongside a pass of another check.
    fact = {k: AUTO[k] for k in ('desktop', 'package', 'placement', 'build', 'at')} | {'recipe': 'x.y', 'interactions': [OTHER, STICKY]}
    for rows, failures, issue in (((), [fact], None), ((), [{**fact, 'issue': 7}, fact], 7), ((), [{**fact, 'build': 'v26.1221.9025-nightly'}], ''),
                                  ([auto('passed', recipe='x.z', interactions=[OTHER])], [fact], None)):
        data, items = page(*rows, failures=failures)
        warned = ''.join(capsys.readouterr())
        assert ('Unconfirmed failures excluded from result totals: x.y on ' + MINT in warned) == (failures[0]['build'] == AUTO['build']), failures
        assert items[OTHER].get('unexplained') == (None if issue == '' else {MINT: issue}) and bool(items[OTHER]['desktops']) == bool(rows)
        assert [w.get('issue') for w in data['checksUnexplained'].get(STICKY, [])] == ([] if issue == '' else [issue])
    # A pass counts on one desktop, and a failure elsewhere hides it no more than it hides the failure.
    data, items = page(auto('passed', recipe='x.y', interactions=[SCROLL]), auto('failed', recipe='x.y', interactions=[SCROLL], desktop=FEDORA, package='rpm'))
    assert (items[SCROLL]['functional'], {d: c['functional'] for d, c in items[SCROLL]['desktops'].items()}) == ('failed', {MINT: 'passed', FEDORA: 'failed'})
    report, _ = towers.compile_page(data, tmp_path)
    assert (report['passed'], report['both']) == (1, 1)
    # Where one check passed and another failed on the only desktop, the action hasn't passed.
    data, items = page(auto('passed', recipe='x.y', interactions=[SCROLL]), auto('failed', recipe='x.z', interactions=[SCROLL]))
    report, _ = towers.compile_page(data, tmp_path)
    assert (items[SCROLL]['functional'], items[SCROLL]['passed'], report['passed'], report['both']) == ('failed', '', 0, 0)
    # A pass whose test was shown to catch the fault on another desktop only is never in one number with the others.
    data, items = page(auto('passed', recipe='x.y', interactions=[SCROLL, THEME], shownOn=FEDORA), auto('passed', recipe='x.z', interactions=[SCROLL]))
    assert (items[SCROLL]['functional'], items[THEME]['functional'], data['counts']['passed'], data['counts']['elsewhere']) == ('passed', 'elsewhere', 1, 1)
    report, _ = towers.compile_page(data, tmp_path)
    assert (report['passed'], report['elsewhere']) == (1, 1)
    # Two runs of one check that count for different actions, one of them shown here and one elsewhere, both stay in the list with their links.
    data, items = page(auto('passed', recipe='x.y', interactions=[SCROLL]), auto('passed', recipe='x.y', interactions=[SCROLL, THEME], shownOn=FEDORA, at='2026-12-22T11:00:00Z'))
    report, catalog = towers.compile_page(data, tmp_path)
    assert sorted((r.get('shownOn'), r['interactions']) for r in report['runs'] if r['result'] == 'passed' and not r.get('shownOn')) == [(None, [SCROLL])]
    assert [(r['shownOn'], r['interactions']) for r in report['runs'] if 'shownOn' in r] == [(FEDORA, [THEME])] and (report['passed'], report['elsewhere']) == (1, 1)
    links = {i['id']: [run[4] for c in i['cells'] if c for run in c[1]] for i in catalog['items'] if i['id'] in (SCROLL, THEME)}
    assert all(links.values()) and {x for some in links.values() for x in some} == {r['id'] for r in report['runs']}
    # The same for a check of the release, whichever ran first, for two runs of one second, and for a part of a check that needs several.
    region, window = 'shortcut.region', 'shortcut.window'
    joined = automated.join([auto('passed', key='k', recipe='a', interactions=[SCROLL]), auto('passed', key='k', recipe='b', interactions=[THEME], shownOn=FEDORA)], {'k': ['a', 'b']})
    for rows, found, elsewhere in (
            ([auto('passed', key=STICKY, recipe='x.y', interactions=[region], at='2026-12-22T09:00:00Z'),
              auto('passed', key=STICKY, recipe='x.y', interactions=[region, window], at='2026-12-22T11:00:00Z', shownOn=FEDORA)], (region, window), [window]),
            ([auto('passed', key=STICKY, recipe='x.y', interactions=[region, window], at='2026-12-22T09:00:00Z', shownOn=FEDORA),
              auto('passed', key=STICKY, recipe='x.y', interactions=[region], at='2026-12-22T11:00:00Z')], (region, window), [window]),
            ([auto('passed', recipe='x.y', interactions=[region]), auto('passed', recipe='x.y', interactions=[window], shownOn=FEDORA)], (region, window), [window]),
            # What another check showed elsewhere for the same action takes no line and no link from this one.
            ([auto('passed', key=STICKY, recipe='x.y', interactions=[region], at='2026-12-22T09:00:00Z'),
              auto('passed', key=STICKY, recipe='x.y', interactions=[window], at='2026-12-22T11:00:00Z', shownOn=FEDORA),
              auto('passed', recipe='x.z', interactions=[window], shownOn='kubuntu-kde-wayland')], (region, window), [window]),
            ([{**r, 'key': STICKY} if 'key' in r else r for r in joined], (SCROLL, THEME), [THEME])):
        data, items = page(*rows)
        report, catalog = towers.compile_page(data, tmp_path)
        shown = {r['id']: 'shownOn' in r for r in report['runs']}
        links = {i['id']: {run[4]: run[2] for c in i['cells'] if c for run in c[1]} for i in catalog['items'] if i['id'] in found}
        assert (report['passed'], report['elsewhere']) == (1, 1) and len(shown) == len(report['runs']) and True in shown.values(), rows
        assert all(None not in runs and all(shown[n] == (state == 'elsewhere') for n, state in runs.items()) for runs in links.values()), (rows, links, report['runs'])
        assert [i for i in found if 'passed' not in links[i].values()] == elsewhere, links
    # The pass of one action is listed also where the same check has failed for another since.
    data, items = page(auto('passed', key=STICKY, recipe='x.y', interactions=[window], at='2026-12-22T09:00:00Z'),
                       auto('failed', key=STICKY, recipe='x.y', interactions=[region], issue=7, at='2026-12-22T11:00:00Z'))
    report, _ = towers.compile_page(data, tmp_path)
    assert (report['passed'], sorted((r['result'], r['interactions']) for r in report['runs'])) == (1, [('failed', [region]), ('passed', [window])])
    # The records of October are still in the repository, and nothing of them is on the page.
    old = sorted(map(str, (surface_map.HERE / 'coverage').glob('2026-10-30-*.json')))
    assert old and surface_map.main(['build', '--coverage', *old, '--output', str(tmp_path)]) == 0
    assert json.loads((tmp_path / 'map.json').read_text(encoding='utf-8'))['counts']['untested'] == len(items)


def test_a_check_of_several_parts_is_only_as_good_as_the_least_of_them():
    # A check of two recipes needs a proof for each of them.
    parts = [auto('passed', key='k', recipe='a'), auto('no-proof', was='passed', key='k', recipe='b', at='2026-12-22T00:00:00Z')]
    assert [r['result'] for r in automated.join(parts, {'k': ['a', 'b']}) if r.get('key') == 'k'] == ['no-proof']
    assert [r['result'] for r in automated.join(parts[1:], {'k': ['a', 'b']}) if r.get('key') == 'k'] == ['couldnt-run'], 'one part is missing'
    parts[1]['was'] = 'failed'
    assert [r['result'] for r in automated.join(parts[1:], {'k': ['a', 'b']}) if r.get('key') == 'k'] == ['no-proof'], 'one failure is enough'
    later = {'at': '2026-12-23T00:00:00Z', 'build': 'v26.1223.1-nightly'}
    noted = automated.join([{**parts[0], 'newerFailure': later}, auto('passed', key='k', recipe='b')], {'k': ['a', 'b']})
    assert [(r['result'], r['newerFailure']) for r in noted if r.get('key') == 'k'] == [('passed', later)]
    # One part that was shown to catch the fault only elsewhere puts the whole check in the second number, whichever part ran last.
    for a, b, state in ((FEDORA, None, 'elsewhere'), (None, FEDORA, 'elsewhere'), (MINT, None, 'passed'), (None, None, 'passed')):
        both = [auto('passed', key='k', recipe=n, at='2026-12-22T0%d:00:00Z' % k, **({'shownOn': on} if on else {})) for k, (n, on) in enumerate((('a', a), ('b', b)))]
        assert [automated.state(r) for r in automated.join(both, {'k': ['a', 'b']}) if 'recipe' not in r] == [state], (a, b)


def test_a_run_that_could_not_start_never_replaces_a_result():
    later = {'at': '2026-12-23T00:00:00Z', 'sentence': 'No window opened.'}
    rows = [auto('failed', key=STICKY, interactions=[SCROLL]), auto('couldnt-run', key=STICKY, interactions=[SCROLL], **later)]
    found = cell(rows)
    assert found['functional'] == 'failed' and found['automated'][0]['lastTry']['sentence'] == 'No window opened.'
    assert cell(rows[1:])['functional'] == 'couldnt-run'


def test_a_stable_release_ends_no_automated_result():
    rows = [auto('failed', recipe='x.y', interactions=[SCROLL], issue=7), auto('passed', recipe='x.z', interactions=[THEME]),
            auto('passed', key=STICKY, recipe='a.b', interactions=[OTHER])]

    def page(hour):
        following = {**stable((STICKY, 'passed')), 'tag': 'v2', 'at': '2026-12-22T%s:00:00Z' % hour}
        following['checks'][0]['interactions'] = [SCROLL, THEME, OTHER]
        data = surface_map.build_page_data(MODEL, None, '.', releases=[stable((STICKY, 'passed')), following], rows=[{**r, 'at': '2026-12-22T10:00:00Z'} for r in rows])
        cells = {i['id']: i['desktops'][MINT] for i in data['interactions'] if i['id'] in (SCROLL, THEME, OTHER)}
        runs = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
        return data['counts'], runs, {i: (c['functional'], [r['result'] for r in c['automated']]) for i, c in cells.items()}
    before, after = page('09'), page('12')
    assert after == before
    assert sorted((r['result'], r['interactions']) for r in after[1]) == [('failed', [SCROLL]), ('passed', [THEME]), ('passed', [OTHER])]
    assert after[2] == {SCROLL: ('failed', ['failed']), THEME: ('passed', ['passed']), OTHER: ('passed', ['passed'])}


def test_a_check_counts_as_automated_only_where_it_ran():
    release_ = stable((STICKY, 'passed'))
    release_['checks'].append({**release_['checks'][0], 'id': 1, 'desktop': FEDORA, 'package': 'rpm', 'on_desktop': 'Fedora at 125%'})
    ran, red = auto('passed', key=STICKY, interactions=[SCROLL]), auto('failed', key=STICKY, interactions=[SCROLL], red=True)
    fedora = auto('passed', key=STICKY, desktop=FEDORA, package='rpm')

    def states(*rows):
        runs = surface_map.automation(MODEL, [release_], rows)
        return runs['checks'][0]['state'], runs['checks'][1]['state'], runs['interactions'][SCROLL]['state']
    assert states(ran) == ('automated', 'script', 'automated')
    assert states(red)[0] != 'automated' and states(red)[2] != 'automated'
    # A result at 100% says nothing about the same check at 125%.
    assert states(ran, fedora)[1] == 'script'
    assert states(ran, {**fedora, 'scale': 125})[1] == 'automated'


def test_a_check_of_several_parts_names_the_version_of_each():
    old, new = ('tools/lab/surface_driver/recipes/scroll.py@' + c * 40 for c in 'ab')
    assert automated.malformed(auto('passed', key=STICKY, code='/home/me/scroll.py@' + 'a' * 40))
    parts = [auto('passed', key=STICKY, recipe=r, code=c) for r, c in (('a.one', new), ('a.two', old))]
    whole, = automated.join(parts, {STICKY: ['a.one', 'a.two']})
    assert whole['code'] == old + ' ' + new
    assert 'code' not in automated.join([parts[0], auto('passed', key=STICKY, recipe='a.two')], {STICKY: ['a.one', 'a.two']})[0]
    parts = [dict(r, placement='container', source=dict(commit=c * 40, changed=False, files='c' * 64)) for r, c in zip(parts, 'ab')]
    whole, = automated.join(map(automated.for_page, parts), {STICKY: ['a.one', 'a.two']})
    assert whole['buildCommit'] == AUTO['commit'] and 'harnessCommit' not in whole


def test_a_check_with_several_recipes_needs_all_of_them_on_one_build():
    both = {STICKY: ['a.one', 'a.two']}
    one, two = auto('passed', key=STICKY, recipe='a.one'), auto('passed', key=STICKY, recipe='a.two')

    def result(*rows):
        return [r['result'] for r in automated.join(rows, both)]
    assert result(one, two) == ['passed']
    assert result(one) == ['couldnt-run'] and result(one, {**two, 'build': 'v2'}) == ['couldnt-run'] * 2
    assert result({**one, 'result': 'failed'}) == ['failed']
    # A later try that couldn't run keeps what the recipe really showed on that build.
    retry = {**one, 'result': 'couldnt-run', 'at': '2026-12-23T00:00:00Z', 'sentence': 'No window opened.'}
    assert result({**one, 'result': 'failed'}, two, retry) == ['failed'] and result(one, two, retry) == ['passed']
    assert automated.join([one, two, retry], both)[0]['lastTry']['sentence'] == 'No window opened.'
    red = {**one, 'result': 'failed', 'red': True}
    assert result(red) == [] and result(red, {**red, 'recipe': 'a.two'}) == ['failed']


def test_a_result_with_only_a_check_name_reaches_the_map(tmp_path):
    path = tmp_path / 'run.json'

    def state(result):
        path.write_text(json.dumps({'schemaVersion': 2, 'checks': [auto(result, key='scroll.auto')]}), encoding='utf-8')
        return cell(automated.load([path], MODEL))['functional']
    assert (state('failed'), state('passed')) == ('failed', 'passed')


def test_a_result_can_prove_its_check_and_no_app_action(tmp_path):
    path, places = tmp_path / 'run.json', {s['id']: [s['label'], []] for s in MODEL['surfaces']}

    def load(*rows):
        path.write_text(json.dumps({'schemaVersion': 2, 'checks': rows}), encoding='utf-8')
        found = automated.load([path], MODEL)
        run, = towers.automated_runs(surface_map.build_page_data(MODEL, None, '.', releases=[stable(('start.tray', 'passed'))], rows=found), places)
        assert (run['key'], run['result']) == ('start.tray', 'passed')
        return found[0]['interactions'], sorted(run['interactions'])
    required = ['tray.icon-idle', 'tray.context-menu']
    def tray(**more):
        return [auto('passed', key='start.tray', recipe=recipe, **more) for recipe in ('tray.idle', 'tray.context_menu')]
    assert load(*tray()) == (required, sorted(required))
    assert load(*tray(interactions=[])) == ([], [])
    # A check of several recipes proves no action either when one of them says so.
    parts = [auto('passed', key=STICKY, recipe=r, interactions=[]) for r in ('a.one', 'a.two')]
    assert [r['interactions'] for r in automated.join(parts, {STICKY: ['a.one', 'a.two']})] == [[]]


@pytest.mark.parametrize('change', [
    {'key': 'scroll.unknown'}, {'interactions': ['no.such']}, {'desktop': 'neon-kde-wayland'}, {'result': 'blocked'},
    {'build': '0a1b2c3'}, {'at': 'today'}, {'sentence': 'It failed on m74.'}, {'host': 'x'}, {'red': True}, {'scale': 100}])
def test_a_result_that_does_not_fit_is_refused(change, tmp_path):
    path = tmp_path / 'run.json'
    for row, fits in ((auto('passed', key=STICKY), True), (auto('passed', key=STICKY, **change) if 'key' not in change and 'result' not in change
                                                             else {**auto('passed', key=STICKY), **change}, False)):
        path.write_text(json.dumps({'schemaVersion': 2, 'checks': [row]}), encoding='utf-8')
        if fits:
            assert automated.load([path], MODEL)
        else:
            with pytest.raises(automated.ResultError):
                automated.load([path], MODEL)


def test_every_check_title_has_one_key_of_its_own():
    rules = automated.read('release/checks.json')['checks']
    pairs = {(r['key'], r['title']) for r in rules}
    assert len(pairs) == len({k for k, _ in pairs}) == len({t for _, t in pairs})
    assert all(re.fullmatch(r'[a-z0-9]+\.[a-z0-9]+(?:-[a-z0-9]+)*', k) for k, _ in pairs)


def test_the_page_builds_from_the_committed_results_with_the_standard_library_only(tmp_path):
    """The nightly renders the page on a bare Python, with every recipe imported."""
    page = [sys.executable, '-S', str(surface_map.HERE / 'surface_map.py')]
    subprocess.run([*page, 'check'], check=True, timeout=60)
    files = sorted(map(str, (surface_map.HERE / 'coverage').glob('[0-9]*.json')))
    subprocess.run([*page, 'build', '--coverage', *files, '--output', str(tmp_path)], check=True, timeout=60)
    data = json.loads((tmp_path / 'map.json').read_text(encoding='utf-8'))
    shown = json.dumps([data['automation'], [i['desktops'] for i in data['interactions']]])
    assert not re.search(r'/home/|192\.168\.|"(?:m74|f44|d69|k72|nixos66|aurora-amd)"', shown)


# ---------------------------------------------------------------- the front page

def draw_catalog(folder):
    """A UI catalog with a picture for every state the model names, and one control on each settings page."""
    folder.mkdir()

    def chunk(kind, data):
        return pack('>I', len(data)) + kind + data + pack('>I', zlib.crc32(kind + data))
    picture = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', pack('>IIBBBBB', 800, 500, 1, 0, 0, 0, 0)) + chunk(
        b'IDAT', zlib.compress(b'\0' * 101 * 500)) + chunk(b'IEND', b'')
    for surface in MODEL['surfaces']:
        items = [i for i in MODEL['interactions'] if i['surface'] == surface['id']]
        for capture in surface_map.surface_captures(surface, items):
            (folder / (capture + '.png')).write_bytes(picture)
            names = [s for i in items for s in surface_map.selectors(i) if ':' not in s]
            (folder / (capture + '.controls.json')).write_text(json.dumps({'width': 800, 'height': 500, 'controls': [
                {'name': name, 'rect': [10, 10 + 12 * n, 200, 10]} for n, name in enumerate(names[:40])]}), encoding='utf-8')


@pytest.fixture(scope='module')
def site(tmp_path_factory):
    """The web root as a nightly draws it, from every committed result and a few more runs: (folder, newest record, data)."""
    folder = tmp_path_factory.mktemp('map')
    draw_catalog(folder / 'catalog')
    later = {'at': '2099-12-22T10:20:30Z', 'interactions': [SCROLL, THEME]}
    proof = {'red': True, 'sentence': 'Broken on purpose.', 'at': '2099-12-23T00:00:00Z'}
    (folder / 'runs.json').write_text(json.dumps({'schemaVersion': 2, 'checks': [
        auto('passed', **later, recipe='x.y', issue=7, placement='container', source=dict(commit='c' * 40, changed=False, files='d' * 64)),
        auto('failed', **later, key=STICKY, sentence=REPAIRED),
        auto('failed', **{**later, 'at': '2099-12-22T11:00:00Z', 'build': 'v99.1222.2-nightly'}, recipe='x.y', sentence=BARE),
        auto('failed', **{**later, **proof}, recipe='x.y'), auto('failed', **{**later, **proof}, key=STICKY), auto('failed', **{**later, **proof}, recipe='x.z'),
        auto('passed', **{**later, 'interactions': [THEME, OTHER]}, recipe='w.v'), auto('failed', **{**later, 'interactions': [OTHER], 'desktop': FEDORA, 'package': 'rpm'}, recipe='w.v', issue=7), auto('passed', **later, recipe='y.z', sentence=BARE), auto('failed', **{**later, 'desktop': FEDORA, 'package': 'rpm'}, recipe='y.z', sentence=BARE),
        {k: v for k, v in auto('passed', key='update.feeds-agree', at=later['at']).items() if k not in ('desktop', 'package')}]}), encoding='utf-8')
    files = [*sorted((surface_map.HERE / 'coverage').glob('[0-9]*.json')), folder / 'runs.json']
    def set_apart(rows):        # as if all of them were proven, but for the two with this sentence
        return [{**r, 'result': 'no-proof', 'was': r['result']} if r.get('sentence') == BARE else {**r, 'fixed': 88} if r.get('sentence') == REPAIRED else r
                for r in rows]
    with mock.patch.object(surface_map.evidence_results, 'set_apart', set_apart):
        assert surface_map.main(['build', '--catalog', str(folder / 'catalog'), '--coverage', *map(str, files),
                                 '--output', str(folder / 'site'), '--index', '--label', 'v26.1221.9025-nightly']) == 0
    record = max((json.loads(p.read_text(encoding='utf-8')) for p in RECORDS), key=lambda d: d['release']['at'])
    return folder / 'site', record, json.loads((folder / 'site/map.json').read_text(encoding='utf-8'))


def test_the_front_page_names_only_files_that_exist_nothing_private_and_no_deliberate_failure(site):
    folder, _, _ = site
    page = (folder / 'index.html').read_text(encoding='utf-8')
    assert '<title>put.gd test map</title>' in page and 'href="details.html"' in page and '__' not in page.split('<script>')[0]
    preview, = re.findall('property="og:image" content="https://map.put.gd/(captures/[^"]+[.]png)"', page)
    assert towers.png_size(folder / preview) == [1200, 630]
    catalog, = re.findall('"catalog":"(captures/[^"]+)"', page)
    everything = page + (folder / catalog).read_text(encoding='utf-8')
    files = set(re.findall(r'captures/[\w.-]+', everything))
    assert len(files) > 50 and all((folder / f).is_file() for f in files)
    # A run that we made go wrong on purpose has to fail. It is proof, never a failure of the app.
    failures = {r['id'] for r in json.JSONDecoder().raw_decode(page, page.index('const report = ') + 15)[0]['runs'] if r['at'] > '2099' and r['result'] == 'failed'}
    assert len(failures) == 2 and 'Broken on purpose.' not in everything and 'x.z' not in everything
    private = {m.group(0) for m in release_checks.PRIVATE.finditer(everything)}
    assert private <= {'credential', 'Credential', '~/'}  # names of controls and of a settings file


def front(rows):
    data = surface_map.build_page_data(MODEL, None, '.', releases=[stable()], rows=rows)
    runs = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
    red = {(r['desktop'], r['issue']) for i in data['interactions'] for c in i['desktops'].values() for r in c.get('automated', ()) if r['result'] == 'failed'}
    assert red <= {(r['desktop'], r['issue']) for r in runs if r['result'] == 'failed'}, 'towers.verify would refuse the page'
    assert sum(r['isCheck'] for r in runs) == len(data['automation']['results']) and len({r['id'] for r in runs}) == len(runs)
    return runs


def test_a_confirmed_failure_stays_on_the_front_page_beside_whatever_covers_only_a_part_of_it():
    later, both = {'at': '2026-12-23T00:00:00Z', 'build': 'v26.1223.1-nightly'}, [SCROLL, THEME]
    runs = front([auto('failed', recipe='x.y', interactions=both, issue=7), auto('passed', recipe='x.y', interactions=[THEME], **later)])
    assert sorted((r['result'], r['interactions']) for r in runs) == [('failed', [SCROLL]), ('passed', [THEME])]
    # One part of a check, of which only an action is red: the check itself is open, or red for something else.
    recipe, key = next((e['recipes'][0], k) for k, e in automated.read('automation.json')['checks'].items() if 'recipes' in e)
    for whole, red in ((auto('no-proof', was='failed', key=key), [7]), (auto('failed', key=key, issue=8), [7, 8]), (auto('failed', key=key, issue=7), [7])):
        runs = front([whole, auto('failed', recipe=recipe, interactions=[SCROLL], issue=7)])
        assert sorted(r['issue'] for r in runs if r['result'] == 'failed') == red


def test_a_virtual_machine_container_and_real_machine_say_nothing_about_each_other():
    later = {'at': '2026-12-23T00:00:00Z', 'build': 'v26.1223.1-nightly'}
    for name in ({'recipe': 'x.y'}, {'recipe': 'x.y', 'key': STICKY}):
        rows = [auto('failed', placement='physical', interactions=[SCROLL], issue=7, **name), auto('passed', placement='guest', interactions=[SCROLL], **name, **later)]
        rows.append(auto('passed', placement='container', interactions=[SCROLL], **name, **later))
        assert sorted((r['result'], r['placement']) for r in front(rows)) == [('failed', 'physical'), ('passed', 'container'), ('passed', 'guest')]
    parts = [auto('passed', key=STICKY, recipe='a', placement='guest', interactions=[SCROLL]), auto('passed', key=STICKY, recipe='b', placement='physical', interactions=[SCROLL])]
    assert {r['result'] for r in automated.join(parts, {STICKY: ['a', 'b']}) if 'key' in r} == {'couldnt-run'}


def test_an_open_container_failure_stays_beside_other_results_until_its_own_check_passes(tmp_path):
    action = 'recsel.key-arrows'
    run = auto('passed', recipe='selectors.recording_keyboard', interactions=[action], placement='container')
    fact = dict(proven.fact(run), at='2026-12-22T01:00:00Z')
    later = dict(run, at='2026-12-22T02:00:00Z')
    release = stable((STICKY, 'passed'))

    def page(*rows):
        failures = evidence_results.open_failures(rows, [fact])
        data = surface_map.build_page_data(MODEL, None, '.', releases=[release], rows=rows, failures=failures)
        report, catalog = towers.compile_page(data, tmp_path)
        assert data['release'] == stable((STICKY, 'passed')) and not data['automation']['results']
        assert len(report['runs']) == 1
        return (next(i for i in data['interactions'] if i['id'] == action),
                next(i for i in catalog['items'] if i['id'] == action))

    label = next(d['label'] for d in MODEL['desktops'] if d['id'] == MINT)
    for row in (dict(run, placement='guest'), dict(run, placement='physical'), dict(run, result='couldnt-run'),
                dict(later, recipe='x.y'), dict(later, package='appimage'), dict(later, scale=150),
                dict(later, placement='guest'), dict(later, build='v26.1221.9100-nightly'), dict(later, result='failed', issue=7)):
        item, shown = page(row)
        assert item['unexplained'] == {MINT: None} and shown['open'] == [[label, None]], row
        assert item['functional'] == shown['result'] == row['result']
        assert [r['result'] for r in item['desktops'][MINT]['automated']] == [row['result']]
    item, shown = page(dict(run, result='couldnt-run'), later)
    assert item['functional'] == shown['result'] == 'passed'
    assert 'unexplained' not in item and 'open' not in shown


def test_open_checks_follow_only_the_names_and_places_still_unexplained(tmp_path):
    key, action = 'scroll.by-hand', 'scrollbar.user-scrolls'
    run = auto('passed', recipe='scroll.by_hand', key=key, interactions=[action], placement='container')
    fact = proven.fact(run)
    later = dict(run, at='2026-12-22T01:00:00Z')
    release = stable((key, 'passed'), ('scroll.lose-and-find', 'passed'))

    def page(*rows):
        failures = evidence_results.open_failures(rows, [fact])
        data = surface_map.build_page_data(MODEL, None, '.', releases=[release], rows=rows, failures=failures)
        report, _ = towers.compile_page(data, tmp_path)
        assert data['checksUnexplained'] == report['checksUnexplained']
        return data['checksUnexplained'], next(i for i in data['interactions'] if i['id'] == action).get('unexplained')

    warning = {key: [{k: v for k, v in fact.items() if k != 'recipe'}]}
    for other in (dict(placement='guest'), dict(package='appimage'), dict(scale=125), dict(desktop=FEDORA),
                  dict(recipe='scroll.lost_and_found', key='scroll.lose-and-find'), dict(result='couldnt-run')):
        assert page({**later, **other}) == (warning, {MINT: None}), other
    assert page({k: v for k, v in later.items() if k != 'key'}) == (warning, None)
    assert page(dict(later, interactions=[])) == ({}, {MINT: None})
    assert page(later) == ({}, None)


def test_a_check_keeps_the_latest_warning_in_each_place_without_exposing_the_run():
    failed = auto('no-proof', was='failed', recipe='scroll.sticky', interactions=[STICKY], sentence=BARE)
    latest = dict(failed, at='2026-12-22T01:00:00Z', issue=7)
    other = [dict(failed, **change) for change in (dict(scale=125), dict(package='appimage'), dict(placement='guest'))]
    expected = [{k: v for k, v in proven.fact(r).items() if k != 'recipe'} for r in [*other, latest]]
    expected[-1]['issue'] = 7
    assert surface_map.check_warnings([latest, *other, failed]) == {STICKY: expected}


def test_container_profiles_outside_the_release_matrix_show_only_when_used(tmp_path):
    profiles = {'neon-kde-wayland': 'appimage', 'ubuntu-gnome-x11': 'deb', 'kubuntu-kde-x11': 'deb',
                'fedora45-gnome-wayland': 'rpm', 'fedora45-kde-wayland': 'rpm', 'neon-unstable-kde-wayland': 'appimage',
                'fedora44-budgie-wayland': 'rpm', 'ubuntu-budgie-wayland': 'deb', 'ubuntu-budgie-x11': 'deb',
                'nixos-kde-wayland': 'appimage'}
    rules = automated.read('release/checks.json')['checks']
    rows = [auto('passed', desktop=d, package=p, placement='container', key=STICKY, interactions=[SCROLL]) for d, p in profiles.items()]
    for row in rows:
        assert not automated.unknown(row, MODEL, rules)
        assert all(automated.unknown(dict(row, placement=p), MODEL, rules) for p in ('physical', 'guest'))
    assert automated.unknown(dict(rows[0], desktop='nixos-kde-x11'), MODEL, rules)
    data = surface_map.build_page_data(MODEL, None, '.', releases=surface_map.load_releases(RECORDS, MODEL), rows=rows)
    assert towers.page(data, tmp_path)  # The same desktops remain retired in the release record.
    report, catalog = towers.compile_page(data, tmp_path)
    assert {d['id'] for d in report['desktops'] if d.get('containerOnly') and not d['required']} == profiles.keys()
    labels = {d['id']: d['label'] for d in report['desktops']}
    assert len(set(labels.values())) == len(report['desktops'])
    assert labels['neon-kde-wayland'] == 'KDE neon User/Wayland'
    assert labels['neon-unstable-kde-wayland'] == 'KDE neon Unstable/Wayland'
    assert all(c['dropped'] and 'interactions' not in c for c in report['checks'] if c.get('desktop') in profiles)
    assert {r['desktop']: r['package'] for r in report['runs']} == profiles
    item = next(i for i in catalog['items'] if i['id'] == SCROLL)
    assert {r[4] for cell in item['cells'] if cell for r in cell[1]} == {r['id'] for r in report['runs']}
    assert not any(d.get('containerOnly') for d in surface_map.build_page_data(MODEL, None, '.')['desktops'])


def test_container_registration_does_not_expand_release_history(tmp_path):
    historical = {'neon-kde-wayland', 'nixos-kde-wayland', 'ubuntu-gnome-x11', 'kubuntu-kde-x11'}
    assert surface_map.dropped_desktops(MODEL) == historical
    path = tmp_path / 'release.json'
    for desktop in automated.container_desktops(MODEL).keys() - historical:
        known = dict(KNOWN, desktops={'x': ['Container', desktop, None]})
        with pytest.raises(release_checks.RecordError, match=desktop):
            release_checks.convert(record(('Theme and updates', 'passed', None)), known, {}, MODEL)
        path.write_text(json.dumps({'release': {'at': AUTO['at']}, 'checks': [{'id': 1, 'desktop': desktop, 'result': 'passed'}]}))
        with pytest.raises(surface_map.ModelError, match='does not fit'):
            surface_map.load_releases([path], MODEL)


def test_container_filter_does_not_relabel_a_retired_release_check(tmp_path, chrome):
    row = auto('passed', desktop='neon-kde-wayland', package='appimage', placement='container', key=STICKY, interactions=[SCROLL])
    release = stable((STICKY, 'not-run'))
    release['counts'] = {'passed': 0, 'failed': 0, 'not-run': 1}
    release['checks'][0].update(desktop=row['desktop'], on_desktop='KDE neon', dropped=True)
    data = surface_map.build_page_data(MODEL, None, '.', releases=[release], rows=[row])
    page = tmp_path / 'details.html'
    page.write_text(surface_map.render(data), encoding='utf-8')
    chrome.send('Page.navigate', url=page.as_uri())
    assert chrome.run("""
      await until(() => document.querySelector('#desktops .chip'));
      document.querySelector('[data-v=checks]').click();
      const historical = document.querySelector('.checks .res').textContent.includes('KDE neon');
      [...document.querySelectorAll('#desktops .chip')].find(b => b.textContent === 'KDE neon User/Wayland').click();
      return [historical, document.querySelectorAll('.checks .list').length]""") == [True, 0]


def test_a_check_of_several_parts_proves_only_what_its_parts_showed():
    parts = [auto('passed', key=STICKY, recipe=n, interactions=[i]) for n, i in (('a', SCROLL), ('b', THEME))]
    whole, = [r for r in automated.join(parts, {STICKY: ['a', 'b']}) if 'key' in r]
    assert whole['interactions'] == sorted([SCROLL, THEME])


def test_two_confirmed_failures_of_one_check_are_both_on_the_front_page():
    later, both = {'at': '2026-12-23T00:00:00Z', 'build': 'v26.1223.1-nightly'}, [SCROLL, THEME]

    def red(*rows):
        return sorted((r['issue'], r['interactions'], r['isCheck']) for r in front(rows) if r['result'] == 'failed')
    # One recipe, each action red for a problem of its own: in two runs, and in the same one.
    for when in (later, {}):
        assert red(auto('failed', recipe='x.y', interactions=[SCROLL], issue=7), auto('failed', recipe='x.y', interactions=[THEME], issue=8, **when)) == [
            (7, [SCROLL], False), (8, [THEME], False)]
    # The check failed later for something else, or passed with another recipe, and the first action is still red.
    first = auto('failed', key=STICKY, recipe='x.y', interactions=both, issue=7)
    assert red(first, auto('failed', key=STICKY, recipe='x.y', interactions=[THEME], issue=8, **later)) == [(7, [SCROLL], False), (8, [THEME], True)]
    assert red(first, auto('passed', key=STICKY, recipe='y.z', interactions=[THEME], **later)) == [(7, [SCROLL], False)]
    # A check of two parts: the part that failed first has its own line already, so the check adds no second one for it.
    window = auto('failed', key='hypr.record', recipe='hyprland.record_window', interactions=['cli.recording'], issue=7)
    region = auto('failed', key='hypr.record', recipe='hyprland.record_region', interactions=[], issue=8, **later)
    assert red(*automated.load([], MODEL, [window, region])) == [(7, ['cli.recording'], False), (8, [], True)]


def test_a_newer_failure_of_one_part_takes_the_whole_check_out_of_the_numbers():
    later, build = {'at': '2026-12-23T03:00:00Z', 'build': 'v26.1223.1-nightly'}, 'v26.1223.1-nightly'
    rows = [auto('no-proof', was='passed', key='k', recipe='a', newerFailure=later), auto('passed', key='k', recipe='b')]
    for other in ([], [auto('couldnt-run', key='k', recipe='b', at='2026-12-23T02:00:00Z', build=build)], [auto('passed', key='k', recipe='b', at='2026-12-23T02:00:00Z', build=build)]):
        shown, = automated.newest(automated.join(rows + other, {'k': ['a', 'b']}), lambda r: r['key']).values()
        assert (shown['result'], shown['was'], shown['build'], shown['newerFailure']) == ('no-proof', 'passed', AUTO['build'], later), other
    failed = [auto('failed', key='k', recipe='a', issue=7, olderCheck=True), auto('failed', key='k', recipe='b', issue=8)]
    assert [(r['issue'], r.get('olderCheck')) for r in automated.join(failed, {'k': ['a', 'b']})] == [(8, None)]


def test_the_page_keeps_a_failure_beside_an_older_build_s_pass_of_another_check_for_the_same_key():
    failed = auto('failed', key=STICKY, recipe='x.y', interactions=[SCROLL], issue=7, build='v26.1223.1-nightly', at='2026-12-23T04:00:00Z')
    passed = auto('passed', key=STICKY, recipe='y.z', interactions=[SCROLL, THEME], at='2026-12-23T05:00:00Z')
    assert [(r['result'], r.get('issue')) for r in front([failed, passed]) if r['isCheck']] == [('failed', 7)]
    data = surface_map.build_page_data(MODEL, None, '.', releases=[stable()], rows=[failed, passed])
    assert [r['result'] for r in data['automation']['results']] == ['failed']


def test_one_run_can_be_red_for_one_action_and_not_shown_for_another():
    rows = [auto('failed', recipe='x.y', interactions=[SCROLL], issue=7), auto('no-proof', was='failed', recipe='x.y', interactions=[THEME])]
    runs = front(rows)
    assert [(r['result'], r['interactions'], r['issue']) for r in runs] == [('failed', [SCROLL], 7)]


def test_the_front_page_shows_each_automated_result_once_and_no_run_that_was_broken_on_purpose():
    recipe = {'interactions': [SCROLL], 'recipe': 'x.y'}
    rows = [auto('failed', **recipe, build='v26.1221.9100-nightly', at='2026-12-21T10:00:00Z'), auto('passed', recipe='x.y', interactions=[SCROLL, THEME]),
            auto('failed', **recipe, red=True, at='2026-12-23T00:00:00Z'), auto('failed', key=STICKY, interactions=[SCROLL]),
            auto('couldnt-run', **recipe, desktop=FEDORA, package='rpm', sentence='The window opened; it was read on m74'),
            # One recipe, two actions: a try that couldn't run doesn't hide the result of the other action.
            auto('passed', recipe='y.z', interactions=[SCROLL], package='rpm'),
            auto('couldnt-run', recipe='y.z', interactions=[THEME], package='rpm', at='2026-12-23T00:00:00Z'),
            *(auto('passed', key='package.identity', interactions=[SCROLL], package=p) for p in ('deb', 'appimage'))]
    data = surface_map.build_page_data(MODEL, None, '.', releases=[stable((STICKY, 'passed'))], rows=rows)
    runs = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
    assert sorted((r['isCheck'], r['desktop'], r['result'], len(r['interactions'])) for r in runs) == [
        (False, FEDORA, 'couldnt-run', 1), (False, MINT, 'passed', 1), (False, MINT, 'passed', 2),
        (True, MINT, 'failed', 1), (True, MINT, 'passed', 1), (True, MINT, 'passed', 1)]
    assert {r['package']: r['area'] for r in runs if r['key'] == 'package.identity'} == {'deb': 'Native packages', 'appimage': 'AppImage'}
    assert [r['saw'] for r in runs if r['desktop'] == FEDORA] == [['The window opened']]
    assert len({r['id'] for r in runs}) == len(runs)


def test_what_the_test_reported_leaves_out_what_a_check_notes_for_its_own_sake(monkeypatch):
    kept = ['the saved picture is the cropped part', 'cache cleanup preserves history records', 'desktop control is enabled: Capture monitor',
            "selector consent monitor cleanup: ['it is still running']"]
    kept += ["the capture's bar and frame are off the screen", 'no work files are left', 'after Discard no put.gd window is left open']
    notes = ['editor cleanup cancelled', 'selector consent monitor cleanup: []', 'outcome scope cleanup succeeded', 'no put.gd window is left open',
             'no scrolling capture is still open', 'the check put back what it changed', 'retained functional artifact hash matches',
             'owned Settings window has live geometry', 'live history window settles', 'chooser accepted', 'History helper ready']

    def shown(result, **more):
        row = auto(result, interactions=[SCROLL], sentence='; '.join([*notes, *kept]), **(more or {'recipe': 'x.y'}))
        data = surface_map.build_page_data(MODEL, None, '.', rows=[row])
        run, = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
        return run['saw']
    assert shown('passed') == kept
    assert shown('failed') == notes + kept, 'a failure keeps every line'
    # What a second agent signed as the test of this very check says what put.gd did; also where the check has several parts.
    recipe, key = next((e['recipes'][0], k) for k, e in automated.read('automation.json')['checks'].items() if 'recipes' in e)
    line = 'no put.gd window is left open'
    for signed, row, wanted in (('x.y', {}, [line, *kept]), ('x.z', {}, kept), (recipe, {'key': key}, [line, *kept])):
        monkeypatch.setattr(proven, 'agreed', lambda: [{'recipe': signed, 'tests': {SCROLL: [line]}}, {'recipe': signed, 'ours': 'the lab'}])
        assert shown('passed', **row) == wanted


def test_a_plain_result_does_not_repeat_its_title_also_when_that_is_a_long_one():
    longest = max(MODEL['interactions'], key=lambda i: len(i['label']))
    assert len(longest['label']) > 300
    row = auto('passed', interactions=[longest['id']], recipe='x.y', sentence=longest['label'].replace(';', ',')[:300])
    data = surface_map.build_page_data(MODEL, None, '.', rows=[row])
    run, = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
    assert run['saw'] == []


DRAG = dict(recipe='selectors.bar_drag', interactions=['bar.drag'], desktop=FEDORA, package='rpm')
NOWHERE = {'recipe': 'selectors.bar_drag', 'desktop': FEDORA, 'notHere': 'Only X11 has it.', 'by': 'x'}


def drag(*rows, failures=(), **entry):
    with mock.patch.object(proven, 'agreed', lambda: [{**NOWHERE, **entry}]):
        data = surface_map.build_page_data(MODEL, None, '.', releases=[stable((STICKY, 'passed'))], rows=list(rows), failures=failures)
    return data, next(i for i in data['interactions'] if i['id'] == 'bar.drag')


def test_where_a_check_does_not_apply_the_map_says_so_with_the_reason():
    tried, mint = auto('couldnt-run', **DRAG), auto('passed', **{**DRAG, 'desktop': MINT, 'package': 'deb'})
    for rows in ([tried, mint], [mint]):       # also where nobody has tried it
        data, item = drag(*rows)
        assert item['notHere'] == {FEDORA: [{'why': 'Only X11 has it.'}]} and list(item['desktops']) == [MINT] and item['functional'] == 'passed'
    data, item = drag(tried)
    assert item['functional'] == 'untested' and data['counts']['untested'] == data['counts']['total'], 'it is in no number of results'
    # A real result says more than the entry, and an entry about one package says nothing of another.
    for result in ('passed', 'failed'):
        _, item = drag(auto(result, **DRAG))
        assert 'notHere' not in item and item['desktops'][FEDORA]['functional'] == result
    _, item = drag(failures=[auto('failed', **DRAG)])       # one that nobody has confirmed yet
    assert 'notHere' not in item and list(item['unexplained']) == [FEDORA]
    _, item = drag(tried, package='appimage')
    assert item['notHere'] == {FEDORA: [{'why': 'Only X11 has it.', 'package': 'appimage'}]} and item['desktops'][FEDORA]['functional'] == 'couldnt-run'


def test_an_action_applies_where_another_check_of_it_does():
    nixos, ubuntu = 'nixos-hyprland-wayland', 'ubuntu-gnome-wayland'

    def places(recipes, *entries):
        with mock.patch.object(proven, 'agreed', lambda: [{**NOWHERE, 'recipe': r, 'desktop': d, **more} for r, d, more in entries]), \
                mock.patch.object(automated, 'recipes', lambda real=automated.recipes(): ({**real[0], 'bar.drag': recipes}, {**real[1], 'a.check': recipes})):
            data = surface_map.build_page_data(MODEL, None, '.')
        action, check = next(i for i in data['interactions'] if i['id'] == 'bar.drag').get('notHere', {}), data['checksNotHere'].get('a.check', {})
        assert action == check, 'the check with the same tests says the same'
        return {d: [n.get('package') for n in notes] for d, notes in action.items()}

    both, one, other = ['hyprland.hotkeys', 'tray.shortcut_region'], ('hyprland.hotkeys', nixos, {}), ('tray.shortcut_region', nixos, {})
    assert places(both[:1], one) == {nixos: [None]}
    assert places(both, one) == {}, 'the other check still looks at it there'
    assert places(both, one, other) == {nixos: [None]}, 'the same reason once'
    assert places(both, ('tray.shortcut_region', ubuntu, {})) == {ubuntu: [None]}, "Hyprland's own check has nothing to look at on GNOME"
    # With one package only: the other check still looks at the others.
    assert places(both, one, (*other[:2], {'package': 'appimage'})) == {nixos: ['appimage']}


def test_every_place_where_a_check_does_not_apply_is_known_and_has_a_public_reason():
    entries = [a for a in proven.agreed() if 'notHere' in a]
    recipes = {name for shown in automated.recipes() for names in shown.values() for name in names}     # also of the checks that show no action
    recipes |= {check for check, _ in automated.of_the_guests()}
    assert entries and len({(a['recipe'], a['desktop'], a.get('package')) for a in entries}) == len(entries)
    for entry in entries:
        assert set(entry) - {'package'} == {'recipe', 'desktop', 'notHere', 'by'} and entry.get('package', 'deb') in surface_map.PACKAGES
        assert entry['recipe'] in recipes and entry['desktop'] in {d['id'] for d in MODEL['desktops']}
        assert 20 < len(entry['notHere']) <= 300 and entry['notHere'].isprintable() and not release_checks.PRIVATE.search(entry['notHere'])


def test_a_pass_says_what_its_check_leaves_out_on_that_desktop():
    line, passed = "This desktop's bar has no such part.", auto('passed', **DRAG)

    def shown(*rows, entries=1, **entry):
        with mock.patch.object(proven, 'agreed', lambda: [{'recipe': DRAG['recipe'], 'desktop': FEDORA, 'shows': line, 'by': 'x', **entry}] * entries):
            data = surface_map.build_page_data(MODEL, None, '.', releases=[stable((STICKY, 'passed'))], rows=list(rows))
        runs = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
        item = next(i for i in data['interactions'] if i['id'] == 'bar.drag')
        return {(r['desktop'], r['package'], r['result']): r.get('shows') for r in runs}, (data['counts'], item['functional'], item['passed'])
    here = (FEDORA, 'rpm', 'passed')
    assert shown(passed)[0] == {here: line}
    assert shown(passed)[1] == shown(passed, entries=0)[1], 'the numbers stay as they are'
    assert shown(dict(passed, shows='Its own words.'))[0] == {here: 'Its own words.'}
    for other in ({'desktop': MINT}, {'recipe': 'x.y'}, {'package': 'appimage'}):
        assert shown(passed, **other)[0] == {here: None}, other
    assert shown(passed, package='rpm')[0] == {here: line}
    for result in ('failed', 'couldnt-run'):
        rows = [auto(result, **DRAG)]
        assert set(shown(*rows)[0].values()) <= {None} and shown(*rows) == shown(*rows, entries=0)
    assert 'shows' not in passed, 'the row that was read stays as it is'


def test_every_sentence_on_what_a_check_leaves_out_is_known_and_public():
    entries = [a for a in proven.agreed() if 'shows' in a and 'tests' not in a]
    recipes = {name for shown in automated.recipes() for names in shown.values() for name in names}
    assert entries and len({(a['recipe'], a['desktop'], a.get('package')) for a in entries}) == len(entries)
    for entry in entries:
        assert set(entry) - {'package'} == {'recipe', 'desktop', 'shows', 'by'} and entry.get('package', 'deb') in surface_map.PACKAGES
        assert entry['recipe'] in recipes and entry['desktop'] in {d['id'] for d in MODEL['desktops']}
        assert 20 < len(entry['shows']) <= 300 and entry['shows'].isprintable() and not release_checks.PRIVATE.search(entry['shows'])
        assert not [a for a in proven.agreed() if 'notHere' in a and (a['recipe'], a['desktop']) == (entry['recipe'], entry['desktop'])
                    and (None in (a.get('package'), entry.get('package')) or a['package'] == entry['package'])], 'the check applies there or it does not'


def test_the_page_says_every_reason_why_a_check_does_not_apply(site):
    folder, _, data = site
    page = (folder / 'index.html').read_text(encoding='utf-8')
    report = json.JSONDecoder().raw_decode(page, page.index('const report = ') + len('const report = '))[0]
    items = json.loads((folder / report['catalog']).read_text(encoding='utf-8').removeprefix('window.catalog=').rstrip(';\n'))['items']
    sheets = {c['key'] for c in report['checks'] + report['runs']}      # a check can be opened once a release or a run has a result of it
    said = [n for i in items for n in i.get('notHere', ())] + [n for key, places in report['notHere'].items() if key in sheets for n in places]
    names = {d['id']: d['label'] for d in data['desktops']}
    for entry in (a for a in proven.agreed() if 'notHere' in a):
        assert [names[entry['desktop']], entry.get('package'), entry['notHere']] in said, '%s on %s' % (entry['recipe'], entry['desktop'])


def test_an_action_that_only_a_check_in_a_guest_shows_can_also_not_apply():
    places = next(i for i in surface_map.build_page_data(MODEL, None, '.')['interactions'] if i['id'] == 'shortcuts-page.unsupported-desktop')['notHere']
    # The check starts Sway on the other two.
    assert set(places) == {d['id'] for d in MODEL['desktops']} - {'kubuntu-kde-wayland', 'ubuntu-gnome-wayland'}
    assert all('Sway' in note['why'] for notes in places.values() for note in notes)


def test_a_pass_says_what_people_have_to_install_themselves_for_it(tmp_path):
    path, places = tmp_path / 'run.json', {s['id']: [s['label'], []] for s in MODEL['surfaces']}
    extension = 'with the AppIndicator extension, which Fedora users install themselves'

    def said(*rows, result='passed', desktop=FEDORA, placement='physical'):
        """What the front page and the detailed one say of these rows of one run."""
        rows = [auto(result, desktop=desktop, placement=placement, package='rpm' if desktop.startswith('fedora') else 'deb',
                     sentence='The menu is open.', **row) for row in rows]
        path.write_text(json.dumps({'schemaVersion': 2, 'checks': rows}), encoding='utf-8')
        data = surface_map.build_page_data(MODEL, None, '.', releases=[stable((STICKY, 'passed'))], rows=automated.load([path], MODEL))
        cells = [row['sentence'] for i in data['interactions'] for c in i['desktops'].values() for row in c['automated']]
        return [run['saw'][-1] for run in towers.automated_runs(data, places)], {words.rpartition('; ')[2] for words in cells}
    menu = dict(recipe='tray.context_menu', interactions=['tray.context-menu'])
    assert said(menu, desktop='fedora45-gnome-wayland', placement='container') == ([extension], {extension})
    assert said(menu, desktop='fedora45-kde-wayland', placement='container') == (['The menu is open.'], {'The menu is open.'})
    parts = [dict(key='start.tray', recipe=recipe) for recipe in ('tray.idle', 'tray.context_menu')]     # one result, without a recipe
    guest = dict(key='lifecycle.quit', recipe='lifecycle.quit', interactions=['tray.menu-quit'])
    listed = dict(key='two.menus', recipe='monitors.menus')      # only the release list has its actions
    shortcut = dict(recipe='menu_shortcut.closes_tray_menu', interactions=['shortcut.closes-tray-menu'])     # not an action of the tray
    for rows in ([menu], parts, [guest], [listed], [shortcut]):
        assert said(*rows) == ([extension], {extension}), rows
        for other in (dict(desktop=MINT), dict(result='failed')):
            assert all(extension not in words for words in (*said(*rows, **other)[0], *said(*rows, **other)[1])), rows
    login = [dict(key='release.gnome-relogin', recipe=recipe, interactions=[]) for recipe in ('monitors.before_login', 'monitors.after_login')]
    for rows in (login, [dict(key='update.notifications', recipe='update.notifications', interactions=[])]):
        assert said(*rows)[0] == [extension], rows       # once, though two recipes need it
        assert extension not in said(*rows, desktop=MINT)[0][0]
    assert said(dict(recipe='x.y', interactions=[SCROLL])) == (['The menu is open.'], {'The menu is open.'})
    assert said(dict(key='text.accuracy', recipe='text.accuracy', interactions=[]), desktop=MINT)[0] == ["with Tesseract's German data, which people install themselves"]
    known, surfaces = automated.claims(), {s['id'] for s in MODEL['surfaces']}
    for entry in automated.read('automation.json')['with']:
        assert set(entry) <= {'with', 'desktops', 'recipes', 'surface'} and ('recipes' in entry or 'surface' in entry)
        assert set(entry.get('recipes', ())) <= set(known) and entry.get('surface', 'tray') in surfaces
        assert set(entry.get('desktops', ())) <= {d['id'] for d in MODEL['desktops']} | automated.container_desktops(MODEL).keys()
        assert ';' not in entry['with']


def test_no_page_shows_a_link_that_gives_access(tmp_path, monkeypatch, capsys):
    value = 'made' + 'up0' * 7     # put together here, so that no secret scan takes it for one
    signed, proton = 'https://s3.example/a.png?X-Amz-' + 'Signature=' + value, 'https://drive.proton.me/urls/' + value + '#' + value
    coverage, output = tmp_path / 'coverage.json', tmp_path / 'map'
    build = ['build', '--coverage', str(max(RECORDS)), str(coverage), '--output', str(output), '--index']
    for field in ('sentence', 'shows'):
        coverage.write_text(json.dumps({'schemaVersion': 2, 'checks': [auto('passed', key=STICKY, **{field: 'It opened ' + signed})]}), encoding='utf-8')
        assert surface_map.main(build) != 0 and not list(output.glob('*.*'))
    said = ''.join(capsys.readouterr())
    assert 'the signature of an S3 link' in said and value not in said
    # The same for every other field, such as the recipe, which stands in for a missing key.
    coverage.write_text(json.dumps({'schemaVersion': 2, 'checks': [auto('passed', interactions=[SCROLL], recipe='k72.leak')]}), encoding='utf-8')
    assert surface_map.main(build) != 0 and not list(output.glob('*.*')) and 'private text: k72' in ''.join(capsys.readouterr())
    coverage.unlink()
    assert surface_map.main(build) == 0
    pages = {p.name: p.read_text(encoding='utf-8') for p in output.glob('*.*')}
    assert set(pages) == {'index.html', 'details.html', 'map.json'} and not any(value in text for text in pages.values())
    data = {**json.loads(pages['map.json'])}
    data['automation']['results'] = [auto('passed', key=STICKY, sentence='It works; it opened ' + signed)]
    assert towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})[0]['saw'] == ['It works']
    # Should one get through all the same, there is no new page at all, and not the detailed one in place of the front page.
    for path in output.glob('*.*'):
        path.unlink()
    monkeypatch.setattr(surface_map, 'load_releases', lambda *_: [{**stable((STICKY, 'passed')), 'tag': proton}])
    assert surface_map.main(build) != 0 and not list(output.glob('*.*'))
    assert 'a Proton link with its key, so nothing was written' in ''.join(capsys.readouterr())


def test_a_front_page_that_does_not_add_up_leaves_no_script_behind(tmp_path, monkeypatch):
    def wrong(*_):
        raise towers.PageError('it does not add up')
    monkeypatch.setattr(towers, 'verify', wrong)
    assert surface_map.main(['build', '--coverage', str(max(RECORDS)), '--output', str(tmp_path), '--index']) == 0
    assert (tmp_path / 'index.html').is_file() and not list(tmp_path.glob('captures/towers-actions*'))


@pytest.mark.parametrize('path', RECORDS, ids=lambda p: p.stem)
def test_fixed_since_names_only_issues_of_that_release(path):
    checks = json.loads(path.read_text(encoding='utf-8'))
    failed = {str(c.get('issue')) for c in checks['checks'] if c['result'] == 'failed'}
    fixes = towers.notes(checks['release']['tag']).get('fixedSince', {})
    assert set(fixes) <= failed and all(type(pull) is int for pull in fixes.values())


class Chrome:
    """Headless Chrome over its DevTools pipe, with the standard library only."""

    def __init__(self, profile):
        # A snap starts only through the session bus of a real login, which no test has (tests/__init__.py).
        found = [exe for exe in map(shutil.which, ('google-chrome', 'chromium', 'chromium-browser')) if exe and not exe.startswith('/snap/')]
        if not found:
            assert not os.environ.get('GITHUB_ACTIONS'), 'CI has Chrome'
            pytest.skip('needs Chrome')
        # Ubuntu 24.04's AppArmor refuses Chrome's sandbox to an unprivileged CI user.
        command = [found[0], '--headless=new', '--remote-debugging-pipe', '--user-data-dir=%s' % profile, '--no-first-run',
                   '--disable-gpu', '--disable-dev-shm-usage', *(['--no-sandbox'] if os.environ.get('CI') else []), 'about:blank']
        (ours_in, theirs_out), (theirs_in, ours_out) = os.pipe(), os.pipe()
        # The browser reads fd 3 and writes fd 4. Ubuntu's sh can't copy a descriptor above 9.
        self.process = subprocess.Popen(['bash', '-c', 'exec "$@" 3<&%d 4>&%d' % (theirs_in, theirs_out), 'bash', *command],
                                        pass_fds=(theirs_in, theirs_out), stdout=subprocess.DEVNULL)
        os.close(theirs_in), os.close(theirs_out)
        self.reader, self.writer, self.number, self.session, self.events = os.fdopen(ours_in, 'rb'), os.fdopen(ours_out, 'wb'), 0, None, []
        self.watchdog = threading.Timer(60, self.process.kill)  # a hang then ends as a closed pipe
        self.watchdog.start()
        self.session = self.send('Target.attachToTarget', targetId=self.send('Target.createTarget', url='about:blank')['targetId'], flatten=True)['sessionId']
        for domain in ('Page', 'Runtime', 'Network'):
            self.send(domain + '.enable')

    def close(self):
        self.watchdog.cancel()
        self.process.kill()
        self.process.wait()
        self.reader.close(), self.writer.close()

    def send(self, method, **params):
        self.number += 1
        message = {'id': self.number, 'method': method, 'params': params, **({'sessionId': self.session} if self.session else {})}
        self.writer.write(json.dumps(message).encode() + b'\0')
        self.writer.flush()
        while True:
            answer = self.read()
            if answer.get('id') == self.number:
                assert 'error' not in answer, answer
                return answer['result']
            self.events.append(answer)

    def read(self):
        text = bytearray()
        while (byte := self.reader.read(1)) != b'\0':
            assert byte, 'Chrome ended'
            text += byte
        return json.loads(text)

    def run(self, script):
        answer = self.send('Runtime.evaluate', expression='(async()=>{%s%s})()' % (UNTIL, script), awaitPromise=True, returnByValue=True)
        assert 'exceptionDetails' not in answer, answer
        return answer['result'].get('value')

    def open(self, address, width=1440, height=900):
        self.send('Emulation.setDeviceMetricsOverride', width=width, height=height, deviceScaleFactor=1, mobile=width < 600)
        self.send('Page.navigate', url='about:blank')
        self.send('Page.navigate', url=address)
        self.run("while (document.readyState !== 'complete' || !document.querySelector('main h1')) await new Promise(r => setTimeout(r, 20))")

    def arrive(self, address, fragment):
        """Wait until the page has gone on to an address by itself."""
        while not any(e['method'] == 'Page.frameNavigated' and (e['params']['frame']['url'], e['params']['frame'].get('urlFragment')) == (address, fragment)
                      for e in self.events):
            self.events.append(self.read())

    def press(self, key, code):
        text = {'text': '\r'} if key == 'Enter' else {}
        self.send('Input.dispatchKeyEvent', type='keyDown', key=key, code=key, windowsVirtualKeyCode=code, **text)
        self.send('Input.dispatchKeyEvent', type='keyUp', key=key, code=key, windowsVirtualKeyCode=code)


@pytest.fixture
def chrome(tmp_path):
    browser = Chrome(tmp_path / 'profile')
    yield browser
    browser.close()


# Waits until the page shows something, for at most five seconds (#3300).
UNTIL = "const until = async shown => { for (const end = Date.now() + 5000; !shown() && Date.now() < end;) await new Promise(r => setTimeout(r, 20)); };"

READ_TOWERS = """
const count = (root, kinds) => root.querySelectorAll(kinds.map(k => '.tile.' + k).join()).length;
return {total: document.querySelector('.proven h1').textContent, checks: document.querySelector('.sky h3 span')?.textContent,
  towers: [...document.querySelectorAll('.tower')].map(t => ({passed: count(t, ['passed']), failed: count(t, ['failed']),
    'not-run': count(t, ['not-run']), 'couldnt-run': count(t, ['couldnt-run'])})),
  table: Object.fromEntries([...document.querySelectorAll('.feature')].map(f => [f.querySelector('strong').textContent, [...f.querySelectorAll('.cell')].map(c => c.textContent)]))}"""


def test_build_labels_distinguish_completed_results_from_examples_and_blocked_attempts(tmp_path, chrome):
    draw_catalog(tmp_path / 'catalog')
    releases = surface_map.load_releases(RECORDS, MODEL)
    pictures = 'v26.1226.4-nightly'
    passed = auto('passed', recipe='x.y', interactions=[THEME], shownOn=FEDORA)
    failed = auto('failed', recipe='y.z', interactions=[SCROLL], issue=7, build='v26.1225.2-nightly', at='2026-12-25T02:00:00Z')
    blocked = auto('couldnt-run', recipe='w.v', interactions=[OTHER], build='v26.1225.3-nightly', at='2026-12-25T03:00:00Z')

    def labels(*rows, label=pictures):
        data = surface_map.build_page_data(MODEL, tmp_path / 'catalog', tmp_path, label=label, releases=releases, rows=rows)
        page = tmp_path / 'index.html'
        page.write_text(towers.page(data, tmp_path), encoding='utf-8')
        chrome.open(page.as_uri(), 390)
        why, actions, runs = chrome.run("""
          const why = document.querySelector('.proven .why').textContent;
          history.pushState(null, '', '#actions'); await route();
          const actions = document.querySelector('.intro small').textContent;
          history.pushState(null, '', '#automation'); await route();
          return [why, actions, document.querySelector('.runHeading small').textContent]""")
        assert actions == runs
        return why, runs

    why, runs = labels(passed, failed, blocked)
    assert 'span multiple builds' in why and f"used {failed['build']}. The example pictures show {pictures}." in why
    assert runs == f"Latest completed automated result · 25 Dec 2026, 02:00 UTC · {failed['build']}"
    assert chrome.run("return document.querySelector('.openCounts a.couldnt-run b').textContent.trim()") == '1'
    why, runs = labels(passed, blocked, label=passed['build'])
    assert 'span multiple builds' not in why and why.count(passed['build']) == 2 and passed['build'] in runs
    why, runs = labels({**passed, 'at': failed['at']}, failed)
    assert 'span multiple builds' in why and all(r['build'] not in why + runs for r in (passed, failed))
    assert runs == 'Latest completed automated results · 25 Dec 2026, 02:00 UTC'
    why, runs = labels({**passed, 'at': failed['at'], 'build': failed['build']}, failed, label='')
    assert 'example pictures' not in why and failed['build'] in why and failed['build'] in runs
    why, runs = labels(blocked)
    assert pictures in why and blocked['build'] not in why and 'published build' not in why
    assert runs == 'No completed automated results yet'


def test_the_page_says_how_many_results_are_being_run_again(site, chrome):
    chrome.open((site[0] / 'index.html').as_uri() + '#automation')
    said = [chrome.run("report.rerunning = %d; return Object.assign(document.createElement('p'), {innerHTML: proven()}).textContent" % n) for n in (0, 1, 41)]
    assert 'run again' not in said[0]
    assert ' 1 earlier result is being run again after a change to its check.' in said[1]
    assert ' 41 earlier results are being run again after a change to their checks.' in said[2]


def test_a_container_links_the_build_and_test_to_their_own_repositories(site, chrome):
    chrome.open((site[0] / 'index.html').as_uri() + '#actions')
    machine, links, label, action = chrome.run("""
      const run = automatic.find(r => r.placement === 'container');
      check(run);
      const facts = sheet.querySelector('dl').textContent, links = [...sheet.querySelectorAll('dl a')].map(a => a.href);
      actionDetail(action(run.interactions[0]));
      return [facts, links, checkRow(run), sheet.textContent]""")
    assert 'A virtual machine' not in machine and all('A container' in text for text in (machine, label, action))
    assert links == ['https://github.com/putgd/put.gd-desktop/commit/' + AUTO['commit'], 'https://github.com/putgd/test-harness/commit/' + 'c' * 40]
    chrome.send('Page.navigate', url=(site[0] / 'details.html').as_uri())
    detail, revisions = chrome.run("""
      await until(() => document.querySelector('#desktops .chip'));
      document.querySelector('[data-v=matrix]').click();
      document.querySelector('.matrix [data-i="scrollbar.auto-scroll"]').click();
      const pop = document.querySelector('.pop');
      return [pop.textContent, [...pop.querySelectorAll('a[href*="/commit/"]')].map(a => a.href)]""")
    assert 'container' in detail
    assert set(links) <= set(revisions)


def test_each_number_of_the_front_page_opens_a_list_of_just_as_many(site, chrome):
    address = (site[0] / 'index.html').as_uri()
    for width in (1440, 390):
        chrome.open(address, width)
        links = chrome.run("""return [...document.querySelectorAll('.proven h1 a, .proven .second a, .stat')].map(a => [a.getAttribute('href'), Number((a.querySelector('b') || a).textContent)])""")
        assert {link.split('/')[0] for link, _ in links} == {'#actions', '#runs', '#checks'} and len(links) > 5 and any(link == '#actions/both' for link, _ in links)
        for link, number in links:
            assert chrome.run("""
              document.querySelector(`a[href="%s"]`).click();
              const list = () => [...(modal.open ? sheet.querySelectorAll('a.item') : document.querySelectorAll('.place a.item'))];
              await until(() => (modal.open || document.querySelector('.place')) && list().length === %d);
              return [location.hash, list().length]""" % (link, number)) == [link, number]
            chrome.open(address, width)
    # The choice stays in the address, also under an action that was opened from the list.
    assert chrome.run("""
      history.pushState(null, '', '#actions/passed'); await route();
      document.querySelector('.place a.item').click(); await until(() => modal.open); closeSheet(); const kept = location.hash;
      history.pushState(null, '', '#actions'); await route();
      return [kept, choice, document.querySelectorAll('.place a.item').length]""") == ['#actions/passed', '', len(MODEL['interactions'])]


def test_an_action_says_where_it_passed_and_where_it_failed_and_one_without_a_result_says_only_that(site, chrome):
    chrome.open((site[0] / 'index.html').as_uri() + '#actions')
    said = chrome.run("""
      const cells = (...results) => desktops.map((d, k) => results[k] ? [results[k], [['2099-12-22T10:20:30Z', 'v99', results[k], 'deb', '']], results[k] === 'failed' ? [7] : []] : null);
      const mixed = {id: 'x', name: 'x', place: catalog.items[0].place, result: 'failed', passed: 'passed', cells: cells('passed', 'failed')};
      actionDetail(mixed); const one = sheet.textContent, tiles = $('.outcome', sheet).textContent;
      actionDetail({...mixed, result: 'passed', cells: cells(...desktops.map(() => 'passed'))}); const all = $('.outcome', sheet).textContent;
      actionDetail({...mixed, result: 'elsewhere', passed: 'elsewhere', cells: desktops.map((d, k) => k ? null : ['elsewhere', [['2099-12-22T10:20:30Z', 'v99', 'elsewhere', 'deb', '', desktops[1].id]], []])}); const other = $('.item, .desktop', sheet).textContent;
      actionDetail(catalog.items.find(i => i.result === 'untested' && !i.notHere));
      return [one, other, tiles, all, $('.outcome', sheet).textContent, sheet.textContent.includes('Results by desktop'), where(mixed, 'passed'), where(mixed, 'failed')]""")
    names = [d['label'].split('/')[0] for d in site[2]['desktops']]
    assert 'Issue #7' in said[0] and 'Passed. This test was shown to catch the fault on %s.' % names[1] in said[1] and said[2:] == ['PassedFailed', 'PassedPassed on every required desktop', 'Not tested yet', False, names[:1], names[1:2]]
    # Without a result too, a place where the action doesn't apply is said with its reason.
    assert chrome.run("""
      actionDetail({...catalog.items.find(i => i.result === 'untested' && !i.notHere), notHere: [[desktops[0].label, null, 'Only one desktop has it.']]});
      return [$('.outcome', sheet).textContent, sheet.textContent.includes('Results by desktop'), sheet.textContent.includes('Only one desktop has it.')]""") == ['Not tested yet', True, True]
    # What couldn't run is said beside a pass, in the list and on the closed row of the desktop, and so is a failure that nobody has explained.
    said = chrome.run("""
      const run = (result, format) => ['2099-12-22T10:20:30Z', 'v99', result, format, ''], x = {id: 'x', name: 'x', place: catalog.items[0].place, result: 'passed', passed: 'passed'};
      const mixed = {...x, cells: desktops.map((d, k) => k ? null : ['passed', [run('passed', 'deb'), run('couldnt-run', 'appimage')], []])};
      const split = {...x, result: 'failed', cells: desktops.map((d, k) => k > 1 ? null : [k ? 'failed' : 'passed', [run(k ? 'failed' : 'passed', 'deb')], []])};
      const none = {...x, result: 'untested', passed: '', cells: desktops.map(() => null), open: [[desktops[0].label, null], [desktops[1].label, 7]]};
      const lists = [mixed, split, none].map(i => FILTERS.filter(c => chosen(i, c))), text = html => Object.assign(document.createElement('p'), {innerHTML: html}).textContent;
      actionDetail(mixed); const row = $('.desktop summary .right', sheet).textContent; actionDetail(none);
      return [lists, row, where(mixed, 'couldnt-run'), $('.quiet', sheet).textContent, sheet.textContent.includes('issue #7'), text(breakdown([mixed, split, none, x && {...x, cells: split.cells.map((c, k) => k ? null : c)}], '')),
        text(breakdown([split, {...split, passed: 'elsewhere', cells: split.cells.map((c, k) => c && !k ? ['elsewhere', [run('elsewhere', 'deb')], []] : c)}], 'failed'))]""")
    assert said == [[['passed', 'couldnt-run'], ['passed', 'failed', 'both'], ['untested']], 'Couldn’t runPassed', [names[0] + ' (AppImage)'],
                    'A run failed on %s and nobody has explained it yet.' % names[0], True, '3 passed (1 of them failed elsewhere, 1 of them couldn’t run elsewhere)1 not tested yet',
                    '2 failed (1 of them passed elsewhere, 1 of them passed with a test shown elsewhere)']
    failed = next(r for r in chrome.run("return report.runs") if r['result'] == 'failed' and 'fixed' in r)
    text = chrome.run("check(automatic.find(a => a.id === '%s')); return sheet.textContent" % failed['id'])
    assert 'Fixed since, in a later build. See the fix, #88' in text and 'The version of the check that found this wasn’t recorded.' in text


def test_both_pages_show_an_open_failure_on_a_desktop_with_results(site, chrome):
    # The unconfirmed x.y run and the proven container pass in the site fixture share this action.
    chrome.open((site[0] / 'index.html').as_uri() + '#actions')
    listed, detail = chrome.run("""
      const link = document.querySelector('a.item[href="#action/scrollbar.auto-scroll"]');
      actionDetail(action('scrollbar.auto-scroll'));
      return [link.textContent, sheet.textContent]""")
    for text in (listed, detail):
        assert text.count('A run failed on Mint Cinnamon and nobody has explained it yet.') == 1 and BARE not in text
    chrome.send('Page.navigate', url=(site[0] / 'details.html').as_uri())
    pop = chrome.run("""
      await until(() => document.querySelector('#desktops .chip'));
      [...document.querySelectorAll('#desktops .chip')].find(b => b.textContent === 'Mint Cinnamon/X11').click();
      document.querySelector('[data-v=matrix]').click();
      document.querySelector('.matrix [data-i="scrollbar.auto-scroll"][aria-label*="Mint Cinnamon/X11"]').click();
      return document.querySelector('.pop').textContent""")
    assert pop.count('A run failed on Mint Cinnamon/X11 and nobody has explained it yet.') == 1
    assert 'container' in pop and 'Not tested yet on' not in pop and BARE not in pop


def test_each_scroll_check_shows_its_own_open_run_beside_a_pass(tmp_path, chrome):
    desktop = 'debian-kde-wayland'
    checks = {'scroll.by-hand': 'scroll.by_hand', 'scroll.lose-and-find': 'scroll.lost_and_found',
              'scroll.hotkey-drag': 'scroll.hotkey_and_drag'}
    rows = [auto('passed', desktop=desktop, placement='guest', key=key, recipe=recipe) for key, recipe in checks.items()]
    facts = [dict(proven.fact(r), placement='container', at='2026-12-22T01:00:00Z') for r in rows]
    failures = evidence_results.open_failures(rows, facts)
    # This record passed all three checks on Debian. A future release may not.
    record = surface_map.HERE / 'coverage/2026-12-21-v26.1221.9027.json'
    releases = surface_map.load_releases([record], MODEL)
    data = surface_map.build_page_data(MODEL, None, '.', releases=releases, rows=rows, failures=failures)
    assert set(data['checksUnexplained']) == set(checks)
    assert data['release'] == surface_map.load_releases([record], MODEL)[0]
    assert [r['result'] for r in data['automation']['results']] == ['passed'] * 3
    (tmp_path / 'index.html').write_text(towers.page(data, tmp_path), encoding='utf-8')
    (tmp_path / 'details.html').write_text(surface_map.render(data), encoding='utf-8')
    chrome.open((tmp_path / 'index.html').as_uri() + '#actions')
    warning = 'Unconfirmed automated failure · Debian KDE/Wayland · DEB · A container'
    for key in checks:
        listed, run, stable_check, detail, mixed, action_only = chrome.run("""
          const key = %s, same = c => c.key === key, rows = released.filter(same), pass = automatic.find(same);
          check(rows.find(c => c.desktop === 'debian-kde-wayland' && c.package === 'deb'));
          const stable = sheet.textContent;
          check(pass);
          const action = {...pass, isCheck: false, result: 'failed'};
          return [grouped(rows), grouped([pass]), stable, sheet.textContent, grouped([action, pass]), grouped([action])]""" % json.dumps(key))
        assert warning not in action_only
        for text in (listed, run, stable_check, detail, mixed):
            assert text.count(warning) == 1 and 'Passed' in text, (key, text)
    assert chrome.run("""
      checkList('', 'mint-cinnamon-x11', '');
      return sheet.textContent.includes('Unconfirmed automated failure')""") is False
    chrome.send('Page.navigate', url=(tmp_path / 'details.html').as_uri())
    cells, other = chrome.run("""
      await until(() => document.querySelector('#desktops .chip'));
      document.querySelector('[data-v=checks]').click();
      const cells = [...document.querySelectorAll('.checks .list tr')].filter(r => r.querySelector('.auto'))
        .map(r => [r.cells[1].textContent, r.cells[2].textContent]);
      [...document.querySelectorAll('#desktops .chip')].find(b => b.textContent === 'Mint Cinnamon/X11').click();
      return [cells, document.querySelector('.checks').textContent]""")
    assert len(cells) == 3 and 'Unconfirmed automated failure' not in other
    for stable_cell, runs in cells:
        assert 'Unconfirmed automated failure' not in stable_cell and 'passed' in stable_cell
        assert 'passed' in runs and runs.count('Unconfirmed automated failure · Debian KDE/Wayland · deb · container') == 1


def test_both_pages_say_where_an_action_does_not_apply(site, chrome, tmp_path):
    names = {d['id']: d['label'] for d in site[2]['desktops']}
    entry = next(a for a in proven.agreed() if 'notHere' in a and a['recipe'] == 'selectors.bar_drag')
    chrome.open((site[0] / 'index.html').as_uri() + '#actions')
    said = chrome.run("""
      const i = catalog.items.find(i => i.id === 'bar.drag'); actionDetail(i);
      return [notHere(i)[0], [...sheet.querySelectorAll('.item')].map(r => r.textContent), document.querySelector('a.item[href="#action/bar.drag"]').textContent]""")
    row = names[entry['desktop']] + entry['notHere'] + 'Doesn’t apply'
    text = "Object.assign(document.createElement('p'), {innerHTML: %s}).textContent"
    assert chrome.run('return ' + text % "desktopRow('Here', null, [['Here', 'appimage', 'Only one package.']])") == 'HereAppImage: Only one package.Doesn’t apply'
    assert row in said[1] and said[0].startswith('Doesn’t apply on ') and names[entry['desktop']].split('/')[0] in said[0] and said[0] in said[2]
    # A check without an action says it on its own sheet.
    login = next(a for a in proven.agreed() if 'notHere' in a and a['recipe'] == 'monitors.before_login')
    sheet = chrome.run("check(released.find(c => c.key === 'release.gnome-relogin')); return [...sheet.querySelectorAll('.item')].map(r => r.textContent)")
    assert sheet.count(names[login['desktop']] + login['notHere'] + 'Doesn’t apply') == 1

    def clicked(page):
        chrome.send('Page.navigate', url=page.as_uri())
        chrome.run("while (document.readyState !== 'complete' || !document.querySelector('#desktops .chip')) await new Promise(r => setTimeout(r, 20))")
        return chrome.run("""
          [...document.querySelectorAll('#desktops .chip')].find(b => b.textContent === '%s').click();
          const dot = [...document.querySelectorAll('.row')].find(r => r.querySelector('.lbl')?.title === 'bar.drag').querySelector('.d'); dot.click();
          return [dot.title, document.querySelector('.pop').textContent, document.getElementById('counts').textContent]""" % names[entry['desktop']])
    said = clicked(site[0] / 'details.html')
    assert said[0].endswith(" — doesn't apply") and "doesn't apply: " + entry['notHere'] in said[1] and "don't apply here" in said[2]
    # A check says it in the list of checks, once for all desktops with the same reason.
    listed = chrome.run("document.querySelector('#desktops .chip').click(); document.querySelector('#views [data-v=checks]').click(); return [...document.querySelectorAll('.checks .on-map')].map(r => r.textContent)")
    line = next(t for t in listed if t.startswith("Doesn't apply on ") and t.endswith(': ' + login['notHere']))
    assert names[login['desktop']] in line and line.split(': ')[0].count(',') == sum(a.get('notHere') == login['notHere'] and a['recipe'] == login['recipe'] for a in proven.agreed()) - 1
    # A failure with another package that nobody has confirmed yet is still said, and the action is still open there.
    before, data, after = re.split('(?<=id="data">)(.*?)(?=</script>)', (site[0] / 'details.html').read_text(encoding='utf-8'), maxsplit=1, flags=re.S)
    data = json.loads(data)
    item = next(i for i in data['interactions'] if i['id'] == 'bar.drag')
    item.update(desktops={}, notHere={entry['desktop']: [{'why': 'Only one package.', 'package': 'appimage'}]}, unexplained={entry['desktop']: 7})
    (tmp_path / 'other.html').write_text(before + json.dumps(data).replace('<', '\\u003c') + after, encoding='utf-8')
    said = clicked(tmp_path / 'other.html')
    assert said[0].endswith(' — not tested yet') and "doesn't apply (AppImage): Only one package." in said[1]
    assert "A run failed on %s and isn't confirmed yet, issue #7" % names[entry['desktop']] in said[1]


def test_no_page_says_anything_of_older_results(site):
    texts = [p.read_text(encoding='utf-8') for p in (*site[0].glob('*.html'), *site[0].glob('captures/*.js'))]
    assert len(texts) == 3 and BARE not in ''.join(texts)
    for word in ('proof kept', 'in October', 'arlier build', 'no-proof', 'artly tested', 'Nothing recorded'):
        assert not any(word in text for text in texts), word


def test_a_run_on_the_wrong_desktop_fails_the_page_check(site):
    folder, _, data = site
    page = (folder / 'index.html').read_text(encoding='utf-8')
    report = json.JSONDecoder().raw_decode(page, page.index('const report = ') + len('const report = '))[0]
    catalog = json.loads((folder / report['catalog']).read_text(encoding='utf-8').removeprefix('window.catalog=').rstrip(';\n'))
    run = next(r for r in report['runs'] if r.get('desktop') == MINT)
    wrong = page.replace(towers.encode(run), towers.encode({**run, 'desktop': FEDORA}))
    with pytest.raises(towers.PageError, match='runs by desktop and feature'):
        towers.verify(data, folder, wrong, catalog)


def test_automated_totals_and_links_by_desktop_and_feature(site, chrome):
    folder, _, data = site
    runs = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
    address = (folder / 'index.html').as_uri()
    chrome.open(address + '#automation', 1280, 800)
    assert chrome.run("""
        return Object.fromEntries([...document.querySelectorAll('.openCounts a')].map(a =>
          [a.hash, Number(a.querySelector('b').firstChild.textContent)]))""") == {
              link: n for link, n in [('#runs///failed', sum(r['result'] == 'failed' for r in runs)),
                                      ('#runs///couldnt-run', sum(r['result'] == 'couldnt-run' for r in runs)),
                                      ('#actions/untested', data['counts']['untested'])] if n}
    tables = chrome.run("""
        await document.fonts.ready;
        return [...document.querySelectorAll('.runs')].map(t => [...t.tBodies[0].rows].map(row => ({
          bottom: row.getBoundingClientRect().bottom,
          numbers: [...row.cells].slice(1).map(c => Number(c.textContent.replaceAll(',', ''))),
          links: [...row.querySelectorAll('a')].map(a => decodeURIComponent(a.hash))
        })))""")
    desktops, features = tables
    assert len(desktops) >= len(data['desktops']) and desktops[-1]['bottom'] <= 800
    failures = [r['numbers'][2] for r in features]
    assert failures == sorted(failures, reverse=True)
    for table in tables:
        assert sum(row['numbers'][0] for row in table) == len(runs)
        for row in table:
            if not row['links']:
                assert row['numbers'] == [0] * 4
                continue
            _, area, desktop, _ = row['links'][0].split('/')
            group = [r for r in runs if (not area or r['area'] == area) and (not desktop or r.get('desktop', 'other') == desktop)]
            counts = Counter(automated.state(r) for r in group)
            assert row['numbers'] == [len(group), counts['passed'], counts['failed'], counts['couldnt-run']]
            assert set(row['links']) == {f'#runs/{area}/{desktop}/{s}' for s in ['', *counts]}
    # Opening a feature and choosing a desktop still gives the address of the old matrix cell.
    area = features[0]['links'][0].split('/')[1]
    expected = sum(r['area'] == area and r.get('desktop') == MINT for r in runs)
    assert chrome.run("""
        $('#rows th a').click();
        const on = $('#onDesktop'); on.value = %s; on.dispatchEvent(new Event('change'));
        return [decodeURIComponent(location.hash), document.querySelectorAll('#matches a.item').length]"""
                      % json.dumps(MINT)) == [f'#runs/{area}/{MINT}/', expected]


def test_a_reader_gets_the_recorded_numbers_at_every_size_and_reaches_everything_by_keyboard(site, chrome):
    folder, record, data = site
    address = (folder / 'index.html').as_uri()
    live = [d['id'] for d in data['desktops']]
    dropped = {d['id'] for d in MODEL['droppedDesktops']}

    def place(row):
        return 'retired' if row.get('desktop') in dropped else row.get('desktop', 'other')
    checks, shown = record['checks'], [*live, 'other', 'retired']
    # The towers and the table against the release's own record.
    chrome.open(address)
    seen = chrome.run(READ_TOWERS)
    runs = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
    proven = '%d of %d actions tested and passed' % (sum(any(c['functional'] == 'passed' for c in i['desktops'].values()) for i in data['interactions']), len(MODEL['interactions']))
    assert (seen['total'], seen['checks']) == (proven, str(len(checks))) and not proven.startswith('0 ')
    assert [+Counter(t) for t in seen['towers']] == [Counter(c['result'] for c in checks if place(c) == d) for d in shown]
    for area in {c['area'] for c in checks}:
        here = [[c['result'] for c in checks if c['area'] == area and place(c) == d] for d in shown]
        assert seen['table'][area] == ['%d/%d' % (r.count('passed'), len(r)) if r else '·' for r in here]
    # The automated runs, each with the desktop, build and time that its results file has.
    chrome.open(address + '#automation')
    assert chrome.run("return document.querySelector('h1').textContent") == proven
    texts = chrome.run("await loadCatalog(); return report.runs.map(r => (check(automatic.find(a => a.id === r.id)), [r.build, r.at, sheet.textContent]))")
    assert len(texts) == len(runs) and all(build in text and at[11:16] + ' UTC' in text for build, at, text in texts)
    # Every link on every page leads to something, and no page is wider than the phone or the tablet.
    for width in (1440, 900, 390):
        links = set()
        for name in ('#release', '#actions', '#automation', '#checks///', '#runs///'):
            chrome.open(address + name, width)
            wide, found, dead = chrome.run("""
              await new Promise(r => setTimeout(r, 50));
              document.querySelectorAll('details').forEach(d => d.open = true);
              await new Promise(r => setTimeout(r, 50));
              return [document.documentElement.scrollWidth - innerWidth, [...document.querySelectorAll('a[href]')].map(a => a.getAttribute('href')),
                [...document.querySelectorAll('*')].filter(e => e.onclick && !e.matches('a,button,dialog')).length]""")
            assert wide <= 0 and not dead, (name, width)
            long = chrome.run("""
              const box = document.querySelector('.breakdown'); if (!box) return 0;
              box.innerHTML = '<span>12 passed (2 of them failed elsewhere, 1 of them couldn’t run elsewhere, 3 of them passed with a test shown elsewhere)</span>';
              return box.scrollWidth - box.clientWidth""")
            assert long <= 0, (name, width)
            links.update(found)
    assert len([x for x in links if x.startswith('#check/')]) == len(checks) and len([x for x in links if x.startswith('#action/')]) == len(MODEL['interactions'])
    assert all((folder / x).is_file() for x in links if not x.startswith(('#', 'https://github.com/putgd/put.gd-desktop/')))
    lost = chrome.run("""
      const lost = [];
      for (const link of %s) {
        history.pushState(null, '', link);
        await route();
        if (modal.open && sheet.querySelector('h2').textContent === 'Result not found') lost.push(link);
      }
      return lost""" % json.dumps(sorted(x for x in links if x.startswith('#') and x != '#main')))
    assert lost == []
    # With the keyboard alone: Tab reaches every control, Enter opens a tower, Escape goes back to it.
    chrome.open(address)
    wanted = chrome.run("window.seen = new Set(); return document.querySelectorAll('a[href],button,input,select,summary').length")
    for _ in range(wanted):
        chrome.press('Tab', 9)
        chrome.run('seen.add(document.activeElement)')
    assert chrome.run("return [...document.querySelectorAll('a[href],button,input,select,summary')].filter(e => !seen.has(e)).map(e => e.outerHTML)") == []
    chrome.run("document.querySelector('.tower').focus()")
    chrome.press('Enter', 13)
    assert chrome.run("return [modal.open, location.hash]") == [True, '#checks//%s/' % live[0]]
    # The heading says what the filters show.
    assert chrome.run("""
      $('#onDesktop').value = ''; $('#withResult').value = 'passed'; $('#withResult').onchange();
      return [$('#sheetTitle').textContent, location.hash]""") == ['Passed', '#checks///passed']
    # A link to results that no longer exist lists everything, and says so.
    assert chrome.run("checkList('', '', 'couldnt-run'); return [$('#sheetTitle').textContent, $('#withResult').value]") == ['All release checks', '']
    chrome.press('Escape', 27)
    assert chrome.run("return [modal.open, document.activeElement === document.querySelector('.tower')]") == [False, True]
    # Back from a list of release checks, the automated page searches its own results again.
    chrome.open(address + '#automation')
    assert chrome.run("""
      history.pushState(null, '', '#checks///'); await route(); const list = checks === released;
      history.back(); await until(() => !modal.open); return [list, modal.open, checks === automatic]""") == [True, False, True]
    # App actions also show the latest completed result.
    assert chrome.run("history.pushState(null, '', '#actions'); await route(); return document.querySelector('.intro small').textContent.includes('Latest completed automated result')") is True
    # An address from before this page goes on to the detailed map, and nothing left the folder or failed.
    chrome.send('Page.navigate', url='about:blank')
    chrome.send('Page.navigate', url=address + '#something')
    chrome.arrive((folder / 'details.html').as_uri(), '#something')
    wrong = [e for e in chrome.events if e['method'] == 'Runtime.exceptionThrown' or e['method'] == 'Network.loadingFailed' and not e['params'].get('canceled')
             or e['method'] == 'Network.requestWillBeSent' and not e['params']['request']['url'].startswith(('file:', 'data:', 'about:'))]
    assert wrong == []
