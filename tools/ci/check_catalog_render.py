#!/usr/bin/env python3
"""Render a complete offscreen UI catalog without comparing pixels.

Nightly and release workflows run this to produce the exact-build UI catalog.
The catalog's own checks must pass, and its manifest must describe a full,
synthetic render with no skipped captures and every listed image present.

With --parts it renders one shard (#2162): the catalog parts named, into
their own folder. With --merge it joins the shard folders into OUTPUT, the
same files and manifest one unsharded render writes, and checks that.
With --sharded it renders all default shards in parallel and merges them.
"""
import argparse
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

SCHEMES = ('dark', 'light')
SHARDS = ('main-1', 'main-2', 'main-3', 'pages,editor', 'review,large-text', 'about,widths')
REPORT = 'catalog-check.json'
# A stopped wall clock and a fixed zone for the render: History shows times
# and dates taken from the clock (tests/gui/ui_catalog.cpp seeds it from
# "now"), down to milliseconds. Monotonic time, which Qt's timers use, runs.
CLOCK = '2026-06-15 12:00:00'
# The catalog's data folders show in Settings, so their paths are fixed too.
DATA_ROOT = Path('/tmp')
DATA_MARKER = '.putgd-catalog-data'
FULL_SCOPE = {'review': True, 'recordOnly': False, 'editorOnly': False, 'handshake': False}
# The desktop's colour scheme must not decide the render (cmake/TestsGui.cmake, #251).
UNSET = ('DBUS_SESSION_BUS_ADDRESS', 'XDG_CURRENT_DESKTOP', 'QT_QPA_PLATFORMTHEME', 'WAYLAND_DISPLAY', 'DISPLAY')


def faketime_library():
    for candidate in ('/usr/lib/x86_64-linux-gnu/faketime/libfaketime.so.1',
                      '/usr/lib/aarch64-linux-gnu/faketime/libfaketime.so.1',
                      '/usr/lib/faketime/libfaketime.so.1', '/usr/lib64/faketime/libfaketime.so.1'):
        if Path(candidate).is_file():
            return candidate
    return None


def prepare_output(output):
    """Empty OUTPUT, but only when it is new, empty or an earlier run of this script."""
    if output.exists():
        if any(output.iterdir()) and not (output / REPORT).is_file():
            raise SystemExit('refusing to replace %s: not an earlier catalog check (no %s)' % (output, REPORT))
        shutil.rmtree(output)
    output.mkdir(parents=True)


def data_folder(scheme, text_scale, parts=None):
    """The fixed, emptied data folder of one render variant, and its lock.

    Two renders of one variant (two build trees on one host) take turns.
    Settings shows the folder's path, and only the shard keeping main-1 renders
    those states (putgd-ui-catalog's CatalogShard): it has the fixed folder, and
    every other shard a folder of its own, so shards render side by side.
    """
    shard = '-' + '+'.join(parts) if parts and 'main-1' not in parts else ''
    folder = DATA_ROOT / ('putgd-catalog-%s%s%s' % (scheme, '-text-%s' % text_scale if text_scale else '', shard))
    lock = open(str(folder) + '.lock', 'a')
    fcntl.flock(lock, fcntl.LOCK_EX)
    if folder.exists():
        if not (folder / DATA_MARKER).is_file():
            raise SystemExit('refusing to reuse %s: not a catalog data folder (no %s)' % (folder, DATA_MARKER))
        shutil.rmtree(folder)
    folder.mkdir(mode=0o700)
    (folder / DATA_MARKER).write_text('')
    return folder, lock


def render(binary, scheme, output, text_scale=None, log=sys.stderr, parts=None):
    """Run the catalog offscreen at the fixed clock; returns (exit status, seconds)."""
    library = faketime_library()
    if library is None:
        raise SystemExit('libfaketime is required for a reproducible catalog clock (apt install faketime)')
    env = {k: v for k, v in os.environ.items() if k not in UNSET and not k.startswith('PUTGD_CATALOG_')}
    env.update({'QT_QPA_PLATFORM': 'offscreen', 'TZ': 'UTC', 'LC_ALL': 'C.UTF-8', 'LANG': 'C.UTF-8',
                'LD_PRELOAD': library, 'FAKETIME': CLOCK, 'FAKETIME_DONT_FAKE_MONOTONIC': '1',
                'PUTGD_CATALOG_THEME': scheme})
    env.pop('PUTGD_TEXT_SCALE', None)
    if text_scale:
        env['PUTGD_TEXT_SCALE'] = str(text_scale)
    if parts:
        env['PUTGD_CATALOG_PARTS'] = ','.join(parts)
    data, lock = data_folder(scheme, text_scale, parts)
    try:
        with tempfile.TemporaryDirectory(prefix='pgcat-') as runtime:
            os.chmod(runtime, 0o700)
            env.update({'XDG_RUNTIME_DIR': runtime, 'PUTGD_CATALOG_DATA_DIR': str(data)})
            started = time.monotonic()
            status = subprocess.run([str(binary), str(output)], env=env, stdout=log, stderr=log).returncode
        return status, time.monotonic() - started
    finally:
        shutil.rmtree(data, ignore_errors=True)
        lock.close()


def render_problem(directory):
    """Why DIRECTORY is not a complete, clean catalog render, or '' when it is.

    Skipped captures never constitute a complete render.

    putgd-ui-catalog writes manifest.json last, with its scope and every image it saved.
    """
    try:
        manifest = json.loads((Path(directory) / 'manifest.json').read_text())
    except (OSError, ValueError):
        return 'no readable manifest.json; the catalog did not finish'
    if manifest.get('kind') != 'synthetic-ui-catalog' or manifest.get('sourceReads') != 0:
        return 'manifest.json is not a clean synthetic catalog run'
    # Every state needs a full offscreen run of a build with the review states.
    if manifest.get('platform') != 'offscreen' or manifest.get('scope') != FULL_SCOPE:
        return 'not a full offscreen catalog run (platform %r, scope %r)' % (manifest.get('platform'),
                                                                             manifest.get('scope'))
    skipped = [s.get('state') for s in manifest.get('skippedCaptures') or []]
    if skipped:
        return 'the catalog skipped captures: ' + ', '.join(map(str, skipped))
    images = manifest.get('images') or []
    captures = [c.get('file') for c in manifest.get('captures') or []]
    if not captures or not images:
        return 'manifest.json lists no images'
    missing = [name for name in images + captures if not name or not (Path(directory) / name).is_file()]
    if missing:
        return 'images listed in manifest.json are missing: ' + ', '.join(map(str, missing[:10]))
    if '46a-capture-countdown.png' in images:
        try:
            pill = json.loads((Path(directory) / '46a-capture-countdown.controls.json').read_text())
        except (OSError, ValueError):
            return 'countdown cancel inventory is missing or unreadable'
        bounds = [0, 0, pill.get('width'), pill.get('height')]
        if not any(c.get('name') == 'captureCountdown' and c.get('kind') == 'button'
                   and c.get('enabled') is True and c.get('rect') == bounds
                   for c in pill.get('controls', [])):
            return 'countdown cancel control does not cover the full pill'
    return ''


def shard_problem(directory, parts):
    """Why DIRECTORY is not a clean render of the shard PARTS, or '' when it is."""
    try:
        manifest = json.loads((Path(directory) / 'manifest.json').read_text())
    except (OSError, ValueError):
        return 'no readable manifest.json; the shard did not finish'
    if manifest.get('kind') != 'synthetic-ui-catalog' or manifest.get('sourceReads') != 0:
        return 'manifest.json is not a clean synthetic catalog run'
    scope = dict(FULL_SCOPE, parts=list(parts))
    if manifest.get('platform') != 'offscreen' or manifest.get('scope') != scope:
        return 'not an offscreen render of parts %s (platform %r, scope %r)' % (
            ','.join(parts), manifest.get('platform'), manifest.get('scope'))
    skipped = [s.get('state') for s in manifest.get('skippedCaptures') or []]
    if skipped:
        return 'the catalog skipped captures: ' + ', '.join(map(str, skipped))
    if not manifest.get('captures') or not manifest.get('images'):
        return 'manifest.json lists no images'
    missing = [c.get('file') for c in manifest.get('captures') or []
               if not c.get('file') or not (Path(directory) / c['file']).is_file()]
    if missing:
        return 'images listed in manifest.json are missing: ' + ', '.join(map(str, missing[:10]))
    return ''


def merge(binary, output, shards, log=sys.stderr):
    """Join the shard folders into OUTPUT with putgd-ui-catalog --merge; returns its exit status."""
    return subprocess.run([str(binary), '--merge', str(output)] + [str(s) for s in shards],
                          stdout=log, stderr=log).returncode


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--catalog', type=Path, required=True, help='the putgd-ui-catalog executable')
    parser.add_argument('--scheme', choices=SCHEMES, required=True)
    parser.add_argument('--output', type=Path, required=True, help='render directory (replaced)')
    parser.add_argument('--text-scale', type=float, help='PUTGD_TEXT_SCALE for the render')
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--parts', help='render one shard: these comma-separated catalog parts')
    mode.add_argument('--merge', type=Path, nargs='+', metavar='SHARD',
                      help='join these shard folders into OUTPUT instead of rendering')
    mode.add_argument('--sharded', action='store_true',
                      help='render all default shards in parallel and merge them into OUTPUT')
    args = parser.parse_args(argv)
    if args.sharded:
        script = Path(__file__).resolve()
        with tempfile.TemporaryDirectory(prefix='pgcat-shards-') as shards_root:
            shard_dirs = [Path(shards_root) / str(i) for i in range(1, len(SHARDS) + 1)]
            procs = []
            for parts, shard_dir in zip(SHARDS, shard_dirs):
                cmd = [sys.executable, str(script), '--catalog', str(args.catalog),
                       '--scheme', args.scheme, '--parts', parts, '--output', str(shard_dir)]
                if args.text_scale is not None:
                    cmd += ['--text-scale', str(args.text_scale)]
                procs.append((parts, subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)))
            failed = 0
            for parts, proc in procs:
                out, _ = proc.communicate()
                if out:
                    sys.stdout.write(out)
                if proc.returncode != 0:
                    print('ui catalog shard %s failed (exit %d)' % (parts, proc.returncode), file=sys.stderr)
                    failed = failed or proc.returncode
            if failed:
                return failed
            merge_argv = ['--catalog', str(args.catalog), '--scheme', args.scheme,
                          '--output', str(args.output), '--merge', *[str(d) for d in shard_dirs]]
            if args.text_scale is not None:
                merge_argv += ['--text-scale', str(args.text_scale)]
            return main(merge_argv)
    output = args.output.resolve()
    prepare_output(output)
    report = {'scheme': args.scheme, 'textScale': args.text_scale,
              'clock': CLOCK + ' UTC'}
    # Mark the folder as this check's before it fills, so a run that is cut off
    # (a timeout) leaves a folder its retry may replace.
    (output / REPORT).write_text(json.dumps(dict(report, ok=False, problem='did not finish'), indent=2) + '\n')

    def finish(ok, problem=''):
        report.update({'ok': ok, 'problem': problem})
        (output / REPORT).write_text(json.dumps(report, indent=2) + '\n')
        if problem:
            print('ui catalog (%s): %s' % (args.scheme, problem), file=sys.stderr)
        return 0 if ok else 1

    if args.merge:
        shards = [shard.resolve() for shard in args.merge]
        report['shards'] = []
        for shard in shards:
            try:
                check = json.loads((shard / REPORT).read_text())
            except (OSError, ValueError):
                return finish(False, 'shard %s has no readable %s; it did not run' % (shard, REPORT))
            report['shards'].append({'parts': check.get('parts'), 'renderSeconds': check.get('renderSeconds')})
            if check.get('scheme') != args.scheme or check.get('textScale') != args.text_scale:
                return finish(False, 'shard %s is a %s render at text scale %s, not this one' % (
                    shard, check.get('scheme'), check.get('textScale')))
            if not check.get('ok'):
                return finish(False, 'shard %s failed: %s' % (','.join(check.get('parts') or []), check.get('problem')))
        status = merge(args.catalog, output, shards)
        if status != 0:
            return finish(False, 'putgd-ui-catalog --merge failed (exit %d)' % status)
        problem = render_problem(output)
        if problem:
            return finish(False, problem)
        report['qtVersion'] = json.loads((output / 'manifest.json').read_text()).get('qtVersion')
        return finish(True)

    parts = args.parts.split(',') if args.parts else None
    if parts:
        report['parts'] = parts
    status, seconds = render(args.catalog, args.scheme, output, args.text_scale, parts=parts)
    report['renderSeconds'] = round(seconds, 1)
    print('ui catalog (%s%s%s): rendered in %.1f s' % (args.scheme, ', text x%s' % args.text_scale
                                                        if args.text_scale else '',
                                                        ', ' + args.parts if args.parts else '', seconds))
    if status != 0:
        return finish(False, 'putgd-ui-catalog failed its own checks (exit %d)' % status)
    problem = shard_problem(output, parts) if parts else render_problem(output)
    if problem:
        return finish(False, problem)
    report['qtVersion'] = json.loads((output / 'manifest.json').read_text()).get('qtVersion')
    return finish(True)


if __name__ == '__main__':
    sys.exit(main())
