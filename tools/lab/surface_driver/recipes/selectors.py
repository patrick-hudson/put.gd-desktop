"""Real-input screenshot/recording selectors and recording controls.

The core ``selector-desktop`` fixture owns a moving synthetic
pattern and its cleanup, and supplies ordered logical ``screens`` rectangles,
an absolute private ``output_dir`` and the exact-build ``record_helper`` path.
No fixture supplies the result of an interaction. AT-SPI descriptions are the
current screenshot selector's only live geometry readback; completed captures
and every recording transition are checked through resident inspection.
"""
from __future__ import annotations

import functools
import re
import shlex
import base64
import hashlib
import json
import time
from contextlib import contextmanager
from pathlib import PurePosixPath

from tools.lab.map_suite.proof import proves
from tools.lab.surface_driver import leftovers, marker, seen
from tools.lab.surface_driver import api
from tools.lab.surface_driver.api import DriverFailed, Frame, RecipeBlocked, RecipeFailed, beside_the_failure
from tools.lab.surface_driver.critical import critical, entry
from tools.lab.surface_driver.fixtures import consent
from tools.lab.surface_driver.fixtures.base import Scope, require_owned_session
from tools.lab.surface_driver.fixtures.recordings import actual_working, grade, grade_source, is_new, keep_source, on_disk, take, while_shown, whole_again
from tools.lab.surface_driver.target import input_release, qcodes

# Fixture setup/cleanup belongs to the core; profile fragments hold only desktop differences.
NEEDS = ("selector-desktop",)
RECORDS = ("counter-desktop",)   # the same desktop with the numbered pattern: what is recorded can be graded
REGION = "44-region-keyboard"
RECSEL = "45-record-region-keyboard"
BAR = "33-record-ready-bar"


def _frame(ctx, label, **options):
    return ctx.frame(label, **options)


def _result(value):
    # Context implementations may retain the wire envelope or return its result.
    return value.get("result", value)


def _call(ctx, method, params=None, *, cleanup=False):
    value = ctx.call(method, params or {}, **({'cleanup': True} if cleanup else {}))
    # Inspect results themselves carry the operation's historical error. Only
    # a wire-envelope error (or a bare command error) rejects the read.
    if "result" in value or "state" not in value:
        ctx.expect(not (value.get("error") or {}).get("code"), method + " succeeded")
    return _result(value)


def _env(ctx):
    value = ctx.fixture("counter-desktop" if "counter-desktop" in ctx._fixture_manager.scope.values else "selector-desktop")
    if not isinstance(value, dict) or not value.get("screens"):
        ctx.blocked("selector-desktop must supply live logical screen rectangles (#664)", issue=664)
    return value


def _screen(ctx):
    return _env(ctx)["screens"][0]


def _half(screen):
    x, y, w, h = screen
    return [x + w / 4, y + h / 4, w / 2, h / 2]


@contextmanager
def _portal_scope(ctx):
    """Reuse core's request ownership and one-click consent, never guess a point."""
    if ctx.profile.get("session") != "wayland":
        yield
        return
    scope = Scope(ctx)
    previous = getattr(ctx, "_selectors_consent", None)
    ctx._selectors_consent = (scope, {})
    try:
        yield
    finally:
        ctx._selectors_consent = previous
        errors = scope.close()
        ctx.expect(not errors, "selector consent monitor cleanup: " + str(errors))


@contextmanager
def _local(ctx, mode="live"):
    """Setup only: retain/rebase configuration; never publish from this lane."""
    env = _env(ctx)
    root = env.get("output_dir", "")
    if not PurePosixPath(root).is_absolute():
        ctx.blocked("selector-desktop requires a private absolute output_dir (#664)", issue=664)
    old = _call(ctx, "settings.get")
    document = old["document"]
    if "regionSelectionMode" not in document["preferences"]:
        # Defaults omit this optional field. Seed the equivalent default once in
        # the runner's private session, then take a fully restorable baseline.
        _call(ctx, "settings.patch", {"patch": {"preferences": {"regionSelectionMode": "live"}}, "expectedRevision": old["metadata"]["acceptedRevision"]})
        old = _call(ctx, "settings.get")
        document = old["document"]
        ctx.note("Seeded explicit live selection mode in the private run configuration")
    # A shortcut-only record entry inherits region. Adding route fields to it
    # cannot be undone by recursive settings.patch (null is a value).
    routed = [a for a in ("region", "edit", "record") if "destination" in document["actions"][a]]
    patch = {"actions": {a: {"destination": "local", "profileId": None} for a in routed},
             "archive": {"keepUploads": True, "root": root, "folders": {k: None for k in document["archive"]["folders"]}},
             "preferences": {"regionSelectionMode": mode}}
    _call(ctx, "settings.patch", {"patch": patch, "expectedRevision": old["metadata"]["acceptedRevision"]})
    try:
        accepted = _call(ctx, "settings.get")["document"]
        ctx.expect(accepted["preferences"]["regionSelectionMode"] == mode, "selection mode accepted")
        # The resident can open Settings on its first start. Bring the synthetic
        # fixture back before opening a selector, never while a selector is live.
        command = env.get("command")
        if not callable(command):
            ctx.blocked("selector-desktop requires its core-owned pattern command callback (#664)", issue=664)
        command("raise")
        ctx.note("Core-owned moving pattern raised before selection")
        with _portal_scope(ctx):
            yield
    finally:
        # Restore only owned fields against a freshly read revision.
        now = _call(ctx, "settings.get")
        restore = {"actions": {a: document["actions"][a] for a in routed},
                   "archive": {k: document["archive"][k] for k in ("keepUploads", "root", "folders")},
                   "preferences": {"regionSelectionMode": document["preferences"]["regionSelectionMode"]}}
        _call(ctx, "settings.patch", {"patch": restore, "expectedRevision": now["metadata"]["acceptedRevision"]})


def _description(ctx, recording=False):
    name = "Recording region" if recording else "Capture region"
    nodes = ctx.accessible({"name": name})
    descriptions = [n.get("description", "") for n in nodes if n.get("description")]
    if not descriptions:
        ctx.blocked("Live selector accessibility description unavailable; no resident selection inspect (#942)", issue=942)
    return descriptions[0]


def _rect(ctx, recording=False):
    text = _description(ctx, recording)
    match = re.search(r"Region ([\d.]+) × ([\d.]+) at (-?[\d.]+), (-?[\d.]+)\.", text)
    if match is None:
        return None
    w, h, x, y = map(float, match.groups())
    return [x, y, w, h]


def _visible(ctx, name):
    # AT-SPI can retain hidden child nodes. A name alone is not visibility.
    return any((r := node.get("rect")) and len(r) == 4 and r[2] > 0 and r[3] > 0
               and r[0] > -1_000_000 and r[1] > -1_000_000 for node in ctx.accessible({"name": name, "owned": True}))


def _expect_rect(ctx, wanted, recording=False):
    ctx.wait(lambda: _rect(ctx, recording) == wanted, "selector rectangle " + str(wanted))
    ctx.note("Inspected selector rectangle " + str(wanted))


def _focus_selector(ctx, role):
    # geometry() owns the bounded mapping wait, also for subsequent input.
    # Foreground/ownership refusals are never retried or turned into success.
    try:
        ctx.focus(role, raise_window=False)
    except DriverFailed as error:
        # Tier 1's own recipes (outcomes*) ask nothing more: they fail at once, as before.
        if 'put.gd selector request changed' in str(error) and not ctx.recipe.name.startswith('outcomes'):
            # The selector had been there a moment before (Ubuntu, #3390), and nothing kept said what became of its capture.
            with beside_the_failure(ctx, 'what the screen showed then'):
                ctx.frame('selector-refused')
            with beside_the_failure(ctx, 'what became of the newest capture'):
                newest = max(ctx.call('operation.recent')['operations'], key=lambda o: o.get('created', ''), default=None)
                if newest:
                    now = ctx.call('operation.inspect', {'id': newest['id']})
                    ctx.note('the newest capture by then: ' + json.dumps({key: now.get(key) for key in ('action', 'created', 'state', 'error')}, sort_keys=True))
        raise


UNDER = r"""
import gi
gi.require_version('Gtk', '3.0')
gi.require_version('Gdk', '3.0')
from gi.repository import Gdk, GLib, Gtk
taken = 0
window, words = Gtk.Window(title='putgd click witness'), Gtk.Label()
def show():
    words.set_markup('<span size="xx-large">This window took %d clicks and keys</span>' % taken)
    with open(ANSWER, 'w') as answer: answer.write(str(taken))
def pressed(*_):
    global taken
    taken += 1
    show()
    return True      # or GTK hands the same press over a second time
window.add_events(Gdk.EventMask.BUTTON_PRESS_MASK | Gdk.EventMask.KEY_PRESS_MASK)
window.connect('button-press-event', pressed)
window.connect('key-press-event', pressed)
window.connect('destroy', Gtk.main_quit)
window.add(words)
show()
window.fullscreen()
window.show_all()
GLib.timeout_add(700, lambda: window.present())      # a new window can open behind the one in use
Gtk.main()
"""


# A red run puts these there: put.gd can't be made to leave one behind. Without words it can't be seen and covers the screen.
LEFT = r"""
import gi
gi.require_version('Gtk', '3.0')
from gi.repository import GLib, Gtk
window = Gtk.Window(title=TITLE)
window.set_decorated(False)
if WORDS:
    window.add(Gtk.Label(label=WORDS))
else:
    window.set_visual(window.get_screen().get_rgba_visual())
    window.set_app_paintable(True)      # and nothing paints it
    window.maximize()                   # behind a fullscreen one a desktop may draw black
window.connect('destroy', Gtk.main_quit)
window.show_all()
GLib.timeout_add(700, lambda: window.present())
Gtk.main()
"""


@contextmanager
def _stand_in(ctx, title, words=""):
    """A window of the check's own, for one that put.gd left behind."""
    program = LEFT.replace("TITLE", repr(title)).replace("WORDS", repr(words))
    pid = int(ctx.shell("nohup python3 -c " + shlex.quote(program) + " </dev/null >/dev/null 2>&1 & echo $!")["stdout"])
    try:
        if ctx.shell("sleep 2; kill -0 %d && echo up; true" % pid)["stdout"].strip() != "up":
            ctx.blocked("the window that stands in for one left behind did not open")
        yield
    finally:
        ctx.shell("kill %d; true" % pid, cleanup=True)


TRIED = "before anything lies on it the window underneath takes a click"


def _counting(ctx, count):
    """TAKES(point): one click there reaches the window underneath, which says by COUNT how many presses it had. The click that only
    tries this out has words of its own, so that it proves nothing about what is closed later."""
    def takes(point, words="the window underneath takes a click again"):
        had = count()
        # Hyprland gives a window that has just come the pointer only once that moves.
        ctx.click_drawn(point[0] + 6, point[1] + 6, 0, lambda _picture: True, button=None)
        ctx.click_drawn(*point, 0, lambda _picture: True)
        ctx.wait(lambda: count() == had + 1, words, timeout=3)
    takes.count = count
    return takes


def _pattern_takes(ctx):
    """The same, with the numbered pattern itself as the window underneath: for what is recorded meanwhile."""
    log = ctx._fixture_manager.scope.root + "/pattern.log"
    takes = _counting(ctx, lambda: int(ctx.shell("grep -c '\"state\": \"pressed\"' " + shlex.quote(log))["stdout"].strip() or 0))
    try:
        takes(_middle(ctx), TRIED)
    except RecipeFailed:
        ctx.blocked("the pattern takes no click before anything lies on it")
    return takes


@contextmanager
def _under(ctx):
    """A window over the whole screen that counts its clicks and keys, for what lies on top of it: whether that is
    really gone, and whether it let one through. Yields TAKES(point): one click there reaches the window."""
    answer = ctx._fixture_manager.scope.root + "/clicks"
    takes = _counting(ctx, lambda: int(ctx.shell("cat " + shlex.quote(answer) + " 2>/dev/null")["stdout"].strip() or 0))
    began = ctx.shell("nohup python3 -c " + shlex.quote(UNDER.replace("ANSWER", repr(answer))) + " </dev/null >/dev/null 2>&1 & echo $!")
    pid = int(began["stdout"])
    try:
        ctx.shell("sleep 2")
        _frame(ctx, "clicks-counted")
        try:
            takes(_middle(ctx), TRIED)
            had = takes.count()
            ctx.target.key(["esc"])
            ctx.wait(lambda: takes.count() == had + 1, "before anything lies on it the window underneath takes the key Esc", timeout=3)
        except RecipeFailed:
            ctx.blocked("the window that counts clicks and keys takes none before anything lies on it")
        yield takes
    finally:
        ctx.shell("kill %d; rm -f %s" % (pid, shlex.quote(answer)), cleanup=True)


@contextmanager
def _no_window_left(ctx, name):
    """At the end put.gd shows no window that it did not show at the beginning, wherever on the screen."""
    before = leftovers.windows(ctx)

    def none(*seconds):
        if before is None:      # nothing lists them here, so this shows nothing
            return leftovers.none_new(ctx, before)
        _proof(ctx, name, "put.gd leaves no window open", lambda: leftovers.none_new(ctx, before, *seconds))
    yield
    none()
    if before is not None and getattr(ctx, "_missed", None) is not None:
        with leftovers.one_more(ctx):
            _without(ctx, lambda: none(1), "closing put.gd's Settings")


def _middle(ctx):
    x, y, w, h = _screen(ctx)
    return int(x + w / 2), int(y + h / 2)


def _kept(ctx):
    """The names of the recordings in put.gd's own folder."""
    root = str(PurePosixPath(actual_working(ctx._fixture_manager.scope, "none")).parent.parent)
    return sorted(ctx.shell("ls -1 " + shlex.quote(root) + " 2>/dev/null")["stdout"].split())


def _ended(ctx, rid, had):
    """put.gd says cancelled, and nothing of the recording is left in its folder."""
    _state(ctx, rid, "cancelled")
    ctx.wait(lambda: _kept(ctx) == had, "no recording is left behind")
    ctx.note("recordings in put.gd's folder before and afterwards: %d, %d" % (len(had), len(_kept(ctx))))


def _open_region(ctx, edit=False, accessible=True, at_once=None):
    # action.invoke durably acknowledges before interactive acquisition finishes.
    # Surface setup therefore does not depend on the shell window's layout.
    opened = _result(ctx.view("action.invoke", {"action": "edit" if edit else "region"}))
    ctx.expect(bool(opened.get("operationId")), "capture action returns a durable operation identity")
    oid = opened["operationId"]
    ctx.note("Capture operation " + oid)
    if at_once:
        at_once(oid)
    try:
        if accessible:
            ctx.wait(lambda: ctx.accessible({"name": "Capture region"}), "screenshot selector opened")
        else:
            ctx.wait(lambda: acquiring(_op(ctx, oid)), "capture selector acquiring")
        # view(action.invoke) has no shell-window role. Select the actual overlay
        # through the public focus contract before guarded keyboard/pointer input.
        _focus_selector(ctx, "region")
    except (RecipeBlocked, RecipeFailed) as error:
        _frame(ctx, "selector-readback-unavailable")
        observed = _op(ctx, oid)
        if observed["state"] == "failed":
            ctx.expect(False, "capture failed before selector input: " + observed.get("error", {}).get("code", "unknown"))
        if observed["state"] in ("accepted", "acquiring"):
            # Cleanup only; a blocked input is never represented as a cancel pass.
            _call(ctx, "operation.cancel", {"id": oid})
            ctx.blocked("Capture selector has no live AT-SPI node or authorized geometry in this session (#942): " + str(error), issue=942)
        raise
    return oid


def _op(ctx, oid):
    return _call(ctx, "operation.inspect", {"id": oid})


def acquiring(operation):
    """put.gd is at taking the picture of OPERATION, as operation.inspect tells it: from then on its selector can be open.
    Since 26.1223.11065 it no longer saves this step (#3685): the state stays "accepted", and the phase tells."""
    return operation["state"] == "acquiring" or operation["state"] == "accepted" and operation.get("phase") == "acquiring"


def _png_dimensions(ctx, path, width, height):
    probe = ctx.shell("python3 -c 'import struct,sys; print(*struct.unpack(\"!II\",open(sys.argv[1],\"rb\").read(24)[16:24]))' " + shlex.quote(path))
    ctx.expect(probe.get("returncode") == 0 and probe.get("stdout", "").strip() == f"{int(width)} {int(height)}", "capture dimensions match chosen output")
    _retain(ctx, path, "png")


def _retain(ctx, path, kind):
    """Export only signature-checked synthetic outputs from this private run."""
    require_owned_session(ctx, "original payload export", issue=717)
    program = '''import base64,hashlib,json,os,stat
from pathlib import Path
p=Path(PATH);root=Path(ROOT).resolve(strict=True)
assert p.resolve(strict=True).is_relative_to(root)
fd=os.open(p,os.O_RDONLY|os.O_NOFOLLOW)
with os.fdopen(fd,'rb') as f:
 s=os.fstat(f.fileno());assert stat.S_ISREG(s.st_mode) and s.st_uid==os.getuid() and 0<s.st_size<=32*1024*1024
 data=f.read(32*1024*1024+1);assert len(data)==s.st_size
assert data.startswith(bytes([137,80,78,71,13,10,26,10])) if KIND=='png' else data[4:8]==b'ftyp'
print(json.dumps({'bytes':len(data),'sha256':hashlib.sha256(data).hexdigest()}))
'''.replace('PATH', repr(path)).replace('ROOT', repr(ctx.target.root)).replace('KIND', repr(kind))
    reply = ctx.shell("python3 - <<'SD_RETAIN'\n" + program + 'SD_RETAIN\n')
    ctx.expect(reply.get("returncode") == 0, "synthetic functional artifact readback succeeded")
    value = json.loads(reply["stdout"])
    # Payload bytes are not command evidence. Keep them memory-only on the
    # authenticated target transport; the evidence redactor sees size/hash only.
    transfer = program[:program.index('print(json.dumps(')] + 'print(base64.b64encode(data).decode())\n'
    payload = ctx.target.execute("python3 - <<'SD_RETAIN_BYTES'\n" + transfer + 'SD_RETAIN_BYTES\n', timeout=30)
    ctx.expect(payload.get("returncode") == 0, "synthetic artifact payload transport succeeded")
    data = base64.b64decode(payload["stdout"].strip(), validate=True)
    digest = hashlib.sha256(data).hexdigest()
    ctx.expect(len(data) == value["bytes"] and digest == value["sha256"], "functional artifact transport hash matches")
    # Original PNG/MP4 payloads belong in a private functional archive, outside
    # the core's text/visible-frame audit. Their hashes remain in the receipt.
    directory = ctx.out.with_name(ctx.out.name + "-functional")
    directory.mkdir(mode=0o700, exist_ok=True)
    output = directory / (digest + "." + kind)
    ctx.expect(not output.is_symlink(), "functional artifact destination is a regular owned file")
    if not output.exists():
        with output.open("xb") as stream:
            stream.write(data)
        output.chmod(0o600)
    ctx.expect(hashlib.sha256(output.read_bytes()).hexdigest() == digest, "retained functional artifact hash matches")
    output.with_suffix(output.suffix + ".json").write_text(json.dumps({"source": path, "bytes": len(data), "sha256": digest, "kind": kind}) + "\n")
    ctx.note("Retained synthetic " + kind + " sha256=" + digest)


def _cancel_region(ctx, oid, key="Esc"):
    if key == "right":
        x, y, w, h = _screen(ctx)
        ctx.click_at(int(x + w / 2), int(y + h / 2), button="right")
    else:
        ctx.keys(key)
    op = ctx.wait(lambda: (o if (o := _op(ctx, oid))["state"] in ("cancelled", "failed") else None), "capture cancelled")
    ctx.expect(op.get("cancelled") or op.get("error", {}).get("code") == "cancelled", "cancel has no capture result")
    ctx.expect(not op.get("items"), "cancel creates no artifact")


def _requester_hidden(caps):
    # KWin 6.6+ leaves the requesting client's windows out of its own stream (#1246).
    return consent.acquisition(caps, {"kind": "region"}) == "kde-screencast" \
        and caps.get("kdeScreencast", {}).get("hidesRequester") is True


def _open_record(ctx, entire=False, rect=None, fps=15):
    caps = _call(ctx, "recording.capabilities")
    if not caps.get("formats"):
        ctx.blocked("This desktop has no recording formats")
    target = {"kind": "region"}
    if entire or rect is not None:
        target["rect"] = _screen(ctx) if entire else rect
    portal = getattr(ctx, "_selectors_consent", None)
    if portal:
        # consent.start writes its monitor program before launching it. Unlike
        # the manager's app-profile scope, this per-local scope is still fresh.
        portal[0].initialize()
    ctx.note('recording acquisition=' + consent.acquisition(caps, target))
    watch = consent.start(portal[0], target=target, capabilities=caps) if portal else None
    opened = _result(ctx.view("recording.prepare", {"target": target, "format": "mp4", "codec": "h264", "fps": fps, "audio": {"system": False}}))
    ctx.expect(bool(opened.get("recordingId")), "recording prepare returns an operation identity")
    rid = opened["recordingId"]
    if portal:
        portal[1][rid] = watch
    ctx.note("Recording operation " + rid)
    if "rect" in target:
        _state(ctx, rid, "ready")
    else:
        ctx.wait(lambda: _inspect(ctx, rid).get("selecting"), "recording selector opened")
        try:
            _focus_selector(ctx, "recsel")
        except (RecipeBlocked, RecipeFailed) as error:
            _frame(ctx, "recording-selector-readback-unavailable")
            observed = _inspect(ctx, rid)
            _cancel_record(ctx, rid)
            ctx.expect(observed["state"] != "failed", "recording failed before selector input")
            ctx.blocked("Recording selector input/readback unavailable (#942): " + str(error), issue=942)
    return rid


def _inspect(ctx, rid):
    return _call(ctx, "recording.inspect", {"id": rid})


def _state(ctx, rid, wanted):
    portal = getattr(ctx, "_selectors_consent", None)
    if wanted == "ready" and portal and rid in portal[1]:
        return consent.await_ready(portal[0], rid, portal[1][rid], timeout=45)
    if wanted == "cancelled":
        # Cancel retires the active recording session. Its durable operation is
        # the inspectable result, not recording.inspect (which is now unavailable).
        return ctx.wait(lambda: (s if (s := _op(ctx, rid))["state"] == wanted else None), "recording cancelled")
    return ctx.wait(lambda: (s if (s := _inspect(ctx, rid))["state"] == wanted else None), "recording " + wanted, timeout=45)


def _answered(ctx, rid):
    """Enter closes the picker. Asked before anything waits for the screen share that a choice starts."""
    ctx.wait(lambda: not _inspect(ctx, rid).get("selecting"), "Enter chooses the area")


def _choose(ctx, rid, rect=None):
    if rect is None:
        ctx.keys("Right")
        rect = _half(_screen(ctx))
        # The ready target independently verifies the keyboard-selected bounds.
        _press(ctx, lambda: ctx.keys("Return"))
        _answered(ctx, rid)
    else:
        x, y, w, h = rect
        ctx.drag((int(x), int(y)), (int(x + w), int(y + h)))
    ready = _state(ctx, rid, "ready")
    ctx.note("Observed recording target " + str(ready["target"]))
    _frame(ctx, "chosen-recording-area")
    ctx.expect(ready["target"]["rect"] == rect, "chosen recording bounds match real input")
    ctx.expect(not ready["selecting"], "selector closes before ready bar")
    ctx.note("Inspected recording target " + str(rect))
    return ready


@entry
def _cancel_record(ctx, rid):
    _stands(ctx)        # also after a check that failed while the clip ran
    with critical(review=ctx.review, label='recording cancellation'):
        # Keep both bounded resident requests together if a deadline or stop
        # arrives during inspection. Never cancel a different active recording.
        if _call(ctx, "recording.capabilities", cleanup=True).get("active") == rid:
            _call(ctx, "recording.cancel", {"id": rid}, cleanup=True)


def _ready(ctx, entire=False, covered=False, fps=30):
    # Prepare the bar's surface, independently of the selector input/readback
    # gate. Selection gestures have their own recipes; every bar transition
    # below still comes from real input, never recording.start/pause/stop.
    rect = _screen(ctx) if entire else _env(ctx)["rect"]
    if not covered:     # by a window of the check's own, which has to stay on top
        whole_again(ctx)
    rid = _open_record(ctx, rect=rect, fps=fps)
    try:
        ctx.expect(_inspect(ctx, rid)["target"]["rect"] == rect, "bar setup uses the requested synthetic region")
    except Exception:
        _cancel_record(ctx, rid)
        raise
    return rid


def _recorded(ctx, rid, pauses=(), sound=False, file=None, area=None, timed=True, fps=30):
    """The stopped recording, decoded: the numbered pattern runs in real time and only PAUSES are missing. FILE: another one in its place.
    AREA: what was chosen by hand, when put.gd's word for it is not enough. TIMED: False where our own pictures held the recording up; such a check is no proof that a clip runs smoothly, and says so.
    FPS: the pictures a second that were asked for."""
    info, scene = _inspect(ctx, rid), _env(ctx)["rect"]
    area = area or info["target"]["rect"]
    scale = info["canvas"][0] / area[2]
    crop = [round(v * scale) for v in (scene[0] - area[0], scene[1] - area[1], scene[2], scene[3])]
    problems, _ = grade_source(ctx, rid, file or keep_source(ctx, rid), area, its_own=not file, timed=timed, pauses=list(pauses), sound=sound, fps=fps,
                                   crop=None if crop == [0, 0, *info["canvas"]] else crop)
    ctx.expect(not problems, "; ".join(problems) or "the recording shows the chosen area, moving, " + ("in real time" if timed else "but how smoothly was not judged"))
    _new(ctx, rid)


@contextmanager
def _bar_input(ctx):
    try:
        yield
    except RecipeFailed as error:
        if re.fullmatch(r"input target 'bar(?:-[a-z-]+)?' is obscured by .+", str(error)):
            # The core foreground guard refuses the gesture. Preserve the live
            # surface and independent cursor/focus readback before API cleanup.
            _frame(ctx, "bar-input-refused")
            if ctx.profile.get("session") == "x11":
                witness = ctx.shell("xdotool getmouselocation --shell; xprop -root _NET_ACTIVE_WINDOW")
                if witness.get("returncode") == 0:
                    ctx.note("X11 cursor/focus witness: " + witness.get("stdout", "").strip())
            ctx.blocked("Recording bar foreground authorization unavailable (#664): " + str(error), issue=664)
        raise


def _bar_click(ctx, control, window):
    with _bar_input(ctx):
        ctx.click(control, window=window)


def _bar_point(box, point):
    return tuple(round((point[i] - box.get(("screen_x", "screen_y")[i], 0)) * box.get("scale", 1)) for i in (0, 1))


def _on_screen(ctx, box):
    x, y, w, h = _screen(ctx)
    return x <= box["x"] and y <= box["y"] and box["x"] + box["width"] <= x + w and box["y"] + box["height"] <= y + h


def _bar_drag(ctx, start, end):
    with _bar_input(ctx):
        ctx.drag(start, end)


def _left_out(ctx):
    """Red: the press never reaches put.gd."""
    ctx._left_out = True


def _press(ctx, act, broken=True):
    """The press a recipe is about; a red run leaves it out when BROKEN says that this is the one."""
    if broken:
        ctx.break_here()
        if getattr(ctx, "_left_out", False):
            return
    act()


def _start(ctx, rid, broken=False):
    """Returns when the press began: before it, the machine may have had to calm down."""
    with while_shown(ctx, rid, "first"):
        asked = time.monotonic()
        _press(ctx, lambda: _bar_click(ctx, "record", window="bar-ready"), broken)
        _state(ctx, rid, "recording")
    return asked


def _goes_on(ctx, rid):
    """Red: behind the bar that says Paused, put.gd records two more seconds."""
    _call(ctx, "recording.resume", {"id": rid})
    _state(ctx, rid, "recording")
    ctx.shell("sleep 2")
    _call(ctx, "recording.pause", {"id": rid})
    _state(ctx, rid, "paused")


def _stop(ctx, rid, pauses=(), broken=False, timed=True):
    _stopped(ctx, rid, broken)
    _recorded(ctx, rid, pauses, timed=timed)


def _stopped(ctx, rid, broken=False):
    ctx.shell("sleep 2")
    window = "bar-handle" if _inspect(ctx, rid).get("overlayPlacement") == "handle" else "bar-recording"
    with while_shown(ctx, rid, "last"):
        _press(ctx, lambda: _bar_click(ctx, "stop", window=window), broken)
        reviewed = _state(ctx, rid, "reviewing")
    _stands(ctx)
    ctx.expect(reviewed["durationUs"] > 0, "stopped clip has retained duration")


def _hold_still(ctx):
    """Stop the moving pattern, so a capture and a later look at the screen can be compared."""
    _env(ctx)["command"]("freeze")
    ctx.shell("sleep .3")


def _in_turn(ctx):
    """Red: every press is left out once, and what is missing then is noted. It is made after that, so that the next one gets its turn."""
    ctx._missed = []


def _turning(ctx):
    """In a red run that leaves out one press after the other."""
    return bool(ctx.red) and getattr(ctx.recipe, "red", None) is _in_turn and getattr(ctx, "_missed", None) is not None


def _stopped_early(ctx, failure):
    """A run that breaks several things in turn is a failure only with _tell, which comes after the last of them."""
    if isinstance(failure, RecipeFailed) and _turning(ctx) and getattr(ctx, "_told", None) is not ctx.recipe:
        raise RecipeBlocked("it stopped before every break was made: " + str(failure)) from failure


def recipe(*interactions, red=None, **more):
    """api.recipe; a check with _in_turn also gets _stopped_early around it."""
    register = api.recipe(*interactions, red=red, **more)

    def wrap(check):
        @functools.wraps(check)
        def run(ctx):
            try:
                check(ctx)
            except RecipeFailed as failure:
                _stopped_early(ctx, failure)
                raise
        return register(run)
    return wrap if red is _in_turn else register


@contextmanager
def _is_broken(ctx):
    """Only in here does a red run look at something that it has broken or left out. See _proof."""
    before, ctx._breaking = getattr(ctx, "_breaking", False), True
    try:
        yield
    finally:
        ctx._breaking = before


def _without(ctx, seen, what="the press"):
    """In a red run SEEN must fail here, where WHAT is left out."""
    missed = getattr(ctx, "_missed", None)
    if missed is None:
        return
    wait = ctx.wait
    # KNOWN stays out: what fails on purpose here is no known fault of put.gd.
    ctx.wait = lambda predicate, about, timeout=10.0, interval=0.2, known=None: wait(predicate, about, min(timeout, 3), interval)
    try:
        with _is_broken(ctx):
            seen()
    except RecipeFailed as error:
        if not getattr(error, "expected", False):
            raise
        missed.append(str(error).removeprefix("timeout: "))
    else:
        raise RecipeBlocked("the check says yes without %s, after %d that were missed%s" % (what, len(missed), ", the last one: " + missed[-1] if missed else ""))
    finally:
        ctx.wait = wait


def _each(ctx, act, seen):
    """ACT, and then SEEN holds. A red run looks without ACT first."""
    ctx.break_here()
    _without(ctx, seen)
    act()
    return seen()


def _broken(ctx, breaks, seen):
    """SEEN holds for what was made. A red run lets BREAKS spoil that first, and nothing after this may need it."""
    ctx.break_here()
    if getattr(ctx, "_missed", None) is None:
        return seen()
    breaks(ctx)
    try:
        with _is_broken(ctx):
            seen()
    except RecipeFailed as error:
        if not getattr(error, "expected", False):
            raise
        ctx._missed.append(str(error).removeprefix("timeout: "))
    else:
        raise RecipeBlocked("the check says yes to what was broken")


def _tell(ctx):
    """The end of such a recipe: a red run fails here, with all it missed."""
    missed = getattr(ctx, "_missed", None)
    if missed:
        ctx._told = ctx.recipe      # the run came to its end: every break was made
        ctx.expect(False, "%d left out or broken in turn, each one missed: %s" % (len(missed), "; ".join(missed)))


def _proof(ctx, name, words, test):
    """TEST shows NAME, whatever it says; the screen as it was then is kept with it, or while a clip runs what put.gd said (_runs).
    WORDS are the same when it says no."""
    from tools.lab.surface_driver.recipes import in_turn
    runs = lambda: getattr(ctx, "_clip_runs", False)
    with proves(ctx, name, words, lambda: in_turn.FOUND if runs() else words):
        try:
            said = test()
        except RecipeFailed as error:
            if not (getattr(ctx, "_breaking", False) and runs()):
                ctx.frame(words)        # one taken later would show something else
            if getattr(ctx, "_missed", None) is not None and not getattr(ctx, "_breaking", False):
                raise RecipeBlocked("nothing was broken at this moment, and still the check says no: " + str(error)) from error
            said = str(error).removeprefix("timeout: ")
            if getattr(error, "expected", False) and said != words:
                error.args = (words + "; " + said,)     # what TEST measured stays beside it
            raise
        ctx.expect(True, words)     # WORDS hold exactly if TEST does: the receipt has them among what was proved, or was missed
        if runs():
            in_turn.found(ctx, shown=words, put_gd_says={key: said[key] for key in ("state", "durationUs") if key in said} if isinstance(said, dict) else None)
        else:
            ctx.frame(words)
        return said


# Our pictures of a virtual machine's screen make it stall (#3084), so none is taken while a clip runs that is judged for smoothness.
def _runs(ctx):
    """From here on the clip runs. A picture taken after it would show something else, so a proof keeps put.gd's own words instead."""
    ctx._clip_runs = True


def _stands(ctx):
    """The clip is paused or has ended: pictures are taken again."""
    ctx._clip_runs = False


def _new(ctx, rid):
    """The recording RID is no older one. A red run gets an older one once, after what is right has been seen."""
    if getattr(ctx, "_missed", None) is None:
        return is_new(ctx, rid)
    marker.older(ctx)
    try:
        _broken(ctx, lambda _ctx: None, lambda: is_new(ctx, rid))
    finally:
        marker.older(ctx, False)


def _spoiled(ctx):
    """Red run: the saved picture is another one, as if put.gd had captured something else."""
    seen.spoil(ctx, *ctx._captured)


def _picture_is(ctx, oid, rect):
    """The capture is finished, only saved here, and its picture is that part of the screen."""
    op = ctx.wait(lambda: (o if (o := _op(ctx, oid))["state"] == "completed" else None), "local capture completed")
    ctx.expect(len(op["items"]) == 1, "capture produced one picture")
    item = op["items"][0]
    ctx.expect(item["local"]["status"] == "saved", "capture saved locally")
    ctx.expect(item["uploadStatus"] != "uploaded", "local route did not publish")
    _png_dimensions(ctx, item["local"]["path"], *rect[2:])
    ctx._captured = [item["local"]["path"]]
    ctx.break_here()
    # The middle of the screen: banners and the bar change by themselves.
    seen.shows(ctx, seen.picture(ctx, item["local"]["path"]), seen.screen(ctx), rect[:2],
               "the picture is that part of the screen", _half(_screen(ctx)))
    return item


def _moves_on(ctx):
    """Red run: the pattern and its clock go on after the capture, so the picture is an older one."""
    before = seen.screen(ctx)
    _env(ctx)["command"]("raise")
    _env(ctx)["command"]("resume")
    ctx.shell("sleep 1")
    _hold_still(ctx)
    if seen.alike(before, seen.screen(ctx)) >= seen.SHARE:
        ctx.blocked("the pattern did not go on")


def _of_now(ctx, path, origin):
    """The picture has the pattern and its clock as they stand on the screen now."""
    seen.shows(ctx, seen.picture(ctx, path), seen.screen(ctx), origin, "the picture is from this moment, not an older one", _env(ctx)["rect"])


def _refused(ctx, oid, rect):
    """The picture is right. A red run spoils it once, and once hands over an older one."""
    _broken(ctx, _spoiled, lambda: _picture_is(ctx, oid, rect))
    if getattr(ctx, "_missed", None) is not None:
        _spoiled(ctx)       # turned round twice it is what it was
    _broken(ctx, _moves_on, lambda: _of_now(ctx, ctx._captured[0], rect[:2]))


def _selector_shown(ctx):
    """The screenshot selector is on the screen. GNOME Shell draws it itself and tells no screen reader, so there the Shell is asked too."""
    return _visible(ctx, "Capture region") or _shell_shows(ctx, "Capture region")


def _shell_shows(ctx, name):
    """GNOME Shell has put.gd's selector NAME on the screen."""
    compositor = ctx.profile.get("compositor") or {}
    if compositor.get("kind") != "gnome-lab-witness":
        return False
    try:
        return bool(ctx._probe("geometry", {"selector": True, "accessible": {"name": name}, "compositor": compositor}))
    except RecipeBlocked as error:
        if "live window match is missing or ambiguous (0 matches)" not in str(error):
            raise
        return False


def _selector_stands(ctx):
    """Asked before the selector goes: where nothing ever finds it, it would always seem to be gone."""
    try:
        ctx.wait(lambda: _selector_shown(ctx), "the selector is on the screen", timeout=5)
    except RecipeFailed:
        ctx.blocked("nothing tells here whether the selector is on the screen")


def _selector_closed(ctx):
    ctx.wait(lambda: not _selector_shown(ctx), "the selector is gone from the screen", timeout=5)


def _history_count(ctx):
    return _call(ctx, "history.list", {"limit": 1}).get("total", 0)


def _region_key(part, prefixes, changes):
    """PART of the arrow keys' work: each arrow with each of PREFIXES changes the selection by 1 or 10 px, and the picture is that part."""
    @recipe("region.key-" + part, needs=NEEDS, timeout=240, red=_in_turn)
    def region_key(ctx):
        with _local(ctx):
            _hold_still(ctx)
            oid = _open_region(ctx)
            done = False
            try:
                _frame(ctx, "before", reference="46-region-entire-display")
                rect = _half(_screen(ctx))
                # The first arrow makes a selection in the middle.
                _each(ctx, lambda: ctx.keys("Right"), lambda: _expect_rect(ctx, rect))
                _frame(ctx, "centred", reference=REGION)
                # Ends away from where it started, so the picture shows what the keys did.
                for prefix, step in zip(prefixes, (1, 10)):
                    for number, (key, by) in enumerate((*changes.items(), *list(changes.items())[:2])):
                        rect = [r + c * step for r, c in zip(rect, by)]
                        if not number:
                            _without(ctx, lambda: _expect_rect(ctx, rect))
                        ctx.keys(prefix + key)
                        _expect_rect(ctx, rect)
                _frame(ctx, "after", reference=REGION)
                ctx.keys("Return")
                done = True
                _picture_is(ctx, oid, rect)
                _tell(ctx)
            finally:
                if not done:
                    _cancel_region(ctx, oid)
    region_key.__name__ = "region_key_" + part
    return region_key


region_key_arrows = _region_key("arrows", ("", "Ctrl+"), {
    "Right": (1, 0, 0, 0), "Down": (0, 1, 0, 0), "Left": (-1, 0, 0, 0), "Up": (0, -1, 0, 0)})
region_key_resize = _region_key("resize", ("Shift+", "Ctrl+Shift+"), {
    "Left": (0, 0, -1, 0), "Up": (0, 0, 0, -1), "Right": (0, 0, 1, 0), "Down": (0, 0, 0, 1)})


def _selector_back(ctx):
    """Red run: the selector is on the screen again, as if the key or click had not closed it."""
    _call(ctx, "action.invoke", {"action": "region"})
    ctx.wait(lambda: _selector_shown(ctx), "the selector is open again")


def _region_cancel(interaction, gesture):
    @recipe(interaction, needs=NEEDS, red=_selector_back)
    def cancel(ctx):
        with _local(ctx):
            before = _history_count(ctx)
            oid = _open_region(ctx, accessible=False)
            _frame(ctx, "before", reference="46-region-entire-display")
            _selector_stands(ctx)
            _cancel_region(ctx, oid, gesture)
            ctx.break_here()
            _selector_closed(ctx)
            _frame(ctx, "after")
            ctx.expect(_history_count(ctx) == before, "nothing was added to History")
    cancel.__name__ = "region_cancel_" + gesture.lower()
    return cancel


region_cancel_esc = _region_cancel("region.key-esc", "Esc")
region_cancel_right = _region_cancel("region.right-click", "right")


def _capture(ctx, gesture):
    _hold_still(ctx)
    oid = _open_region(ctx, accessible=False)
    try:
        _frame(ctx, "before-" + gesture, reference="46-region-entire-display")
        rect = _screen(ctx) if gesture == "Return" else _half(_screen(ctx))
        x, y, w, h = map(int, rect)
        if gesture == "selection":
            for key in ("Right", "Ctrl+Down"):
                ctx.keys(key)
            rect[1] += 10
        _without(ctx, lambda: _picture_is(ctx, oid, rect))
        if gesture == "drag":
            ctx.drag((x, y), (x + w, y + h))
        else:
            ctx.keys("Return")
        _picture_is(ctx, oid, rect)
        _frame(ctx, "after-" + gesture)
        return oid, rect
    finally:
        if _op(ctx, oid)["state"] in ("accepted", "acquiring"):
            _call(ctx, "operation.cancel", {"id": oid})


@recipe("region.key-enter", needs=NEEDS, timeout=240, red=_in_turn)
def region_enter(ctx):
    """Return takes the selection; with nothing selected it takes the whole display."""
    with _local(ctx):
        ctx.break_here()
        _capture(ctx, "Return")
        _capture(ctx, "selection")
        _tell(ctx)


def _region_goes(ctx, route, profile=None):
    current = _call(ctx, "settings.get")
    _call(ctx, "settings.patch", {"expectedRevision": current["metadata"]["acceptedRevision"],
                                 "patch": {"actions": {"region": {"destination": route, "profileId": profile}}}})


@recipe("region.to-local", needs=NEEDS, timeout=300, red=_in_turn)
def region_to_local(ctx):
    """Releasing the mouse saves the picture here: it is in History, and no link and no upload came of it."""
    with _local(ctx):
        before = _history_count(ctx)

        def only_here(oid):
            row = _call(ctx, "history.list", {"limit": 1})["records"][0]
            ctx.expect(_history_count(ctx) == before + 1 and row.get("operationId") == oid and row.get("uploadStatus") != "uploaded"
                       and not (row.get("receipt") or {}).get("directUrl"), "History has one new picture that was only saved here")
        ctx.break_here()
        if getattr(ctx, "_missed", None) is not None:       # the same drag, but put.gd uploads what it takes
            service = ctx.fixture("loopback-s3")
            _region_goes(ctx, "upload", service["profile_id"])
            oid = _open_region(ctx, accessible=False)
            x, y, w, h = map(int, _half(_screen(ctx)))
            ctx.drag((x, y), (x + w, y + h))
            done = ctx.wait(lambda: (o if (o := _op(ctx, oid))["state"] in ("completed", "failed", "partial") else None), "the picture is uploaded", timeout=40)
            if done["state"] != "completed" or done["items"][0]["uploadStatus"] != "uploaded":
                ctx.blocked("the picture for the deliberate failure was not uploaded")
            _without(ctx, lambda: only_here(oid), "saving only here")
            _region_goes(ctx, "local")
            before = _history_count(ctx)
        oid, rect = _capture(ctx, "drag")
        only_here(oid)
        _refused(ctx, oid, rect)
        _tell(ctx)


@recipe("region.drag", needs=NEEDS, timeout=240, red=_in_turn)
def region_capture(ctx):
    """A drag captures exactly its area; a click cancels and saves nothing."""
    with _local(ctx):
        ctx.break_here()
        taken = _capture(ctx, "drag")
        _refused(ctx, *taken)
        # A click (zero-size drag) must cancel rather than capture a pixel.
        oid = _open_region(ctx, accessible=False)
        x, y, _, _ = map(int, _half(_screen(ctx)))
        _frame(ctx, "before-tiny", reference="46-region-entire-display")
        _each(ctx, lambda: ctx.click_at(x, y),
              lambda: ctx.wait(lambda: _op(ctx, oid)["state"] in ("cancelled", "failed"), "zero-size region cancelled"))
        ctx.expect(not _op(ctx, oid)["items"], "zero-size region creates no image")
        _frame(ctx, "after-tiny")
        _tell(ctx)


def _drawn_over(ctx):
    _call(ctx, "editor.apply", {"id": ctx._editing, "commands": [{"op": "add", "shape": {"kind": "redact", "rect": [50, 50, 300, 200]}}]})


@recipe("region.to-editor", needs=NEEDS, timeout=300, red=_in_turn)
def region_editor(ctx):
    """Releasing the mouse opens the editor with that part of the screen."""
    folder = _env(ctx)["output_dir"]
    path, older = folder + "/from-editor.png", folder + "/older-from-editor.png"

    @contextmanager
    def edited(look=lambda *_, **__: None):
        oid = _open_region(ctx, edit=True)
        ctx._editing = oid
        try:
            ctx.expect("Opens the image editor" in _description(ctx), "edit outcome is announced")
            look("before", reference="46-region-entire-display")
            ctx.drag((x, y), (x + w, y + h))
            ctx.wait(lambda: _op(ctx, oid)["state"] == "editing", "capture enters editor")
            info = _call(ctx, "editor.inspect", {"id": oid})
            ctx.expect((info["width"], info["height"]) == (w, h), "the editor has a picture of the dragged size")
            look("after", window="editor", reference="20-editor-redact")
            yield lambda to: _call(ctx, "editor.saveCopy", {"id": oid, "path": to, "overwrite": True})
        finally:
            _call(ctx, "editor.cancel", {"id": oid})
    with _local(ctx):
        x, y, w, h = map(int, _half(_screen(ctx)))
        ctx.break_here()
        _hold_still(ctx)
        if getattr(ctx, "_missed", None) is not None:
            with edited() as save:
                save(older)
            _moves_on(ctx)
        shown = seen.screen(ctx)

        def has_it(file):
            seen.shows(ctx, seen.picture(ctx, file), shown, (x, y), "the editor has that part of the screen as it was at that moment")

        def saved():
            save(path)
            has_it(path)
        with edited(lambda *a, **k: _frame(ctx, *a, **k)) as save:
            saved()
            _without(ctx, lambda: has_it(older), "a new picture")
            _broken(ctx, _drawn_over, saved)
        _tell(ctx)


@recipe("region.outcome-line", needs=NEEDS, timeout=240, destinations=("local",), red=_in_turn)
def region_outcome(ctx):
    """The selector tells a screen reader what a release will do: save here, upload and where to, or open the editor.
    It is not drawn: since #629 the screen shows only the short hint."""
    with _local(ctx):
        service = ctx.fixture("loopback-s3")
        ctx.break_here()

        def read(edit, says, label=None):
            oid = _open_region(ctx, edit=edit)
            try:
                ctx.expect(says in _description(ctx), "the selector says: " + says)
                if label:
                    _frame(ctx, label, reference="46-region-entire-display")
            finally:
                _cancel_region(ctx, oid)

        # Saving here is how it starts, so uploading goes first: each text is a new one.
        for route, says in (("upload", "Uploads right away to Synthetic loopback S3"), ("local", "Saves locally"), ("edit", "Opens the image editor")):
            _without(ctx, lambda: read(False, says), "the change to " + route)
            if route != "edit":
                _region_goes(ctx, route, service["profile_id"])
            read(route == "edit", says, route)
        _tell(ctx)


HINT = "Drag to select", "Esc to cancel"


def _hint_words(ctx, picture):
    """What the hint says. On Omarchy's magenta page the reader found nothing at all in colour, and every word in grey (#3440)."""
    from tools.lab.surface_driver.recipes.tray import _ocr
    for look in (picture, picture.convert("L")):
        words = " ".join(line["text"] for line in _ocr(ctx, look))
        if all(part in words for part in HINT):
            break
    return words


@recipe("region.hint-pill", needs=NEEDS, timeout=240, red=_in_turn)
def region_hint(ctx):
    """The hint is there at first and gone two seconds later; a selection shows its size beside it."""
    from PIL import ImageChops
    from tools.lab.surface_driver import tray_pixels
    from tools.lab.surface_driver.recipes.tray import _ocr
    with _local(ctx):
        _hold_still(ctx)
        if ctx.profile.get("notification_server") == "quickshell":
            ctx.clear_screen()      # Omarchy keeps put.gd's older banners in the corner
        without, place = seen.screen(ctx), []

        def new(image):
            """The hint: a wide, low box in the middle that wasn't there before. A banner in the corner is none, nor is the pointer,
            which a desktop can hide meanwhile, nor Plasma's taskbar, as wide as the screen, which comes back with the selector (#3197)."""
            boxes = [b for b in tray_pixels.changed(without, image, (0, 0, image.width, 32))
                     if 100 < b[2] - b[0] < image.width * .9 and b[3] - b[1] < 100 and abs(b[0] + b[2] - image.width) < 80]
            return boxes[0] if len(boxes) == 1 else None

        def faded(look):
            x0, y0, x1, y1 = place[-1]
            ctx.expect(ImageChops.difference(without, look).crop((x0 - 8, max(32, y0 - 8), x1 + 8, y1 + 8)).getbbox() is None, "the hint has faded")

        def cut_short(oid):
            """Red: the selector goes away with its hint as soon as it is there, as it did without animations (#2861)."""
            _call(ctx, "operation.cancel", {"id": oid})
            hint_shows(oid)

        def hint_shows(oid):
            """Looked at from the first moment on: by the time a slow desktop has named the selector, the hint has gone."""
            ctx._selecting = oid
            looks, began = [], time.monotonic()
            while time.monotonic() - began < 3:
                looks.append((time.monotonic() - began, seen.screen(ctx)))
            hint = [look for look in looks if new(look[1])]
            clear = hint[len(hint) // 2:][:1]      # the first and the last looks can show it fading in or out, too faint to read
            path = ctx.out / "frames" / ctx.recipe.name / ("%02d-hint-at-once.png" % len(ctx.frames))
            path.parent.mkdir(parents=True, exist_ok=True)
            ctx.evidence.frame((clear or looks[len(looks) // 4:])[0][1], path)       # without a hint, the screen when it should be there
            ctx.frames.append(Frame("hint-at-once", str(path.relative_to(ctx.out))))
            ctx.note("%d looks in 3 s; %s" % (len(looks), "the hint is there from %.2f to %.2f s" % (hint[0][0], hint[-1][0]) if hint else "no hint"))
            ctx.expect(len(hint) > 1 and hint[-1][0] > 1, "the hint is drawn for more than a second")
            place.append(box := new(clear[0][1]))
            words = _hint_words(ctx, clear[0][1].crop((box[0] - 8, 0, box[2] + 8, box[3] + 40)))
            ctx.note("the hint says: " + words)
            ctx.expect(all(part in words for part in HINT), "the hint says what to do")
            # Red: as if the hint stayed.
            _without(ctx, lambda: faded(hint[-1][1]), "fading")
        ctx._selecting = None
        try:
            ctx.break_here()
            _without(ctx, lambda: _open_region(ctx, at_once=cut_short), "the hint")
            _open_region(ctx, at_once=hint_shows)
            later = seen.screen(ctx)
            _frame(ctx, "faded", reference="46-region-entire-display")
            faded(later)
            x, y, w, h = map(int, _half(_screen(ctx)))
            for number, (key, size) in enumerate((("Right", (w, h)), ("Ctrl+Shift+Left", (w - 10, h))), 1):
                def sized():
                    ctx.shell("sleep .3")
                    look = seen.screen(ctx)
                    # What is new above or below the selection; small text needs to be enlarged to be read.
                    read = ""
                    for top in (y - 60, y + h + 4):
                        strip = (x, top, x + w, top + 56)
                        label = look.crop(strip)
                        if box := ImageChops.difference(without.crop(strip), label).getbbox():
                            label = label.crop((box[0] + 4, box[1] + 3, box[2] - 4, box[3] - 3))
                            read += " ".join(line["text"] for line in _ocr(ctx, label.resize((label.width * 2, label.height * 2)), 6))
                    ctx.note("beside the selection: " + read)
                    ctx.expect(re.search(r"\b%d\W*[x×X]?\W*%d\b" % size, read), "the size beside the selection is its size: %d × %d" % size)
                _each(ctx, lambda: ctx.keys(key), sized)
                _frame(ctx, "size-" + str(number), reference=REGION)
            _cancel_region(ctx, ctx._selecting)
            _tell(ctx)
        finally:
            if ctx._selecting and acquiring(_op(ctx, ctx._selecting)):
                _call(ctx, "operation.cancel", {"id": ctx._selecting})


def _no_selector(ctx):
    """Red run: the selector goes away behind the recipe's back."""
    ctx.call('operation.cancel', {'id': ctx._selecting})
    ctx.wait(lambda: _op(ctx, ctx._selecting)['state'] == 'cancelled', 'the selector is cancelled')


def _put_layers(ctx, pids):
    """put.gd's own surfaces above all windows, as Hyprland lists them."""
    screens = json.loads(ctx.shell('hyprctl layers -j')['stdout'])
    return [s for screen in screens.values() for s in screen['levels'].get('3', []) if s['pid'] in pids]


@recipe('region.backends', needs=NEEDS, red=_no_selector)
def selector_is_a_layer(ctx):
    """Here the selector is put.gd's own surface above every window, as large as the screen, and gone after Escape."""
    if (ctx.profile.get('compositor') or {}).get('kind') != 'hyprctl':
        ctx.blocked('Only for Hyprland, which lists its surfaces')
    with _local(ctx):
        oid = ctx._selecting = _open_region(ctx)
        pids = {n['pid'] for n in ctx.accessible({'owned': True, 'name': 'Capture region'})}
        ctx.break_here()
        layers = _put_layers(ctx, pids)
        ctx.expect(len(layers) == 1 and [layers[0]['w'], layers[0]['h']] == _screen(ctx)[2:],
                   'one surface of put.gd covers the whole screen')
        ctx.frame('selector')
        _cancel_region(ctx, oid)
        ctx.wait(lambda: not _put_layers(ctx, pids), 'the surface is gone after Escape')
        ctx.frame('after')


def _region_mode(interaction, mode):
    def other_mode(ctx):
        """Red run: the other mode is set, as if this one had done nothing."""
        current = _call(ctx, "settings.get")
        _call(ctx, "settings.patch", {"expectedRevision": current["metadata"]["acceptedRevision"],
                                     "patch": {"preferences": {"regionSelectionMode": "live" if mode != "live" else "screenshot_first"}}})

    @recipe(interaction, needs=NEEDS, red=other_mode)
    def region_mode(ctx):
        """Live: the desktop goes on behind the selector and nothing is dimmed. Screenshot first: it stands still, and the picture is that moment."""
        with _local(ctx, mode):
            _env(ctx)["command"]("resume")
            x, y, w, h = map(int, _env(ctx)["rect"])
            pattern = lambda image: image.crop((x + 20, y + 40, x + w - 20, y + h - 20))
            screen = _screen(ctx)
            # A strip of the desktop beside the moving window, above a bar at the bottom: the full-screen window hides
            # Plasma's, and it is back as soon as the selector has the keyboard (Aurora, 2026-12-23: from row 1034 of 1080).
            still = [int(screen[0]) + 8, int(screen[1] + screen[3]) - 260, x - 16, 120] if x > 80 else None
            def moving():
                first = pattern(seen.screen(ctx))
                ctx.shell("sleep .7")
                share = seen.alike(first, pattern(seen.screen(ctx)))
                ctx.note("%.1f%% of the pattern stayed the same" % (share * 100))
                return share < .9
            ctx.expect(moving(), "the pattern moves before the selector opens")
            plain = seen.screen(ctx)
            ctx.break_here()
            oid = _open_region(ctx)
            try:
                _frame(ctx, "before", reference="46-region-entire-display")
                ctx.shell("sleep 2.2")   # the hint fades
                ctx.expect(moving() == (mode == "live"),
                           "the desktop goes on behind the selector" if mode == "live" else "the desktop stands still behind the selector")
                behind = seen.screen(ctx)
                if still:
                    part = (still[0], still[1], still[0] + still[2], still[1] + still[3])
                    ctx.expect(seen.alike(plain.crop(part), behind.crop(part)) > .99, "nothing is dimmed behind the selector")
                ctx.keys("Right")
                rect = _half(screen)
                _expect_rect(ctx, rect)
                _frame(ctx, "after", reference=REGION)
                if mode != "live":
                    ctx.keys("Return")
                    op = ctx.wait(lambda: (o if (o := _op(ctx, oid))["state"] == "completed" else None), "capture completed")
                    saved = seen.picture(ctx, op["items"][0]["local"]["path"])
                    seen.keep(ctx, saved, "saved")
                    seen.shows(ctx, saved, behind, rect[:2], "the picture is the moment that stood still")
                    ctx.expect(moving(), "the pattern moves again once the selector is gone")
            finally:
                if _op(ctx, oid)["state"] in ("accepted", "acquiring"):
                    _cancel_region(ctx, oid)
    region_mode.__name__ = "region_mode_" + mode
    return region_mode


region_mode_live = _region_mode("region.live-mode", "live")
region_mode_screenshot_first = _region_mode("region.screenshot-first", "screenshot_first")


def _copied_over(ctx):
    """Red run: another program takes the clipboard."""
    from tools.lab.surface_driver.recipes.editor import _copy_something_else
    _copy_something_else(ctx)


def _link_dead(ctx):
    """Red run: the picture is gone from the S3 server, so the link opens nothing."""
    from tools.lab.surface_driver.recipes import agents
    agents._object_gone(ctx)


@recipe("region.to-upload", needs=NEEDS, timeout=240, destinations=("local",), red=_in_turn)
def region_upload(ctx):
    """Releasing the mouse uploads that part of the screen at once: a banner says so and its link is on the clipboard."""
    from tools.lab.surface_driver.recipes import agents, tray
    with _local(ctx):
        service = ctx.fixture("loopback-s3")
        ctx.expect(service.get("isolated") and service.get("loopback") and service.get("address") == "127.0.0.1",
                   "capture upload uses the isolated guest loopback service")
        current = _call(ctx, "settings.get")
        _call(ctx, "settings.patch", {"expectedRevision": current["metadata"]["acceptedRevision"],
                                     "patch": {"actions": {"region": {"destination": "upload", "profileId": service["profile_id"]}}}})
        tray._banners_on(ctx)
        _hold_still(ctx)
        if tray._quiet_under_a_full_screen(ctx):
            # The pattern gets the focus back right after the drag, and the banner comes while it is still there.
            # Maximized it still fills the compared part: a small window's shadow changes there when the selector takes the focus (2026-12-23).
            _env(ctx)["command"]("maximized")
            ctx.shell("sleep 1")
        shown = seen.screen(ctx)
        oid = _open_region(ctx, accessible=False)
        try:
            _frame(ctx, "before-upload", reference="46-region-entire-display")
            x, y, w, h = map(int, _half(_screen(ctx)))
            ended = lambda: ctx.wait(lambda: (o if (o := _op(ctx, oid))["state"] in ("completed", "failed", "partial") else None),
                                     "synthetic region upload completed", timeout=40)
            ctx.break_here()
            _without(ctx, lambda: tray._notice(ctx, "Upload complete"), "the drag")
            result = _each(ctx, lambda: ctx.drag((x, y), (x + w, y + h)), ended)
            ctx.expect(result["state"] == "completed" and bool(result["items"]), "capture upload completes")
            ctx.expect(all(item["uploadStatus"] == "uploaded" for item in result["items"]), "every captured item was uploaded")
            _env(ctx)["command"]("quit")   # Hyprland draws no banner over a full-screen window
            notice = tray._notice(ctx, "Upload complete")
            ctx.frame("banner")     # a banner stays for a few seconds only: what the screen shows now tells why the next line failed
            tray._drawn_notice(ctx, notice)
            _frame(ctx, "after-upload")
            row = next(r for r in _call(ctx, "history.list", {"limit": 5})["records"] if r.get("operationId") == oid)
            ctx._agents = {"link": _call(ctx, "history.detail", {"id": row["id"]})["link"]}
            _broken(ctx, _copied_over, lambda: ctx.expect((ctx.clipboard_text() or "").strip() == ctx._agents["link"], "the clipboard has the link"))
            path = _env(ctx)["output_dir"] + "/served.png"
            ctx.shell("python3 -c " + shlex.quote("import sys,urllib.request;open(sys.argv[2],'wb').write(urllib.request.urlopen(sys.argv[1],timeout=10).read())")
                      + " " + shlex.quote(ctx._agents["link"]) + " " + shlex.quote(path))
            picture = seen.picture(ctx, path)
            seen.keep(ctx, picture, "served")
            ctx.expect(picture.size == (w, h), "the picture has the size of the drag")
            seen.shows(ctx, picture, shown, (x, y), "the link serves that part of the screen")
            _broken(ctx, _link_dead, lambda: ctx.expect(agents._fetch(ctx, ctx._agents["link"])["status"] == 200, "the link works"))
            _tell(ctx)
        finally:
            if _op(ctx, oid)["state"] in ("accepted", "acquiring"):
                _call(ctx, "operation.cancel", {"id": oid})


@recipe("recsel.key-enter", needs=NEEDS, timeout=240, red=_left_out)
def recording_selection(ctx):
    with _local(ctx):
        for gesture in ("Return", "entire"):
            rid = _open_record(ctx)
            try:
                _frame(ctx, "before-" + gesture, reference="47-record-entire-display")
                if gesture == "entire":
                    _press(ctx, lambda: ctx.keys("Return"))
                    _answered(ctx, rid)
                    ready = _state(ctx, rid, "ready")
                    ctx.expect(ready["target"]["rect"] == _screen(ctx), "Return with no selection chooses full active output")
                else:
                    _choose(ctx, rid)
                _frame(ctx, "after-" + gesture, window="bar", reference=BAR)
            finally:
                _cancel_record(ctx, rid)


def _larger(ctx):
    """Red: the hand moves far enough to choose a real area."""
    ctx._slip = 120


@recipe("recsel.drag", needs=RECORDS, timeout=360, red=_in_turn)
def recording_drag(ctx):
    """A drag chooses exactly its area, from 4 px on, and that area is what is recorded; a slip under 4 px is no area and cancels."""
    with _local(ctx):
        x, y, w, h = map(int, _half(_screen(ctx)))

        def chosen(area):
            def exactly():
                ctx.wait(lambda: not _inspect(ctx, rid)["selecting"], "a drag of %d by %d px chooses an area" % tuple(area[2:]))
                ready = _state(ctx, rid, "ready")
                ctx.expect(ready["target"]["rect"] == area, "it is exactly the area of the drag")
            _proof(ctx, "recsel.drag", "a drag of %d by %d px chooses exactly its area" % tuple(area[2:]), exactly)

        def recorded(area):
            _start(ctx, rid)
            ctx.shell("sleep 1")
            _stopped(ctx, rid)
            return lambda: _proof(ctx, "recsel.drag", "the recording shows exactly the area of the drag", lambda: _recorded(ctx, rid, area=area))
        for area in ([x, y, w, h], [x, y, 4, 4]):
            ctx.break_here()
            if getattr(ctx, "_missed", None) is not None:       # a drag that ends 10 px too far to the right
                rid = _open_record(ctx, fps=30)
                try:
                    ctx.drag((x, y), (x + area[2] + 10, y + area[3]))
                    _without(ctx, lambda: chosen(area), "the right drag")
                    if area[2] == w:
                        _without(ctx, recorded(area), "the right drag")
                finally:
                    _cancel_record(ctx, rid)
            rid = _open_record(ctx, fps=30)
            try:
                _each(ctx, lambda: ctx.drag((x, y), (x + area[2], y + area[3])), lambda: chosen(area))
                if area[2] == w:
                    recorded(area)()
            finally:
                _cancel_record(ctx, rid)
        had, takes = _kept(ctx), _pattern_takes(ctx)

        def gone():             # a picker that is still there takes this click itself, seen or not
            _proof(ctx, "recsel.drag", "after a slip the window underneath takes a click again", lambda: takes(_middle(ctx)))

        def slipped():
            _proof(ctx, "recsel.drag", "a drag of 3 px is no area and cancels", slip_cancels)

        def slip_cancels():
            slip = getattr(ctx, "_slip", 3)
            ctx.drag((x, y), (x + slip, y + slip))
            ended = ctx.wait(lambda: (o if (o := _op(ctx, rid))["state"] in ("cancelled", "failed") or not _inspect(ctx, rid)["selecting"] else None),
                             "the selector answers the release")
            seen = {} if ended["state"] in ("cancelled", "failed") else _inspect(ctx, rid)
            ctx.expect(ended["state"] == "cancelled", "a 3 px drag cancels; it ended as %s %s %s" % (
                seen.get("state", ended["state"]), (seen.get("target") or {}).get("rect", ""), (ended.get("error") or {}).get("code", "")),
                issue=2878 if "gnome" in ctx.desktop else 2891)
            ctx.expect(not _visible(ctx, "Start recording"), "no recording controls open after a slip")
            _ended(ctx, rid, had)
        red = getattr(ctx, "_missed", None) is not None
        if red:
            rid = _open_record(ctx, fps=30)
            try:
                _broken(ctx, _larger, slipped)
            finally:
                _cancel_record(ctx, rid)
            ctx._slip = 3
            rid = _open_record(ctx, fps=30)
            try:
                _without(ctx, gone, "the slip")
            finally:
                _cancel_record(ctx, rid)
        rid = _open_record(ctx, fps=30)
        try:
            slipped()
            if red:
                with _stand_in(ctx, "putgd unseen picker"):
                    _without(ctx, gone, "the end of a picker that can't be seen")
            gone()
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


SELECTOR = """import json, os, pathlib, sys
root = pathlib.Path(os.environ['XDG_STATE_HOME'])
assert root.is_absolute() and root.resolve() != (pathlib.Path.home() / '.local/state').resolve()
said = [json.loads(line) for file in sorted((root / 'putgd' / 'logs').glob('putgd-*.jsonl')) for line in file.read_text(errors='replace').splitlines()
        if 'Recording selector open' in line and sys.argv[1] in line and line.endswith('}')]
print(json.dumps([row.get('selector') or row.get('fields', {}).get('selector') for row in said]))
"""


@recipe("recsel.backends", needs=NEEDS, timeout=240, red=_in_turn)
def recording_picker(ctx):
    """Which program draws the picker for a recorded area: GNOME Shell on GNOME, put.gd itself on X11, KDE, Budgie and Hyprland. The area of a drag is then the one to be recorded."""
    wayland = ctx.profile.get("session") == "wayland"
    # Budgie and Hyprland have no Shell of GNOME's that could draw it (RecordingService::beginPrepare), and put.gd has a layer of its own there.
    if wayland and not any(name in ctx.desktop for name in ("gnome", "kde", "budgie", "hyprland")):
        ctx.blocked("which picker belongs to this desktop is not written down in this check")
    kind, program, words = (("shell", "gnome-shell", "the picker over the screen is GNOME Shell's") if wayland and "gnome" in ctx.desktop else
                            ("helper", "putgd-record", "the picker over the screen is put.gd's own"))
    opened = []

    def belongs():
        try:
            box = ctx.geometry("recsel")
        except (RecipeBlocked, RecipeFailed):       # no picker: a check that says no, and not one that can't look
            box = {"pid": 0}
        pid = int(box["pid"])
        # The Shell itself tells of a picker that it draws, with the program that asked for it as the pid.
        owner = "gnome-shell" if box.get("gnome_selector") else ctx.shell("tr '\\0' '\\n' < /proc/%d/cmdline | head -n 1" % pid)["stdout"].strip().rsplit("/", 1)[-1] if pid else "nobody"
        ctx.note("the picker belongs to " + owner)
        ctx.expect(owner == program, words + ("" if owner == program else "; it is of " + owner))
    with _local(ctx):
        x, y, w, h = map(int, _half(_screen(ctx)))
        try:
            _each(ctx, lambda: opened.append(_open_record(ctx)), lambda: _proof(ctx, "recsel.backends", words, belongs))
            said = ctx.shell("python3 -c " + shlex.quote(SELECTOR) + " " + shlex.quote(opened[0]))
            ctx.expect(said["returncode"] == 0 and json.loads(said["stdout"]) == [kind], "put.gd's log names the same picker: " + said["stdout"].strip())
            ctx.drag((x, y), (x + w, y + h))
            ctx.expect(_state(ctx, opened[0], "ready")["target"]["rect"] == [x, y, w, h], "the area of the drag is the one to be recorded")
            _frame(ctx, "chosen")
        finally:
            if opened:
                _cancel_record(ctx, opened[0])
    _tell(ctx)


def _selector_cancelled(ctx, name, act):
    """ACT closes the picker: the window underneath takes a click again, and no recording is left behind."""
    with _no_window_left(ctx, name), _local(ctx), _under(ctx) as takes:
        had = _kept(ctx)

        def gone():             # an open picker takes this click itself, and closes on it
            _proof(ctx, name, "the window underneath takes a click again", lambda: takes(_middle(ctx)))

        def ended():
            _proof(ctx, name, "the recording is cancelled and nothing of it is kept", lambda: _ended(ctx, rid, had))
        ctx.break_here()
        if getattr(ctx, "_missed", None) is not None:
            rid = _open_record(ctx)
            try:
                _frame(ctx, "the picker is open and nothing has closed it")
                _without(ctx, gone)
            finally:
                _cancel_record(ctx, rid)
            rid = _open_record(ctx)
            try:
                x, y, w, h = map(int, _half(_screen(ctx)))
                ctx.drag((x, y), (x + w, y + h))                # the picker goes, the recording stays
                _without(ctx, ended, "the cancel")
            finally:
                _cancel_record(ctx, rid)
        rid = _open_record(ctx)
        try:
            _frame(ctx, "before", reference="47-record-entire-display")
            pressed = takes.count()
            act()
            ctx.shell("sleep 1")
            _frame(ctx, "cancelled")
            through = lambda: _proof(ctx, name, "what closes the picker does not reach the window underneath",
                                     lambda: ctx.expect(takes.count() == pressed, "no click and no key has reached it"))
            through()
            # A red run lets one click reach it, as a picker that closes too early would.
            _broken(ctx, lambda ctx: ctx.click_drawn(*_middle(ctx), 0, lambda _picture: True), through)
            gone()
            ended()
            _frame(ctx, "after")
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


@recipe("recsel.key-esc", needs=NEEDS, timeout=300, red=_in_turn)
def recording_escape(ctx):
    _selector_cancelled(ctx, "recsel.key-esc", lambda: ctx.keys("Esc"))


@recipe("recsel.right-click", needs=NEEDS, timeout=300, red=_in_turn)
def recording_right_click(ctx):
    x, y, w, h = _screen(ctx)
    _selector_cancelled(ctx, "recsel.right-click", lambda: ctx.click_at(int(x + w / 2), int(y + h / 2), button="right"))


@recipe("recsel.key-arrows", needs=NEEDS, timeout=420, red=_in_turn)
def recording_keyboard(ctx):
    """The arrow keys move the area, with Shift they change its size, with Ctrl in steps of 10; Enter takes it where they left it."""
    name = "recsel.key-arrows"
    with _local(ctx):
        rid = _open_record(ctx)
        try:
            _frame(ctx, "before", reference="47-record-entire-display")
            rect = _half(_screen(ctx))
            _each(ctx, lambda: ctx.keys("Right"), lambda: _expect_rect(ctx, rect, True))
            # Every arrow, and then away from the start, so that the pictures show it. By even numbers: a video has no odd size.
            for prefix, index, step, more, words in (
                    ("", 0, 1, 2, "the arrow keys move the area by 1 pixel"), ("Ctrl+", 0, 10, 4, "with Ctrl they move it by 10 pixels"),
                    ("Shift+", 2, 1, 2, "with Shift they change its size by 1 pixel"), ("Ctrl+Shift+", 2, 10, 4, "with Ctrl and Shift by 10 pixels")):
                arrows = [("Right", index, step), ("Down", index + 1, step), ("Left", index, -step), ("Up", index + 1, -step)]
                end = [r + more * step * (axis in (index, index + 1)) for axis, r in enumerate(rect)]
                there = lambda: _proof(ctx, name, words, lambda: _expect_rect(ctx, end, True))
                _without(ctx, there, "the keys")
                for key, axis, by in arrows + arrows[:2] * more:
                    ctx.keys(prefix + key)
                    rect[axis] += by
                    _expect_rect(ctx, rect, True)
                there()
                if prefix == "Ctrl+":
                    # GNOME's picker ends after two minutes, less than all these keys take on a busy guest (Ubuntu, 2026-12-23).
                    _cancel_record(ctx, rid)
                    rid = _open_record(ctx)
                    rect = _half(_screen(ctx))
                    ctx.keys("Right")       # as above, the first key draws the area
                    _expect_rect(ctx, rect, True)
            _frame(ctx, "after", reference=RECSEL)

            def taken():
                now = _inspect(ctx, rid)
                ctx.expect(not now.get("selecting") and (now.get("target") or {}).get("rect") == rect, "the recording has that area")
            chosen = lambda: _proof(ctx, name, "Enter takes the area where the keys left it", taken)
            _without(ctx, chosen, "Enter")
            ctx.keys("Return")
            _answered(ctx, rid)
            _state(ctx, rid, "ready")
            chosen()
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


FORMAT_LABELS = {
    ("mp4", "h264"): "Compatible video — MP4 (H.264) · Recommended",
    ("mp4", "h265"): "Smaller video — MP4 (H.265)",
    ("webm", "vp9"): "Browser video — WebM (VP9)",
    ("gif", ""): "Animated GIF",
    ("webp", ""): "Animated WebP — silent",
}


def click_format_box(ctx, pid, click):
    """CLICK is given the format box. Mint's Qt 6.4 gives it no id and names it by its choice, a name its list has too."""
    boxes = ctx.accessible({"owned": True, "pid": pid, "role": "combo box", "visible": True, "showing": True})
    if len(boxes) != 1 or boxes[0]["accessibleId"]:
        return click("format")
    known = ctx.profile.get("live_controls", {})
    ctx.profile["live_controls"] = {**known, "format": {"name": boxes[0]["name"], "role": "combo box"}}
    try:
        return click("format")
    finally:
        ctx.profile["live_controls"] = known


def pick_from_list(ctx, pid, wanted, on_bar=False):
    """Choose an item of the open drop-down list with the arrow keys and Enter.

    The list has the keyboard once it is open. Where the compositor put it is not known on every desktop.
    """
    query = {"owned": True, "pid": pid, "role": "list item", "visible": True, "showing": True}
    def listed():
        # Mint's Qt 6.4 gives no ids at all; there every shown list item counts.
        items = [n for n in ctx.accessible(query) if "ComboBox" in (n["accessibleId"] or "ComboBox")]
        items.sort(key=lambda n: (n["rect"] or n["unclipped_rect"])[1])     # as drawn, top to bottom
        return items if any(n["name"].startswith(wanted) for n in items) else None
    def marked():
        """(row of the marked item, row of the wanted one)"""
        items = ctx.wait(listed, "the open list offers " + wanted)
        now = next((i for i, n in enumerate(items) if n["states"]["selected"]), None)
        ctx.expect(now is not None, "the open list marks the current choice")
        return now, next(i for i, n in enumerate(items) if n["name"].startswith(wanted))

    def press(key):
        if on_bar and ctx.profile.get("session") == "x11":
            # The bar's list takes the keyboard for itself there; the focus stays with the window behind, which ctx.keys would refuse.
            with input_release(ctx.review, label="a key chord"):
                ctx.target.key(qcodes(key))
        else:
            ctx.keys(key)
    # One key at a time, and a look after each: right after it opened, Mint's list once told of the choice before, and the count was one too many.
    presses, first = 0, None
    while True:
        now, at = marked()
        first = abs(at - now) if first is None else first
        if now == at:
            time.sleep(.5)
            now, at = marked()
            if now == at:
                break
        ctx.expect(presses < 12, "the arrow keys reach " + wanted + " in the open list")
        press("Down" if at > now else "Up")
        presses += 1
        time.sleep(.3)
    if presses != first:
        ctx.note("the open list first said %d presses to %s, and it took %d" % (first, wanted, presses))
    press("Return")


def _format(ctx, fmt, codec):
    pid = ctx.geometry("bar")["pid"]
    click_format_box(ctx, pid, lambda box: _bar_click(ctx, box, window="bar-ready"))
    pick_from_list(ctx, pid, FORMAT_LABELS[(fmt, codec)], on_bar=True)


def _unheard(ctx):
    """Red: system audio is switched off behind the bar."""
    _call(ctx, "recording.audio", {"id": _call(ctx, "recording.capabilities")["active"], "system": False})


def _hush(ctx, quiet):
    """The test plays silence instead of its tone, for just as long; or the tone again."""
    tone = shlex.quote(ctx.fixture("private-sound").tone)
    done = ctx.shell(f"cp {tone} {tone}.heard && head -c $(stat -c %s {tone}) /dev/zero > {tone}" if quiet else f"mv {tone}.heard {tone}")
    if done["returncode"]:
        ctx.blocked("the test tone could not be changed")


@recipe("bar.system-audio", needs=RECORDS + ("private-sound",), timeout=600, red=_in_turn)
def bar_sound(ctx):
    """The box puts the sound in the clip; the silent formats lock it, and the choice is back with the next video format."""
    shows = lambda words, test: _proof(ctx, "bar.system-audio", words, test)
    with _local(ctx):
        rid = _ready(ctx)
        try:
            _frame(ctx, "before", window="bar", reference=BAR)
            if not _call(ctx, "recording.capabilities").get("audio", {}).get("system"):
                ctx.blocked("System audio unavailable on this desktop")
            sound = lambda: _inspect(ctx, rid)["config"]["audio"]["system"]
            boxes = lambda: [n["states"] for n in ctx.accessible({"pid": ctx.geometry("bar")["pid"], "visible": True, "showing": True, "role": "check box"})
                             if n["name"].startswith("System audio")]

            def ticked(on, what):
                """put.gd has the sound ON, and so has the box that a person sees and can click."""
                ctx.wait(lambda: sound() == on and len(b := boxes()) == 1 and b[0]["enabled"] and bool(b[0]["checked"]) == on, what)
            click = lambda: _bar_click(ctx, "text:System audio", window="bar-ready")
            _each(ctx, click, lambda: shows("a click on the box turns system audio on", lambda: ticked(True, "system audio enabled")))

            def locked(fmt, said):
                ctx.wait(lambda: len(b := boxes()) == 1 and not b[0]["enabled"], "the box is locked for " + fmt)
                ctx.expect(not sound() and _visible(ctx, said), "the bar says " + said)
            for fmt, said in (("gif", "GIF has no audio"), ("webp", "WebP has no audio")):
                _each(ctx, lambda: _format(ctx, fmt, ""), lambda: shows("the box is locked for " + fmt, lambda: locked(fmt, said)))
            _each(ctx, lambda: _format(ctx, "mp4", "h264"),
                  lambda: shows("the next video format brings the choice back", lambda: ticked(True, "video restores audio intent")))
            _frame(ctx, "after", window="bar", reference="33b-record-restored-audio")

            def heard():
                pauses = take(ctx, rid, dict(ctx.fixture("private-sound")))["pauses"]
                _broken(ctx, lambda _ctx: None, lambda: shows("the recording has the sound that was played", lambda: _recorded(ctx, rid, pauses, sound=True)))
            if getattr(ctx, "_missed", None) is not None:      # a sound track with nothing in it, then a second recording without one
                _hush(ctx, True)
                heard()
                _hush(ctx, False)
                _cancel_record(ctx, rid)
                _older(ctx)             # one that is right, for the marker's failure
                rid = _ready(ctx)
                _bar_click(ctx, "text:System audio", window="bar-ready")
                ctx.wait(sound, "system audio enabled")
                _unheard(ctx)
            heard()
            # The other way: the box is ticked, one more click clears it, and the next clip is silent.
            _cancel_record(ctx, rid)
            rid = _ready(ctx)
            if not sound():
                click()
            ticked(True, "system audio enabled again")
            _each(ctx, click, lambda: shows("another click on the box turns system audio off", lambda: ticked(False, "system audio disabled")))
            if getattr(ctx, "_missed", None) is not None:
                _call(ctx, "recording.audio", {"id": rid, "system": True})      # behind the bar, as if the click had only changed the box
            pauses = take(ctx, rid)["pauses"]
            _broken(ctx, lambda _ctx: None, lambda: shows("with the box off the recording has no sound track", lambda: _recorded(ctx, rid, pauses)))
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


def _other_format(ctx):
    """Red: the choice made on the bar is forgotten."""
    rid = _call(ctx, "recording.capabilities")["active"]
    _call(ctx, "recording.review", {"id": rid, "action": "format", "format": "mp4", "codec": "h264"})
    ctx.wait(lambda: _inspect(ctx, rid)["config"]["format"] == "mp4", "the format is set back")


@recipe("bar.format", needs=RECORDS, timeout=900, red=_in_turn)
def bar_format(ctx):
    """Each format this desktop offers, chosen on the bar and recorded, is what the review window saves."""
    from tools.lab.surface_driver.recipes import recording   # which imports this module's neighbours
    with _local(ctx):
        offered = _call(ctx, "recording.capabilities")
        for fmt, codec in FORMAT_LABELS:
            if fmt not in offered["formats"] or (codec and codec not in offered.get("codecs", {}).get(fmt, [])):
                # Fedora's own packages leave H.265 out. The plain formats are there on every desktop.
                ctx.expect(codec == "h265", "this desktop offers " + FORMAT_LABELS[(fmt, codec)])
                continue
            rid = _ready(ctx)
            try:
                if (fmt, codec) == ("mp4", "h264"):
                    _format(ctx, "webm", "vp9")     # so that choosing the first one is a change as well
                taken = ("the bar takes " + fmt + " " + codec).strip()
                _each(ctx, lambda: _format(ctx, fmt, codec), lambda: _proof(ctx, "bar.format", taken, lambda: ctx.wait(
                    lambda: (c := _inspect(ctx, rid)["config"])["format"] == fmt and c["codec"] == codec, taken)))
                _start(ctx, rid)
                _stop(ctx, rid)

                def saved(name):
                    # put.gd refuses an ending that is not its format's, which a red run has changed.
                    path = _env(ctx)["output_dir"] + "/" + name + "-" + (codec or fmt) + "." + _inspect(ctx, rid)["config"]["format"]
                    _call(ctx, "recording.saveCopy", {"id": rid, "path": path})
                    ended = ctx.wait(lambda: e if (e := _inspect(ctx, rid).get("lastExport")) and e.get("path") == path and e["status"] != "exporting" else None, "the export ends", timeout=120)
                    ctx.expect(ended["status"] == "saved", "the clip is saved as " + fmt)
                    return path

                def judged(path):
                    recording.judge(ctx, path, keep_source(ctx, rid), trim=[0, None], cuts=[], masks=[], fmt=fmt, codec=codec)

                def right(path):
                    _proof(ctx, "bar.format", "the saved " + fmt + " has every picture of the recording", lambda: judged(path))
                if fmt in ("gif", "webp"):
                    path = saved("bar")
                    _broken(ctx, lambda ctx: grade(ctx, "take-one-out", path), lambda: right(path))
                if fmt == "mp4":
                    judged(saved("bar"))
                elif fmt == "webm" or getattr(ctx, "_missed", None) is not None:
                    if getattr(ctx, "_missed", None) is not None:
                        _other_format(ctx)
                    other = saved("other")
                    _broken(ctx, lambda _ctx: None, lambda: right(other))
            finally:
                _cancel_record(ctx, rid)
    _tell(ctx)


# It asks the recorder's own program alone, over plain D-Bus: a look at every program can end Cinnamon (#2999).
STATE_WATCH = r"""
import json, os, time
import dbus
ROOT, KIND = '/org/a11y/atspi/accessible/root', 'org.a11y.atspi.Accessible'
bus = dbus.bus.BusConnection(dbus.Interface(dbus.SessionBus().get_object('org.a11y.Bus', '/org/a11y/bus'), 'org.a11y.Bus').GetAddress())
daemon = dbus.Interface(bus.get_object('org.freedesktop.DBus', '/org/freedesktop/DBus'), 'org.freedesktop.DBus')
at = lambda owner, path: bus.get_object(owner, path, introspect=False)
name = lambda node: str(node.Get(KIND, 'Name', dbus_interface='org.freedesktop.DBus.Properties', timeout=2))
def pid(owner):
    try: return int(daemon.GetConnectionUnixProcessID(owner))
    except dbus.DBusException: return 0
def find(node, depth=0):
    if depth > 12: return None
    try:
        if node.GetRole(dbus_interface=KIND, timeout=2) == 29 and name(node) == START: return node      # ATSPI_ROLE_LABEL
        children = node.GetChildren(dbus_interface=KIND, timeout=2)
    except dbus.DBusException: return None      # gone meanwhile
    for owner, path in children:
        found = None if path.endswith('/null') else find(at(owner, path), depth + 1)
        if found: return found
label = None
for owner, path in at('org.a11y.atspi.Registry', ROOT).GetChildren(dbus_interface=KIND, timeout=5):
    if label is None and pid(owner) == PID: label = find(at(owner, path))
seen, until = [], time.monotonic() + 20
print('watching' if label else 'no label', flush=True)
while label and time.monotonic() < until:
    try: said = name(label)
    except dbus.DBusException: break
    if not seen or seen[-1] != said: seen.append(said)
    if len(seen) > 1 and not said.strip(): break
    time.sleep(.005)
with open(ANSWER + '.part', 'w') as f: json.dump(seen, f)
os.replace(ANSWER + '.part', ANSWER)
"""


@recipe("bar.state-text", needs=RECORDS, timeout=300, red=_in_turn)
def bar_states(ctx):
    """The bar names its state in words and by its dot, and shows the time and what is recorded, from Ready to Stopping."""
    with _local(ctx):
        rid = _ready(ctx)
        pid = ctx.geometry("bar")["pid"]
        labels = lambda: [n["name"] for n in ctx.accessible({"owned": True, "pid": pid, "role": "label", "visible": True, "showing": True})]

        def dot(label, window):
            """The colour at the middle of the dot, left of the words."""
            frame = _frame(ctx, label, window=window)
            from PIL import Image
            with Image.open(ctx.out / frame.path) as picture:
                picture = picture.convert("RGB")
                row = [picture.getpixel((x, picture.height // 2)) for x in range(2, 40)]
            back = picture.getpixel((1, picture.height // 2))
            other = [c for c in row if sum(abs(a - b) for a, b in zip(c, back)) > 90]
            ctx.expect(other, "the dot is drawn")
            return other[len(other) // 2]

        def says(words):
            ctx.wait(lambda: words in labels(), "the bar says " + words)
            ctx.expect(any("640" in name and "320" in name for name in labels()), "and what is recorded")
        red = lambda c: c[0] > c[1] + 60 and c[0] > c[2] + 60
        clock = lambda: next((n for n in labels() if re.fullmatch(r"\d+:\d\d\.\d{3}", n)), None)
        try:
            ctx.break_here()
            says("Ready to record")
            ctx.expect(not red(dot("ready", "bar")), "the dot is not lit yet")
            _without(ctx, lambda: ctx.expect(red(dot("not-started", "bar")), "the dot is red"))
            _each(ctx, lambda: _bar_click(ctx, "record", window="bar-ready"), lambda: says("Recording"))
            _without(ctx, lambda: says("Ready to record"), "the state Ready")
            ctx.expect(red(dot("recording", "bar")), "the dot is red")
            first = clock()
            ctx.shell("sleep 1")
            ctx.expect(first and clock() != first, "the time runs: %s, then %s" % (first, clock()))
            _without(ctx, lambda: ctx.expect(not red(dot("not-paused", "bar")), "the dot is dark again"))
            _each(ctx, lambda: _bar_click(ctx, "text:Pause", window="bar-recording"), lambda: says("Paused"))
            ctx.expect(not red(dot("paused", "bar")), "the dot is dark again")
            first = clock()
            ctx.shell("sleep 1")
            ctx.expect(first and clock() == first, "the time stands still at " + str(first))
            answer = ctx._fixture_manager.scope.root + "/states.json"
            program = STATE_WATCH.replace("START", repr("Paused")).replace("PID", str(pid)).replace("ANSWER", repr(answer))
            ctx.shell("nohup python3 -c " + shlex.quote(program) + " </dev/null >" + shlex.quote(answer + ".log") + " 2>&1 &")
            ctx.wait(lambda: ctx.shell("cat " + shlex.quote(answer + ".log"))["stdout"].startswith("watching"), "the label is being watched")
            _each(ctx, lambda: _bar_click(ctx, "stop", window="bar-paused"), lambda: ctx.wait(lambda: "Paused" not in labels(), "Stop ends the pause"))
            _state(ctx, rid, "reviewing")
            seen = json.loads(ctx.wait(lambda: ctx.shell("cat " + shlex.quote(answer) + " 2>/dev/null")["stdout"], "the watcher answers", timeout=25))
            ctx.note("the words after Stop: " + json.dumps(seen))
            ctx.expect("Stopping…" in seen, "the bar says Stopping…")
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


@recipe("recsel.bounds", needs=RECORDS, timeout=300, red=_in_turn)
def recording_bounds(ctx):
    """While recording, a bright ring runs around the area and the rest of the screen is dimmed; neither is in the clip."""
    with _local(ctx):
        sx, sy, sw, sh = _screen(ctx)
        x, y, w, h = _env(ctx)["rect"]

        def around(label):
            """Colours just outside the middle of each side, and those further out."""
            from PIL import Image
            with Image.open(ctx.out / _frame(ctx, label).path) as picture:
                picture, scale = picture.convert("RGB"), picture.width / sw
                at = lambda px, py: picture.getpixel((min(picture.width - 1, round((px - sx) * scale)), min(picture.height - 1, round((py - sy) * scale))))
                near = [[at(x - d, y + h / 2) for d in (1, 2, 3)], [at(x + w + d, y + h / 2) for d in (0, 1, 2)],
                        [at(x + w / 2, y - d) for d in (1, 2, 3)], [at(x + w / 2, y + h + d) for d in (0, 1, 2)]]
                return near, [at(x - 60, y + h / 2), at(x + w + 60, y + h / 2), at(x + w / 2, y - 60)]

        def bright(near):
            ctx.note("just outside the area: %s" % near)
            ctx.expect(all(any(min(c) > 150 for c in side) for side in near), "a bright ring is on all four sides")

        def dimmed(far):
            ctx.note("further out: %s, before: %s" % (far, plain))
            ctx.expect(all(sum(c) < .8 * sum(p) for c, p in zip(far, plain)), "the rest of the screen is dimmed")
        bare, plain = around("without")
        ctx.expect(all(sum(c) > 300 for c in plain), "the screen around the pattern is bright")
        rid = _ready(ctx)
        try:
            _start(ctx, rid)
            near, far = around("recording")
            ctx.break_here()
            for words, holds, now, before in (("a bright ring is on all four sides", bright, near, bare),
                                              ("the rest of the screen is dimmed", dimmed, far, plain)):
                shows = lambda colours: _proof(ctx, "recsel.bounds", words, lambda: holds(colours))
                if _turning(ctx):       # put.gd can't be told to leave these out, so each is looked for in the picture from before
                    _broken(ctx, lambda _ctx: ctx.note("looked for in the picture taken before the recording"), lambda: shows(before))
                shows(now)
            _stop(ctx, rid, timed=False)        # the pictures of the ring were taken while it ran, and they hold it up
        finally:
            _cancel_record(ctx, rid)
        ctx.wait(lambda: around("afterwards")[1] == plain, "the screen is bright again", interval=1)
    _tell(ctx)


def _older(ctx, judged=lambda rid: None):
    """A good recording of the same pattern, made before the one a check is about. JUDGED looks at it while put.gd still has it."""
    rid = _ready(ctx)
    try:
        _start(ctx, rid)
        ctx.shell("sleep 3")
        _stop(ctx, rid)
        judged(rid)
        return keep_source(ctx, rid)
    finally:
        _cancel_record(ctx, rid)


def _settled(ctx, rid):
    """The length of the paused recording RID. The last frames before the pause are still in the encoder when it begins, and put.gd
    tells the length once a second."""
    from tools.lab.surface_driver.recipes import in_turn
    at_first = _inspect(ctx, rid)["durationUs"]
    ctx.shell("sleep 1.5")
    length = _inspect(ctx, rid)["durationUs"]
    in_turn.found(ctx, **{"length when the pause began, in us": at_first, "length once it stands, in us": length})
    return length


def _whole_recording(ctx, about):
    """Start, Pause, Resume and Stop on the bar, and the clip lacks the paused time and nothing else. ABOUT is the press a red run breaks."""
    at = {}

    def shows(words, test, of=(about,)):
        """TEST is a proof in the checks OF, and a plain test in the others."""
        return _proof(ctx, "bar." + about, words, test) if about in of else test()

    def step(act, state, words):
        def seen():
            said = _state(ctx, rid, state)
            at[state] = time.monotonic()        # before the picture of it, which takes a while
            if state == "paused":
                _stands(ctx)
            return said
        if about == "pause":
            return _each(ctx, act, lambda: shows(words, seen))
        act()
        seen()

    def clip(file=None):
        shows(lacks, lambda: _recorded(ctx, rid, away, file=file))

    def not_paused(older):
        """The click on Pause never came: the clip is right but for that."""
        _without(ctx, lambda: shows(lacks, lambda: _recorded(ctx, older, [[0, 5000, 500, 3000]])), "a pause")
    lacks = "the recording lacks the paused time and nothing else"
    with _local(ctx):
        ctx.break_here()
        # Also for the marker's own failure. In bar.pause the clip itself is spoiled during the pause.
        older = _older(ctx, *[not_paused] * (about != "pause")) if getattr(ctx, "_missed", None) is not None else None
        takes = _pattern_takes(ctx) if about == "stop" else None
        had_files = _kept(ctx)
        rid = _ready(ctx)
        try:
            _frame(ctx, "before", window="bar", reference=BAR)
            if takes:
                there = _bar_edge(ctx)
                through = lambda: shows("the window underneath takes a click where the bar was", lambda: takes(there))
                _without(ctx, through, "the end of the bar")
            started = lambda: shows("a click on Start begins the recording", lambda: _state(ctx, rid, "recording"), ("record",))
            if about == "record":
                _without(ctx, started, "the click on Start")
            asked = _start(ctx, rid)
            began = time.monotonic()
            if not (about == "pause" and _turning(ctx)):       # there the clip is spoiled on purpose, and its smoothness says nothing
                _runs(ctx)
            started()
            pause = time.monotonic()
            step(lambda: _bar_click(ctx, "text:Pause", window="bar-recording"), "paused", "a click on Pause pauses the recording")
            paused = at["paused"]
            _frame(ctx, "paused", window="bar", reference="35-record-paused-bar")
            had = _settled(ctx, rid)

            def still():
                ctx.shell("sleep 2")
                now = _inspect(ctx, rid)["durationUs"]
                ctx.expect(now == had, "nothing is recorded while paused: %d us, then %d us" % (had, now))
            _broken(ctx, lambda ctx: _goes_on(ctx, rid), lambda: shows("nothing is recorded while it is paused", still)) if about == "pause" else still()
            no_bar = lambda beside=None: shows("the bar is gone", lambda: _no_bar(ctx, beside), ("stop",))
            stopped = lambda: shows("a click on Stop ends the recording", lambda: _state(ctx, rid, "reviewing"), ("stop",))
            _bar_stands(ctx, no_bar)        # in the pause, where a picture can be taken
            if about == "stop":
                _without(ctx, stopped, "the click on Stop")
            resume = time.monotonic()
            step(lambda: (_runs(ctx), _bar_click(ctx, "text:Resume", window="bar-paused")), "recording", "a click on Resume goes on with the recording")
            resumed = at["recording"]
            # put.gd paused and resumed somewhere inside the clicks that asked for it.
            away = [[(pause - began) * 1000, (paused - asked) * 1000, (resume - paused) * 1000, (resumed - pause) * 1000]]
            if about == "pause":
                _stopped(ctx, rid)
                _broken(ctx, lambda ctx: None, clip)    # a red run spoiled it during the pause
            else:
                _stopped(ctx, rid)
                stopped()
                clip()
                _without(ctx, lambda: clip(older), "this recording: it was handed an older one")
            if getattr(ctx, "_missed", None) is not None:
                with _stand_in(ctx, BAR_TITLE, "Stopping…"):
                    ctx.wait(lambda: _bar_listed(ctx), "a bar that hangs is listed")
                    _without(ctx, no_bar, "the end of a bar that hangs")
            no_bar("Review recording*")    # nothing has been closed yet that could take the bar along
            _frame(ctx, "after", window="review", reference="30-review")
            if takes:
                _call(ctx, "recording.cancel", {"id": rid})     # the review window lies where the bar was
                _ended(ctx, rid, had_files)
                _bar_gone(ctx, through)
        finally:
            _cancel_record(ctx, rid)


@recipe("bar.record", needs=RECORDS, timeout=360, red=_in_turn)
def bar_record(ctx):
    _whole_recording(ctx, "record")
    _tell(ctx)


@recipe("bar.pause", needs=RECORDS, timeout=360, red=_in_turn)
def bar_pause(ctx):
    _whole_recording(ctx, "pause")
    _tell(ctx)


@recipe("bar.stop", needs=RECORDS, timeout=420, red=_in_turn)
def bar_stop(ctx):
    with _no_window_left(ctx, "bar.stop"):
        _whole_recording(ctx, "stop")
    _tell(ctx)


@recipe("bar.cancel", needs=RECORDS, timeout=300, red=_in_turn)
def bar_cancel(ctx):
    """Cancel ends a recording that has not begun; once it runs, the same button asks first."""
    shows = lambda words, test: _proof(ctx, "bar.cancel", words, test)
    with _no_window_left(ctx, "bar.cancel"), _local(ctx):
        rid = _ready(ctx)
        try:
            _start(ctx, rid)
            _each(ctx, lambda: _bar_click(ctx, "cancel", window="bar-recording"), lambda: shows(
                "the same button asks first once it records", lambda: ctx.wait(lambda: _visible(ctx, "Discard this recording?"), "Discard… asks first")))
            _frame(ctx, "asks", window="bar", reference="36-record-discard-confirm")
        finally:
            _cancel_record(ctx, rid)
        with _under(ctx) as takes:
            had = _kept(ctx)
            rid = _ready(ctx, covered=True)
            try:
                _frame(ctx, "before")
                there = _bar_edge(ctx)
                through, ended = _after_cancel(ctx, "bar.cancel", rid, had, takes, there)
                _still_there(ctx, through, ended)
                _each(ctx, lambda: _bar_click(ctx, "cancel", window="bar-ready"), lambda: _bar_gone(ctx, through))
                ended()
                _frame(ctx, "after")
            finally:
                _cancel_record(ctx, rid)
    _tell(ctx)


def _bar_edge(ctx):
    """The left edge of the bar, beside its dot, where a click presses nothing."""
    box = ctx.geometry("bar")
    return _bar_point(box, (box["x"] + 5, box["y"] + box["height"] / 2))


def _bar_gone(ctx, through):
    ctx.shell("sleep 1")
    ctx.expect(not _visible(ctx, "Cancel"), "the bar is gone")
    through()


def _after_cancel(ctx, name, rid, had, takes, there):
    """Two proofs of a cancel: a click where the bar was goes through, and nothing is left of the recording."""
    return (lambda: _proof(ctx, name, "the window underneath takes a click where the bar was", lambda: takes(there)),
            lambda: _proof(ctx, name, "the recording is cancelled and nothing of it is kept", lambda: _ended(ctx, rid, had)))


BAR_TITLE = "put.gd recording controls"


def _in_tree(ctx, title):
    """A window put.gd shows, by the tree for screen readers. Its place doesn't matter: the probe can't always tell it on Wayland."""
    return bool(ctx.accessible({"name": title, "owned": True, "showing": True}))


def _bar_listed(ctx):
    """The bar as a window, whatever it says: "Stopping…" has none of the buttons. Only the tree for screen readers names it on
    every desktop: KDE and Hyprland list it without its title, and Budgie doesn't list it."""
    return _in_tree(ctx, BAR_TITLE) or any(BAR_TITLE in w for w in leftovers.windows(ctx) or [])


def _bar_stands(ctx, no_bar):
    """Asked before the bar goes, or a desktop that never lists it would always say that it is gone."""
    ctx.expect(_bar_listed(ctx), "the bar is listed while it stands")
    _without(ctx, no_bar, "the end of the bar")


def _no_bar(ctx, beside=None):
    """BESIDE is a window that has to be in the tree at that moment: an empty tree doesn't say that the bar is gone."""
    ctx.wait(lambda: not _bar_listed(ctx) and (beside is None or _in_tree(ctx, beside)), "the bar is gone", timeout=5)


def _still_there(ctx, through, ended):
    """A red run asks while the bar still stands: it takes the click there itself, and nothing is cancelled."""
    ctx.break_here()
    _without(ctx, through)
    _without(ctx, ended)


@recipe("bar.discard-question", needs=RECORDS, timeout=420, red=_in_turn)
def bar_discard(ctx):
    """Keep recording and Keep paused leave the recording as it was; Discard recording takes its file off the disk, paused or running."""
    shows = lambda words, test: _proof(ctx, "bar.discard-question", words, test)
    through = lambda: shows("the window underneath takes a click where the bar was", lambda: takes(there))
    no_bar = lambda: shows("the bar is gone", lambda: _no_bar(ctx))
    with _no_window_left(ctx, "bar.discard-question"), _local(ctx):
        before, takes = _kept(ctx), _pattern_takes(ctx)
        rid = _ready(ctx)

        def discard(phase):
            ctx.expect(on_disk(ctx, rid), "the recording is on the disk")
            _bar_click(ctx, "cancel", window="bar-" + phase)
            # A red run asks both while the bar still stands: it is not gone, and its end holds back a click.
            _bar_stands(ctx, no_bar)
            _without(ctx, through)
            off = "the recording discarded while " + phase + " is gone from the disk"
            _each(ctx, lambda: _bar_click(ctx, "discardRecording", window="bar-question-" + phase),
                  lambda: shows(off, lambda: ctx.wait(lambda: not on_disk(ctx, rid), off)))
            _ended(ctx, rid, before)
            no_bar()
            _bar_gone(ctx, through)
            _frame(ctx, "after-" + phase)
        try:
            there = _bar_edge(ctx)
            _start(ctx, rid)
            for phase, keep in (("recording", "Keep recording"), ("paused", "Keep paused")):
                if phase == "paused":
                    _bar_click(ctx, "text:Pause", window="bar-recording")
                    _state(ctx, rid, "paused")
                _bar_click(ctx, "cancel", window="bar-" + phase)
                _frame(ctx, "question-" + phase, window="bar", reference="36-record-discard-confirm" if phase == "recording" else "42-record-paused-discard-confirm")
                ctx.expect(_visible(ctx, "Discard this recording?") and _visible(ctx, keep), "the bar asks, and offers " + keep)
                had, held = _settled(ctx, rid) if phase == "paused" else _inspect(ctx, rid)["durationUs"], _written(ctx, rid)
                _each(ctx, lambda: _bar_click(ctx, "keepRecording", window="bar-question-" + phase),
                      lambda: shows(keep + " closes the question", lambda: ctx.wait(lambda: not _visible(ctx, "Discard this recording?"), keep + " closes the question")))

                def still():
                    ctx.shell("sleep 1")
                    now = _inspect(ctx, rid)
                    ctx.expect(now["state"] == phase and (now["durationUs"] > had if phase == "recording" else now["durationUs"] == had),
                               "the recording is still " + phase)
                # A red run changes the recording first, as if the answer had done it, and changes it back afterwards.
                press, undo = ("Pause", "Resume") if phase == "recording" else ("Resume", "Pause")
                other = "paused" if phase == "recording" else "recording"
                _broken(ctx, lambda ctx: (_bar_click(ctx, "text:" + press, window="bar-" + phase), _state(ctx, rid, other)),
                        lambda: shows("after " + keep + " the recording is still " + phase, still))
                if getattr(ctx, "_missed", None) is not None:
                    _bar_click(ctx, "text:" + undo, window="bar-" + other)
                    _state(ctx, rid, phase)
                _frame(ctx, "kept-" + phase, window="bar")
                if phase == "recording":
                    ctx.wait(lambda: _written(ctx, rid) > held, "the recording's file goes on growing", timeout=20)
                else:
                    ctx.expect(_visible(ctx, "Resume"), "the bar still offers Resume")
            discard("paused")
            rid = _ready(ctx)
            there = _bar_edge(ctx)
            _start(ctx, rid)
            ctx.shell("sleep 1")
            discard("recording")
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


def _written(ctx, rid):
    return int(ctx.shell("stat -c %s " + shlex.quote(actual_working(ctx._fixture_manager.scope, rid)))["stdout"])


@recipe("bar.key-esc", needs=RECORDS, timeout=300, red=_in_turn)
def bar_escape(ctx):
    def escape():
        if ctx.profile.get("session") == "x11":
            # The controls stand outside the window manager there and may not have the keyboard. A person presses the key all the same.
            with input_release(ctx.review, label="a key chord"):
                ctx.target.key(qcodes("Esc"))
            return
        with _bar_input(ctx):
            ctx.keys("Esc")
    shows = lambda words, test: _proof(ctx, "bar.key-esc", words, test)
    with _no_window_left(ctx, "bar.key-esc"), _local(ctx):
        with _under(ctx) as takes:
            had = _kept(ctx)
            rid = _ready(ctx, covered=True)
            try:
                _frame(ctx, "before-ready")
                _format(ctx, "mp4", "h264")
                there = _bar_edge(ctx)
                through, ended = _after_cancel(ctx, "bar.key-esc", rid, had, takes, there)
                _still_there(ctx, through, ended)
                _each(ctx, escape, lambda: _bar_gone(ctx, through))
                ended()
                _frame(ctx, "after-ready")
            finally:
                _cancel_record(ctx, rid)
        rid = _ready(ctx)
        try:
            _start(ctx, rid)
            escape()
            ctx.shell("sleep 1")
            asks = lambda: _visible(ctx, "Discard this recording?")
            # A red run looks once with the question open, as if Esc had asked it.
            _broken(ctx, lambda ctx: _bar_click(ctx, "cancel", window="bar-recording"),
                    lambda: shows("Esc while recording does nothing", lambda: ctx.expect(
                        _inspect(ctx, rid)["state"] == "recording" and _visible(ctx, "Pause") and not asks(), "it goes on and nothing is asked")))
            if asks():
                escape()
                ctx.wait(lambda: not asks(), "the question is closed again")
            for phase in ("recording", "paused"):
                if phase == "paused":
                    _bar_click(ctx, "text:Pause", window="bar-recording")
                    _state(ctx, rid, "paused")
                _bar_click(ctx, "cancel", window="bar-" + phase)
                _frame(ctx, "question-" + phase, window="bar", reference="36-record-discard-confirm" if phase == "recording" else "42-record-paused-discard-confirm")
                _each(ctx, escape, lambda: shows("Esc closes the question while " + phase, lambda: ctx.wait(
                    lambda: not _visible(ctx, "Discard this recording?"), "Esc answers Keep while " + phase)))
                ctx.shell("sleep 1")
                ctx.expect(_inspect(ctx, rid)["state"] == phase and not _visible(ctx, "Discard this recording?"), "the recording is still " + phase)
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


def _pushed_in(ctx, rid):
    """Red: something else puts the controls into the middle of the recorded area."""
    x, y, w, h = _inspect(ctx, rid)["target"]["rect"]
    bar = ctx.geometry("bar")
    moved = ctx.shell("xdotool windowmove -- %s %d %d" % (shlex.quote(str(bar["window_id"])), x + (w - bar["width"]) / 2, y + (h - bar["height"]) / 2))
    if moved["returncode"]:
        ctx.blocked("the red run could not move the controls into the recorded area")
    ctx.shell("sleep 1")


@recipe("bar.drag", needs=RECORDS, timeout=240, red=_in_turn)
def bar_drag(ctx):
    """A drag on their edge moves the controls with the pointer, and never into the area that is recorded. monitors.bar_other_monitor shows where they are put."""
    if ctx.profile.get("selectors", {}).get("bar_drag") is False:
        ctx.blocked("Compositor places this recording bar; X11 dragging is unavailable (#664)", issue=664)
    shows = lambda words, test: _proof(ctx, "bar.drag", words, test)
    with _local(ctx):
        rid = _ready(ctx)
        try:
            _frame(ctx, "before", window="bar", reference=BAR)
            with _bar_input(ctx):
                ctx.focus("bar", raise_window=False)
            ctx.expect(_inspect(ctx, rid)["overlayPlacement"] == "outside", "half-screen target keeps bar outside")
            x, y, w, h = _inspect(ctx, rid)["target"]["rect"]
            inside = (int(x + w / 2), int(y + h / 2))
            before = ctx.geometry("bar")
            sx, sy, sw, sh = _env(ctx)["screens"][before.get("head", 0)]
            if not (sx <= inside[0] < sx + sw and sy <= inside[1] < sy + sh):
                ctx.blocked("Capture exclusion target is on another head; public drag() accepts one head per gesture (#664)", issue=664)
            # The top edge of the bar holds no control.
            edge = lambda box: (int(box["x"] + box["width"] / 2), int(box["y"] + 2))

            def drag():
                _bar_drag(ctx, _bar_point(before, edge(before)), _bar_point(before, (edge(before)[0] + 60, edge(before)[1])))

            def moved():
                now = ctx.geometry("bar")
                ctx.note("the controls went from %s to %s" % ([before["x"], before["y"]], [now["x"], now["y"]]))
                ctx.expect(abs(now["x"] - before["x"] - 60) <= 2 and abs(now["y"] - before["y"]) <= 2, "the controls moved 60 px with the pointer")
            _each(ctx, drag, lambda: shows("the controls moved 60 px with the pointer", moved))

            def beside():
                now = ctx.geometry("bar")
                ctx.note("the controls are at %s, the recorded area is %s" % ([now[k] for k in ("x", "y", "width", "height")], [x, y, w, h]))
                ctx.expect(now["x"] + now["width"] <= x or now["x"] >= x + w or now["y"] + now["height"] <= y or now["y"] >= y + h,
                           "the controls are beside the recorded area")
            beside()
            now = ctx.geometry("bar")
            # The controls stay behind while the pointer goes on into the area, where drag() would say that they are covered.
            still = lambda _: all(ctx.geometry("bar")[k] == now[k] for k in ("x", "y", "width", "height"))
            ctx.drag_drawn(_bar_point(now, edge(now)), _bar_point(now, inside), now.get("head", 0), still)
            _broken(ctx, lambda ctx: _pushed_in(ctx, rid), lambda: shows("the controls are beside the recorded area after a drag to its middle", beside))
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


@recipe("bar.handle", needs=RECORDS, timeout=300, red=_in_turn)
def bar_handle(ctx):
    if len(_env(ctx)["screens"]) != 1:
        ctx.blocked("Handle requires a single-head full-screen target; another head may fit the full bar (#664)", issue=664)
    with _local(ctx):
        # 15 pictures a second are enough for the handle: a virtual machine with Hyprland draws only 22 while it records.
        rid = _ready(ctx, entire=True, fps=15)
        try:
            _frame(ctx, "before", window="bar", reference=BAR)
            hidden = _requester_hidden(_call(ctx, "recording.capabilities"))
            expected = "hidden" if hidden else "handle"
            ctx.expect(_inspect(ctx, rid)["overlayPlacement"] == expected, "full-screen target requires " + expected)
            if hidden:
                ctx.blocked("KWin leaves put.gd's own windows out of the recording, so the bar stays whole and never becomes a handle", issue=1246)
            full = ctx.geometry("bar")
            asked = _start(ctx, rid)
            began = time.monotonic()
            handle = ctx.geometry("bar")
            ctx.expect(handle["width"] < full["width"], "recording collapses the ready bar")     # its picture is taken in the pause
            ctx.shell("sleep 1")        # so that several pictures lie before the pause
            # The handle has no Pause: a shortcut or an agent pauses, and the handle offers Resume.
            pause = time.monotonic()
            _call(ctx, "recording.pause", {"id": rid})
            _state(ctx, rid, "paused")
            paused = time.monotonic()
            ctx.wait(lambda: _visible(ctx, "Resume"), "the paused handle offers Resume")
            ctx.expect(ctx.geometry("bar")["width"] < full["width"], "it is still the small handle")
            _frame(ctx, "paused")
            # Resume makes the handle wider, and it must not reach past the edge of the screen (#2965).
            until = time.monotonic() + 5
            while not (whole := _on_screen(ctx, ctx.geometry("bar"))) and time.monotonic() < until:
                time.sleep(.3)
            ctx.expect(whole, "the whole handle is on the screen; its Stop button is cut off at the edge" if not whole else "the whole handle is on the screen", issue=2965)
            _frame(ctx, "paused-handle", window="bar")
            ctx.shell("sleep 2")
            resume = time.monotonic()
            _each(ctx, lambda: _bar_click(ctx, "text:Resume", window="bar-handle"), lambda: _state(ctx, rid, "recording"))
            resumed = time.monotonic()
            ctx.shell("sleep 2")
            with while_shown(ctx, rid, "last"):
                _each(ctx, lambda: _bar_click(ctx, "stop", window="bar-handle"), lambda: _state(ctx, rid, "reviewing"))
            _recorded(ctx, rid, [[(pause - began) * 1000, (paused - asked) * 1000, (resume - paused) * 1000, (resumed - pause) * 1000]], fps=15)
            _frame(ctx, "after", window="review", reference="30-review")
        finally:
            _cancel_record(ctx, rid)
    _tell(ctx)


def bar_beside(ctx, area, window="bar"):
    """The bar is under AREA and touches none of it. Returns what is wrong, or nothing."""
    bar = ctx.geometry(window)
    x, y, w, h = area
    place = [bar["x"], bar["y"], bar["width"], bar["height"]]
    ctx.note("the controls are at %s, the recorded area is %s" % (place, list(area)))
    return "" if place[1] >= y + h else "the controls at %s are not below the recorded area %s" % (place, list(area))
