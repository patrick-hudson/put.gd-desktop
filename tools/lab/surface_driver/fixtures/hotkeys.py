"""Which of put.gd's hotkeys the desktop itself holds for it, asked past put.gd's own status."""
from __future__ import annotations

import json
import shlex

from tools.lab.surface_driver.api import RecipeBlocked

# Another X11 client tries each key as put.gd does; the server refuses one somebody holds. Leaving gives them all back.
X11 = '''import ctypes, ctypes.util, sys
x = ctypes.CDLL(ctypes.util.find_library('X11'))
x.XOpenDisplay.restype = ctypes.c_void_p; x.XOpenDisplay.argtypes = [ctypes.c_char_p]
x.XDefaultRootWindow.restype = ctypes.c_ulong; x.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
x.XStringToKeysym.restype = ctypes.c_ulong; x.XStringToKeysym.argtypes = [ctypes.c_char_p]
x.XKeysymToKeycode.restype = ctypes.c_ubyte; x.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
x.XGrabKey.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_uint, ctypes.c_ulong, ctypes.c_int, ctypes.c_int, ctypes.c_int]
x.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
refused = []
handler = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)(lambda *_: refused.append(True) or 0)
x.XSetErrorHandler(handler)
d = x.XOpenDisplay(None); assert d
for key in sys.argv[1:]:
    code = x.XKeysymToKeycode(d, x.XStringToKeysym(key.encode())); assert code
    refused.clear(); x.XGrabKey(d, code, 5, x.XDefaultRootWindow(d), 0, 1, 1); x.XSync(d, 0)
    if refused: print(key)
'''
# labwc runs what its rc.xml binds, so a put.gd key is held while the file has it.
LABWC = '''import os, sys, xml.etree.ElementTree as tree
def text(path):
    try: return open(path, 'rb').read().decode('utf-8', 'replace').split('\\0')
    except OSError: return []
found = [p for p in os.listdir('/proc') if p.isdigit() and os.path.basename((text('/proc/%s/cmdline' % p) or [''])[0]) == 'labwc'
         and os.stat('/proc/' + p).st_uid == os.getuid()]
assert len(found) == 1, 'one labwc'
args = text('/proc/%s/cmdline' % found[0]); env = dict(e.split('=', 1) for e in text('/proc/%s/environ' % found[0]) if '=' in e)
home = [args[i + 1] for i, a in enumerate(args[:-1]) if a in ('-C', '--config-dir')]
home = home[0] if home else os.path.join(env.get('XDG_CONFIG_HOME') or os.path.expanduser('~/.config'), 'budgie-desktop/labwc')
for bind in tree.parse(os.path.join(home, 'rc.xml')).iter():
    if bind.tag.split('}')[-1] == 'keybind' and bind.get('key') not in (None, '', 'undefined'):
        for action in bind.iter():
            said = action.get('command') or ''
            if 'org.putgd.App.Budgie.Trigger string:' in said: print(said.rsplit(':', 1)[1])
'''


def held(ctx, chords):
    """The actions of CHORDS ({action: 'Ctrl+Shift+N'}) whose key the desktop gives to put.gd now."""
    from tools.lab.surface_driver.recipes.tray import _profile
    keys = {chord.rsplit('+', 1)[1]: action for action, chord in chords.items()}
    if any(chord != 'Ctrl+Shift+' + key or not key.isdigit() for chord, key in zip(chords.values(), keys)):
        raise ValueError('only Ctrl+Shift+digit hotkeys are asked for')

    def said(script):
        reply = ctx.shell(script)
        if reply['returncode']:
            raise RecipeBlocked('the desktop did not say which hotkeys it holds: ' + str(reply.get('stderr', ''))[-200:].strip(), issue=670)
        return reply['stdout']

    channel = _profile(ctx).get('shortcut_channel')
    if channel == 'hyprland-global-shortcuts':
        binds = json.loads(said('hyprctl -i 0 -j binds'))
        return {keys[b['key']] for b in binds if b['description'].startswith('put.gd: ') and b['modmask'] == 5 and b['key'] in keys}
    if channel == 'x11':
        return {keys[key] for key in said('python3 -c ' + shlex.join([X11, *keys])).split()}
    if channel == 'labwc-bridge':
        return {action for action in said('python3 -c ' + shlex.quote(LABWC)).split() if action in chords}
    if channel == 'kglobalaccel':       # it answers for the whole program: no key at all, or some
        answer = said('busctl --user call org.kde.kglobalaccel /component/putgd org.kde.kglobalaccel.Component isActive').strip()
        if answer not in ('b true', 'b false'):
            raise RecipeBlocked('KDE did not say whether it holds a hotkey: ' + answer[:80], issue=670)
        return set(chords) if answer == 'b true' else set()
    if channel == 'gnome-extension':    # another extension tries to take each key and gives it back
        accelerators = json.dumps(['<Control><Shift>' + key for key in keys])
        out = said('busctl --user --json=short call org.gnome.Shell /org/putgd/LabWitness org.putgd.LabWitness Taken s ' + shlex.quote(accelerators))
        return {keys[a.rsplit('>', 1)[1]] for a in json.loads(json.loads(out)['data'][0])}
    raise RecipeBlocked('no way to ask this desktop which hotkeys it holds', issue=670)
