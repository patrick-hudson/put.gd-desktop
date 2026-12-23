"""The keyboard layout of a Wayland desktop, changed where that desktop keeps it, in a disposable guest only.

Whether it was taken is asked of the compositor itself: the keyboard map it hands to every program. Without that, a desktop that
ignored the setting would look like a put.gd that reads the keys wrong.
"""
import json
import shlex
import time

from ..api import RecipeBlocked, RecipeFailed

KINDS = {'plasmashell': 'plasma', 'gnome-shell': 'gnome', 'budgie-daemon': 'gnome', 'mako': 'hyprland', 'quickshell': 'hyprland'}

SCRIPT = r'''
import base64, json, os, re, socket, struct, subprocess, sys, time
kind, what, given = sys.argv[1], sys.argv[2], json.loads(sys.argv[3])
display = os.environ.get('WAYLAND_DISPLAY', 'wayland-0')
# The desktop's own settings and not the ones of put.gd's private folders.
os.environ['XDG_CONFIG_HOME'] = os.path.expanduser('~/.config')
os.environ['XDG_RUNTIME_DIR'] = '/run/user/%d' % os.getuid()


def keys():
    """What the first layout of the compositor's keyboard map types with the keys Y and Z of a US keyboard."""
    link = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    link.settimeout(5)
    link.connect(display if display.startswith('/') else os.path.join(os.environ['XDG_RUNTIME_DIR'], display))
    say = lambda who, opcode, body: link.sendall(struct.pack('<II', who, (8 + len(body)) << 16 | opcode) + body)
    say(1, 1, struct.pack('<I', 2))                                         # wl_display.get_registry
    data, files, seat, keyboard = b'', [], False, False
    while True:
        part, fds, _, _ = socket.recv_fds(link, 65536, 8)
        if not part:
            sys.exit('the compositor closed the connection')
        data, files = data + part, files + list(fds)
        while len(data) >= 8:
            who, word = struct.unpack_from('<II', data)
            if len(data) < word >> 16:
                break
            body, data, opcode = data[8:word >> 16], data[word >> 16:], word & 0xffff
            if (who, opcode) == (1, 0):
                sys.exit('the compositor refused the question')
            elif (who, opcode) == (2, 0):
                name, length = struct.unpack_from('<II', body)
                if body[8:7 + length] == b'wl_seat' and not seat:
                    seat = True
                    say(2, 0, struct.pack('<II', name, 8) + b'wl_seat\0' + struct.pack('<II', 1, 3))
            elif (who, opcode) == (3, 0) and struct.unpack('<I', body)[0] & 2 and not keyboard:
                keyboard = True
                say(3, 1, struct.pack('<I', 4))                             # wl_seat.get_keyboard
            elif (who, opcode) == (4, 0):
                text = os.pread(files[0], struct.unpack('<II', body)[1], 0).decode('utf-8', 'replace')
                link.close()
                return {place: first(text, place) for place in ('AD06', 'AB01')}


def first(text, place):
    found = re.search(r'\bkey\s*<%s>\s*\{(.*?)\};' % place, text, re.S)
    symbols = found and re.search(r'(?<!\w)\[\s*(\w+)', found[1])           # not the [Group1] of a "type[Group1]="
    if not symbols:
        return None
    # libxkbcommon 1.13 writes 0x7a where older ones write z (Ubuntu 26.04 and Fedora 45, 2026-12-23).
    number = int(symbols[1], 16) if re.fullmatch('0x[0-9a-fA-F]+', symbols[1]) else 0
    return chr(number) if 0x20 < number < 0x7f else symbols[1]


def read():
    """For the report of a change that didn't work."""
    setting = told()
    if kind == 'plasma':
        setting = re.findall('(?m)^(?:LayoutList|VariantList|Use)=.*', base64.b64decode(setting or '').decode('utf-8', 'replace'))
    return 'its setting says %s, and the keys Y and Z type %s' % (json.dumps(setting), json.dumps(list(keys().values())))


if kind == 'plasma':
    file = os.path.expanduser('~/.config/kxkbrc')

    def told():
        try:
            return base64.b64encode(open(file, 'rb').read()).decode()
        except FileNotFoundError:
            return None

    KEYS = ('LayoutList', 'VariantList', 'Use')

    def again():
        # What Plasma's Settings send after a change. KWin hears the first up to 6.4 (Debian 13) and only the second, KConfig's own, from 6.5 on.
        names = '[' + ', '.join('[byte ' + ', '.join(map(str, name.encode())) + ']' for name in KEYS) + ']'
        for path, signal, more in (('/Layouts', 'org.kde.keyboard.reloadConfig', ()),
                                   ('/kxkbrc', 'org.kde.kconfig.notify.ConfigChanged', ('{"Layout": ' + names + '}',))):
            subprocess.run(['gdbus', 'emit', '--session', '--object-path', path, '--signal', signal, *more], check=True, timeout=10)

    def tell(before):
        if before is None:
            os.path.exists(file) and os.unlink(file)
        else:
            with open(file, 'wb') as out:
                out.write(base64.b64decode(before))
        again()

    def change(layout):
        for key, value in zip(KEYS, (layout, '', 'true')):
            subprocess.run(['kwriteconfig6', '--file', 'kxkbrc', '--group', 'Layout', '--key', key, value], check=True, timeout=10)
        again()
elif kind == 'gnome':
    from gi.repository import Gio, GLib
    store = Gio.Settings.new('org.gnome.desktop.input-sources')
    # The second one GNOME writes itself when the first one changes.
    NAMES = [name for name in ('sources', 'mru-sources') if name in store.list_keys()]

    def told():
        values = {name: store.get_user_value(name) for name in NAMES}
        return {name: None if value is None else value.print_(True) for name, value in values.items()}

    def tell(before):
        for name in NAMES:
            if before[name] is None:
                store.reset(name)
            else:
                store.set_value(name, GLib.Variant.parse(None, before[name]))
        Gio.Settings.sync()

    def change(layout):
        store.set_value('sources', GLib.Variant('a(ss)', [('xkb', layout)]))
        Gio.Settings.sync()
elif kind == 'hyprland':
    def ask(*words):
        return subprocess.run(['hyprctl', '-i', '0', *words], capture_output=True, text=True, check=True, timeout=10).stdout.strip()

    def told():
        return {name: json.loads(ask('-j', 'getoption', 'input:' + name))['str'] for name in ('kb_layout', 'kb_variant')}

    def tell(before):
        # The running Hyprland only, never its files.
        values = ', '.join(name + ' = ' + json.dumps(value) for name, value in before.items())
        if ask('eval', 'hl.config({ input = { ' + values + ' } })') != 'ok':
            for name in ('kb_variant', 'kb_layout'):
                if ask('keyword', 'input:' + name, before[name]) != 'ok':
                    sys.exit('Hyprland did not take ' + name)

    def change(layout):
        tell({'kb_layout': layout, 'kb_variant': ''})
else:
    sys.exit('unknown desktop')

if what == 'now':
    print(json.dumps({'told': told(), 'keys': keys()}))
elif what == 'change':
    change(given['layout'])
    for _ in range(20):
        time.sleep(.5)
        if keys() == given['keys']:
            break
    else:
        sys.exit('the compositor still has another keyboard map: ' + read())
elif what == 'back':
    right = 0
    for _ in range(24):
        if told() != given['told']:
            tell(given['told'])
        time.sleep(.5)
        # Twice: GNOME writes a setting of its own a moment later.
        right = right + 1 if told() == given['told'] and keys() == given['keys'] else 0
        if right == 2:
            break
    else:
        sys.exit('the desktop did not get its own keyboard layout back: ' + read())
'''

# What the keys Y and Z of a US keyboard type.
TYPES = {'us': {'AD06': 'y', 'AB01': 'z'}, 'de': {'AD06': 'z', 'AB01': 'y'}}


def wayland(scope, layout):
    """Returns (what it was, restore)."""
    ctx = scope.ctx
    kind = KINDS.get(ctx.profile.get('notification_server'))
    if not kind:
        raise RecipeBlocked('this driver knows no keyboard setting of this desktop', issue=670)
    if layout not in TYPES:
        raise ValueError('synthetic layout must be us or de')

    def run(what, given=None, **more):
        return ctx.shell(shlex.join(['python3', '-', kind, what, json.dumps(given)]) + " <<'SD_KEYBOARD_PY'\n" + SCRIPT + "\nSD_KEYBOARD_PY\n", **more)

    def why(reply):
        # Its last words are the script's own; a warning of the desktop's libraries stands before them.
        return ': ' + (' | '.join((reply.get('stderr') or '').split('\n')).strip(' |')[-600:] or 'it said nothing')
    reply = run('now')
    if reply['returncode']:
        raise RecipeBlocked('the keyboard layout of this desktop could not be read' + why(reply), issue=670)
    before = json.loads(reply['stdout'])
    if before['keys'] == TYPES[layout]:
        raise RecipeBlocked('the desktop already has the keyboard layout ' + layout, issue=670)

    def restore():
        reply = run('back', before, cleanup=True)
        if reply['returncode']:
            raise RecipeFailed('native keyboard layout did not restore exactly' + why(reply))
        time.sleep(2)
    scope.defer('native Wayland keyboard layout', restore, priority=800, guest_only=True)
    reply = run('change', {'layout': layout, 'keys': TYPES[layout]})
    if reply['returncode']:
        raise RecipeBlocked('the desktop did not take the keyboard layout ' + layout + why(reply), issue=670)
    ctx.note('the compositor hands out the keyboard layout ' + layout)
    time.sleep(2)       # put.gd hears of it in the same moment as this did, and then sets its hotkeys again
    return before, restore
