"""Fresh production captures of the existing visible cover_player pattern."""
import json
from pathlib import Path
import re
import shlex
import time

from ..api import RecipeBlocked, RecipeFailed
from . import consent, counter_pattern, media
from .base import Fixture, require_owned_session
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
    source=source.replace("if command == 'quit':", "if command == 'freeze' and state['pipeline'] is not None:\n            state['pipeline'].set_state(Gst.State.PAUSED)\n        if command == 'resume' and state['pipeline'] is not None:\n            state['pipeline'].set_state(Gst.State.PLAYING)\n        if command == 'raise':\n            window.present()\n        if command == 'quit':")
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
        return covered if covered and any(r.get('state')=='playing' for r in records) else None
    info=scope.ctx.wait(ready,'visible synthetic scrolling pattern',timeout=20)
    x,y,w,h=info['rect']
    rect=[x+(w-640)//2,y+(h-320)//2,640,320]
    def command(value):
        scope.python('import os\nfd=os.open('+repr(fifo)+',os.O_WRONLY|os.O_NONBLOCK)\nos.write(fd,'+repr((value+'\n').encode())+');os.close(fd)')
    if info['rect']!=desktop['logical'][0]['rect']:
        raise RecipeBlocked('synthetic cover moved away from the observed first logical head',issue=664)
    return Fixture(synthetic=True,rect=rect,screens=[group['rect'] for group in desktop['logical']],output_dir=scope.root+'/out',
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
 stopped=call('recording.stop')
 if tone and tone.poll() is not None:print(json.dumps({'silent':True}));raise SystemExit
finally:
 if tone:tone.terminate();tone.wait()
print(json.dumps({'pauses':[[(asked-began)*1000,(paused-first)*1000,(again-paused)*1000,(resumed-asked)*1000]],'stopped':stopped}))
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
    heard=ctx.shell(runtime+'python3 -c '+shlex.quote('import sys;sys.path.insert(0,sys.argv[1]);import virtual_mic;print(virtual_mic.heard_peak(*sys.argv[2:]))')
                    +' '+' '.join(map(shlex.quote,(scope.root,sink,sink+'.monitor'))))
    if heard['returncode'] or not heard['stdout'].strip().isdigit() or int(heard['stdout'])<500:
        raise RecipeBlocked('the private sound output carries no sound here',issue=1364)
    scope.restart({'PULSE_SERVER':'unix:'+server})
    tone=scope.root+'/tone.s16'
    grade(scope.ctx,'tone',tone,str(sum(TAKE[k] for k in ('before','pause','after'))+4),*map(str,TAKE['marker']))
    return Fixture(sink=sink,tone=tone,server='unix:'+server)


def grade(ctx, mode, *arguments):
    """Run clips.py on the target. (problems, facts), or None for the tone."""
    root=ctx._fixture_manager.scope.root
    reply=ctx.shell('python3 '+shlex.quote(root+'/clips.py')+' '+' '.join(shlex.quote(a) for a in (mode,*arguments)),timeout=150)
    if mode=='tone' and not reply['returncode']:return None
    if reply['returncode'] not in (0,3):raise RecipeBlocked('the clip grader itself failed')
    value=json.loads(reply['stdout'])
    if 'unjudged' in value:raise RecipeBlocked('the clip could not be judged here: '+value['unjudged'],issue=672)
    return value['problems'],value['facts']


def take(ctx, identity, sound=None):
    """Start, pause, resume and stop on the target's own clock: SSH is too slow to time a pause."""
    root=ctx._fixture_manager.scope.root
    request={'socket':ctx.target.socket,'id':identity,**{k:TAKE[k] for k in ('before','pause','after')},**(sound or {})}
    reply=ctx.shell('python3 -c '+shlex.quote(TAKE_PROGRAM)+' '+shlex.quote(json.dumps(request)),timeout=60)
    if reply['returncode']:raise RecipeBlocked('the timed recording commands did not run')
    value=json.loads(reply['stdout'])
    if 'silent' in value:raise RecipeBlocked('the test tone stopped playing',issue=1364)
    if 'refused' in value:raise RecipeFailed(value['refused']+' was refused: '+value['code'])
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


def capture(scope, scene, *, seconds=4.5, automatic=False):
    ctx=scope.ctx
    scene.command('raise')
    # Observe the portal before prepare: consent is driven only for this request.
    watch=consent.start(scope, target=scene.prepare.get('target'))
    prepared=ctx.call('recording.prepare',scene.prepare)
    identity=prepared.get('recordingId') or prepared.get('id')
    if not identity:raise RecipeBlocked('recording.prepare returned no identity',issue=672)
    track(scope,'recording.cancel',identity)
    consent.await_ready(scope,identity,watch,timeout=40)
    ctx.call('recording.start',{'id':identity})
    if automatic:
        ctx.wait(lambda:ctx.call('recording.inspect',{'id':identity})['state']=='reviewing',
                 'authentic recording byte-budget stop',timeout=75)
    else:
        # Keep wall output live and honor the recipe deadline while recording.
        until=time.monotonic()+seconds
        ctx.wait(lambda:time.monotonic()>=until,'four-second synthetic capture',timeout=seconds+2,interval=.2)
        ctx.call('recording.stop',{'id':identity})
    state=ctx.wait(lambda:(r if (r:=ctx.call('recording.inspect',{'id':identity}))['state']=='reviewing' else None),'private recording review',timeout=40)
    if state.get('durationUs',0)<4_000_000:
        raise RecipeFailed('synthetic recording is shorter than four seconds')
    path=scope.root+'/working/'+identity+'.mkv'
    if automatic:
        if state.get('stopReason')!='budget':
            raise RecipeFailed('recording stopped without the required byte-budget reason')
        source=actual_working(scope,identity)
        scope.python('import shutil\nshutil.copyfile('+repr(source)+','+repr(path)+')')
    if ctx.shell('test -s '+shlex.quote(path))['returncode']:
        raise RecipeBlocked('recording did not retain its actual working clip',issue=672)
    return identity,path


def recording(scope, *, automatic=False):
    """A fresh recording of the numbered pattern, open in review, and a copy of it from before any edit."""
    ctx=scope.ctx
    ctx.fixture('destination') # route/settings snapshot must precede prepare
    if automatic:
        # Only the noisy test picture fills a byte budget in time; the numbered one compresses too well.
        media.register(scope, outside_receipts=True)
        scene=ctx.fixture('events.recording-source')
        scope.patch({'limits':{'maxFileBytes':65*1024**2}})
    else:
        scene=ctx.fixture('counter-desktop')
    source=None
    for attempt in range(3):
        identity,_=capture(scope,scene,seconds=6,automatic=automatic)
        if automatic:break
        source=keep_source(ctx,identity)
        problems,facts=grade(ctx,'source',json.dumps({'path':source,'pauses':[]}))
        ctx.note('recording: '+json.dumps(facts,sort_keys=True))
        if not problems:break
        # The review recipes need a good clip to edit. A busy virtual machine holds the picture up now and
        # then; the recipes that judge recording itself never record twice.
        ctx.note('recorded again: '+'; '.join(problems))
        ctx.call('recording.cancel',{'id':identity})
        ctx.wait(lambda:ctx.call('recording.capabilities').get('active')!=identity,'the unusable recording is gone')
    else:
        raise RecipeFailed('the recording itself is wrong: '+'; '.join(problems))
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
    """Temporarily replace the owned working file and register its restoration."""
    working=actual_working(scope,identity)
    backup=scope.root+'/decoder-backup.mkv'
    scope.python('''import os
from pathlib import Path
p=Path(WORKING);backup=Path(BACKUP)
assert p.resolve()==p and p.is_file() and not backup.exists()
os.rename(p,backup)
try:
 with open(p,'xb') as f:f.write(b'synthetic invalid media')
except BaseException:
 os.rename(backup,p)
 raise
'''.replace('WORKING',repr(working)).replace('BACKUP',repr(backup)))
    def restore():
        scope.python('''import os
from pathlib import Path
p=Path(WORKING);backup=Path(BACKUP)
if backup.exists():
 assert backup.resolve()==backup and p.resolve()==p
 os.replace(backup,p)
'''.replace('WORKING',repr(working)).replace('BACKUP',repr(backup)))
    scope.defer('recording working bytes',restore,priority=300)
    return restore


def preview_error(scope):
    """Latch a genuine decoder failure, then restore bytes before real Retry."""
    value=scope.ctx.fixture('recording')
    restore=break_working(scope,value.id)

    scope.ctx.call('recording.review',{'id':value.id,'action':'seek','time':1_000_000})
    scope.ctx.wait(lambda:scope.ctx.call('recording.review',{'id':value.id,'action':'inspect'})['preview'].get('error'),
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
