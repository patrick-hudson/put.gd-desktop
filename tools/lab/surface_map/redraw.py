#!/usr/bin/env python3
"""What the map-redraw workflow may draw, and whether it may publish now.

  redraw.py plan --output FILE        write tag, run_id and artifact_id of the newest published nightly
  redraw.py clear TAG --output FILE   write clear=true when TAG is still the newest and no nightly is running

A redraw shows the newest published nightly with the results recorded since. It never publishes
beside a running nightly, which draws the page itself, and it has nothing to draw when that
nightly's UI catalog is gone. An error of the API stops the job, so nothing is published then either.
"""
import argparse
import json
import re
import subprocess
import sys

REPOSITORY = 'repos/putgd/put.gd-desktop'
NIGHTLY = REPOSITORY + '/actions/workflows/nightly.yml/runs'
# In the order a run goes through them, so one that moves on between two questions is still seen.
UNFINISHED = ('requested', 'pending', 'waiting', 'queued', 'in_progress')


def api(path):
    return json.loads(subprocess.run(['gh', 'api', path], capture_output=True, check=True, timeout=60).stdout)


def running(get=api):
    return any(get('%s?status=%s&per_page=1' % (NIGHTLY, status))['total_count'] for status in UNFINISHED)


def newest(get=api):
    """Tag of the newest published nightly."""
    found = [r for r in get(REPOSITORY + '/releases?per_page=100')
             if r['prerelease'] and not r['draft'] and re.fullmatch(r'v[0-9.]+-nightly', r['tag_name'])]
    return max(found, key=lambda r: r['published_at'])['tag_name'] if found else None


def plan(get=api):
    """(what to draw or None, why)"""
    if running(get):
        return None, 'A nightly is running. It draws the map itself; start this again afterwards if it did not show the new results.'
    tag = newest(get)
    if not tag:
        return None, 'There is no published nightly.'
    commit = get('%s/commits/%s' % (REPOSITORY, tag))['sha']
    for run in get('%s?head_sha=%s&branch=nightly&per_page=100' % (NIGHTLY, commit))['workflow_runs']:
        found = [a for a in get('%s/actions/runs/%d/artifacts?name=ui-catalog' % (REPOSITORY, run['id']))['artifacts'] if not a['expired']]
        if run['head_sha'] == commit and run['event'] in ('schedule', 'workflow_dispatch') and found:
            return {'tag': tag, 'run_id': run['id'], 'artifact_id': max(found, key=lambda a: a['created_at'])['id']}, 'Drawing %s.' % tag
    return None, '%s has no UI catalog any more, so there is nothing to draw it from. The next nightly draws the map.' % tag


def clear(tag, get=api):
    """Whether a page of TAG may still be published."""
    return not running(get) and newest(get) == tag


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    commands.add_parser('plan').add_argument('--output', required=True)
    command = commands.add_parser('clear')
    command.add_argument('tag')
    command.add_argument('--output', required=True)
    args = parser.parse_args(argv)
    if args.command == 'plan':
        values, why = plan()
        values = values or {'tag': ''}
    else:
        free = clear(args.tag)
        values = {'clear': str(free).lower()}
        why = 'No nightly is running and this is still the newest one.' if free else 'A nightly started or was published meanwhile, so nothing is published here.'
    print(why)
    with open(args.output, 'a', encoding='utf-8') as stream:
        stream.writelines('%s=%s\n' % item for item in values.items())
    return 0


if __name__ == '__main__':
    sys.exit(main())
