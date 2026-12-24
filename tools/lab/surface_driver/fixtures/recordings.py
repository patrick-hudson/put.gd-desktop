"""Fresh production captures of the existing visible cover_player pattern."""
from contextlib import contextmanager, nullcontext
import json
from pathlib import Path
import re
import shlex
import time

from .. import marker
from ..api import RecipeBlocked, RecipeFailed, beside_the_failure
from ..clips import EDGE, RATE
from . import consent, counter_pattern, media
from .base import Fixture, on_physical_desktop, require_owned_session
from .uploads import track

PATTERN_PLUGINS = '''import gi
gi.require_version('Gst','1.0')
from gi.repository import Gst
Gst.init(None)
missing = [name for name in ('gtksink', 'timeoverlay') if not Gst.ElementFactory.find(name)]
if missing:
    print(', '.join(missing))
    raise SystemExit(3)
'''


def media_preflight(scope):
    """The timestamped pattern plays through GStreamer's GTK3 sink (#784)."""
    result=scope.ctx.shell("python3 - <<'SD_GST_PATTERN'\n"+PATTERN_PLUGINS+'SD_GST_PATTERN\n')
    if result['returncode']:
        missing=result['stdout'].strip() or 'GStreamer with Python GI bindings'
        raise RecipeBlocked('recording source is missing '+missing,issue=784)


def desktop_contract(scope):
    """Read native logical heads and reject a recording helper from another build."""
    build=scope.ctx.call('ui.snapshot')['build']
    value=scope.json('''import json,shutil,subprocess
from pathlib import Path
app=shutil.which(APP)
assert app
helper=Path(app).resolve().with_name('putgd-record')
manifest=json.loads(subprocess.check_output([str(helper),'--version-json'],text=True))
for key in ('version','gitCommit','gitTree','dirty'):
 assert key in BUILD and manifest[key]==BUILD[key]
outputs=json.loads(subprocess.check_output(['python3',COVER,'outputs'],text=True))
assert outputs['logical']
for group in outputs['logical']:
 assert len(group['rect'])==4 and all(isinstance(n,int) for n in group['rect'])
 assert group['rect'][2]>=640 and group['rect'][3]>=320 and group['names']
print(json.dumps({'record_helper':str(helper),'logical':outputs['logical']}))
'''.replace('APP',repr(scope.ctx.target.app_executable)).replace('BUILD',repr(build)).replace('COVER',repr(scope.root+'/cover_player.py')))
    return value


def text_overlays(lines):
    """GStreamer textoverlay elements drawing LINES in black, centred one above the other."""
    for line in lines:
        if not re.fullmatch(r'[A-Z0-9 ]{1,24}', line):
            raise ValueError('text pattern lines are short upper-case words and digits')
    spacing=80
    first=-(len(lines)-1)*spacing//2
    return ''.join('textoverlay text="%s" valignment=center halignment=center deltay=%d font-desc="Sans Bold 30" '
                   'color=4278190080 draw-outline=false draw-shadow=false shaded-background=false ! '
                   % (line, first+i*spacing) for i, line in enumerate(lines))


def pattern(scope, text=None):
    """The moving pattern; with TEXT (a few short lines) a still white video with that text instead."""
    scope.ctx.fixture('app-profile')
    # Add a clock to distinguish repeated bar positions across a cut.
    # Reuse the output-pinned cover and add private FIFO controls.
    source=(Path(__file__).resolve().parents[2]/'cover_player.py').read_text()
    bars='framerate=30/1 ! videoconvert ! gtksink name=video'
    moving='pattern=%s horizontal-speed=6 '
    for anchor in (bars, moving, 'def on_stdin(channel, condition):', "if command == 'quit':"):
        if source.count(anchor) != 1:
            raise RecipeBlocked('cover_player.py no longer matches pattern-control anchors',issue=672)
    if text:
        # A plain white source keeps the text the only thing in the video for recognition.
        source=source.replace(moving, 'pattern=white %.0s')
        source=source.replace(bars, 'framerate=30/1 ! '+text_overlays(text)+'videoconvert ! gtksink name=video')
    else:
        source=source.replace(bars, 'framerate=30/1 ! timeoverlay font-desc="Sans Bold 40" '
                                   'shaded-background=true ! videoconvert ! gtksink name=video')
    source=source.replace('def on_stdin(channel, condition):', 'def on_stdin(channel, condition):\n        from gi.repository import Gst')
    source=source.replace("if command == 'quit':", "if command == 'freeze' and state['pipeline'] is not None:\n            state['pipeline'].set_state(Gst.State.PAUSED)\n        if command == 'resume' and state['pipeline'] is not None:\n            state['pipeline'].set_state(Gst.State.PLAYING)\n        if command == 'raise':\n            window.present()\n        if command == 'small':\n            window.unfullscreen()\n            window.resize(900, 600)\n        if command == 'maximized':\n            window.unfullscreen()\n            window.maximize()\n        if command == 'quit':")
    media_preflight(scope)
    return _play(scope, source)


def _play(scope, source):
    """Stage SOURCE as cover_player.py and wait until it covers the first screen."""
    scope.write(scope.root+'/cover_player.py',source.encode())
    desktop=desktop_contract(scope)
    fifo=scope.root+'/pattern.fifo'
    scope.python('import os\nos.mkfifo('+repr(fifo)+',0o600)')
    # A child holds the FIFO open; no leaked shell, implicit desktop input or
    # kill-by-name. Scope.launch owns this PID and its exact start identity, and its
    # launcher exits at once, so the player runs --detached. The copy keeps the name
    # cover_player.py, so a lock release check still sees one left behind.
    code='''import os,sys
fd=os.open(FIFO,os.O_RDWR)
os.dup2(fd,0)
os.execvp('python3',['python3',COVER,'play','--output',OUTPUT,'--pattern','--media-now','--video-size','640x320','--title','putgd synthetic fixture','--detached'])
'''.replace('FIFO',repr(fifo)).replace('COVER',repr(scope.root+'/cover_player.py')).replace('OUTPUT',repr(desktop['logical'][0]['names'][0]))
    scope.launch(['python3','-c',code],name='pattern',environment={'GTK_USE_PORTAL':'0'})
    def ready():
        result=scope.ctx.shell('cat '+shlex.quote(scope.root+'/pattern.log'))
        records=[]
        for line in result['stdout'].splitlines():
            try:records.append(json.loads(line))
            except ValueError:pass
        covered=next((r for r in records if r.get('state')=='covered' and r.get('ok')),None)
        playing=next((r for r in records if r.get('state')=='playing'),None)
        return dict(covered,began=playing.get('began')) if covered and playing else None
    info=scope.ctx.wait(ready,'visible synthetic scrolling pattern',timeout=20)
    x,y,w,h=info['rect']
    rect=[x+(w-640)//2,y+(h-320)//2,640,320]
    def command(value):
        scope.python('import os\nfd=os.open('+repr(fifo)+',os.O_WRONLY|os.O_NONBLOCK)\nos.write(fd,'+repr((value+'\n').encode())+');os.close(fd)')
    if info['rect']!=desktop['logical'][0]['rect']:
        raise RecipeBlocked('synthetic cover moved away from the observed first logical head',issue=664)
    return Fixture(synthetic=True,rect=rect,began=info['began'],screens=[group['rect'] for group in desktop['logical']],output_dir=scope.root+'/out',
                   record_helper=desktop['record_helper'],
                   command=command,prepare={'target':{'kind':'region','rect':rect},'format':'mp4','audio':{'system':False}},
                   prepare_command="python3 -c "+shlex.quote('import os;f=os.open('+repr(fifo)+',os.O_WRONLY|os.O_NONBLOCK);os.write(f,b"raise\n");os.close(f)'))


CLIPS = Path(__file__).resolve().parents[1]/'clips.py'
VIRTUAL_MIC = Path(__file__).resolve().parents[2]/'virtual_mic.py'
# Clip time, in seconds. The marker tone sits well inside the footage the recipes cut away.
TAKE = {'before':5.1,'pause':.7,'after':3.25,'marker':(2.7,3.3)}
TAKE_PROGRAM = r"""
import json,os,subprocess,sys,time
p=json.loads(sys.argv[1])
def call(method):
 reply=subprocess.run(['putgd-cli','--socket',p['socket'],method,json.dumps({'id':p['id']})],stdin=subprocess.DEVNULL,capture_output=True,text=True,timeout=30)
 value=json.loads(reply.stdout)
 if not value.get('ok'):
  print(json.dumps({'refused':method,'code':value['error']['code']}));raise SystemExit
 return value['result']
tone=subprocess.Popen(['pacat','--playback','--device='+p['sink'],'--latency-msec=40','--rate=48000','--channels=1','--format=s16le','--raw',p['tone']],
                      stdin=subprocess.DEVNULL,env=dict(os.environ,PULSE_SERVER=p['server'])) if p.get('tone') else None
try:
 first=time.monotonic();call('recording.start');began=time.monotonic()
 time.sleep(p['before'])
 asked=time.monotonic();call('recording.pause');paused=time.monotonic()
 time.sleep(p['pause'])
 again=time.monotonic();call('recording.resume');resumed=time.monotonic()
 time.sleep(p['after'])
 ending=time.monotonic();stopped=call('recording.stop');ended=time.monotonic()
 if tone and tone.poll() is not None:print(json.dumps({'silent':True}));raise SystemExit
finally:
 if tone:tone.terminate();tone.wait()
print(json.dumps({'pauses':[[(asked-began)*1000,(paused-first)*1000,(again-paused)*1000,(resumed-asked)*1000]],'stopped':stopped,'first':[first,began],'last':[ending,ended]}))
"""


def counted(scope):
    """The numbered pattern on screen, and the grader that reads it (clips.py) on the target."""
    scope.ctx.fixture('app-profile')
    for tool in ('ffmpeg','ffprobe'):
        if scope.ctx.shell('command -v '+tool+' >/dev/null')['returncode']:
            raise RecipeBlocked('grading an export needs '+tool+' on this machine',issue=672)
    if scope.ctx.shell("python3 -c 'from PIL import Image'")['returncode']:
        raise RecipeBlocked('grading GIF and WebP needs Pillow on this machine',issue=672)
    media.register(scope, outside_receipts=True)
    scene=_play(scope, counter_pattern.source())
    scope.write(scope.root+'/clips.py',CLIPS.read_bytes())
    return scene


def private_output(scope):
    """Make a silent private output the default for this recipe, and put the old default back.

    System audio is whatever the default output plays, so the test tone goes there and never to a
    speaker. The resident needs the desktop's sound server; its own runtime folder is private.
    """
    ctx=scope.ctx
    ctx.fixture('counter-desktop')
    require_owned_session(ctx,'a private sound output',issue=1364)
    tool,state=scope.root+'/virtual_mic.py',scope.root+'/sound.json'
    scope.write(tool,VIRTUAL_MIC.read_bytes())
    name='putgd_lab_'+scope.token[:8]
    runtime='XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" '
    def remove():
        if ctx.shell('test -e '+shlex.quote(state))['returncode']:return
        reply=ctx.shell(runtime+'python3 '+shlex.quote(tool)+' remove --state '+shlex.quote(state))
        if reply['returncode'] or json.loads(reply['stdout'])['left']:
            raise RecipeFailed('the private sound output is still there')
    scope.defer('private sound output',remove,priority=60)
    made=ctx.shell(runtime+'python3 '+shlex.quote(tool)+' create --no-microphone --system-sink --name '+name+' --state '+shlex.quote(state))
    if made['returncode']:raise RecipeBlocked('this desktop has no sound server a private output can be added to',issue=1364)
    server=ctx.shell('test -S "$PIPEWIRE_RUNTIME_DIR/pulse/native" && printf %s "$PIPEWIRE_RUNTIME_DIR/pulse/native"')['stdout']
    if not server:raise RecipeBlocked('no PulseAudio socket on this desktop',issue=1364)
    sink=json.loads(made['stdout'])['systemSink']
    # Heard outside put.gd first, so a silent lab output can't look like a silent recording.
    # The desktop's sound server may take some seconds before it carries anything to a new output (Fedora's real desktop, 2026-12-22).
    # Only our own tone is repeated here, before put.gd records anything: a recording without the sound is judged once.
    for tries in range(1,4):
        heard=ctx.shell(runtime+'python3 -c '+shlex.quote('import sys;sys.path.insert(0,sys.argv[1]);import virtual_mic;print(virtual_mic.heard_peak(*sys.argv[2:]))')
                        +' '+' '.join(map(shlex.quote,(scope.root,sink,sink+'.monitor'))))
        if not heard['returncode'] and heard['stdout'].strip().isdigit() and int(heard['stdout'])>=500:
            ctx.note('our own test sound was heard on the output, without put.gd, at try %d of 3'%tries)
            break
    else:
        raise RecipeBlocked('the private sound output carries no sound here, in 3 tries: '+(heard['stdout'] or heard['stderr'] or '').strip()[-80:],issue=1364)
    scope.restart({'PULSE_SERVER':'unix:'+server})
    tone=scope.root+'/tone.s16'
    grade(scope.ctx,'tone',tone,str(sum(TAKE[k] for k in ('before','pause','after'))+4),*map(str,TAKE['marker']))
    return Fixture(sink=sink,tone=tone,server='unix:'+server)


def whole_again(ctx):
    """The numbered pattern covers the first screen again before another recording of it.

    Hyprland takes it out of the full screen when put.gd's review opens beside it, and it stays that way after the review has gone:
    the numbers then stand lower by half the panel, outside the area that is recorded (NixOS, 2026-12-23).
    """
    scope=ctx._fixture_manager.scope
    if (ctx.profile.get('compositor') or {}).get('kind')!='hyprctl' or 'counter-desktop' not in scope.values:return
    serial=ctx._whole=getattr(ctx,'_whole',0)+1
    ctx.fixture('counter-desktop').command('whole %d'%serial)
    def covers():
        rows=[]
        for line in ctx.shell('grep \'"whole"\' '+shlex.quote(scope.root+'/pattern.log'))['stdout'].splitlines():
            try:rows.append(json.loads(line))
            except ValueError:pass       # not written to its end yet
        return next((row for row in rows if row.get('serial')==str(serial)),None)
    try:row=ctx.wait(covers,'the pattern covers the screen again',timeout=12)
    except RecipeFailed:raise RecipeBlocked('the test pattern does not cover the screen again after another window opened') from None
    if row['asked']:
        ctx.note('the pattern had left the full screen and covers it again')
        time.sleep(1)       # Hyprland lets it grow to its full size


def grade(ctx, mode, *arguments):
    """Run clips.py on the target. (problems, facts), or None for the tone and a picture taken out."""
    root=ctx._fixture_manager.scope.root
    reply=ctx.shell('nice python3 '+shlex.quote(root+'/clips.py')+' '+' '.join(shlex.quote(a) for a in (mode,*arguments)),timeout=150)
    if mode in ('tone','take-one-out') and not reply['returncode']:return None
    if reply['returncode'] not in (0,3):raise RecipeBlocked('the clip grader itself failed')
    value=json.loads(reply['stdout'])
    if 'unjudged' in value:raise RecipeBlocked('the clip could not be judged here: '+value['unjudged'],issue=672)
    return value['problems'],value['facts']


@contextmanager
def while_shown(ctx, identity, end):
    """The recording's END, its 'first' or 'last' picture, is one that the pattern showed while this ran: an older recording has another."""
    if 'counter-desktop' not in ctx._fixture_manager.scope.values:      # another scene has no numbers
        yield
        return
    if end=='first':quiet(ctx,identity)
    before=since_zero(ctx)
    yield
    remember(ctx,identity,end,before,since_zero(ctx))
    if end=='last':load(ctx,identity)


def since_zero(ctx):
    """Seconds since the pattern showed the number 0."""
    return float(ctx.shell("python3 -c 'import time;print(time.monotonic())'")['stdout'])-ctx.fixture('counter-desktop').began


def remember(ctx, identity, end, since, until):
    """SINCE and UNTIL are in seconds after the pattern's number 0."""
    ctx._shown={**getattr(ctx,'_shown',{}),(identity,end):[since*1000,until*1000]}


# Per cent of the processor time that a virtual machine asked for and its host gave to something else. A recording that
# comes out wrong while more than this was missing says nothing about put.gd.
STOLEN = 5
# Beside it stands the processor time of every program, by its name alone: which one kept a slow machine busy. A record; it decides nothing.
PROCESSOR = """
import glob,json,os,re,sys,time
def programs():
 used={}
 for path in glob.glob('/proc/[0-9]*/stat'):
  try:
   name,rest=open(path,errors='replace').read().split('(',1)[1].rsplit(')',1);rest=rest.split()
   if re.fullmatch('python[0-9.]*',name):   # its script instead, if that is its very first word, without the folder: the pattern is one of these
    script=open(path[:-4]+'cmdline',errors='replace').read().split(chr(0))[1:2]
    if script and re.fullmatch('((/[^/]*)*/)?[A-Za-z0-9_]+[.]py',script[0]):name=os.path.basename(script[0])
   used[path.split('/')[2]+' '+rest[19]]=[name,(int(rest[11])+int(rest[12]))/os.sysconf('SC_CLK_TCK')]
  except (OSError,ValueError,IndexError):continue   # it has just ended, or can't be read
 return used
def now():
 cpu=[int(v) for v in open('/proc/stat').readline().split()[1:9]]
 try:waited=int(open('/proc/pressure/cpu').readline().rsplit('=',1)[1])
 except OSError:waited=0
 return [sum(cpu),cpu[7],time.monotonic(),waited,programs()]
for second in range(int(sys.argv[1])):print(json.dumps(now()),flush=True);time.sleep(1)
print(json.dumps(now()))
"""


# What put.gd counts itself, about once a second: pictures that came, those it kept, and the rate it wants or has gone down to.
COUNTED = ('framesDelivered','framesCaptured','frameRate','frameRateReduced')


def _processor(ctx, seconds=0):
    reply=ctx.shell('python3 -c '+shlex.quote(PROCESSOR)+' '+str(seconds))
    if reply['returncode']:raise RecipeBlocked('the load of this machine cannot be read')
    return [json.loads(line) for line in reply['stdout'].splitlines()]


def _share(before, after):
    """In per cent: what the host kept from this machine, and how long something here waited for a processor."""
    return {'stolen':round(100*(after[1]-before[1])/max(1,after[0]-before[0]),1),'waited':round((after[3]-before[3])/1e4/max(.01,after[2]-before[2]),1)}


def _busiest(before, after):
    """The eight programs that used the most processor time in between, in per cent of one processor. All that have one name count together."""
    used={}
    for one,(name,seconds) in after[4].items():
        used[name]=used.get(name,0)+seconds-before[4].get(one,[name,0])[1]
    most=sorted(used.items(),key=lambda row:-row[1])[:8]
    return {name:round(100*seconds/max(.01,after[2]-before[2])) for name,seconds in most if seconds>0}


# On the lab's real Hyprland desktop this viewer for the display wall copies the screen all the time, which no user has. It slows
# the desktop and the recording (#3571). It is held still, not ended: the driver checks before every click that it still listens.
VIEWER, AWAY, HOLDER = 'wall-vnc.service', 120, 'putgd-viewer-away.service'
# The unit that holds it lets it go when it ends, however it ends: by viewer_back, or by itself after AWAY seconds if this run was killed.
HOLD = """systemctl --user is-active --quiet VIEWER || exit 4
systemctl --user stop HOLDER 2>/dev/null   # left by a run that was killed: it would let go in the middle of this one
s=$(command -v systemctl) && systemd-run --user --quiet --collect --unit=HOLDER -p ExecStartPre="$s --user freeze VIEWER" \
 -p ExecStopPost="$s --user thaw VIEWER" -p RuntimeMaxSec=AWAY sleep infinity"""
LET_GO = """systemctl --user is-active --quiet HOLDER && echo held
systemctl --user stop HOLDER 2>/dev/null
[ "$(systemctl --user show -p FreezerState --value VIEWER)" = running ] || systemctl --user thaw VIEWER   # HOLDER was gone already"""


def _viewer(ctx, script, **how):
    for name,value in (('HOLDER',HOLDER),('VIEWER',VIEWER),('AWAY',str(AWAY))):script=script.replace(name,value)
    return ctx.shell('export XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR"\n'+script,**how)      # the run's own folder has no way to the user's services


def viewer_away(ctx):
    """Hold the wall's viewer still until viewer_back, which comes with the end of the check at the latest. The driver's own pictures
    come through that viewer: it goes on for each of them, and is held again after it."""
    if not on_physical_desktop(ctx):return
    scope=ctx._fixture_manager.scope        # each check of a run has its own
    if getattr(ctx,'_viewer_scope',None) is not scope:
        scope.defer('wall viewer',lambda:viewer_back(ctx,cleanup=True),priority=900)
        ctx._viewer_scope=scope
    if getattr(ctx.target,'before_picture',None):return
    def picture():
        viewer_back(ctx)
        return lambda:viewer_away(ctx)
    ctx.target.before_picture=picture
    held=_viewer(ctx,HOLD)['returncode']
    if held==4:ctx.target.before_picture=None       # this desktop has none
    elif held:
        viewer_back(ctx)
        raise RecipeBlocked("the lab's screen viewer could not be held still for the recording",issue=3571)


def viewer_back(ctx, cleanup=False):
    """Let it go on, and note whether it was still until now, each time since the recording began."""
    if not getattr(ctx.target,'before_picture',None):return
    reply=_viewer(ctx,LET_GO,cleanup=cleanup)
    ctx._viewer=getattr(ctx,'_viewer',None) is not False and 'held' in reply['stdout'].split()
    if reply['returncode']:raise RecipeBlocked("the lab's screen viewer did not go on after the recording",issue=3571)
    ctx.target.before_picture=None      # only now: after a try that failed or was cut off, the next picture or the end of the check tries again


def quiet(ctx, identity):
    """Wait until the host leaves this machine alone, up to half a minute, and note where its counters stand."""
    ctx._viewer=None
    viewer_away(ctx)
    until=time.monotonic()+30
    while True:
        before,after=_processor(ctx,1)
        if (share:=_share(before,after))['stolen']<=STOLEN:break
        if time.monotonic()>until:
            raise RecipeBlocked('the host is busy with something else: %s %% of the processor time is missing here'%share['stolen'])
        time.sleep(3)
    ctx._load={**getattr(ctx,'_load',{}),identity:after}
    ctx._pictures_before=_pictures(ctx)


def load(ctx, identity):
    """The recording has ended: how busy the machine was meanwhile."""
    before,after=ctx._load[identity],_processor(ctx)[0]
    whole=bool(getattr(getattr(ctx,'target',None),'before_picture',None))       # it was not let go for good meanwhile
    if whole:viewer_back(ctx)
    ctx._load[identity]={**_share(before,after),'busiest':_busiest(before,after),'picturesMeanwhile':_pictures(ctx)-ctx._pictures_before}
    if getattr(ctx,'_viewer',None) is not None:
        ctx._load[identity]['wallViewer']='held still, except for our own pictures' if whole and ctx._viewer else 'held still for only a part of it'
    with beside_the_failure(ctx,'how many pictures put.gd got from the desktop'):
        told=ctx.call('recording.inspect',{'id':identity}).get('progress',{})
        ctx._load[identity]['putgd']={key:told[key] for key in COUNTED if key in told}


def _pictures(ctx):
    """How many pictures of the screen this run has taken so far: each can make a virtual machine's screen stall (#3084)."""
    return getattr(getattr(ctx,'target',None),'pictures_taken',0)


# A clip has room for 30 pictures a second, and clips.py wants seven of ten to be different ones. A desktop that drew fewer than that
# before anything was recorded can't fill a clip.
ENOUGH = 21


def drawn(ctx, since, until):
    """How many different pictures a second the pattern itself drew, from SINCE to UNTIL seconds after its number 0."""
    since,until=max(0,round(since,3)),round(until,3)
    ctx.fixture('counter-desktop').command('drawn %s %s'%(since,until))
    def answer():
        log=ctx.shell('grep '+shlex.quote('"state": "drawn"')+' '+shlex.quote(ctx._fixture_manager.scope.root+'/pattern.log'))
        return next((one for one in map(json.loads,log['stdout'].splitlines()) if (one['since'],one['until'])==(since,until)),None)
    return round(ctx.wait(answer,'the pattern says how often it was drawn',timeout=10)['pictures']/(until-since),1)


def drawing(ctx, identity):
    """The same before this recording and during it, or nothing where nobody watched both ends.

    Before is the second in which quiet() waited, or the pattern's first ones where that was more: a selector may have lain over it then.
    Only that number may excuse a clip. What put.gd's own recording slows down is what a person would see too."""
    ends=shown(ctx,identity)
    if not {'first','last'}<=set(ends):return {}
    pressed,until=ends['first'][0]/1000,ends['last'][0]/1000
    since=ends['first'][1]/1000
    if until-since<1:return {}
    return {'drawnBefore':max(drawn(ctx,.5,2),drawn(ctx,pressed-1.2,pressed)),'drawnDuring':drawn(ctx,since,until)}


class Late(RecipeBlocked):
    """The recording IDENTITY is right but for its clock."""
    def __init__(self, words, identity):
        super().__init__(words)
        self.identity=identity


def grade_source(ctx, identity, path, area, its_own=True, timed=True, **plan):
    """(problems, facts) of a recording as put.gd holds it; the load is always among the facts. ITS_OWN: PATH is this
    recording, and not another one that a red run gives in its place. TIMED: False leaves out how smoothly it runs, up to a second,
    where our own pictures of the screen had to be taken meanwhile (#3084)."""
    problems,facts=grade(ctx,'source',json.dumps({'path':path,'size':real_size(ctx,area),'each':its_own,**plan,**shown(ctx,identity)}))
    if each:=facts.pop('each',None):ctx._each_frame={**getattr(ctx,'_each_frame',{}),identity:each}      # for the review checks, too long for a note
    rates=drawing(ctx,identity) if its_own else {}
    facts.update(rates)
    few=facts.get('few',[])
    if few and rates:
        said=few[0]+' (the desktop drew the pattern %s times a second before the recording and %s times during it)'%tuple(rates.values())
        problems,few=[said if p==few[0] else p for p in problems],[said]
    if share:=its_own and getattr(ctx,'_load',{}).get(identity):facts.update(share)
    if not timed:
        facts['notJudged']=[p for p in problems if p in facts.get('slow',[])]
        problems=[p for p in problems if p not in facts['notJudged']]
    ctx.note('recording '+identity+': '+json.dumps(facts,sort_keys=True))
    # Size, place, sound or anything else in the picture is never the load's fault, nor is more than a second (clips.py).
    if problems and share and share['stolen']>STOLEN and set(problems)<=set(facts.get('slow',[])):
        raise Late('the host was busy with something else: %s %% of the processor time was missing during the recording. %s'%(share['stolen'],'; '.join(problems)),identity)
    if few and rates and rates['drawnBefore']<ENOUGH and set(problems)<={*few,*facts.get('slow',[])}:
        raise RecipeBlocked('this desktop is too slow to judge a recording on, also with nothing recording: '+'; '.join(problems))
    if not problems:
        ctx._numbers={**getattr(ctx,'_numbers',{}),identity:[facts[end][1] for end in ('first','last') if end in facts]}
    return problems,facts


def is_new(ctx, identity):
    """The marker's test of a recording that grade_source found right: it begins and ends with what the screen showed when
    this one was started and stopped, so it is no older one."""
    ends=[shown(ctx,identity)[end] for end in ('first','last')]
    count=lambda ms:int(ms*RATE/1000)%marker.COUNTS
    slack=(max(late-early for early,late in ends)/2+EDGE)/1000
    with marker.recording(ctx,lambda:count(since_zero(ctx)*1000),slack) as clock:
        clock.ends=[count((early+late)/2) for early,late in ends]
        clock.check(*ctx._numbers[identity])


def real_size(ctx, rect):
    """The pixels RECT has on the first screen, by the scale this desktop is set to: never put.gd's word."""
    screens=ctx.profile.get('screens') or [{}]
    scale=1 if ctx.profile.get('session')=='x11' else screens[0].get('scale',ctx.profile.get('scale',1))
    return [round(side*scale) for side in rect[2:]]


def shown(ctx, identity):
    """What clips.py must find at both ends of this recording, as far as it was watched, and when its marker tone begins."""
    return {end:at for (which,end),at in getattr(ctx,'_shown',{}).items() if which==identity}


def take(ctx, identity, sound=None):
    """Start, pause, resume and stop on the target's own clock: SSH is too slow to time a pause."""
    quiet(ctx,identity)
    request={'socket':ctx.target.socket,'id':identity,**{k:TAKE[k] for k in ('before','pause','after')},**(sound or {})}
    reply=ctx.shell('python3 -c '+shlex.quote(TAKE_PROGRAM)+' '+shlex.quote(json.dumps(request)),timeout=60)
    if reply['returncode']:raise RecipeBlocked('the timed recording commands did not run')
    value=json.loads(reply['stdout'])
    if 'silent' in value:raise RecipeBlocked('the test tone stopped playing',issue=1364)
    if 'refused' in value:raise RecipeFailed(value['refused']+' was refused: '+value['code'])
    load(ctx,identity)
    began=ctx.fixture('counter-desktop').began
    for end in ('first','last'):remember(ctx,identity,end,*(at-began for at in value[end]))
    if sound:       # the tone began just before the recording did, which was somewhere inside that call
        remember(ctx,identity,'marker',TAKE['marker'][0]-(value['first'][1]-value['first'][0]),TAKE['marker'][0])
    return value


def keep_source(ctx, identity):
    """A private copy of the recording as put.gd holds it, taken before any edit."""
    scope=ctx._fixture_manager.scope
    path=scope.root+'/source-'+identity[-8:]+'.mkv'
    scope.python('import shutil\nshutil.copyfile('+repr(actual_working(scope,identity))+','+repr(path)+')')
    return path


def review_catalog(scope, name):
    ctx=scope.ctx
    if hasattr(ctx,'catalog') and (ctx.catalog.directory/(name+'.controls.json')).is_file():
        ctx.use_catalog('review',name)


def actual_working(scope, identity):
    from pathlib import PurePosixPath
    root=scope.ctx.call('diagnostics').get('locations',{}).get('data',{}).get('path')
    data=scope._environment.get('XDG_DATA_HOME',scope.ctx.target.root+'/data')
    if (not isinstance(root,str) or not PurePosixPath(data).is_relative_to(PurePosixPath(scope.ctx.target.root))
            or not PurePosixPath(root).is_relative_to(PurePosixPath(data))):
        raise RecipeBlocked('recording fixture needs the exact owned data root',issue=672)
    return root+'/recording/'+identity+'/working.mkv'


def on_disk(ctx, identity):
    """Whether put.gd's own file of this recording is there."""
    return not ctx.shell('test -e '+shlex.quote(actual_working(ctx._fixture_manager.scope,identity)))['returncode']


def pointer_beside(ctx):
    """The pointer lies at the left edge of the screen, away from the pattern in the middle. A recording has the mouse pointer in it: left by
    the check before just above a cover, it was taken for a part of the cover that spills over (NixOS, 2026-12-24)."""
    width,height=ctx.target.capture_image(0).size
    ctx.click_drawn(width//20,height*3//4,0,lambda _picture:True,button=None)


def started(scope, scene, watched=None):
    """The ID of a recording of SCENE that has just begun. It is cancelled when the check ends."""
    ctx=scope.ctx
    whole_again(ctx)
    scene.command('raise')
    # Observe the portal before prepare: consent is driven only for this request.
    watch=consent.start(scope, target=scene.prepare.get('target'))
    prepared=ctx.call('recording.prepare',scene.prepare)
    identity=prepared.get('recordingId') or prepared.get('id')
    if not identity:raise RecipeBlocked('recording.prepare returned no identity',issue=672)
    track(scope,'recording.cancel',identity)
    consent.await_ready(scope,identity,watch,timeout=40)
    pointer_beside(ctx)      # after the consent, which may be a click in the middle of the screen
    with watched(identity) if watched else nullcontext():ctx.call('recording.start',{'id':identity})
    return identity


def capture(scope, scene, *, seconds=4.5, automatic=False):
    ctx=scope.ctx
    identity=started(scope,scene,None if automatic else lambda identity:while_shown(ctx,identity,'first'))
    beyond=automatic and getattr(ctx,'_file_limit',None)     # a failure run put the limit out of reach: it ends by a stop
    if beyond:
        time.sleep(8)
        ctx.call('recording.stop',{'id':identity})
    elif automatic:
        ctx.wait(lambda:ctx.call('recording.inspect',{'id':identity})['state']=='reviewing',
                 'authentic recording byte-budget stop',timeout=75)
    else:
        # Keep wall output live and honor the recipe deadline while recording.
        until=time.monotonic()+seconds
        ctx.wait(lambda:time.monotonic()>=until,'four-second synthetic capture',timeout=seconds+2,interval=.2)
        with while_shown(ctx,identity,'last'):ctx.call('recording.stop',{'id':identity})
    state=ctx.wait(lambda:(r if (r:=ctx.call('recording.inspect',{'id':identity}))['state']=='reviewing' else None),'private recording review',timeout=40)
    if state.get('durationUs',0)<4_000_000:
        raise RecipeFailed('synthetic recording is shorter than four seconds')
    path=scope.root+'/working/'+identity+'.mkv'
    if automatic:
        if state.get('stopReason')!='budget' and not beyond:
            raise RecipeFailed('recording stopped without the required byte-budget reason')
        source=actual_working(scope,identity)
        scope.python('import shutil\nshutil.copyfile('+repr(source)+','+repr(path)+')')
    if ctx.shell('test -s '+shlex.quote(path))['returncode']:
        raise RecipeBlocked('recording did not retain its actual working clip',issue=672)
    return identity,path


def _to_edit(scope, scene, seconds):
    """A recording of SCENE that is right, and a copy of it."""
    ctx=scope.ctx
    identity,_=capture(scope,scene,seconds=seconds)
    source=keep_source(ctx,identity)
    problems,facts=grade_source(ctx,identity,source,scene.rect,pauses=[])
    if problems and set(problems)<=set(facts.get('slow',[])):
        raise Late('the recording made to be edited is late: '+'; '.join(problems),identity)
    if problems:raise RecipeFailed('the recording itself is wrong: '+'; '.join(problems))
    return identity,source


def recording(scope, *, automatic=False, seconds=6):
    """A fresh recording of the numbered pattern, open in review, and a copy of it from before any edit."""
    ctx=scope.ctx
    ctx.fixture('destination') # route/settings snapshot must precede prepare
    if automatic:
        # Only the noisy test picture fills a byte budget in time; the numbered one compresses too well.
        media.register(scope, outside_receipts=True)
        scene=ctx.fixture('events.recording-source')
        scope.patch({'limits':{'maxFileBytes':getattr(ctx,'_file_limit',65*1024**2)}})
    else:
        scene=ctx.fixture('counter-desktop')
    source=None
    if automatic:
        identity,_=capture(scope,scene,seconds=seconds,automatic=True)
    else:       # the review recipes need a good clip to edit
        try:identity,source=_to_edit(scope,scene,seconds)
        except Late as late:
            # In GNOME guests some recordings miss a quarter of a second at their start (#3381). The recording checks answer for
            # that; what is tried here is the review, so it gets one more. Anything else that is wrong with a recording is told at once.
            ctx.note('a second recording was made to be edited, because of the first one: '+str(late))
            ctx.call('recording.cancel',{'id':late.identity})
            ctx.wait(lambda:ctx.call('recording.capabilities').get('active')!=late.identity,'the first recording is gone',timeout=20)
            identity,source=_to_edit(scope,scene,seconds)
    ctx._ids['review']=identity
    ctx.call('recording.review',{'id':identity,'action':'pause'})
    ctx.call('recording.review',{'id':identity,'action':'seek','time':0})
    review_catalog(scope,'30-review')
    return Fixture(id=identity,recording_id=identity,operation_id=identity,extension='mp4',
                   output_dir=scope.root+'/out',source=source,synthetic=True)


def controls(scope):
    path=scope.ctx.catalog.directory/'30-review.controls.json'
    if not path.is_file():raise RecipeBlocked('current-build review controls inventory missing',issue=672)
    return Fixture(json.loads(path.read_text()))


def copy_recording(scope):
    ctx=scope.ctx
    ctx.fixture('file-dialog-fallback')
    return ctx.fixture('recording')


def break_working(scope, identity):
    """Put rubbish in the owned working file, and register its restoration.

    The same file keeps its place: the review window's decoder has it open, so a file swapped in by
    name would leave that decoder reading the good one.
    """
    names={'WORKING':repr(actual_working(scope,identity)),'BACKUP':repr(scope.root+'/decoder-backup.mkv')}
    def run(step):
        script="""import os,shutil
from pathlib import Path
p=Path(WORKING);backup=Path(BACKUP)
def fill(source):
 with open(p,'r+b') as f:
  f.truncate(0);shutil.copyfileobj(source,f);f.flush();os.fsync(f.fileno())
"""+step
        for name,value in names.items():
            script=script.replace(name,value)
        scope.python(script)
    def restore():
        run("""if backup.exists():
 assert backup.resolve()==backup and p.resolve()==p
 with open(backup,'rb') as good:fill(good)
 backup.unlink()
""")
    scope.defer('recording working bytes',restore,priority=300)
    run("""import io
assert p.resolve()==p and p.is_file() and not backup.exists()
shutil.copyfile(p,backup)
fill(io.BytesIO(b'synthetic invalid media'))
""")
    return restore


def preview_error(scope):
    """Latch a genuine decoder failure, then restore bytes before real Retry."""
    ctx=scope.ctx
    value=ctx.fixture('recording')
    preview=lambda:ctx.call('recording.review',{'id':value.id,'action':'inspect'})['preview']
    # From a late frame back to an early one: the decoder has to read the file again. Going forward
    # it reads on to the end, and shows the last frame it still had.
    late=ctx.call('recording.inspect',{'id':value.id})['durationUs']-1_000_000
    ctx.call('recording.review',{'id':value.id,'action':'seek','time':late})
    ctx.wait(lambda:(preview().get('shownUs') or 0)>=late-100_000,'a late frame is on screen')
    restore=break_working(scope,value.id)
    ctx.call('recording.review',{'id':value.id,'action':'seek','time':1_000_000})
    ctx.wait(lambda:preview().get('error'),
                   'genuine decoder preview failure',timeout=20)
    restore()
    review_catalog(scope,'40-review-preview-error')
    return Fixture(value,decoder_fault_restored=True)


def export_failure(scope):
    from ..recipes.dialogs import choose_review_copy

    value=scope.ctx.fixture('recording-copy')
    path=value['output_dir']+'/retry.mp4'
    restore=break_working(scope,value.id)
    try:
        # Only a chooser save tells the review to show a failed export banner.
        # Force the worker to fail inside that event, with a valid save path.
        choose_review_copy(scope.ctx,value.id,path,output_dir=value['output_dir'])
        def failed():
            result=scope.ctx.call('recording.inspect',{'id':value.id}).get('lastExport') or {}
            return result.get('status')=='failed' and result.get('path')==path
        scope.ctx.wait(failed,'recoverable export failure at the chosen path',timeout=30)
        scope.ctx.wait(lambda: scope.ctx.call('recording.review',{'id':value.id,'action':'inspect'})['errorDetails']['visible'],
                       'the chooser export failure reaches the review')
    finally:
        restore()
    return Fixture(value,retry_path=path)
