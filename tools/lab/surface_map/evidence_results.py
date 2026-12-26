#!/usr/bin/env python3
"""Results of automated runs, kept in the public put.gd-evidence repository and drawn on the surface map.

  evidence_results.py publish FILE... [--dry-run] [--no-redraw]
    From the workstation, once for a batch of runs: check the results files (the format is in
    automated.py), publish them as one record with evidence.py, then start one redraw of
    map.put.gd. The same files always make the same record, so a second try is safe.
    Only results that proven.py lets out are published; it lists the others and says how many.
  evidence_results.py fetch --output DIR
    Copy every recorded results file into DIR. `surface_map.py build --results DIR` reads it.

A record is records/DATE-map-results-ID/, with a README.md and one or more NAME.json. Its files
are data: nothing of the evidence repository is run or checked out. A file that breaks the format,
is too large or holds private text is left out with a warning, and so is a single result that names
a check, control or desktop this version of the map doesn't have. A result that proven.py wouldn't let out
today isn't on the map until it has run again. The page says which commit of the evidence repository it shows.

A pass was judged when it was published. It stays, with its build and date, until it is DAYS old, or a newer pass or a confirmed failure
on its build or a newer one, of the same check in the same place, replaces it. Such a failure that nobody has explained yet takes it
off the map, and the build says so (current). A pass also ends when the check is gone, or no longer says that it shows the action (still_claimed), or
when the check turns out to be wrong (voided.json, see proven.py).
"""
import argparse
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab.surface_map import automated, proven  # noqa: E402
from tools.lab.surface_map.release_checks import PRIVATE  # noqa: E402

REMOTE = 'https://github.com/putgd/put.gd-evidence.git'
NAME = '[a-z0-9][a-z0-9.-]{0,99}'
RECORDED = re.compile(r'records/([0-9]{4}-[0-9]{2}-[0-9]{2}-map-results-%s)/(%s\.json)' % (NAME, NAME))
MAX_BYTES, MAX_ROWS, MAX_FILES = 1 << 20, 2000, 400
DAYS = 14       # how old a pass may be when the page is drawn
# The guest registry still names these checks. Only failure facts need their actions.
RETIRED = {'events.update_links': {'settings.update-links'},
           'events.update_notification': {'notification.update-available'}}


def warn(text):
    text = ''.join(c if c.isprintable() else ' ' for c in str(text))
    if os.environ.get('GITHUB_ACTIONS') == 'true':
        print('::warning title=Map results::' + text.replace('%', '%25'), flush=True)
    else:
        print('warning: ' + text, file=sys.stderr)


# ---------------------------------------------------------------- the format

def parse(data):
    """The rows of one results file, or ResultError. Names of checks and controls
    are looked up only to tell our own from private text."""
    if len(data) > MAX_BYTES:
        raise automated.ResultError('is larger than %d KB' % (MAX_BYTES // 1024))
    try:
        document = automated.results_document(data)
    except automated.ResultError:
        raise
    except (ValueError, RecursionError):
        raise automated.ResultError('is not JSON') from None
    if (not isinstance(document, dict) or set(document) - {'rerunning', 'unexplained'} != {'schemaVersion', 'campaign', 'checks'}
            or document['schemaVersion'] != 2):
        raise automated.ResultError('needs exactly schemaVersion 2, campaign and checks, and may have rerunning and unexplained')
    if type(document.get('rerunning', 0)) is not int or not 0 <= document.get('rerunning', 0) <= MAX_ROWS:
        raise automated.ResultError('rerunning must be a number from 0 to %d' % MAX_ROWS)
    if type(document['campaign']) is not str or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9 _.-]{0,99}', document['campaign']):
        raise automated.ResultError('campaign must be a name')
    rows, facts = document['checks'], document.get('unexplained', [])
    if type(rows) is not list or type(facts) is not list or not 0 < len(rows) + len(facts) <= MAX_ROWS:
        raise automated.ResultError('needs 1 to %d results' % MAX_ROWS)
    if any(type(f) is not dict or not {'recipe', 'placement', 'build', 'at'} <= set(f) or proven.fact(f) != f for f in facts):
        raise automated.ResultError('unexplained says only which check failed, where, on which build and when')
    latest = (dt.datetime.now(dt.timezone.utc) + dt.timedelta(hours=1)).strftime(automated.TIME)
    for number, row in enumerate([*rows, *(dict(f, key='x', result='failed', commit='0' * 7, sentence='x') for f in facts)], 1):
        wrong = automated.malformed(row)
        if not wrong and row['at'] > latest:
            wrong = ['at is in the future']  # it would stay the newest result
        if wrong:
            raise automated.ResultError('result %d: %s' % (number, '; '.join(wrong)))
    if PRIVATE.search(document['campaign']) or any(map(automated.private_text, rows + facts)):
        raise automated.ResultError('holds private text')
    return rows


def check_record(folder, record=''):
    """Refuse a record with anything but good results that may be published; evidence.py asks before it publishes."""
    found = read_record(folder, record)
    rows = [row for rows in found.values() for row in rows]
    if private := sorted({f for row in rows for f in proven.PRIVATE_FIELDS if f in row}):
        raise automated.ResultError('has what is only for our own list: ' + ', '.join(private))
    if held := proven.sift(rows)[1]:
        raise automated.ResultError('%d results may not be published, such as %s: %s' % (len(held), held[0][0].get('recipe'), held[0][1]))
    return found


def read_record(folder, record=''):
    """The rows by file of a record that is no more than a README.md and well-formed results files."""
    model, rules, found = automated.read('model.json'), automated.read('release/checks.json')['checks'], {}
    if PRIVATE.search(record):
        raise automated.ResultError('the name of the record holds private text')
    for path in sorted(Path(folder).iterdir()):
        try:
            if PRIVATE.search(path.name):
                raise automated.ResultError('the file name holds private text')
            if path.name == 'README.md':
                if PRIVATE.search(path.read_text(encoding='utf-8')):
                    raise automated.ResultError('holds private text')
                continue
            if not re.fullmatch(NAME + r'\.json', path.name) or not path.is_file():
                raise automated.ResultError('does not belong in a record of map results')
            data = automated.public_bytes(path)
            found[path.name] = parse(data)
            entries = [*found[path.name], *json.loads(data).get('unexplained', [])]
            wrong = [w for row in entries for w in automated.unknown(row, model, rules)]
            if wrong:
                raise automated.ResultError('; '.join(sorted(set(wrong))) + '. Is this checkout older than the run?')
        except (automated.ResultError, UnicodeDecodeError) as error:
            raise automated.ResultError('%s: %s' % (path.name, error)) from None
    if not found:
        raise automated.ResultError('the record has no results file')
    return found


# ---------------------------------------------------------------- reading

def git(folder, *args, stdin=None):
    # No configuration, credentials or hooks of the machine; nothing is ever checked out.
    env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_') and k not in ('GH_TOKEN', 'GITHUB_TOKEN')}
    env.update(GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull, GIT_TERMINAL_PROMPT='0', LC_ALL='C')
    return subprocess.run(['git', *args], cwd=folder, env=env, input=stdin, capture_output=True, check=True, timeout=60).stdout


def fetch(output, remote=REMOTE):
    """Copy the recorded results files into `output`, then source.json, which names them and their commit."""
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.resolve().parent) as clone:
        git(clone, 'clone', '-q', '--depth', '1', '--single-branch', '--branch', 'main', '--filter=blob:none', '--no-checkout', remote, '.')
        commit = git(clone, 'rev-parse', 'HEAD').decode().strip()
        found = []
        for line in git(clone, 'ls-tree', '-r', '-z', 'HEAD', '--', 'records').decode('utf-8', 'replace').split('\0'):
            meta, _, path = line.partition('\t')
            match = RECORDED.fullmatch(path)
            if match and meta.split()[0] in ('100644', '100755'):
                found.append(('%s_%s' % match.groups(), meta.split()[2]))
        found.sort(reverse=True)
        if len(found) > MAX_FILES:
            warn('only the newest %d of %d results files are read' % (MAX_FILES, len(found)))
            found = found[:MAX_FILES]
        if found:
            # All of them in one request; git would otherwise ask for one at a time.
            git(clone, '-c', 'fetch.negotiationAlgorithm=noop', 'fetch', '-q', '--no-tags', '--no-write-fetch-head',
                '--filter=blob:none', '--stdin', 'origin', stdin='\n'.join(sorted({blob for _, blob in found})).encode() + b'\n')
        names = []
        for name, blob in found:
            if int(git(clone, 'cat-file', '-s', blob)) > MAX_BYTES:
                warn('%s is larger than %d KB and is left out' % (name, MAX_BYTES // 1024))
                continue
            (output / name).write_bytes(git(clone, 'cat-file', 'blob', blob))
            names.append(name)
    (output / 'source.json').write_text(json.dumps({'commit': commit, 'files': names}, indent=1), encoding='utf-8')
    return commit, names


def only(row, wanted, required):
    """This row for those of its names that WANTED(name) lets through, or None when that is none of them."""
    used = row.get('interactions', required.get(row.get('key'), []) if {'desktop', 'package'} <= set(row) else [])
    left = {**row, 'interactions': [i for i in used if wanted(i)]}
    if 'key' in row and not wanted(row['key']):
        del left['key']
    return left if left.get('key') or left['interactions'] else None


def about_its_issue(row, agreements):
    """This row, and of a confirmed failure whose issue is about only some of its names no more than those. The others stay as they
    were: nobody has said that they failed. A failure whose issue is about none of its names stays whole, and is held back."""
    names = (proven.fault(row, agreements) or {}).get('names') if proven.failed(row) else None
    return names and only(row, names.__contains__, proven.required()) or row


def shows(row, required):
    """The names that this pass stands for."""
    names = set(proven.names_of(row, required))
    return names & {p['name'] for p in row['proof']} if row.get('proof') else names


def pass_claims(recipe, claims):
    """An archived declaration cannot restore a retired check's passes."""
    return set() if recipe in RETIRED else claims.get(recipe, set())


def still_claimed(row, claims, required):
    """This pass for what its check still says it shows, or None; one with a proof only for what that shows. So a check that the release list
    gives another action today doesn't turn that one green either."""
    shown = shows(row, required) & pass_claims(row['recipe'], claims)
    return only(row, shown.__contains__, required)


def not_in_this_code(rows):
    """The passes among ROWS that the page of this version of the code doesn't show, or not for all they prove, in words:
    their check isn't in it, or doesn't claim that action."""
    claims, required, found = automated.claims(), proven.required(), []
    for row in rows:
        if row['result'] == 'passed' and row.get('recipe'):
            lost = shows(row, required) - pass_claims(row['recipe'], claims)
            if lost:
                found.append('%s on %s (%s)' % (row['recipe'], row.get('desktop', 'no desktop'), ', '.join(sorted(lost))))
    return found


def set_apart(rows):
    """What the page may show of ROWS, wherever they were read. A result that proven.py would hold back gets the result
    `no-proof`, and what the run said moves to `was`; automated.keep_real lets it replace no proven pass and no confirmed failure.
    A confirmed failure whose issue is about only some of its names is split. One that was repaired later gets `fixed`, the
    pull request. An unproven failure made on purpose shows nothing and is left out. This never stops a nightly."""
    agreements, required, claims, parts = proven.agreed(), proven.required(), automated.claims(), []
    for row in rows:
        confirmed = proven.fault(row, agreements) if row['result'] == 'failed' and not row.get('red') else {}
        if confirmed:
            names = confirmed.get('names', proven.names_of(row, required))
            about = only(row, lambda n: n in names, required)
            if about:
                parts.append({**about, 'fixed': confirmed['fixed']} if 'fixed' in confirmed else about)
            row = only({k: v for k, v in row.items() if k != 'issue'}, lambda n: n not in names, required)
        elif row['result'] == 'passed' and row.get('recipe'):
            row = still_claimed(row, claims, required)
        if row:
            parts.append(row)
    if unseen := not_in_this_code(rows):
        warn('%d passes are not shown, or not in full, because their check or action is not in this version of the code: %s' % (len(unseen), '; '.join(unseen)))
    out, held = proven.sift(parts, proven.ELSEWHERE, agreements)
    if held:
        warn('%d results are not shown, such as %s: %s' % (len(held), held[0][0].get('recipe'), held[0][1]))
    apart = []
    for row, _ in held:
        if not row.get('red'):
            wrong = row['result'] == 'passed' and proven.void(row)
            apart.append({**row, 'result': 'no-proof', 'was': row['result'], **({'voided': wrong} if wrong else {})})
    return out + apart


def oldest(now=None):
    return ((now or dt.datetime.now(dt.timezone.utc)) - dt.timedelta(days=DAYS)).strftime(automated.TIME)


def current(rows, facts=(), now=None):
    """These rows, as set_apart returns them, as they count today. FACTS: the failures that nobody had explained when they were
    published. A pass ends after DAYS. A fault of put.gd on its build or a newer one takes its actions, whichever ran first. A failure
    that nobody has explained, on a newer build or later on the same one, takes it out of the numbers: it has `newerFailure`. A fault stays, however
    old it is, until a pass on a newer build that nothing outweighs proves the action. No run could do that for an action that its check no
    longer says it shows. There a pass of the check ends a fault that is marked as fixed, and a pass of another check in the same place
    ends any that it proves the action of. `olderCheck` only says that the file of the check has changed since."""
    agreements, required, claims = proven.agreed(), proven.required(), automated.claims()
    faults = [r for r in rows if proven.failed(r)]
    confirmed = [proven.fact(r) for r in faults]
    open_ = [f for f in (*facts, *(proven.fact(r) for r in rows if r.get('was') == 'failed')) if f not in confirmed and proven.unexplained(f, agreements)]

    def against(row, failures):
        return [f for f in failures if all(f.get(k) == row.get(k) for k in proven.SUBJECT) and automated.order(f['build']) >= automated.order(row['build'])]

    def stands(row):
        """The names of this pass that no fault takes."""
        return set(proven.names_of(row, required)) - {n for f in against(row, faults) for n in proven.names_of(f, required)}

    def since(row):
        """The failures after this result that nobody has explained."""
        return [f for f in against(row, open_) if f['at'] >= row['at'] or automated.order(f['build']) > automated.order(row['build'])]
    out, passes = [], [r for r in rows if r['result'] == 'passed' and not since(r)]
    for row in rows:
        proof = row['result'] == 'passed' or row.get('red')
        if proof and row['at'] < oldest(now):
            continue
        if proven.failed(row):
            again = {name for p in passes if against(row, [p]) for name in stands(p)}      # on its own build none stands
            lost = {name for name in proven.names_of(row, required) if name not in claims.get(row.get('recipe'), {name})}
            newer = [p for p in passes if lost and automated.order(p['build']) > automated.order(row['build']) and stands(p)
                     and all(p.get(k) == row.get(k) for k in proven.SUBJECT if k != 'recipe')]
            again |= {name for name in lost for p in newer if name in stands(p) or 'fixed' in row and p['recipe'] == row.get('recipe')}
            row = only(row, lambda name: name not in again, required) if again else row
        elif row['result'] == 'passed' and against(row, faults):
            row = only(row, stands(row).__contains__, required)
        if not row:
            continue
        if row['result'] in ('passed', 'failed') and not row.get('red'):
            if automated.outdated(row):
                row = {**row, 'olderCheck': True}
            if later := since(row):
                row = {**row, 'newerFailure': {k: max(later, key=lambda f: f['at'])[k] for k in ('at', 'build')}}
                if row['result'] == 'passed':
                    row.update(result='no-proof', was='passed')
        out.append(row)
    return out


def open_failures(rows, facts=()):
    """The failures that nobody has confirmed or said to be ours, each with those of its names that no run has proven since. ROWS: as
    set_apart returns them. FACTS: the published ones that only this much is known of. This reads the record itself and never what
    current() makes of it, where a failure can stand behind another result. One that is confirmed for some of its names isn't open: nobody
    has said that the others failed. Only a later pass of the same check in the same place ends one, on its build or a newer one."""
    agreements, required, claims, found = proven.agreed(), proven.required(), automated.claims(), {}
    # A published failure fact only names the recipe. Keep warnings for these
    # retired checks attached to their actions without admitting their passes.
    claims = {**RETIRED, **claims}
    confirmed = [proven.fact(r) for r in rows if proven.failed(r)]
    for one in (*(r for r in rows if (r['result'], r.get('was')) == ('no-proof', 'failed')), *facts):
        fact = proven.fact(one)
        if fact in confirmed or tuple(fact.items()) in found or not proven.unexplained(fact, agreements):
            continue
        names, claimed = set(proven.names_of(one, required)), claims.get(one.get('recipe'), set())
        later = [p for p in rows if p['result'] == 'passed' and p['at'] > one['at'] and automated.order(p['build']) >= automated.order(one['build'])
                 and all(p.get(k) == one.get(k) for k in proven.SUBJECT)]
        left = (names & claimed if names else claimed) - {n for p in later for n in proven.names_of(p, required)}
        if left or not later:
            found[tuple(fact.items())] = {**fact, 'interactions': sorted(left or names), **({'issue': one['issue']} if 'issue' in one else {})}
    return list(found.values())


def load(folder, model):
    """(rows, source, open failures) of what `fetch` wrote. What can't be used is skipped with a warning, never an error."""
    folder, rules = Path(folder), automated.read('release/checks.json')['checks']
    try:
        fetched = json.loads((folder / 'source.json').read_text(encoding='utf-8'))
    except (OSError, ValueError):
        warn('the recorded results could not be fetched; the map shows only those in this repository')
        return [], None, []
    rows, facts, skipped, rerunning = [], [], [], 0
    for name in fetched['files']:
        try:
            data = automated.public_bytes(folder / name)
            found = parse(data)
        except (automated.ResultError, OSError) as error:
            warn('%s is left out: %s' % (name, error))
            skipped.append(name)
            continue
        document = json.loads(data)
        rerunning += document.get('rerunning', 0)
        for entries, kept in ((found, rows), (document.get('unexplained', []), facts)):
            wrong = [automated.unknown(row, model, rules) for row in entries]
            kept.extend(row for row, names in zip(entries, wrong) if not names)
            if any(wrong):
                warn('%s: %d of %d results are left out: %s' % (
                    name, sum(map(bool, wrong)), len(entries), ', '.join(sorted({w for names in wrong for w in names}))))
    rows = set_apart(rows)
    source = {'commit': fetched['commit'], 'files': len(fetched['files']) - len(skipped), 'skipped': skipped, **({'rerunning': rerunning} if rerunning else {})}
    return current(rows, facts), source, open_failures(rows, facts)


# ---------------------------------------------------------------- publishing

def readme(found, day, unexplained=0):
    lines = ['# Results of automated runs for map.put.gd, ' + day, '',
             'Written by `tools/lab/surface_map/evidence_results.py` in put.gd-desktop. The map at',
             'https://map.put.gd/ reads the JSON files here; their format is described in `automated.py` beside it.', '',
             '| File | Desktop | Build | Passed | Failed | Couldn\'t run | Made to go wrong on purpose |', '|---|---|---|---|---|---|---|']
    for name, rows in found.items():
        for desktop, build in sorted({(r.get('desktop', 'none'), r['build']) for r in rows}):
            mine = [r for r in rows if (r.get('desktop', 'none'), r['build']) == (desktop, build)]
            counts = [sum(r['result'] == state and not r.get('red') for r in mine) for state in automated.RESULTS]
            lines.append('| %s | %s | %s | %s | %d |' % (name, desktop, build, ' | '.join(map(str, counts)), sum(bool(r.get('red')) for r in mine)))
    if unexplained:
        lines += ['', 'Failures that nobody has explained yet, of which only the check, the place, the build and the time are here: %d' % unexplained]
    return '\n'.join(lines) + '\n'


def publish(files, dry_run=False, redraw=True, listed=False):
    """LISTED: the caller has already written the list of what is held back."""
    contents = {}
    for path in map(Path, files):
        if path.name in contents:
            raise automated.ResultError('%s: two files have this name' % path.name)
        contents[path.name] = automated.public_bytes(path)
    with tempfile.TemporaryDirectory(prefix='putgd-map-results-') as folder:
        for name, data in contents.items():
            (Path(folder) / name).write_bytes(data)
        agreements, facts = proven.agreed(), []
        rows = {name: [about_its_issue(row, agreements) for row in mine] for name, mine in read_record(folder).items()}
        everything = [row for mine in rows.values() for row in mine]
        if wrong := proven.left_out(everything, None, agreements):
            raise automated.ResultError(wrong)
        out, held = proven.sift(everything, None, agreements)
        if unseen := not_in_this_code(out):
            raise automated.ResultError('the page would not show %d of these passes, or not in full, because their check or action is not in this version of the code: %s' % (
                len(unseen), '; '.join(unseen)))
        if not listed and (said := proven.hold(held, None, dry_run)):
            print(said)
        for name in contents:
            document = json.loads(contents[name])
            document['checks'] = [proven.public(row) for row in rows[name] if row in out]
            unexplained = document.pop('unexplained', []) + [proven.fact(row) for row, _ in held if row in rows[name]
                                                             and proven.failed(row) and proven.unexplained(row, agreements)]
            if unexplained:
                document['unexplained'] = unexplained
                facts += unexplained
            contents[name] = (json.dumps(document, indent=1, ensure_ascii=False) + '\n').encode()
            if document['checks'] or unexplained:
                (Path(folder) / name).write_bytes(contents[name])
            else:
                (Path(folder) / name).unlink()
        contents = {name: data for name, data in contents.items() if (Path(folder) / name).exists()}
        if not contents:
            print('Nothing is left to publish.')
            return 0
        found = check_record(folder)
        day = max(row['at'] for rows in (*found.values(), facts) for row in rows)[:10]
        digest = hashlib.sha256(b''.join(hashlib.sha256(name.encode() + b'\0' + contents[name]).digest() for name in sorted(contents)))
        (Path(folder) / 'README.md').write_text(readme(found, day, len(facts)), encoding='utf-8')
        command = [sys.executable, str(ROOT / 'tools/maintenance/evidence.py'), 'publish', folder,
                   '--name', '%s-map-results-%s' % (day, digest.hexdigest()[:10])]
        if subprocess.run(command + ['--dry-run'] * dry_run).returncode:
            return 1
        if not dry_run:
            proven.published(out)
    if dry_run or not redraw:
        return 0
    command = ['gh', 'workflow', 'run', 'map-redraw.yml', '--repo', 'putgd/put.gd-desktop', '--ref', 'nightly']
    if subprocess.run(command).returncode:
        print('The results are published, but the redraw was not started. The next nightly shows them, or run:\n  ' + ' '.join(command), file=sys.stderr)
        return 1
    print('Started one redraw of https://map.put.gd/. It does nothing while a nightly is publishing.')
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    command = commands.add_parser('publish', help='publish results files and redraw the map once')
    command.add_argument('files', nargs='+')
    command.add_argument('--dry-run', action='store_true', help='run every check, publish nothing')
    command.add_argument('--no-redraw', action='store_true', help='publish only')
    command = commands.add_parser('fetch', help='copy the recorded results files')
    command.add_argument('--output', required=True)
    args = parser.parse_args(argv)
    try:
        if args.command == 'publish':
            return publish(args.files, args.dry_run, not args.no_redraw)
        for attempt in range(3):
            try:
                commit, names = fetch(args.output)
                break
            except (subprocess.SubprocessError, OSError) as error:
                if attempt == 2:
                    raise
                warn('fetching the recorded results failed, trying again: %s' % error)
                time.sleep(5)
        print('%d results files of put.gd-evidence@%s' % (len(names), commit))
    except (automated.ResultError, OSError, subprocess.SubprocessError) as error:
        print('error: %s' % error, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
