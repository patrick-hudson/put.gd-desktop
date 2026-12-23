"""Chooser launch environments are applied before the helper family starts."""
import shlex

from ..api import RecipeBlocked
from .base import Fixture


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
    if 'graphical-session.target' in needs and target=='inactive':
        # Nothing in Fedora 45's packages of Budgie starts the target, and systemd refuses to start it by hand. The check doesn't
        # start the portal itself: it would show put.gd with a portal that this desktop doesn't have.
        raise RecipeBlocked("the desktop portal's service can't start here: it needs graphical-session.target, which is inactive in this login",issue=3424)
    def answers(place):
        if ctx.shell('printf %s '+shlex.quote(place)+' > '+shlex.quote(chosen))['returncode']:
            raise RecipeBlocked('the stand-in file dialog did not get its answer')
    def portal(variable):
        reply=ctx.shell(manager+variable+' && '+manager+'restart xdg-desktop-portal.service',cleanup=True)
        if reply['returncode']:
            # What systemd says of it, and of the target that the service needs: on Budgie it never came back (2026-12-23).
            state=ctx.shell(manager+'show -p Id,ActiveState,SubState,Result xdg-desktop-portal.service graphical-session.target',cleanup=True)
            said=' '.join((reply.get('stderr') or '').split()+(state.get('stdout') or '').split())
            raise RecipeBlocked('the desktop portal could not be restarted: '+said[:600],issue=671)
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
