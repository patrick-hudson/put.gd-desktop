"""Make a disposable Hyprland guest deny or allow put.gd's screen capture: hyprland_permission.py RUN deny|allow|off

Hyprland reads its permission rules only when it starts, so the guest is reset. A rule block that this
script marked is replaced or, with `off`, removed; the rest of the configuration is left as it was.
"""
import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import guest_reboot
import lab

# The installed package, and an AppImage, which runs from a new folder at every start.
BINARIES = tuple(prefix + name for prefix in (r'/usr/bin/', r'/tmp/\.mount_[^/]+/usr/bin/') for name in ('putgd', 'putgd-record'))
BEGIN, END = '-- putgd-lab-permission: ', '-- end putgd-lab-permission'


def block(mode):
    if mode == 'off':
        return ''
    rules = ''.join('hl.permission({ binary = [[%s]], type = "screencopy", mode = "%s" })\n' % (binary, mode) for binary in BINARIES)
    # grim takes the checks' own look at the screen.
    rules += 'hl.permission({ binary = [[/usr/bin/grim]], type = "screencopy", mode = "allow" })\n'
    return BEGIN + mode + '\nhl.config({ ecosystem = { enforce_permissions = true } })\n' + rules + END + '\n'


def edited(text, mode):
    """TEXT, a hyprland.lua, with this script's block replaced by the one for MODE."""
    if BEGIN in text:
        head, _, rest = text.partition(BEGIN)
        _, found, tail = rest.partition(END + '\n')
        if not found:
            raise lab.LabError('the permission block in hyprland.lua has no end')
        text = head + tail
    if mode != 'off' and text and not text.endswith('\n'):
        text += '\n'
    return text + block(mode)


def load(run, mode):
    """Write the rule for MODE into the guest of this run and restart it, so that Hyprland reads it."""
    lab.verify_owned_guest(run)
    path = '"$HOME/.config/hypr/hyprland.lua"'
    text = lab.ssh(run, 'cat ' + path, timeout=15)
    new = edited(text, mode)
    lab.ssh(run, "python3 - <<'LAB_EDIT'\nfrom pathlib import Path\np=Path.home()/'.config/hypr/hyprland.lua'\n"
            't=p.with_name("hyprland.lua.lab-new")\nt.write_text(' + repr(new) + ')\nt.replace(p)\nLAB_EDIT\nsync\n', timeout=15)
    return dict(guest_reboot.reboot(run), permission=mode)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    parser.add_argument('mode', choices=('deny', 'allow', 'off'))
    args = parser.parse_args()
    print(json.dumps(load(args.run.absolute(), args.mode)))


if __name__ == '__main__':
    main()
