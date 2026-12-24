"""A recording that lasts: two minutes of the whole screen, with sound, looked at from its beginning to its end.

The other checks record for 18 seconds at most. On a real Plasma desktop the picture of a recording stood still after 4 to 17 seconds
while its sound went on (#3745), and nothing noticed. That was a recording of the monitor itself, which put.gd-cli and the MCP helper ask
for; a region of the same size is another stream of the desktop, and that one did not stop. So there is a check for each.
It mostly stopped on a machine that was busy with something else. So the monitor is recorded beside background work, and the region on a machine
that is left alone.

A slow machine is no fault here. It shows few pictures a second, but they go on: how many there were is written down.
The picture has stopped when it stays the same for longer than a busy machine explains (clips.LOAD) while the screen went on showing new ones.
One that goes on with a new picture now and then is just as useless: that is a fault too, if the screen showed many more (FEW, MANY).
"""
from __future__ import annotations

from contextlib import contextmanager
import json
import re
import shlex
import time

from tools.lab.surface_driver.api import DriverFailed, RecipeBlocked, beside_the_failure, recipe
from tools.lab.surface_driver.clips import BITS, LOAD, RATE
from tools.lab.surface_driver.fixtures import consent, counter_pattern
from tools.lab.surface_driver.fixtures.recordings import COUNTED, _processor, _share, drawn, grade, keep_source, since_zero, viewer_away, whole_again
from . import in_turn
from .selectors import _bar_click, _call, _cancel_record, _env, _inspect, _local, _op, _result, _screen, _state

LASTS = 120                         # seconds
TONE = 240                          # it begins before the recording and has to last longer
ROUND = 2 ** BITS / RATE            # seconds after which the pattern's number begins again
FREEZES, HUSHED = 40, 80            # a red run: the pattern stops at the first of these seconds, the tone at the second
STUTTER = 5                         # beside background work a picture that goes on within so many seconds only stutters; that is written down
FEW, MANY = 20, 100                 # new pictures in ten seconds: fewer in the file than the first, at least the second on the screen
BESIDES = 20                        # the second window is drawn at least so often a second on a real desktop; 40 to 56 were seen beside the loops
IN_A_GUEST = 4                      # no more loops than this in a virtual machine: its host has other work
GOES_ON = 'the picture of a two-minute recording goes on to its end'
SOUNDS = 'the sound of a two-minute recording goes on to its end'

# Around the numbered pattern, 1280 x 720 of grey bands that move with its number, and a still edge beside the pattern. The stops came with
# a video of that size (#3745). Neither grey is dark or bright enough to be read as a part of a number.
STILL = """        area.set_halign(Gtk.Align.CENTER)
        area.set_valign(Gtk.Align.CENTER)
"""
CLIPPED = """        paint.rectangle(0, 0, 640, 320)
        paint.clip()
"""
MOVING = """        left, top = (_area.get_allocated_width() - 640) // 2, (_area.get_allocated_height() - 320) // 2
        paint.save()
        paint.rectangle(left - 320, top - 200, 1280, 720)
        paint.clip()
        box(.35, .35, .35, left - 320, top - 200, 1280, 720)
        for band in range(6):
            box(.6, .6, .6, left - 320 + band * 256 - 256 + number * 4 % 256, top - 200, 128, 720)
        box(.06, .1, .14, left - 16, top - 16, 672, 352)
        paint.restore()
        paint.translate(left, top)
"""


def more_moves(source):
    """The numbered pattern's program, SOURCE, with a drawing of the whole screen in which the pattern keeps its place."""
    for anchor, instead in ((STILL, ''), (CLIPPED, MOVING + CLIPPED)):
        if source.count(anchor) != 1:
            raise RecipeBlocked('the numbered pattern no longer has the places where the moving bands go in')
        source = source.replace(anchor, instead)
    return source


@contextmanager
def _bands():
    """The fixture that is made in here shows the pattern with the bands."""
    plain = counter_pattern.source
    counter_pattern.source = lambda: more_moves(plain())
    try:
        yield
    finally:
        counter_pattern.source = plain


# The numbers of a whole file and the level of its tone, by the functions of clips.py. Only the strip with the number is decoded: two
# minutes of the whole pattern would take 1.5 GB of memory. All times are seconds of the file.
READ = r"""
import json,sys
sys.path.insert(0,sys.argv[1])
import clips
plan=json.loads(sys.argv[2])
x,y,wide,high=plan['crop']
rows=[]
try:
    for start,length,picture in clips.video_frames(plan['path'],[x,y,wide,high*48//clips.HEIGHT]):
        picture.sy=picture.sx       # it takes the strip for the whole pattern
        rows.append((start/1000,length/1000,picture.counter()))
    if not rows:raise ValueError('it has no picture')
    sound=clips.sound(plan['path']) if plan['sound'] and clips.container(plan['path'])[4] else None
except clips.Unjudged as reason:
    print(json.dumps({'unjudged':str(reason)}));raise SystemExit
except (ValueError,IndexError,KeyError,clips.subprocess.CalledProcessError) as error:
    print(json.dumps({'broken':repr(error)[:200]}));raise SystemExit
readable=[row for row in rows if row[2] is not None]
facts={'pictures':len(rows),'unread':len(rows)-len(readable),'ends':rows[-1][0]+rows[-1][1]}
if readable:
    new=[(readable[0][0],0.0)]      # when each new number comes, and how many seconds after the first one it was on the screen
    last=readable[0][2]
    for at,_,number in readable[1:]:
        if number!=last:
            new.append((at,new[-1][1]+(number-last)%2**clips.BITS/clips.RATE));last=number
    parts=[0]*(int(facts['ends']/10)+1)
    for at,_ in new:parts[int(at/10)]+=1
    facts.update(first=readable[0][2],new=len(new),each_ten_seconds=parts,last=new[-1],began=new[0][0],
                 far=[[*a,*b] for a,b in zip(new,new[1:]) if max(b[0]-a[0],b[1]-a[1])>plan['still']])
def told(sound):
    heard=[level>.01 for level in sound['kept']]
    silent,since=[],None
    for i,one in enumerate(heard+[True]):
        if one and since is not None:silent.append([since/10,i/10]);since=None
        elif not one and since is None:since=i
    return {'seconds':round(sound['seconds'],2),'heard':sum(heard)/10,'silent':silent}
if sound:facts['sound']=told(sound)
if plan['outside']:
    import wave
    try:
        with wave.open(plan['outside']+'.wav','wb') as out,open(plan['outside'],'rb') as raw:
            out.setnchannels(1);out.setsampwidth(2);out.setframerate(48000)
            while part:=raw.read(1<<20):out.writeframes(part[:len(part)//2*2])
        facts['outside']=told(clips.sound(plan['outside']+'.wav'))
    except (OSError,ValueError,clips.subprocess.CalledProcessError):pass      # nothing was heard there, which is no word about the recording
print(json.dumps(facts))
"""


# What the recording really runs on. The libraries are those in the memory of put.gd's own recorder, not those that are installed: a
# package uses the system's, the AppImage brings some of its own. PipeWire and GStreamer have their version in the file's name.
RUNS_ON = r"""
import json,os,re,shutil,subprocess
from pathlib import Path
WANTED={'libpipewire-0.3.so':'PipeWire','libgstpipewire.so':"PipeWire's GStreamer plugin",'libgstreamer-1.0.so':'GStreamer'}
DESKTOPS=('kwin_wayland','kwin_x11','gnome-shell','cinnamon','muffin','Hyprland','labwc','budgie-wm')
def number(path):
    found=re.search(r'\.so\.0\.(\d+)\.\d+$',path.name)
    if found:return '%d.%d.%d'%(int(found[1])//1000 if path.name.startswith('libpipewire') else 1,int(found[1])//100%10 if path.name.startswith('libpipewire') else int(found[1])//100,int(found[1])%100)
    return sorted({one.decode() for one in re.findall(rb'(?<=\0)[1-9]\.\d{1,2}\.\d{1,2}(?=\0)',path.read_bytes())}) or None
def loaded(proc):
    said={}
    for line in (proc/'maps').read_text().splitlines():
        path=Path(line.split(None,5)[5]) if '/' in line else None
        for start,name in WANTED.items():
            if path and path.name.startswith(start) and name not in said:said[name]={'version':number(path),'file':re.sub(r'^/tmp/\.mount_[^/]*','the AppImage',str(path))}
    return said
facts={}
ours=Path(os.environ['XDG_DATA_HOME']).parent.resolve()      # a check's own put.gd has its data deeper in there
for proc in Path('/proc').glob('[0-9]*'):
    try:
        if proc.stat().st_uid!=os.getuid() and (proc/'comm').read_text().strip()!='kwin_wayland':continue
        name=(proc/'cmdline').read_bytes().split(b'\0')[0].decode().rsplit('/',1)[-1].removeprefix('.').removesuffix('-wrapped')    # KWin hides its exe
        if name=='putgd-record' and any(one.startswith(b'XDG_DATA_HOME=') and ours in Path(os.fsdecode(one[14:])).resolve().parents for one in (proc/'environ').read_bytes().split(b'\0')):
            facts["loaded by put.gd's recorder"]=loaded(proc)
        elif name=='pipewire' and 'PipeWire' in loaded(proc):facts["the desktop's PipeWire"]=loaded(proc)['PipeWire']['version']
        elif name in DESKTOPS and shutil.which(name):
            facts['desktop']=(subprocess.run([name,'--version'],capture_output=True,text=True,timeout=10).stdout.strip().splitlines() or [name])[0]
    except (OSError,subprocess.SubprocessError):continue
print(json.dumps(facts))
"""


# A second program with a window of its own, over the lower bands, that draws as often as the screen lets it. With another window that moved, the
# picture of a monitor stopped on the desktop of #3745 (2026-12-24). It uses X11 also on Wayland, where a window can't choose its place.
# The graphics chip draws it, as it draws a browser's; where GTK can't have that, the processor does, and its first line says so.
BESIDE = r"""
import ctypes,os,subprocess,sys,time
# The process of GNOME's shell, where the driver reads the session's environment, has no address of X11; the user's service manager has it.
if not os.environ.get('DISPLAY'):
    said=subprocess.run(['systemctl','--user','show-environment'],env={**os.environ,'XDG_RUNTIME_DIR':'/run/user/%d'%os.getuid()},capture_output=True,text=True).stdout
    os.environ.update(line.split('=',1) for line in said.splitlines() if line.startswith(('DISPLAY=','XAUTHORITY=')))
import gi
gi.require_version('Gtk','3.0');gi.require_version('Gdk','3.0')
from gi.repository import Gdk,GLib,Gtk
if Gdk.Display.get_default() is None:raise SystemExit('there is no X11 here')
import cairo
screen=Gdk.Display.get_default().get_monitor(0).get_geometry()
window=Gtk.Window(type=Gtk.WindowType.POPUP)
window.set_accept_focus(False)
wide,high=min(1280,screen.width),160
window.move(screen.x+(screen.width-wide)//2,screen.y+screen.height//2+190)      # the numbered pattern and its edge end before that
window.set_default_size(wide,high)
count=0
def bands():        # (colour, x) of what moves in the next picture
    global count
    count+=1
    if count%60==0:print(count,round(time.monotonic(),2),flush=True)
    return [((0,1,.5) if (count+one)%2 else (1,.2,.4),(count*17+one*320)%(wide-140)) for one in range(3)]
def plain(why):
    print('drawn by the processor:',why,flush=True)
    area=Gtk.DrawingArea()
    def draw(_area,paint):
        paint.set_source_rgb(.06,.1,.14);paint.paint()
        for colour,x in bands():
            paint.set_source_rgb(*colour);paint.rectangle(x,16,128,128);paint.fill()
    area.connect('draw',draw)
    return area
def by_chip():      # None if there is no OpenGL here
    try:gl=ctypes.CDLL('libGL.so.1')
    except OSError:return None
    gl.glClearColor.argtypes=[ctypes.c_float]*4;gl.glGetString.restype=ctypes.c_char_p
    area=Gtk.GLArea()
    def realize(_area):
        area.make_current()
        if area.get_error() is None:print('drawn by',(gl.glGetString(0x1F01) or b'?').decode(),flush=True)     # GL_RENDERER
    def render(_area,_context):
        scale=area.get_scale_factor()
        gl.glDisable(0x0C11);gl.glClearColor(.06,.1,.14,1);gl.glClear(0x4000)       # GL_SCISSOR_TEST, GL_COLOR_BUFFER_BIT
        gl.glEnable(0x0C11)
        for colour,x in bands():
            gl.glScissor(x*scale,16*scale,128*scale,128*scale);gl.glClearColor(*colour,1);gl.glClear(0x4000)
        gl.glDisable(0x0C11)
        return True
    area.connect('realize',realize);area.connect('render',render)
    return area
area=by_chip()
if area:
    window.add(area);area.show();area.realize()
    if error:=area.get_error():
        window.remove(area);area=plain(error.message);window.add(area)
else:
    area=plain('there is no libGL here');window.add(area)
area.add_tick_callback(lambda *_:area.queue_draw() or True)
GLib.timeout_add_seconds(int(sys.argv[1]),Gtk.main_quit)
window.show_all()
window.get_window().input_shape_combine_region(cairo.Region(),0,0)      # a click goes through it
Gtk.main()
"""


# Background work: one program that keeps one processor busy, at the lowest priority. It ends by itself, also when the check was killed.
WORK = """import sys,time
until=time.monotonic()+float(sys.argv[1])
while time.monotonic()<until:pass
"""
# The load of the machine, its processors, and the processor seconds that each of those programs has had; none for one that is gone.
MACHINE = r"""
import json,os,sys
def used(one):
    try:fields=open('/proc/%d/stat'%one['pid']).read().rsplit(') ',1)[1].split()
    except OSError:return None
    return (int(fields[11])+int(fields[12]))/os.sysconf('SC_CLK_TCK') if fields[19]==one['start'] and fields[0]!='Z' else None
print(json.dumps({'load':[round(one,1) for one in os.getloadavg()],'processors':len(os.sched_getaffinity(0)),'work':[used(one) for one in json.loads(sys.argv[1])]}))
"""


def _machine(ctx, work=()):
    reply = ctx.shell('python3 -c ' + shlex.quote(MACHINE) + ' ' + shlex.quote(json.dumps(list(work))))
    if reply['returncode']:
        ctx.blocked('the load of this machine cannot be read')
    return json.loads(reply['stdout'])


def _beside(ctx, log):
    """How often a second the second window was drawn while the two minutes lasted, and what drew it or why there is none, from its LOG."""
    said = ctx.shell('cat ' + shlex.quote(log) + """; python3 -c 'import time; print("now", time.monotonic())'""")['stdout'].strip().splitlines()
    now = float(said.pop().split()[1])
    # A line for every 60 pictures, and its complaints are in there too. One that ended or stood still halfway has fewer.
    lines = sum(now - LASTS < float(line.split()[1]) <= now for line in said if re.fullmatch(r'\d+ \d+\.\d+', line))
    return {'drawn a second': round(lines * 60 / LASTS, 1), 'it said': next((line for line in said if line.startswith('drawn by')), said[-1] if said else 'nothing')[:160]}


def _alone(window, physical):
    """Why a recording that went on says nothing: the second WINDOW, without which the picture did not stop, was missing. None if it was
    there. A virtual machine may be too slow for it, or have no X11; there it is only written down."""
    if physical and window and window['drawn a second'] < BESIDES:
        return 'the second window was not drawn, or too rarely: %s a second; it said: %s' % (window['drawn a second'], window['it said'])


def _loops(ctx, processors):
    """How many of them: one more than there are processors, so that something always has to wait."""
    return processors + 1 if ctx.target.physical else min(processors + 1, IN_A_GUEST)


@contextmanager
def _ending(ctx):
    """A list for programs that were started. All in it are stopped at the end, by their exact PIDs; one that can't be stopped is tried again
    at the end of the check, and doesn't keep the others going."""
    started = []
    try:
        yield started
    finally:
        for one in started:
            with beside_the_failure(ctx, 'whether a program of this check has ended', seconds=15):
                ctx._fixture_manager.scope.stop(one)


def _runs_on(ctx):
    reply = ctx.shell('nice python3 -c ' + shlex.quote(RUNS_ON), timeout=30)
    return {'a real desktop': bool(ctx.target.physical), **(json.loads(reply['stdout']) if not reply['returncode'] else {'unknown': (reply['stderr'] or '').strip()[-160:]})}


def _monitor(ctx):
    """The first monitor itself."""
    outputs = ctx.shell('python3 ' + shlex.quote(ctx._fixture_manager.scope.root + '/cover_player.py') + ' outputs')
    if outputs['returncode']:
        ctx.blocked('the name of the monitor cannot be read')
    name = json.loads(outputs['stdout'])['logical'][0]['names'][0]
    if name == '?':     # cover_player.py's word for it. On Wayland only GTK 4 knows the name that put.gd goes by.
        ctx.blocked("nothing here says what the monitor is called; python3 needs GTK 4 for that")
    return {'kind': 'monitor', 'identity': name}


def _region(ctx):
    """A region over the whole screen: what Record in put.gd's own windows makes."""
    return {'kind': 'region', 'rect': _screen(ctx)}


def _controls(ctx, target):
    """The recording controls for TARGET."""
    whole_again(ctx)
    offered, portal, watch = _call(ctx, 'recording.capabilities'), getattr(ctx, '_selectors_consent', None), None
    if portal:
        portal[0].initialize()
        watch = consent.start(portal[0], target=target, capabilities=offered)
    rid = _result(ctx.view('recording.prepare', {'target': target, 'format': 'mp4', 'codec': 'h264', 'fps': 30, 'audio': {'system': True}}))['recordingId']
    if portal:
        portal[1][rid] = watch
    try:
        ready = _state(ctx, rid, 'ready')
    except DriverFailed as error:
        if not str(error).endswith(': recording_unavailable'):
            raise
        # The recording has ended, and its operation keeps why. The words can name what is on the screen; the code can't.
        ended = _op(ctx, rid)
        raise DriverFailed('put.gd ended the recording before it was ready: %s, %s' % (ended['state'], (ended.get('error') or {}).get('code'))) from error
    ctx.expect(ready['target']['kind'] == target['kind'], 'put.gd is going to record the ' + target['kind'])
    ctx.note('recording %s by %s' % (json.dumps(ready['target']), consent.acquisition(offered, target)))
    return rid


def _read(ctx, path, crop, sound=True, outside=None):
    """What is in the file at PATH. OUTSIDE is the tone as another program heard it meanwhile."""
    plan = json.dumps({'path': path, 'crop': crop, 'sound': sound, 'outside': outside, 'still': LOAD / 1000})
    reply = ctx.shell('nice python3 -c ' + ' '.join(map(shlex.quote, (READ, ctx._fixture_manager.scope.root, plan))), timeout=400)
    if reply['returncode']:
        ctx.blocked('the recording could not be read: ' + (reply['stderr'] or '').strip()[-160:])
    seen = json.loads(reply['stdout'])
    if 'unjudged' in seen:
        ctx.blocked('the recording could not be judged here: ' + seen['unjudged'])
    return seen


def _picture(seen, pressed, stopped, showed, still=LOAD / 1000):
    """(problems, how often the screen itself stood still) of a file. PRESSED and STOPPED are [earliest, latest] seconds after the
    pattern's number 0 at which the recording began and ended. SHOWED(a, b): how many different pictures the screen had between them.
    A picture that goes on has stopped before that if it was the same for more than STILL seconds; at the end of the file a second is enough."""
    if 'broken' in seen:
        return ['the file does not decode: ' + seen['broken']], []
    if seen['unread']:
        return ['%d of %d pictures have no readable number' % (seen['unread'], seen['pictures'])], []
    allowed, problems, excused, told = LOAD / 1000, [], [], []
    began = pressed[0] - allowed + (seen['first'] / RATE - pressed[0] + allowed) % ROUND
    if began > pressed[1] + allowed:
        return ['it begins with a picture that was not on the screen when it was started'], []

    def stood(at, until, since, to, words):
        """Nothing new from AT to UNTIL seconds of the file, which are SINCE and TO on the pattern's clock."""
        there = showed(since, to)
        told.append((at, until))
        words += ', while the screen showed %d new pictures' % there
        # One or two a second are a machine that is very slow, not a picture that stopped.
        (problems if there > 2 * (to - since) else excused).append(words % (at, until))
    for at, since, until, to in seen['far']:
        if until - at > still:
            stood(at, until, began + since, began + since + until - at, 'the picture stood still from %.1f to %.1f s')
        if to - since - (until - at) > allowed:
            problems.append('%.1f s of the picture are missing at %.1f s' % (to - since - (until - at), until))
    at, since = seen['last']
    waits = stopped[0] - began - since
    if waits > allowed:
        stood(at, at + waits, began + since, stopped[0], 'the picture stopped at %.1f s and did not go on until the recording was stopped at %.1f s')
    elif seen['ends'] - at > allowed:       # after the stop the pattern stands still too, and can't be asked
        problems.append('the picture stands still from %.1f s to the end of the file at %.1f s' % (at, seen['ends']))
    elif began + since > stopped[1] + allowed:
        problems.append('it ends with a picture that was not on the screen before it was stopped')
    if abs(since - (at - seen['began'])) > allowed:
        problems.append('%.1f s of the screen last %.1f s in the file' % (since, at - seen['began']))
    for i, new in enumerate(seen['each_ten_seconds'][:int(seen['ends'] / 10)]):
        start = 10 * i
        if new < FEW and not any(at < start + 10 and until > start for at, until in told):      # a pause explains such seconds, and is told already
            there = showed(began - seen['began'] + start, began - seen['began'] + start + 10)
            (problems if there >= MANY else excused).append('only %d new pictures came from %d to %d s, while the screen showed %d' % (new, start, start + 10, there))
    return problems, excused


def _sound(seen, lasted):
    """What is wrong with the sound of a file that was recorded for LASTED seconds, and when it was last heard."""
    if 'broken' in seen:
        return ['the file does not decode: ' + seen['broken']], 0
    if not seen.get('sound'):
        return ['the file has no sound'], 0
    allowed, seconds = LOAD / 1000, seen['sound']['seconds']
    silent = [list(part) for part in seen['sound']['silent']]
    end = silent[-1][0] if silent and silent[-1][1] >= seconds - .2 else seconds       # what is left after whole tenths is not looked at
    problems = ['nothing is heard from %.1f to %.1f s' % (a, b) for a, b in silent if b - a > allowed and a != end]
    if max(lasted, seconds) - end > allowed:
        problems.append('the sound stopped at %.1f s, the recording at %.1f s' % (end, max(lasted, seconds)))
    return problems, end


def _stutters(seen, still):
    """The pauses of a picture that went on again soon enough."""
    return ['%.1f to %.1f s' % (at, until) for at, _, until, _ in seen.get('far', []) if LOAD / 1000 < until - at <= still]


def _two_minutes(ctx, target, by_hand, busy=False):
    """Two minutes of TARGET with its sound. The saved copy moves and sounds to its end. BY_HAND: started and stopped on the
    controls; otherwise by put.gd's commands. BUSY: beside background work."""
    with _bands():
        scene = ctx.fixture('counter-desktop')
    sound, scope = ctx.fixture('private-sound'), ctx._fixture_manager.scope
    long, seen, still = scope.root + '/long-tone.s16', {}, STUTTER if busy else LOAD / 1000
    outside = scope.root + '/heard-outside.s16' if busy else None
    # The length of the tone, and no second tone in it.
    grade(ctx, 'tone', long, str(TONE), str(TONE), str(TONE))

    def record():
        with _ending(ctx) as started:
            if busy:
                started.append(scope.launch(['python3', '-c', BESIDE, str(TONE)], environment={'GDK_BACKEND': 'x11'}, name='beside'))
                time.sleep(3)
                ctx.frame('beside')
            rid = _controls(ctx, target(ctx))
            ctx.expect(_inspect(ctx, rid)['config']['audio']['system'], 'the sound of the computer is on')
            time.sleep(1)       # a click on controls that had only just come was lost on a busy machine (Kubuntu, 2026-12-24)
            ctx.frame('controls')
            tone = scope.launch(['pacat', '--playback', '--device=' + sound.sink, '--rate=48000', '--channels=1', '--format=s16le', '--raw', long],
                                        environment={'PULSE_SERVER': sound.server}, name='long-tone')
            started.append(tone)
            if outside:
                time.sleep(1)
                started.append(scope.launch(['parec', '--device=' + sound.sink + '.monitor', '--rate=48000', '--channels=1', '--format=s16le', '--latency-msec=100', '--raw', outside],
                                            environment={'PULSE_SERVER': sound.server}, name='listener'))
                seen['listens'] = since_zero(ctx)
            viewer_away(ctx)
            load, before = _processor(ctx)[0], since_zero(ctx)
            _bar_click(ctx, 'record', window='bar-ready') if by_hand else _call(ctx, 'recording.start', {'id': rid})
            _state(ctx, rid, 'recording')
            pressed, began, counted = [before, since_zero(ctx)], time.monotonic(), []
            machine = {'start': _machine(ctx)}
            for number in range(_loops(ctx, machine['start']['processors']) if busy else 0):
                started.append(scope.launch(['nice', '-n', '19', 'python3', '-c', WORK, str(LASTS + 80)], name='work-%d' % number))
            loops = started[-_loops(ctx, machine['start']['processors']):] if busy else []
            told = {}

            def plays():
                return _machine(ctx, [tone])['work'][0] is not None

            def hush():
                if not plays():
                    ctx.blocked('the test tone had ended before it was stopped')
                scope.stop(tone)
            broken = {FREEZES: lambda: scene.command('freeze'), HUSHED: hush} if ctx.red else {}

            def over():
                """No picture of the screen is taken here: in a virtual machine each can hold it up (#3084)."""
                now = time.monotonic() - began
                for at in [at for at in broken if at <= now]:
                    broken.pop(at)()
                state = _inspect(ctx, rid)
                told.update(state.get('progress') or {})
                counted.append([round(now, 1), *(told.get(key) for key in COUNTED[:2])])
                if len(counted) == 2:
                    told['on'] = _runs_on(ctx)
                if now >= LASTS / 2 and 'middle' not in machine:
                    machine['middle'] = _machine(ctx, loops)
                ctx.expect(state['state'] == 'recording', 'put.gd goes on recording; it is %s: %s' % (state['state'], state.get('stopReason')))
                return now >= LASTS
            ctx.wait(over, 'two minutes are recorded', timeout=LASTS + 30, interval=5)
            machine['end'] = _machine(ctx, loops)
            if busy:
                seen['window'] = machine['the second window'] = _beside(ctx, scope.root + '/beside.log')
            placed = _inspect(ctx, rid).get('overlayPlacement')
            before = since_zero(ctx)
            _bar_click(ctx, 'stop', window='bar-handle' if placed == 'handle' else 'bar-recording') if by_hand else _call(ctx, 'recording.stop', {'id': rid})
            info = _state(ctx, rid, 'reviewing')
            stopped = [before, since_zero(ctx)]
            scene.command('freeze')     # it remembers a limited number of its pictures, and those of the recording are asked for later
            seen['played'] = plays()
        path = _env(ctx)['output_dir'] + '/two-minutes.mp4'
        since = time.monotonic()
        _call(ctx, 'recording.saveCopy', {'id': rid, 'path': path})
        ended = ctx.wait(lambda: e if (e := _inspect(ctx, rid).get('lastExport')) and e.get('path') == path and e['status'] != 'exporting' else None,
                         'the copy is written', timeout=400)
        ctx.expect(ended['status'] == 'saved', 'the copy is saved')
        saved = time.monotonic() - since
        x, y, wide, _ = scene.screens[0]
        scale = info['canvas'][0] / wide
        crop = [round(v * scale) for v in (scene.rect[0] - x, scene.rect[1] - y, *scene.rect[2:])]
        since = time.monotonic()
        file = _read(ctx, path, crop, outside=outside)
        seen.update(file=file, worked=None not in machine['end']['work'], pressed=pressed, stopped=stopped, crop=crop, rid=rid)
        in_turn.found(ctx, put_gd_runs='from the AppImage, with the libraries that it brings' if ctx.package == 'appimage' else 'from its %s package, with the libraries of this system' % ctx.package,
                      runs_on=told.get('on'), recorded={'target': info['target'], 'size': info['canvas']}, encoder=told.get('encoder'), the_file=file, bytes=ended.get('bytes'),
                      the_screen_drew_a_second={'before': drawn(ctx, pressed[0] - 3, pressed[0]), 'meanwhile': drawn(ctx, pressed[1], stopped[0])}, put_gd_counted=counted,
                      background_work='%d endless loops at the lowest priority' % len(machine['end']['work']) if busy else 'none', machine=machine,
                      processor_time_missing=_share(load, _processor(ctx)[0])['stolen'],
                      seconds={'saving': round(saved), 'reading': round(time.monotonic() - since)})

    def moves():
        showed = lambda since, until: round(drawn(ctx, since, until) * (until - since))
        problems, excused = _picture(seen['file'], seen['pressed'], seen['stopped'], showed, still)
        if ctx.broken:      # there it was the pattern that stopped, and no excuse
            problems, excused = problems + excused, []
        heard = _sound(seen['file'], seen['stopped'][0] - seen['pressed'][1])[1]
        if problems:
            problems.append('the sound went on to %.1f s' % heard)
            with beside_the_failure(ctx, 'whether the recording that the copy was made from has the same', seconds=300):
                own = _read(ctx, keep_source(ctx, seen['rid']), seen['crop'], sound=False)      # that copy is kept with the run
                problems.append('the recording that the copy was made from has %s' % ('the same' if own.get('far') == seen['file'].get('far') and own.get('new') == seen['file'].get('new')
                                                                                   else '%s new pictures, the copy %s' % (own.get('new'), seen['file'].get('new'))))
        in_turn.found(ctx, picture=problems or 'goes on to the end', the_screen_itself_stood_still=excused, stutters={'up to this many seconds': still, 'seen': _stutters(seen['file'], still)})
        ctx.expect(not problems, GOES_ON + ('; ' + '; '.join(problems) if problems else ''))
        if excused:
            ctx.blocked('the screen itself stood still: ' + '; '.join(excused))
        if not seen['worked']:
            ctx.blocked('the background work ended before the recording did')

    def sounds():
        problems, heard = _sound(seen['file'], seen['stopped'][0] - seen['pressed'][1])
        # Another program listened to the same output. What it did not hear either was not played, and says nothing about put.gd.
        unplayed = []
        if problems and not ctx.broken:
            since, to = (at - seen.get('listens', 0) for at in (seen['pressed'][1], seen['stopped'][0]))
            unplayed = ['it ended by itself'] * (not seen['played']) + ['nothing was heard outside put.gd either from %.1f to %.1f s' % (a, b)
                                                                        for a, b in seen['file'].get('outside', {}).get('silent', []) if min(b, to) - max(a, since) > LOAD / 1000]
        in_turn.found(ctx, sound=problems or 'goes on to the end', last_heard=heard, heard_outside=seen['file'].get('outside'))
        if unplayed:
            ctx.blocked('the test tone itself was not played without a gap: ' + '; '.join(unplayed))
        ctx.expect(not problems, SOUNDS + ('; ' + '; '.join(problems) if problems else ''))
    with _local(ctx):
        try:
            if not ctx.red:
                record()
            # In a red run the pattern stops partway, and later the tone. One recording has both.
            in_turn.look(ctx, record, moves, shows=GOES_ON)
            in_turn.look(ctx, lambda: None, sounds, shows=SOUNDS)
            if missing := _alone(seen.get('window'), ctx.target.physical):      # last: a picture or a sound that stopped is a fault without it too
                ctx.blocked(missing)
        finally:
            if active := _call(ctx, 'recording.capabilities', cleanup=True).get('active'):
                _cancel_record(ctx, active)


@recipe('bar.long-recording', timeout=1200, red=in_turn.red)
@in_turn.check
def whole_screen(ctx):
    """What a person records who takes the whole screen."""
    _two_minutes(ctx, _region, by_hand=True)
    in_turn.end(ctx)


@recipe('bar.long-monitor-recording', timeout=1200, red=in_turn.red)
@in_turn.check
def whole_monitor(ctx):
    """The same for the monitor itself. A person can't ask for that, only put.gd-cli, the MCP helper or another program: so it is also
    started and stopped by command, and it runs on GNOME's real desktop, where the driver cannot click. The machine is busy meanwhile."""
    _two_minutes(ctx, _monitor, by_hand=False, busy=True)
    in_turn.end(ctx)
