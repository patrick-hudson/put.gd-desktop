"""The scale of a display, set the way the desktop's own display settings set it. Runs on the desktop, by itself.

    display_scale.py read          what the displays are set to now, as JSON
    display_scale.py set 1.25      the one display at 125 percent, until it is put back
    display_scale.py back STATE    everything as STATE, what "read" said before, has it

Plasma has kscreen-doctor and Hyprland hyprctl. GNOME's and Cinnamon's display settings tell the compositor over D-Bus, which are the
same calls under two names. Where these offer no scale between 100 and 200 percent, the switch for that comes first: Cinnamon's settings
have it as "Enable fractional scaling controls", and GNOME had it as a setting until GNOME 50.
Nothing here is written as the display's lasting configuration, except where Plasma does so itself.
"""
import json
import os
import shutil
import subprocess
import sys
import time

NEAR = .001     # a compositor names a scale by a float; 1.4953 is another scale than 1.5


class Cannot(Exception):
    """This desktop can't do it, in words for the check's result."""


def run(*argv):
    done = subprocess.run(argv, capture_output=True, text=True, timeout=20)
    if done.returncode:
        raise Cannot(argv[0] + " did not take it: " + (done.stderr or done.stdout).strip()[-200:])
    return done.stdout


class Plasma:
    @staticmethod
    def here():
        return bool(shutil.which("kscreen-doctor"))

    def read(self):
        shown = [o for o in json.loads(run("kscreen-doctor", "-j"))["outputs"] if o["connected"] and o["enabled"]]
        return {"displays": [{"name": o["name"], "scale": o["scale"]} for o in shown]}

    def set(self, state, scale):
        run("kscreen-doctor", f"output.{state['displays'][0]['name']}.scale.{scale:g}")

    def back(self, state):
        self.set(state, state["displays"][0]["scale"])


class Hyprland:
    # Hyprland says "ok" to a size that isn't in the monitor's own list and takes another one (#3394). This is 1080p at 60 Hz in full.
    TIMINGS = {(1920, 1080): "modeline 148.5 1920 2008 2052 2200 1080 1084 1089 1125 +hsync +vsync"}

    @staticmethod
    def here():
        return bool(shutil.which("hyprctl")) and subprocess.run(["hyprctl", "-i", "0", "-j", "monitors"], capture_output=True, timeout=20).returncode == 0

    def read(self):
        keep = "name", "scale", "width", "height", "refreshRate", "x", "y", "transform", "availableModes"
        return {"displays": [{key: one[key] for key in keep} for one in json.loads(run("hyprctl", "-i", "0", "-j", "monitors"))]}

    def set(self, state, scale):
        one = state["displays"][0]
        size = one["width"], one["height"]
        listed = any(mode.startswith("%dx%d@" % size) for mode in one["availableModes"])
        if not listed and size not in self.TIMINGS:
            raise Cannot("%s has %dx%d, which is not among its own sizes, and Hyprland would take another one" % (one["name"], *size))
        mode = "%dx%d@%.2f" % (*size, one["refreshRate"]) if listed else self.TIMINGS[size]
        said = run("hyprctl", "-i", "0", "eval", 'hl.monitor({ output = "%s", mode = "%s", position = "%dx%d", scale = %g, transform = %d })' % (
            one["name"], mode, one["x"], one["y"], scale, one["transform"]))
        if said.strip() != "ok":
            raise Cannot("Hyprland did not take the scale: " + said.strip()[:200])

    def back(self, state):
        self.set(state, state["displays"][0]["scale"])


class Mutter:
    """GNOME's compositor, and Cinnamon's, which is a descendant of it."""
    KINDS = (("org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig", "org.gnome.mutter", "scale-monitor-framebuffer"),
             ("org.cinnamon.Muffin.DisplayConfig", "/org/cinnamon/Muffin/DisplayConfig", "org.cinnamon.muffin", "x11-randr-fractional-scaling"))
    KEY = "experimental-features"
    ONCE = 1    # a configuration for now: the settings ask "Keep these changes?" only about a lasting one

    def __init__(self):
        from gi.repository import Gio, GLib
        self.Gio, self.GLib = Gio, GLib
        self.bus = Gio.bus_get_sync(Gio.BusType.SESSION)
        self.name, self.path, schema, self.switch = next(kind for kind in self.KINDS if self._owned(self.bus, Gio, GLib, kind[0]))
        found = Gio.SettingsSchemaSource.get_default().lookup(schema, True)
        self.settings = Gio.Settings.new(schema) if found and found.has_key(self.KEY) else None     # GNOME 51 has no such key any more

    @staticmethod
    def _owned(bus, Gio, GLib, name):
        return bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                             GLib.Variant("(s)", (name,)), None, Gio.DBusCallFlags.NONE, 5000).unpack()[0]

    @classmethod
    def here(cls):
        try:
            from gi.repository import Gio, GLib
            bus = Gio.bus_get_sync(Gio.BusType.SESSION)
            return any(cls._owned(bus, Gio, GLib, kind[0]) for kind in cls.KINDS)
        except Exception:
            return False

    def _call(self, method, arguments=None):
        try:
            return self.bus.call_sync(self.name, self.path, self.name, method, arguments, None, self.Gio.DBusCallFlags.NONE, 15000).unpack()
        except self.GLib.Error as error:
            raise Cannot("the compositor did not take it: " + error.message[-200:]) from error

    def _now(self):
        serial, monitors, logical, more = self._call("GetCurrentState")
        modes = {}
        for (connector, *_), its_modes, _ in monitors:
            for mode, _w, _h, _rate, _preferred, scales, properties in its_modes:
                if properties.get("is-current"):
                    modes[connector] = mode, scales
        shown = [{"name": names[0][0], "scale": scale, "x": x, "y": y, "transform": turned, "primary": primary,
                  "monitors": [[name[0], modes[name[0]][0]] for name in names], "able": modes[names[0][0]][1]}
                 for x, y, scale, turned, primary, names, _ in logical]
        return serial, shown, more.get("layout-mode")

    def read(self):
        _, shown, layout = self._now()
        chosen = self.settings and self.settings.get_user_value(self.KEY)
        return {"displays": shown, "layout": layout, "features": chosen.unpack() if chosen is not None else None}

    def _able(self, scale):
        """The compositor's own number for SCALE, or None where it doesn't offer that."""
        near = [one for one in self._offers() if abs(one - scale) < NEAR]
        return near[0] if near else None

    def _offers(self):
        shown = self._now()[1]      # none for a moment, while the compositor lays its displays out anew
        return shown[0]["able"] if shown else []

    def set(self, state, scale):
        number = self._able(scale)
        if number is None and self.settings and self.switch not in self.settings.get_strv(self.KEY):
            self.settings.set_strv(self.KEY, [*self.settings.get_strv(self.KEY), self.switch])
            self.Gio.Settings.sync()
            end = time.monotonic() + 10
            while (number := self._able(scale)) is None and time.monotonic() < end:
                time.sleep(.2)
        if number is None:
            raise Cannot("this display can have %s here, and not %g" % (", ".join("%g" % one for one in self._offers()) or "no scale at all", scale))
        self._apply(state, number)

    def _apply(self, state, scale):
        one = state["displays"][0]
        for left in (2, 1, 0):      # the serial is an old one as soon as the compositor has changed something by itself
            serial = self._now()[0]
            logical = [(one["x"], one["y"], scale, one["transform"], one["primary"], [(name, mode, {}) for name, mode in one["monitors"]])]
            try:
                return self._call("ApplyMonitorsConfig", self.GLib.Variant("(uua(iiduba(ssa{sv}))a{sv})", (serial, self.ONCE, logical, {})))
            except Cannot:
                if not left:
                    raise
                time.sleep(.5)

    def back(self, state):
        shown = self._now()[1]
        if not shown or abs(shown[0]["scale"] - state["displays"][0]["scale"]) > NEAR:
            self._apply(state, state["displays"][0]["scale"])
        if self.settings:
            if state["features"] is None:
                self.settings.reset(self.KEY)
            else:
                self.settings.set_strv(self.KEY, state["features"])
            self.Gio.Settings.sync()


def desktop():
    for kind in (Hyprland, Mutter, Plasma):     # NixOS has kscreen-doctor too, whichever of its two desktops is running
        if kind.here():
            return kind()
    raise Cannot("this check knows no way to set the display's scale on this desktop")


def same(now, before):
    """Everything is as it was, apart from the scales that are on offer and a fraction of a hertz."""
    def plain(state):
        return {**state, "displays": [{key: round(value) if key == "refreshRate" else value for key, value in one.items() if key != "able"}
                                      for one in state["displays"]]}
    return plain(now) == plain(before)


def main(verb, value=None):
    its = desktop()
    if verb == "read":
        return its.read()
    if verb == "set":
        scale, state = float(value), its.read()
        if len(state["displays"]) != 1:
            raise Cannot("this check needs exactly one display")
        its.set(state, scale)
        wanted = lambda now: abs(now["displays"][0]["scale"] - scale) < NEAR
    else:
        state = json.loads(value)
        its.back(state)
        wanted = lambda now: same(now, state)
    end = time.monotonic() + 10
    while True:
        now = its.read()
        if len(now["displays"]) == 1 and wanted(now):
            return now
        if time.monotonic() > end:
            raise Cannot("the display is at " + (", ".join("%g%%" % (one["scale"] * 100) for one in now["displays"]) or "no scale, for there is none")
                         + (" and not as it was" if verb == "back" else " after it was told %g%%" % (scale * 100)))
        time.sleep(.3)


if __name__ == "__main__":
    # The run has private folders of its own; the desktop's settings are the person's.
    os.environ["XDG_RUNTIME_DIR"] = os.environ.get("PIPEWIRE_RUNTIME_DIR") or os.environ["XDG_RUNTIME_DIR"]
    for private in ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"):
        os.environ.pop(private, None)
    try:
        print(json.dumps(main(*sys.argv[1:])))
    except Cannot as error:
        print(json.dumps({"cannot": str(error)}))
