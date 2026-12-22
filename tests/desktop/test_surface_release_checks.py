"""The public map must not show a stable release's result as better, newer or more private than it is."""
import json
import re
import subprocess
import sys

import pytest

from tools.lab.surface_map import automated, release_checks, surface_map

MODEL = surface_map.load_model()
RECORDS = sorted((surface_map.HERE / 'coverage').glob('*-v[0-9]*.json'))
TAG = 'v1.2.3'
THEME, OTHER, QUIT = 'settings.theme', 'settings.update-toggle', 'tray.menu-quit'
OCTOBER = [('v26.1030.3203-nightly', '2026-10-30')]
MINT, FEDORA = 'mint-cinnamon-x11', 'fedora-gnome-wayland'


def release(*checks, at='2026-12-21T00:00:00Z', tag=TAG):
    return {'tag': tag, 'at': at, 'checks': [
        {'id': n, 'result': result, 'desktop': desktop, 'package': 'deb', 'interactions': [iid]}
        for n, (iid, desktop, result) in enumerate(checks)]}


def october(iid, desktop, functional):
    return surface_map.make_entry(iid, desktop, 'deb', functional, at='2026-10-30T00:00:00Z', build='cc9d9410d6e982dd93d58bcfda82f112c44a82f6')


def test_a_release_result_replaces_the_old_one_and_a_failure_beats_a_pass():
    entries = [october(THEME, MINT, 'passed'), october(THEME, FEDORA, 'passed'), october(OTHER, MINT, 'passed')]
    summary = surface_map.summarise(MODEL, entries, [release(
        (THEME, MINT, 'passed'), (THEME, MINT, 'failed'), (OTHER, MINT, 'not-run'), (QUIT, MINT, 'not-run'))])
    mint = summary[THEME]['desktops'][MINT]
    assert (mint['functional'], mint['old'], mint['older']['builds']) == ('failed', False, OCTOBER)
    assert summary[THEME]['functional'] == 'failed'
    # Only October has a result here, so it stays marked old, with its build and date.
    fedora = summary[THEME]['desktops'][FEDORA]
    assert (fedora['old'], fedora['builds']) == (True, OCTOBER)
    # A check nobody ran neither hides the old result nor counts as one.
    assert summary[OTHER]['desktops'][MINT]['old'] and summary[OTHER]['old']
    assert summary[QUIT]['functional'] == 'not-run'


def test_an_optional_desktop_failure_and_a_missing_desktop_both_keep_an_interaction_from_green():
    required = [d['id'] for d in MODEL['desktops'] if d.get('required', True)]
    everywhere = [(THEME, d, 'passed') for d in required]

    def overall(*checks):
        return surface_map.summarise(MODEL, [], [release(*checks)])[THEME]['functional']
    assert overall(*everywhere) == 'passed'
    assert overall(*everywhere[1:]) == 'partial'
    assert overall(*everywhere, (THEME, MINT, 'not-run')) == 'partial'
    assert overall(*everywhere, (THEME, 'omarchy-hyprland-wayland', 'failed')) == 'failed'


def test_the_next_stable_turns_the_last_one_into_an_earlier_result():
    summary = surface_map.summarise(MODEL, [], [release((THEME, MINT, 'passed'), (THEME, FEDORA, 'failed')),
                                               release((THEME, MINT, 'passed'), at='2027-01-31T00:00:00Z', tag='v2')])
    cells = summary[THEME]['desktops']
    assert (cells[MINT]['builds'][0][0], cells[MINT]['old'], cells[MINT]['older']['builds'][0][0]) == ('v2', False, TAG)
    assert (cells[FEDORA]['builds'][0][0], cells[FEDORA]['old']) == (TAG, True)


def test_what_the_next_stable_leaves_out_keeps_the_last_stables_result_marked_old():
    entries = [surface_map.make_entry(THEME, MINT, 'deb', 'passed', 'frames', at='2026-10-30T00:00:00Z', build='b5613bfc3a6c')]
    first = release((THEME, MINT, 'failed'))
    left_out = surface_map.summarise(MODEL, entries, [first, release(at='2027-01-31T00:00:00Z', tag='v2')])[THEME]
    assert (left_out['functional'], left_out['old']) == ('failed', True)
    # The pictures are October's, whichever stable they now sit beside.
    again = release((THEME, MINT, 'passed'), at='2027-01-31T00:00:00Z', tag='v2')
    cell = surface_map.summarise(MODEL, entries, [first, again])[THEME]['desktops'][MINT]
    assert (cell['older']['builds'][0][0], cell['visualBuilds']) == (TAG, [('v26.1030.2516-nightly', '2026-10-30')])


def test_an_old_result_names_every_build_behind_it():
    entries = [october(THEME, MINT, 'passed'), surface_map.make_entry(
        THEME, MINT, 'deb', 'failed', at='2026-10-29T00:00:00Z', build='b5613bfc3a6c', host='boat', placement='boat')]
    cell = surface_map.summarise(MODEL, entries, [release()])[THEME]['desktops'][MINT]
    assert (cell['functional'], cell['builds']) == ('failed', [('v26.1030.2516-nightly', '2026-10-29'), *OCTOBER])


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
    summary = surface_map.summarise(MODEL, [], releases)[THEME]
    assert set(summary['desktops']) == {MINT} and summary['functional'] == 'partial'


AUTO = {'desktop': MINT, 'package': 'deb', 'placement': 'physical', 'build': 'v26.1222.1-nightly', 'commit': '0a1b2c3',
        'at': '2026-12-22T00:00:00Z', 'sentence': 'It works.'}
STICKY, SCROLL = 'scroll.sticky', 'scrollbar.auto-scroll'


def auto(result, **more):
    return {**AUTO, 'result': result, **more}


def stable(*checks):
    return {'tag': TAG, 'at': '2026-12-21T00:00:00Z', 'checks': [
        {'id': n, 'key': key, 'check': key, 'on_desktop': 'Mint', 'result': result, 'desktop': MINT, 'package': 'deb',
         'interactions': [SCROLL]} for n, (key, result) in enumerate(checks)]}


def cell(releases, rows):
    return surface_map.summarise(MODEL, [], releases, rows)[SCROLL]['desktops'][MINT]


def test_an_automated_pass_replaces_only_the_same_check_and_keeps_the_release_record():
    fixed = [auto('passed', key=STICKY, interactions=[SCROLL])]
    both = stable((STICKY, 'failed'), ('scroll.auto', 'failed'))
    assert cell([both], fixed)['functional'] == 'failed'
    alone = cell([stable((STICKY, 'failed'))], fixed)
    assert (alone['functional'], alone['builds'], alone['checks']) == ('passed', [('v26.1222.1-nightly', '2026-12-22')], [0])
    assert [c['result'] for c in both['checks']] == ['failed', 'failed']


def test_a_run_that_could_not_start_never_replaces_a_result():
    later = {'at': '2026-12-23T00:00:00Z', 'sentence': 'No window opened.'}
    rows = [auto('failed', key=STICKY, interactions=[SCROLL]), auto('couldnt-run', key=STICKY, interactions=[SCROLL], **later)]
    found = cell([stable((STICKY, 'passed'))], rows)
    assert found['functional'] == 'failed' and found['automated'][0]['lastTry']['sentence'] == 'No window opened.'
    untouched = cell([stable((STICKY, 'passed'))], rows[1:])
    assert untouched['functional'] == 'passed' and untouched['builds'][0][0] == TAG
    assert surface_map.summarise(MODEL, [], [], rows[1:])[SCROLL]['functional'] == 'couldnt-run'


def test_the_next_stable_makes_an_automated_result_an_earlier_one():
    rows, following = [auto('passed', interactions=[SCROLL], recipe='x.y')], {**stable((STICKY, 'failed')), 'at': '2027-01-31T00:00:00Z'}
    found = cell([stable(), following], rows)
    assert (found['functional'], found['older']['builds'][0][0]) == ('failed', 'v26.1222.1-nightly')


def test_a_check_counts_as_automated_only_where_it_ran_and_only_once_it_was_seen_to_fail():
    release_ = stable((STICKY, 'passed'))
    release_['checks'].append({**release_['checks'][0], 'id': 1, 'desktop': FEDORA, 'package': 'rpm', 'on_desktop': 'Fedora at 125%'})
    ran, red = auto('passed', key=STICKY, interactions=[SCROLL]), auto('failed', key=STICKY, interactions=[SCROLL], red=True)
    fedora = auto('passed', key=STICKY, desktop=FEDORA, package='rpm')

    def states(*rows):
        runs = surface_map.automation(MODEL, [], [release_], rows)
        return runs['checks'][0]['state'], runs['checks'][1]['state'], runs['interactions'][SCROLL]['state']
    assert states(ran) == ('script', 'script', 'script')
    assert states(red)[0] != 'automated' and states(red)[2] != 'automated'
    assert states(ran, red) == ('automated', 'script', 'automated')
    # A result at 100% says nothing about the same check at 125%.
    assert states(ran, red, fedora)[1] == 'script'
    assert states(ran, red, {**fedora, 'scale': 125})[1] == 'automated'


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
        return cell([stable(('scroll.auto', 'failed' if result == 'passed' else 'passed'))], automated.load([path], MODEL))['functional']
    assert (state('failed'), state('passed')) == ('failed', 'passed')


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
    shown = json.dumps([data['automation'], data['reviews'], [i['desktops'] for i in data['interactions']]])
    assert not re.search(r'/home/|192\.168\.|"(?:m74|f44|d69|k72|nixos66|aurora-amd)"', shown)


def test_mark_never_overwrites_a_release_record(tmp_path):
    path = tmp_path / 'release.json'
    path.write_text(json.dumps({'schemaVersion': 2, 'release': {}, 'checks': []}), encoding='utf-8')
    with pytest.raises(surface_map.ModelError):
        surface_map.write_coverage(path, 'x', [])
