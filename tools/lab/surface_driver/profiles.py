"""Desktop policy, with deterministic recursive lane-fragment overrides."""
import copy
import json
from pathlib import Path

HERE = Path(__file__).resolve().parent
# Plasma on Wayland draws put.gd's own windows alike everywhere, and so does GNOME: these selectors for them serve the others too.
OWN_WINDOWS_AS = {'aurora-kde-wayland': 'kubuntu-kde-wayland', 'debian-kde-wayland': 'kubuntu-kde-wayland',
                  'fedora-gnome-wayland': 'ubuntu-gnome-wayland'}
OWN_WINDOWS = ('editor.json', 'history.json', 'settings.json')
# Hyprland's own profile has the other windows. Settings, History and their dialogs are found there by the same names as on Plasma.
SETTINGS_AS = {'omarchy-hyprland-wayland': 'kubuntu-kde-wayland'}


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
    if desktop in OWN_WINDOWS_AS:
        for name in OWN_WINDOWS:
            shared = directory / (OWN_WINDOWS_AS[desktop] + '.d') / name
            if shared.exists():
                fragments.setdefault(name, shared)
    for name in sorted(fragments):
        value = merge(value, json.loads(fragments[name].read_text()))
    for name in ('settings.json', 'history.json') if desktop in SETTINGS_AS else ():
        shared = directory / (SETTINGS_AS[desktop] + '.d') / name
        if shared.exists():
            theirs = json.loads(shared.read_text())
            for key in ('mcp_python', 'mcp_helper'):    # where Kubuntu's guest has them
                theirs.pop(key, None)
            value = merge(theirs, value)
    if value.get('desktop') != desktop:
        raise ValueError('profile desktop does not match requested desktop')
    tolerance = value.get('catalog_tolerance')
    if isinstance(tolerance, bool) or not isinstance(tolerance, (int, float)) or not 0 <= tolerance < 1:
        raise ValueError('catalog_tolerance must be a normalized image distance in [0, 1)')
    return value
