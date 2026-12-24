"""Chooser launch environments are applied before the helper family starts."""
import json
import shlex

from ..api import RecipeBlocked
from .base import Fixture, kind_of_error


def backend(scope, name):
    profile=scope.ctx.fixture('app-profile')
    env=scope.ctx.profile.get('dialogs',{}).get('backends',{}).get(name,{}).get('environment',{})
    env=dict(env)
    if any(k in env for k in ('DBUS_SESSION_BUS_ADDRESS','DISPLAY','WAYLAND_DISPLAY','XDG_RUNTIME_DIR')):
        raise RecipeBlocked('chooser fixture must preserve the native session buses and display',issue=671)
    # Exercise Escape on the chooser itself. A fresh diagnostics preview names
    # out/diagnostics before it exists; Nautilus shows a missing-folder alert
    # whose first Escape only dismisses the alert, without a portal Response.
    # Prepare this synthetic start folder inside the fixture's cleanup boundary.
    scope.python('from pathlib import Path\nPath('+repr(profile.output_dir+'/diagnostics')+
                 ').mkdir(mode=0o700,exist_ok=True)')
    env['PUTGD_FILE_DIALOG']='fallback' if name=='fallback' else ''
    scope.restart(env)
    def observe(dialog='outputFolder',field=None):
        if dialog not in ('editImage','historySaveAs','outputFolder','diagnosticsFolder'):
            raise ValueError('unknown production chooser')
        params={'dialog':dialog,'action':'inspect'}
        if field is not None:
            if dialog!='outputFolder' or field not in ('root','images','videos','text','other'):
                raise ValueError('unknown output folder field')
            params['field']=field
        return scope.ctx.call('ui.fileDialog',params)
    from .resident import identity
    value=Fixture(backend=name,environment=env,resident=lambda:identity(scope),observe=observe)
    # Availability of the real session portal is observational, never a fake.
    if name=='portal':
        result=scope.ctx.shell("gdbus call --session --dest org.freedesktop.portal.Desktop --object-path /org/freedesktop/portal/desktop --method org.freedesktop.DBus.Properties.Get org.freedesktop.portal.FileChooser version")
        if result['returncode']:
            return Fixture(value,available=False,reason='native session FileChooser portal unavailable')
    return Fixture(value,available=True,reason='')


ANSWERS = """import sys
from gi.repository import Gio, GLib
METHOD = '<method name="%s"><arg type="o" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="u" direction="out"/><arg type="a{sv}" direction="out"/></method>'
FACE = 'org.freedesktop.impl.portal.FileChooser'
node = Gio.DBusNodeInfo.new_for_xml('<node><interface name="%s">%s</interface></node>' % (FACE, ''.join(METHOD % name for name in ('OpenFile', 'SaveFile', 'SaveFiles'))))
def answer(connection, sender, path, face, method, given, call):
    chosen = open(sys.argv[1]).read().strip()
    print(method, chosen, flush=True)
    call.return_value(GLib.Variant('(ua{sv})', (0, {'uris': GLib.Variant('as', [chosen])})))
def ready(connection, name):
    connection.register_object('/org/freedesktop/portal/desktop', node.interfaces[0], answer, None, None)
Gio.bus_own_name(Gio.BusType.SESSION, 'org.freedesktop.impl.portal.desktop.putgdlab', Gio.BusNameOwnerFlags.NONE, ready, None, lambda *lost: sys.exit(1))
GLib.MainLoop().run()
"""
# The desktop's own list of portals with one change: file dialogs come from the program above.
PORTALS = """import configparser, os
from pathlib import Path
out = Path(OUT)
out.mkdir(mode=0o700)
data = (os.environ.get('XDG_DATA_DIRS') or '/usr/local/share:/usr/share').split(':') + ['/usr/share', '/run/current-system/sw/share']
for one in dict.fromkeys(data):
    for file in sorted(Path(one, 'xdg-desktop-portal/portals').glob('*.portal')):
        if not (out / file.name).exists():
            (out / file.name).write_text(file.read_text())
(out / 'putgdlab.portal').write_text('[portal]\\nDBusName=org.freedesktop.impl.portal.desktop.putgdlab\\nInterfaces=org.freedesktop.impl.portal.FileChooser;\\nUseIn=putgdlab\\n')
desktops = [name.lower() for name in os.environ.get('XDG_CURRENT_DESKTOP', '').split(':') if name]
places = [Path.home() / '.config', *map(Path, (os.environ.get('XDG_CONFIG_DIRS') or '/etc/xdg').split(':')), Path('/etc'), *map(Path, data)]
own = next((file for place in places for name in [*(d + '-portals.conf' for d in desktops), 'portals.conf'] if (file := place / 'xdg-desktop-portal' / name).is_file()), None)
config = configparser.ConfigParser(interpolation=None, strict=False)
config.optionxform = str
if own:
    config.read(own)
if not config.has_section('preferred'):
    config['preferred'] = {'default': '*'}
config['preferred']['org.freedesktop.impl.portal.FileChooser'] = 'putgdlab'
with open(out / 'portals.conf', 'w') as file:
    config.write(file, space_around_delimiters=False)
"""


# Budgie's own start script runs the portal, not systemd. These two run in the guest. NOTE says how the desktop started it, and which
# process runs it now. It lies in the user's runtime folder, so the next check in this login knows our own portal by it.
OWN = """import json, os, re, select, signal, subprocess, sys, time, uuid
from pathlib import Path
RUNTIME = os.environ['PIPEWIRE_RUNTIME_DIR']
NOTE = Path(RUNTIME, 'putgd-lab-portal.json')
PROGRAM = re.search('^Exec=(\\\\S+)', Path('/usr/share/dbus-1/services/org.freedesktop.portal.Desktop.service').read_text(), re.M).group(1)
def run(*words):
    return subprocess.run(words, capture_output=True, text=True, timeout=10, stdin=subprocess.DEVNULL, env=dict(os.environ, XDG_RUNTIME_DIR=RUNTIME))
def owner():
    found = re.search('uint32 ([0-9]+)', run('gdbus', 'call', '--session', '--dest', 'org.freedesktop.DBus', '--object-path', '/org/freedesktop/DBus',
                                             '--method', 'org.freedesktop.DBus.GetConnectionUnixProcessID', 'org.freedesktop.portal.Desktop').stdout)
    return int(found.group(1)) if found else None
def started(pid):
    try:
        fields = Path('/proc/%d/stat' % pid).read_text().split(') ', 1)[1].split()
    except (FileNotFoundError, ProcessLookupError):
        return None
    return None if fields[0] == 'Z' else fields[19]
def is_it(pid):
    proc = Path('/proc/%d' % pid)
    try:
        return proc.stat().st_uid == os.getuid() and os.readlink(proc / 'exe') == PROGRAM
    except OSError:
        return False
def keep(kept, **changed):
    kept.update(changed)
    part = NOTE.with_suffix('.new')
    with open(os.open(part, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), 'w') as file:
        json.dump(kept, file)
    part.replace(NOTE)
def no(why):
    print(json.dumps({'no': why}))
    sys.exit()
"""
# Whether the desktop's own login runs the portal; if so, NOTE gets everything that starting it again needs. Changes nothing else.
FIND = OWN + """
def look(pid, start):
    kept = json.loads(NOTE.read_text()) if NOTE.exists() else {}
    if (kept.get('pid'), kept.get('start')) == (pid, start):
        return dict(kept, touched=bool(kept['stand_in']))       # an earlier check started this one again
    proc = Path('/proc/%d' % pid)
    session = re.search('/session-([^/]+)[.]scope$', (proc / 'cgroup').read_text().strip())
    if not session:
        no('the portal does not run in a login session')
    split = lambda name: [os.fsdecode(one) for one in (proc / name).read_bytes().split(bytes(1))[:-1]]
    return {'pid': pid, 'start': start, 'unit': None, 'stand_in': None, 'touched': False, 'session': session.group(1), 'program': PROGRAM,
            'argv': split('cmdline'), 'environment': dict(one.split('=', 1) for one in split('environ') if '=' in one), 'cwd': os.readlink(proc / 'cwd')}
pid = owner()
if not pid:
    no('nothing runs the portal')
start = started(pid)
if not is_it(pid):
    no('the portal is another program or belongs to another user')
try:
    found = look(pid, start)
except OSError:
    start = None
if start is None or started(pid) != start:
    no('the portal ended while it was looked at')
said = run('loginctl', 'show-session', found['session'], '-p', 'Type', '-p', 'Active', '-p', 'User').stdout.split()
if sorted(said) != ['Active=yes', 'Type=' + SESSION_TYPE, 'User=%d' % os.getuid()]:
    no('the portal belongs to another login than the one on the screen')
keep(found)
print('{}')
"""
# Stop exactly that process and start the same program with the same words, environment and folder. STAND_IN: the folder of the stand-in,
# or None on the way back. The user's systemd runs it, because what this script starts itself belongs to the SSH login and can end with it.
AGAIN = OWN + """
START = ("import json, os, sys; kept = json.load(open(sys.argv[1])); os.chdir(kept['cwd']); os.execve(kept['program'], kept['argv'], "
         "dict(kept['environment'], **({'XDG_DESKTOP_PORTAL_DIR': kept['stand_in']} if kept['stand_in'] else {})))")
kept = json.loads(NOTE.read_text())
def find_new():
    pid = int(run('systemctl', '--user', 'show', '-p', 'MainPID', '--value', kept['unit']).stdout.strip() or 0)
    if pid:
        keep(kept, pid=pid, start=started(pid))
if not STAND_IN and not kept['touched']:
    print('{}')         # it is still the one that was found
    sys.exit()
if STAND_IN:
    for what in ('request', 'session'):
        seen = run('gdbus', 'introspect', '--session', '--xml', '--dest', 'org.freedesktop.portal.Desktop', '--object-path', '/org/freedesktop/portal/desktop/' + what)
        if seen.returncode or '<node name=' in seen.stdout:
            no('a program is using the portal now' if not seen.returncode else 'the portal does not say whether a program uses it')
if kept['unit'] and not kept['pid']:
    find_new()          # this was cut short right after a start
try:
    held = os.pidfd_open(kept['pid']) if kept['pid'] else None
except ProcessLookupError:
    held = None
if held is not None and started(kept['pid']) == kept['start']:
    # One that we started ends in any case, also when it never took its name on the bus.
    if not kept['unit'] and not (is_it(kept['pid']) and owner() == kept['pid']):
        no('the process is not the portal of this session any more')
    keep(kept, touched=True)
    signal.pidfd_send_signal(held, signal.SIGTERM)
    if not select.select([held], [], [], 10)[0]:
        if not kept['unit']:
            no('the portal did not end when it was asked to')
        signal.pidfd_send_signal(held, signal.SIGKILL)
        select.select([held], [], [], 5)
if owner():
    no('something else runs the portal now')
keep(kept, unit='putgd-lab-portal-' + uuid.uuid4().hex[:8], pid=None, start=None, stand_in=STAND_IN, touched=True)
done = run('systemd-run', '--user', '--quiet', '--collect', '--service-type=exec', '--unit=' + kept['unit'], sys.executable, '-c', START, str(NOTE))
if done.returncode:
    no('systemd did not start the portal')
find_new()
for _ in range(100):
    if kept['pid'] and owner() == kept['pid'] and is_it(kept['pid']):
        print('{}')
        break
    time.sleep(.1)
else:
    no('the portal did not come back')
"""


def _own(ctx, code, **given):
    """Run FIND or AGAIN in the guest, also after the check's time is over. Returns why it was not done, or None."""
    for name, value in given.items():
        code=code.replace(name,repr(value))
    reply=ctx.shell("python3 - <<'PUTGD_PORTAL'\n"+code+'\nPUTGD_PORTAL\n',timeout=90,cleanup=True)
    try:
        return json.loads(reply['stdout']).get('no')
    except ValueError:
        return 'the step in the guest failed'+kind_of_error(reply.get('stderr') or '')


def failure(scope):
    """The desktop's portal, with a stand-in for its file dialog: it shows nothing and answers at once with the place that answers() was given.

    put.gd's own answer to a place it can't use is under test, and no desktop's dialog can be relied on to give it one.
    """
    ctx=scope.ctx
    if ctx.placement not in ('boat','guest') or (ctx.host=='boat' and not ctx.profile.get('guest')):
        raise RecipeBlocked('a stand-in file dialog needs a disposable guest',issue=671)
    scope.initialize()
    chosen,portals=scope.root+'/chosen',scope.root+'/portals'
    manager='XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" systemctl --user '   # the run's own folder has no way to the user's services
    needs=ctx.shell(manager+'show -p Requisite --value xdg-desktop-portal.service')['stdout'].split()
    target=ctx.shell(manager+'show -p ActiveState --value graphical-session.target')['stdout'].strip()
    own=False
    if 'graphical-session.target' in needs and target=='inactive':
        # Nothing in Fedora 45's packages of Budgie starts the target, and systemd refuses to start it by hand. Budgie's own start
        # script runs the portal instead, so there that one process is started again. That is for guests only, which this fixture
        # needs anyway: afterwards systemd runs the portal and not the start script. Without one, this desktop has no portal.
        why=_own(ctx,FIND,SESSION_TYPE=ctx.profile.get('session'))
        if why:
            raise RecipeBlocked("the desktop portal's service can't start here: it needs graphical-session.target, which is inactive in this login, and "+why,issue=3424)
        own=True
    def answers(place):
        if ctx.shell('printf %s '+shlex.quote(place)+' > '+shlex.quote(chosen))['returncode']:
            raise RecipeBlocked('the stand-in file dialog did not get its answer')
    def portal(variable):
        if own:
            why=_own(ctx,AGAIN,STAND_IN=portals if variable.startswith('set-') else None)
            if why:
                raise RecipeBlocked('the desktop portal could not be started again: '+why,issue=671)
            return answering()
        reply=ctx.shell(manager+variable+' && '+manager+'restart xdg-desktop-portal.service',cleanup=True)
        if reply['returncode']:
            # What systemd says of it, and of the target that the service needs: on Budgie it never came back (2026-12-23).
            state=ctx.shell(manager+'show -p Id,ActiveState,SubState,Result xdg-desktop-portal.service graphical-session.target',cleanup=True)
            said=' '.join((reply.get('stderr') or '').split()+(state.get('stdout') or '').split())
            raise RecipeBlocked('the desktop portal could not be restarted: '+said[:600],issue=671)
        answering()
    def answering():
        version=('gdbus call --session --dest org.freedesktop.portal.Desktop --object-path /org/freedesktop/portal/desktop '
                 '--method org.freedesktop.DBus.Properties.Get org.freedesktop.portal.FileChooser version')
        if ctx.shell('for i in $(seq 40); do '+version+' && exit 0; sleep .5; done; exit 1',cleanup=True)['returncode']:
            raise RecipeBlocked('the desktop portal did not come back with a file dialog',issue=671)
    answers('')
    scope.write(scope.root+'/stand-in.py',ANSWERS.encode())
    scope.python(PORTALS.replace('OUT',repr(portals),1))
    scope.launch(['python3',scope.root+'/stand-in.py',chosen],name='file-dialog-stand-in')
    owned=('gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus --method org.freedesktop.DBus.NameHasOwner '
           'org.freedesktop.impl.portal.desktop.putgdlab | grep -q true')
    if ctx.shell('for i in $(seq 40); do '+owned+' && exit 0; sleep .25; done; exit 1')['returncode']:
        raise RecipeBlocked('the stand-in file dialog did not start',issue=671)
    scope.defer("the desktop's own file dialog",lambda:portal('unset-environment XDG_DESKTOP_PORTAL_DIR'),priority=700,guest_only=True)
    portal('set-environment XDG_DESKTOP_PORTAL_DIR='+shlex.quote(portals))
    return Fixture(answers=answers,asked=lambda:ctx.shell('cat '+shlex.quote(scope.root+'/file-dialog-stand-in.log'))['stdout'].splitlines())
