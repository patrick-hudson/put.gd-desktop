"""Two buttons of a recording that have no other check: Microphone on the controls, and Cancel export in the review window.

Only a simulated microphone is ever opened (virtual_mic.py): a silent output of our own whose sound comes out of an input of our own.
The test plays its tone into that. What is judged is the level as it is drawn on the bar, and the sound in the saved file.
"""
from __future__ import annotations

import json
import shlex

from tools.lab.surface_driver.api import RecipeFailed, recipe
from tools.lab.surface_driver.fixtures.recordings import grade, shown as at_the_ends, take
from . import in_turn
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

    def _run(self, words):
        return self.ctx.shell(OUTSIDE + shlex.quote(self.program) + ' ' + words + ' --state ' + shlex.quote(self.state))

    def _remove(self):
        self.quiet()
        if self.ctx.shell('test -e ' + shlex.quote(self.state))['returncode']:
            return
        # put.gd lets go of it first, or the sound server would hand it another input.
        if active := _call(self.ctx, 'recording.capabilities', cleanup=True).get('active'):
            _cancel_record(self.ctx, active)
        gone = self._run('remove')
        if gone['returncode'] or json.loads(gone['stdout'])['left']:
            raise RecipeFailed('the simulated microphone is still there')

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
    """Record while SOUND plays into the microphone, and save a copy. Returns its path and where its marker tone has to be."""
    take(ctx, rid, sound)
    _state(ctx, rid, 'reviewing')
    path = _env(ctx)['output_dir'] + '/' + name + '.mp4'
    _call(ctx, 'recording.saveCopy', {'id': rid, 'path': path})
    ended = ctx.wait(lambda: e if (e := _inspect(ctx, rid).get('lastExport')) and e.get('path') == path and e['status'] != 'exporting' else None, 'the copy is written', timeout=120)
    ctx.expect(ended['status'] == 'saved', 'the copy is saved')
    return path, at_the_ends(ctx, rid)['marker']


def _heard(ctx, saved):
    path, marker = saved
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
    in_turn.found(ctx, saved_with='Microphone on', the_file=facts, wrong=problems)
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
            microphone.play()
            in_turn.look(ctx, microphone.quiet, lambda: _rises(ctx), microphone.play, shows=RISES, kept='level-with-the-tone')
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
