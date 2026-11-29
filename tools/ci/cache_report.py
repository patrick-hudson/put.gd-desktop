#!/usr/bin/env python3
"""Report every cache this CI run failed to save or restore.

actions/cache only logs a failed save or restore as a warning and the job still
passes, so a cache that never saves goes unnoticed: Fedora's package jobs rebuilt
everything from scratch on every run that way (#2161). The `CI` summary job runs
this after every other job. It reads the run's job annotations, writes each
failed save or restore to the job summary and turns it into an error annotation
on the `CI` check. It never fails the run: a cache outage must not block a merge.

    python3 tools/ci/cache_report.py --repo OWNER/NAME --run ID --attempt N
"""
import argparse
import json
import os
import subprocess
import sys

# actions/cache's own warnings (core.warning in its save and restore steps).
FAILURES = ('Failed to save:', 'Failed to restore:')


def failures(jobs, annotations_of):
    """Return (job name, message) for each cache warning, in job order."""
    found = []
    for job in jobs:
        if job.get('conclusion') == 'skipped':
            continue
        for note in annotations_of(job['id']):
            message = (note.get('message') or '').strip()
            if note.get('annotation_level') == 'warning' and message.startswith(FAILURES):
                found.append((job['name'], message))
    return found


def summary(found):
    if not found:
        return '### Caches\n\nEvery cache this run saved or restored worked.\n'
    lines = ['### Caches', '', 'These caches did not save or restore, so a later run rebuilds what they hold:', '',
             '| Job | actions/cache |', '| --- | --- |']
    lines += [f"| {job} | {message.replace('|', '/')} |" for job, message in found]
    return '\n'.join(lines) + '\n'


def gh_json_lines(path, jq):
    result = subprocess.run(['gh', 'api', '--paginate', path, '--jq', jq], check=True, text=True,
                            stdout=subprocess.PIPE)
    return [json.loads(line) for line in result.stdout.splitlines() if line]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--repo', required=True)
    parser.add_argument('--run', required=True)
    parser.add_argument('--attempt', required=True)
    args = parser.parse_args()
    try:
        jobs = gh_json_lines(f'repos/{args.repo}/actions/runs/{args.run}/attempts/{args.attempt}/jobs?per_page=100',
                             '.jobs[] | {id, name, conclusion}')
        found = failures(jobs, lambda job: gh_json_lines(
            f'repos/{args.repo}/check-runs/{job}/annotations?per_page=100', '.[]'))
    except (subprocess.CalledProcessError, ValueError) as error:
        print(f'::warning title=Cache report::Could not read this run\'s annotations: {error}')
        return 0
    for job, message in found:
        text = f'{job}: {message}'.replace('%', '%25').replace('\r', '%0D').replace('\n', '%0A')
        print(f'::error title=Cache not saved or restored::{text}')
    text = summary(found)
    print(text, end='')
    if os.environ.get('GITHUB_STEP_SUMMARY'):
        with open(os.environ['GITHUB_STEP_SUMMARY'], 'a', encoding='utf-8') as out:
            out.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
