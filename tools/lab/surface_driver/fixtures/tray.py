"""Real synthetic tray states; no SNI/notification activation is used as input."""
from ..api import DriverFailed,RecipeBlocked,RecipeFailed
from .base import Fixture, require_owned_session
from .uploads import submit,track
from .desktop import shortcut_status


def attention(scope):
    value=submit(scope,local_failure=True)
    return Fixture(value,attention=True,retry=lambda:scope.ctx.call('operation.retryLocalSave',{'id':value.operation_id}))


def two_uploads(scope):
    scope.ctx.fixture('app-profile')
    scope.patch({'limits':{'concurrentUploads':2,'pendingOperations':8}})
    values=[submit(scope,remote=True,active=True) for _ in range(2)]
    return Fixture(operations=values,operation_ids=[v.operation_id for v in values],
                   cancel=lambda identity:scope.ctx.call('operation.cancel',{'id':identity}),
                   inspect=lambda:[scope.ctx.call('operation.inspect',{'id':v.operation_id}) for v in values],
                   isolated=True,loopback=True)


def recording(scope):
    ctx=scope.ctx
    capture=ctx.fixture('recording-lifecycle')
    result=capture.prepare_recording()
    identity=result.get('recordingId') or result.get('id')
    ctx.wait(lambda:ctx.call('recording.inspect',{'id':identity})['state']=='ready','active tray recording ready',timeout=40)
    ctx.call('recording.start',{'id':identity})
    return Fixture(id=identity,recording_id=identity,synthetic=True,
                   uncover=lambda:capture.scene.command('quit'),   # the full-screen pattern hides the bar with the tray
                   freeze=lambda:capture.scene.command('freeze'),
                   small=lambda:capture.scene.command('small'),    # no longer full screen
                   inspect=lambda:ctx.call('recording.inspect',{'id':identity}),
                   pause=lambda:ctx.call('recording.pause',{'id':identity}),
                   resume=lambda:ctx.call('recording.resume',{'id':identity}),
                   stop=lambda:ctx.call('recording.stop',{'id':identity}))


def automatic_notice(scope):
    value=scope.ctx.fixture('events.expired-multipart')
    result=value.automatic_cleanup()
    return Fixture(value,automatic=True,cleanup_result=result)


def update(scope):
    ctx=scope.ctx
    value=ctx.fixture('settings-update-lifecycle')
    status=ctx.call('update.check')
    if not ctx.call('update.status').get('result',{}).get('updateAvailable'):
        raise RecipeFailed('authentic tagged fixture offers no newer update')
    return Fixture(value,update_available=True)


def other_menu(scope):
    ctx=scope.ctx
    require_owned_session(ctx,'other-client popup',issue=670)
    ctx.fixture('app-profile')
    role='fixture-popup-'+scope.token[:8]
    name='putgd other-client popup '+scope.token[:8]
    process=scope.launch(['python3','-c','''from PyQt6.QtCore import QTimer
from PyQt6.QtGui import QCursor
from PyQt6.QtWidgets import QApplication,QMenu
app=QApplication([]);menu=QMenu();menu.setWindowTitle(NAME);menu.setAccessibleName(NAME)
menu.addAction('Synthetic other-client menu');menu.addAction('No publication action')
QTimer.singleShot(0,lambda:menu.popup(QCursor.pos()))
app.exec()
'''.replace('NAME',repr(name))],name='other-menu')
    previous=ctx.profile.get('windows',{})
    ctx.profile['windows']={**previous,role:{'title':'.*','popup':True,'accessible':{'pid':process['pid'],'name':name,'role':'popup menu'}}}
    scope.defer('other-client popup role',lambda:ctx.profile.__setitem__('windows',previous))
    def nodes():return ctx.accessible({'owned':True,'pid':process['pid'],'visible':True,'showing':True})
    ctx.wait(nodes,'visible owned other-client popup',timeout=15)
    # Presence/focus are inspectable. A recipe requiring a native keyboard-grab
    # owner witness must still obtain that witness from its input backend.
    return Fixture(process=process,role=role,observe=nodes,focus=lambda:ctx.focus(role,raise_window=False),
                   keyboard_grab_verified=False)


def grabbed_menu(scope):
    """Another program's window whose context menu opens on a real right click, and so takes the keyboard on Wayland too."""
    ctx=scope.ctx
    require_owned_session(ctx,'other-client menu',issue=670)
    ctx.fixture('app-profile')
    title='putgd other program '+scope.token[:8]
    role='fixture-menu-'+scope.token[:8]
    process=scope.launch(['python3','-c','''import gi,hashlib
gi.require_version('Gtk','3.0')
from gi.repository import Gtk
window=Gtk.Window(title=TITLE);window.set_default_size(480,320)
window.set_decorated(False)      # GTK counts its own shadow as part of the window and GNOME doesn't, so no window there had that size
# Budgie tells nobody where a window is, so the driver looks for what it shows: lines that all differ, at the left where the menu doesn't cover them.
lines=Gtk.Label(label='\\n'.join(hashlib.sha256(bytes([n])).hexdigest()[:20] for n in range(12)),valign=Gtk.Align.START,margin=8)
page=Gtk.Box();page.pack_start(lines,False,False,0);page.pack_start(Gtk.Label(label='Right click here'),True,True,0)
box=Gtk.EventBox();box.add(page);window.add(box)
menu=Gtk.Menu()
for name in ('First row','Second row'):menu.append(Gtk.MenuItem(label=name))
menu.show_all()
box.connect('button-press-event',lambda _,event:event.button==3 and menu.popup_at_pointer(event))
window.connect('destroy',Gtk.main_quit);window.show_all();Gtk.main()
'''.replace('TITLE',repr(title))],name='grabbed-menu',environment={'GTK_USE_PORTAL':'0'})
    previous=ctx.profile.get('windows',{})
    ctx.profile['windows']={**previous,role:{'title':'^'+title+'$'}}
    scope.defer('other-client window role',lambda:ctx.profile.__setitem__('windows',previous))
    ctx.wait(lambda:ctx.windows({'pid':process['pid']}),'the other program\'s window',timeout=15)
    def rows():return {n['name']:n for n in ctx.accessible({'pid':process['pid'],'role':'menu item','visible':True,'showing':True})}
    return Fixture(process=process,role=role,rows=rows)


def shortcut_recorder(scope):
    ctx=scope.ctx
    ctx.fixture('app-profile')
    def status():return shortcut_status(ctx)
    def start(action='region'):
        if action not in ('region','window','desktop','clipboard','edit','record'):
            raise ValueError('unknown shortcut action')
        ctx.view('ui.show',{'view':'settings'})
        ctx.use_catalog('settings','07-settings-general')
        ctx.click('settingsSection2',window='settings')
        ctx.wait(lambda:ctx.call('ui.viewState')['settings']['section']=='Shortcuts','Shortcuts page')
        # The button's name has the hotkey it holds: "Capture region hotkey: Not set".
        label={'region':'Capture region','window':'Capture window','desktop':'Capture desktop','clipboard':'Upload clipboard',
               'edit':'Capture region & edit','record':'Record screen'}[action]
        # put.gd says the page is there before a slow desktop's accessibility tree has its rows (Mint, 2026-12-22).
        # Asked by role: the query knows that a newer AT-SPI says "button", the rows it returns keep the desktop's word.
        buttons=lambda name:[n.get('name') for n in ctx.accessible({'owned':True,'name':name,'role':'push button','visible':True,'showing':True})]
        try:
            ctx.wait(lambda:len(buttons(label+' hotkey: *'))==1,'the button of the row '+label,timeout=15)
        except DriverFailed:raise     # covered input or the time limit is an answer of its own
        except RecipeFailed:
            raise RecipeBlocked('no single button of the row '+label+' in the accessibility tree; its buttons: '+', '.join(sorted(filter(None,buttons('*')))))
        button={'region':'recordRegionShortcut','window':'recordWindowShortcut','desktop':'recordDesktopShortcut','clipboard':'recordClipboardShortcut',
                'edit':'recordEditShortcut','record':'recordRecordShortcut'}[action]
        if button in ctx.profile.get('settings',{}).get('live_controls',{}):
            # Mint's tree had the row and a click by its text never found it (2026-12-23). The Settings checks press the
            # same button there by the name and role in the profile, so this does too.
            from ..recipes.settings_input import click
            click(ctx,button)
            return ctx.wait(recording,'native shortcut recording ready',timeout=20)
        def pressed():
            # Mint's tree had the row, and not the moment after (2026-12-22). A click that finds nothing presses nothing.
            try:
                ctx.click('text-glob:'+label+' hotkey: *',window='settings')
            except RecipeBlocked as error:
                if '(0 matches)' not in str(error):raise
                return False
            return True
        try:
            ctx.wait(pressed,'the click finds the row '+label,timeout=15)
        except DriverFailed:raise     # covered input or the time limit is an answer of its own
        except RecipeFailed:
            raise RecipeBlocked('a click found no button of the row '+label+' for 15 s')
        return ctx.wait(recording,'native shortcut recording ready',timeout=20)
    def recording():
        # The button of the row that is recording: "Recording Capture region hotkey".
        return ctx.accessible({'owned':True,'name':'Recording * hotkey','visible':True,'showing':True})
    def cancel():
        # Do not send Esc if the person already finished/cancelled recording.
        if any(v.get('state')=='recording' for v in status().get('bindings',{}).values()):
            ctx.focus('settings',raise_window=True);ctx.keys('Esc')
    scope.defer('cancel owned shortcut recording',cancel,priority=700)
    return Fixture(start=start,cancel=cancel,status=status,recording=recording,
                   no_operation_baseline=lambda:Fixture(active=ctx.call('diagnostics')['activeOperations'],
                                                         history_total=ctx.call('history.list',{'limit':1}).get('total',0)))


def keyboard_layout(scope,layout='de'):
    from .desktop import guest
    guest(scope)
    ctx=scope.ctx
    if ctx.profile.get('session')!='x11':
        from .keyboard import wayland
        baseline,restore=wayland(scope,layout)
        return Fixture(layout=layout,baseline=baseline,restore=restore,shortcuts=lambda:shortcut_status(ctx))
    if layout not in ('us','de','fr'):
        raise ValueError('synthetic layout must be us, de or fr')
    import shlex
    result=ctx.shell('setxkbmap -query')
    if result['returncode']:raise RecipeBlocked('X11 native keyboard layout query unavailable',issue=670)
    baseline=dict(line.split(':',1) for line in result['stdout'].splitlines() if ':' in line)
    baseline={key:value.strip() for key,value in baseline.items()}
    def set_layout(values):
        args=['setxkbmap','-option','']
        for key in ('rules','model','layout','variant','options'):
            if key in values:
                args.extend(['-'+('option' if key=='options' else key),values[key]])
        reply=ctx.shell(shlex.join(args))
        if reply['returncode']:raise RecipeBlocked('X11 layout application failed',issue=670)
    def restore():
        set_layout(baseline)
        reply=ctx.shell('setxkbmap -query')
        actual=dict(line.split(':',1) for line in reply['stdout'].splitlines() if ':' in line)
        if reply['returncode'] or {k:v.strip() for k,v in actual.items()}!=baseline:
            raise RecipeFailed('native keyboard layout did not restore exactly')
    scope.defer('native X11 keyboard layout',restore,priority=800)
    set_layout({**baseline,'layout':layout,'variant':''})
    return Fixture(layout=layout,baseline=baseline,restore=restore,
                   shortcuts=lambda:shortcut_status(ctx))
