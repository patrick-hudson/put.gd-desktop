#!/usr/bin/env python3
"""Run the two-monitor, Hyprland, keyring and shortener checks in a disposable guest, on the builder that has its image.

  hold NAME --profile gnome-wayland --golden IMAGE.qcow2 --known-hosts FILE --desktop ubuntu-gnome-wayland
            --package deb --artifact FILE.deb [--heads 2 --layout 1280x800+0+0,1024x768+1280+0]
  run NAME 'monitors.capture_monitor monitors.menus' [--red | --older] --catalog DIR --build COMMIT
  results 'NAME NAME' --recipes monitors --tag v26.1221.9027 --build COMMIT --output FILE.json [--issue monitors.menus=1234]

`hold` starts the guest under the map suite's guard, types a key of this run's own into a terminal of the
golden (which accepts no key that a builder may hold), installs the published build and prepares the desktop.
The guest stays until `out/NAME/STOP` appears or its hours are over. `run` adds one result folder for every
recipe; exit 75 means the machine has no room now. --older gives a check that asks for the marker a picture from
before the page changed: the marker's own deliberate failure, for a check whose --red can't show it. `results` writes the
newest green and red run of every recipe in the map's format. All work under --root (default ~/work/map-suite/multi-output).
"""
import argparse
import importlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import threading
import time
import uuid

REPOSITORY = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPOSITORY))
from tools.lab import fresh_guest, lab, nightly_desktop_guest  # noqa: E402
from tools.lab.map_suite import api, guard, proof, results, source  # noqa: E402
from tools.lab.surface_driver.api import REGISTRY  # noqa: E402

GUEST_PASSWORD = 'putgd-lab'  # the disposable guests' published login
TWO = '1280x800+0+0,1024x768+1280+0'
CODES = {' ': 'spc', '-': 'minus', '=': 'equal', '/': 'slash', '.': 'dot', ';': 'semicolon', "'": 'apostrophe', '\\': 'backslash', '\n': 'ret'}
SHIFTED = {'_': 'minus', '+': 'equal', '>': 'dot', '<': 'comma', '"': 'apostrophe', '~': 'grave_accent', '|': 'backslash', ':': 'semicolon',
           '&': '7', '$': '4', '(': '9', ')': '0'}


def say(text):
    print(time.strftime('%H:%M:%SZ', time.gmtime()), text, flush=True)


def type_text(run, text):
    with lab.QMP(run / 'qmp.sock', timeout=60) as qmp:
        for letter in text:
            keys = (['shift', letter.lower()] if letter.isupper() else ['shift', SHIFTED[letter]] if letter in SHIFTED
                    else [CODES.get(letter, letter)])
            chord(qmp, keys)


def chord(qmp, keys):
    for down in (True, False):
        qmp.execute('input-send-event', {'events': [{'type': 'key', 'data': {'down': down, 'key': {'type': 'qcode', 'data': key}}}
                                                    for key in (keys if down else keys[::-1])]})
        time.sleep(.012)


def type_key(run, public, terminal, done):
    """Until the guest answers over SSH, add PUBLIC to its user's keys in a terminal, as at its keyboard."""
    command = "printf '\\n%s\\n' >> ~/.ssh/authorized_keys; sync" % public
    while not done.is_set() and not (run / 'qmp.sock').exists():
        time.sleep(.5)
    done.wait(50)
    while not done.is_set():
        try:
            with lab.QMP(run / 'qmp.sock') as qmp:
                chord(qmp, ['alt', 'f2'] if terminal == 'run' else ['meta_l', 'ret'] if terminal == 'super-return' else ['ctrl', 'alt', 't'])
            time.sleep(4)
            type_text(run, 'sh -c "' + command.replace('\\n', '\\\\n') + '"\n' if terminal == 'run' else command + '; exit\n')
        except Exception as error:  # noqa: BLE001 - the guest may still be starting; the launch has its own deadline
            say('typing the key: ' + repr(error))
        done.wait(25)


# What a user types on a guest whose sudo asks for the password: put.gd and the tools the checks read the screen with.
DEB_INSTALL = r'''printf '%s\n' PASSWORD | sudo -S -p '' -v
tools='TOOLS python3-gi-cairo'
plan=$(LC_ALL=C sudo -n apt-get -s install --no-install-recommends "$HOME/putgd.deb" $tools) || exit 1
if printf '%s\n' "$plan" | grep -E '^Inst (mutter|gnome-shell|cinnamon|muffin|kwin|plasma|xorg|mesa|pipewire|xdg-desktop-portal)'; then exit 3; fi
sudo -n install -d -m 0755 /etc/putgd && sudo -n install -m 0644 /dev/null /etc/putgd/version-count-off
sudo -n env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "$HOME/putgd.deb" $tools
'''


def install(run, args, out):
    if args.package == 'rpm':
        nightly_desktop_guest.install_rpm(run, args.artifact, out, password=GUEST_PASSWORD if args.sudo_password else '')
        return
    if args.package == 'deb' and args.sudo_password:
        (run / 'package.json').unlink(missing_ok=True)
        lab.put(run, str(args.artifact), 'putgd.deb')
        done = lab.command(lab.ssh_args(run) + ['sh', '-s'], check=False, timeout=900,
                           input=DEB_INSTALL.replace('PASSWORD', GUEST_PASSWORD).replace('TOOLS', nightly_desktop_guest.DEB_TOOLS))
        (out / 'install.log').write_text(done.stdout + '\n' + done.stderr)
        if done.returncode:
            raise RuntimeError('apt did not install the package; install.log has its words')
        lab.write_json(run / 'package.json', dict(sha256=lab.hash_file(args.artifact), filename=args.artifact.name, format='deb',
                                                  installedBinarySha256=lab.verify_installed_binaries(run, args.artifact)))
        return
    with (out / 'install.log').open('w') as log:
        subprocess.run([sys.executable, 'tools/lab/lab.py', 'install', '--run', str(run), '--appimage' if args.package == 'appimage' else '--deb',
                        str(args.artifact)], cwd=REPOSITORY, stdout=log, stderr=subprocess.STDOUT, timeout=1600, check=True)


def prepare(run, args, out):
    row = {'desktop': args.desktop, 'package': args.package, 'profile': args.profile}
    if args.sudo_password:
        row['probePackageManager'] = 'installed'   # with put.gd, by password; a Fedora image like that has its tray extension
    elif args.package == 'deb' or args.package == 'appimage' and args.profile.split('-')[0] in ('gnome', 'cinnamon', 'kde', 'neon', 'ubuntu'):
        row['probePackageManager'] = 'deb'     # the lab's tools come from apt there, also beside an AppImage
    nightly_desktop_guest.before_install(run, out)
    if args.package == 'appimage' and (missing := fresh_guest.lacking(fresh_guest.look(run, args.artifact, out))):
        raise RuntimeError(missing)
    install(run, args, out)
    nightly_desktop_guest.prepare(run, row, out)
    if 'budgie' in args.desktop:
        # Budgie puts its panel, and with it the tray, on the monitor that appeared first.
        lab.guest_session(run, 'gsettings set com.solus-project.budgie-panel primary-monitor-list "[\'Virtual-1\']"\n', timeout=15)
    lab.layout(run, args.layout)


def hold(args, run, out):
    with guard.job('monitors-' + args.name, 25, args.memory_mib / 1024 + .5, args.hours * 3600, out, 6, guest=True) as job:
        job.track(run)
        lab.write_json(out / 'guest.json', {k: getattr(args, k) for k in ('desktop', 'profile', 'package')})
        key = out / 'boot'
        if not key.exists():
            subprocess.run(['ssh-keygen', '-q', '-t', 'ed25519', '-N', '', '-C', 'boot', '-f', str(key)], check=True)
        pin = next(' '.join(line.split()[1:3]) for line in args.known_hosts.read_text().splitlines() if ' ssh-ed25519 ' in line)
        (out / 'known_hosts').write_text('[127.0.0.1]:%d %s\n' % (args.ssh_port, pin))
        done = threading.Event()
        threading.Thread(target=type_key, daemon=True,
                         args=(run, ' '.join((out / 'boot.pub').read_text().split()[:2]), args.terminal, done)).start()
        try:
            with (out / 'launch.log').open('w') as log:
                launched = job.run([str(part) for part in (sys.executable, 'tools/lab/lab.py', 'launch', '--profile', args.profile, '--golden', args.golden, '--run', run,
                                    '--bootstrap-key', key, '--known-hosts', out / 'known_hosts', '--ssh-port', args.ssh_port,
                                    '--vnc-display', args.vnc_display, '--heads', args.heads, '--layout', args.layout, '--memory-mib', args.memory_mib,
                                    '--timeout', 300)],
                                   cwd=REPOSITORY, stdout=log, stderr=subprocess.STDOUT, timeout=600)
        finally:
            done.set()
        if launched.returncode:
            raise SystemExit('the guest did not start: ' + (out / 'launch.log').read_text()[-600:])
        job.register(lab.state(run)['pid'])
        say('booted')
        try:
            prepare(run, args, out)
            say('READY')
        except Exception as error:  # noqa: BLE001 - kept for a look; no recipe runs without the profiles prepare() writes last
            say('SETUP FAILED, the guest stays for a look: ' + repr(error)[-800:])
        while not (out / 'STOP').exists():
            job.check()
            time.sleep(2)
        lab.reset(run)
        say('stopped')


def check(args, run, out):
    guest = json.loads((out / 'guest.json').read_text())
    failed, kind = 0, '-red' if args.red else '-older' if args.older else ''
    environment = {**os.environ, **api.DRIVER, **({proof.OLDER: '1'} if args.older else {})}
    for recipe in args.recipes.split():
        folder = out / ('%s-%s%s' % (time.strftime('%H%M%S', time.gmtime()), recipe, kind))
        command = [sys.executable, '-m', 'tools.lab.surface_driver.run', '--desktop', guest['desktop'], '--host', os.uname().nodename,
                   '--placement', 'guest', '--guest', guest['profile'], '--run', run, '--package', guest['package'], '--destination', 'local',
                   '--recipes', recipe, '--catalog', args.catalog, '--build', args.build, '--profiles', out / 'profiles',
                   '--session-root', '/dev/shm/m' + uuid.uuid4().hex[:8], '--out', folder, '--campaign', 'map-suite',
                   '--coverage', str(folder) + '-coverage.json', *(['--red'] if args.red else [])]
        code = api.recipe_version(recipe)
        Path(str(folder) + '.code').write_text(code)
        proof.forget(folder)
        lab.write_json(Path(str(folder) + '.source'), source.now())
        with Path(str(folder) + '.log').open('w') as log:
            subprocess.run(['nice', '-n', '5', *map(str, command)], cwd=REPOSITORY, env=environment, stdout=log, stderr=subprocess.STDOUT)
        result, reason = results.verdict(folder, recipe, args.build)   # the receipt: coverage.json leaves out a check that claims no action
        say(' | '.join((result.upper(), recipe, reason[:400])))
        failed += result != (api.FAILED if kind else api.PASSED)
    return 1 if failed else 0


def collect(args, runs):
    """The newest green and red run of each recipe of the modules, and every failure of the green ones, one folder in the map suite's own form for each guest."""
    modules = args.recipes.split()
    for module in modules:
        importlib.import_module('tools.lab.surface_driver.recipes.' + module)
    known, issues, folders = {recipe.name: recipe for recipe in REGISTRY}, dict(pair.split('=') for pair in args.issue), []
    for out in runs:
        guest, found = json.loads((out / 'guest.json').read_text()), {}
        for receipt in sorted(out.glob('*/receipt.json')):
            row = next(iter(json.loads(receipt.read_text())['interactions']), {})
            name, red = row.get('recipe', ''), next((kind for kind in ('-red', '-older') if receipt.parent.name.endswith(kind)), '')
            if name.partition('.')[0] not in modules or name not in known:
                continue
            result, reason = results.verdict(receipt.parent, name, args.build)
            if result == api.PASSED and known[name].function.__doc__:   # what a pass means, not its last assertion
                reason = ' '.join(known[name].function.__doc__.split('\n\n')[0].split())
            # Every failure stays: a check that failed once and then passed has done both.
            place = name, red, row['at'] if result == api.FAILED and not red else None
            kept = found.get(place)
            # A run that saw something real is not replaced by one that couldn't.
            if kept and (result == api.COULDNT_RUN) != (kept['result'] == api.COULDNT_RUN):
                if result == api.COULDNT_RUN:
                    continue
            elif kept and kept['at'] > row['at']:
                continue
            found[place] = dict(recipe=name, interactions=list(known[name].interactions), checks=list(known[name].checks),
                                    result=result, reason=reason, at=row['at'], evidence='../' + receipt.parent.name)   # where its proof is
            code = Path(str(receipt.parent) + '.code')
            if code.exists():
                found[place]['code'] = code.read_text()
            made_by = code.with_suffix('.source')
            if made_by.exists():
                found[place]['source'] = json.loads(made_by.read_text())
            if name in issues and not red and result == api.FAILED:
                found[place]['issue'] = int(issues[name])
        for red in (False, True):
            folder = out / ('results-red' if red else 'results')
            folder.mkdir(exist_ok=True)
            lab.write_json(folder / 'run.json', dict(red=red, desktop=guest['desktop'], package=guest['package'], mode='guest',
                                                     tag=args.tag, commit=args.build))
            lab.write_json(folder / 'results.json', dict(results=[row for key, row in found.items() if bool(key[1]) == red]))
            folders.append(folder)
    for row in results.write(folders, args.output):
        say(' | '.join((row['desktop'], row['recipe'], 'red' if row.get('red') else row['result'], row['sentence'][-160:])))
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--root', type=Path, default=Path.home() / 'work/map-suite/multi-output')
    commands = parser.add_subparsers(dest='command', required=True)
    keep = commands.add_parser('hold')
    keep.add_argument('name')
    for name in ('profile', 'desktop'):
        keep.add_argument('--' + name, required=True)
    for name in ('golden', 'known-hosts', 'artifact'):
        keep.add_argument('--' + name, type=Path, required=True)
    keep.add_argument('--package', choices=('deb', 'rpm', 'appimage'), required=True)
    keep.add_argument('--terminal', choices=('ctrl-alt-t', 'super-return', 'run'), default='ctrl-alt-t', help='how a terminal opens there')
    keep.add_argument('--sudo-password', action='store_true', help="the guest's sudo asks for the lab login's password")
    keep.add_argument('--ssh-port', type=int, default=22601)
    keep.add_argument('--vnc-display', type=int, default=41)
    keep.add_argument('--hours', type=float, default=5)
    keep.add_argument('--memory-mib', type=int, default=4096)
    keep.add_argument('--heads', type=int, default=2)
    keep.add_argument('--layout', default=TWO)
    run = commands.add_parser('run')
    run.add_argument('name')
    run.add_argument('recipes')
    broken = run.add_mutually_exclusive_group()
    broken.add_argument('--red', action='store_true')
    broken.add_argument('--older', action='store_true')
    run.add_argument('--catalog', type=Path, required=True)
    run.add_argument('--build', required=True)
    file = commands.add_parser('results')
    file.add_argument('names')
    file.add_argument('--recipes', required=True, help="the recipe modules, as in 'monitors keyring'")
    file.add_argument('--issue', action='append', default=[], help='RECIPE=NUMBER of the app issue that a failure is')
    file.add_argument('--output', type=Path, required=True)
    for name in ('tag', 'build'):
        file.add_argument('--' + name, required=True)
    args = parser.parse_args()
    if args.command == 'results':
        return collect(args, [args.root.absolute() / 'out' / name for name in args.names.split()])
    out, folder = args.root.absolute() / 'out' / args.name, REPOSITORY / 'work/lab-runs' / args.name
    out.mkdir(parents=True, exist_ok=True, mode=0o700)
    folder.parent.mkdir(parents=True, exist_ok=True)
    try:
        return hold(args, folder, out) if args.command == 'hold' else check(args, folder, out)
    except guard.CouldntRun as reason:
        say("couldn't run: %s" % reason)
        return guard.COULDNT_RUN


if __name__ == '__main__':
    sys.exit(main())
