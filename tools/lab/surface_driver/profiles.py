"""Desktop policy, with deterministic recursive lane-fragment overrides."""
import copy
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
# Plasma on Wayland draws put.gd's own windows alike everywhere: Kubuntu's selectors for them serve the others too.
PLASMA_WAYLAND = ('aurora-kde-wayland', 'debian-kde-wayland')
PLASMA_FRAGMENTS = ('editor.json', 'history.json', 'settings.json')


def merge(base, fragment):
    result = copy.deepcopy(base)
    for key, value in fragment.items():
        result[key] = merge(result[key], value) if isinstance(value, dict) and isinstance(result.get(key), dict) else copy.deepcopy(value)
    return result


def load_profile(desktop, directory=None):
    directory = Path(directory or HERE / 'profiles')
    if Path(desktop).name != desktop:
        raise ValueError('desktop must be an id, not a path')
    value = json.loads((directory / (desktop + '.json')).read_text())
    if desktop == 'nixos-hyprland-wayland':
        # Share the compositor witness and widget selectors. The bar,
        # notification service, browser and file manager belong to the guest.
        base = load_profile('omarchy-hyprland-wayland', directory)
        for key in ('notifications', 'file_manager', 'tray'):
            base.pop(key, None)
        value = merge(base, value)
    fragments = {path.name: path for path in (directory / (desktop + '.d')).glob('*.json')}
    if desktop in PLASMA_WAYLAND:
        for name in PLASMA_FRAGMENTS:
            shared = directory / 'kubuntu-kde-wayland.d' / name
            if shared.exists():
                fragments.setdefault(name, shared)
    for name in sorted(fragments):
        value = merge(value, json.loads(fragments[name].read_text()))
    if value.get('desktop') != desktop:
        raise ValueError('profile desktop does not match requested desktop')
    tolerance = value.get('catalog_tolerance')
    if isinstance(tolerance, bool) or not isinstance(tolerance, (int, float)) or not 0 <= tolerance < 1:
        raise ValueError('catalog_tolerance must be a normalized image distance in [0, 1)')
    return value
