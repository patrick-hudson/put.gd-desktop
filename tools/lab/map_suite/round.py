#!/usr/bin/env python3
"""Read the status of a saved map round and check results against a nightly archive.

  round.py [--state DIR] status
"""
import argparse
from collections import Counter
import http.client
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zlib

ROOT = Path(__file__).resolve().parents[3]
MACHINES = {'m74': 'mint-cinnamon-x11', 'd69': 'debian-kde-wayland', 'k72': 'kubuntu-kde-wayland',
            'f44': 'fedora-gnome-wayland', 'aurora-amd': 'aurora-kde-wayland', 'nixos66': 'nixos-hyprland-wayland'}
REPOSITORY = 'https://github.com/putgd/put.gd-desktop'


def load(path, default):
    try:
        return json.loads(Path(path).read_text(encoding='utf-8'))
    except FileNotFoundError:
        return default


def summary(round_):
    lines = ['Map checks of %s, started %s: %s' % (round_['tag'], round_['started'][:16].replace('T', ' ') + 'Z',
                                                   'finished' if round_['closed'] else 'not finished')]
    for host, report in round_['machines'].items():
        for row in (report or {}).get('results', []):
            if row.get('red') and row['result'] == 'passed':
                lines.append('PASSED ALTHOUGH THE THING WAS BROKEN ON PURPOSE, so its pass says nothing: %s on %s' % (row['recipe'], MACHINES[host]))
    for host, report in round_['machines'].items():
        lines.append('')
        if not report:
            lines.append('%s (%s): not started' % (MACHINES[host], host))
            continue
        rows, broken = ([r for r in report.get('results', []) if bool(r.get('red')) == red] for red in (False, True))
        count = Counter(r['result'] for r in rows)
        lines.append('%s (%s): %d ran, %d passed, %d failed, %d couldn\'t run; %d min in %d turns; %s' % (
            MACHINES[host], host, len(rows), count['passed'], count['failed'], count['couldnt-run'], report.get('seconds', 0) // 60,
            report.get('turns', 0), {'finished': 'nothing left', 'time': 'time over', 'gave-up': 'gave up', 'skipped': 'could not go on',
                                     'interrupted': 'stopped'}[report['outcome']]
            + (', %d left' % report['left'] if report.get('left') else '') + (' (%s)' % report['reason'] if report['reason'] else '')))
        if report.get('commit'):
            lines.append('  code of the checks: ' + report['commit'][:12])
        if broken:
            lines.append('  broken on purpose right after it passed, %d: %d failed as they must' % (
                len(broken), sum(r['result'] == 'failed' for r in broken)))
        for row in rows:
            if row['result'] == 'failed':
                lines.append('  failed: %s: %s' % (row['recipe'], row['reason']))
        if report.get('look'):
            lines.append('  flagged for review on this build: ' + ', '.join(report['look']))
        for reason, times in Counter(r['reason'] for r in rows + broken if r['result'] == 'couldnt-run').most_common():
            lines.append("  couldn't run, %d: %s" % (times, reason))
        if report.get('refused'):
            lines.append('  kept on the machine, because the text looks private: ' + ', '.join(report['refused']))
        if report.get('stop_seconds') is not None:
            lines.append('  stopped and freed the desktop in %s s' % report['stop_seconds'])
        if rows:
            lines += ['  desktop: ' + d for d in report['left_behind']] or ['  desktop: the same before and after every turn']
        if report.get('switched_off'):
            lines.append('  switched off: two rounds in a row could not run here.')
    return '\n'.join(lines) + '\n'


READER = """import json, sys
sys.path.insert(0, '.')
from tools.lab.surface_map import automated, evidence_results
def reads(document):
    try:
        evidence_results.parse(json.dumps(document).encode())
        return True
    except automated.ResultError:
        return False
print(json.dumps([reads(document) for document in json.load(sys.stdin)]))"""


def code_of(tag, folder):
    """Unpack GitHub's archive of TAG into FOLDER; returns where. Not with git, which could reach another checkout."""
    archive = Path(folder) / 'archive'
    try:
        with urllib.request.urlopen('%s/archive/refs/tags/%s.tar.gz' % (REPOSITORY, tag), timeout=60) as reply, archive.open('wb') as out:
            shutil.copyfileobj(reply, out)
        with tarfile.open(archive) as tar:
            tar.extractall(folder, filter='data')
        where, = (path for path in Path(folder).iterdir() if path.is_dir())
    except (http.client.HTTPException, tarfile.TarError, EOFError, zlib.error, ValueError) as error:
        raise OSError('the code of %s could not be fetched: %s' % (tag, error)) from None
    return where


def readable(documents, code):
    """For each document, whether the code in the folder CODE accepts it. -I: nothing of another checkout may help it."""
    return json.loads(subprocess.run([sys.executable, '-I', '-B', '-c', READER], input=json.dumps(documents), cwd=code, check=True,
                                     capture_output=True, text=True, timeout=300).stdout)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--state', type=Path, default=ROOT / 'work/map-round', help='directory containing the saved round')
    parser.add_argument('action', choices=['status'])
    args = parser.parse_args(argv)
    kept = load(args.state / 'round.json', None)
    print(summary(kept) if kept else 'no round yet')
    for host, entry in load(args.state / 'machines.json', {}).items():
        if entry.get('off'):
            print('%s is switched off: %s' % (host, entry['off']))
    for name in ('paused', 'publishing-off'):
        if (args.state / name).exists():
            print('%s: %s' % (name, (args.state / name).read_text(encoding='utf-8').strip()))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
