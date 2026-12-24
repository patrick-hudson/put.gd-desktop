"""Two buttons of a recording that have no other check: Microphone on the controls, and Cancel in the review window while it exports.

Only a simulated microphone is ever opened (virtual_mic.py): a silent output of our own whose sound comes out of an input of our own.
The test plays its tone into that. What is judged is the level as it is drawn on the bar, and the sound in the saved file.
"""
from __future__ import annotations

import json
import re
import shlex
import time

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.fixtures.recordings import STOLEN, TAKE, TAKE_PROGRAM, _processor, _share, actual_working, grade, keep_source, pointer_beside
from . import in_turn
from .dialogs import choose_review_copy
from .recording import COVER, _cover, edit_now, uncut, undone
from .review import _by_words
from .selectors import RECORDS, _bar_click, _call, _cancel_record, _env, _inspect, _local, _ready, _state

LEVEL = 'Microphone level'      # what a screen reader calls it; it has no words on the screen
OUTSIDE = 'XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" python3 '      # the desktop's sound server is in the desktop's own folder
# Raw facts of a saved file, by the grader's own functions (clips.py).
HEARD = r"""
import json,sys
sys.path.insert(0,sys.argv[1])
import clips
path,plan=sys.argv[2],json.loads(sys.argv[3])
tracks=clips.container(path)[4]
picture=json.loads(clips.run(['ffprobe','-v','error','-select_streams','v:0','-show_entries','stream=duration','-of','json',path]))
facts={'tracks':tracks,'seconds':round(float(picture['streams'][0]['duration']),3)}
problems=[]
if tracks:
    levels=clips.sound(path)
    facts['tone']=round(sum(max(pair)>.01 for pair in zip(levels['kept'],levels['cut']))/max(1,len(levels['kept'])),2)
    problems=clips.recorded_sound(dict(plan,path=path),facts)
print(json.dumps({'facts':facts,'problems':problems}))
"""

# Waits until no recorder of this session's put.gd runs any more, and says how many still do. It takes up to two seconds after a cancel.
RECORDERS = r"""
import os,time
from pathlib import Path
mine=b'XDG_RUNTIME_DIR='+os.fsencode(os.environ['XDG_RUNTIME_DIR'])
def running():
    found=0
    for proc in Path('/proc').glob('[0-9]*'):
        try:found+=os.path.basename(os.readlink(proc/'exe')).split(' ')[0] in ('putgd-record','.putgd-record-wrapped') and mine in (proc/'environ').read_bytes().split(b'\0')
        except OSError:pass
    return found
until=time.monotonic()+10
while (left:=running()) and time.monotonic()<until:time.sleep(.2)
print(left)
"""
LATE = "the simulated microphone was removed while put.gd's recorder may still have run, which could then have opened another input"


class Microphone:
    """The only input that put.gd may open here, and what is played into it."""

    def __init__(self, ctx):
        self.ctx, self.scope, self.player = ctx, ctx._fixture_manager.scope, None
        output = ctx.fixture('private-sound')       # also starts put.gd anew, with the desktop's sound server
        self.server, self.tone = output.server, output.tone
        self.program, self.state = self.scope.root + '/virtual_mic.py', self.scope.root + '/microphone.json'
        self.scope.defer('simulated microphone', self._remove, priority=70)
        made = self._run('create --default --name putgd_mic_' + self.scope.token[:8])
        if made['returncode']:
            ctx.blocked('no simulated microphone can be made on this desktop: ' + (made['stderr'] or '').strip()[-120:])
        made = json.loads(made['stdout'])
        ctx.note('the simulated microphone carries sound, heard without put.gd: ' + json.dumps({k: made[k] for k in ('attempts', 'heardPeak')}))
        self.sink, self.source = made['sink'], made['source']
        self.long, self.silence = self.scope.root + '/long-tone.s16', self.scope.root + '/silence.s16'
        grade(ctx, 'tone', self.long, '90', '89', '90')
        self._shell('head -c "$(stat -c %%s %s)" /dev/zero > %s' % (shlex.quote(self.tone), shlex.quote(self.silence)))

    def _shell(self, script):
        done = self.ctx.shell(script)
        if done['returncode']:
            self.ctx.blocked('the test sound could not be prepared')
        return done['stdout']

    def _run(self, words, **how):
        return self.ctx.shell(OUTSIDE + shlex.quote(self.program) + ' ' + words + ' --state ' + shlex.quote(self.state), **how)

    def _remove(self):
        """Whatever goes wrong before: the desktop gets its own default input back, and the simulated microphone goes."""
        if self.ctx.shell('test -e ' + shlex.quote(self.state), cleanup=True)['returncode']:
            return
        ended = False
        try:
            try:
                self.quiet()
            finally:
                if active := _call(self.ctx, 'recording.capabilities', cleanup=True).get('active'):
                    _cancel_record(self.ctx, active)
        finally:
            try:
                # The controls follow the default input while they are open: they have to be gone before it is the real one again.
                left = self.ctx.shell('python3 -c ' + shlex.quote(RECORDERS), timeout=20, cleanup=True)
                ended = not left['returncode'] and left['stdout'].strip() == '0'
            finally:
                if not ended:
                    self.ctx.note(LATE)
                gone = self._run('remove', cleanup=True)
                if gone['returncode'] or json.loads(gone['stdout'])['left']:
                    raise RecipeFailed('the simulated microphone is still there')
        if not ended:
            raise RecipeFailed(LATE)

    def play(self):
        """The tone, until quiet()."""
        if not self.player:
            self.player = self.scope.launch(['pacat', '--playback', '--device=' + self.sink, '--rate=48000', '--channels=1', '--format=s16le', '--raw', self.long],
                                            environment={'PULSE_SERVER': self.server}, name='tone-%d' % len(self.scope.processes))

    def quiet(self):
        if self.player:
            self.scope.stop(self.player)
            self.player = None

    def sound(self, tone=True):
        """For take(): the tone with its marker, or as much silence, goes into the microphone while it records."""
        self.quiet()
        return {'sink': self.sink, 'server': self.server, 'tone': self.tone if tone else self.silence}


def _box(ctx):
    """The states of the Microphone box on the bar, as a person sees it."""
    boxes = [n for n in ctx.accessible({'owned': True, 'pid': ctx.geometry('bar')['pid'], 'role': 'check box', 'visible': True, 'showing': True}) if n['name'] == 'Microphone']
    return boxes[0]['states'] if len(boxes) == 1 else {}


def _on(ctx, rid):
    """Both the box and what put.gd is going to record."""
    box = _box(ctx)
    return bool(box.get('enabled') and box.get('checked') and _inspect(ctx, rid)['config']['audio'].get('microphone'))


def _off(ctx, rid):
    box = _box(ctx)
    return bool(box.get('enabled') and not box.get('checked') and not _inspect(ctx, rid)['config']['audio'].get('microphone'))


def _click(ctx):
    _bar_click(ctx, 'text:Microphone', window='bar-ready')


def _bar(ctx, on):
    """New controls, with the box as it is wanted. Returns the recording."""
    if active := _call(ctx, 'recording.capabilities').get('active'):
        _cancel_record(ctx, active)
        ctx.wait(lambda: _call(ctx, 'recording.capabilities').get('active') != active, 'the last recording is gone')
    rid = _ready(ctx)
    ctx.wait(lambda: _box(ctx).get('enabled'), 'the controls offer the microphone')
    right = _on if on else _off
    if not right(ctx, rid):
        _click(ctx)
    ctx.wait(lambda: right(ctx, rid), 'the box is ' + ('ticked' if on else 'empty'))
    return rid


def _level(ctx, label):
    """How much of the level bar is filled, from 0 to 1, in a picture of the controls that is kept as LABEL."""
    bar = ctx.geometry('bar')
    nodes = [n for n in ctx.accessible({'owned': True, 'pid': bar['pid'], 'name': LEVEL, 'visible': True, 'showing': True}) if n['rect']]
    ctx.expect(len(nodes) == 1, 'the controls have a level bar beside the box')
    x, y, w, h = nodes[0]['rect']
    from PIL import Image
    with Image.open(ctx.out / ctx.frame(label, window='bar').path) as picture:
        scale, picture = picture.width / bar['width'], picture.convert('RGB')
        # Along its middle, without the round ends.
        row = [picture.getpixel((round((x - bar['x'] + at) * scale), round((y - bar['y'] + h / 2) * scale))) for at in range(4, round(w) - 4)]
    empty = row[-1]
    return round(sum(sum(abs(a - b) for a, b in zip(colour, empty)) > 60 for colour in row) / len(row), 2)


RISES, EMPTY = 'the level rises while a tone plays into the microphone', 'the level stays empty in silence'
HAS, NONE = 'the saved file has the tone from its beginning to its end', 'with Microphone off the saved file has no sound'


def _rises(ctx):
    seen = []

    def filled():
        seen.append(_level(ctx, 'level-with-the-tone'))
        return seen[-1] > .1
    try:
        ctx.wait(filled, RISES, timeout=15)
    finally:
        in_turn.found(ctx, with_a_tone_playing='the level bar is filled to', shares=list(seen))


def _empty(ctx):
    """It falls back to nothing, and three more looks find it there."""
    seen = []

    def silent():
        seen.append(_level(ctx, 'level-in-silence'))
        return not any(seen[-4:]) and len(seen) >= 4
    try:
        ctx.wait(silent, EMPTY, timeout=30)
    finally:
        in_turn.found(ctx, in_silence='the level bar is filled to', shares=list(seen))


def _saved(ctx, rid, name, sound):
    """Record while SOUND plays into the microphone, and save a copy. Returns its path, where its marker tone has to be, and how much
    processor time the host kept from this machine meanwhile.

    This is recordings.take() without its wait for a quiet host: that is for how smoothly the picture runs, which is not judged here."""
    before = _processor(ctx)[0]
    request = {'socket': ctx.target.socket, 'id': rid, **{key: TAKE[key] for key in ('before', 'pause', 'after')}, **sound}
    reply = ctx.shell('python3 -c ' + shlex.quote(TAKE_PROGRAM) + ' ' + shlex.quote(json.dumps(request)), timeout=60)
    if reply['returncode']:
        ctx.blocked('the timed recording commands did not run')
    taken = json.loads(reply['stdout'])
    if 'silent' in taken:
        ctx.blocked('the test tone stopped playing')
    ctx.expect('refused' not in taken, 'put.gd records when it is told to: ' + str(taken.get('code', 'yes')))
    stolen, asked = _share(before, _processor(ctx)[0])['stolen'], taken['first'][1] - taken['first'][0]
    marker = [round((TAKE['marker'][0] - asked) * 1000), round(TAKE['marker'][0] * 1000)]      # the tone began just before that call, the recording inside it
    _state(ctx, rid, 'reviewing')
    path = _env(ctx)['output_dir'] + '/' + name + '.mp4'
    _call(ctx, 'recording.saveCopy', {'id': rid, 'path': path})
    ended = ctx.wait(lambda: e if (e := _inspect(ctx, rid).get('lastExport')) and e.get('path') == path and e['status'] != 'exporting' else None, 'the copy is written', timeout=120)
    ctx.expect(ended['status'] == 'saved', 'the copy is saved')
    return path, marker, stolen


def _heard(ctx, saved):
    path, marker, _ = saved
    reply = ctx.shell('python3 -c ' + ' '.join(map(shlex.quote, (HEARD, ctx._fixture_manager.scope.root, path, json.dumps({'marker': marker})))), timeout=120)
    if reply['returncode']:
        ctx.blocked('the sound of the saved file could not be read: ' + (reply['stderr'] or '').strip()[-160:])
    return json.loads(reply['stdout'])


def _has_the_tone(ctx, saved):
    heard = _heard(ctx, saved)
    facts, problems = heard['facts'], heard['problems']
    if not facts['tracks']:
        problems = ['it has no sound track']
    elif facts['tone'] < .9:
        problems.append('the tone is heard in %d %% of it' % round(facts['tone'] * 100))
    in_turn.found(ctx, saved_with='Microphone on', the_file=facts, wrong=problems, processor_time_missing=saved[2])
    if problems and saved[2] > STOLEN and not ctx.broken:
        ctx.blocked('the host was busy with something else, %s %% of the processor time was missing: %s' % (saved[2], '; '.join(problems)))
    ctx.expect(not problems, HAS + ('; ' + '; '.join(problems) if problems else ''))


def _has_none(ctx, saved):
    facts = _heard(ctx, saved)['facts']
    in_turn.found(ctx, saved_with='Microphone off, the same tone playing into it', the_file=facts)
    ctx.expect(not facts['tracks'], NONE + ('; it has a sound track, with the tone in %d %% of it' % round(facts.get('tone', 0) * 100) if facts['tracks'] else ''))


@recipe('bar.microphone', needs=RECORDS + ('private-sound',), timeout=1200, red=in_turn.red)
@in_turn.check
def microphone(ctx):
    """The box opens the microphone: its level follows the sound, and the saved file has it. With the box off the file has none."""
    microphone, saved = Microphone(ctx), {}
    offered = _call(ctx, 'recording.capabilities')['audio']
    if (offered.get('microphoneDevice') or {}).get('id') != microphone.source:
        ctx.expect(offered.get('microphone'), 'put.gd finds the microphone that this desktop has: ' + str(offered.get('microphoneReason')))
        ctx.blocked('put.gd would open another input than the simulated one')

    def record(name, tone=True, on=True, behind=None):
        rid = _bar(ctx, on)
        if behind is not None:
            _call(ctx, 'recording.audio', {'id': rid, 'microphone': behind})
        saved[on] = _saved(ctx, rid, name, microphone.sound(tone))
    with _local(ctx):
        try:
            rid = _bar(ctx, False)
            ticked, emptied = 'a click on the box turns the microphone on', 'another click turns it off'
            in_turn.act(ctx, lambda: _click(ctx), lambda: ctx.wait(lambda: _on(ctx, rid), ticked), shows=ticked, kept=in_turn.SCREEN)
            # A red run looks in silence first: a tone just before would still be on its way, and the level falls slowly.
            if not ctx.red:
                microphone.play()
            in_turn.look(ctx, microphone.quiet, lambda: _rises(ctx), microphone.play, shows=RISES, kept='level-with-the-tone')
            if not ctx.red:
                microphone.quiet()
            in_turn.look(ctx, microphone.play, lambda: _empty(ctx), microphone.quiet, shows=EMPTY, kept='level-in-silence')
            in_turn.act(ctx, lambda: _click(ctx), lambda: ctx.wait(lambda: _off(ctx, rid), emptied), shows=emptied, kept=in_turn.SCREEN)
            if not ctx.red:
                record('with-microphone')
            in_turn.look(ctx, lambda: record('silent', tone=False), lambda: _has_the_tone(ctx, saved[True]), lambda: record('with-microphone'), shows=HAS)
            if not ctx.red:
                record('without-microphone', on=False)
            in_turn.look(ctx, lambda: record('switched-on', on=False, behind=True), lambda: _has_none(ctx, saved[False]),
                         lambda: record('without-microphone', on=False), shows=NONE)
        finally:
            if active := _call(ctx, 'recording.capabilities', cleanup=True).get('active'):
                _cancel_record(ctx, active)
            microphone.quiet()
    in_turn.end(ctx)


LONG = 52                       # seconds of recording. put.gd makes an animated WebP of 60 at most, and the cut takes two away
ENOUGH = 5                      # so many seconds must an export take that is to be cancelled in its first one
SURE = 1                        # if it was still written so many seconds after the button went down, the click did not come too late
WHOLE = .9                      # a copy that plays less than this share of the uncancelled one was cut short, whenever it was finished
CUT = (2_000_000, 4_000_000)
RUNS = 'the copy is exported after its name was chosen'
STOPPED = 'Cancel stops the export and leaves no file where it was to go'
KEPT = 'the review still has the recording with its edits'
RIGHT = 'a second export makes the right file'


def _signature(info):
    return [info['edit'].get(key) for key in ('trimStart', 'trimEnd', 'cuts', 'masks')]


def _files(ctx, rid):
    """Everything in the folder the copy goes to, and the exports put.gd has in its own folder of this recording. A folder ends in a slash."""
    own = actual_working(ctx._fixture_manager.scope, rid).rsplit('/', 1)[0]
    listed = ctx.shell('ls -Ap %s; ls -A %s | grep "^export-"; true' % (shlex.quote(_env(ctx)['output_dir']), shlex.quote(own)))
    return sorted(listed['stdout'].split('\n')[:-1])


def _progress(ctx, rid):
    """How far put.gd says the export is, or None when none runs."""
    now = _inspect(ctx, rid)
    return (now.get('progress') or {}).get('exportFraction', 0) if now['state'] == 'exporting' else None


def _save(ctx, rid, path):
    """Save a copy…, and the name typed in the file window. put.gd is exporting when this returns."""
    ctx.click('saveCopy', window='review')
    ctx.wait(lambda: _call(ctx, 'recording.review', {'id': rid, 'action': 'inspect'})['fileDialog']['open'], 'Save a copy… opens the file window')
    choose_review_copy(ctx, rid, path, output_dir=_env(ctx)['output_dir'])


def _ended(ctx, rid, path, what, seconds):
    return ctx.wait(lambda: e if (e := _inspect(ctx, rid).get('lastExport')) and e.get('path') == path and e['status'] != 'exporting' else None, what, timeout=seconds)


def _does_not_run(ctx, rid, path, older):
    """There is nothing to cancel. Only a copy that is saved already was too quick for this check; anything else is put.gd's fault."""
    last = _inspect(ctx, rid).get('lastExport') or {}
    new = last != older and last.get('path') == path
    if new and last.get('status') == 'saved':
        ctx.blocked('the export was over before Cancel could be clicked')
    ctx.expect(False, RUNS + '; put.gd ' + ('calls it ' + str(last.get('status')) if new else 'began none'))


def _start(ctx, rid, path):
    """Begin an export to PATH by command, which takes no time as the file window does. When that was: (earliest, latest) of our clock."""
    asked = time.monotonic()
    _call(ctx, 'recording.saveCopy', {'id': rid, 'path': path})
    return asked, time.monotonic()


def _written(ctx, path):
    """When the copy at PATH was finished: (earliest, latest) of our clock, or None if it is not there. The file has the time of the computer it is on."""
    asked = time.monotonic()
    now, *finished = map(float, ctx.shell('date +%s.%N; stat -c %.9Y -- ' + shlex.quote(path))['stdout'].split())
    if not finished:
        return None
    finished, = finished
    return asked - (now - finished), time.monotonic() - (now - finished)


def _plays(export):
    """How many seconds the copy of this export plays, as put.gd says; None where it doesn't."""
    return export['durationUs'] / 1_000_000 if export.get('durationUs') else None


def _load(ctx):
    """How busy the computer was in the last minute."""
    return float(ctx.shell('cat /proc/loadavg')['stdout'].split()[0])


def _around(picture, place):
    """The button at PLACE, without the pixels beside it."""
    x, y, _ = place
    return picture.convert('RGB').crop((x - 24, y - 9, x + 24, y + 9))


def _same(one, other):
    """Two pictures of the button: what is drawn is the same, whatever a shade more or less."""
    from PIL import ImageChops
    changed = ImageChops.difference(one, other).convert('L').histogram()
    return sum(changed[40:]) <= .02 * one.width * one.height


def _uncancelled(ctx, rid, path):
    """An export that nobody cancels: how many seconds it takes at least, where Cancel is meanwhile and how that looks."""
    older, busy = _inspect(ctx, rid).get('lastExport') or {}, _load(ctx)
    pointer_beside(ctx)
    began = _start(ctx, rid, path)
    try:
        ctx.wait(lambda: _progress(ctx, rid) is not None, RUNS, timeout=10)
        place = ctx.place_of(_by_words(ctx, 'reviewExportCancel', 'Cancel'), window='review')
        looks = _around(ctx.target.capture_image(place[2]), place)
        running = _progress(ctx, rid) is not None
    except (RecipeBlocked, RecipeFailed):
        if _progress(ctx, rid) is None:
            _does_not_run(ctx, rid, path, older)
        raise
    if not running:
        _does_not_run(ctx, rid, path, older)
    ended = _ended(ctx, rid, path, 'the export that nobody cancels ends', 300)
    ctx.expect(ended['status'] == 'saved', 'the export that nobody cancels is saved')
    written = _written(ctx, path)
    ctx.expect(written, 'the export that nobody cancels is saved' + ('' if written else '; put.gd says so, but the file is not there'))
    takes = written[0] - began[1]
    ctx.shell('rm -- ' + shlex.quote(path))
    ctx.note('an export that nobody cancels takes %.1f s' % takes)
    if takes < ENOUGH:
        ctx.blocked('the whole export takes only %.1f seconds, too few to cancel it for certain' % takes)
    return {'takes': takes, 'plays': _plays(ended), 'place': place, 'looks': looks, 'load': busy}


def _cancel_export(ctx, rid, path, known):
    """The real click on Cancel, as soon as it is drawn where KNOWN has it. When the export began and when the button went down."""
    older = _inspect(ctx, rid).get('lastExport') or {}
    x, y, head = known['place']
    pointer_beside(ctx)
    began, last, seen = _start(ctx, rid, path), [], []

    def drawn(picture):
        last[:], seen[:] = [picture], [_same(_around(picture, known['place']), known['looks'])]
        return seen[0]
    while True:
        seen.clear()
        try:
            ctx.click_drawn(x, y, head, drawn)
            break
        except RecipeBlocked:
            if seen != [False]:
                raise       # it was drawn, or nobody looked yet: something else kept the click back
            if _progress(ctx, rid) is None:
                _does_not_run(ctx, rid, path, older)
            if time.monotonic() - began[1] > ENOUGH:
                ctx.blocked('Cancel is not drawn where it was during the export before')
    down, busy = ctx.pressed, _load(ctx)
    # What was on the screen right before the button went down.
    in_turn.picture(ctx, 'exporting', last[0].convert('RGB').crop((max(0, x - 420), max(0, y - 60), min(last[0].width, x + 420), min(last[0].height, y + 60))))
    ctx.note('Cancel was pressed at most %.1f s after the export began' % (down[1] - began[0]))
    return {'began': began, 'down': down, 'takes': known['takes'], 'plays': known['plays'], 'load': [known['load'], busy]}


def _stopped(ctx, rid, path, before, click=None):
    """CLICK is what _cancel_export() told, if Cancel was clicked."""
    ended = _ended(ctx, rid, path, STOPPED, 20)
    # The helper that types the name into the file window makes a folder of this name, to see that the window has arrived there.
    left = [name for name in _files(ctx, rid) if name not in before and not re.fullmatch('where-[0-9a-f]{8}/', name)]
    facts, went_on, saved = {}, None, []
    if click:
        facts = {'seconds_the_export_takes': round(click['takes'], 1), 'cancel_pressed_after_seconds': round(click['down'][1] - click['began'][0], 2),
                 'load_at_the_start_and_at_the_click': click['load']}
        if ended['status'] == 'saved':
            written, plays = _written(ctx, path), _plays(ended)
            facts['seconds_the_copy_plays'], facts['seconds_the_uncancelled_one_plays'] = plays, click['plays']
            if plays and click['plays'] and plays < WHOLE * click['plays']:
                saved.append('it plays %.1f seconds and not %.1f, so Cancel cut it short and kept the piece' % (plays, click['plays']))
            if written:
                went_on = written[0] - click['down'][1]
                facts['seconds_it_was_written_after_the_press'] = round(went_on, 2)
            else:
                saved.append('the file is not there')
    in_turn.found(ctx, the_export=ended['status'], files_left=left, **facts)
    if went_on is not None and went_on < SURE and not saved:
        ctx.blocked('the click on Cancel came too late to tell: the copy was finished %.1f seconds after it' % went_on)
    wrong = ['put.gd calls it ' + ended['status']] * (ended['status'] != 'cancelled') + ['left behind: ' + ', '.join(left)] * bool(left)
    wrong += saved
    if went_on is not None and went_on >= SURE:
        wrong.append('it was still written %.1f seconds after Cancel was pressed' % went_on)
    ctx.expect(not wrong, STOPPED + ('; ' + '; '.join(wrong) if wrong else ''))


def _still_there(ctx, rid, edits):
    seen = {}

    def there():
        now, window = _inspect(ctx, rid), _call(ctx, 'recording.review', {'id': rid, 'action': 'inspect'})
        seen.update(the_review_is=now['state'], on_the_screen=window['visible'], cuts=len(window['cuts']), covers=len(window['masks']))
        return seen == {'the_review_is': 'reviewing', 'on_the_screen': True, 'cuts': 1, 'covers': 1} and _signature(now) == edits
    try:
        ctx.wait(there, KEPT, timeout=5)
    finally:
        in_turn.found(ctx, **seen)


def _right(ctx, path, source):
    """Every picture of the file against the recording. A slow desktop draws the pattern less often than the file has pictures: the file
    may stand as still as the recording does, but no more."""
    problems, facts = grade(ctx, 'grade', json.dumps({
        'path': path, 'working': source['path'], 'format': 'webp', 'codec': '', 'fps': 15, 'trim': [0, None], 'cuts': [[at / 1000 for at in CUT]], 'size': None,
        'masks': [{'rect': COVER['rect'], 'start': COVER['start'] / 1000, 'end': COVER['end'] / 1000}], 'marks': False, 'numbers': None, 'sound': False}))
    # At 15 pictures a second it can have no more than that of the 30 that were recorded.
    could = min(source['pictures'] / source['seconds'], 15) * facts.get('endsMs', 0) / 1000
    if facts.get('pictures', 0) >= .7 * could:
        problems = [one for one in problems if not one.startswith('the export stands still')]
    in_turn.found(ctx, the_file=facts, wrong=problems)
    ctx.expect(not problems, RIGHT + ('; ' + '; '.join(problems) if problems else ''))


@recipe('review.cancel-export', needs=('file-dialog-fallback', *RECORDS), timeout=1500, red=in_turn.red)
@in_turn.check
def cancel_export(ctx):
    """Cancel while a copy is written stops it and leaves no half file. The recording and its edits stay, and the next copy is right."""
    with _local(ctx):
        rid = _ready(ctx)
        try:
            pointer_beside(ctx)     # a recording has the pointer in it, over the pattern's numbers
            _call(ctx, 'recording.start', {'id': rid})
            ctx.wait(lambda: _inspect(ctx, rid)['durationUs'] >= LONG * 1_000_000, 'the recording is long enough', timeout=LONG * 3, interval=2)
            _call(ctx, 'recording.stop', {'id': rid})
            info = _state(ctx, rid, 'reviewing')
            source = {'path': keep_source(ctx, rid)}
            source.update(grade(ctx, 'source', json.dumps({'path': source['path']}))[1])
            # A cover's place is given in the recording's own pixels, and judged in the pattern's.
            edit_now(ctx, {'op': 'addCut', 'start': CUT[0], 'end': CUT[1]}, {'op': 'addMask', 'mask': _cover(info)})
            _call(ctx, 'recording.review', {'id': rid, 'action': 'format', 'format': 'webp'})
            ctx.wait(lambda: _inspect(ctx, rid)['config']['format'] == 'webp', 'the format is taken')
            ctx.view('recording.review', {'id': rid, 'action': 'inspect'})
            edits, before = _signature(_inspect(ctx, rid)), _files(ctx, rid)
            folder = _env(ctx)['output_dir']
            path, second = folder + '/cancelled.webp', folder + '/without-the-cut.webp'

            known, click = _uncancelled(ctx, rid, folder + '/nobody-cancels.webp'), {}

            def cancelled():
                click.update(_cancel_export(ctx, rid, path, known))

            def left_alone():
                _save(ctx, rid, path)
                _ended(ctx, rid, path, 'the export that nobody cancels ends', 300)

            def once_more():
                ctx.shell('rm -- ' + shlex.quote(path))
                cancelled()

            def again(name):
                _save(ctx, rid, name)
                ctx.expect(_ended(ctx, rid, name, 'the second export ends', 300)['status'] == 'saved', 'the second export is saved')
                made.append(name)
            made = []
            if not ctx.red:
                cancelled()
            in_turn.look(ctx, left_alone, lambda: _stopped(ctx, rid, path, before, click), once_more, shows=STOPPED)
            in_turn.look(ctx, lambda: undone(ctx), lambda: _still_there(ctx, rid, edits), lambda: edit_now(ctx, {'op': 'redo'}), shows=KEPT)
            ctx.frame('after-cancel', window='review')
            if not ctx.red:
                again(path)     # the very name that was to have the first one

            def without_the_cut():
                uncut(ctx)
                again(second)

            def with_it():
                undone(ctx)
                again(path)
            in_turn.look(ctx, without_the_cut, lambda: _right(ctx, made[-1], source), with_it, shows=RIGHT)
        finally:
            _cancel_record(ctx, rid)
    in_turn.end(ctx)
