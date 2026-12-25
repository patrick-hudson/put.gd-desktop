"""One scrolling capture on a real desktop: the page, the person's hand, the capture and its saved image.

The page is a window this run opened (a browser, or a GTK or Qt text view) with
numbered rows. The hand is a real mouse and keyboard. What counts in the end is
the image put.gd saved, read back row by row, its end reason and its History row.
"""
from __future__ import annotations

import base64
import contextlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile
import time

from .. import leftovers
from ..api import DriverFailed, Frame, RecipeBlocked, RecipeFailed
from ..critical import armed
from .scroll_ruler import Layout, paint, score

HERE = Path(__file__).resolve().parent
PROGRAMS = {"scroll_host.py": HERE / "scroll_host.py", "scroll_ruler.py": HERE / "scroll_ruler.py",
            "uinput.py": HERE.parents[1] / "gui_fuzz" / "uinput.py", "desktop_input.py": HERE.parents[1] / "desktop_input.py"}
DISPLAY_SCALE = HERE / "display_scale.py"
BURSTS = (6, 2, 5, 4, 6, 5, 4, 3, 2)     # notches a person turns before the finger goes back
VIEWS = ("gtk", "qt")
BACKDROP = (0xc2, 0x19, 0xa0)            # round the page, a colour nothing else has
ENDED = ("done", "failed", "cancelled")
PLACED = ("scroll: bar at", "the Shell put the bar at")      # how put.gd's log says where the bar is
FIREFOX = '''user_pref("browser.aboutwelcome.enabled",false);user_pref("browser.shell.checkDefaultBrowser",false);
user_pref("datareporting.policy.dataSubmissionEnabled",false);user_pref("toolkit.telemetry.reportingpolicy.firstRun",false);
user_pref("browser.startup.homepage_override.mstone","ignore");user_pref("app.normandy.enabled",false);
user_pref("widget.gtk.overlay-scrollbars.enabled",false);user_pref("browser.translations.enable",false);
user_pref("termsofuse.bypassNotification",true);user_pref("browser.sessionstore.resume_from_crash",false);
user_pref("toolkit.legacyUserProfileCustomizations.stylesheets",true);
user_pref("browser.preonboarding.enabled",false);user_pref("browser.preonboarding.splashShown",true);
user_pref("browser.aboutwelcome.experimentsGate.enabled",false);
'''
CHROMIUM = ["--no-first-run", "--no-default-browser-check", "--password-store=basic", "--disable-session-crashed-bubble",
            "--disable-features=Translate,OverlayScrollbar", "--disable-component-update", "--disable-sync",
            "--force-color-profile=srgb"]    # else it paints the page in the monitor's own colours (Mint, 2026-12-23: 0,255,79 was 52,255,72)


def stopped_itself(log, view, rect):
    """The issue, where auto-scroll waits for the person although no mouse moved, or None. LOG: put.gd's lines about scrolling."""
    if not view or view.get("activity") != "paused":
        return None
    pauses = [i for i, line in enumerate(log) if "auto-scroll paused by" in line or "auto-scroll handed the wheel back" in line]
    if not pauses:
        return None
    if "(pointer_unavailable)" in log[pauses[-1]]:      # Hyprland's answer came late
        return 3110
    before = log[:pauses[-1]]
    step = next((m for line in reversed(before) if (m := re.search(r"scroll step: -?\d+ notches at (-?[\d.]+),(-?[\d.]+)", line))), None)
    moved = before and re.search(r"scroll: pointer at (-?[\d.]+),(-?[\d.]+) on the watch", before[-1])
    if step and moved and all(abs(float(at) - corner - float(turned)) <= 4 for at, corner, turned in zip(moved.groups(), rect, step.groups())):
        return 3338      # GNOME told late of put.gd's own way back from the page
    return None


class Scroll:
    def __init__(self, scope):
        self.scope, self.ctx = scope, scope.ctx
        self.folder = self.log = self.id = self.view = None
        self.numb = ()   # what a red run's hand no longer does
        self.left_out = False   # a red run leaves out the one step its check is about
        self.tucked = False     # a red run puts the editor's window away as soon as it is open
        self.short = 0          # by how much a red run's drag stops short of the region's edge
        self.called = "saved"   # the name of a saved picture in the evidence
        self.missed = None      # what a red run that breaks several things in turn has missed so far
        self.asked = 0.0        # when the newest capture was asked for, on the desktop's clock
        self.stays = False      # the editor stays open after the look at it
        self.plans = self.commands = self.shown = 0
        self.own_windows = None        # put.gd's windows from before the capture
        self.windows, self.spec, self.origin, self.mouse = [], {}, (0, 0), None
        self.profile = None     # the folder of the browser that shows the page now
        self.started = 0.0
        self.scaled = False
        self.patience = 5       # how long something may still lie where the capture was; longer where put.gd's notifications come up

    # --- setup: anything wrong here is the lab's fault, so it blocks at once ---

    def open(self, app="usual", *, rows=100, width=1000, height=720, header=0, footer=0, left=200, top=120,
             settings=None, max_height=None, shortcut="", **look):
        before = list(self.ctx.proved)
        try:
            return self._open(app, rows, width, height, header, footer, left, top, settings, max_height, shortcut, look)
        finally:
            self.ctx.proved = before  # getting ready proves nothing about the app

    def _open(self, app, rows, width, height, header, footer, left, top, settings, max_height, shortcut, look):
        scope = self.scope
        scope.ctx.fixture("app-profile")
        self.log = scope.root + "/record.log"
        scope.restart({"PUTGD_RECORD_DEBUG_LOG": self.log})
        local = {"destination": "local", "profileId": None, "shortcut": shortcut}
        preferences = {"scrollCaptureFromTop": False, "scrollCaptureAutoScroll": False, **(settings or {})}
        if max_height:
            preferences["scrollCaptureMaxHeight"] = max_height
        scope.patch({"actions": {"scroll": local, "edit": {**local, "shortcut": ""}}, "preferences": preferences})
        self.folder = scope.root + "/page"
        for name, path in PROGRAMS.items():
            scope.write(f"{self.folder}/{name}", path.read_bytes())
        self.show(app, rows=rows, width=width, height=height, header=header, footer=footer, left=left, top=top, **look)
        scope.launch(["python3", self.folder + "/scroll_host.py", "hand", self.folder], name="hand")
        scope.defer("the hand", self._drop_hand, priority=50)
        self._soon("hand-done.json", 10, "the test mouse could not be created")
        self.ctx.clear_screen()
        self.own_windows = leftovers.windows(self.ctx)
        return self.settle()

    def show(self, app, **spec):
        """Put one page on the screen, instead of the one shown before."""
        for running in self.windows:
            self.scope.stop(running)
        self._drop_profile()
        self.scope.python("from pathlib import Path\nfor name in ('state','address','command'):"
                          f"(Path({self.folder!r})/(name+'.json')).unlink(missing_ok=True)")
        self.app, self.spec, self.id, self.commands, self.shown = app, {**self.spec, **spec}, None, 0, self.shown + 1
        argv = ["python3", self.folder + "/scroll_host.py", app if app in VIEWS else "page", self.folder, json.dumps(self.spec)]
        self.windows = [self.scope.launch(self._native(argv) if app in VIEWS else argv, name=f"page{self.shown}")]
        if app not in VIEWS:
            self.windows.append(self._browser(app, self._soon("address.json", 10, "the page server did not start")["url"]))
        s = self.spec
        self._soon("state.json", 40, "the page never showed", lambda now: now["ready"]
                   and now["size"][0] >= s["left"] + s["width"] and now["size"][1] >= s["top"] + s["height"],
                   ended=self._page_ended)
        time.sleep(.5)
        self.origin = self._found() if s.get("window") else (0, 0)
        if app in VIEWS:
            self.spec["height"] = self.state()["tall"]

    SEEN = 20       # seconds until a page that says it is ready can be seen

    def _found(self):
        """Where a page in an ordinary window starts on the screen: its backdrop has a colour nothing else has.

        A page is ready before it can be seen: with a new profile Firefox may lay its logo over the whole window, for 3 to 10 seconds.
        A monitor can show the colour a little differently (Debian's: 193,31,159 instead of 194,25,160).
        """
        from PIL import Image, ImageChops
        end, box = time.monotonic() + self.SEEN, None
        while True:
            before, image = box, self.ctx.target.capture_image().convert("RGB")
            far = ImageChops.difference(image, Image.new("RGB", image.size, BACKDROP)).convert("L")
            box = far.point(lambda v: 255 * (v < 8)).getbbox()
            if box and box == before:       # and it no longer moves
                break
            if time.monotonic() > end:
                raise RecipeBlocked("the page's window is not on the screen" if not box else "the page's window does not come to rest")
            time.sleep(.3)
        scale = self.state()["dpr"]
        return round(box[0] / scale), round(box[1] / scale)

    def seen(self):
        """What the desktop itself showed of a page nobody numbered, most of the region apart: {page px: picture}."""
        height, end, shown = self.spec["height"], self.state()["max"], {}
        wide, tall = self.state()["size"]
        self.hand(["to", wide - 40, tall - 60])   # in the page's empty margin: a link under the pointer would change
        for y in [*range(0, int(end), height * 4 // 5), end]:
            self.page("top", y=y)
            time.sleep(.12)
            shown[round(self.state()["y"])] = self.on_screen()
        return shown

    def unlike(self, picture, shown):
        """Where a capture of the whole page differs from what the desktop showed of it, a band at a time.

        The edges of each screen are left out, except at the ends of the page.
        """
        from PIL import ImageChops
        scale, height = self.state()["dpr"], self.spec["height"]
        whole, wrong = round((max(shown) + height) * scale), []
        if picture.height != whole:
            wrong.append(f"it is {picture.height} px tall instead of {whole}")
        if picture.width != shown[max(shown)].width:
            wrong.append(f"it is {picture.width} px wide instead of {shown[max(shown)].width}")
        for y, screen in sorted(shown.items()):
            for top in range(0 if y == min(shown) else round(screen.height * .08),
                             screen.height - 23 if y == max(shown) else round(screen.height * .92), 24):
                at = (0, round(y * scale) + top, screen.width, round(y * scale) + top + 24)
                far = ImageChops.difference(picture.crop(at), screen.crop((0, top, screen.width, top + 24))).convert("L")
                off = sum(far.histogram()[64:])
                if off > screen.width * 24 * .01:
                    wrong.append(f"a different band at {at[1]} px")
        return wrong[:3] + ([f"{len(wrong) - 3} more"] if len(wrong) > 3 else [])

    def scale(self, wanted):
        """Set the display's scale. The one it had comes back at the end, or by itself after 15 minutes if this run dies."""
        if not self.scaled:
            before = self._display("read")
            if len(before["displays"]) != 1:
                raise RecipeBlocked("this check needs exactly one display")
            if before["displays"][0]["scale"] != 1:
                raise RecipeBlocked("this desktop is not at 100% to begin with")
            unit = "putgd-scroll-scale-" + self.scope.token[:8]
            manager = 'XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" '   # the run's own folder has no way to the user's services
            timer = self.ctx.shell(f'{manager}systemd-run --user --quiet --collect --on-active=900 --unit={unit} --setenv=PATH="$PATH" '
                                   + self._scaler("back", json.dumps(before)))
            if timer["returncode"]:
                raise RecipeBlocked("the timer that puts the display's scale back could not be set")

            def restore():
                self._display("back", json.dumps(before), cleanup=True)
                self.ctx.shell(f"{manager}systemctl --user stop {unit}.timer", cleanup=True)
            self.scope.defer("display scale", restore, priority=-950)
            self.scaled = True
        self._display("set", str(wanted))
        time.sleep(2)   # the panel and the windows settle
        self.ctx.target.screen_resized()

    @staticmethod
    def _scaler(*words):
        """The command that runs display_scale.py on the desktop. It needs no file there, so the timer can run it when all else is gone."""
        code, *words = (base64.b64encode(text.encode()).decode() for text in (DISPLAY_SCALE.read_text(), *words))
        start = "import base64,sys;code,*sys.argv[1:]=[base64.b64decode(v).decode() for v in sys.argv[1:]];exec(compile(code,sys.argv[0],'exec'))"
        return shlex.join(["python3", "-c", start, code, *words])

    def _display(self, *words, cleanup=False):
        reply = self.ctx.shell(self._scaler(*words), cleanup=cleanup)
        try:
            said = json.loads(reply["stdout"])
        except ValueError as error:
            raise RecipeBlocked("the display's scale could not be " + ("read" if words[0] == "read" else "changed")) from error
        if "cannot" in said:
            raise RecipeBlocked(said["cannot"])
        return said

    def screen(self):
        """The first screen in the desktop's own units."""
        return self.ctx.target.capture_image().size

    def settle(self):
        """The hand rests beside the region, where a still pointer changes nothing."""
        if self.spec["left"] >= 60:
            self.hand(["to", self.spec["left"] - 60, self.spec["top"] + self.spec["height"] // 2])
        for click in (False, True):
            if click:
                if self.spec["left"] < 60:
                    break
                self.hand(["click"])        # a person clicks the page beside its content; GNOME doesn't give every new window the keyboard
            state, deadline = self.state(), time.monotonic() + 5
            while not state["focus"] and time.monotonic() < deadline:   # a window that has just closed gives it back
                time.sleep(.2)
                state = self.state()
            if state["focus"]:
                break
        if not state["focus"]:
            raise RecipeBlocked("the page window did not get the keyboard focus")
        return state

    def _native(self, argv):
        """The desktop's own folders instead of the run's private ones: other apps are not under test."""
        return ["sh", "-c", 'exec env -u XDG_CONFIG_HOME -u XDG_DATA_HOME -u XDG_CACHE_HOME -u XDG_STATE_HOME '
                'XDG_RUNTIME_DIR="$PIPEWIRE_RUNTIME_DIR" "$@"', "sh", *argv]

    def _browser(self, app, url):
        """Start APP with an empty profile of its own: "any" is the first browser there is, "usual" Firefox where it is installed."""
        folder = self.scope.json('''import json,os,shutil
from pathlib import Path
names={'chromium':['chromium','chromium-browser','google-chrome','google-chrome-stable'],'firefox':['firefox'],
 'chrome':['google-chrome-stable','google-chrome']}
# What the lab put beside the system, for a browser that the desktop itself doesn't have (machine.py, stage_firefox.py).
chrome=[str(Path.home()/'work/map-suite/borrowed/google-chrome/opt/google/chrome/google-chrome')]
beside={'chromium':chrome,'chrome':chrome,'firefox':[str(Path.home()/'.local/share/putgd-lab-firefox/firefox/firefox')]}
choice={'any':list(names),'usual':['firefox','chromium','chrome']}.get(APP,[APP])
if APP=='chrome' and Path('/etc/NIXOS').exists():choice=['chromium']   # Google's own package doesn't start there
elif APP=='chrome' and Path('/etc/lab/session.env').exists():choice=['chrome','chromium']   # a container has the one its system offers
found=[(app,shutil.which(n)) for kind in (names,beside) for app in choice for n in kind[app] if shutil.which(n)]
app=found[0][0] if found else APP
command=[found[0][1]] if found else []
if command and '/borrowed/' in command[0]:command+=['--no-sandbox','--test-type']   # unpacked, not installed: it has no sandbox helper
snap=bool(command) and (command[:2]==['snap','run'] or os.path.realpath(command[0])=='/usr/bin/snap' or
 (Path('/snap')/app).is_dir() and app in command[0])
if snap:command=['snap','run',app]
root=Path.home()/'snap'/app/'common' if snap else Path(ROOT)
folder=root/('putgd-scroll-'+TOKEN+'-'+app)
if command:
 folder.mkdir(mode=0o700,parents=True)
 if app=='firefox':
  (folder/'user.js').write_text(PREFS)
  if BARE:
   (folder/'chrome').mkdir()
   (folder/'chrome/userChrome.css').write_text('#navigator-toolbox{visibility:collapse!important}')
print(json.dumps({'app':app,'command':command,'folder':str(folder)}))
'''.replace("APP", repr(app)).replace("ROOT", repr(self.scope.root))
            .replace("TOKEN", repr(f"{self.scope.token[:8]}-{self.shown}")).replace("PREFS", repr(FIREFOX))
            .replace("BARE", repr(bool(self.spec.get("window")))))   # a window with the page alone, as Chromium's --app
        if not folder["command"]:
            raise RecipeBlocked(app + " is not installed on this desktop" if app not in ("any", "usual") else "there is no browser on this desktop")
        if (app, folder["app"]) == ("chrome", "chromium"):
            self.ctx.note("Chromium shows the page in Chrome's place: this system doesn't offer Chrome")
        self.app = app = folder["app"]
        self.profile = folder["folder"]
        self.scope.defer("browser profile", self._drop_profile, priority=-900)
        kind = ["--width", "1900", "--height", "1000"] if self.spec.get("window") else ["--kiosk"]
        argv = [*kind, "--new-instance", "--profile", folder["folder"], url] if app == "firefox" else [
            "--user-data-dir=" + folder["folder"], *CHROMIUM,
            *(["--start-maximized", "--app=" + url] if self.spec.get("window") else ["--kiosk", url])]
        return self.scope.launch(self._native(folder["command"] + argv), name=f"browser{self.shown}")

    def _drop_profile(self):
        """Remove the profile of a browser that was stopped.

        It lies in memory beside put.gd's own data. Seven of them left less than the 1 GB that put.gd keeps free, and it saved
        no more pictures (Fedora, Mint and Aurora, 2026-12-22, #3256).
        """
        if self.profile:
            self.scope.python('''import shutil,time
from pathlib import Path
p=Path(FOLDER)
assert p.name.startswith('putgd-scroll-'+TOKEN) and not p.is_symlink()
for _ in range(20):
 shutil.rmtree(p,ignore_errors=True)
 if not p.exists():break
 time.sleep(.25)
assert not p.exists()
'''.replace("FOLDER", repr(self.profile)).replace("TOKEN", repr(self.scope.token[:8])))
        self.profile = None

    def _page_ended(self):
        """What the newest browser or text window said last, when its process is gone."""
        return self.scope.json('''import json
from pathlib import Path
why=None
try:gone=Path('/proc/PID/stat').read_text().split(') ',1)[1].split()[19]!=START
except OSError:gone=True
if gone:
 try:said=[l.strip() for l in Path(LOG).read_text(errors='replace').splitlines() if l.strip()]
 except OSError:said=[]
 why=NAME+' ended'+(', it said: '+said[-1].replace(str(Path.home()),'~')[-160:] if said else ' without a word')
print(json.dumps(why))
'''.replace("PID", str(self.windows[-1]["pid"])).replace("START", repr(self.windows[-1]["start"]))
            .replace("LOG", repr(f"{self.scope.root}/{'page' if self.app in VIEWS else 'browser'}{self.shown}.log")).replace("NAME", repr(self.app)))

    def _drop_hand(self):
        self.scope.python('''import time
from pathlib import Path
p=Path(FOLDER)
(p/'halt').touch();(p/'stop').touch()
for _ in range(60):
 if (p/'hand-gone.json').exists() or not (p/'hand-done.json').exists():break
 time.sleep(.05)
else:raise SystemExit('the test mouse did not go away')
'''.replace("FOLDER", repr(self.folder)))

    # --- the page and the hand ---

    def poll(self):
        """Everything the desktop side says now, in one trip."""
        return self.scope.json('''import json
from pathlib import Path
p=Path(FOLDER);out={}
for name in ('state','hand-done','address'):
 try:out[name]=json.loads((p/(name+'.json')).read_text())
 except (OSError,ValueError):out[name]=None
print(json.dumps(out))
'''.replace("FOLDER", repr(self.folder)))

    def lines(self, *words):
        """The lines of put.gd's log with one of WORDS. It grows to megabytes in a run, so only these make the trip."""
        return self.scope.json('''import json
from pathlib import Path
try:print(json.dumps([l for l in Path(LOG).read_text().splitlines() if any(w in l for w in WORDS)]))
except OSError:print('[]')
'''.replace("LOG", repr(self.log)).replace("WORDS", repr(words)))

    def _soon(self, name, seconds, otherwise, good=bool, ended=None):
        """ENDED says why nothing more can come. It is asked again after five seconds: what started a browser may end before it."""
        deadline, over = time.monotonic() + seconds, None
        while True:
            value = self.poll()[name.removesuffix(".json")]
            if value is not None and good(value):
                return value
            why = ended() if ended else None
            over = (over or time.monotonic() + 5) if why else None
            if time.monotonic() > (over or deadline):
                raise RecipeBlocked(otherwise + (": " + why if why else ""))
            time.sleep(.2)

    def state(self):
        value = self.poll()["state"]
        if not value or time.time() - value["at"] > 30:
            raise RecipeBlocked("the page stopped answering")
        return value

    def page(self, do, **values):
        """Change the page under the capture (drop rows, freeze, cover, ...)."""
        self.commands += 1
        self._put("command.json", {"id": self.commands, "do": do, **values})
        return self._soon("state.json", 5, "the page did not take a change", lambda s: s["seen"] >= self.commands)

    def _put(self, name, value):
        self.scope.python('''import json
from pathlib import Path
p=Path(FOLDER)/NAME;t=p.with_suffix('.part')
t.write_text(TEXT);t.replace(p)
'''.replace("FOLDER", repr(self.folder)).replace("NAME", repr(name)).replace("TEXT", repr(json.dumps(value))))

    def hand(self, *steps, limit=90, lost_is_fine=False, wait=True):
        """Let the person do STEPS while the capture is watched. Stops early when the outcome is decided."""
        self.plans += 1
        steps = [step for step in steps if step[0] not in self.numb]
        self.scope.python(f"from pathlib import Path\nPath({self.folder + '/halt'!r}).unlink(missing_ok=True)")
        self._put("hand.json", {"id": self.plans, "steps": steps})
        if not wait:
            return None
        deadline, lost = time.monotonic() + limit, 0
        while True:
            now = self.poll()
            done = now["hand-done"]
            if done and done["id"] == self.plans:
                if done.get("away"):
                    self.ctx.note("the page was without the keyboard for %s seconds and had it back by itself" % ", ".join(map(str, done["away"])))
                for missing in done.get("without", ()):
                    self.ctx.note("left out: " + missing)
                if done.get("stuck") and not getattr(self.ctx, "broken", False):
                    if "lost the keyboard focus" in done["stuck"]:
                        self._who_has_it()
                    raise RecipeBlocked(done["stuck"])
                return now["state"]
            if self.id:
                view = self.look()
                lost = lost + 1 if view.get("activity") == "lost" else 0
                if view["state"] in ENDED or (lost > 3 and not lost_is_fine):
                    self.halt()
                    return self.state()
            if time.monotonic() > deadline:
                self.halt()
                raise RecipeBlocked("the person did not finish scrolling in time")
            time.sleep(.15)

    def _who_has_it(self):
        """Note which window has the keyboard instead of the page, and whether the page has it again a moment later (#3433)."""
        try:
            if self.ctx.profile["session"] == "x11":
                active = [w["name"] for w in self.ctx.windows({"owned": False}) if w["states"].get("active")]
            else:
                active = [w["title"] for w in self.ctx._probe("compositor_windows", {"compositor": self.ctx.profile.get("compositor")})["windows"] if w.get("focus")]
            time.sleep(1)
            self.ctx.note("the active window now: %s; the page %s" % (
                ", ".join(name or "one without a name" for name in active) or "none that the desktop names", "has the keyboard again" if self.state()["focus"] else "still doesn't have it"))
        except RecipeBlocked as error:
            self.ctx.note("which window has the keyboard could not be read: " + str(error)[:200])

    def halt(self):
        self.scope.python(f"from pathlib import Path\nPath({self.folder + '/halt'!r}).touch()")
        self._soon("hand-done.json", 5, "the test mouse did not stop", lambda d: d["id"] == self.plans)

    # --- the capture ---

    @property
    def rect(self):
        s = self.spec
        return [s["left"] + self.origin[0], s["top"] + self.origin[1], s["width"], s["height"]]

    @property
    def region(self):
        """The page's rows as put.gd takes them: X11's own px there, of which the page counts several as one on a scaled display.

        In page px, put.gd captured a quarter of the page on Mint at 125%, and its bar lay where the hand was to go (2026-12-23)."""
        scale = self.state()["dpr"] if self.ctx.profile["session"] == "x11" else 1
        return [round(v * scale) for v in self.rect]

    def begin(self, driver="user", *, max_height=None, start=True):
        """Prepare a capture of the page's rows. The page is then watched, or scrolled by put.gd."""
        options = {"rect": self.region, "driver": driver, **({"maxHeight": max_height} if max_height else {})}
        able = self.ctx.call("scroll.capabilities")
        self.expect(able.get("available"), "scrolling capture is available", f"{able.get('reason')}: {able.get('message')}")
        self.asks()
        view = self.ctx.call("scroll.prepare", options)
        self.id = view["id"]
        self.started = time.monotonic()
        self.until(lambda v: v["state"] in ("ready", "capturing") + ENDED, 15, "a scrolling capture gets ready")
        if start and self.view["state"] == "ready":
            self.ctx.call("scroll.start", {"id": self.id})
            self.until(lambda v: v["state"] != "ready", 10, "the scrolling capture starts")
        return self.view

    def asks(self):
        """A new capture is asked for now, so a picture written before is an older one."""
        self.asked = self.scope.json("import json,time\nprint(json.dumps(time.time()))")

    def look(self):
        reply = self.ctx.call("scroll.inspect", {"id": self.id} if self.id else {})
        self.view = reply.get("session", reply) if "state" not in reply else reply
        return self.view

    def expect(self, right, what, seen="", known=None):
        """KNOWN is the open bug expected here; what a red run breaks is not that bug."""
        try:
            self.ctx.expect(right, what if right else f"{what} ({seen})" if seen else what)
        except RecipeFailed as failure:
            log = self.lines("scroll", *PLACED)
            failure.issue = None if self.ctx.broken else known or stopped_itself(log, self.view, self.rect)
            (self.ctx.out / "scroll.log").write_text("\n".join(log) + "\n")
            self.ctx.note("put.gd's log: " + " | ".join(line[-200:] for line in log[-25:]))
            raise

    def misses(self, seen):
        """In a red run that breaks several things in turn: SEEN has to say no to this one. Then the run goes on."""
        try:
            seen()
        except RecipeFailed as failure:
            said = str(failure).removeprefix("Expected: ").removeprefix("timeout: ")
            self.missed.append(said)
            self.picture("missed: " + re.split(r"[:(;]", said)[0].strip()[:70])   # before the run goes on
        else:
            raise RecipeBlocked("the check says yes to what was broken; missed before that: " + ("; ".join(self.missed) or "nothing"))

    def tell(self):
        """The end of such a run."""
        with self.due():
            self.ctx.expect(False, f"{len(self.missed)} broken in turn, each one missed: " + "; ".join(self.missed))

    @contextlib.contextmanager
    def due(self):
        """Only a no said in here can come from what a red run broke; recipe() in recipes/scroll.py asks for it."""
        try:
            yield
        except RecipeFailed as failure:
            failure.due = not isinstance(failure, DriverFailed)
            raise

    def until(self, good, seconds, what, known=None):
        """Watch the capture until GOOD; an end it did not ask for, or time, is the app's outcome."""
        deadline = time.monotonic() + seconds
        while True:
            view = self.look()
            if good(view):
                self.expect(True, what)      # the pass says it in the same words as a failure
                return view
            if view["state"] in ENDED or time.monotonic() > deadline:
                self.expect(False, what, "it is " + self.describe(view), known)
            time.sleep(.15)

    def by_itself(self, *, quiet=30, limit=150):
        """put.gd scrolls alone. Returns when the capture ended, or stopped getting anywhere.

        QUIET seconds: at the end of a page put.gd first makes sure that nothing moves any more. Once that took it more than
        twelve seconds on a slow guest, and the capture was looked at before it had ended (Kubuntu, 2026-12-22).
        """
        deadline, tall, since = time.monotonic() + limit, -1, time.monotonic()
        while True:
            view = self.look()
            if view["state"] in ENDED:
                if time.monotonic() - since > 5:
                    self.ctx.note("the capture ended %.0f s after the page had last moved" % (time.monotonic() - since))
                return view
            height = (view.get("result") or {}).get("height") or view.get("height") or 0
            place = (height, self.poll()["state"]["y"], view["state"], view.get("activity"))
            if place != tall:
                tall, since = place, time.monotonic()
            # "lost" while put.gd still has the wheel: it is on its way back to where it lost the page, and on a slow guest three
            # seconds lie between two of its steps (Debian, 2026-12-22). Once it gave up, the capture says "paused".
            waits = view.get("activity") == "paused" or view.get("activity") == "lost" and (view.get("paused") or view.get("driver") != "putgd")
            if waits and time.monotonic() - since > 2:
                return view
            if time.monotonic() - since > quiet or time.monotonic() > deadline:
                return view
            time.sleep(.2)

    def moves_past(self, y, seconds=40):
        """Wait until put.gd scrolled the page beyond Y px."""
        self.ctx.wait(lambda: self.state()["y"] > y or self.look()["state"] in ENDED, f"auto-scroll moves the page past {y} px",
                      timeout=seconds, interval=.1)

    def drag_scrollbar(self, to, fastest=400):
        now = self.state()
        width, height = now["size"]
        thumb = height * height / (now["max"] + height)
        at = now["y"] / now["max"] * (height - thumb) + thumb / 2
        self.hand(["drag", [width - 5, round(at)], to, fastest], lost_is_fine=True)

    def memory(self):
        """KiB that this run's put.gd and its capture processes use together."""
        return self.scope.json('''import json,os
from pathlib import Path
used=0
for p in Path('/proc').glob('[0-9]*'):
 try:
  if p.stat().st_uid!=os.getuid() or ROOT.encode() not in (p/'environ').read_bytes():continue
  name=(p/'exe').resolve().name
  if name in('putgd','putgd-record'):used+=next(int(l.split()[1]) for l in (p/'status').read_text().splitlines() if l.startswith('VmRSS'))
 except (OSError,StopIteration):pass
print(json.dumps(used))
'''.replace("ROOT", repr(self.ctx.target.root)))

    def opens_editor(self, height):
        """The capture went to the editor as an image as tall as the page scrolled."""
        self.until(lambda v: v["state"] in ENDED, 30, "the capture ends")
        self.expect(self.view["state"] == "done", "the capture is kept", self.describe())
        found = self.ctx.wait(lambda: next((o for o in self.ctx.call("operation.recent")["operations"] if o["state"] == "editing"), None),
                              "the picture opens in the editor", timeout=20)
        try:
            self.expect(found["id"] == self.id, "the editor was opened by this capture", "it has the picture of another one")
            if self.tucked:
                self.editor_shown()
                self.ctx.shell("xdotool getactivewindow windowminimize")
            self.editor_shown()
            state = self.ctx.call("editor.inspect", {"id": found["id"]})
            size = [state.get("width"), state.get("height")]
            self.expect(size == [self.spec["width"], height], f"the editor has the whole picture, {size[0]} by {size[1]} px",
                        f"expected {self.spec['width']} by {height}")
            self.picture("the picture in the editor")
            copy = self.scope.root + "/editor-copy.png"
            self.ctx.call("editor.saveCopy", {"id": found["id"], "path": copy, "overwrite": True})
            result = self.read(self._fetched(copy), height=height)
            self.expect(result.ok, "a copy saved from the editor is right: " + str(result))
        finally:
            if not self.stays:
                self.ctx.call("editor.cancel", {"id": found["id"]})
        if not self.stays:
            self.over()

    def older_in_editor(self, capture):
        """In a red run: a whole and right picture of this page is in the editor, but it is another capture's.

        put.gd starts no scrolling capture while an editor is open, so the one that stays out of it is made first."""
        self.begin("user")
        self.hand(["to", self.spec["left"] + self.spec["width"] // 2, self.spec["top"] + 300], ["scroll", 600, BURSTS])
        kept = self.finish("done")
        if kept["state"] != "done":
            raise RecipeBlocked("the capture that stays out of the editor ended otherwise: " + self.describe())
        other = self.id
        self.again()
        self.stays = True
        capture()
        self.stays = False
        self.id = other
        self.misses(lambda: self.opens_editor(None))
        self.again()

    def editor_shown(self, seconds=10):
        """The editor's window is on the screen, on top, and what it shows is the captured page."""
        deadline, seen = time.monotonic() + seconds, "its window is not there"
        while True:
            try:
                box = self.ctx.geometry("editor")
            except RecipeBlocked:
                box = None
            if box:
                scale, screen = box.get("scale", 1), self.ctx.target.capture_image(box.get("head", 0)).convert("RGB")
                x, y = (box["x"] - box.get("screen_x", 0)) * scale, (box["y"] - box.get("screen_y", 0)) * scale
                window = screen.crop([max(0, round(v)) for v in (x, y, min(x + box["width"] * scale, screen.width), min(y + box["height"] * scale, screen.height))])
                rows, backdrop = 0, 0
                for count, colour in window.getcolors(window.width * window.height):
                    if max(abs(a - b) for a, b in zip(colour, BACKDROP)) < 8:
                        backdrop += count
                    elif max(colour) - min(colour) > 150:      # the page's own red and green; the editor has none
                        rows += count
                whole = window.width * window.height
                seen = f"in its place {rows * 100 / whole:.1f}% has the page's colours and {backdrop * 100 / whole:.1f}% is the page's backdrop"
                if rows > whole * .01 and backdrop < whole * .01:
                    self.expect(True, "the editor's window is on the screen with the picture in it")
                    return self.ctx.frame("the editor's window", window="editor")
            if time.monotonic() > deadline:
                self.expect(False, "the editor's window is on the screen with the picture in it", seen)
            time.sleep(.2)

    def on_screen(self):
        """What the desktop shows of the region now."""
        x, y, w, h = (round(v * self.state()["dpr"]) for v in self.rect)
        return self.ctx.target.capture_image().convert("RGB").crop((x, y, x + w, y + h))

    def bare(self):
        """The top of the page in this region as it is painted, so that nothing on the screen can be part of it. Only the rows'
        labels come from the screen: their font is the machine's."""
        layout, screen = self.layout(), self.on_screen()
        page = paint(layout, range(int(screen.height / layout.row) + 1)).crop((0, 0, *screen.size))
        page.paste(screen.crop((0, 0, round(layout.code_x), screen.height)), (0, 0))
        return page

    def card_over(self, plain):
        """What lies over the page seen in PLAIN, if it is at least as large as a small card; the page round it is white.

        Its info has the place on the screen. The mouse pointer is no part of it where point_at() has put it into the region."""
        from PIL import Image, ImageChops
        inside = (8, 8, plain.width - 8, plain.height - 8)   # the capture's own ring runs along the edge
        screen = self.on_screen().crop(inside)
        other = ImageChops.difference(plain.crop(inside), screen).convert("L").point(lambda v: 255 * (v > 24))
        left, top = (round(v * self.state()["dpr"]) + 8 for v in self.rect[:2])
        if self.mouse:
            x, y = self.mouse[0] - left, self.mouse[1] - top
            other.paste(0, (x - 8, y - 8, x + 40, y + 48))
        box = other.getbbox()
        if not box or box[2] - box[0] <= 120 or box[3] - box[1] <= 40:
            return None
        card = Image.composite(screen, Image.new("RGB", screen.size, "white"), other).crop(box)
        card.info["place"] = left + box[0], top + box[1]
        return card

    def point_at(self, x, y):
        """The pointer rests at X, Y of the screen. The page doesn't hear of one that is over a banner, so the hand can't take it there."""
        self.ctx.click_drawn(x, y, 0, lambda _image: True, None)
        self.mouse = round(x), round(y)

    def covered(self, plain):
        """Whether something at least as large as a small card lies over the page seen in PLAIN."""
        return self.card_over(plain) is not None

    def readable_panel(self):
        """Have the desktop's own panel say what is on it while this check runs. Panels only do when asked to."""
        ask = "busctl --user {} org.a11y.Bus /org/a11y/bus org.a11y.Status IsEnabled{}"
        if "false" in self.ctx.shell(ask.format("get-property", ""))["stdout"]:
            self.scope.defer("accessibility switch", lambda: self.ctx.shell(ask.format("set-property", " b false")))
            self.ctx.shell(ask.format("set-property", " b true"))

    def click_row(self, name, **whose):
        """A click on a row of the menu that is open. A desktop's panel can tell of one row twice, at one place."""
        def row():
            found = self.ctx.accessible({"role": "menu item", "name": name, "showing": True, **(whose or {"owned": True})})
            places = {tuple(n["rect"]) for n in found if n.get("rect")}
            return places.pop() if len(places) == 1 else None
        x, y, w, h = self.ctx.wait(row, f"the menu row {name} is there", timeout=10)
        self.picture("the open menu")
        self.ctx.click_drawn(x + w / 2, y + h / 2, 0, lambda _image: bool(row()))

    def helper(self):
        """The MCP helper the suite gives this machine, or this source tree's in its own locked environment (docs/automation/mcp.md)."""
        if self.ctx.profile.get("mcp_python") and self.ctx.profile.get("mcp_helper"):
            return
        root = Path(__file__).resolve().parents[4]
        home = Path.home() / "work/map-suite/borrowed/mcp"
        uv = shutil.which("uv") or str(Path.home() / ".local/bin/uv")
        try:
            subprocess.run([uv, "sync", "--locked", "--no-editable", "--project", str(root / "tools/mcp")], check=True, timeout=180,
                           env={**os.environ, "UV_PROJECT_ENVIRONMENT": str(home)}, capture_output=True)
        except (OSError, subprocess.SubprocessError) as error:
            raise RecipeBlocked("the MCP helper could not be installed: " + type(error).__name__) from error
        self.ctx.profile.update(mcp_python=str(home / "bin/python"), mcp_helper=str(home / "bin/putgd-mcp"))

    def leftovers(self):
        """History rows and unfinished files this run's put.gd still has."""
        files = self.scope.json('''import json
from pathlib import Path
print(json.dumps(sum(p.is_file() for d in Path(ROOT).rglob('putgd/scroll') for p in d.rglob('*'))))
'''.replace("ROOT", repr(self.ctx.target.root)))
        return {"history": self.ctx.call("history.list", {"limit": 1}).get("total", 0), "files": files}

    def select(self):
        """Drag the region out over put.gd's own selector, then wait for the capture it starts."""
        self.asks()
        self.id = self.ctx.wait(lambda: next((o["id"] for o in self.ctx.call("operation.recent")["operations"]
                                              if o["action"] in ("scroll", "edit") and o["state"] == "acquiring"), None),
                                "the scrolling capture is asked for", timeout=15)
        self.until(lambda v: v["state"] == "selecting", 15, "the region selector opens")
        x, y, w, h = self.rect
        self._sweep((x, y), (x + w - self.short, y + h))
        self.until(lambda v: v["state"] == "capturing", 15, "the capture starts after the drag")
        self.expect(self.view.get("rect") == self.rect, "the capture has the dragged region", str(self.view.get("rect")))
        time.sleep(1.2)   # nothing is scrolled yet, so nothing can be lost
        log = self.lines("scroll")
        placed = next((int(m[1]) for line in reversed(log) if (m := re.search(r"scroll track: t=(\d+) placed offset 0 position 0 ", line))), None)
        frames = [(int(m[1]), int(m[2])) for line in log if (m := re.search(r"tap buffer: t=(\d+) sum=(\d+)$", line))]
        # The two lines of one frame can be some milliseconds apart: it is the last one that had come by then.
        empty = placed is not None and next((not total for at, total in reversed(frames) if at <= placed), False)
        if empty and self.ctx.red and not self.ctx.broken:
            self.ctx.blocked("the capture began with an empty frame (#2922), so there was nothing to break yet")
        self.expect(self.look().get("activity") != "lost", "the capture has the page before anything is scrolled",
                    "the bar says it lost the page" + ("; its first frame is empty" if empty else ""), known=2922 if empty else None)

    def _sweep(self, start, end):
        """A real drag over the selector, which covers the whole screen while the capture is selecting."""
        ctx, head = self.ctx, self.ctx._input_head
        size = ctx._dimensions(head)
        with armed(ctx.review):
            try:
                ctx._press(*start, *size, "left", head)
                self._pull(start, end, size, head)
            finally:
                if ctx._press_open:
                    ctx._release_pointer(end, *size, "left", head)

    def _pull(self, start, end, size, head):
        for step in range(1, 25):
            self.ctx.target.pointer(*(round(a + (b - a) * step / 24) for a, b in zip(start, end)), *size, head=head)
            time.sleep(.025)

    def bar_says(self):
        """The words on the capture's bar."""
        return " ".join(n["name"] for n in self.ctx.accessible({"owned": True, "role": "label", "showing": True}))

    def says(self, words):
        said = self.bar_says()
        self.expect(words in said, f"the bar says {words}", "it says " + said)

    def buttons(self):
        """The bar and its buttons on the screen, as the capture itself placed them."""
        whole = shell = None
        for line in self.lines(*PLACED):
            found = {name: tuple(map(int, numbers)) for name, *numbers in re.findall(
                r"(bar at|autoScroll|done|cancel) (-?\d+),(-?\d+) (\d+)x(\d+)", line)}
            found["bar"] = found.pop("bar at", None)
            if "the Shell put" in line:
                shell = found
            else:
                whole = found
        if not (whole or shell):
            raise RecipeBlocked("the capture did not say where its bar is")
        if not (whole and shell):
            return whole or shell
        # GNOME's Shell puts the bar elsewhere and names only Done; the other buttons lie in the bar as put.gd laid them out.
        dx, dy = (shell["bar"][i] - whole["bar"][i] for i in (0, 1))
        return {name: (x + dx, y + dy, w, h) for name, (x, y, w, h) in whole.items()} | shell

    def injected(self):
        return self.lines("scroll inject")

    def press(self, button):
        """A real click on a button of the bar, given only while the bar is drawn there."""
        places = self.buttons()
        x, y, w, h = places[button]
        bx, by, bw, bh = places["bar"]
        scale = self._on_picture()

        def drawn(image):
            bar = image.crop([round(v * scale) for v in (bx + 2, by + 2, bx + bw - 2, by + bh - 2)])
            count, colour = max(bar.getcolors(bar.width * bar.height))
            # The bar is one flat colour for the most part, and never the page's own.
            return count > bar.width * bar.height * .4 and max(colour) - min(colour) < 40

        at = (x + w / 2) * scale, (y + h / 2) * scale
        # A hand arrives, stops, then clicks. Arriving pauses auto-scroll, as it does for a person.
        # From a little beside: a virtual machine drops a move to the place it was last sent to.
        self.ctx.click_drawn(at[0] + 4, at[1], 0, drawn, None)
        self.ctx.click_drawn(*at, 0, drawn, None)
        time.sleep(.5)
        self.ctx.click_drawn(*at, 0, drawn)

    def finish(self, how="stop"):
        """Done, then the ended capture."""
        if self.look()["state"] not in ENDED:
            if how == "stop":
                self.ctx.call("scroll.stop", {"id": self.id})
            else:
                self.press("done")
            self.until(lambda v: v["state"] in ENDED, 30, "Done ends the capture")
        return self.view

    # --- after the end ---

    def over(self):
        """The capture has ended and left nothing: not on the screen, not in the way of the mouse, not on the disk."""
        x, y = self.beside_buttons()
        self.page("blank", on=True)
        try:
            leftovers.none_new(self.ctx, self.own_windows, self.patience)      # before a click brings the page in front of them
            # By way of another point: Linux drops a place that is the same as the last one it was told, and put.gd may have moved
            # the pointer since (Omarchy, 2026-12-23: it still stood on the page, and was taken for a rest of the capture).
            self.ctx.click_drawn(x + 9, y + 9, 0, lambda _image: True, None)
            self.ctx.click_drawn(x, y, 0, lambda _image: True, None)
            self.bar_gone(self.patience)
            self.takes_click()
            self.no_files()
            self.none_open()
            self.bar_gone(self.patience)     # one that comes back a moment later
            leftovers.none_new(self.ctx, self.own_windows, 1)
            self.picture("nothing left after the end")
        finally:
            self.page("blank", on=False)

    def window_left(self):
        """In a red run: no capture is running, but a window of put.gd is still open."""
        with leftovers.one_more(self.ctx):
            self.misses(lambda: leftovers.none_new(self.ctx, self.own_windows, 1))

    def not_over(self):
        """In a red run: a capture is still running, and each of these has to say so."""
        self.page("blank", on=True)
        for no in (lambda: self.bar_gone(1), self.takes_click, lambda: self.no_files(1), lambda: self.none_open(1)):
            self.misses(no)
        self.page("blank", on=False)

    def pressed_again(self, keys):
        """In a red run: one more press after the end opens another capture, and that has to be seen."""
        self.hand(["chord", *keys])
        self.ctx.wait(self.open_ones, "another scrolling capture is asked for", timeout=10)
        self.misses(lambda: self.none_open(1))
        for one in self.open_ones():
            self.ctx.call("scroll.cancel", {"id": one})
        self.ctx.wait(lambda: not self.open_ones(), "the capture nobody needs ends", timeout=10)

    def _on_picture(self):
        """How many px of a picture of the screen one px of the page and of put.gd's bar is."""
        now = self.state()
        if self.ctx.profile["session"] == "wayland" or now["dpr"] == 1:
            return now["dpr"]
        # Cinnamon draws a display at 125% twice as large and shrinks it. The page fills the screen, so the two widths tell.
        return self.ctx.target.capture_image().width / now["size"][0]

    def beside_buttons(self):
        """The point of the screen where the words of the capture's bar are, or were."""
        x, y, _, h = self.buttons()["bar"]
        return round((x + 30) * self._on_picture()), round((y + h / 2) * self._on_picture())

    def _no_banners(self):
        """No notification is on the screen. GNOME lets nobody but the sender take one back, so there its x is clicked."""
        from ..recipes import tray
        if self.ctx.profile.get("notifications", {}).get("accessible", {}).get("application", "").startswith("gnome-shell"):
            tray.no_banner(self.ctx)
        else:
            self.ctx.clear_screen()

    def bar_gone(self, seconds):
        """With the page blank, the captured region, a border round it and the place of the bar show the backdrop alone."""
        from PIL import Image, ImageChops
        scale, deadline, cleared = self._on_picture(), time.monotonic() + seconds, 0
        px, py = self.beside_buttons()
        while True:
            shown = self.ctx.target.capture_image().convert("RGB")
            screen = shown.copy()
            screen.paste(BACKDROP, (px - 20, py - 20, px + 40, py + 44))        # the mouse pointer
            wide, tall = (v * scale for v in self.state()["size"])
            places = []
            for name, (x, y, w, h) in (("region", self.rect), ("bar", self.buttons()["bar"])):
                x, y = x - self.origin[0], y - self.origin[1]
                box = [max(0, (x - 12) * scale), max(0, (y - 12) * scale), min(wide, (x + w + 12) * scale), min(tall, (y + h + 12) * scale)]
                box = [round(v + self.origin[i % 2] * scale) for i, v in enumerate(box)]
                part = screen.crop(box)
                far = ImageChops.difference(part, Image.new("RGB", part.size, BACKDROP)).convert("L").point(lambda v: 255 * (v > 16)).getbbox()
                if far:
                    places.append(f"at {box[0] + far[0]},{box[1] + far[1]} to {box[0] + far[2]},{box[1] + far[3]} px, by the {name}")
            seen = places and f"something is {' and '.join(places)}; the pointer was sent to {px},{py}"
            if seen and (not cleared or cleared == 1 and time.monotonic() > deadline):
                # put.gd's own notice about how the capture ended can lie over the region, and on a slow desktop it comes late
                # (Debian, 2026-12-23).
                cleared += 1
                self._no_banners()
                self.ctx.click_drawn(px, py, 0, lambda _image: True, None)      # closing one may have moved the pointer
                deadline = time.monotonic() + seconds
                continue
            if not seen or time.monotonic() > deadline:
                if seen:        # the picture this was read from: one taken now could already look different
                    self.keep("not off the screen", shown)
                return self.expect(not seen, "the capture's bar and frame are off the screen", seen)
            time.sleep(.2)

    def takes_click(self):
        """The page gets a click given where the bar was."""
        x, y = self.beside_buttons()
        before = self.state()["clicks"]
        self.ctx.click_drawn(x, y, 0, lambda _image: True)
        deadline = time.monotonic() + 3
        while self.state()["clicks"] == before and time.monotonic() < deadline:
            time.sleep(.15)
        self.expect(self.state()["clicks"] > before, "the page takes a click where the bar was", "it got none")

    def no_files(self, seconds=5):
        deadline = time.monotonic() + seconds
        while (left := self.leftovers()["files"]) and time.monotonic() < deadline:
            time.sleep(.3)
        self.expect(not left, "no work files are left", f"{left} are")

    def open_ones(self):
        """The scrolling captures put.gd has under way."""
        return [o["id"] for o in self.ctx.call("operation.recent")["operations"]
                if o["action"] in ("scroll", "edit") and o["state"] in ("accepted", "acquiring")]

    def none_open(self, seconds=3):
        deadline = time.monotonic() + seconds
        while (found := self.open_ones()) and time.monotonic() < deadline:
            time.sleep(.3)
        self.expect(not found, "no scrolling capture is still open", f"{len(found)} are")

    # --- the outcome ---

    def describe(self, view=None):
        view = view or self.view
        words = [view["state"], view.get("activity"), view.get("endReason"), view.get("note")]
        error = (view.get("error") or {}).get("code")
        return ", ".join(str(w) for w in words + [error] if w)

    def picture(self, label="desktop"):
        """The whole screen now, as evidence."""
        return self.ctx.frame(label)

    def keep(self, label, image):
        """IMAGE, a picture of the whole screen that was already looked at, as evidence."""
        path = self.ctx.out / "frames" / self.ctx.recipe.name / f"{len(self.ctx.frames):02d}-{label.replace(' ', '-')}.png"
        path.parent.mkdir(parents=True, exist_ok=True)
        self.ctx.evidence.frame(image, path)
        self.ctx.frames.append(Frame(label, str(path.relative_to(self.ctx.out))))

    def saved(self):
        """The image History says was saved, checked against the capture's own checksum."""
        from ..recipes import in_turn
        result = self.view.get("result") or {}
        self.expect(result.get("sha256"), "the capture kept an image", "it is " + self.describe())
        found, older, seen, newest = {}, [], {}, []

        def row():
            records = self.ctx.call("history.list", {"limit": 5}).get("records", [])
            newest[:] = [f"{(record.get('sha256') or 'no checksum')[:12]}, {(record.get('local') or {}).get('status')}" for record in records]
            for record in records:
                if record.get("sha256") == result["sha256"] and record["local"]["status"] == "saved":
                    # Two captures of one page can be the same to the byte, and History lists the older one before the newer is there.
                    written = self.scope.json("import json,os\nprint(json.dumps(os.stat(PATH).st_mtime))".replace("PATH", repr(record["local"]["path"])))
                    seen[record.get("id")] = f"written {written - self.asked:.1f} s after this capture was asked for"
                    if written >= self.asked:
                        found.update(record)
                        return True
                    older[:] = [f"the one it has is {self.asked - written:.0f} s older"]
            return False
        try:
            self.ctx.wait(row, "History has the picture saved during this capture", timeout=20)
        except DriverFailed:
            raise
        except RecipeFailed:
            in_turn.found(self.ctx, capture=result["sha256"][:12], rows_of_history_with_it=seen, newest_rows_of_history=newest)
            self.expect(False, "History has the picture saved during this capture", "; ".join([*older, *self._refused()]))
        in_turn.found(self.ctx, capture=result["sha256"][:12], rows_of_history_with_it=seen)
        self.record = found
        return self._fetched(found["local"]["path"])

    def _refused(self):
        """What put.gd says went wrong with this capture's picture after the capture itself was done."""
        operation = next((o for o in self.ctx.call("operation.recent")["operations"] if o["id"] == self.id), {})
        errors = [operation.get("error"), *(part for item in operation.get("items", []) for part in (item.get("error"), (item.get("local") or {}).get("error")))]
        return list(dict.fromkeys(f"put.gd says {e['code']}: {e.get('message')}" for e in errors if isinstance(e, dict) and e.get("code")))

    def _fetched(self, path):
        """A picture on the desktop, kept as this run's evidence."""
        from PIL import Image
        with tempfile.TemporaryDirectory(dir=self.ctx.out) as folder:
            local = str(Path(folder) / "saved.png")
            target = self.ctx.target
            if target.physical:
                target.physical.get(target.run, path, local)
            else:
                from tools.lab import lab
                lab.get(target.run, path, local)
            with Image.open(local) as image:
                image.load()
                picture = image.convert("RGB")
        path = self.ctx.out / "frames" / self.ctx.recipe.name / f"{len(self.ctx.frames):02}-{self.called}.png"
        self.ctx.evidence.frame(picture, path)
        self.ctx.frames.append(Frame(self.called, str(path.relative_to(self.ctx.out)), None, None))
        return picture

    def layout(self):
        spec, scale = self.spec, self.state()["dpr"]
        if self.app in VIEWS:
            now = self.state()
            layout = Layout(spec["width"], row=now["row"], code_x=now["code_x"], pitch=now["pitch"], cells_x=spec["width"])
        else:
            layout = Layout(spec["width"], header=spec["header"], footer=spec["footer"])
        return layout if scale == 1 else layout.scaled(scale)

    def whole(self):
        """Height of the page's rows with its header and footer, before anything was broken."""
        row = self.layout().row
        return self.spec["rows"] * row + (self.spec["header"] + self.spec["footer"]) * self.state()["dpr"]

    def rows(self, **wanted):
        return self.read(self.saved(), **wanted)

    def read(self, picture, *, height=None, start=0, ignore=None):
        """Read an image back: every row from START, HEIGHT px of the page, once and in order.

        "any" is for a capture ended while the page moved: any whole prefix the person had reached.
        """
        layout, scale = self.layout(), self.state()["dpr"]
        # Qt's text view scrolls one empty line past its last row.
        empty = round(self.state().get("blank", 0))
        if empty > 0 and picture.crop((0, picture.height - empty, *picture.size)).convert("RGB").getcolors() == [(picture.width * empty, (251, 251, 251))]:
            picture = picture.crop((0, 0, picture.width, picture.height - empty))
        if height == "any":
            seen = (self.state()["high"] - start + self.spec["height"]) * scale
            height = min(max(picture.height, self.spec["height"] * scale), seen)
        return score(picture, layout, height=height or self.whole(), start=start * scale,
                     pixels=self.app not in VIEWS, ignore=ignore and [v * scale for v in ignore], slack=0 if float(layout.row).is_integer() else 1)

    def expect_rows(self, known=None, **wanted):
        result = self.rows(**wanted)
        self.expect(result.ok, "the saved picture is right: " + str(result), known=known)
        self.over()

    def expect_end(self, **wanted):
        """End reason, who scrolled, and the rest of what the capture says about itself."""
        for name, value in wanted.items():
            self.expect(self.view.get(name) == value, f"{name} is {value}", f"it is {self.view.get(name)}; {self.describe()}")

    def again(self, y=0):
        """Back to a page at Y px with the hand beside it, for another capture."""
        self.id = None
        self.page("top", y=y)
        self.settle()

    def whole_page(self, driver, read=None, limit=150):
        """Capture the whole page with one driver; what is wrong with the outcome, or an empty string."""
        self.begin(driver)
        self.ctx.break_here()
        if driver == "putgd":
            self.by_itself(limit=limit)
            wanted = {"state": "done", "endReason": "end_of_content", "scrolledBy": "putgd"}
        else:
            self.hand(["to", self.spec["left"] + self.spec["width"] // 2, self.spec["top"] + 300], ["scroll", "end", BURSTS], limit=240)
            self.finish()
            wanted = {"state": "done", "endReason": "done", "scrolledBy": "user"}
        if self.view["state"] not in ENDED:
            if driver == "putgd":
                self.picture("where put.gd stopped")
            self.finish()
        elif driver == "putgd" and self._end_after_skipped():
            wanted["endReason"] = "done"
        wrong = [f"{name} is {self.view.get(name)} instead of {value}" for name, value in wanted.items()
                 if self.view.get(name) != value]
        if not self.view.get("result"):
            return "no picture, " + self.describe()
        wrong += read(self.saved()) if read else self.rows().problems
        self.over()
        return "; ".join(wrong)

    def _end_after_skipped(self):
        """put.gd ended the capture itself at the end of the page, and says that it left out frames on the way.

        It calls that "done" and not "end_of_content" (docs/design/scroll-capture.md). Whether the picture is whole is judged all the same.
        """
        result = self.view.get("result") or {}
        ended = self.view.get("endReason") == "done" and result.get("reachedEnd") is True and result.get("endedLost") is False \
            and (result.get("framesSkipped") or 0) > 0
        if ended:
            self.ctx.note(f"put.gd came to the end of the page and left out {result['framesSkipped']} frames on the way")
        return ended

    def expect_all(self, outcomes, known=None):
        """Every case of one check, told together: {name: what is wrong}."""
        wrong = [f"{name}: {problem}" for name, problem in outcomes.items() if problem]
        if wrong:
            self.expect(False, "; ".join(wrong), known=known)
        self.ctx.expect(True, "every row is there once and in order: " + ", ".join(outcomes))


def scroll(scope):
    return Scroll(scope)
