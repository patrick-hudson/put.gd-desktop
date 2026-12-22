#!/usr/bin/env python3
"""Run the surface driver's recipes in a disposable guest: real clicks and keys where the repo forbids
them on the physical desktop (GNOME on Wayland needs a lab-only Shell extension for them).

  guest_recipes.py run TAG --desktop fedora-gnome-wayland --package rpm --recipes 'bar.*,recsel.*'
  guest_recipes.py run ... --red             break the real thing: every recipe must fail
  guest_recipes.py run ... --keep MINUTES    keep the guest while RUN/keep exists
  guest_recipes.py more RUN --recipes NAMES  run recipes on the guest another run keeps

Run it on a builder. guest.py starts and retires the guest under guard.py, and nightly_desktop_guest.py
prepares it exactly as for the nightly desktop check. RUN/run.json and RUN/results.json are what
results.py reads; their results say guest.
"""
import argparse
import datetime as dt
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
from tools.lab import lab, nightly_desktops as nightly  # noqa: E402
from tools.lab.map_suite import guard, guest, results, suite  # noqa: E402
from tools.lab.map_suite.api import COULDNT_RUN, CouldntRun, FAILED, PASSED, utc  # noqa: E402

DISK_GIB, RAM_GIB, SETUP_SECONDS = 24, 7, 1500


def provision(run, row, out):
    """What grading a recording needs beside the nightly's own probes, in this overlay only."""
    lab.verify_owned_guest(run)
    lab.put(run, str(suite.whole_ffmpeg()), 'ffmpeg-full')
    install = 'sudo -n dnf --color=never install -y ffmpeg-free python3-pillow' if row['package'] == 'rpm' else \
              'sudo -n apt-get install -y --no-install-recommends ffmpeg python3-pil'
    done = lab.command(lab.ssh_args(run) + ['sh', '-s'], check=False, timeout=600, input=install + ''' &&
sudo -n install -m 0755 "$HOME/ffmpeg-full" /usr/local/bin/ffmpeg-full && command -v ffprobe ffmpeg-full && cat /etc/os-release\n''')
    (out / 'grading-tools.txt').write_text(done.stdout + '\n' + done.stderr)
    if done.returncode:
        raise CouldntRun('the tools that read a recording could not be installed in the guest')


def prepare(run, row, plan, out, job):
    """The published package installed and the desktop ready, as the nightly check does it."""
    from tools.lab.nightly_desktop_guest import install_rpm, prepare as desktop
    package, commit = suite.published(plan['tag'], row['asset'])
    if commit != plan['commit']:
        raise CouldntRun('the release now names another commit')
    if row['package'] == 'rpm':
        install_rpm(run, package, out)
    else:
        done = job.run([sys.executable, str(ROOT / 'tools/lab/lab.py'), 'install', '--run', str(run),
                        '--appimage' if row['package'] == 'appimage' else '--deb', str(package)], timeout=900, cwd=ROOT)
        if done.returncode:
            raise CouldntRun('the package could not be installed in the guest')
    provision(run, row, out)
    return desktop(run, row, out)


def attempt(folder, plan, recipe, run, profiles, red, start):
    """One recipe in its own process and private session in the guest."""
    name = recipe['name']
    out = folder / 'recipes' / (name + ('-red' if red else ''))
    out.parent.mkdir(exist_ok=True)
    if out.exists():
        out.rename(out.with_name(out.name + '.' + uuid.uuid4().hex[:6]))
    began = time.time()
    command = ['nice', '-n', '10', sys.executable, '-m', 'tools.lab.surface_driver.run', '--desktop', plan['desktop'],
               '--host', plan['host'], '--placement', 'guest', '--guest', lab.state(run)['profile'], '--run', str(run),
               '--package', plan['package'], '--destination', 'local', '--recipes', name, '--catalog', plan['catalog'],
               '--build', plan['commit'], '--profiles', str(profiles), '--session-root', '/dev/shm/n' + uuid.uuid4().hex[:8],
               '--out', str(out), '--campaign', 'map-suite', '--coverage', str(out) + '-coverage.json']
    try:
        with open(str(out) + '.log', 'ab') as log:
            start(command + (['--red'] if red else []), cwd=ROOT, stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                  timeout=recipe['timeout'] + 300)
        result, reason = results.verdict(out, name, plan['commit'])
    except (CouldntRun, guard.CouldntRun) as error:
        result, reason = COULDNT_RUN, str(error)
    except (OSError, subprocess.SubprocessError) as error:
        result, reason = COULDNT_RUN, 'the runner failed: ' + type(error).__name__
    issue = None if result == PASSED else results.known_issue(out, name)
    return suite.finished(recipe, result, reason, seconds=round(time.time() - began), evidence=out.name, **({'issue': issue} if issue else {}))


def batch(folder, plan, run, profiles, start):
    done = []
    for number, recipe in enumerate(plan['recipes'], 1):
        done.append(attempt(folder, plan, recipe, run, profiles, plan['red'], start))
        nightly.save(folder / 'results.json', {'results': done})
        last = done[-1]
        print('%3d/%d %-11s %4ds %s: %s' % (number, len(plan['recipes']), last['result'], last['seconds'], recipe['name'], last['reason']), flush=True)
        if len(done) > 1 and suite.same_reason(done[-2], last):
            print('stopped: two in a row could not run for the same reason', flush=True)
            break
    results.write([folder], folder / 'coverage.json')
    return 0 if all(r['result'] == (FAILED if plan['red'] else PASSED) for r in done) else 1


def execute(folder, plan, keep):
    row = dict(guest.rows().get(plan['desktop']) or {})
    if not row:
        raise CouldntRun('this machine has no image of that desktop')
    row.update(package=plan['package'], asset=plan['asset'])
    run = ROOT / 'work/lab-runs' / ('m' + uuid.uuid4().hex[:7])
    run.parent.mkdir(parents=True, exist_ok=True)
    limit = SETUP_SECONDS + sum(r['timeout'] + 300 for r in plan['recipes']) + keep * 60
    with guard.job('guest-recipes', need_disk_gib=DISK_GIB, need_ram_gib=RAM_GIB, timeout=limit, output=folder,
                   max_output_gib=4, guest=True) as job:
        guest.launch(row, run, folder, job)
        nightly.save(folder / 'guest.json', {'run': str(run), 'profiles': str(folder / 'profiles')})
        try:
            prepare(run, row, plan, folder, job)
        except (lab.LabError, RuntimeError, subprocess.SubprocessError) as error:
            (folder / 'prepare-error.txt').write_text(repr(error))
            raise CouldntRun('the guest could not be prepared: %s' % type(error).__name__) from error
        print('%s the guest is ready' % utc(), flush=True)
        status = batch(folder, plan, run, folder / 'profiles', job.run)
        hold, end = folder / 'keep', time.monotonic() + keep * 60
        if keep:
            hold.write_text('remove this file to retire the guest\n')
            print('the guest stays up while %s exists, at most %d minutes' % (hold, keep), flush=True)
        while hold.exists() and time.monotonic() < end:
            time.sleep(2)
            job.check()
    return status


def plan_run(tag, desktop, package, patterns, red):
    asset = guest.ASSETS[desktop].get(package)
    if not asset:
        raise CouldntRun('put.gd has no such package for this desktop')
    _, commit = suite.published(tag, asset)
    recipes = [r for r in suite.choose(patterns, desktop) if r.red or not red]
    recipes = [r for r in recipes if not suite.parked(r.name, desktop, 'guest')]
    if not recipes:
        raise CouldntRun('nothing to run')
    return dict(tag=tag, commit=commit, desktop=desktop, mode='guest', host=guard.machine(), package=package, asset=asset,
                catalog=str(suite.catalog(tag, commit)), red=red, started=utc(),
                recipes=[dict(name=r.name, interactions=r.interactions, checks=r.checks, timeout=r.timeout) for r in recipes])


def new_folder(plan):
    folder = suite.BASE / 'runs' / ('%s-%s-%s' % (dt.datetime.now(dt.timezone.utc).strftime('%Y%m%dT%H%M%SZ'), plan['desktop'], uuid.uuid4().hex[:4]))
    folder.mkdir(parents=True, mode=0o700)
    nightly.save(folder / 'run.json', plan)
    print(folder, flush=True)
    return folder


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    actions = parser.add_subparsers(dest='action', required=True)
    running, more = actions.add_parser('run'), actions.add_parser('more')
    running.add_argument('tag')
    running.add_argument('--desktop', required=True, choices=sorted(guest.ASSETS))
    running.add_argument('--package', required=True, choices=('deb', 'rpm', 'appimage'))
    running.add_argument('--keep', type=int, default=0, metavar='MINUTES')
    more.add_argument('kept', type=Path, metavar='RUN')
    for command in (running, more):
        command.add_argument('--recipes', required=True, help='comma-separated names, globs, interactions or lanes')
        command.add_argument('--red', action='store_true')
    args = parser.parse_args(argv)
    try:
        if args.action == 'run':
            plan = plan_run(args.tag, args.desktop, args.package, args.recipes, args.red)
            return execute(new_folder(plan), plan, args.keep)
        first, at = suite.read(args.kept / 'run.json'), suite.read(args.kept / 'guest.json')
        if not (args.kept / 'keep').exists():
            raise CouldntRun('that run keeps no guest')
        plan = plan_run(first['tag'], first['desktop'], first['package'], args.recipes, args.red)
        # The run that keeps the guest also guards it and retires it.
        return batch(new_folder(plan), plan, Path(at['run']), Path(at['profiles']), lambda command, **more: subprocess.run(command, check=False, **more))
    except (CouldntRun, guard.CouldntRun) as error:
        print(json.dumps({'result': COULDNT_RUN, 'reason': str(error)}))
        return 75


if __name__ == '__main__':
    raise SystemExit(main())
