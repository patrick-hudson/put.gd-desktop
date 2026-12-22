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
from tools.lab.surface_map import automated, proven, release_checks, surface_map
from tools.lab.surface_map.towers import build as towers

MODEL = surface_map.load_model()
RECORDS = sorted((surface_map.HERE / 'coverage').glob('*-v[0-9]*.json'))
TAG = 'v1.2.3'
THEME, OTHER, QUIT = 'settings.theme', 'settings.update-toggle', 'tray.menu-quit'
OCTOBER = [('v26.1030.3203-nightly', '2026-10-30')]
MINT, FEDORA = 'mint-cinnamon-x11', 'fedora-gnome-wayland'
BARE, REPAIRED = 'Nobody kept the picture.', 'It was repaired later.'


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


def test_a_pass_from_before_the_title_named_more_is_only_a_part():
    model = {**MODEL, 'interactions': [{**i, 'titleSince': '2026-12-22'} if i['id'] == THEME else i for i in MODEL['interactions']]}
    entries = [october(iid, desktop, result) for iid in (THEME, OTHER) for desktop, result in ((MINT, 'passed'), (FEDORA, 'blocked'))]
    summary = surface_map.summarise(model, entries, [release((THEME, MINT, 'passed'))])
    assert (summary[THEME]['desktops'][MINT]['functional'], summary[THEME]['desktops'][MINT]['older']['functional']) == ('partial', 'partial')
    assert summary[THEME]['desktops'][FEDORA]['functional'] == 'blocked' and summary[OTHER]['desktops'][MINT]['functional'] == 'passed'
    # Something passed here, so it isn't blocked as a whole.
    assert surface_map.summarise(model, entries)[THEME]['functional'] == 'partial'
    # A failure stays one, and a pass since then counts in full.
    assert surface_map.summarise(model, entries, [release((THEME, MINT, 'failed'))])[THEME]['desktops'][MINT]['functional'] == 'failed'
    later = surface_map.summarise(model, entries, [release((THEME, MINT, 'passed'), at='2026-12-22T09:00:00Z')])
    assert later[THEME]['desktops'][MINT]['functional'] == 'passed'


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


def test_a_pass_without_a_kept_proof_is_never_counted_with_the_proven_ones():
    def page(rows=(), *checks):
        entries = [october(SCROLL, MINT, 'passed'), october(THEME, MINT, 'passed'), october(OTHER, MINT, 'blocked')]
        data = surface_map.build_page_data(MODEL, entries, None, '.', releases=[stable(*checks)], rows=list(rows))
        return data, {i['id']: i for i in data['interactions']}
    data, items = page([auto('no-proof', was='passed', recipe='x.y', interactions=[OTHER])], (STICKY, 'passed'))
    assert [items[i]['functional'] for i in (SCROLL, THEME, OTHER)] == ['no-proof'] * 3
    assert (data['counts']['passed'], data['counts']['no-proof']) == (0, 3)
    assert data['release']['checks'][0]['result'] == 'passed', 'the record itself stays as it is'
    # October's pass stays beside whatever came later, with its own date.
    before = {'at': '2026-10-30', 'package': 'deb'}
    assert items[SCROLL]['desktops'][MINT]['passedBefore'] == before
    # A proven pass counts, also beside others that aren't; one desktop alone never makes an action pass.
    data, items = page([auto('passed', recipe='x.y', interactions=[SCROLL]), auto('no-proof', recipe='x.z', interactions=[SCROLL])], (STICKY, 'passed'))
    cell = items[SCROLL]['desktops'][MINT]
    assert (cell['functional'], cell['old'], cell['passedBefore'], items[SCROLL]['functional']) == ('partial', False, before, 'partial')
    # No such pass hides a failure, and it makes neither a check nor an action count as automated.
    data, items = page([auto('no-proof', was='passed', key=STICKY, interactions=[SCROLL])], (STICKY, 'failed'))
    assert items[SCROLL]['functional'] == 'failed' and items[SCROLL]['how']['state'] == 'script'
    assert [c['state'] for c in data['automation']['checks'].values()] == ['script']
    # A check of two recipes needs a proof for each of them.
    parts = [auto('passed', key='k', recipe='a'), auto('no-proof', was='passed', key='k', recipe='b', at='2026-12-22T00:00:00Z')]
    assert [r['result'] for r in automated.join(parts, {'k': ['a', 'b']}) if r.get('key') == 'k'] == ['no-proof']
    assert [r['result'] for r in automated.join(parts[1:], {'k': ['a', 'b']}) if r.get('key') == 'k'] == ['couldnt-run'], 'one part is missing'
    parts[1]['was'] = 'failed'
    assert [r['result'] for r in automated.join(parts[1:], {'k': ['a', 'b']}) if r.get('key') == 'k'] == ['no-proof'], 'one failure is enough'
    later = {'at': '2026-12-23T00:00:00Z', 'build': 'v26.1223.1-nightly'}
    noted = automated.join([{**parts[0], 'newerFailure': later}, auto('passed', key='k', recipe='b')], {'k': ['a', 'b']})
    assert [(r['result'], r['newerFailure']) for r in noted if r.get('key') == 'k'] == [('passed', later)]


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


def test_a_stable_release_ends_no_automated_result():
    rows = [auto('failed', recipe='x.y', interactions=[SCROLL], issue=7), auto('passed', recipe='x.z', interactions=[THEME]),
            auto('passed', key=STICKY, recipe='a.b', interactions=[OTHER])]

    def page(hour):
        following = {**stable((STICKY, 'passed')), 'tag': 'v2', 'at': '2026-12-22T%s:00:00Z' % hour}
        following['checks'][0]['interactions'] = [SCROLL, THEME, OTHER]
        data = surface_map.build_page_data(MODEL, [], None, '.', releases=[stable((STICKY, 'passed')), following], rows=[{**r, 'at': '2026-12-22T10:00:00Z'} for r in rows])
        cells = {i['id']: i['desktops'][MINT] for i in data['interactions'] if i['id'] in (SCROLL, THEME, OTHER)}
        runs = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
        return data['counts'], runs, {i: (c['functional'], c['old'], c['issues'], [r['result'] for r in c['automated']]) for i, c in cells.items()}
    before, after = page('09'), page('12')
    assert after == before
    assert sorted((r['result'], r['interactions']) for r in after[1]) == [('failed', [SCROLL]), ('passed', [THEME]), ('passed', [OTHER])]
    # One action alone was proven beside the release's bare pass; the check that ran by itself takes that pass's place.
    assert after[2] == {SCROLL: ('failed', False, [7], ['failed']), THEME: ('partial', False, [], ['passed']), OTHER: ('passed', False, [], ['passed'])}


def test_a_pass_from_before_a_release_does_not_hide_what_failed_in_it():
    failed = {**stable((STICKY, 'failed')), 'at': '2026-12-22T12:00:00Z'}
    for at, wanted in (('2026-12-22T10:00:00Z', 'failed'), ('2026-12-22T14:00:00Z', 'passed')):
        assert cell([stable(), failed], [auto('passed', key=STICKY, interactions=[SCROLL], at=at)])['functional'] == wanted


def test_what_failed_in_a_release_stays_until_it_passes_later_however_many_releases_follow():
    first = {**stable((STICKY, 'failed')), 'at': '2026-12-22T12:00:00Z'}
    first['checks'][0]['issue'] = 99
    passed = lambda at, key=STICKY: auto('passed', key=key, interactions=[SCROLL], at=at)
    before, after = passed('2026-12-22T10:00:00Z'), passed('2026-12-22T14:00:00Z')
    for checks in ([(STICKY, 'not-run')], [], [('scroll.auto', 'passed')], [(STICKY, 'not-run'), ('scroll.auto', 'passed')]):
        releases = [first, *({**stable(*checks), 'tag': 'v' + day, 'at': '2026-12-%sT00:00:00Z' % day} for day in ('23', '24'))]
        for rows in ([], [before], [before, passed('2026-12-25T00:00:00Z', 'scroll.auto')]):
            found = cell(releases, rows)
            assert (found['functional'], found['issues']) == ('failed', [99]) and (TAG, '2026-12-22') in found['builds'], (checks, rows)
        assert (cell(releases, [after])['functional'], cell(releases, [after])['issues']) == ('passed', [])
    # Nor does the action as a whole pass, however well the other desktops did since.
    elsewhere = [auto('passed', key=STICKY, interactions=[SCROLL], desktop=d['id'], package='rpm', at='2026-12-25T00:00:00Z') for d in MODEL['desktops'] if d['id'] != MINT]
    for checks in ([(STICKY, 'not-run')], []):
        releases = [first, {**stable(*checks), 'tag': 'v23', 'at': '2026-12-23T00:00:00Z'}]
        assert surface_map.summarise(MODEL, [], releases, elsewhere)[SCROLL]['functional'] == 'failed'
        assert surface_map.summarise(MODEL, [], releases, elsewhere + [after])[SCROLL]['functional'] == 'passed'
    # A later release in which it passed ends it too, and what an unproven run says does not.
    again = {**stable((STICKY, 'passed')), 'tag': 'v23', 'at': '2026-12-23T00:00:00Z'}
    assert cell([first, again], [before])['functional'] == 'passed'
    assert cell([first, {**stable(), 'at': '2026-12-23T00:00:00Z'}], [{**after, 'result': 'no-proof', 'was': 'x'}])['functional'] == 'failed'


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


def test_a_failure_counts_only_for_passes_of_the_same_version_of_the_check():
    old, new = ('tools/lab/surface_driver/recipes/scroll.py@' + c * 40 for c in 'ab')
    later = {'build': 'v26.1223.1-nightly', 'at': '2026-12-23T00:00:00Z'}

    def proven(ran, red):
        rows = [auto('passed', key=STICKY, interactions=[SCROLL], recipe='x.y', **ran),
                auto('failed', key=STICKY, interactions=[SCROLL], recipe='x.y', red=True, **red)]
        assert not [automated.malformed(row) for row in rows if automated.malformed(row)]
        states = surface_map.automation(MODEL, [], [stable((STICKY, 'passed'))], rows)
        state, = {states['checks'][0]['state'], states['interactions'][SCROLL]['state']}
        return state == 'automated'
    assert proven({'code': old}, {'code': old, **later}) and not proven({'code': old}, {'code': new})
    # A result from before the field: the same build has the same checks.
    assert proven({'code': old}, {}) and not proven({'code': old}, later) and not proven(later, {'code': old})
    assert proven({}, later)
    assert automated.malformed(auto('passed', key=STICKY, code='/home/me/scroll.py@' + 'a' * 40))
    parts = [auto('passed', key=STICKY, recipe=r, code=c) for r, c in (('a.one', new), ('a.two', old))]
    whole, = automated.join(parts, {STICKY: ['a.one', 'a.two']})
    assert whole['code'] == old + ' ' + new
    assert 'code' not in automated.join([parts[0], auto('passed', key=STICKY, recipe='a.two')], {STICKY: ['a.one', 'a.two']})[0]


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


def test_a_result_can_prove_its_check_and_no_app_action(tmp_path):
    path, places = tmp_path / 'run.json', {s['id']: [s['label'], []] for s in MODEL['surfaces']}

    def load(*rows):
        path.write_text(json.dumps({'schemaVersion': 2, 'checks': rows}), encoding='utf-8')
        found = automated.load([path], MODEL)
        run, = towers.automated_runs(surface_map.build_page_data(MODEL, [], None, '.', releases=[stable(('start.tray', 'passed'))], rows=found), places)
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
    shown = json.dumps([data['automation'], data['reviews'], [i['desktops'] for i in data['interactions']]])
    assert not re.search(r'/home/|192\.168\.|"(?:m74|f44|d69|k72|nixos66|aurora-amd)"', shown)


def test_mark_never_overwrites_a_release_record(tmp_path):
    path = tmp_path / 'release.json'
    path.write_text(json.dumps({'schemaVersion': 2, 'release': {}, 'checks': []}), encoding='utf-8')
    with pytest.raises(surface_map.ModelError):
        surface_map.write_coverage(path, 'x', [])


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
        auto('passed', **later, recipe='x.y', issue=7), auto('failed', **later, key=STICKY, sentence=REPAIRED),
        auto('failed', **{**later, 'at': '2099-12-22T11:00:00Z', 'build': 'v99.1222.2-nightly'}, recipe='x.y', sentence=BARE),
        auto('failed', **{**later, **proof}, recipe='x.y'), auto('failed', **{**later, **proof}, key=STICKY), auto('failed', **{**later, **proof}, recipe='x.z'),
        auto('passed', **later, recipe='y.z', sentence=BARE), auto('failed', **{**later, 'desktop': FEDORA, 'package': 'rpm'}, recipe='y.z', sentence=BARE),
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
    assert len(failures) == 1 and 'Broken on purpose.' not in everything and 'x.z' not in everything
    private = {m.group(0) for m in release_checks.PRIVATE.finditer(everything)}
    assert private <= {'credential', 'Credential', '~/'}  # names of controls and of a settings file


def front(rows):
    data = surface_map.build_page_data(MODEL, [], None, '.', releases=[stable()], rows=rows)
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
    # A proven pass that waits for a look at a newer failure stays in sight beside a newer result without a proof.
    run, = front([auto('no-proof', was='passed', recipe='x.y', interactions=both, newerFailure=later), auto('no-proof', was='failed', recipe='x.y', interactions=both, **later)])
    assert run['was'] == 'passed' and run['newerFailure'] == later


def test_a_virtual_machine_and_a_real_one_say_nothing_about_each_other():
    later = {'at': '2026-12-23T00:00:00Z', 'build': 'v26.1223.1-nightly'}
    for name in ({'recipe': 'x.y'}, {'recipe': 'x.y', 'key': STICKY}):
        rows = [auto('failed', placement='physical', interactions=[SCROLL], issue=7, **name), auto('passed', placement='guest', interactions=[SCROLL], **name, **later)]
        assert sorted((r['result'], r['placement']) for r in front(rows)) == [('failed', 'physical'), ('passed', 'guest')]
    parts = [auto('passed', key=STICKY, recipe='a', placement='guest', interactions=[SCROLL]), auto('passed', key=STICKY, recipe='b', placement='physical', interactions=[SCROLL])]
    assert {r['result'] for r in automated.join(parts, {STICKY: ['a', 'b']}) if 'key' in r} == {'couldnt-run'}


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
    data = surface_map.build_page_data(MODEL, [], None, '.', releases=[stable()], rows=[failed, passed])
    assert [r['result'] for r in data['automation']['results']] == ['failed']


def test_one_run_can_be_red_for_one_action_and_open_for_another():
    rows = [auto('failed', recipe='x.y', interactions=[SCROLL], issue=7), auto('no-proof', was='failed', recipe='x.y', interactions=[THEME])]
    runs = front(rows)
    assert sorted((r['result'], r['interactions'], r.get('issue')) for r in runs) == [('failed', [SCROLL], 7), ('no-proof', [THEME], None)]
    assert len({r['id'] for r in runs}) == 2


def test_the_front_page_shows_each_automated_result_once_and_no_run_that_was_broken_on_purpose():
    recipe = {'interactions': [SCROLL], 'recipe': 'x.y'}
    rows = [auto('failed', **recipe, build='v26.1221.1-nightly', at='2026-12-21T10:00:00Z'), auto('passed', recipe='x.y', interactions=[SCROLL, THEME]),
            auto('failed', **recipe, red=True, at='2026-12-23T00:00:00Z'), auto('failed', key=STICKY, interactions=[SCROLL]),
            auto('couldnt-run', **recipe, desktop=FEDORA, package='rpm', sentence='The window opened; it was read on m74'),
            # One recipe, two actions: a try that couldn't run doesn't hide the result of the other action.
            auto('passed', recipe='y.z', interactions=[SCROLL], package='rpm'),
            auto('couldnt-run', recipe='y.z', interactions=[THEME], package='rpm', at='2026-12-23T00:00:00Z'),
            *(auto('passed', key='package.identity', interactions=[SCROLL], package=p) for p in ('deb', 'appimage'))]
    data = surface_map.build_page_data(MODEL, [], None, '.', releases=[stable((STICKY, 'passed'))], rows=rows)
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
        data = surface_map.build_page_data(MODEL, [], None, '.', rows=[row])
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


def test_an_opened_pass_says_how_its_check_was_made_to_fail(monkeypatch):
    parts, key = next((e['recipes'], k) for k, e in automated.read('automation.json')['checks'].items() if len(e.get('recipes', ())) > 1)
    read = automated.read
    monkeypatch.setattr(automated, 'read', lambda name: {'The page was changed.': ['x.y', parts[0]], 'A press was left out.': [parts[1]]} if name == 'broken.json' else read(name))

    def broke(result, **more):
        data = surface_map.build_page_data(MODEL, [], None, '.', rows=[auto(result, interactions=[SCROLL], **more)])
        run, = towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})
        return run.get('broke')
    assert broke('passed', recipe='x.y') == ['The page was changed.']
    assert broke('passed', recipe='x.z') == [], 'the page then says only that it failed'
    assert broke('passed', key=key) == ['The page was changed.', 'A press was left out.'], 'each of its parts'
    assert broke('failed', recipe='x.y') is None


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
    surface_map.write_coverage(coverage, 'x', [surface_map.make_entry(SCROLL, MINT, 'deb', 'failed', receipt=proton, note='It opened ' + proton, at='2099-01-01T00:00:00Z')])
    assert surface_map.main(build) == 0
    pages = {p.name: p.read_text(encoding='utf-8') for p in output.glob('*.*')}
    assert set(pages) == {'index.html', 'details.html', 'map.json'} and not any(value in text for text in pages.values())
    assert surface_map.public_link('docs/lab/README.md') and not surface_map.public_link('https://example.invalid/home/someone/run')
    assert not surface_map.public_link('https://example.invalid/(distance=1.0, tolerance=2.0): actual=/home/someone/run reference=x')
    data = {**json.loads(pages['map.json'])}
    data['automation']['results'] = [auto('passed', key=STICKY, sentence='It works; it opened ' + signed)]
    assert towers.automated_runs(data, {s['id']: [s['label'], []] for s in MODEL['surfaces']})[0]['saw'] == ['It works']
    # Should one get through all the same, there is no new page at all, and not the detailed one in place of the front page.
    for path in output.glob('*.*'):
        path.unlink()
    monkeypatch.setattr(surface_map, 'public_text', lambda text: text)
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
        found = [exe for exe in map(shutil.which, ('google-chrome', 'chromium', 'chromium-browser')) if exe]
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
        answer = self.send('Runtime.evaluate', expression='(async()=>{%s})()' % script, awaitPromise=True, returnByValue=True)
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


READ_TOWERS = """
const count = (root, kinds) => root.querySelectorAll(kinds.map(k => '.tile.' + k).join()).length;
return {total: document.querySelector('h1 span').textContent, checks: document.querySelector('.sky h3 span')?.textContent,
  towers: [...document.querySelectorAll('.tower')].map(t => ({passed: count(t, ['passed', 'earlier']), failed: count(t, ['failed']),
    'not-run': count(t, ['not-run']), 'couldnt-run': count(t, ['couldnt-run']), 'no-proof': count(t, ['no-proof'])})),
  mixed: [...document.querySelectorAll('.stack')].filter(s => count(s, ['passed']) && count(s, ['no-proof'])).length,
  table: Object.fromEntries([...document.querySelectorAll('.feature')].map(f => [f.querySelector('strong').textContent, [...f.querySelectorAll('.cell')].map(c => c.textContent)]))}"""


def test_a_result_without_a_kept_proof_says_so_and_is_in_no_number_with_the_proven_ones(site, chrome):
    chrome.open((site[0] / 'index.html').as_uri() + '#automation')
    shown = chrome.run("""await loadCatalog();
      return report.runs.map(r => (check(automatic.find(a => a.id === r.id)), [r.key, r.desktop, $('.outcome').textContent, $('.record').textContent]))""")
    bare = {desktop: (state, text) for key, desktop, state, text in shown if key == 'y.z'}
    assert [bare[d][0] for d in (MINT, FEDORA)] == ['No proof kept'] * 2 and not any(s == 'No proof kept' for key, _, s, _ in shown if key != 'y.z')
    assert 'reported a pass on 22 Dec 2099, but no proof' in bare[MINT][1] and 'reported a failure on 22 Dec 2099, but no proof' in bare[FEDORA][1]
    for result in ('passed', 'failed', 'no-proof'):     # an action's row for each desktop, in the words of its own kind
        chrome.run("actionDetail({id: 'x', name: 'x', place: %s, result: '%s', old: false, cells: []})" % (json.dumps(MODEL['surfaces'][0]['id']), result))
        assert chrome.run("return $('.outcome').textContent") == {'passed': 'Passed', 'failed': 'Failed', 'no-proof': 'No proof kept'}[result]
    newer, = [text for key, _, state, text in shown if key == 'x.y']
    assert 'Failed on 22 Dec 2099, 11:00 UTC, not explained yet, v99.1222.2-nightly' in newer
    chrome.run("actionDetail(action(%s))" % json.dumps(SCROLL))
    assert 'A run failed, not explained yet: v99.1222.2-nightly' in chrome.run("return sheet.textContent")
    failed = next(text for key, _, state, text in shown if key == STICKY and state.startswith('Failed'))
    assert 'The version of the check that found this wasn’t recorded.' in failed and 'wasn’t recorded' not in ''.join(t for *_, s, t in shown if not s.startswith('Failed'))
    assert 'Fixed since, in a later build. See the fix, #88' in failed and chrome.run("return $('main .proven').textContent.includes('1 failed1 fixed since')")
    # October's pass keeps its own label and date under whatever is newer; the release's pass is never green here.
    chrome.run("""const c = released.find(c => c.id === report.checks.find(c => c.result === 'passed').id);
      sheet.innerHTML = desktopRow('Here', ['passed', 0, 0, [c.id], ['deb'], [], [], {at: '2026-10-30', package: 'deb'}]);""")
    assert chrome.run("return [...sheet.querySelectorAll('.item .status')].map(s => [s.className, s.textContent])") == [
        ['status no-proof', 'Passed, no proof kept'], ['status no-proof', 'Checked in October, no proof kept']]


def test_the_page_says_how_many_results_are_being_run_again(site, chrome):
    chrome.open((site[0] / 'index.html').as_uri() + '#automation')
    said = [chrome.run("report.rerunning = %d; return Object.assign(document.createElement('p'), {innerHTML: proven()}).textContent" % n) for n in (0, 1, 41)]
    assert 'run again' not in said[0]
    assert ' 1 earlier result is being run again after a change to its check.' in said[1]
    assert ' 41 earlier results are being run again after a change to their checks.' in said[2]


def test_under_the_number_of_proven_passes_stands_how_many_app_actions_they_cover(site, chrome):
    runs = towers.automated_runs(site[2], {s['id']: [s['label'], []] for s in MODEL['surfaces']})
    several = sum(r['result'] == 'passed' for r in runs) > 1
    covered, total = len({i for r in runs if r['result'] == 'passed' for i in r['interactions']}), len(MODEL['interactions'])
    for width in (1440, 390):
        chrome.open((site[0] / 'index.html').as_uri(), width)
        assert chrome.run("const b = document.querySelector('.proven .why b'); return [b.textContent, b.offsetHeight > 0]") == [
            '%s %d of %d app actions.' % ('They cover' if several else 'It covers', covered, total), True]
    # Two more passes that share an action, and a failure, which covers none.
    said = chrome.run("""
      const one = automatic.find(c => c.result === 'passed');
      automatic.length = 0;
      automatic.push({...one, interactions: ['a', 'b']});
      const alone = proven();
      automatic.push({...one, interactions: ['b', 'c']}, {...one, result: 'failed', interactions: ['d']});
      return [alone, proven()]""")
    assert 'It covers 2 of %d app actions.' % total in said[0] and 'They cover 3 of %d app actions.' % total in said[1]


def test_a_phone_says_too_that_no_proof_was_kept_of_what_a_release_record_says_passed(site, chrome):
    address = (site[0] / 'index.html').as_uri()
    chrome.open(address, 390)
    assert chrome.run("return innerWidth < 700 && getComputedStyle(document.querySelector('.phoneCount')).display !== 'none'")
    said = [t for t in chrome.run("return [...document.querySelectorAll('.phoneCount')].map(e => e.textContent)") if ' passed' in t]
    assert said and all(', no proof kept' in t for t in said if not t.startswith('0 of ')), said
    chrome.open(address + '#automation', 390)
    said = chrome.run("return [...document.querySelectorAll('.phoneCount')].map(e => e.textContent)")
    assert any(' passed' in t for t in said) and not any(' passed, no proof kept' in t for t in said), said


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
    proven = str(sum(r['result'] == 'passed' for r in runs))
    assert (seen['total'], seen['checks']) == (proven, str(len(checks))) and 0 < int(proven) < len(runs)
    grey = {'passed': 'no-proof'}
    assert [+Counter(t) for t in seen['towers']] == [Counter(grey.get(c['result'], c['result']) for c in checks if place(c) == d) for d in shown]
    for area in {c['area'] for c in checks}:
        here = [[c['result'] for c in checks if c['area'] == area and place(c) == d] for d in shown]
        assert seen['table'][area] == ['%d/%d' % (r.count('passed'), len(r)) if r else '·' for r in here]
    # The automated runs, each with the desktop, build and time that its results file has.
    chrome.open(address + '#automation')
    seen = chrome.run(READ_TOWERS)
    assert (seen['total'], seen['mixed']) == (proven, 0)
    assert [+Counter(t) for t in seen['towers']][:len(live)] == [Counter(r['result'] for r in runs if r.get('desktop') == d) for d in live]
    texts = chrome.run("await loadCatalog(); return report.runs.map(r => (check(automatic.find(a => a.id === r.id)), [r.build, r.at, sheet.textContent]))")
    assert len(texts) == len(runs) and all(build in text and at[11:16] + ' UTC' in text for build, at, text in texts)
    # Every link on every page leads to something, and no page is wider than the phone.
    for width in (1440, 390):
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
      $('#onDesktop').value = ''; $('#withResult').value = 'no-proof'; $('#withResult').onchange();
      return [$('#sheetTitle').textContent, location.hash]""") == ['Passed, no proof kept', '#checks///no-proof']
    # A link to results that no longer exist lists everything, and says so.
    assert chrome.run("checkList('', '', 'couldnt-run'); return [$('#sheetTitle').textContent, $('#withResult').value]") == ['All release checks', '']
    chrome.press('Escape', 27)
    assert chrome.run("return [modal.open, document.activeElement === document.querySelector('.tower')]") == [False, True]
    # Back from a list of release checks, the automated page searches its own results again.
    chrome.open(address + '#automation')
    assert chrome.run("""
      history.pushState(null, '', '#checks///'); await route(); const list = checks === released;
      history.back(); await new Promise(r => setTimeout(r, 200)); return [list, modal.open, checks === automatic]""") == [True, False, True]
    # The app actions name the release, also after the automated page.
    assert chrome.run("history.pushState(null, '', '#actions'); await route(); return document.querySelector('main').textContent.includes('Latest automated run')") is False
    # An address from before this page goes on to the detailed map, and nothing left the folder or failed.
    chrome.send('Page.navigate', url='about:blank')
    chrome.send('Page.navigate', url=address + '#something')
    chrome.arrive((folder / 'details.html').as_uri(), '#something')
    wrong = [e for e in chrome.events if e['method'] == 'Runtime.exceptionThrown' or e['method'] == 'Network.loadingFailed' and not e['params'].get('canceled')
             or e['method'] == 'Network.requestWillBeSent' and not e['params']['request']['url'].startswith(('file:', 'data:', 'about:'))]
    assert wrong == []
