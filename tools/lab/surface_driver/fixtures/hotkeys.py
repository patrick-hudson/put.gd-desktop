"""Which of put.gd's hotkeys the desktop itself holds for it, asked past put.gd's own status, and another program that has one first."""
from __future__ import annotations

import ast
import functools
import json
import shlex
import time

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
RC = '''import os, sys, xml.etree.ElementTree as tree
def text(path):
    try: return open(path, 'rb').read().decode('utf-8', 'replace').split('\\0')
    except OSError: return []
found = [p for p in os.listdir('/proc') if p.isdigit() and os.path.basename((text('/proc/%s/cmdline' % p) or [''])[0]) == 'labwc'
         and os.stat('/proc/' + p).st_uid == os.getuid()]
assert len(found) == 1, 'one labwc'
args = text('/proc/%s/cmdline' % found[0]); env = dict(e.split('=', 1) for e in text('/proc/%s/environ' % found[0]) if '=' in e)
home = [args[i + 1] for i, a in enumerate(args[:-1]) if a in ('-C', '--config-dir')]
home = home[0] if home else os.path.join(env.get('XDG_CONFIG_HOME') or os.path.expanduser('~/.config'), 'budgie-desktop/labwc')
binds = [bind for bind in tree.parse(os.path.join(home, 'rc.xml')).iter()
         if bind.tag.split('}')[-1] == 'keybind' and bind.get('key') not in (None, '', 'undefined')]
'''
LABWC = RC + '''for bind in binds:
    for action in bind.iter():
        said = action.get('command') or ''
        if 'org.putgd.App.Budgie.Trigger string:' in said: print(said.rsplit(':', 1)[1])
'''
# Budgie's bridge writes the name of the shortcut it comes from beside each.
BRIDGE = RC + '''for bind in binds: print(bind.get('bridge') or '')
'''


TAKEN = 'Ctrl+Shift+F12'      # the one another program takes


def _channel(ctx):
    from tools.lab.surface_driver.recipes.tray import _profile
    return _profile(ctx).get('shortcut_channel')


def _said(ctx, script):
    reply = ctx.shell(script)
    if reply['returncode']:
        raise RecipeBlocked('the desktop did not say which hotkeys it holds: ' + str(reply.get('stderr', ''))[-200:].strip(), issue=670)
    return reply['stdout']


def held(ctx, chords):
    """The actions of CHORDS ({action: 'Ctrl+Shift+N'}) whose key the desktop gives to put.gd now."""
    keys = {chord.rsplit('+', 1)[1]: action for action, chord in chords.items()}
    if any(chord != 'Ctrl+Shift+' + key or not key.isdigit() for chord, key in zip(chords.values(), keys)):
        raise ValueError('only Ctrl+Shift+digit hotkeys are asked for')

    said = functools.partial(_said, ctx)
    channel = _channel(ctx)
    if channel == 'hyprland-global-shortcuts':
        binds = json.loads(said('hyprctl -i 0 -j binds'))
        return {keys[b['key']] for b in binds if b['description'].startswith('put.gd: ') and b['modmask'] == 5 and b['key'] in keys}
    if channel == 'x11':
        return {keys[key] for key in said('python3 -c ' + shlex.join([X11, *keys])).split()}
    if channel == 'labwc-bridge':
        return on_labwc(ctx) & set(chords)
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


def on_budgie(ctx):
    return _channel(ctx) == 'labwc-bridge'


def on_labwc(ctx):
    """The actions of put.gd that have a hotkey, whichever, in the file that labwc reads."""
    return set(_said(ctx, 'python3 -c ' + shlex.quote(LABWC)).split())


def another_program(ctx):
    """(take, give_back) of TAKEN for a program that isn't put.gd, in the desktop's own hotkeys. None where nothing here knows how."""
    return {'kglobalaccel': _plasma, 'gnome-extension': _gnome, 'hyprland-global-shortcuts': _hyprland,
            'labwc-bridge': _budgie}.get(_channel(ctx), lambda ctx: None)(ctx)


def _plasma(ctx):
    call = 'busctl --user call org.kde.kglobalaccel /kglobalaccel org.kde.KGlobalAccel '
    name = " 4 putgd-lab hold 'Another program' 'Hold a hotkey' "
    code = str(0x04000000 | 0x02000000 | 0x0100003b)    # Qt's Ctrl, Shift and F12

    def keys(wanted):     # KDE answers with the keys it gave; 6 is put.gd's own flags: set it now, whatever its file says
        return _said(ctx, call + "setShortcutKeys 'asa(ai)u'" + name + wanted + ' 6').split()

    def take():
        _said(ctx, call + 'doRegister as' + name)
        if code not in keys('1 4 ' + code + ' 0 0 0'):
            raise RecipeBlocked('KDE did not give ' + TAKEN + ' to another program')

    def give_back():
        if code in keys('0'):
            raise RecipeBlocked('KDE did not take ' + TAKEN + ' back from the other program')
        _said(ctx, call + 'unregister ss putgd-lab hold')
    return take, give_back


def _gnome(ctx, desktop='gnome', name='putgd-lab', settle=lambda there: time.sleep(2)):
    """A shortcut of the person's own, as in GNOME's settings under Keyboard. GNOME answers nobody when it has taken the key or let go
    of it, so it gets two seconds. SETTLE knows better on another desktop: it is told whether the shortcut is to be there."""
    from tools.lab.surface_driver.recipes.shell_window import NATIVE
    schema = 'org.' + desktop + '.settings-daemon.plugins.media-keys'
    path = '/org/' + desktop + '/settings-daemon/plugins/media-keys/custom-keybindings/' + name + '/'
    entry = schema + '.custom-keybinding:' + path

    def listed(*more):
        # Read each time: on Budgie put.gd's own hotkeys are in this list, and they come and go.
        now = _said(ctx, NATIVE + 'get ' + schema + ' custom-keybindings').strip()
        paths = [one for one in ast.literal_eval(now.removeprefix('@as ')) if one != path] + [*more]
        _said(ctx, NATIVE + 'set ' + schema + ' custom-keybindings ' + shlex.quote(repr(paths) if paths else '@as []'))
        settle(bool(more))

    def take():
        for key, value in (('name', 'Another program'), ('command', 'true'), ('binding', '<Control><Shift>F12')):
            _said(ctx, NATIVE + 'set ' + entry + ' ' + key + ' ' + shlex.quote(repr(value)))
        listed(path)

    def give_back():
        try:
            listed()
        finally:        # its keys go too when the desktop never lets go
            _said(ctx, NATIVE + 'reset-recursively ' + entry)
    return take, give_back


def _budgie(ctx):
    """The same in Budgie's Control Center. Its bridge to labwc takes an old entry out of rc.xml only if its name has
    "custom" in it, and what begins with "customputgd" is put.gd's own. A slow machine takes its time to rewrite that file."""
    name = 'custom-putgd-lab'

    def settle(there):
        for _ in range(50):
            if (name in _said(ctx, 'python3 -c ' + shlex.quote(BRIDGE)).split()) == there:
                return
            time.sleep(.3)
        raise RecipeBlocked('Budgie did not ' + ('give ' + TAKEN + ' to another program' if there else 'take ' + TAKEN + ' back from the other program'))
    return _gnome(ctx, 'buddiesofbudgie', name, settle)


def _hyprland(ctx):
    def tell(lua):
        answer = _said(ctx, 'hyprctl -i 0 eval ' + shlex.quote(lua)).strip()
        if answer != 'ok':
            raise RecipeBlocked('Hyprland did not take ' + lua + ': ' + answer[:80])
    return (lambda: tell('hl.bind("CTRL + SHIFT + F12", hl.dsp.exec_cmd("true"), { description = "Another program" })'),
            lambda: tell('hl.unbind("CTRL + SHIFT + F12")'))
