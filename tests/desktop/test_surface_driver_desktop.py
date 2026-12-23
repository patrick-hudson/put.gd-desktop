#!/usr/bin/env python3
"""Desktop observation contracts (menus, notifications, occlusion, Wayland geometry).

Fast host tests: no app, desktop, credentials, network or VM required.
"""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT))
from tools.lab.surface_driver import probe
from tools.lab.surface_driver.api import RecipeBlocked
from tools.lab.surface_driver.context import DriverContext, parse_notifications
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


class ClipboardComparison(unittest.TestCase):
    """The real script, with a wl-paste that answers as version 2.2.1 did in a Kubuntu guest."""
    def matches(self, answer, desktop='kubuntu-kde-wayland'):
        ctx, directory = context(desktop)
        self.addCleanup(directory.cleanup)
        tool = Path(directory.name) / ('wl-paste' if 'wayland' in desktop else 'xclip')
        if answer is not None:
            tool.write_text('#!/bin/sh\n' + answer)
            tool.chmod(0o755)
        (Path(directory.name) / 'python3').symlink_to(sys.executable)

        def shell(script, timeout=None):
            done = subprocess.run(['/bin/sh', '-c', script.replace('timeout=5)', 'timeout=1)')], env={'PATH': directory.name}, capture_output=True, text=True)
            return {'returncode': done.returncode, 'stdout': done.stdout, 'stderr': done.stderr}
        ctx.shell = shell
        return ctx.clipboard_matches('the text')

    def test_text_is_compared_and_a_clipboard_without_text_is_a_no(self):
        self.assertTrue(self.matches('printf "the text"'))
        self.assertFalse(self.matches('printf "other text"'))
        self.assertFalse(self.matches('echo "Nothing is copied" >&2; exit 1'))
        self.assertFalse(self.matches("""echo 'Clipboard content is not available as requested type "text"' >&2
echo 'Use "wl-paste --list-types" to view available types.' >&2; exit 1"""))
        self.assertFalse(self.matches('echo "Error: target STRING not available" >&2; exit 1', 'mint-cinnamon-x11'))

    def test_the_reason_has_what_the_program_said_and_nothing_from_the_clipboard(self):
        for answer, reason in (('echo "Failed to connect to a Wayland server" >&2; exit 1', 'wl-paste: Failed to connect to a Wayland server'),
                               ('printf secret; echo broken >&2; exit 1', 'wl-paste: broken'),
                               ('exec /bin/sleep 9', 'wl-paste: TimeoutExpired'), (None, 'wl-paste: FileNotFoundError')):
            with self.subTest(reason), self.assertRaises(RecipeBlocked) as blocked:
                self.matches(answer)
            self.assertTrue(str(blocked.exception).endswith(reason), blocked.exception)
            self.assertNotIn('secret', str(blocked.exception))

    def test_what_a_check_copies_is_always_offered_as_text(self):
        for desktop in ('kubuntu-kde-wayland', 'ubuntu-gnome-wayland'):
            self.assertIn('--type text/plain', load_profile(desktop)['settings']['clipboard_write_command'])


class BetweenChecks(unittest.TestCase):
    def test_what_one_check_left_out_is_forgotten_before_the_next(self):
        ctx,directory=context()
        self.addCleanup(directory.cleanup)
        ctx._missed,ctx._told=['the row is there'],object()
        ctx.begin(None)
        self.assertIsNone(ctx._missed)
        self.assertIsNone(ctx._told)


class WindowsByTitle(unittest.TestCase):
    """A check asks for a window by its title on X11 and on Wayland alike."""
    ROWS=[dict(row('Album \u2014 put.gd','frame'),ancestors=[]),dict(row('Edit image \u2014 put.gd','frame'),ancestors=[]),dict(row('Album','push button'),ancestors=[{'role':'frame'}])]

    def test_wayland_compares_the_title_with_the_names(self):
        asked=[]
        def accessible(query,toplevel=False,title=None):
            self.assertFalse(set(query)-probe.QUERY_KEYS)
            asked.append(query)
            return self.ROWS
        with patch.dict(probe.os.environ,XDG_SESSION_TYPE='wayland'),patch.object(probe,'accessible',accessible):
            found=lambda **query:[r['name'] for r in probe.windows({'owned':True,**query})]
            self.assertEqual(found(title=r'^album\b'),[self.ROWS[0]['name']])
            self.assertEqual(found(title=r'^image'),[])
            self.assertEqual(asked[-1],{'owned':True,'visible':True,'showing':True})
            self.assertEqual(found(title='Edit image*',minimized=False),[self.ROWS[1]['name']])
            found(title='.*',include_hidden=True)
            self.assertEqual(asked[-1],{'owned':True})
            self.assertEqual(len(found(name='*',visible=True)),2)       # without a title the query goes on as it is
            self.assertEqual(asked[-1],{'owned':True,'name':'*','visible':True})

    def test_x11_asks_the_window_manager(self):
        with patch.dict(probe.os.environ,XDG_SESSION_TYPE='x11'),patch.object(probe,'x11_windows',lambda query:[query]):
            self.assertEqual(probe.windows({'title':'^Album'}),[{'title':'^Album'}])


class RowsRead(unittest.TestCase):
    def test_a_line_belongs_to_the_row_it_starts_in_not_to_the_menu_beside_it(self):
        from types import SimpleNamespace
        from unittest import mock
        from PIL import Image
        from tools.lab.surface_driver.recipes import tray
        menu,submenu=row('Other captures','menu',rect=(100,50,200,24)),row('Capture window','menu item',rect=(300,50,200,24))
        ctx=SimpleNamespace(target=SimpleNamespace(capture_image=lambda head:Image.new('RGB',(800,600))))
        lines=[{'text':'Other captures','rect':[20,5,90,12]},{'text':'Capture monitor','rect':[220,5,90,12]}]
        with mock.patch.object(tray,'_ocr',lambda *_:lines):
            self.assertEqual([n['name'] for n in tray._rows_drawn(ctx,'Capture monitor',[menu,submenu])],['Capture window'])
            self.assertEqual([n['name'] for n in tray._rows_drawn(ctx,'Other captures',[menu,submenu])],['Other captures'])


class Banners(unittest.TestCase):
    def test_banners_can_be_turned_on_before_the_check_has_any_fixture(self):
        from tools.lab.surface_driver.recipes import outcomes, tray
        ctx,directory=context('ubuntu-gnome-wayland')
        self.addCleanup(directory.cleanup)
        self.assertFalse(hasattr(ctx,'_fixture_manager'))
        with patch('tools.lab.surface_driver.fixtures.FixtureManager.get') as get,patch.object(outcomes,'_show_banners') as show,\
                patch.object(ctx,'call',return_value={'operationsReady':True}) as asked:
            tray._banners_on(ctx)
        get.assert_called_once_with('app-profile')
        show.assert_called_once_with(ctx,ctx._fixture_manager.scope)
        asked.assert_called_once_with('ui.snapshot')      # put.gd has started before the check uploads something

    def gone(self,answers,cross=()):
        """Take a banner away; ANSWERS says at each look whether the desktop still shows it, until its CROSS is clicked. Returns what the pointer did."""
        from types import SimpleNamespace
        from PIL import Image
        from tools.lab.surface_driver.recipes import tray
        now,moves=[0],[]
        def look(query):
            self.assertEqual(query['application'],'gnome-shell*')
            if 'role' in query:return [{'rect':list(cross)}] if cross else []
            self.assertEqual(query['name'],'*Saved locally*')
            closed=any(button=='left' for _,button in moves)
            return [dict(row(),ancestors=[{'role':'notification','rect':[200,0,400,100]}])] if not closed and answers.pop(0) else []
        def blocked(reason):raise RecipeBlocked(reason)
        ctx=SimpleNamespace(profile=load_profile('ubuntu-gnome-wayland'),clear_screen=lambda:None,accessible=look,blocked=blocked,
                            notifications=lambda:[{'summary':'Saved locally'}],click_drawn=lambda *a,button='left':moves.append((a[:2],button)),
                            target=SimpleNamespace(capture_image=lambda head:Image.new('RGB',(800,600))))
        with patch.object(tray,'time',SimpleNamespace(monotonic=lambda:now[0],sleep=lambda s:now.__setitem__(0,now[0]+s))):
            tray._banners_gone(ctx)
        return moves

    def test_a_banner_the_desktop_keeps_goes_after_the_pointer_moved(self):
        self.assertEqual(self.gone([False]),[])
        self.assertEqual(self.gone([True,True,False]),[((420,560),None),((400,560),None)])

    def test_a_warning_stays_until_it_is_closed_by_hand(self):
        moves=self.gone([True]*100,[560,12,24,24])
        self.assertEqual([move for move in moves if move[1]],[((572,24),'left')])

    def test_a_red_run_whose_banner_stays_could_not_do_its_work(self):
        with self.assertRaisesRegex(RecipeBlocked,'still shows the banner'):
            self.gone([True]*100)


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
        with patch.object(probe.subprocess, 'run', return_value=SimpleNamespace(stdout='', stderr='')), \
             patch.object(probe, 'run', side_effect=run), patch.object(probe, 'owned', return_value=True), \
             patch.object(probe, 'native_capture_process', return_value=True):
            query = {'selector_screens': [[410,354,460,292]]}
            self.assertEqual(probe.x11_windows(query)[0]['name'], '')
            info = probe.xwininfo('60817415')
            with patch.object(probe, 'xwininfo', return_value=dict(info, viewable=False)):
                self.assertEqual(probe.x11_windows(query), [])
            with patch.object(probe, 'owned', return_value=False):
                self.assertEqual(probe.x11_windows(query), [])


    def test_a_menu_that_closes_during_the_search_does_not_hide_the_other_windows(self):
        from types import SimpleNamespace
        broken = SimpleNamespace(stdout='', stderr='X Error of failed request:  BadWindow (invalid Window parameter)')
        answers = lambda *wid: {'xprop': '', 'xwininfo': XWININFO % 'no'}.get(wid[0]) or {'getwindowpid': '7', 'getwindowname': 'put.gd'}.get(wid[1], '')
        with patch.object(probe, 'run', side_effect=answers), patch.object(probe, 'owned', return_value=True), patch.object(probe.time, 'sleep'):
            with patch.object(probe.subprocess, 'run', side_effect=[broken, SimpleNamespace(stdout='20', stderr='')]):
                self.assertEqual([w['name'] for w in probe.x11_windows({'title': 'put.gd'})], ['put.gd'])
            with patch.object(probe.subprocess, 'run', side_effect=[SimpleNamespace(stdout='', stderr='')]):
                self.assertEqual(probe.x11_windows({'title': 'put.gd'}), [])
            # A list that never comes out whole is no list, and a search that hangs ends.
            with patch.object(probe.subprocess, 'run', return_value=broken) as search, self.assertRaisesRegex(RuntimeError, 'not complete'):
                probe.x11_windows({'title': 'put.gd'})
            self.assertEqual([call.kwargs['timeout'] for call in search.call_args_list], [5] * 4)


class HiddenPanel(unittest.TestCase):
    PANEL="cinnamon panel at [0, 1040, 1920, 40]"
    PAGE=('_NET_WM_STATE_FULLSCREEN',(0,0,1920,1080))
    LARGE=('_NET_WM_STATE_MAXIMIZED_VERT, _NET_WM_STATE_MAXIMIZED_HORZ',(0,0,1920,1040))

    def hidden(self,*windows,cover=PANEL):
        """WINDOWS from the back to the front, as X11 lists them: state, place and, if it isn't a normal one, kind."""
        told={hex(n):w for n,w in enumerate(windows,1)}
        info=lambda wid:dict(zip(('x','y','width','height'),told[wid][1]),viewable=True)
        with patch.object(probe,'run',return_value=' '.join(told)),patch.object(probe,'xprop',side_effect=lambda wid,name:told[wid][0] if name=='_NET_WM_STATE' else (*told[wid],'_NET_WM_WINDOW_TYPE_NORMAL')[2]),\
             patch.object(probe,'xwininfo',side_effect=info):
            return probe.hidden_panel(cover)

    def test_a_normal_window_in_front_of_the_full_screen_one_brings_it_back(self):
        self.assertTrue(self.hidden(self.PAGE))
        self.assertTrue(self.hidden(self.LARGE,self.PAGE))
        self.assertTrue(self.hidden(('',(300,200,800,600)),self.PAGE))
        self.assertFalse(self.hidden(self.PAGE,('',(300,200,800,600))))
        self.assertFalse(self.hidden(self.PAGE,('',(300,200,800,600),'')))      # it names no kind
        self.assertTrue(self.hidden(self.PAGE,('',(300,200,60,20))))
        self.assertTrue(self.hidden(self.PAGE,('_NET_WM_STATE_ABOVE',(300,200,800,600))))
        self.assertTrue(self.hidden(self.PAGE,('',(300,200,800,600),'_NET_WM_WINDOW_TYPE_DIALOG')))
        self.assertFalse(self.hidden(self.PAGE,self.LARGE))
        self.assertTrue(self.hidden(self.PAGE,(self.LARGE[0],(1920,0,1920,1080))))     # on the other monitor
        self.assertFalse(self.hidden(self.LARGE))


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


class DimmedPanel(unittest.TestCase):
    def test_a_click_goes_through_a_dim_strip_but_not_through_the_selector_or_the_bar(self):
        window=lambda name,frame,**more:{'wm_class':name,'frame':frame,'output':[0,0,1920,1080],'focus':False,'minimized':False,'desktop':False,**more}
        panel=window('plasmashell',[0,1036,1920,44])
        for over,on_top in (([0,700,1920,380],'plasmashell'),([0,0,1920,1080],'putgd-record'),([600,1030,830,50],'putgd-record')):
            with patch.object(probe,'kwin_windows',return_value={'windows':[panel,window('putgd-record',over)]}):
                self.assertEqual(probe.kwin_pick((900,1050))['window']['wm_class'],on_top,over)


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

    def test_a_row_listed_twice_in_one_place_is_one_row_and_two_places_are_refused(self):
        ctx,directory=context();self.addCleanup(directory.cleanup)
        row={'name':'Edit','role':'menu item','pid':8,'enabled':True,'rect':[10,10,80,20]}
        clicked=[]
        ctx._desktop_guard=lambda *node,**options:None
        ctx._pointer_click=lambda x,y,*more,**options:clicked.append((x,y))
        ctx.accessible=lambda query:[dict(row),dict(row)]
        ctx.click_accessible({'application':'plasmashell','name':'Edit'})
        self.assertEqual(clicked,[(50,20)])
        ctx.accessible=lambda query:[dict(row),dict(row,rect=[10,40,80,20])]
        with self.assertRaisesRegex(RecipeBlocked,'missing or ambiguous'):
            ctx.click_accessible({'application':'plasmashell','name':'Edit'})
        self.assertEqual(len(clicked),1)

    def test_an_entry_of_put_gds_own_menu_is_hovered_under_its_windows_guard(self):
        ctx,directory=context();self.addCleanup(directory.cleanup)
        entry={'name':'Capture delay: none','role':'menu item','pid':8,'enabled':True,'rect':[10,10,80,20],
               'coordinate_space':'desktop','popup':{'pid':8,'rect':[0,0,200,300]}}
        asked,moved=[],[]
        ctx._current_window='history'
        ctx.accessible=lambda query:[entry]
        ctx.geometry=lambda window:{'pid':8,'x':0,'y':0,'width':900,'height':700}
        ctx._dimensions=lambda head:(1920,1080)
        ctx._guard=lambda **query:asked.append(query)
        ctx.target.pointer=lambda *point,**options:moved.append(point)
        ctx.hover_accessible({'owned':True,'pid':8,'name':'Capture delay*'})
        self.assertEqual((asked[0]['window'],asked[0]['point'],asked[0]['popup']),('history',(50,20),entry['popup']))
        # The first only brings the pointer into the menu, and Qt takes no notice of the next one: on Plasma two were not enough.
        self.assertEqual(moved,[(44,20,1920,1080),(47,20,1920,1080),(50,20,1920,1080)])
        ctx.geometry=lambda window:{'pid':9,'x':0,'y':0,'width':900,'height':700}
        with self.assertRaisesRegex(RecipeBlocked,'no verified point'):
            ctx.hover_accessible({'owned':True,'pid':8,'name':'Capture delay*'})
        self.assertEqual(len(moved),3)


def notify(sender,serial,app='put.gd',summary='Done'):
    return (f'method call time=1.0 sender={sender} -> destination=:1.10 serial={serial} path=/org/freedesktop/Notifications; '
            f'interface=org.freedesktop.Notifications; member=Notify\n   string "{app}"\n   uint32 0\n   string "putgd"\n'
            f'   string "{summary}"\n   string "Body"\n')


def reply(destination,serial,identity):
    return f'method return time=1.1 sender=:1.10 -> destination={destination} serial=90 reply_serial={serial}\n   uint32 {identity}\n'


def signal(member,identity,sender=':1.10'):
    return (f'signal time=1.2 sender={sender} -> destination=(null destination) serial=91 path=/org/freedesktop/Notifications; '
            f'interface=org.freedesktop.Notifications; member={member}\n   uint32 {identity}\n   string "default"\n')


def close(identity,sender):
    return (f'method call time=1.15 sender={sender} -> destination=org.freedesktop.Notifications serial=8 path=/org/freedesktop/Notifications; '
            f'interface=org.freedesktop.Notifications; member=CloseNotification\n   uint32 {identity}\n')


def closed(identity,reason):
    return signal('NotificationClosed',identity).replace('string "default"',f'uint32 {reason}')


class NotificationPrivacy(unittest.TestCase):
    def setUp(self):
        self.filter=probe.NotificationFilter(':1.10',lambda sender:sender==':1.42')

    def test_only_private_family_traffic_is_kept(self):
        kept=[b for b in (notify(':1.42',7),reply(':1.42',7,5),signal('ActionInvoked',5),signal('NotificationClosed',5))
              if self.filter.keep(b)]
        self.assertEqual(len(kept),4)

    def test_a_click_says_whether_a_token_came_before_it_and_never_which(self):
        """Debian and Budgie, 2026-12-23: the browser stayed behind after a click, and nothing kept said whether the desktop had sent the token."""
        def click(*blocks):
            kept=''.join(b for b in (notify(':1.42',7),reply(':1.42',7,5),*blocks) if self.filter.keep(b))
            rows=parse_notifications(kept)
            self.assertNotIn('made-up',repr(rows))
            return [event['activation_token'] for event in rows[0]['action_events']]
        token=signal('ActivationToken',5).replace('"default"','"made-up"')
        clicked=signal('ActionInvoked',5)
        self.assertEqual(click(token,clicked),[True])
        self.assertEqual(click(clicked),[False])
        self.assertEqual(click(clicked,token),[False])      # put.gd has opened the link by then
        self.assertEqual(click(token,clicked,clicked),[True,False])     # a token is for one click
        self.assertEqual(click(token.replace('made-up',''),clicked),[False])
        self.assertEqual(click(token.replace('uint32 5','uint32 6'),clicked),[False])

    def test_other_applications_never_reach_the_log(self):
        # Another client's Notify (even if it calls itself put.gd), its reply,
        # and the server's broadcast signals for its ID are all dropped.
        for block in (notify(':1.77',3),notify(':1.77',4,app='Software Updater'),reply(':1.77',3,9),
                      signal('ActionInvoked',9),signal('NotificationClosed',9),
                      reply(':1.42',99,6),signal('ActionInvoked',5,sender=':1.55')):
            self.assertFalse(self.filter.keep(block),block)

    def test_who_asked_to_close_a_notification(self):
        blocks=[notify(':1.42',7),reply(':1.42',7,5),close(5,':1.42'),closed(5,3),close(5,':1.77'),close(6,':1.42'),close(9,':1.77')]
        kept=[b for b in blocks if self.filter.keep(b)]
        self.assertEqual(kept,blocks[:5])      # also one that comes after the answer; none about another program's
        row,=parse_notifications(''.join(kept))
        self.assertEqual(row['close_calls'],[{'sender':':1.42','at':1.15},{'sender':':1.77','at':1.15}])

    def test_only_a_banner_that_put_gd_closed_or_replaced_itself_says_so(self):
        # The reason is 3 for each program that asks, also for the lab's own tools, which run in the same private family.
        self.filter=probe.NotificationFilter(':1.10',lambda sender:sender in (':1.42',':1.50'))
        def end(*blocks):
            text=''.join(b for b in (notify(':1.42',7),reply(':1.42',7,5),*blocks) if self.filter.keep(b))
            return parse_notifications(text)[0]['closed']
        self.assertEqual(end(close(5,':1.42'),closed(5,3)),{'reason':3,'at':1.2,'by':'put.gd'})
        self.assertEqual(end(close(5,':1.50'),closed(5,3)),{'reason':3,'at':1.2})
        self.assertEqual(end(close(6,':1.42'),closed(5,3)),{'reason':3,'at':1.2})
        self.assertEqual(end(close(5,':1.42'),closed(5,1)),{'reason':1,'at':1.2})      # its time was up just then
        again=notify(':1.42',8),reply(':1.42',8,5)
        self.assertEqual(end(*again),{'reason':'replaced','at':1.1})
        self.assertEqual(end(again[0].replace('uint32 0','uint32 5'),again[1]),{'reason':'replaced','at':1.1,'by':'put.gd'})
        self.assertFalse(self.filter.keep(close(9,':1.42')))

    def test_monitor_keeps_bodies_in_memory_never_a_file(self):
        import inspect
        source=inspect.getsource(probe.notification_monitor)
        import re
        self.assertIsNone(re.search(r'(?<![P.])open\(|os\.open\(|os\.write\(',source))
        self.assertIn('deque(',source)
        self.assertIn('popup_watch',source)
        self.assertIn('NotificationFilter',source)
        self.assertIn("member='CloseNotification'",source)      # or nobody knows that put.gd closed a banner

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


class SettingsAfterAQuestion(unittest.TestCase):
    """On Mint a control of Settings is found by its spoken name and clicked at its place."""

    def test_a_question_that_has_closed_is_no_longer_the_target_of_the_click(self):
        from tools.lab.surface_driver.recipes import settings_input
        geometry = {"x": 0, "y": 0, "width": 800, "height": 600, "pid": 7}
        rows = [{"pid": 7, "name": "Reset", "role": "push button", "enabled": True, "rect": [300, 200, 90, 30]}]
        steps = []
        ctx = Mock()
        ctx.profile = {"session": "x11", "settings": {"foreground_script": "x", "viewport_insets": [0, 0],
                                                      "live_controls": {"reset": {"name": "Reset", "role": "push button"}}}}
        ctx.focus.side_effect = lambda window, **_: steps.append(window)
        ctx.click_at.side_effect = lambda x, y: steps.append((x, y))
        with patch.object(settings_input, "live_geometry", return_value=geometry), patch.object(settings_input, "controls", return_value=rows), \
                patch.object(settings_input, "observe", return_value={"pid": 7, "x": 330, "y": 215}):
            settings_input.click(ctx, "reset")
        self.assertEqual(steps, ["settings", (330, 215)])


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
