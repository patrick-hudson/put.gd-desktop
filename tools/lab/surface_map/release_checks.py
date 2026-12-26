#!/usr/bin/env python3
"""Turn a stable release's acceptance record into results for the surface map.

  release_checks.py acceptance.json [--output FILE]

Writes coverage/DATE-TAG.json, which the next nightly draws on map.put.gd.

A check colours an interaction only where it really used it:

- `release/checks.json` gives each line of docs/testing/acceptance-matrix.md a plain
  title, a `key` and, under `on`, only the interactions its text requires every time.
  The numbers change with every release. The key never does: it puts an automated run's
  result (`automated.py`) beside the same check of the release. One key per title.
- `release/TAG.json` (optional) holds what the receipts of that release add or take away
  (`exercised`), which interactions each issue broke (`failures`, by issue number) and
  which checks ran on another build (`builds`).

A check with nothing under `on` stays in the page's list of checks. So does a failed check
that covers several interactions until `failures` says which of them its issue broke.

The page is public. Only the check, desktop, package, result, issue, build and date are
written, and the output is refused if a private-looking string is still in it.
"""
import argparse
import datetime as dt
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
RESULTS = {'passed': 'passed', 'failed': 'failed', 'not run or not finished': 'not-run'}
ISSUE = re.compile(r'https://github\.com/putgd/put\.gd-desktop/issues/(\d+)')
ALWAYS_PRIVATE = re.compile(r'''\b\d{1,3}(?:\.\d{1,3}){3}\b     # an IPv4 address
    |/home/|~/|[\w.+-]+@[\w-]+\.\w                       # a home folder, an email or user@host
    |\b(?:m74|f44|d69|k72|nixos66|aurora-amd)\b          # a lab machine
    |s3://|\bkey\ set\b''', re.X | re.I)
PRIVATE = re.compile(ALWAYS_PRIVATE.pattern + '\n|credential', re.X | re.I)   # a word that only our own names may hold
NATIVE = {'fedora-gnome-wayland': 'rpm', 'fedora-budgie-wayland': 'rpm', 'debian-kde-wayland': 'deb',
          'kubuntu-kde-wayland': 'deb', 'ubuntu-gnome-wayland': 'deb', 'mint-cinnamon-x11': 'deb'}


class RecordError(ValueError):
    pass


def plain(text):
    """A matrix line without its Markdown, for a check that has no title yet."""
    text = re.sub(r'\[([^]]*)\]\([^)]*\)', r'\1', text)
    text = re.sub(r'[*`]|^[-|\s]+', '', text).split(' | ')[0].strip()
    return text if len(text) <= 120 else text[:117].rsplit(' ', 1)[0] + '…'


def dropped_desktops(model):
    """Former release desktops, excluding profiles that have only ever run in containers."""
    return {d['id'] for d in model.get('droppedDesktops', []) if not d.get('containerOnly')}


def convert(record, known, notes, model, warn=lambda text: None):
    interactions = {i['id'] for i in model['interactions']}
    desktops = {d['id'] for d in model['desktops']} | dropped_desktops(model)
    exercised, builds = {}, {}
    for note in notes.get('exercised', []):
        exercised.update({i: note['on'] for i in note['checks']})
    for note in notes.get('builds', []):
        builds.update({row['id']: note['build'] for row in record['rows']
                       if row['id'] in note.get('checks', []) or row['profile'] == note.get('area')})
    checks = []
    for row in record['rows']:
        result = RESULTS.get(row['status'])
        if result is None:
            raise RecordError('check %s: unknown status %r' % (row['id'], row['status']))
        requirement = row['requirement'].strip()
        rule = next((r for r in known['checks'] if r['profile'] == row['profile']
                     and requirement.startswith(r['starts'])), None)
        if rule is None:
            warn('check %s has no title in checks.json: %s' % (row['id'], plain(requirement)))
            rule = {'title': plain(requirement)}
        area, area_package = known['areas'].get(row['profile'], (row['profile'], None))
        if row['desktop'] not in known['desktops']:
            warn('check %s: %r is not in checks.json' % (row['id'], row['desktop']))
        name, desktop, package = known['desktops'].get(row['desktop'], (row['desktop'], None, None))
        package = package or rule.get('package') or area_package
        if package == 'native':
            package = NATIVE.get(desktop)
        check = {'id': row['id'], **({'key': rule['key']} if 'key' in rule else {}), 'area': area,
                 'check': rule['title'], 'on_desktop': name, 'result': result}
        if package:
            check['package'] = package
        issue = ISSUE.match(str(row.get('issue') or ''))
        if issue:
            check['issue'] = int(issue.group(1))
        if row['id'] in builds and result != 'not-run':
            check['build'] = builds[row['id']]
        on = exercised.get(row['id'], rule.get('on', []))
        if result == 'failed':
            broke = notes.get('failures', {}).get(str(check.get('issue')))
            if broke is None and len(on) > 1:
                warn('check %s failed: say in "failures" which interactions #%s broke' % (row['id'], check.get('issue')))
                on = []
            on = on if broke is None else broke
        unknown = [i for i in on if i not in interactions]
        if unknown or (desktop and desktop not in desktops):
            raise RecordError('check %s: not in model.json: %s' % (row['id'], ', '.join(unknown) or desktop))
        if desktop:
            check['desktop'] = desktop
        if on and desktop and package:
            check['interactions'] = list(on)
        checks.append(check)
    if len({c['id'] for c in checks}) != len(checks):
        raise RecordError('two checks share an id')
    counts = {name: sum(1 for c in checks if c['result'] == name) for name in RESULTS.values()}
    if counts != {**dict.fromkeys(counts, 0), **{RESULTS[k]: v for k, v in record['counts'].items()}}:
        raise RecordError('the rows do not add up to the counts in the record')
    decided = (record.get('publicationDecision') or {}).get('time')
    at = decided or dt.datetime.now(dt.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')
    return {'schemaVersion': 2, 'campaign': record['tag'],
            'release': {'tag': record['tag'], 'at': at, 'counts': counts,
                        'pendingReleaseDay': record.get('pendingCount', 0)},
            'checks': checks}


def dump(document):
    """One line per check, so a later correction is a one-line diff."""
    head = {k: v for k, v in document.items() if k != 'checks'}
    lines = ',\n  '.join(json.dumps(c, ensure_ascii=False) for c in document['checks'])
    text = json.dumps(head, indent=1, ensure_ascii=False)[:-2] + ',\n "checks": [\n  ' + lines + '\n ]\n}\n'
    private = sorted({m.group(0) for m in PRIVATE.finditer(text)})
    if private:
        raise RecordError('refusing to write private text: ' + ', '.join(private))
    return text


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('record', help="the release's acceptance.json")
    parser.add_argument('--output', help='default: coverage/DATE-TAG.json beside this script')
    args = parser.parse_args(argv)

    def read(path):
        return json.loads(Path(path).read_text(encoding='utf-8'))
    try:
        record = read(args.record)
        tag = record['tag']
        if not re.fullmatch(r'v[0-9.]+', tag):
            raise RecordError('not a stable tag: %r' % tag)
        notes = HERE / 'release' / (tag + '.json')
        warnings = []
        document = convert(record, read(HERE / 'release' / 'checks.json'), read(notes) if notes.exists() else {},
                           read(HERE / 'model.json'), warnings.append)
        text = dump(document)
    except RecordError as error:
        print('error: %s' % error, file=sys.stderr)
        return 2
    for warning in warnings:
        print('note: ' + warning, file=sys.stderr)
    output = Path(args.output or HERE / 'coverage' / ('%s-%s.json' % (document['release']['at'][:10], tag)))
    output.write_text(text, encoding='utf-8')
    print('%s: %d checks' % (output, len(document['checks'])))
    for result, total in document['release']['counts'].items():
        placed = sum(1 for c in document['checks'] if c['result'] == result and 'interactions' in c)
        print('  %-8s %3d, %d on the map' % (result, total, placed))
    return 0


if __name__ == '__main__':
    sys.exit(main())
