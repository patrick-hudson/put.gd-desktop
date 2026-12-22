"""The public map must not show a stable release's result as better, newer or more private than it is."""
import json
import re

import pytest

from tools.lab.surface_map import release_checks, surface_map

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
    assert set().union(*doc['checks']) <= {'id', 'area', 'check', 'on_desktop', 'result', 'package', 'issue',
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


def test_mark_never_overwrites_a_release_record(tmp_path):
    path = tmp_path / 'release.json'
    path.write_text(json.dumps({'schemaVersion': 2, 'release': {}, 'checks': []}), encoding='utf-8')
    with pytest.raises(surface_map.ModelError):
        surface_map.write_coverage(path, 'x', [])
