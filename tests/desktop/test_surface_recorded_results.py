"""Results kept in put.gd-evidence: a bad file never stops the map, and a redraw never disturbs a nightly."""
import datetime as dt
import json
import os
from pathlib import Path
import shutil
import subprocess
from types import SimpleNamespace

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tests.desktop.test_surface_release_checks import draw_catalog
from tools.lab.surface_map import automated, evidence_results, redraw, surface_map
from tools.lab.surface_map.towers import build as towers

ROOT = Path(__file__).resolve().parents[2]
MODEL = surface_map.load_model()
ROW = {'key': 'scroll.sticky', 'interactions': ['scrollbar.auto-scroll'], 'desktop': 'mint-cinnamon-x11', 'package': 'deb',
       'placement': 'guest', 'result': 'passed', 'build': 'v26.1222.9030-nightly', 'commit': '0a1b2c3',
       'at': '2026-12-21T20:00:00Z', 'sentence': 'It works.'}
GOOD, OTHER = '2026-12-21-map-results-good', '2026-12-21-map-results-other'


COULDNT = {**ROW, 'result': 'couldnt-run'}      # which needs no proof


def results(*rows, **more):
    return json.dumps({'schemaVersion': 2, 'campaign': 'test', 'checks': rows or [ROW], **more})


@pytest.fixture
def evidence(tmp_path):
    """Commit files to a repository like put.gd-evidence, and return its address."""
    def commit(files):
        repository = tmp_path / 'evidence'
        env = {**{k: v for k, v in os.environ.items() if not k.startswith('GIT_')}, 'GIT_CONFIG_GLOBAL': os.devnull}
        for path, text in files.items():
            (repository / path).parent.mkdir(parents=True, exist_ok=True)
            if text is None:
                (repository / path).symlink_to('/etc/hostname')
            else:
                (repository / path).write_text(text, encoding='utf-8')
        for command in (['init', '-q', '-b', 'main'], ['config', 'uploadpack.allowFilter', 'true'], ['add', '-A'],
                        ['-c', 'user.name=Test', '-c', 'user.email=test@example.invalid', 'commit', '-q', '-m', 'Test']):
            subprocess.run(['git', *command], cwd=repository, env=env, check=True)
        return 'file://%s' % repository
    return commit


def build(output, *more):
    # With a picture, as the nightly draws it.
    capture = next(filter(None, (c for s in MODEL['surfaces'] for c in surface_map.surface_captures(s, []))))
    catalog = output.parent / 'catalog'
    catalog.mkdir(exist_ok=True)
    (catalog / (capture + '.png')).write_bytes(b'picture')
    assert surface_map.main(['build', '--catalog', str(catalog), '--output', str(output), '--index', *more]) == 0
    return json.loads((output / 'map.json').read_text(encoding='utf-8'))


def test_bad_files_are_skipped_and_the_good_ones_still_reach_the_map(evidence, tmp_path, capsys):
    remote = evidence({
        'records/README.md': '# Index',
        'records/%s/README.md' % GOOD: '# Good',
        'records/%s/mint.json' % GOOD: results({**COULDNT, 'sentence': 'No window opened.'}, {**ROW, 'sentence': 'Nobody saw it.'},
                                                    {**COULDNT, 'key': 'scroll.renamed'}),
        'records/%s/broken.json' % OTHER: '{"schemaVersion": 2, "checks": [',
        'records/%s/deep.json' % OTHER: '[' * 200000,
        'records/%s/large.json' % OTHER: results() + ' ' * evidence_results.MAX_BYTES,
        'records/%s/link.json' % OTHER: None,
        'records/%s/private.json' % OTHER: results({**ROW, 'recipe': 'k72'}),
        'records/%s/release.json' % OTHER: results(release={'tag': 'v99.1.1', 'at': '2026-12-21T00:00:00Z'}),
        'records/2026-12-21-something-else/mint.json': results({**ROW, 'result': 'failed'})})
    commit, names = evidence_results.fetch(tmp_path / 'fetched', remote)
    data = build(tmp_path / 'map', '--results', str(tmp_path / 'fetched'))
    assert [(r['sentence'], r['result']) for r in data['automation']['results']] == [('No window opened.', 'couldnt-run')], 'and not the pass of an unknown commit'
    source = data['automation']['source']
    assert source['commit'] == commit and len(commit) == 40 and source['files'] == 1
    assert source['skipped'] == ['%s_%s.json' % (OTHER, n) for n in ('release', 'private', 'deep', 'broken')]
    warnings = ''.join(capsys.readouterr())  # on GitHub they are annotations, on stdout
    assert '1 results are not shown, such as None: it does not name its check' in warnings
    assert 'large.json is larger' in warnings and "unknown check 'scroll.renamed'" in warnings and 'link.json' not in str(names)


def test_without_the_evidence_repository_the_map_is_drawn_from_this_one(tmp_path, capsys):
    with pytest.raises(subprocess.CalledProcessError):
        evidence_results.fetch(tmp_path / 'fetched', 'file://%s/missing' % tmp_path)
    alone, without = build(tmp_path / 'a'), build(tmp_path / 'b', '--results', str(tmp_path / 'fetched'))
    assert {**alone, 'generated': None} == {**without, 'generated': None}
    assert 'could not be fetched' in ''.join(capsys.readouterr())



def test_unexplained_failures_obey_the_same_desktop_rules(tmp_path, monkeypatch):
    fact = dict(recipe='editor.a', desktop='neon-kde-wayland', package='appimage', placement='container',
                at=ROW['at'], build=ROW['build'])
    nixos = dict(fact, desktop='nixos-kde-wayland')
    bad = [dict(fact, placement='guest'), dict(nixos, placement='physical'), dict(fact, desktop='nixos-kde-x11')]
    (tmp_path / 'runs.json').write_text(results(COULDNT, unexplained=[fact, nixos, *bad]))
    with pytest.raises(automated.ResultError, match='unknown desktop'):
        evidence_results.read_record(tmp_path)
    (tmp_path / 'source.json').write_text(json.dumps(dict(commit='d' * 40, files=['runs.json'])))
    warnings = []
    monkeypatch.setattr(evidence_results, 'warn', warnings.append)
    _, _, failures = evidence_results.load(tmp_path, MODEL)
    assert [evidence_results.proven.fact(failure) for failure in failures] == [fact, nixos]
    assert any('3 of 5' in warning for warning in warnings)


def test_container_results_need_a_clean_harness_and_keep_the_app_commit_separate(tmp_path):
    source = dict(commit='a' * 40, files='b' * 64, changed=False)
    row = dict(ROW, recipe='scroll.sticky', placement='container', source=source,
               at=dt.datetime.now(dt.timezone.utc).strftime(automated.TIME),
               code='tools/lab/surface_driver/recipes/scroll.py@' + 'c' * 40)
    unseen = [dict(row, desktop='fedora45-gnome-wayland', package='rpm', source=dict(source, changed=True)),
              {k: v for k, v in dict(row, package='arch').items() if k != 'source'},
              {k: v for k, v in dict(row, package='nix').items() if k != 'code'}]
    others = [dict(row, placement=p) for p in ('guest', 'physical')]
    (tmp_path / 'runs.json').write_text(results(row, *others, *unseen), encoding='utf-8')
    (tmp_path / 'source.json').write_text(json.dumps(dict(commit='d' * 40, files=['runs.json'])), encoding='utf-8')
    data = build(tmp_path / 'map', '--results', str(tmp_path))
    shown = {r['placement']: r for r in data['automation']['results']}
    assert len(data['automation']['results']) == 3 and set(shown) == {'guest', 'physical', 'container'}
    assert all(r['result'] == 'passed' and r['package'] == 'deb' for r in shown.values())
    assert not {'source', 'proof', 'olderCheck'} & shown['container'].keys()
    assert (shown['container']['buildCommit'], shown['container']['harnessCommit']) == (ROW['commit'], source['commit'])
    assert all('harnessCommit' not in shown[p] and shown[p]['olderCheck'] for p in ('guest', 'physical'))
    assert source['files'] not in json.dumps(data)


@pytest.mark.parametrize('broken', ['a wrong total', 'a bad picture', 'a missing file', 'private text', 'its code'])
def test_when_the_front_page_cannot_be_drawn_the_detailed_map_takes_its_place(broken, tmp_path, monkeypatch, capsys):
    monkeypatch.setenv('GITHUB_ACTIONS', 'true')
    record = json.loads(max((surface_map.HERE / 'coverage').glob('*-v[0-9]*.json')).read_text(encoding='utf-8'))
    catalog = tmp_path / 'catalog'
    draw_catalog(catalog)

    def drawn(output):
        path = tmp_path / 'record.json'
        path.write_text(json.dumps(record), encoding='utf-8')
        assert surface_map.main(['build', '--catalog', str(catalog), '--coverage', str(path), '--output', str(output), '--index']) == 0
        front, detailed = ((output / name).read_text(encoding='utf-8') for name in ('index.html', 'details.html'))
        assert detailed.startswith('<!DOCTYPE html>') and '<title>put.gd surface map</title>' in detailed
        return front == detailed, capsys.readouterr().out
    fell_back, said = drawn(tmp_path / 'good')
    assert not fell_back and '::warning' not in said
    if broken == 'a wrong total':
        record['release']['counts']['passed'] += 1
    elif broken == 'a bad picture':
        next(iter(sorted(catalog.glob('*.png')))).write_bytes(b'not a picture')
    elif broken == 'private text':
        record['checks'][0]['on_desktop'] = 'Mint on m74'
    else:
        copy = tmp_path / 'towers'
        shutil.copytree(towers.HERE, copy)
        monkeypatch.setattr(towers, 'HERE', copy)
        if broken == 'a missing file':
            (copy / 'page.js').unlink()
        else:
            monkeypatch.delattr(towers, 'page')
    fell_back, said = drawn(tmp_path / 'bad')
    assert fell_back and said.count('::warning') == 1 and 'the detailed map takes its place' in said


@pytest.mark.parametrize('change', [
    {'at': '2999-01-01T00:00:00Z'}, {'at': '2026-1-1T00:00:00Z'}, {'sentence': ['a']}, {'sentence': 'two\nlines'}, {'interactions': 'scroll'},
    {'interactions': [{}]}, {'desktop': []}, {'issue': True}, {'issue': '1'}, {'recipe': '<b>'}, {'build': None}, {'extra': 1},
    {'placement': 'pod'}, {'placement': 'container', 'package': 'ubuntu26.04'}])
def test_a_results_file_with_one_bad_row_is_refused(change):
    assert evidence_results.parse(results().encode())
    with pytest.raises(evidence_results.automated.ResultError):
        evidence_results.parse(results(ROW, {**ROW, **change}).encode())


@pytest.mark.parametrize('recipe,outcome', [
    ('scroll_pane.chrome', 'passed'), ('scroll_dolphin.varied_sizes', 'failed'),
    ('about_website.website_page', 'couldnt-run'), ('appimage_update.whole', 'unexplained'),
])
def test_private_results_rejected_before_warnings_or_publication(tmp_path, monkeypatch, recipe, outcome):
    failed = dict(ROW, recipe='ordinary.sibling', result='failed')
    trial = dict(ROW, recipe=recipe, result=outcome)
    text = (results(failed, unexplained=[evidence_results.proven.fact(trial)]) if outcome == 'unexplained'
            else results(failed, trial))
    path = tmp_path / 'mixed.json'
    path.write_text(text)
    for read in (lambda: evidence_results.parse(path.read_bytes()), lambda: surface_map.load_runs([path], MODEL),
                 lambda: evidence_results.proven.read([path])):
        with pytest.raises(automated.ResultError, match='private trial'):
            read()

    # A separate file with an ordinary failure still reaches the warning list.
    public = tmp_path / 'public.json'
    public.write_text(results(dict(failed, recipe='about_website.website')))
    (tmp_path / 'source.json').write_text(json.dumps(dict(commit='d' * 40, files=[path.name, public.name])))
    warnings = []
    monkeypatch.setattr(evidence_results, 'warn', warnings.append)
    rows, source, failures = evidence_results.load(tmp_path, MODEL)
    assert source['skipped'] == [path.name]
    assert [r['recipe'] for r in failures] == ['about_website.website']
    assert all(name not in str((rows, warnings)) for name in (recipe, failed['recipe']))

    monkeypatch.setenv('PUTGD_MAP_KEPT', str(tmp_path / 'kept'))
    monkeypatch.setattr(evidence_results.proven, 'hold', lambda *_: pytest.fail('derived a held result'))
    with pytest.raises(automated.ResultError, match='private trial'):
        evidence_results.publish([public, path], dry_run=True)


def test_private_controller_checked_before_copying_a_record(tmp_path, monkeypatch):
    path = tmp_path / 'results.json'
    path.write_text(results(dict(ROW, recipe='events.update_links', result='failed')))
    folder = tmp_path / 'trial'
    folder.mkdir()
    (folder / 'private-plan.json').touch()
    alias = folder / path.name
    alias.symlink_to(path)
    monkeypatch.setenv('PUTGD_MAP_KEPT', str(tmp_path / 'kept'))
    published = []

    def record(command):
        assert '--dry-run' in command
        published.append(json.loads((Path(command[3]) / path.name).read_bytes()))
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(evidence_results, 'subprocess', SimpleNamespace(run=record))
    with pytest.raises(automated.ResultError, match='private controller'):
        evidence_results.publish([alias], dry_run=True)
    assert not published
    assert evidence_results.publish([path], dry_run=True) == 0
    document, = published
    assert not document['checks']
    assert document['unexplained'] == [evidence_results.proven.fact(dict(ROW, recipe='events.update_links'))]


@pytest.mark.parametrize('number, shown', [((40, 1, None), 41), ((0, None, None), None)])
def test_the_page_gets_the_sum_of_the_results_that_are_being_run_again(number, shown, tmp_path):
    folder = tmp_path / 'fetched'
    folder.mkdir()
    for name, many in zip('abc', number):
        (folder / (name + '.json')).write_text(results(**({} if many is None else {'rerunning': many})), encoding='utf-8')
    (folder / 'source.json').write_text(json.dumps({'commit': 'a' * 40, 'files': ['a.json', 'b.json', 'c.json']}), encoding='utf-8')
    draw_catalog(tmp_path / 'catalog')
    record = max((surface_map.HERE / 'coverage').glob('*-v[0-9]*.json'))
    assert surface_map.main(['build', '--catalog', str(tmp_path / 'catalog'), '--coverage', str(record), '--results', str(folder),
                             '--output', str(tmp_path / 'map'), '--index']) == 0
    assert json.loads((tmp_path / 'map/map.json').read_text(encoding='utf-8'))['automation']['source'].get('rerunning') == shown
    assert '"rerunning":%d,' % (shown or 0) in (tmp_path / 'map/index.html').read_text(encoding='utf-8')


def test_what_nobody_explained_takes_the_pass_out_of_the_numbers(tmp_path, monkeypatch):
    monkeypatch.setattr(evidence_results.proven, 'sift', lambda rows, *_: (rows, []))     # as if all of them were proven
    monkeypatch.setattr(evidence_results.automated, 'claims', lambda: {'editor.a': {ROW['key']}})
    at = (dt.datetime.now(dt.timezone.utc) - dt.timedelta(days=1)).strftime(automated.TIME)
    later = {'at': at[:-3] + '59Z', 'build': 'v99.1.1-nightly'}
    fact = {'recipe': 'editor.a', **{k: ROW[k] for k in ('desktop', 'package', 'placement')}, **later}
    (tmp_path / 'a.json').write_text(results({**ROW, 'recipe': 'editor.a', 'at': at[:-3] + '00Z'}), encoding='utf-8')
    document = json.loads(results(unexplained=[fact]))
    (tmp_path / 'b.json').write_text(json.dumps({**document, 'checks': []}), encoding='utf-8')
    (tmp_path / 'source.json').write_text(json.dumps({'commit': 'a' * 40, 'files': ['a.json', 'b.json']}), encoding='utf-8')
    (row,), _, failures = evidence_results.load(tmp_path, MODEL)
    assert (row['result'], row['was'], row['newerFailure']) == ('no-proof', 'passed', later)
    said = []
    monkeypatch.setattr(evidence_results, 'warn', said.append)
    shown = surface_map.build_page_data(MODEL, None, '.', rows=[row], failures=failures)
    assert shown['counts']['untested'] == shown['counts']['total'] and 'editor.a on ' in said[0], 'the build names it'
    # Without a pass that it could outweigh, the build and the action still say that it failed.
    action = MODEL['interactions'][0]['id']
    monkeypatch.setattr(evidence_results.automated, 'claims', lambda: {'editor.a': {action}})
    (tmp_path / 'a.json').write_text(json.dumps({**document, 'checks': []}), encoding='utf-8')
    rows, _, failures = evidence_results.load(tmp_path, MODEL)
    shown = surface_map.build_page_data(MODEL, None, '.', rows=rows, failures=failures)
    assert (shown['counts']['untested'], shown['interactions'][0]['unexplained']) == (shown['counts']['total'], {ROW['desktop']: None}) and 'editor.a on ' in said[1]


@pytest.mark.parametrize('number', [-1, True, '41', 1.5, None, evidence_results.MAX_ROWS + 1])
def test_what_is_being_run_again_must_be_a_number(number):
    with pytest.raises(evidence_results.automated.ResultError):
        evidence_results.parse(results(rerunning=number).encode())


def test_text_of_a_result_cannot_end_the_data_or_start_a_script(tmp_path):
    folder = tmp_path / 'fetched'
    folder.mkdir()
    text = '<!--<script></script><img src=x onerror=alert(1)>'
    (folder / 'a.json').write_text(results({**COULDNT, 'sentence': text}), encoding='utf-8')
    (folder / 'source.json').write_text(json.dumps({'commit': 'a' * 40, 'files': ['a.json']}), encoding='utf-8')
    drawn = build(tmp_path / 'map', '--results', str(folder), '--rules', 'b' * 40)['automation']
    assert drawn['results'][0]['sentence'] == text and drawn['source']['rules'] == 'b' * 40
    page = (tmp_path / 'map/index.html').read_text(encoding='utf-8')
    assert 'onerror=alert' in page and '<img src=x' not in page and '<!--<script' not in page


def test_a_batch_is_published_once_under_a_lasting_name_and_redrawn_once(tmp_path, monkeypatch):
    commands = []
    monkeypatch.setattr(evidence_results.subprocess, 'run', lambda c, **_: commands.append(c) or subprocess.CompletedProcess(c, 0))
    files = [tmp_path / 'one.json', tmp_path / 'two.json']
    monkeypatch.setenv('PUTGD_MAP_KEPT', str(tmp_path / 'kept'))
    for path in files:
        path.write_text(results(COULDNT), encoding='utf-8')
    assert [evidence_results.publish(f) for f in (files, files[::-1])] == [0, 0]
    names = [c[c.index('--name') + 1] for c in commands if '--name' in c]
    assert len(names) == 2 and names[0] == names[1] and names[0].startswith('2026-12-21-map-results-')
    assert sum('map-redraw.yml' in c for c in commands) == 2
    commands.clear()
    files[0].write_text(results({**ROW, 'key': 'scroll.unknown'}), encoding='utf-8')
    with pytest.raises(evidence_results.automated.ResultError):
        evidence_results.publish(files)
    assert not commands


class GitHub:
    """The few answers of GitHub's API that a redraw asks for."""
    def __init__(self, status=None, expired=False, checked=(), head='1' * 40):
        self.status, self.expired, self.checked, self.head = status, expired, checked, head
        self.releases = [{'tag_name': t, 'published_at': at, 'prerelease': pre, 'draft': False} for t, at, pre in (
            ('v26.1222.9040', '2026-12-22T12:00:00Z', False), ('v26.1222.9030-nightly', '2026-12-22T11:00:00Z', True),
            ('sources-v26.1222.9040-files', '2026-12-22T13:00:00Z', True), ('v26.1221.9025-nightly', '2026-12-21T19:00:00Z', True))]

    def __call__(self, path):
        if '/releases' in path:
            return self.releases
        if path.endswith('/git/ref/heads/nightly'):
            return {'object': {'sha': self.head}}
        if '/ci.yml/runs?' in path:
            # Without these three, cancelled runs and those of pull requests fill the one page that is read.
            assert {'branch=nightly', 'event=push', 'status=success'} <= set(path.split('?')[1].split('&'))
            return {'workflow_runs': [dict({'event': 'push', 'head_branch': 'nightly', 'conclusion': 'success'}, head_sha=sha, created_at=at, **more)
                                      for sha, at, more in self.checked]}
        if '/compare/' in path:
            # b, c (the nightly), e, f, 1 follow each other on the branch; 9 left it after c, and 8 was taken off it.
            older, newer = (sha[0] for sha in path.rsplit('/', 1)[1].split('...'))
            if older in '89' or newer == '9':
                return {'status': 'diverged'}
            return {'status': 'ahead' if 'bcef81'.index(older) < 'bcef81'.index(newer) else 'behind'}
        if '?status=' in path:
            return {'total_count': int('?status=%s&' % self.status in path)}
        if '/commits/' in path:
            return {'sha': 'c' * 40 if path.endswith('v26.1222.9030-nightly') else 'd' * 40}
        if '/artifacts' in path:
            return {'artifacts': [{'id': 7, 'expired': self.expired, 'created_at': '2026-12-22T10:50:00Z'}] if '/runs/2/' in path else []}
        assert 'head_sha=' + 'c' * 40 in path
        return {'workflow_runs': [{'id': n, 'head_sha': 'c' * 40, 'event': 'schedule'} for n in (3, 2)]}


def test_a_redraw_draws_only_the_newest_nightly_and_never_beside_a_running_one():
    assert redraw.plan(GitHub())[0] == {'tag': 'v26.1222.9030-nightly', 'run_id': 2, 'artifact_id': 7, 'commit': 'c' * 40}
    assert redraw.plan(GitHub(expired=True))[0] is None
    for status in redraw.UNFINISHED:
        assert redraw.plan(GitHub(status))[0] is None and not redraw.clear('v26.1222.9030-nightly', GitHub(status))
    # A run that leaves one state for the next between two questions.
    moving = GitHub('requested')
    states = iter(['requested'])
    assert redraw.running(lambda path: (setattr(moving, 'status', next(states, 'queued')), moving(path))[1])
    assert redraw.clear('v26.1222.9030-nightly', GitHub()) and not redraw.clear('v26.1221.9025-nightly', GitHub())


def test_results_are_judged_by_the_newest_checked_commit_after_the_nightly():
    def commit(*checked):
        return redraw.plan(GitHub(checked=checked))[0]['commit']
    old, new, before, aside = (('e' * 40, '2026-12-22T13:00:00Z', {}), ('f' * 40, '2026-12-22T14:00:00Z', {}),
                               ('b' * 40, '2026-12-22T15:00:00Z', {}), ('9' * 40, '2026-12-22T16:00:00Z', {}))
    assert commit(old, new) == commit(new, old) == commit(old, new, before, aside) == 'f' * 40
    # A commit that was taken off the branch keeps its green run, but nothing of it is used any more.
    assert commit(old, ('8' * 40, '2026-12-22T17:00:00Z', {})) == 'e' * 40
    assert redraw.plan(GitHub(checked=(old, new), head='f' * 40))[0]['commit'] == 'f' * 40
    assert commit(before, aside) == commit(('c' * 40, '2026-12-22T11:00:00Z', {})) == commit() == 'c' * 40
    # A run that a pull request started, or that failed, is no proof of the branch.
    for wrong in ({'event': 'pull_request'}, {'head_branch': 'other'}, {'conclusion': 'failure'}):
        assert commit(old, (*new[:2], wrong)) == 'e' * 40
    workflow = (ROOT / '.github/workflows/map-redraw.yml').read_text(encoding='utf-8')
    assert 'ref: ${{ steps.plan.outputs.commit }}\n          path: nightly' in workflow and '--rules "$COMMIT"' in workflow
    # The first redraws after this change can still check out a commit whose surface_map.py doesn't know --rules.
    assert 'surface_map.py build --help)" == *--rules* ]]' in workflow


def test_the_redraw_workflow_shares_nothing_with_the_nightly_and_uploads_as_it_does():
    workflow, nightly = ((ROOT / '.github/workflows' / name).read_text(encoding='utf-8') for name in ('map-redraw.yml', 'nightly.yml'))
    assert 'group: nightly-publication' in nightly and 'group: map-redraw\n  cancel-in-progress: false' in workflow
    assert 'secrets.' not in workflow and 'write' not in workflow.replace('id-token: write', '')
    # Its one daily start draws only what is new; a start by hand always draws.
    assert workflow.count('- cron:') == 1 and "github.event_name == 'schedule' && '--if-new-results' || ''" in workflow
    # A failed step in front of `tee` must stop the job, or a page without the results would be published.
    assert 'shell: bash' in workflow
    uploads = [line.strip() for line in workflow.split('- name: Publish to map.put.gd', 1)[1].splitlines() if '--cache-control' in line or 'aws cloudfront' in line]
    assert len(uploads) == 4 and all(line in nightly for line in uploads)


def test_the_daily_redraw_draws_only_a_new_record_or_newer_signatures():
    def answers(checked=(('e' * 40, '2026-12-22T13:00:00Z', {}),), **records):
        github = GitHub(checked=checked)
        def get(path):
            if not path.startswith(redraw.EVIDENCE):
                return github(path)
            commit = path.removeprefix(redraw.EVIDENCE).removesuffix(':records')
            return {'truncated': False, 'tree': [{'path': p, 'sha': s} for p, s in records[commit].items()]}
        return get
    old = {GOOD: '1', '2026-12-21-other-evidence': '2'}
    def draws(main, used):
        return redraw.daily(answers(**{'a' * 40: old, 'main': main}), lambda: ('a' * 40, used))[0] is not None
    # Evidence that is no map result doesn't count; a new record and a record that grew do.
    for main, new in ((old, False), ({**old, '2026-12-22-other-evidence': '3'}, False), ({**old, OTHER: '3'}, True), ({**old, GOOD: '4'}, True)):
        assert draws(main, 'e' * 40) is new
    # The records were there before their signatures passed CI, or the page is older than this rule.
    assert draws(old, 'c' * 40) and draws(old, None)
    # A page that the nightly drew names only its tag. It is drawn again for a newer commit, not for the nightly's own.
    def redrawn(label, **given):
        return redraw.daily(answers(**{'a' * 40: old, 'main': old, **given}), lambda: ('a' * 40, label))[0] is not None
    assert redrawn('v26.1222.9030-nightly') and redrawn('v26.1221.9025-nightly', checked=())
    assert not redrawn('v26.1222.9030-nightly', checked=())
    def unreadable():
        raise KeyError('source')
    wanted, why = redraw.daily(None, unreadable)
    assert wanted is None and why.startswith('::warning')


def test_only_our_own_whole_names_may_hold_the_word_credential():
    named = [(name, iid) for iid, names in automated.recipes()[0].items() for name in names if 'credential' in name + iid]
    assert {name for name, _ in named} == {'destinations_effects.typed_keys', 'history_links.unlock_for_a_link', *('destinations.' + n for n in (
        'add_credentials', 'cli_credentials_refused', 'credential_mode', 'unlock_credentials'))}
    for name, iid in named:
        assert evidence_results.parse(results({**ROW, 'recipe': name, 'interactions': [iid]}).encode())
    name, iid = named[0]
    refused = [{'sentence': 'It read %s.' % name}, {'sentence': name}, {'sentence': 'It shows the credential.'}, {'key': name}, {'key': iid},
               {'recipe': iid}, {'interactions': [name]}, {'recipe': 'destinations.lost_credentials'}, {'interactions': ['destinations.lost-credentials']},
               {'recipe': name + '.x'}, {'recipe': 'x' + name}, {'interactions': [iid + ' ']}, {'interactions': [iid, iid + '2']},
               {'recipe': name.upper()}]
    for change in refused:
        with pytest.raises(automated.ResultError, match='private text'):
            evidence_results.parse(results({**ROW, **change}).encode())
    with pytest.raises(automated.ResultError, match='private text'):
        evidence_results.parse(results(campaign='credential run').encode())


def test_every_other_private_text_is_still_refused_in_our_own_names(monkeypatch):
    for text in ('on.k72', 'at.192.0.2.7', 'x@y.z'):
        names = {'key': set(), 'recipe': {text}, 'interactions': {text}}
        monkeypatch.setattr(automated, 'public_names', lambda: names)
        assert automated.private_text({**ROW, 'recipe': text}) and automated.private_text({**ROW, 'interactions': [text]})


@pytest.mark.parametrize('private', ['on k72', '/home/someone/x', '192.0.2.7', 'credential'])
def test_a_field_of_the_wrong_type_hides_nothing(private):
    for field in ('interactions', 'key', 'recipe'):
        for value in (private, {'x': private}, {private: 1}, [private], [[private]], [{'x': private}], [None, 1, private]):
            assert automated.private_text({**ROW, field: value}), (field, value)
        for value in (None, 7, [], {}, [None, 1]):
            assert not automated.private_text({**ROW, field: value})
