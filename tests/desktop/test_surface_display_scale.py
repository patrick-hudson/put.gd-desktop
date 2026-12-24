#!/usr/bin/env python3
"""The display's scale is set each desktop's own way, and everything is put back as it was."""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import RecipeBlocked  # noqa: E402
from tools.lab.surface_driver.fixtures import scroll as scroll_fixture  # noqa: E402

# A program or module in front of the real ones keeps what the desktop is set to in one file, and what it was told in another.
SHARED = '''import json,os,sys
from pathlib import Path
HERE=Path(os.environ['DESK'])
def desk():return json.loads((HERE/'desk').read_text())
def put(value):(HERE/'desk').write_text(json.dumps(value))
def told(*words):
 with (HERE/'told').open('a') as f:f.write(json.dumps(words)+chr(10))
'''
KSCREEN = SHARED + '''now=desk()
if sys.argv[1:]==['-j']:print(json.dumps({'outputs':now}))
else:
 told(*sys.argv[1:]);_,name,_,value=sys.argv[1].split('.',3)
 for one in now:
  if one['name']==name:one['scale']=float(value)
 put(now)
'''
HYPRCTL = SHARED + '''if not desk():sys.exit('no Hyprland here')
if sys.argv[1:]==['-i','0','-j','monitors']:print(json.dumps(desk()))
else:
 lua=sys.argv[4];told(lua);now=desk();one=now[0]
 mode=lua.split('mode = "')[1].split('"')[0]
 if not mode.startswith('modeline') and not any(m.split('@')[0]==mode.split('@')[0] for m in one['availableModes']):one.update(width=1024,height=768)
 one['scale']=float(lua.split('scale = ')[1].split(',')[0]);put(now);print('ok')
'''
GI = SHARED + '''from types import SimpleNamespace as N
class Error(Exception):
 message='refused'
class Variant:
 def __init__(self,kind,value):self.value=value
 def unpack(self):return self.value
class Bus:
 def call_sync(self,name,path,interface,method,arguments,*_):
  now=desk()
  gone=now.pop('gone',False)
  if gone:put(now)
  if method=='NameHasOwner':return Variant('',(arguments.value[0]==now['bus'],))
  if method=='GetCurrentState':
   on=now['switch'] in (now['features'] or []) or not now['switch']
   able=[1.0,1.25,1.4953271,2.0] if on and now.get('odd') else [1.0,1.25,1.5,2.0] if on else [1.0,2.0]
   mode=('1920x1080@60',1920,1080,60.0,1.0,able,{'is-current':True})
   if gone:return Variant('',(now['serial'],[],[],{}))
   return Variant('',(now['serial'],[(('HDMI-1','a','b','c'),[mode],{})],[(0,0,now['scale'],0,True,[('HDMI-1','a','b','c')],{})],{'layout-mode':3 if on else 2}))
  serial,once,logical,_=arguments.value
  if now.pop('restless',False):now['serial']+=1;put(now)
  if serial!=now['serial']:raise Error()
  told('apply',once,logical[0][2]);now.update(scale=logical[0][2],serial=serial+1);put(now)
  return Variant('',())
class Settings:
 @staticmethod
 def new(schema):return Settings()
 @staticmethod
 def sync():pass
 def get_user_value(self,key):v=desk()['features'];return None if v is None else Variant('as',v)
 def get_strv(self,key):return desk()['features'] or []
 def _set(self,value):told('features',value);put({**desk(),'features':value,'gone':True})
 def set_strv(self,key,value):self._set(value)
 def reset(self,key):self._set(None)
GLib=N(Variant=Variant,Error=Error)
Gio=N(BusType=N(SESSION=1),DBusCallFlags=N(NONE=0),bus_get_sync=lambda _:Bus(),Settings=Settings,
 SettingsSchemaSource=N(get_default=lambda:N(lookup=lambda schema,_:N(has_key=lambda key:bool(desk()['switch'])))))
'''
HYPR = dict(name='HDMI-A-2', scale=1, width=1920, height=1080, refreshRate=59.797, x=0, y=0, transform=0)
GNOME = dict(bus='org.gnome.Mutter.DisplayConfig', switch='scale-monitor-framebuffer', features=None, scale=1.0, serial=2)


class DisplayScale(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.timers, self.stopped, self.last = [], [], None

    def desktop(self, state, **programs):
        (self.folder / 'desk').write_text(json.dumps(state))
        for name, text in programs.items():
            path = self.folder / ('gi/repository.py' if name == 'gi' else name.replace('_', '-'))
            path.parent.mkdir(exist_ok=True)
            path.write_text(text if name == 'gi' else '#!' + sys.executable + '\n' + text)
            path.chmod(0o755)
        if 'gi' not in programs:        # no desktop of this machine may answer instead
            (self.folder / 'gi.py').write_text('raise ImportError\n')
        else:
            (self.folder / 'gi/__init__.py').write_text('')
        # Only these are to be found: the machine that runs this may have the real kscreen-doctor.
        (self.folder / 'python3').write_text('#!/bin/sh\nexec %s "$@"\n' % sys.executable)
        (self.folder / 'python3').chmod(0o755)
        self.resized = []
        return SimpleNamespace(shell=self.shell, target=SimpleNamespace(screen_resized=lambda: self.resized.append(self.desk())))

    def shell(self, script, cleanup=False):
        if 'systemd-run' in script:
            self.timers.append(script[script.index('python3 -c'):])
            return {'returncode': 0, 'stdout': ''}
        if 'systemctl' in script:
            self.stopped.append(script)
            return {'returncode': 0, 'stdout': ''}
        env = {'PATH': str(self.folder), 'PYTHONPATH': str(self.folder), 'DESK': str(self.folder),
               'XDG_RUNTIME_DIR': str(self.folder), 'PIPEWIRE_RUNTIME_DIR': str(self.folder)}
        done = subprocess.run(['/bin/sh', '-s'], input=script, env=env, capture_output=True, text=True)
        self.last = done.stderr
        return {'returncode': done.returncode, 'stdout': done.stdout}

    def page(self, ctx):
        fixture = scroll_fixture.Scroll.__new__(scroll_fixture.Scroll)
        self.ends = []
        fixture.ctx, fixture.scaled = ctx, False
        fixture.scope = SimpleNamespace(token='x' * 12, defer=lambda label, do, **_: self.ends.append(do))
        return fixture

    def told(self):
        path = self.folder / 'told'
        return [json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []

    def desk(self):
        return json.loads((self.folder / 'desk').read_text())

    def through(self, ctx, by_timer=False):
        page = self.page(ctx)
        with patch.object(scroll_fixture.time, 'sleep'):
            for scale in (1.25, 1.5):
                page.scale(scale)
                now = self.desk()
                self.assertAlmostEqual((now if isinstance(now, dict) else now[-1])['scale'], scale, 2)
        self.assertEqual((len(self.timers), len(self.ends), self.stopped), (1, 1, []))
        self.assertEqual([round((now if isinstance(now, dict) else now[-1])['scale'], 2) for now in self.resized], [1.25, 1.5])   # told after each change
        if by_timer:
            self.shell(self.timers[0])
        else:
            self.ends[0]()
            self.assertEqual(len(self.stopped), 1)

    def test_gnome_and_cinnamon_get_their_switch_first_and_lose_it_again(self):
        for by_timer in (False, True):
            for kind in (GNOME, {**GNOME, 'features': ['another']},
                         {**GNOME, 'bus': 'org.cinnamon.Muffin.DisplayConfig', 'switch': 'x11-randr-fractional-scaling'}):
                with self.subTest(kind=kind, by_timer=by_timer):
                    self.setUp()
                    self.through(self.desktop(kind, gi=GI), by_timer)
                    self.assertEqual({**self.desk(), 'serial': 2}, kind)
                    self.assertEqual(self.told(), [['features', [*(kind['features'] or []), kind['switch']]], ['apply', 1, 1.25], ['apply', 1, 1.5],
                                                   ['apply', 1, 1.0], ['features', kind['features']]])

    def test_a_gnome_without_that_switch_only_gets_the_scale(self):
        self.through(self.desktop({**GNOME, 'switch': ''}, gi=GI))
        self.assertEqual(self.told(), [['apply', 1, 1.25], ['apply', 1, 1.5], ['apply', 1, 1.0]])

    def test_a_compositor_that_moved_on_is_asked_again(self):
        self.through(self.desktop({**GNOME, 'switch': '', 'restless': True}, gi=GI))
        self.assertEqual(self.desk()['scale'], 1)

    def test_a_scale_that_is_not_on_offer_is_said_and_no_other_is_taken(self):
        page = self.page(self.desktop({**GNOME, 'odd': True}, gi=GI))
        with patch.object(scroll_fixture.time, 'sleep'):
            page.scale(1.25)
            with self.assertRaisesRegex(RecipeBlocked, r'can have 1, 1\.25, 1\.49533, 2 here, and not 1\.5'):
                page.scale(1.5)
        self.ends[0]()
        self.assertEqual({**self.desk(), 'serial': 2}, {**GNOME, 'odd': True})

    def test_hyprland_keeps_the_size_it_has(self):
        for modes, words in ((['1024x768@60.00Hz'], 'mode = "modeline 148.5 '), (['1920x1080@60.00Hz'], 'mode = "1920x1080@59.80"')):
            with self.subTest(modes=modes):
                self.setUp()
                before = [{**HYPR, 'availableModes': modes}]
                self.through(self.desktop(before, hyprctl=HYPRCTL))
                self.assertEqual(self.desk(), before)
                self.assertEqual([(words in lua, lua.split('scale = ')[1].split(',')[0]) for lua, in self.told()], [(True, '1.25'), (True, '1.5'), (True, '1')])

    def test_hyprland_is_told_nothing_where_the_size_would_be_lost(self):
        page = self.page(self.desktop([{**HYPR, 'width': 1280, 'height': 800, 'availableModes': ['1024x768@60.00Hz']}], hyprctl=HYPRCTL))
        with self.assertRaisesRegex(RecipeBlocked, 'HDMI-A-2 has 1280x800, which is not among its own sizes'):
            page.scale(1.25)
        self.assertEqual(self.told(), [])

    def test_plasma_is_set_as_before(self):
        shown = [dict(name='off', connected=True, enabled=False, scale=2), dict(name='HDMI-A-1', connected=True, enabled=True, scale=1)]
        self.through(self.desktop(shown, kscreen_doctor=KSCREEN))
        self.assertEqual(self.told(), [['output.HDMI-A-1.scale.1.25'], ['output.HDMI-A-1.scale.1.5'], ['output.HDMI-A-1.scale.1']])

    def test_hyprland_answers_for_itself_where_plasmas_program_is_there_too(self):
        """NixOS: kscreen-doctor is installed and lists no display it could set."""
        self.through(self.desktop([{**HYPR, 'availableModes': ['1920x1080@60.00Hz']}], hyprctl=HYPRCTL, kscreen_doctor=KSCREEN))

    def test_nothing_is_changed_on_two_displays_or_off_a_hundred_percent(self):
        one = dict(name='a', connected=True, enabled=True, scale=1)
        for shown, why in (([one, {**one, 'name': 'b'}], 'exactly one display'), ([{**one, 'scale': 1.5}], 'not at 100%')):
            with self.subTest(why=why), self.assertRaisesRegex(RecipeBlocked, why):
                self.setUp()
                self.page(self.desktop(shown, kscreen_doctor=KSCREEN)).scale(1.25)
            self.assertEqual((self.told(), self.timers), ([], []))

    def test_a_desktop_nobody_knows_says_so(self):
        with self.assertRaisesRegex(RecipeBlocked, 'knows no way'):
            self.page(self.desktop({})).scale(1.25)

    def test_a_display_that_does_not_go_back_is_told_and_the_timer_stays(self):
        page = self.page(self.desktop({**GNOME, 'switch': ''}, gi=GI))
        with patch.object(scroll_fixture.time, 'sleep'):
            page.scale(1.25)
        self.desktop({**GNOME, 'switch': '', 'scale': 1.25}, gi=GI.replace("raise Error()", "raise Error()\n  raise Error()"))
        with self.assertRaisesRegex(RecipeBlocked, 'did not take it'):
            self.ends[0]()
        self.assertEqual(self.stopped, [])


if __name__ == '__main__':
    unittest.main()
