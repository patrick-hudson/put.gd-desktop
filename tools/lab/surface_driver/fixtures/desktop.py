"""Owned external windows and actual native shortcut conflicts, guest-only."""
import json
import re
import shlex
import time

from . import hotkeys
from ..api import RecipeBlocked
from .base import Fixture, require_owned_session


def shortcut_status(ctx):
    # The generic diagnostics method exposes OperationService only. Native
    # binding state is added by the resident to the UI snapshot diagnostics.
    return ctx.call('ui.snapshot').get('diagnostics',{}).get('shortcuts',{})


def guest(scope):
    ctx=scope.ctx
    if ctx.placement not in ('guest','boat') or not ctx.profile.get('guest'):
        raise RecipeBlocked('desktop state fixtures require a disposable nested guest',issue=681)
    ctx.fixture('app-profile')


def focus_loss(scope):
    ctx=scope.ctx
    require_owned_session(ctx,'external focus window',issue=681)
    ctx.fixture('app-profile')
    title='putgd external focus '+scope.token[:8]
    role='fixture-external-'+scope.token[:8]
    # It inherits private XDG identity, but is a distinct real process/window.
    process=scope.launch(['python3','-c','''from PyQt6.QtWidgets import QApplication,QPushButton,QVBoxLayout,QWidget
app=QApplication([])
window=QWidget();window.setWindowTitle(TITLE);window.resize(360,120)
QVBoxLayout(window).addWidget(QPushButton('Synthetic external focus target'));window.show()
app.exec()
'''.replace('TITLE',repr(title))],name='external-focus')
    previous=ctx.profile.get('windows',{})
    ctx.profile['windows']={**previous,role:{'title':title}}
    scope.defer('external window role',lambda:ctx.profile.__setitem__('windows',previous))
    # On X11 the list of windows knows no pid, so any window of put.gd's was taken for this one (Mint, 2026-12-23).
    ctx.wait(lambda:ctx.windows({'pid':process['pid'],'title':title}),'external focus window',timeout=15)
    def program():
        """Whether the window's program still runs, how many lines it wrote and the kind of its last error. Never its own words:
        a warning or a traceback can name a folder or an account, and this goes into a file that is kept."""
        return scope.json('''import json,re
from pathlib import Path
try:fields=Path('/proc/PID/stat').read_text().split(') ',1)[1].split()
except OSError:fields=[]
lines=Path(LOG).read_text(errors='replace').splitlines()
kinds=[m[1] for m in (re.match('([A-Z][A-Za-z]{0,40}(?:Error|Exception|Interrupt))(?::|$)',line) for line in lines) if m]
print(json.dumps({'running':bool(fields) and fields[19]==START and fields[0]!='Z','lines written':len(lines),'last error':kinds[-1] if kinds else None}))
'''.replace('PID',str(process['pid'])).replace('START',repr(process['start'])).replace('LOG',repr(scope.root+'/external-focus.log')))
    def hide():
        if ctx.profile.get('session')!='x11':
            raise RecipeBlocked('native hide needs a compositor minimize operation; focus/deactivate remains available',issue=681)
        geometry=ctx.geometry('settings')
        identity=geometry.get('window_id')
        if identity is None:
            raise RecipeBlocked('native window identity unavailable for minimize',issue=681)
        result=ctx.shell('xdotool windowminimize -- '+shlex.quote(str(identity)))
        if result['returncode']:
            raise RecipeBlocked('owned Settings window did not minimize',issue=681)
    return Fixture(process=process,role=role,title=title,program=program,focus=lambda:ctx.focus(role,raise_window=True),
                   deactivate=lambda:ctx.focus(role,raise_window=True),hide=hide,
                   restore=lambda:ctx.focus('settings',raise_window=True),observe=lambda:shortcut_status(ctx))


def input_events(scope):
    scope.ctx.fixture('app-profile')
    ctx=scope.ctx
    def overlap(first,second,modifiers=('Ctrl','Shift')):
        # All foreground, deadline and release handling stays with the input
        # guard owner. Never dispatch QMP or mask signals in a fixture.
        with ctx.held_keys(*modifiers,first):
            ctx.keys(second)
    def altgr(key='E'):
        with ctx.held_keys('AltGr'):
            ctx.keys(key)
    def shifted_digit(digit):
        digit=str(digit)
        if len(digit)!=1 or digit not in '0123456789':
            raise ValueError('shifted_digit needs one physical digit')
        with ctx.held_keys('Shift'):
            ctx.keys(digit)
    return Fixture(overlap=overlap,altgr=altgr,
                   shifted_digit=shifted_digit)


def held_elsewhere(scope, take, give_back):
    """Another program has the hotkey first, so the desktop itself refuses it to put.gd."""
    ctx=scope.ctx
    region=lambda:shortcut_status(ctx).get('bindings',{}).get('region',{})
    ask=lambda shortcut:scope.patch({'actions':{'region':{'shortcut':shortcut}}})
    # put.gd gets the key while nobody else has it, so what refuses it later is the other program alone.
    ask(hotkeys.TAKEN)
    ctx.wait(lambda:region().get('bound') is True and region().get('requested')==hotkeys.TAKEN,'put.gd has a hotkey that nobody else wants',timeout=15)
    ask('')
    # At first put.gd only says that it wants no hotkey. KDE and Hyprland still have it then ("pending", or `actual` names it),
    # and a late unbind would take it from the other program.
    def gone():
        now=region()
        return now.get('bound') is not True and now.get('state')!='pending' and not now.get('actual')
    ctx.wait(gone,'put.gd gives the hotkey back',timeout=15)
    time.sleep(1)       # on GNOME put.gd doesn't say when the desktop has done it
    released=False
    def release():
        nonlocal released
        if not released:
            give_back();released=True
    scope.defer('hotkey of another program',release,guest_only=True)
    take()
    ask(hotkeys.TAKEN)
    ctx.wait(lambda:'shortcut_conflict' in (region().get('state'),region().get('error')),'the desktop refuses put.gd a hotkey that another program has',timeout=15)
    return Fixture(state='conflict',shortcut=hotkeys.TAKEN,controlled=True,release=release,
                   observe=lambda:shortcut_status(ctx))


def binding(scope, state='conflict'):
    guest(scope)
    ctx=scope.ctx
    another=hotkeys.another_program(ctx) if state=='conflict' else None
    if another:
        return held_elsewhere(scope,*another)
    if state!='conflict' or ctx.profile.get('session')!='x11':
        current=shortcut_status(ctx)
        bindings=current.get('bindings',{})
        if any(value.get('state')==state or value.get('error')=='shortcut_'+state for value in bindings.values()) or (state=='unavailable' and current.get('available') is False):
            return Fixture(state=state,observe=lambda:shortcut_status(ctx),controlled=False)
        if state=='unavailable' and ctx.profile.get('session')=='wayland' and (ctx.profile.get('compositor') or {}).get('kind')=='gnome-lab-witness':
            # This is the app's own native helper in a disposable guest. Keep
            # the separate compositor witness and all other extensions intact.
            uuid='putgd@put.gd'
            # GSettings here sees the fixture's private XDG_CONFIG_HOME, not
            # Shell's real dconf database. Ask the running Shell through its
            # extension CLI instead; only its native ACTIVE/ENABLED state counts.
            info=ctx.shell('LC_ALL=C gnome-extensions info '+uuid)
            enabled=not info['returncode'] and re.search(r'^\s*State:\s*(?:ACTIVE|ENABLED)\s*$',info['stdout'],re.M)
            if not enabled:
                raise RecipeBlocked('native app helper is not enabled; existing extension state preserved',issue=681)
            restored=False
            def restore():
                nonlocal restored
                if not restored:
                    if ctx.shell('gnome-extensions enable '+uuid)['returncode']:
                        raise RecipeBlocked('owned native app helper did not re-enable',issue=681)
                    scope.restart({})
                    ctx.wait(lambda:shortcut_status(ctx).get('available') is True,'native shortcut helper restored',timeout=25)
                    restored=True
            scope.defer('native app shortcut helper',restore,priority=700)
            if ctx.shell('gnome-extensions disable '+uuid)['returncode']:
                raise RecipeBlocked('owned native app helper could not be disabled',issue=681)
            scope.restart({})
            ctx.wait(lambda:shortcut_status(ctx).get('available') is False,'native shortcut helper unavailable',timeout=20)
            return Fixture(state=state,observe=lambda:shortcut_status(ctx),controlled=True,release=restore,helper_uuid=uuid)
        raise RecipeBlocked('requested native shortcut state '+state+' is absent; no production state injection or substituted desktop identity is used',issue=681)
    shortcut=hotkeys.TAKEN
    scope.patch({'actions':{'region':{'shortcut':shortcut}}})
    ready=scope.root+'/grab-ready'
    # Start the contender while the resident is stopped, so the server, rather
    # than a manufactured diagnostics reply, reports BadAccess on re-registration.
    code='''import ctypes,ctypes.util,time
from pathlib import Path
x=ctypes.CDLL(ctypes.util.find_library('X11'))
x.XOpenDisplay.restype=ctypes.c_void_p;x.XOpenDisplay.argtypes=[ctypes.c_char_p]
x.XDefaultRootWindow.restype=ctypes.c_ulong;x.XDefaultRootWindow.argtypes=[ctypes.c_void_p]
x.XStringToKeysym.restype=ctypes.c_ulong;x.XStringToKeysym.argtypes=[ctypes.c_char_p]
x.XKeysymToKeycode.restype=ctypes.c_ubyte;x.XKeysymToKeycode.argtypes=[ctypes.c_void_p,ctypes.c_ulong]
x.XGrabKey.argtypes=[ctypes.c_void_p,ctypes.c_int,ctypes.c_uint,ctypes.c_ulong,ctypes.c_int,ctypes.c_int,ctypes.c_int]
x.XSync.argtypes=[ctypes.c_void_p,ctypes.c_int]
errors=[]
handler=ctypes.CFUNCTYPE(ctypes.c_int,ctypes.c_void_p,ctypes.c_void_p)(lambda *_:errors.append(True) or 0)
x.XSetErrorHandler(handler)
d=x.XOpenDisplay(None);assert d
root=x.XDefaultRootWindow(d);key=x.XKeysymToKeycode(d,x.XStringToKeysym(b'F12'));assert key
for extra in (0,2,16,18):x.XGrabKey(d,key,5|extra,root,0,1,1)
x.XSync(d,0);assert not errors
Path(READY).write_text('ready')
while True:time.sleep(1)
'''.replace('READY',repr(ready))
    identities=[]
    def start():
        identities.append(scope.launch(['python3','-c',code],name='shortcut-contender'))
        ctx.wait(lambda:ctx.shell('test -f '+shlex.quote(ready))['returncode']==0,'native shortcut contender',timeout=10)
    scope.restart({},before=start)
    released=False
    def release():
        nonlocal released
        if not released:
            scope.stop(identities[0]);released=True
    return Fixture(state=state,shortcut=shortcut,controlled=True,release=release,
                   observe=lambda:shortcut_status(ctx))
