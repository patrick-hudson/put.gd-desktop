#!/usr/bin/env python3
"""Desktop observation contracts (menus, notifications, occlusion, Wayland geometry).

Fast host tests: no app, desktop, credentials, network or VM required.
"""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT))
from tools.lab.surface_driver import probe
from tools.lab.surface_driver.api import RecipeBlocked
from tools.lab.surface_driver.context import DriverContext
from tools.lab.surface_driver.profiles import load_profile


class FakeTarget:
    root='/tmp/sd-test';socket=root+'/runtime/putgd/session.sock';physical=None;monitor_pid=None
    def __init__(self):self.sent=[]
    def pointer(self,*args,**kwargs):self.sent.append(('pointer',args))
    def key(self,codes):self.sent.append(('key',codes))
    def execute(self,script,timeout=60):return {'returncode':0,'stdout':'','stderr':''}


def context(desktop='mint-cinnamon-x11'):
    directory=tempfile.TemporaryDirectory()
    ctx=DriverContext(FakeTarget(),dict(desktop=desktop,host='boat',placement='boat',package='deb',destination='local'),
                      load_profile(desktop),directory.name,directory.name)
    ctx._dimensions=lambda head=0:(1280,800)
    return ctx,directory


def row(name='',role='push button',objectName='',rect=(10,10,20,10),popup=None,window='put.gd'):
    return {'name':name,'role':role,'objectName':objectName,'rect':list(rect),'visible':True,'showing':True,
            'enabled':True,'popup':popup,'window':window,'pid':7}


XWININFO="""xwininfo: Window id: 0x3a00007 "About put.gd"
  Absolute upper-left X:  410
  Absolute upper-left Y:  354
  Relative upper-left X:  0
  Relative upper-left Y:  32
  Map State: IsViewable
  Width: 460
  Height: 292
  Map State: IsViewable
  Override Redirect State: %s
"""


class X11Geometry(unittest.TestCase):
    def test_unnamed_native_cover_requires_mapped_owned_pid(self):
        from types import SimpleNamespace
        def run(*args):
            if args == ('xwininfo', '-root', '-children'):
                return '  0x3a00007 (has no name)'
            if args[0] == 'xwininfo':
                return XWININFO % 'yes'
            if args[1] == 'getwindowpid':
                return '7'
            if args[1] == 'getwindowname':
                raise AssertionError('unnamed native covers do not expose WM_NAME')
            return ''
        with patch.object(probe.subprocess, 'run', return_value=SimpleNamespace(stdout='')), \
             patch.object(probe, 'run', side_effect=run), patch.object(probe, 'owned', return_value=True), \
             patch.object(probe, 'native_capture_process', return_value=True):
            query = {'selector_screens': [[410,354,460,292]]}
            self.assertEqual(probe.x11_windows(query)[0]['name'], '')
            info = probe.xwininfo('60817415')
            with patch.object(probe, 'xwininfo', return_value=dict(info, viewable=False)):
                self.assertEqual(probe.x11_windows(query), [])
            with patch.object(probe, 'owned', return_value=False):
                self.assertEqual(probe.x11_windows(query), [])


class UnmanagedForeground(unittest.TestCase):
    bar={'x':500,'y':700,'width':300,'height':40,'pid':7,'window_id':'90','override_redirect':True}

    def test_pointer_input_requires_the_bar_in_the_server_hit_path(self):
        with patch.object(probe,'owned',return_value=True),\
             patch.object(probe,'x11_hit',return_value={'path':['1','90'],'pid':7,'name':'bar'}):
            self.assertTrue(probe.x11_foreground({'geometry':self.bar,'point':[600,720]})['ok'])
        with patch.object(probe,'owned',return_value=True),\
             patch.object(probe,'x11_hit',return_value={'path':['1','44'],'pid':9,'name':'Update Manager'}):
            result=probe.x11_foreground({'geometry':self.bar,'point':[600,720]})
        self.assertFalse(result['ok']);self.assertEqual(result['obscuring_window'],'Update Manager')

    def test_held_drag_steps_hit_test_the_pointer_not_keyboard_focus(self):
        with patch.object(probe,'owned',return_value=True),patch.object(probe,'x11_pointer',return_value=(610,715,1<<8)),\
             patch.object(probe,'x11_hit',return_value={'path':['1','90'],'pid':7,'name':'bar'}) as hit:
            self.assertTrue(probe.x11_foreground({'geometry':self.bar})['ok'])
        self.assertEqual(hit.call_args[0][0],(610,715))
        with patch.object(probe,'owned',return_value=True),patch.object(probe,'x11_pointer',return_value=(10,10,1<<8)),\
             patch.object(probe,'x11_hit',return_value={'path':['1','33'],'pid':9,'name':'Panel'}):
            self.assertFalse(probe.x11_foreground({'geometry':self.bar})['ok'])

    def test_keyboard_needs_x_input_focus_inside_the_bar(self):
        with patch.object(probe,'owned',return_value=True),patch.object(probe,'x11_focus_owner',return_value='12'),\
             patch.object(probe,'x11_pointer',return_value=(0,0,0)),\
             patch.object(probe,'x11_ancestors',return_value=['12','1']),patch.object(probe,'run',return_value='Edit image'):
            result=probe.x11_foreground({'geometry':self.bar})
        self.assertFalse(result['ok']);self.assertIn("'Edit image'",result['obscuring_window'])
        with patch.object(probe,'owned',return_value=True),patch.object(probe,'x11_focus_owner',return_value='91'),\
             patch.object(probe,'x11_pointer',return_value=(0,0,0)),\
             patch.object(probe,'x11_ancestors',return_value=['91','90','1']):
            self.assertTrue(probe.x11_foreground({'geometry':self.bar})['ok'])

    def test_unowned_unmanaged_window_is_never_a_target(self):
        with patch.object(probe,'owned',return_value=False):
            self.assertFalse(probe.x11_foreground({'geometry':self.bar,'point':[600,720]})['ok'])


class WithheldInput(unittest.TestCase):
    def test_desktop_pointer_paths_refuse_after_unconfirmed_release(self):
        ctx,directory=context();self.addCleanup(directory.cleanup)
        ctx._input_poisoned=True
        ctx.accessible=lambda query:[{'name':'Notice','role':'label','pid':8,'enabled':True,'rect':[10,10,80,20]}]
        ctx._probe=lambda name,query:{'ok':True}
        for action in (lambda:ctx.click_accessible({'application':'cinnamon','name':'Notice'}),
                       lambda:ctx.hover_accessible({'application':'cinnamon','name':'Notice'})):
            with self.assertRaisesRegex(RecipeBlocked,'input is withheld'):
                action()
        self.assertEqual(ctx.target.sent,[])


def notify(sender,serial,app='put.gd',summary='Done'):
    return (f'method call time=1.0 sender={sender} -> destination=:1.10 serial={serial} path=/org/freedesktop/Notifications; '
            f'interface=org.freedesktop.Notifications; member=Notify\n   string "{app}"\n   uint32 0\n   string "putgd"\n'
            f'   string "{summary}"\n   string "Body"\n')


def reply(destination,serial,identity):
    return f'method return time=1.1 sender=:1.10 -> destination={destination} serial=90 reply_serial={serial}\n   uint32 {identity}\n'


def signal(member,identity,sender=':1.10'):
    return (f'signal time=1.2 sender={sender} -> destination=(null destination) serial=91 path=/org/freedesktop/Notifications; '
            f'interface=org.freedesktop.Notifications; member={member}\n   uint32 {identity}\n   string "default"\n')


class NotificationPrivacy(unittest.TestCase):
    def setUp(self):
        self.filter=probe.NotificationFilter(':1.10',lambda sender:sender==':1.42')

    def test_only_private_family_traffic_is_kept(self):
        kept=[b for b in (notify(':1.42',7),reply(':1.42',7,5),signal('ActionInvoked',5),signal('NotificationClosed',5))
              if self.filter.keep(b)]
        self.assertEqual(len(kept),4)

    def test_other_applications_never_reach_the_log(self):
        # Another client's Notify (even if it calls itself put.gd), its reply,
        # and the server's broadcast signals for its ID are all dropped.
        for block in (notify(':1.77',3),notify(':1.77',4,app='Software Updater'),reply(':1.77',3,9),
                      signal('ActionInvoked',9),signal('NotificationClosed',9),
                      reply(':1.42',99,6),signal('ActionInvoked',5,sender=':1.55')):
            self.assertFalse(self.filter.keep(block),block)

    def test_monitor_keeps_bodies_in_memory_never_a_file(self):
        import inspect
        source=inspect.getsource(probe.notification_monitor)
        import re
        self.assertIsNone(re.search(r'(?<![P.])open\(|os\.open\(|os\.write\(',source))
        self.assertIn('deque(',source)
        self.assertIn('popup_watch',source)
        self.assertIn('NotificationFilter',source)

    def test_monitor_exits_with_the_probe_channel_and_takes_its_children(self):
        # #817's lifetime binding on the socket monitor: once the run's probe
        # channel is gone, the watcher and dbus-monitor end and the socket goes.
        import os,signal,subprocess,time
        # `late` holds dbus-monitor between fork and exec until the monitor is gone (#2871).
        late=('import os,subprocess,time\n'
              'popen,monitor=subprocess.Popen,os.getpid()\n'
              'def held(args,**options):\n'
              '    prepare=options["preexec_fn"]\n'
              '    def wait():\n'
              '        end=time.monotonic()+20\n'
              '        while os.getppid()==monitor and time.monotonic()<end: time.sleep(.01)\n'
              '        prepare()\n'
              '    return popen(args,**dict(options,preexec_fn=wait if args[0]=="dbus-monitor" else prepare))\n'
              'subprocess.Popen=held\n')
        for server,before in ((':1.42',''),(':1.42',late),(None,'')):
            with self.subTest(server=server,late=bool(before)),tempfile.TemporaryDirectory() as temp:
                temp=Path(temp);(temp/'bin').mkdir()
                stub=temp/'bin'/'dbus-monitor';stub.write_text('#!/bin/sh\nexec sleep 60\n');stub.chmod(0o700)
                watcher=temp/'watcher.py';watcher.write_text('import time\ntime.sleep(60)\n')
                parent=subprocess.Popen([sys.executable,'-c','import time; time.sleep(60)'])
                path=str(temp/'notify.sock')
                code=before+('import sys; sys.path.insert(0,%r); sys.argv[0]=%r\n'
                      'from tools.lab.surface_driver.probe import notification_monitor, process_start\n'
                      'notification_monitor({"server":%r,"socket":%r,"parent":{"pid":%d,"start":process_start(%d)}})\n'
                      )%(str(ROOT),str(watcher),server,path,parent.pid,parent.pid)
                monitor=subprocess.Popen([sys.executable,'-c',code],env=dict(os.environ,PATH=str(temp/'bin')+':'+os.environ['PATH']))
                children=[]
                try:
                    deadline=time.monotonic()+10
                    # The first child starts before the socket is there.
                    while time.monotonic()<deadline and (len(children)<(2 if server else 1) or not os.path.exists(path)):
                        time.sleep(.1)
                        children=[int(c) for c in Path('/proc/%d/task/%d/children'%(monitor.pid,monitor.pid)).read_text().split()]
                    self.assertEqual(len(children),2 if server else 1)
                    self.assertTrue(os.path.exists(path))
                    self.assertIsNone(monitor.poll())  # channel alive: keeps running
                    parent.kill();parent.wait()
                    self.assertEqual(monitor.wait(timeout=10),0)
                    self.assertFalse(os.path.exists(path))
                    def running(pid):
                        # An ended child is Z, then X while it is reaped, and can vanish between any two /proc reads.
                        try:
                            return Path('/proc/%d/stat'%pid).read_text().split(') ')[1][0] not in 'ZX'
                        except (FileNotFoundError, ProcessLookupError):
                            return False
                    for child in children:
                        deadline=time.monotonic()+5
                        while time.monotonic()<deadline and running(child):
                            time.sleep(.05)
                        self.assertFalse(running(child),'monitor child %d outlived the channel'%child)
                finally:
                    for process in (parent,monitor):
                        if process.poll() is None:
                            process.kill();process.wait()
                    for child in children:
                        try:os.kill(child,signal.SIGKILL)
                        except OSError:pass


class FakeNode(list):
    def __init__(self,name,role,rect,pid=50,children=()):
        super().__init__(children);self.name,self.role,self.rect,self.pid=name,role,rect,pid
        self.description='';self.path='/n/%x'%id(self);self.extent_reads=0
    def getRoleName(self):return self.role
    def get_process_id(self):return self.pid
    def getAttributes(self):return []
    def getState(self):
        from types import SimpleNamespace
        return SimpleNamespace(contains=lambda state:state in ('visible','showing','enabled'))
    def queryComponent(self):
        from types import SimpleNamespace
        def extents(_):
            self.extent_reads+=1;return self.rect
        return SimpleNamespace(getExtents=extents)
    def queryText(self):raise NotImplementedError
    def queryAction(self):raise NotImplementedError


class PickNode(FakeNode):
    def __init__(self,name,role,rect,child=None):
        super().__init__(name,role,rect);self.child=child
    def queryComponent(self):
        from types import SimpleNamespace
        return SimpleNamespace(getExtents=lambda _:self.rect,getAccessibleAtPoint=lambda x,y,_:self.child)


class ShellChrome(unittest.TestCase):
    def setUp(self):
        patcher = patch.object(probe, 'executable', return_value=['cinnamon'])
        patcher.start()
        self.addCleanup(patcher.stop)

    def desktop(self,child):
        from contextlib import ExitStack
        from types import SimpleNamespace
        stage=PickNode('','window',[0,0,1280,800],child)
        app=FakeNode('cinnamon','application',None,children=[stage])
        stack=ExitStack()
        stack.enter_context(patch.dict(sys.modules,pyatspi=SimpleNamespace(DESKTOP_COORDS=0,STATE_SHOWING='showing')))
        stack.enter_context(patch.object(probe,'desktop_root',return_value=[app]))
        return stack

    def test_banner_over_a_client_point_is_reported(self):
        banner=PickNode('','panel',[781,10,479,138],PickNode('','notification',[781,10,479,138],PickNode('Upload complete','label',[827,31,392,16])))
        with self.desktop(PickNode('','panel',[0,0,1280,800],banner)):
            cover=probe.shell_cover((1000,40),'cinnamon*')
        self.assertIn('notification',cover);self.assertIn("'Upload complete'",cover)

    def test_x11_guard_refuses_input_under_shell_chrome(self):
        target={'x':0,'y':0,'width':900,'height':600,'pid':7,'window_id':'10'}
        with patch.object(probe,'shell_cover',return_value='cinnamon notification at [781, 10, 479, 138]'):
            result=probe.x11_foreground({'geometry':target,'point':[850,140],'shell_cover':'cinnamon*'})
        self.assertFalse(result['ok']);self.assertIn('notification',result['obscuring_window'])


class LockedProbe(unittest.TestCase):
    def test_raising_probe_forces_the_lock_heartbeat(self):
        from tools.lab.surface_driver.target import Target, probe_mutates
        self.assertTrue(probe_mutates('foreground',{'raise':True}))
        self.assertFalse(probe_mutates('foreground',{'raise':False}))
        self.assertFalse(probe_mutates('accessible',{'raise':True}))
        target=Target.__new__(Target)
        calls=[];target.heartbeat=lambda force=False:calls.append(force)
        target._probe_failed=True
        for name,query in (('foreground',{'raise':True}),('geometry',{})):
            with self.assertRaises(Exception):
                target.probe(name,query,'source')
        self.assertEqual(calls,[True,False])


WITNESS={'kind':'gnome-lab-witness','shell_application':'gnome-shell*'}
FRAMES={'windows':[{'id':11,'title':'Edit image — put.gd','pid':50,'wm_class':'putgd','type':0,'frame':[224,70,900,657],
                    'focus':True,'minimized':False,'stack':3,'transient_for':None},
                   {'id':12,'title':'','pid':50,'wm_class':'putgd','type':9,'frame':[700,400,229,190],'focus':False,
                    'minimized':False,'stack':4,'transient_for':11}],'monitors':[{'rect':[0,0,1280,800],'scale':1}]}


class WaylandCoordinates(unittest.TestCase):
    def test_witness_foreground_names_the_panel_or_other_window(self):
        target={'window_id':11,'pid':50}
        with patch.dict('os.environ',{'XDG_SESSION_TYPE':'wayland'}):
            with patch.object(probe,'compositor_pick',return_value={'window':FRAMES['windows'][0],'chain':[]}):
                self.assertTrue(probe.foreground({'geometry':target,'point':[300,300],'compositor':WITNESS})['ok'])
            with patch.object(probe,'compositor_pick',return_value={'window':None,'chain':[{'name':'panel'},{'name':'panelBox'}]}):
                result=probe.foreground({'geometry':target,'point':[300,5],'compositor':WITNESS})
            self.assertFalse(result['ok']);self.assertEqual(result['obscuring_window'],'shell panel')
            other=dict(FRAMES['windows'][0],id=99,title='Core 2a obstruction',pid=77)
            with patch.object(probe,'compositor_pick',return_value={'window':other,'chain':[]}):
                self.assertEqual(probe.foreground({'geometry':target,'point':[300,300],'compositor':WITNESS})['obscuring_window'],'Core 2a obstruction')
            with patch.object(probe,'compositor_windows',return_value={'windows':[dict(other,focus=True),dict(FRAMES['windows'][0],focus=False)]}):
                self.assertFalse(probe.foreground({'geometry':target,'compositor':WITNESS})['ok'])

    def test_wayland_raise_activates_then_requires_compositor_focus(self):
        target={'window_id':11,'pid':50}
        states=iter([{'windows':[dict(FRAMES['windows'][0],focus=False)]}]+[{'windows':[FRAMES['windows'][0]]}]*3)
        with patch.dict('os.environ',{'XDG_SESSION_TYPE':'wayland'}),\
             patch.object(probe,'compositor_activate',return_value=True) as activate,\
             patch.object(probe,'compositor_windows',side_effect=lambda _:next(states)),patch.object(probe.time,'sleep'):
            self.assertTrue(probe.foreground({'geometry':target,'compositor':WITNESS,'raise':True})['ok'])
        activate.assert_called_once_with(WITNESS,11)


class StartupFocus(unittest.TestCase):
    """#750: right after mapping, _NET_ACTIVE_WINDOW can still be 0."""
    editor={'x':50,'y':50,'width':900,'height':620,'pid':7,'window_id':'10'}

    def settle(self,actives,owners):
        reads=iter(actives);calls=[]
        def run(*args):
            if args[:2]==('xdotool','getwindowpid'):
                if owners.get(args[2]) is None:raise probe.subprocess.CalledProcessError(1,args)
                return str(owners[args[2]])
            return ''
        with patch.object(probe,'x11_active',side_effect=lambda:next(reads)),patch.object(probe,'run',side_effect=run),\
             patch.object(probe.subprocess,'run',side_effect=lambda args,**kw:calls.append(args)),patch.object(probe.time,'sleep'):
            return probe.x11_settle(self.editor),calls

    def test_a_foreign_active_window_is_never_displaced(self):
        ok,calls=self.settle(['30'],{'30':99})
        self.assertFalse(ok);self.assertEqual(calls,[])


if __name__=='__main__':
    unittest.main()
