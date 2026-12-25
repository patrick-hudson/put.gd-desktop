"""The check of put.gd after a login: it passes when everything works, and notices each thing that doesn't."""
import argparse
import datetime
import json
import os
import shutil
import subprocess
import time

import pytest

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401
from tools.lab.map_suite import guest, proof, results
from tools.lab.map_suite.api import CouldntRun, PASSED
from tools.lab.map_suite.checks import background
from tools.lab.surface_map import proven

SHOWN = ['after a login put.gd runs by itself', 'after a login its icon is in the bar', 'after a login it shows no window',
         'where the desktop shows no icons its window comes up by itself after about ten seconds']


class Desktop(guest.Guest):
    """A desktop with a put.gd that does what it should, but for its TROUBLE. Each look takes two seconds."""
    trouble, takes = None, 1        # put.gd is ready so many seconds after its start

    def __init__(self, out, desktop='kubuntu-kde-wayland', red=None):
        self.check_out = self.out = out
        self.desktop, self.package, self.recipe = desktop, 'deb', guest.CHECKS['background.start']
        self.red, self.broken = red, False
        self.bar, self.entry, self.runs = 'fedora-gnome' not in desktop, '', None
        self.wanted = self.bar

    def ssh(self, script, timeout=60, check=True):
        if 'appindicatorsupport' in script:
            self.wanted = True
        elif script in (background.PLASMA, background.CINNAMON, background.BUDGIE, background.WAYBAR, background.OMARCHY, background.GNOME):
            self.wanted = self.trouble == 'icons stay'
        elif 'Hidden=true' in script:
            self.entry = ''
        elif script.startswith('sed '):
            words = script.replace('"$HOME/.config/autostart/putgd.desktop"', '').replace('sed -i', 'sed')
            self.entry = subprocess.run(['sh', '-c', words], input=self.entry, capture_output=True, text=True, check=True).stdout.replace('\n', '')
        return ''

    def reboot(self):
        self.bar, self.runs = self.wanted, 0 if self.entry else None
        self.started, self.entry = self.entry, 'Exec=/bin/sh start.sh --background'

    @property
    def icon(self):
        return self.bar and self.runs is not None and 'dbus-run-session' not in self.started and self.trouble != 'no icon'

    @property
    def window(self):
        """How long after put.gd's start its window comes."""
        if self.runs is None:
            return None
        if '--background' not in self.started or self.trouble == 'at once':
            return 1
        return None if self.icon or 'STARTED_FOR_UPLOAD' in self.started or self.trouble == 'never' else self.takes + 11

    def json(self, script, timeout=60):
        assert script == background.LOOK
        self.runs = None if self.runs is None else self.runs + 2
        shown = self.window and self.runs >= self.window
        ready = None if self.runs is None or self.runs < self.takes or self.trouble == 'no log' else 100 + self.takes
        return dict(tray=self.bar, icon=self.icon, now=100 + (self.runs or 0), clock=1000, silent=['IsStatusNotifierHostRegistered Connection timed out'] * (self.trouble == 'silent'),
                    ready=ready, programs=[] if self.runs is None else [['putgd', 100]]
                    + ([['putgd-ui', 100 + self.window]] if shown else []))

    def ask(self, command, timeout=120, **more):
        if command == 'call':
            return self.call(more['method'])
        if command == 'titles' and self.runs is not None:       # this look takes time too: a window may open between the two
            self.runs += 2
        if command == 'launch_at_login':
            self.entry = 'Exec=/bin/sh start.sh --background'
        return dict(titles=['put.gd'] if self.trouble != 'unread' and self.runs and self.window and self.runs >= self.window else [],
                    processes=[] if self.runs is None else [dict(pid=7)], comes_up={}).get(command)

    helper = property(lambda self: dict(pid=0, lastExit=dict(code=0) if self.trouble == 'came and went' else {}))

    def call(self, method):
        """As put.gd answers: the method diagnostics knows nothing of its windows or of the start-up files."""
        return {'diagnostics': dict(uncleanExit={}), 'ui.snapshot': dict(diagnostics=dict(ui=self.helper, loginStartup=dict(enabled=True, applied=False)))}[method]

    def frame(self, name):
        (self.check_out / (name + '.png')).touch()


@pytest.fixture(autouse=True)
def quick(monkeypatch):
    monkeypatch.setattr(background.time, 'sleep', lambda seconds: None)
    for name in ('ready_to_use', 'start'):
        monkeypatch.setattr(background, name, lambda g: None)


@pytest.mark.parametrize('desktop', sorted(guest.ASSETS))
def test_it_works_on_every_desktop(tmp_path, desktop):
    assert 'its window came up by itself, 11 s after put.gd was ready' in background.after_login(Desktop(tmp_path, desktop))
    assert [(p['name'], p['shown_by']) for p in proof.read(tmp_path)['shown']] == [('cli.launcher-background', words) for words in SHOWN]


@pytest.mark.parametrize('number', range(4))
def test_each_deliberate_failure_is_noticed_where_it_belongs(tmp_path, number):
    with pytest.raises(guest.Failed):
        background.after_login(Desktop(tmp_path, red=guest.CHECKS['background.start'].red[number]))
    found = proof.read(tmp_path)
    assert [p['shown_by'] for p in found['missed']] == SHOWN[number:number + 1]
    assert [p['shown_by'] for p in found['shown']] == SHOWN[:number]


@pytest.mark.parametrize('trouble, said', [('no icon', 'its icon is not in the bar'), ('at once', 'opened put.gd'), ('never', 'no window of put.gd came up')])
def test_a_put_gd_that_nobody_can_reach_or_that_is_in_the_way_fails(tmp_path, monkeypatch, trouble, said):
    monkeypatch.setattr(Desktop, 'trouble', trouble)
    with pytest.raises(guest.Failed, match=said):
        background.after_login(Desktop(tmp_path))


@pytest.mark.parametrize('after', [3, 24])
def test_a_window_that_comes_too_early_or_too_late_fails(tmp_path, monkeypatch, after):
    monkeypatch.setattr(Desktop, 'window', property(lambda g: None if g.icon or g.runs is None else g.takes + after))
    with pytest.raises(guest.Failed, match=r'its window came %d(\.0)? s after put.gd was ready' % after):
        background.after_login(Desktop(tmp_path))


def test_the_time_counts_from_when_put_gd_was_ready(tmp_path, monkeypatch):
    """On a slow computer its start alone takes nine seconds, and no window may come in the 25 after that."""
    monkeypatch.setattr(Desktop, 'takes', 9)
    g = Desktop(tmp_path)
    assert 'its window came up by itself, 11 s after put.gd was ready' in background.after_login(g)
    assert json.loads((tmp_path / 'login.json').read_text())['runs'] >= 34
    monkeypatch.setattr(Desktop, 'window', property(lambda g: None if g.icon or g.runs is None else 11))
    with pytest.raises(guest.Failed, match='its window came 2'):
        background.after_login(Desktop(tmp_path))


def test_a_window_that_only_one_look_saw_is_in_the_way_too(tmp_path, monkeypatch):
    look = Desktop.json

    def once(g, script):
        seen = look(g, script)
        if g.runs and 8 < g.runs < 14:
            seen['programs'].append(['putgd-ui', 105])
        return seen
    monkeypatch.setattr(Desktop, 'json', once)
    with pytest.raises(guest.Failed, match='opened a window'):
        background.after_login(Desktop(tmp_path))
    assert [p['shown_by'] for p in proof.read(tmp_path)['missed']] == SHOWN[2:3]


def test_a_window_that_nobody_saw_is_known_to_put_gd(tmp_path, monkeypatch):
    monkeypatch.setattr(Desktop, 'trouble', 'came and went')
    with pytest.raises(guest.Failed, match='opened a window'):
        background.after_login(Desktop(tmp_path))
    assert [p['shown_by'] for p in proof.read(tmp_path)['missed']] == SHOWN[2:3]
    monkeypatch.setattr(Desktop, 'trouble', None)
    monkeypatch.setattr(Desktop, 'helper', property(lambda g: dict(pid=0, lastExit={}) if g.bar else dict(pid=7, lastExit=dict(code=0))))
    with pytest.raises(guest.Failed, match='came and went'):
        background.after_login(Desktop(tmp_path))


@pytest.mark.parametrize('trouble, said', [('silent', 'did not answer: IsStatusNotifierHostRegistered Connection timed out'), ('no log', 'does not say when it was ready')])
def test_no_answer_says_nothing_about_put_gd(tmp_path, monkeypatch, trouble, said):
    monkeypatch.setattr(Desktop, 'trouble', trouble)
    with pytest.raises(CouldntRun, match=said):
        background.after_login(Desktop(tmp_path))
    assert not proof.read(tmp_path)['missed']


def test_one_question_without_an_answer_is_asked_again(tmp_path, monkeypatch):
    look, looks = Desktop.json, []

    def json_(g, script):
        looks.append(1)
        return dict(look(g, script), **(dict(silent=['timed out'], tray=False) if len(looks) % 3 else {}))
    monkeypatch.setattr(Desktop, 'json', json_)
    assert 'its window came up by itself' in background.after_login(Desktop(tmp_path))


def test_a_put_gd_that_started_this_very_moment_runs(tmp_path):
    g = Desktop(tmp_path)
    g.json = lambda script: dict(tray=True, icon=False, silent=[], now=50.0, clock=1000, ready=None, programs=[['putgd', 50.0]])
    seen = background.looked(g)
    assert seen['runs'] == 0 and seen['runs'] is not None and seen['ready'] is None


@pytest.mark.parametrize('takes, step', [(1, 4), (1, -4), (12, 0)])
def test_a_clock_that_is_set_says_nothing_about_put_gd(tmp_path, monkeypatch, takes, step):
    """Set while put.gd is watched, or before the first look: then put.gd seems to have needed longer than it ever does."""
    look, looks = Desktop.json, []

    def json_(g, script):
        looks.append(1)
        return dict(look(g, script), clock=1000 + step * (len(looks) > 3))
    monkeypatch.setattr(Desktop, 'takes', takes)
    monkeypatch.setattr(Desktop, 'json', json_)
    with pytest.raises(CouldntRun, match='clock was set'):
        background.after_login(Desktop(tmp_path))
    assert not proof.read(tmp_path)['missed']


def test_when_put_gd_was_ready_is_reckoned_only_once(tmp_path):
    g, ready = Desktop(tmp_path), iter([None, 41.0, 45.0])
    g.json = lambda script: dict(tray=True, icon=False, silent=[], now=50.0, clock=1000, ready=next(ready), programs=[['putgd', 40.0]])
    seen = background.looked(g)
    assert seen['ready'] is None
    assert [(seen := background.looked(g, seen))['ready'] for _ in range(2)] == [9, 9]


def test_a_window_program_without_put_gds_window_fails_where_the_list_shows_others(tmp_path, monkeypatch):
    ask = Desktop.ask
    monkeypatch.setattr(Desktop, 'trouble', 'unread')
    monkeypatch.setattr(Desktop, 'ask', lambda g, command, *more, **words: ['Editor'] if command == 'titles' and not g.bar else ask(g, command, *more, **words))
    with pytest.raises(guest.Failed, match='no window of put.gd came up'):
        background.after_login(Desktop(tmp_path))


def test_a_desktop_that_keeps_its_icons_says_nothing_about_the_window(tmp_path, monkeypatch):
    monkeypatch.setattr(Desktop, 'trouble', 'icons stay')
    for number, desktop in enumerate(sorted(set(guest.ASSETS) - set(background.ALWAYS_ICONS))):
        (tmp_path / str(number)).mkdir()
        with pytest.raises(CouldntRun, match='still shows icons') as said:
            background.after_login(Desktop(tmp_path / str(number), desktop))
        assert not isinstance(said.value, guest.NotHere)


FOUR = ['aurora-kde-wayland', 'debian-kde-wayland', 'fedora-budgie-wayland', 'kubuntu-kde-wayland']


@pytest.mark.parametrize('desktop', FOUR)
def test_four_desktops_pass_with_the_first_half_and_say_so(tmp_path, monkeypatch, desktop):
    monkeypatch.setattr(Desktop, 'trouble', 'icons stay')
    said = background.after_login(Desktop(tmp_path, desktop))
    name = 'Budgie' if 'budgie' in desktop else 'Plasma'
    assert "can't occur here: %s tells every program that it shows icons, even with the tray taken out of the bar" % name in said
    assert results.sentence(said) == said           # nothing of it is cut off
    assert [p['shown_by'] for p in proof.read(tmp_path)['shown']] == SHOWN[:3]
    line, = (a['shows'] for a in json.loads(proven.AGREED.read_text()) if (a['recipe'], a.get('desktop')) == ('background.start', desktop) and 'shows' in a)
    assert background.CANT_OCCUR % name in line     # the page says the same, beside each pass there
    row, = proven.with_limits([dict(recipe='background.start', desktop=desktop, package='deb', result='passed')])
    assert row['shows'] == line


def test_only_those_four_are_named():
    assert sorted(background.ALWAYS_ICONS) == FOUR
    assert sorted(a['desktop'] for a in json.loads(proven.AGREED.read_text()) if a['recipe'] == 'background.start') == FOUR


@pytest.mark.parametrize('number', range(4))
def test_there_the_first_three_breaks_count_and_the_last_cannot_occur(tmp_path, monkeypatch, number):
    monkeypatch.setattr(Desktop, 'trouble', 'icons stay')
    red = guest.CHECKS['background.start'].red[number]
    with pytest.raises(guest.NotHere if red is background.stays_silent else guest.Failed):
        background.after_login(Desktop(tmp_path, red=red))
    assert [p['shown_by'] for p in proof.read(tmp_path)['missed']] == SHOWN[:3][number:number + 1]


@pytest.mark.parametrize('desktop', FOUR)
@pytest.mark.parametrize('number', range(3))
def test_there_one_of_the_first_three_that_goes_unnoticed_is_not_left_out(tmp_path, monkeypatch, number, desktop):
    class Again(Desktop):
        tag, end = 'v26.1224.11720-nightly', None

        def go_back(self, name):
            self.__dict__.update({k: v for k, v in Desktop(self.out, self.desktop).__dict__.items() if k in ('bar', 'entry', 'runs', 'wanted')})

    def unnoticed(g):
        pass
    monkeypatch.setattr(Desktop, 'trouble', 'icons stay')
    check = guest.CHECKS['background.start']
    red = list(check.red)
    monkeypatch.setattr(background, red[number].__name__, unnoticed)
    red[number] = unnoticed
    assert "can't occur here" in background.after_login(Desktop(tmp_path, desktop, red=unnoticed))
    (tmp_path / 'all').mkdir()
    done = guest.every_break(Again(tmp_path / 'all', desktop), argparse.Namespace(**{**vars(check), 'red': tuple(red)}))
    assert done['result'] == PASSED
    assert [b['name'] for b in done['breaks'] if b['result'] == PASSED] == ['unnoticed'] and [o['name'] for o in done['leftOut']] == ['stays_silent']


def test_there_an_unanswered_question_is_no_pass(tmp_path, monkeypatch):
    look = Desktop.json
    monkeypatch.setattr(Desktop, 'trouble', 'icons stay')
    monkeypatch.setattr(Desktop, 'json', lambda g, script: dict(look(g, script), **(dict(silent=['timed out']) if (g.check_out / 'after-login.png').exists() else {})))
    with pytest.raises(CouldntRun, match='did not answer'):
        background.after_login(Desktop(tmp_path))


def test_start_up_files_that_do_not_come_leave_their_times_and_put_gds_own_answer(tmp_path, monkeypatch):
    asked, ask, ssh = [], Desktop.ask, Desktop.ssh

    def without_files(g, command, timeout=120, **more):
        if command == 'launch_at_login':
            raise CouldntRun('the start-up files changing did not happen in 15 s')
        return ask(g, command, timeout, **more)
    monkeypatch.setattr(Desktop, 'ask', without_files)
    monkeypatch.setattr(Desktop, 'ssh', lambda g, script, *more, **words: asked.append(script) or ssh(g, script, *more, **words))
    with pytest.raises(CouldntRun, match='start-up files changing'):
        background.after_login(Desktop(tmp_path))
    assert background.FILES in asked
    assert json.loads((tmp_path / 'start-up.json').read_text()) == dict(enabled=True, applied=False)


def test_a_window_that_the_list_of_windows_leaves_out_is_noticed_too(tmp_path, monkeypatch):
    """On Mint the list stayed empty while put.gd's window was open after the login."""
    monkeypatch.setattr(Desktop, 'trouble', 'unread')
    with pytest.raises(guest.Failed, match='opened a window'):
        background.after_login(Desktop(tmp_path, red=background.with_a_window))
    with pytest.raises(CouldntRun, match='nothing tells whether the window is there'):
        background.after_login(Desktop(tmp_path))


def tool(folder, name, script):
    path = folder / 'bin' / name
    path.parent.mkdir(exist_ok=True)
    path.write_text('#!/bin/sh\n' + script)
    path.chmod(0o755)


def run(folder, script):
    subprocess.run(['sh', '-c', script], check=True, timeout=20, env={**os.environ, 'HOME': str(folder), 'PATH': '%s/bin:%s' % (folder, os.environ['PATH'])})
    return (folder / 'set').read_text().splitlines() if (folder / 'set').exists() else []


@pytest.mark.parametrize('script, before, after', [
    (background.FEDORA, "['putgd@put.gd']", "['putgd@put.gd', 'appindicatorsupport@rgcjonas.gmail.com']"),
    (background.FEDORA, '@as []', "['appindicatorsupport@rgcjonas.gmail.com']"),
    (background.CINNAMON, "['panel1:left:0:menu@cinnamon.org:0', 'panel1:right:1:xapp-status@cinnamon.org:3', 'panel1:right:0:systray@cinnamon.org:2']",
     "['panel1:left:0:menu@cinnamon.org:0']")])
def test_only_the_place_for_icons_is_changed_in_the_settings_of_fedora_and_cinnamon(tmp_path, script, before, after):
    tool(tmp_path, 'gsettings', 'if [ "$1" = get ]; then cat <<"X"\n%s\nX\nelse printf "%%s\\n" "$4" >> "$HOME/set"; fi\n' % before)
    assert run(tmp_path, script) == [after]


def test_gnome_itself_switches_only_the_place_for_icons_off(tmp_path):
    """Ubuntu's is on because the kind of session says so, and stands in no setting: a change of the settings alone does nothing."""
    tool(tmp_path, 'gnome-extensions', """if [ "$*" = 'list --enabled' ]; then printf '%s\\n' putgd@put.gd ubuntu-appindicators@ubuntu.com ding@rastersoft.com
else echo "$*" >> "$HOME/set"; fi
""")
    assert run(tmp_path, background.GNOME) == ['disable ubuntu-appindicators@ubuntu.com']


def test_plasma_loses_the_tray_in_its_panel(tmp_path):
    for name in ('busctl', 'sleep'):
        tool(tmp_path, name, 'printf \'%s\\n\' "$0 $*" >> "$HOME/set"')
    panel, wait = run(tmp_path, background.PLASMA)
    assert "widgets('org.kde.plasma.systemtray')" in panel and 'w.remove()' in panel
    assert int(wait.split()[-1]) > 10


def test_only_the_place_for_icons_is_taken_out_of_budgies_panel(tmp_path):
    tool(tmp_path, 'dconf', '''if [ "$*" = 'dump /com/solus-project/budgie-panel/' ]; then cat <<"X"
[applets/{aa-1}]
name='Clock'

[applets/{bb-2}]
name='System Tray'

[panels/{cc-3}]
applets=['aa-1', 'bb-2']
X
elif [ "$1" = write ]; then printf '%s\\n' "$2 $3" >> "$HOME/set"; fi
''')
    assert run(tmp_path, background.BUDGIE) == ["/com/solus-project/budgie-panel/panels/{cc-3}/applets ['aa-1']"]


@pytest.mark.parametrize('text', ['{\n  "modules-right": ["tray", "clock"],\n  "tray": {"spacing": 8}\n}', '{\n  "modules-right": [\n    "tray"\n  ],\n  "tray": {"spacing": 8}\n}',
                                  '{"layer":"top","modules-right":["tray"],"tray":{"spacing":8}}', '{\n "modules": ["clock", "tray"],\n "tray": {"spacing": 8}\n}'])
def test_only_the_place_for_icons_is_taken_out_of_waybar(tmp_path, text):
    path = tmp_path / '.config/waybar/config.jsonc'
    path.parent.mkdir(parents=True)
    path.write_text(text)
    run(tmp_path, background.WAYBAR)
    assert json.loads(path.read_text()) == json.loads(text.replace('"tray"', '"custom/none"', 1))


@pytest.mark.parametrize('tray', [dict(id='omarchy.tray'), 'omarchy.tray'])
def test_only_the_place_for_icons_is_taken_out_of_omarchys_bar(tmp_path, tray):
    path = tmp_path / '.config/omarchy/shell.json'
    path.parent.mkdir(parents=True)
    bar = lambda *right: dict(idle=dict(lock=300), bar=dict(position='top', layout=dict(gap=4, left=[dict(id='omarchy.menu'), 'omarchy.clock'], right=[*right])))
    path.write_text(json.dumps(bar(tray, dict(id='omarchy.power'))))
    run(tmp_path, background.OMARCHY)
    assert json.loads(path.read_text()) == bar(dict(id='omarchy.power'))


def look(folder):
    done = subprocess.run(['sh', '-c', background.LOOK], capture_output=True, text=True, check=True, timeout=20,
                          env={**os.environ, 'HOME': str(folder), 'XDG_STATE_HOME': '', 'PATH': '%s/bin:%s' % (folder, os.environ['PATH'])})
    return json.loads(done.stdout)


def test_the_look_finds_nothing_where_there_is_nothing(tmp_path):
    tool(tmp_path, 'busctl', """echo '{"type":"b","data":[false]}'\n""")
    seen = look(tmp_path)
    assert (seen['tray'], seen['icon'], seen['silent'], seen['ready']) == (False, False, [], None) and seen['now'] > 0


@pytest.mark.parametrize('question', ['NameHasOwner', 'IsStatusNotifierHostRegistered', 'RegisteredStatusNotifierItems'])
def test_the_look_tells_no_answer_from_no(tmp_path, question):
    tool(tmp_path, 'busctl', """case "$*" in *%s*) echo 'Call failed: Connection timed out' >&2; exit 1;; *NameHasOwner*) echo '{"type":"b","data":[true]}';;
*Items*) echo '{"type":"as","data":[]}';; *) echo '{"type":"b","data":true}';; esac\n""" % question)
    silent = look(tmp_path)['silent']
    assert len(silent) == 1 and question in silent[0] + ' NameHasOwner' and 'timed out' in silent[0]


@pytest.mark.parametrize('name, ours', [(':1.7/StatusNotifierItem', True), (':1.7@/org/ayatana/NotificationItem/putgd', True), ('org.kde.StatusNotifierItem-7-1', True),
                                        (':1.70/StatusNotifierItem', False)])
def test_the_look_knows_put_gds_icon_and_start_by_its_program(tmp_path, name, ours):
    """A real program with put.gd's name runs, and the desktop answers with an icon under each kind of name there is."""
    putgd = tmp_path / 'putgd'
    shutil.copy(os.path.realpath(shutil.which('sh')), putgd)
    with subprocess.Popen([putgd, '-c', 'read _'], stdin=subprocess.PIPE) as program:
        try:
            tool(tmp_path, 'busctl', """for last; do :; done
case "$* " in
*' NameHasOwner s  '*) echo 'Invalid bus name' >&2; exit 1;;
*' NameHasOwner '*) echo '{"type":"b","data":[true]}';;
*' IsStatusNotifierHostRegistered '*) echo '{"type":"b","data":true}';;
*' RegisteredStatusNotifierItems '*) echo '{"type":"as","data":["/org/ayatana/NotificationItem/other",":1.9/StatusNotifierItem","%s"]}';;
*' GetConnectionUnixProcessID s :1.7 '*|*' GetConnectionUnixProcessID s org.kde.StatusNotifierItem-7-1 '*) echo '{"type":"u","data":[%d]}';;
*' GetConnectionUnixProcessID '*) echo '{"type":"u","data":[1]}';;
esac
""" % (name, program.pid))
            now, logs = float(open('/proc/uptime').read().split()[0]), tmp_path / '.local/state/putgd/logs'
            logs.mkdir(parents=True)
            said = lambda pid, message, ago: json.dumps(dict(time=datetime.datetime.fromtimestamp(time.time() - ago, datetime.timezone.utc).isoformat(timespec='milliseconds').replace('+00:00', 'Z'),
                                                             pid=pid, message=message),
                                                        separators=(',', ':')) + '\n'
            (logs / 'putgd-1.jsonl').write_text(said(program.pid, 'Resident started', 900))
            (logs / 'putgd-2.jsonl').write_text(said(program.pid, 'Resident started', 0) + said(program.pid, 'Other', 0) + said(1, 'Resident started', 0) + '{"half')
            # Logs of earlier starts with the same number come later by their names, and another line only speaks of the words.
            (logs / 'putgd-3.jsonl').write_text(said(program.pid, 'Resident started', 700) + said(program.pid, 'Not "Resident started"', 0)
                                                + json.dumps(dict(time='2026-12-24T00:00:00.000Z', pid=program.pid, message='x', said='Resident started')) + '\n')
            seen = look(tmp_path)
        finally:
            program.stdin.close()
    assert (seen['tray'], seen['icon'], seen['silent']) == (True, ours, []) and abs(seen['ready'] - now) < 1
    assert any(found == 'putgd' and abs(at - now) < 10 for found, at in seen['programs'])
