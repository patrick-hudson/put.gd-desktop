#!/usr/bin/env python3
"""Convert archived two-monitor, Hyprland, keyring and shortener receipts to map results.

  results 'NAME NAME' --recipes monitors --tag v26.1221.9027 --build COMMIT --output FILE.json [--issue monitors.menus=1234]

Each name identifies a run under ROOT/out. Keep the latest green and red
results and every failure from normal runs. Only the saved receipts and
their sidecars can supply evidence and code identities.
"""
import argparse
import json
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import lab  # noqa: E402
from tools.lab.map_suite import api, results  # noqa: E402
from tools.lab.surface_map import automated  # noqa: E402


def say(text):
    print(time.strftime('%H:%M:%SZ', time.gmtime()), text, flush=True)


def collect(args, runs):
    modules = set(args.recipes.split())
    # A newer harness may describe a different check under the same name.
    known = {name: (actions, keys) for name, actions, keys in automated.guest_declarations()}
    if modules - {name.partition('.')[0] for name in known}:
        raise ValueError('Unknown archived recipe module')
    # First paragraphs of the recipe descriptions from the last desktop driver.
    descriptions = json.loads(Path(__file__).with_name('multi_output_passes.json').read_bytes())
    issues, folders = dict(pair.split('=') for pair in args.issue), []
    for out in runs:
        guest, found = json.loads((out / 'guest.json').read_text()), {}
        for receipt in sorted(out.glob('*/receipt.json')):
            row = next(iter(json.loads(receipt.read_text())['interactions']), {})
            name, red = row.get('recipe', ''), next((kind for kind in ('-red', '-older') if receipt.parent.name.endswith(kind)), '')
            if name.partition('.')[0] not in modules or name not in known:
                continue
            result, reason = results.verdict(receipt.parent, name, args.build)
            if result == api.PASSED:
                reason = descriptions.get(name, reason)
            # Every failure stays: a check that failed once and then passed has done both.
            place = name, red, row['at'] if result == api.FAILED and not red else None
            kept = found.get(place)
            # A run that saw something real is not replaced by one that couldn't.
            if kept and (result == api.COULDNT_RUN) != (kept['result'] == api.COULDNT_RUN):
                if result == api.COULDNT_RUN:
                    continue
            elif kept and kept['at'] > row['at']:
                continue
            actions, keys = known[name]
            found[place] = dict(recipe=name, interactions=actions, checks=keys, result=result,
                                reason=reason, at=row['at'], evidence='../' + receipt.parent.name)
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
    file = commands.add_parser('results')
    file.add_argument('names')
    file.add_argument('--recipes', required=True, help="the recipe modules, as in 'monitors keyring'")
    file.add_argument('--issue', action='append', default=[], help='RECIPE=NUMBER of the app issue that a failure is')
    file.add_argument('--output', type=Path, required=True)
    for name in ('tag', 'build'):
        file.add_argument('--' + name, required=True)
    args = parser.parse_args()
    return collect(args, [args.root.absolute() / 'out' / name for name in args.names.split()])


if __name__ == '__main__':
    sys.exit(main())
