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
today is shown apart, as one without a kept proof. The page says which commit of the evidence repository it shows.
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
        document = json.loads(data.decode('utf-8'))
    except (ValueError, RecursionError):
        raise automated.ResultError('is not JSON') from None
    if (not isinstance(document, dict) or set(document) - {'rerunning'} != {'schemaVersion', 'campaign', 'checks'}
            or document['schemaVersion'] != 2):
        raise automated.ResultError('needs exactly schemaVersion 2, campaign and checks, and may have rerunning')
    if type(document.get('rerunning', 0)) is not int or not 0 <= document.get('rerunning', 0) <= MAX_ROWS:
        raise automated.ResultError('rerunning must be a number from 0 to %d' % MAX_ROWS)
    if type(document['campaign']) is not str or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9 _.-]{0,99}', document['campaign']):
        raise automated.ResultError('campaign must be a name')
    rows = document['checks']
    if type(rows) is not list or not 0 < len(rows) <= MAX_ROWS:
        raise automated.ResultError('needs 1 to %d results' % MAX_ROWS)
    latest = (dt.datetime.now(dt.timezone.utc) + dt.timedelta(hours=1)).strftime(automated.TIME)
    for number, row in enumerate(rows, 1):
        wrong = automated.malformed(row)
        if not wrong and row['at'] > latest:
            wrong = ['at is in the future']  # it would stay the newest result
        if wrong:
            raise automated.ResultError('result %d: %s' % (number, '; '.join(wrong)))
    if PRIVATE.search(document['campaign']) or any(map(automated.private_text, rows)):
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
            found[path.name] = parse(path.read_bytes())
            wrong = [w for row in found[path.name] for w in automated.unknown(row, model, rules)]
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


def set_apart(rows):
    """What the page may show of ROWS, wherever they were read. A result that proven.py would hold back gets the result
    `no-proof`, and what the run said moves to `was`; automated.keep_real lets it replace no proven pass and no confirmed failure.
    A confirmed failure whose issue is about only some of its names is split. One that was repaired later gets `fixed`, the
    pull request. An unproven failure made on purpose shows nothing and is left out. This never stops a nightly."""
    agreements, required, parts = proven.agreed(), proven.required(), []
    for row in rows:
        confirmed = proven.fault(row, agreements) if row['result'] == 'failed' and not row.get('red') else {}
        if confirmed:
            names = confirmed.get('names', proven.names_of(row, required))
            about = only(row, lambda n: n in names, required)
            if about:
                parts.append({**about, 'fixed': confirmed['fixed']} if 'fixed' in confirmed else about)
            row = only({k: v for k, v in row.items() if k != 'issue'}, lambda n: n not in names, required)
        if row:
            parts.append(row)
    out, held = proven.sift(parts, proven.ELSEWHERE, agreements)
    if held:
        warn('%d results have no kept proof, such as %s: %s' % (len(held), held[0][0].get('recipe'), held[0][1]))
    return out + [{**row, 'result': 'no-proof', 'was': row['result']} for row, _ in held if not row.get('red')]


def current(rows):
    """These rows, as set_apart returns them, without the results of a check that has changed since: they say nothing about
    today's check. A fault of put.gd that somebody confirmed is one whatever happens to the check. It stays, with `olderCheck`,
    until a newer run of the same check proves the action, or until its entry is taken out of agreed.json because put.gd
    isn't at fault after all. A result without a proof stays too, and counts for nothing."""
    out, required = [], proven.required()
    passes = [r for r in rows if r['result'] == 'passed']
    for row in rows:
        if row['result'] == 'failed' and not row.get('red'):
            again = {name for p in passes if p['at'] > row['at'] and all(p.get(f) == row.get(f) for f in ('recipe', 'desktop', 'package', 'scale'))
                     for name in proven.names_of(p, required)}
            row = only(row, lambda name: name not in again, required) if again else row
            if row and automated.outdated(row):
                row = {**row, 'olderCheck': True}
        elif row['result'] != 'no-proof' and automated.outdated(row):
            continue
        if row:
            out.append(row)
    return out


def load(folder, model):
    """(rows, source) of what `fetch` wrote. What can't be used is skipped with a warning, never an error."""
    folder, rules = Path(folder), automated.read('release/checks.json')['checks']
    try:
        fetched = json.loads((folder / 'source.json').read_text(encoding='utf-8'))
    except (OSError, ValueError):
        warn('the recorded results could not be fetched; the map shows only those in this repository')
        return [], None
    rows, skipped, rerunning = [], [], 0
    for name in fetched['files']:
        try:
            data = (folder / name).read_bytes()
            found = parse(data)
        except (automated.ResultError, OSError) as error:
            warn('%s is left out: %s' % (name, error))
            skipped.append(name)
            continue
        rerunning += json.loads(data).get('rerunning', 0)
        wrong = [automated.unknown(row, model, rules) for row in found]
        rows += [row for row, names in zip(found, wrong) if not names]
        if any(wrong):
            warn('%s: %d of %d results are left out: %s' % (
                name, sum(map(bool, wrong)), len(found), ', '.join(sorted({w for names in wrong for w in names}))))
    rows = set_apart(rows)

    def subject(row):
        return tuple(row.get(k) for k in ('key', 'recipe', 'desktop', 'package', 'scale'))
    passed, rows = {subject(row) for row in rows if row['result'] == 'passed'}, current(rows)
    rerunning += len(passed - {subject(row) for row in rows if row['result'] in ('passed', 'failed') and not row.get('red')})
    return rows, {'commit': fetched['commit'], 'files': len(fetched['files']) - len(skipped), 'skipped': skipped,
                  **({'rerunning': rerunning} if rerunning else {})}


# ---------------------------------------------------------------- publishing

def readme(found, day):
    lines = ['# Results of automated runs for map.put.gd, ' + day, '',
             'Written by `tools/lab/surface_map/evidence_results.py` in put.gd-desktop. The map at',
             'https://map.put.gd/ reads the JSON files here; their format is described in `automated.py` beside it.', '',
             '| File | Desktop | Build | Passed | Failed | Couldn\'t run | Broken on purpose |', '|---|---|---|---|---|---|---|']
    for name, rows in found.items():
        for desktop, build in sorted({(r.get('desktop', 'none'), r['build']) for r in rows}):
            mine = [r for r in rows if (r.get('desktop', 'none'), r['build']) == (desktop, build)]
            counts = [sum(r['result'] == state and not r.get('red') for r in mine) for state in automated.RESULTS]
            lines.append('| %s | %s | %s | %s | %d |' % (name, desktop, build, ' | '.join(map(str, counts)), sum(bool(r.get('red')) for r in mine)))
    return '\n'.join(lines) + '\n'


def publish(files, dry_run=False, redraw=True, listed=False):
    """LISTED: the caller has already written the list of what is held back."""
    contents = {}
    for path in map(Path, files):
        if path.name in contents:
            raise automated.ResultError('%s: two files have this name' % path.name)
        contents[path.name] = path.read_bytes()
    with tempfile.TemporaryDirectory(prefix='putgd-map-results-') as folder:
        for name, data in contents.items():
            (Path(folder) / name).write_bytes(data)
        out, held = proven.sift([row for rows in read_record(folder).values() for row in rows])
        if not listed and (said := proven.hold(held)):
            print(said)
        for name in contents:
            document = json.loads(contents[name])
            document['checks'] = [proven.public(row) for row in document['checks'] if row in out]
            contents[name] = (json.dumps(document, indent=1, ensure_ascii=False) + '\n').encode()
            if document['checks']:
                (Path(folder) / name).write_bytes(contents[name])
            else:
                (Path(folder) / name).unlink()
        contents = {name: data for name, data in contents.items() if (Path(folder) / name).exists()}
        if not contents:
            print('Nothing is left to publish.')
            return 0
        found = check_record(folder)
        day = max(row['at'] for rows in found.values() for row in rows)[:10]
        digest = hashlib.sha256(b''.join(hashlib.sha256(name.encode() + b'\0' + contents[name]).digest() for name in sorted(contents)))
        (Path(folder) / 'README.md').write_text(readme(found, day), encoding='utf-8')
        command = [sys.executable, str(ROOT / 'tools/maintenance/evidence.py'), 'publish', folder,
                   '--name', '%s-map-results-%s' % (day, digest.hexdigest()[:10])]
        if subprocess.run(command + ['--dry-run'] * dry_run).returncode:
            return 1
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
