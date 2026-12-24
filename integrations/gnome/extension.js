import Clutter from 'gi://Clutter';
import Cogl from 'gi://Cogl';
import GObject from 'gi://GObject';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Meta from 'gi://Meta';
import Mtk from 'gi://Mtk';
import Shell from 'gi://Shell';
import St from 'gi://St';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Config from 'resource:///org/gnome/shell/misc/config.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
// put.gd's English, generated from src/strings/en/ beside this file at build time.
import {str} from './strings.js';


Gio._promisify(Shell.Screenshot.prototype, 'screenshot_area');
Gio._promisify(Shell.Screenshot.prototype, 'screenshot_stage_to_content');
Gio._promisify(Shell.Screenshot, 'composite_to_stream');
const PATH = '/org/gnome/Shell/Extensions/Putgd';
const IFACE = 'org.putgd.Gnome50';
const CLIENT = 'org.putgd.App.Gnome50';
const SNI_ITEM = 'org.kde.StatusNotifierItem';
const SNI_WATCHER = 'org.kde.StatusNotifierWatcher';
const SNI_ITEM_PATH = '/StatusNotifierItem';
const SNI_WATCHER_PATH = '/StatusNotifierWatcher';
const CHUNK = 65536;
// Capture sources the Shell can prepare; Edit & upload binds its own key and
// prepares a native region selection.
// monitor (#1363) is the monitor under the pointer, frozen at Prepare; repeat is
// a rectangle the resident remembered, passed to Acquire with its layout key.
const SOURCES = ['region', 'window', 'desktop', 'clipboard', 'monitor', 'repeat'];
// text (#1428, extension version 23) is Copy text: its key prepares a native
// region selection, as edit's does. copyimage (#2178, extension version 26) is
// Copy image from region, which selects the same way. scrolledit (#2183,
// extension version 27) is Capture scrolling region & edit: relayed as scroll is, since
// the scrolling capture selects its own region. Version 28 adds the five remaining
// command hotkeys: regionencrypted (prepares a region selection), uploadfiles,
// uploadencrypted, album and albumimages (relayed to open the picker or composer).
const ACTIONS = [...SOURCES, 'edit', 'record', 'scroll', 'text', 'copyimage', 'scrolledit', 'regionencrypted', 'uploadfiles', 'uploadencrypted', 'album', 'albumimages', 'shorten'];
const DELAYS = [3, 5, 10];
const XML = `<node><interface name="${IFACE}">
<method name="Hello"><arg type="s" direction="out"/></method>
<method name="SetUiProcess"><arg type="u" direction="in"/><arg type="s" direction="out"/></method>
<method name="InvalidateCopy"><arg type="s" direction="out"/></method>
<method name="Revision"><arg type="s" direction="out"/></method>
<method name="Prepare"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="Preview"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="Acquire"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="Countdown"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="Read"><arg type="s" direction="in"/><arg type="t" direction="in"/><arg type="u" direction="in"/><arg type="s" direction="out"/></method>
<method name="Release"><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="BeginCopy"><arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="t" direction="in"/><arg type="s" direction="out"/></method>
<method name="WriteCopy"><arg type="s" direction="in"/><arg type="t" direction="in"/><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="CommitCopy"><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="Bind"><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="SelectArea"><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="ShowRecordingFrame"><arg type="s" direction="in"/><arg type="s" direction="out"/></method>
<method name="HideRecordingFrame"><arg type="s" direction="out"/></method>
<method name="RecordingWindows"><arg type="s" direction="out"/></method>
<method name="WatchClicks"><arg type="s" direction="out"/></method>
<method name="UnwatchClicks"><arg type="s" direction="out"/></method>
<method name="WatchPointer"><arg type="s" direction="out"/></method>
<method name="UnwatchPointer"><arg type="s" direction="out"/></method>
<signal name="Click"><arg type="s"/></signal>
<signal name="Pointer"><arg type="s"/></signal>
<signal name="Action"><arg type="s"/><arg type="s"/></signal>
<signal name="ClipboardChanged"><arg type="t"/></signal>
<signal name="CapabilitiesChanged"/>
</interface></node>`;

function failure(code, message) {
    const error = new Error(message);
    error.bridgeCode = code;
    return error;
}
function check(condition, code, message) {
    if (!condition)
        throw failure(code, message);
}
function rectangle(rect) {
    return [rect.x, rect.y, rect.width, rect.height];
}
function limitsFrom(json) {
    check(json.length <= 4096, 'bridge_protocol', str('gnome.bridge.resource_limits_exceed_control_message'));
    const value = JSON.parse(json);
    for (const name of ['textBytes', 'imageBytes', 'imagePixels', 'maxFiles'])
        check(Number.isSafeInteger(value[name]) && value[name] > 0,
            'bridge_protocol', str('gnome.bridge.invalid_resource_limits'));
    // Match the shared configuration's maximum exactly; chunk offsets are uint64.
    check(value.textBytes <= 1099511627776 && value.imageBytes <= 1099511627776,
        'input_excessive', str('gnome.bridge.configured_transfer_exceeds_bridge_byte'));
    check(Array.isArray(value.imageMimes) && value.imageMimes.length <= 128 &&
        value.imageMimes.every(m => typeof m === 'string' && m.length <= 128 && m.startsWith('image/')),
    'bridge_protocol', str('gnome.bridge.invalid_supported_image_mime_list'));
    check(value.outcome === undefined || (typeof value.outcome === 'string' && value.outcome.length <= 256),
        'bridge_protocol', str('gnome.bridge.invalid_capture_outcome'));
    check(value.regionMode === undefined || value.regionMode === 'screenshot_first',
        'bridge_protocol', str('gnome.bridge.invalid_region_selection_mode'));
    // Capture version 2 (#1363): a delay for a live region, and a repeat's area.
    check(value.delaySeconds === undefined || DELAYS.includes(value.delaySeconds),
        'bridge_protocol', str('gnome.bridge.invalid_delay'));
    check(value.area === undefined || (Array.isArray(value.area) && value.area.length === 4 &&
        value.area.every(n => Number.isFinite(n) && Math.abs(n) <= 1e7) && value.area[2] > 0 && value.area[3] > 0),
    'bridge_protocol', str('gnome.bridge.invalid_repeat_area'));
    check(value.layoutKey === undefined || (typeof value.layoutKey === 'string' && value.layoutKey.length <= 2048),
        'bridge_protocol', str('gnome.bridge.invalid_repeat_layout'));
    check(value.ownNotificationIds === undefined || (Array.isArray(value.ownNotificationIds) &&
        value.ownNotificationIds.length <= 64 &&
        value.ownNotificationIds.every(n => Number.isSafeInteger(n) && n > 0 && n <= 0xffffffff)),
    'bridge_protocol', str('gnome.bridge.invalid_resource_limits'));
    return value;
}
// Delayed capture (#1363): the countdown pill. A reactive label in the Shell's
// chrome, at the top centre of one monitor: it takes no grab and no focus, so
// the window underneath keeps its hover and key state, and a click on it
// cancels. finished resolves true at expiry and false on a click or cancel(),
// with the actor already destroyed, so a capture that follows cannot contain it.
class CaptureCountdown {
    constructor(seconds, monitor, appearance = {}) {
        this._remaining = seconds;
        // The resident resolves System/Dark/Light and supplies the app tokens.
        const style = RegionSelection.pillStyle(appearance.tokens ??
            RegionSelection.pillTokens(new Gio.Settings({schema_id: 'org.gnome.desktop.interface'}).get_string('color-scheme')));
        this._label = new St.Label({reactive: true, track_hover: true, text: CaptureCountdown.text(seconds), style,
            accessible_name: str('gnome.countdown.accessible_name')});
        this._label.connect('button-release-event', () => {
            this._settle(false);
            return Clutter.EVENT_STOP;
        });
        // Shell 50 picks reactive chrome by itself; its chrome parameters are only
        // trackFullscreen and affectsStruts, and any other name throws.
        Main.layoutManager.addTopChrome(this._label, {trackFullscreen: false});
        const [, width] = this._label.get_preferred_width(-1);
        // Below the top bar on the monitor that has it.
        const bar = monitor.index === Main.layoutManager.primaryIndex ? Main.panel.height : 0;
        this._label.set_position(Math.round(monitor.x + (monitor.width - width) / 2), monitor.y + bar + 24);
        this.finished = new Promise(resolve => { this._resolve = resolve; });
        this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 1000, () => {
            if (--this._remaining > 0) {
                this._label.set_text(CaptureCountdown.text(this._remaining));
                return GLib.SOURCE_CONTINUE;
            }
            this._timer = 0;
            this._settle(true);
            return GLib.SOURCE_REMOVE;
        });
    }
    static text(remaining) {
        return str('gnome.countdown.label', {remaining});
    }
    _settle(expired) {
        if (!this._resolve)
            return;
        if (this._timer)
            GLib.source_remove(this._timer);
        this._timer = 0;
        Main.layoutManager.removeChrome(this._label);
        this._label.destroy();
        this._label = null;
        const resolve = this._resolve;
        this._resolve = null;
        resolve(expired);
    }
    cancel() {
        this._settle(false);
    }
}
// The recording helper's control bar, a frameless Qt window the Shell places.
// Legacy: a resident from before the frame named its bar (`bar`) relies on this title.
const LEGACY_RECORDING_BAR_TITLE = 'put.gd recording controls';
const RECORDING_STATES = ['ready', 'recording', 'paused'];
const RECORDING_KINDS = ['region', 'monitor', 'desktop'];
function overlaps(a, b) {
    return a[0] < b[0] + b[2] && b[0] < a[0] + a[2] && a[1] < b[1] + b[3] && b[1] < a[1] + a[3];
}
function contains(area, r) {
    return r[0] >= area[0] && r[1] >= area[1] && r[0] + r[2] <= area[0] + area[2] && r[1] + r[3] <= area[1] + area[3];
}
// Rectangles covering `rects` minus `hole`, all [x, y, width, height].
function subtract(rects, hole) {
    const result = [];
    for (const r of rects) {
        if (!overlaps(r, hole)) {
            result.push(r);
            continue;
        }
        const top = Math.max(r[1], hole[1]), bottom = Math.min(r[1] + r[3], hole[1] + hole[3]);
        result.push([r[0], r[1], r[2], top - r[1]], [r[0], bottom, r[2], r[1] + r[3] - bottom],
            [r[0], top, Math.max(r[0], hole[0]) - r[0], bottom - top],
            [Math.min(r[0] + r[2], hole[0] + hole[2]), top, r[0] + r[2] - Math.min(r[0] + r[2], hole[0] + hole[2]), bottom - top]);
    }
    return result.filter(r => r[2] > 0 && r[3] > 0);
}
// Where the control bar goes (the helper's BarPlacement rules): below the
// recorded rectangle, else above it, in the work area holding its centre; else
// at the top or bottom of another monitor's work area; else inside the
// rectangle's bottom-right corner (it is then recorded), kept on that work
// area. allowOutside false keeps an earlier inside decision for a resized bar.
function barPlacement(rect, size, areas, allowOutside = true, gap = 10) {
    const [x, y, w, h] = rect, [bw, bh] = size;
    const centre = [x + w / 2, y + h / 2];
    const home = areas.find(a => centre[0] >= a[0] && centre[0] < a[0] + a[2] && centre[1] >= a[1] && centre[1] < a[1] + a[3]) ?? areas[0];
    const candidates = [];
    if (home) {
        const left = Math.max(home[0], Math.min(x, home[0] + home[2] - bw));
        candidates.push([left, y + h + gap, bw, bh], [left, y - gap - bh, bw, bh]);
    }
    for (const area of areas) {
        if (area !== home) {
            const left = area[0] + Math.round((area[2] - bw) / 2);
            candidates.push([left, area[1] + gap, bw, bh], [left, area[1] + area[3] - gap - bh, bw, bh]);
        }
    }
    const chosen = allowOutside && candidates.find(c => areas.some(a => contains(a, c)) && !overlaps(c, rect));
    if (chosen)
        return {rect: chosen, outside: true};
    const inside = [x + w - bw - gap, y + h - bh - gap, bw, bh];
    if (home) {
        inside[0] = Math.max(home[0], Math.min(inside[0], home[0] + home[2] - bw));
        inside[1] = Math.max(home[1], Math.min(inside[1], home[1] + home[3] - bh));
    }
    return {rect: inside, outside: !overlaps(inside, rect)};
}
// The same for a bar someone has dragged (`follow.spot`): it keeps that place by its right edge, whole on
// that monitor, as on X11. Only a bar that belongs outside the recorded area doesn't stay on it.
function followedPlacement(follow, rect, size, areas) {
    const spot = follow?.spot;
    const middle = spot && [spot[0] + Math.floor(spot[2] / 2), spot[1] + Math.floor(spot[3] / 2), 1, 1];
    // Pushed over an edge, most of it can be outside.
    const area = spot && (areas.find(a => contains(a, middle)) ?? areas.find(a => overlaps(a, spot)));
    if (area) {
        const kept = [Math.max(area[0], Math.min(spot[0] + spot[2] - size[0], area[0] + area[2] - size[0])),
            Math.max(area[1], Math.min(spot[1], area[1] + area[3] - size[1])), ...size];
        if (!follow.outside || !overlaps(kept, rect))
            return {rect: kept, outside: !overlaps(kept, rect)};
    }
    if (follow)
        follow.spot = null;
    return barPlacement(rect, size, areas, follow ? follow.outside : true);
}

// The helper's bar window for as long as the Shell may touch it. A Meta.Window
// object outlives its window: JS still holds it after Mutter has unmanaged the
// window (the helper hid its bar, exited or was killed), and its actor stays
// listed while the close animation runs. Moving such a window crashes the
// Shell, and a Shell crash ends a Wayland session: meta_window_move_frame()
// asks the window's surface for its toplevel window, gets none and reads
// through NULL (GNOME Shell 50.6, SIGSEGV in meta_window_update_monitor,
// 2026-11-11, #1376). `live` therefore turns false the moment Mutter starts to
// unmanage the window, and no Meta.Window method is called on a bar that is
// not live.
class BarWindow {
    constructor(window) {
        this.window = window;
        this.title = window.get_title();
        this.pid = window.get_pid();
        this.live = true;
        this.onGone = null;
        this._ids = ['unmanaging', 'unmanaged'].map(signal => window.connect(signal, () => {
            this.release();
            this.onGone?.();
        }));
    }
    connect(signal, handler) {
        if (this.live)
            this._ids.push(this.window.connect(signal, handler));
    }
    release() {
        this.live = false;
        for (const id of this._ids.splice(0))
            this.window.disconnect(id);
    }
}

// The bounds ring just outside the recorded rectangle and dim strips over
// everything else except the bar (from ready through recording and paused;
// scroll capture frames keep their own beat/state rule). Plain non-reactive
// Shell actors: input passes through them and none overlaps the recorded
// pixels, so the area stream never contains them.
//
// `beat` (a scroll capture, #1376): Mutter's area stream is driven by damage
// inside its area. A page that has stopped moving sends nothing, and a newly
// linked stream does not always begin with the screen as it is: at 125% and,
// on some logins, at 100% a capture whose image was complete ended "lost
// track", because no fresh frame proved the end (Fedora 44, GNOME 50.6,
// 2026-11-11). So while the frame shows, one transparent pixel of the Shell's
// own sits at the rectangle's corner and is queued for redraw every 40 ms:
// nothing is drawn, and the stream sends a frame for each (7 in 300 ms of a
// still page, measured). Queueing the same pixel on the stage with a clip,
// which is what Mutter does for its own follow-up frames, sent none.
const BEAT_MS = 40;
// A scroll capture's bar gives the keyboard focus back this often while a
// mouse button is held on it.
const FOCUS_WAIT_MS = 50;
class RecordingFrame {
    constructor() {
        this._actors = [];
        this._beat = 0;
    }
    show(rect, kind, dimmed, bar, beat = false) {
        this.destroy();
        this._shown = [rect, kind, dimmed];
        this._bar = bar;
        this._beating = beat;
        if (beat) {
            const pixel = new St.Widget({reactive: false, can_focus: false, track_hover: false,
                x: rect[0], y: rect[1], width: 1, height: 1, style: 'background-color: rgba(0, 0, 0, 0);'});
            Main.uiGroup.add_child(pixel);
            this._actors.push(pixel);
            this._beat = GLib.timeout_add(GLib.PRIORITY_DEFAULT, BEAT_MS, () => {
                pixel.queue_redraw();
                return true;
            });
        }
        const add = (r, color) => {
            if (r[2] <= 0 || r[3] <= 0)
                return;
            const actor = new St.Widget({reactive: false, can_focus: false, track_hover: false,
                x: r[0], y: r[1], width: r[2], height: r[3], style: `background-color: ${color};`});
            Main.uiGroup.add_child(actor);
            this._actors.push(actor);
        };
        const [x, y, w, h] = rect;
        if (dimmed) {
            let strips = subtract([[0, 0, global.stage.width, global.stage.height]], rect);
            if (bar)
                strips = subtract(strips, bar);
            for (const strip of strips)
                add(strip, 'rgba(0, 0, 0, 0.43)');
        }
        if (kind === 'desktop')
            return;
        // A 3 px white ring with a dark hairline next to the rectangle, as on X11.
        const t = 3;
        for (const r of [[x - t, y - t, w + 2 * t, t], [x - t, y + h, w + 2 * t, t], [x - t, y, t, h], [x + w, y, t, h]])
            add(r, 'rgba(255, 255, 255, 0.92)');
        for (const r of [[x - 1, y - 1, w + 2, 1], [x - 1, y + h, w + 2, 1], [x - 1, y, 1, h], [x + w, y, 1, h]])
            add(r, 'rgba(0, 0, 0, 0.78)');
    }
    // The bar moved, or is hidden (null): only the place it has now stays out of the dim strips.
    moveBar(bar) {
        if (this._shown?.[2] && JSON.stringify(bar) !== JSON.stringify(this._bar))
            this.show(...this._shown, bar, this._beating);
        else
            this._bar = bar;
    }
    destroy() {
        if (this._beat)
            GLib.source_remove(this._beat);
        this._beat = 0;
        for (const actor of this._actors)
            actor.destroy();
        this._actors = [];
    }
}

function bytesOf(stream) {
    stream.close(null);
    return stream.steal_as_bytes().toArray();
}

// Own only this selector's modal grab and actors; cleanup does not reach into
// screenshot UI internals or leave an upstream idle destruction callback alive.
// Pure geometry module, mirrored by RegionSelection.h and exercised without Shell.
const RegionSelection = {
    // No scrim on any monitor (#629): a one-line hint pill that fades after
    // about 2 s, then only a compact size label next to the selection.
    hint: str('gnome.region_selection.hint'),
    hintHoldMs: 1700,
    hintFadeMs: 300,
    // Native fallback for older clients; keep this contracted to Theme.cpp.
    pillTokens(scheme) {
        return scheme === 'prefer-dark'
            ? {surfaceRaised: '#2a2a2a', text: '#f0f0ec', borderStrong: '#737373'}
            : {surfaceRaised: '#ffffff', text: '#292926', borderStrong: '#8e8e87'};
    },
    pillStyle(tokens) {
        for (const key of ['surfaceRaised', 'text', 'borderStrong'])
            check(/^#[0-9a-f]{6}$/i.test(tokens[key]), 'bridge_protocol', str('gnome.bridge.invalid_region_theme_token'));
        return `background-color: ${tokens.surfaceRaised}; color: ${tokens.text}; border: 1px solid ${tokens.borderStrong}; border-radius: 999px; padding: 4px 12px; font-size: 10.5pt;`;
    },
    switchDisplay(region, monitors, current, backwards = false) {
        const next = (current + (backwards ? -1 : 1) + monitors.length) % monitors.length;
        if (!region || region.width < 1 || region.height < 1)
            return {current: next, region: null};
        const from = monitors[current], to = monitors[next];
        const width = Math.min(region.width, to.width), height = Math.min(region.height, to.height);
        return {current: next, region: {
            x: Math.max(to.x, Math.min(region.x + to.x - from.x, to.x + to.width - width)),
            y: Math.max(to.y, Math.min(region.y + to.y - from.y, to.y + to.height - height)), width, height}};
    },
    overlap(a, b) {
        return b ? Math.max(0, Math.min(a.x + a.width, b.x + b.width) - Math.max(a.x, b.x)) *
            Math.max(0, Math.min(a.y + a.height, b.y + b.height) - Math.max(a.y, b.y)) : 0;
    },
    // Top centre of the work area, or its bottom when the selection covers the top.
    hintPosition(area, width, height, region) {
        const x = area.x + Math.floor((area.width - width) / 2);
        const top = {x, y: area.y + 16, width, height};
        const bottom = {x, y: area.y + area.height - 16 - height, width, height};
        return this.overlap(top, region) > 0 && this.overlap(bottom, region) === 0 ? [x, bottom.y] : [x, top.y];
    },
    // Just outside the bottom-left corner; above the top-left without room
    // below, inside the top-left corner when neither fits.
    sizePosition(monitor, width, height, region) {
        const gap = 4;
        let x = region.x, y = region.y + region.height + gap;
        if (y + height > monitor.y + monitor.height) {
            y = region.y - gap - height;
            if (y < monitor.y) {
                x += gap;
                y = region.y + gap;
            }
        }
        return [Math.max(monitor.x, Math.min(x, monitor.x + monitor.width - width)),
            Math.max(monitor.y, Math.min(y, monitor.y + monitor.height - height))];
    },
    // The monitor that holds most of the selection shows its size.
    labelMonitor(monitors, region) {
        let best = null, area = 0;
        for (const monitor of monitors) {
            const part = this.overlap(monitor, region);
            if (part > area) {
                area = part;
                best = monitor;
            }
        }
        return best;
    },
    // A monitor's logical rectangle in stage-texture pixels, clipped to the texture.
    textureArea([x, y, width, height], scale, textureWidth, textureHeight) {
        const left = Math.max(0, Math.floor(x * scale)), top = Math.max(0, Math.floor(y * scale));
        const right = Math.min(textureWidth, Math.ceil((x + width) * scale));
        const bottom = Math.min(textureHeight, Math.ceil((y + height) * scale));
        return [left, top, Math.max(0, right - left), Math.max(0, bottom - top)];
    },
    _gcd(a, b) {
        let x = Math.abs(Math.round(a)), y = Math.abs(Math.round(b));
        while (y) {
            const t = x % y;
            x = y;
            y = t;
        }
        return x || 1;
    },
    // Intersect `selection` with one monitor `[mx, my, mw, mh]` whose full capture
    // holds `[fullW, fullH]` pixels, expanding outward by at most one integer-pixel
    // logical step so both capture origin and size land on exact physical pixels.
    // That makes Mutter's stage capture shift by an exact integer number of pixels,
    // keeping cropped captures pixel-identical to full-monitor captures at 100%,
    // 125%, 150%, and mixed-scale multi-monitor layouts. Returns null without overlap.
    captureArea(selection, [mx, my, mw, mh], fullW, fullH) {
        const ix = Math.max(selection[0], mx);
        const iy = Math.max(selection[1], my);
        const ir = Math.min(selection[0] + selection[2], mx + mw);
        const ib = Math.min(selection[1] + selection[3], my + mh);
        if (ir <= ix || ib <= iy)
            return null;
        if (!Number.isInteger(mw) || !Number.isInteger(mh) || mw <= 0 || mh <= 0 ||
            !Number.isInteger(fullW) || !Number.isInteger(fullH) || fullW <= 0 || fullH <= 0)
            return {logical: [mx, my, mw, mh], pixels: [0, 0, fullW, fullH]};
        const alignAxis = (origin, span, fullPx, start, end) => {
            const g = this._gcd(span, fullPx);
            const step = span / g;
            const pxStep = fullPx / g;
            if (step > 32)
                return {offset: 0, size: span, pxOffset: 0, pxSize: fullPx};
            const a = Math.max(0, Math.floor((start - origin) / step) * step);
            const b = Math.min(span, Math.ceil((end - origin) / step) * step);
            if (b <= a)
                return {offset: 0, size: span, pxOffset: 0, pxSize: fullPx};
            return {offset: a, size: b - a, pxOffset: (a / step) * pxStep, pxSize: ((b - a) / step) * pxStep};
        };
        const ax = alignAxis(mx, mw, fullW, ix, ir);
        const ay = alignAxis(my, mh, fullH, iy, ib);
        return {
            logical: [mx + ax.offset, my + ay.offset, ax.size, ay.size],
            pixels: [ax.pxOffset, ay.pxOffset, ax.pxSize, ay.pxSize],
        };
    },
    // A window's logical rectangle on its head's output pixel grid (#1049): the
    // pixels a desktop capture of that head holds, and their logical extent.
    outputGrid([x, y, width, height], {logical: [mx, my], density}) {
        const left = Math.floor((x - mx) * density), top = Math.floor((y - my) * density);
        const right = Math.ceil((x + width - mx) * density), bottom = Math.ceil((y + height - my) * density);
        return {pixels: [right - left, bottom - top],
            logical: [mx + left / density, my + top / density, (right - left) / density, (bottom - top) / density]};
    },
    sizeLabel(region, outputs = []) {
        if (!(region?.width > 0 && region?.height > 0))
            return '';
        const size = this.outputSize(region, outputs) || region;
        return `${Math.round(size.width)} × ${Math.round(size.height)}`;
    },
    outputSize(region, outputs) {
        const frames = outputs.filter(f => region.x < f.x + f.width && region.x + region.width > f.x && region.y < f.y + f.height && region.y + region.height > f.y);
        if (!frames.length || frames.some(f => !Number.isFinite(f.density) || f.density <= 0))
            return null;
        const single = frames[0];
        if (frames.length === 1 && region.x >= single.x && region.y >= single.y && region.x + region.width <= single.x + single.width && region.y + region.height <= single.y + single.height) {
            const x = region.x - single.x, y = region.y - single.y;
            return {width: Math.ceil((x + region.width) * single.density) - Math.floor(x * single.density),
                height: Math.ceil((y + region.height) * single.density) - Math.floor(y * single.density)};
        }
        const density = Math.max(...frames.map(f => f.density));
        return {width: Math.ceil((region.x + region.width) * density) - Math.floor(region.x * density),
            height: Math.ceil((region.y + region.height) * density) - Math.floor(region.y * density)};
    },
    instructions(region, recording, display, bounds, outputs = [], dragging = false, outcome = '') {
        const selected = region?.width > 0 && region?.height > 0;
        const logical = selected ? region : bounds;
        const output = logical ? this.outputSize(logical, outputs) : null;
        const size = output || logical;
        const measured = str('gnome.region_selection.size', {width: Math.round(size?.width ?? 0), height: Math.round(size?.height ?? 0),
            unit: output ? str('gnome.region_selection.px') : str('gnome.region_selection.logical_px')});
        const shown = selected ? measured : str('gnome.region_selection.entire_display', {size: measured});
        const multipleDisplays = outputs.length > 1;
        const context = multipleDisplays
            ? str('gnome.region_selection.on_display', {display: display || str('gnome.region_selection.display', {number: 1}), context: shown})
            : shown;
        const accept = dragging ? (recording ? str('gnome.region_selection.release_to_choose_recording_area') : str('gnome.region_selection.release_to_capture'))
            : recording ? str('gnome.region_selection.enter_to_choose') : str('gnome.region_selection.enter_to_capture');
        const help = multipleDisplays
            ? (dragging ? str('gnome.region_selection.help_tab') : str('gnome.region_selection.help_drag_tab'))
            : (dragging ? str('gnome.region_selection.help') : str('gnome.region_selection.help_drag'));
        const lines = [str('gnome.region_selection.first_line', {context, accept}), help];
        if (recording)
            lines.push(str('gnome.region_selection.recording_next'));
        else if (outcome)
            lines.push(outcome);
        return lines.join('\n');
    },
};

const RegionSelector = GObject.registerClass(class RegionSelector extends St.Widget {
    // frozen (#629): the stage screenshot taken before selection, drawn as the
    // backdrop; without it the selector is transparent over the live desktop.
    _init(recording = false, outputs = null, outcome = '', frozen = null, appearance = {}) {
        super._init({reactive: true, visible: false, accessible_name: recording ? str('gnome.region_selection.recording_region') : str('gnome.region_selection.capture_region'), x: 0, y: 0});
        this._outputs = outputs;
        this._outcome = outcome;
        this.add_constraint(new Clutter.BindConstraint({source: global.stage, coordinate: Clutter.BindCoordinate.ALL}));
        this.set_cursor_type(Clutter.CursorType.CROSSHAIR);
        if (frozen) {
            this._backdrop = new St.Widget({reactive: false, x: 0, y: 0, width: global.stage.width, height: global.stage.height});
            this._backdrop.set_content(frozen);
            this.add_child(this._backdrop);
        }
        this._rectangle = new St.Widget({visible: false, accessible_name: recording ? str('gnome.region_selection.recording_region') : str('gnome.region_selection.capture_region'),
            clip_to_allocation: true, style: 'border: 3px solid black; background-color: transparent;'});
        this.add_child(this._rectangle);
        this._contrast = new St.Widget({visible: false, clip_to_allocation: true, style: 'border: 1px solid white; background-color: transparent;'});
        this.add_child(this._contrast);
        this._recording = recording;
        this._keyboardMonitor = this._monitor();
        this._hintMonitor = this._keyboardMonitor;
        // The resident resolves System/Dark/Light and supplies the app tokens.
        const settings = new Gio.Settings({schema_id: 'org.gnome.desktop.interface'});
        const style = RegionSelection.pillStyle(appearance.tokens ?? RegionSelection.pillTokens(settings.get_string('color-scheme')));
        this._hint = new St.Label({reactive: false, text: RegionSelection.hint, style});
        this.add_child(this._hint);
        this._size = new St.Label({reactive: false, visible: false, text: '', style});
        this.add_child(this._size);
        this._instructionText = '';
        this._region = null;
        this._start = null;
        this._finish = null;
        this._grab = null;
        this._closed = false;
        this.connect('captured-event', (_actor, event) => this._input(event));
        Main.uiGroup.add_child(this);
        this._describe();
        this._placeInstructions();
    }
    _input(event) {
        const type = event.type();
        if (type === Clutter.EventType.KEY_PRESS) {
            const key = event.get_key_symbol();
            if (key === Clutter.KEY_Escape) {
                this.cancel();
            } else if (key === Clutter.KEY_Return || key === Clutter.KEY_KP_Enter) {
                this._settle(this._region?.width > 0 && this._region?.height > 0 ? this._region : this._monitor());
            } else if (key === Clutter.KEY_Tab || key === Clutter.KEY_ISO_Left_Tab) {
                const monitors = Main.layoutManager.monitors;
                const result = RegionSelection.switchDisplay(this._region, monitors, monitors.indexOf(this._monitor()),
                    key === Clutter.KEY_ISO_Left_Tab || !!(event.get_state() & Clutter.ModifierType.SHIFT_MASK));
                this._keyboardMonitor = monitors[result.current];
                this._start = null;
                if (result.region)
                    this._showRegion(result.region);
                else {
                    this._describe();
                    this._placeInstructions();
                }
            } else {
                const step = new Map([[Clutter.KEY_Left, [-1, 0]], [Clutter.KEY_Right, [1, 0]],
                    [Clutter.KEY_Up, [0, -1]], [Clutter.KEY_Down, [0, 1]]]).get(key);
                if (step) {
                    const monitor = this._monitor();
                    if (!monitor)
                        return Clutter.EVENT_STOP;
                    let rect = this._region;
                    // Intersect a mouse-drawn region before constraining keyboard edits.
                    if (rect) {
                        const x = Math.max(rect.x, monitor.x), y = Math.max(rect.y, monitor.y);
                        rect = {x, y, width: Math.min(rect.x + rect.width, monitor.x + monitor.width) - x,
                            height: Math.min(rect.y + rect.height, monitor.y + monitor.height) - y};
                    }
                    if (!rect || rect.width < 1 || rect.height < 1) {
                        const width = Math.max(1, Math.floor(monitor.width / 2));
                        const height = Math.max(1, Math.floor(monitor.height / 2));
                        rect = {x: monitor.x + Math.floor((monitor.width - width) / 2),
                            y: monitor.y + Math.floor((monitor.height - height) / 2), width, height};
                    } else {
                        const state = event.get_state();
                        const amount = state & Clutter.ModifierType.CONTROL_MASK ? 10 : 1;
                        const [dx, dy] = step.map(value => value * amount);
                        if (state & Clutter.ModifierType.SHIFT_MASK) {
                            rect.width = Math.max(1, Math.min(rect.width + dx, monitor.x + monitor.width - rect.x));
                            rect.height = Math.max(1, Math.min(rect.height + dy, monitor.y + monitor.height - rect.y));
                        } else {
                            rect.x = Math.max(monitor.x, Math.min(rect.x + dx, monitor.x + monitor.width - rect.width));
                            rect.y = Math.max(monitor.y, Math.min(rect.y + dy, monitor.y + monitor.height - rect.height));
                        }
                    }
                    this._start = null;
                    this._showRegion(rect);
                }
            }
            return Clutter.EVENT_STOP;
        }
        if (type === Clutter.EventType.BUTTON_PRESS) {
            if (event.get_button() === Clutter.BUTTON_SECONDARY) {
                this.cancel();
                return Clutter.EVENT_STOP;
            }
            if (event.get_button() === Clutter.BUTTON_PRIMARY) {
                this._keyboardMonitor = null;
                this._start = event.get_coords().map(Math.floor);
                this._update(this._start);
            }
            return Clutter.EVENT_STOP;
        }
        if (type === Clutter.EventType.MOTION) {
            if (this._start)
                this._update(event.get_coords().map(Math.floor));
            return Clutter.EVENT_STOP;
        }
        if (type === Clutter.EventType.BUTTON_RELEASE) {
            if (event.get_button() === Clutter.BUTTON_PRIMARY && this._start) {
                const rect = this._geometry(event.get_coords().map(Math.floor));
                // A recording takes 4 px, as put.gd's own picker does: less is a slip of the hand. A still image can be one pixel.
                const smallest = this._recording ? 4 : 1;
                this._settle(rect.width >= smallest && rect.height >= smallest ? rect : null);
            }
            return Clutter.EVENT_STOP;
        }
        return Clutter.EVENT_PROPAGATE;
    }
    _geometry([x, y]) {
        // Pointer positions are rectangle edges, matching the shared Qt selector.
        return {x: Math.min(this._start[0], x), y: Math.min(this._start[1], y),
            width: Math.abs(x - this._start[0]), height: Math.abs(y - this._start[1])};
    }
    _update(point) {
        this._pointer = point;
        this._showRegion(this._geometry(point));
    }
    _monitor() {
        if (this._keyboardMonitor)
            return this._keyboardMonitor;
        const [x, y] = this._region ? [this._region.x + this._region.width / 2,
            this._region.y + this._region.height / 2] : global.get_pointer();
        return Main.layoutManager.monitors.find(m => x >= m.x && x < m.x + m.width && y >= m.y && y < m.y + m.height)
            ?? Main.layoutManager.primaryMonitor;
    }
    _outputList() {
        return this._outputs || Main.layoutManager.monitors.map((m, i) => ({...m, density: global.display.get_monitor_scale(i)}));
    }
    _placeInstructions() {
        const monitor = this._monitor();
        if (!monitor)
            return;
        const selected = this._region?.width > 0 && this._region?.height > 0;
        if (!selected) {
            this._rectangle.hide();
            this._contrast.hide();
        }
        const hintMonitor = this._hintMonitor || monitor;
        const hintIndex = Main.layoutManager.monitors.indexOf(hintMonitor);
        const workArea = hintIndex >= 0 ? Main.layoutManager.getWorkAreaForMonitor?.(hintIndex) : null;
        const hintArea = workArea?.width > 0 && workArea?.height > 0 ? workArea : hintMonitor;
        this._hint.set_position(...RegionSelection.hintPosition(hintArea, this._hint.get_preferred_width(-1)[1],
            this._hint.get_preferred_height(-1)[1], selected ? this._region : null));
        const labelMonitor = selected ? RegionSelection.labelMonitor(Main.layoutManager.monitors, this._region) : null;
        if (!labelMonitor) {
            this._size.hide();
            return;
        }
        this._size.text = RegionSelection.sizeLabel(this._region, this._outputList());
        this._size.set_position(...RegionSelection.sizePosition(labelMonitor, this._size.get_preferred_width(-1)[1],
            this._size.get_preferred_height(-1)[1], this._region));
        this._size.show();
    }
    _describe() {
        const rect = this._region;
        const monitor = this._monitor();
        const index = Main.layoutManager.monitors.indexOf(monitor);
        const display = str('gnome.region_selection.display', {number: index + 1});
        // The full keyboard help and outcome stay in the accessible description.
        const instructions = RegionSelection.instructions(rect, this._recording, display, monitor, this._outputList(), !!this._start, this._outcome);
        this._instructionText = instructions;
        const description = rect && rect.width > 0 && rect.height > 0
            ? str('gnome.region_selection.region', {width: rect.width, height: rect.height, x: rect.x, y: rect.y, instructions})
            : str('gnome.region_selection.no_region', {instructions});
        this._rectangle.get_accessible().set_description(description);
        this.get_accessible().set_description(description);
    }
    _showRegion(rect) {
        this._region = rect;
        this._outline(rect);
        this._describe();
        this._placeInstructions();
    }
    _outline(rect) {
        this._rectangle.set_position(rect.x, rect.y);
        this._rectangle.set_size(rect.width, rect.height);
        this._rectangle.show();
        // CSS lengths follow the theme scale; actor positions use stage coordinates.
        // Clip the strokes to their allocations for drags smaller than a border.
        const inset = St.ThemeContext.get_for_stage(global.stage).scale_factor;
        if (rect.width > 2 * inset && rect.height > 2 * inset) {
            this._contrast.set_position(rect.x + inset, rect.y + inset);
            this._contrast.set_size(rect.width - 2 * inset, rect.height - 2 * inset);
            this._contrast.show();
        } else {
            this._contrast.hide();
        }
    }
    selectAsync() {
        return new Promise((resolve, reject) => {
            this._finish = resolve;
            try {
                this.show();
                this._grab = Main.pushModal(this);
                check(!this._grab.is_revoked(), 'busy_selecting',
                    str('gnome.bridge.cannot_acquire_selection_grab'));
                // A timer, not ease()'s delay: with animations off the Shell drops
                // the delay as well, and the hint went before it was drawn (#2861).
                this._hintTimer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, RegionSelection.hintHoldMs, () => {
                    this._hintTimer = 0;
                    this._hint.ease({opacity: 0, duration: RegionSelection.hintFadeMs, mode: Clutter.AnimationMode.EASE_OUT_QUAD});
                    return GLib.SOURCE_REMOVE;
                });
            } catch (error) {
                this._finish = null;
                this._cleanup();
                reject(error);
            }
        });
    }
    _cleanup() {
        if (this._closed)
            return;
        this._closed = true;
        const grab = this._grab;
        this._grab = null;
        if (grab)
            Main.popModal(grab);
        if (this._hintTimer)
            GLib.source_remove(this._hintTimer);
        this._hintTimer = 0;
        this._hint.remove_all_transitions();
        this.hide();
        this.destroy();
    }
    _settle(value) {
        const finish = this._finish;
        this._finish = null;
        this._cleanup();
        finish?.(value);
    }
    cancel() {
        this._settle(null);
    }
});

// AppIndicators exposes the existing panel button through St accessible_name,
// but GNOME 50's host does not render SNI ToolTip. Own only a companion label.
class TrayTooltipCompanion {
    enable() {
        this._enabled = true; this._generation = 0; this._signals = [];
        this._client = this._watcher = null; this._actorSignals = [];
        this._sessionSignal = Main.sessionMode.connect('updated', () => this._reset());
        const watch = (name, field) => Gio.bus_watch_name(Gio.BusType.SESSION, name,
            Gio.BusNameWatcherFlags.NONE, (_bus, _name, owner) => {
                if (this[field] !== owner) {this[field] = owner; this._reset();}
            }, () => {this[field] = null; this._reset();});
        this._clientWatch = watch(CLIENT, '_client');
        this._watcherWatch = watch(SNI_WATCHER, '_watcher');
    }
    disable() {
        this._enabled = false; this._reset();
        Main.sessionMode.disconnect(this._sessionSignal);
        Gio.bus_unwatch_name(this._clientWatch); Gio.bus_unwatch_name(this._watcherWatch);
    }
    _reset() {
        this._generation++; this._pending?.cancellable.cancel();
        if (this._pending?.deadline) {GLib.source_remove(this._pending.deadline); this._pending.deadline = 0;}
        this._pending = null; this._again = false;
        if (this._timer) GLib.source_remove(this._timer);
        this._timer = 0; this._releaseActor(); this._item = null; this._text = '';
        for (const id of this._signals) Gio.DBus.session.signal_unsubscribe(id);
        this._signals = [];
        if (!this._enabled || Main.sessionMode.isLocked || !this._client || !this._watcher) return;
        this._retryAttempts = 0; this._retryActor();
        this._refresh();
    }
    _retryActor() {
        if (this._timer || !this._enabled || Main.sessionMode.isLocked || !this._client || !this._watcher) return;
        this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 1000, () => {
            if (++this._retryAttempts > 15) {this._timer = 0; return GLib.SOURCE_REMOVE;}
            this._refresh(); return GLib.SOURCE_CONTINUE;
        });
    }
    _call(service, path, iface, method, parameters, cancellable) {
        return new Promise((resolve, reject) => {
            Gio.DBus.session.call(service, path, iface, method, parameters, null,
                Gio.DBusCallFlags.NONE, 1000, cancellable, (bus, result) => {
                    try {resolve(bus.call_finish(result).deep_unpack()[0]);} catch (error) {reject(error);}
                });
        });
    }
    _owner(name, cancellable) {
        return this._call('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus',
            'GetNameOwner', new GLib.Variant('(s)', [name]), cancellable);
    }
    _pid(owner, cancellable) {
        return this._call('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus',
            'GetConnectionUnixProcessID', new GLib.Variant('(s)', [owner]), cancellable);
    }
    async _property(owner, path, iface, name, cancellable) {
        let value = await this._call(owner, path, 'org.freedesktop.DBus.Properties', 'Get',
            new GLib.Variant('(ss)', [iface, name]), cancellable);
        // Properties.Get wraps its value in a variant; never request pixmaps.
        if (value?.deep_unpack) value = value.deep_unpack();
        return value;
    }
    async _findItem(pid, cancellable) {
        const watcher = SNI_WATCHER, path = SNI_WATCHER_PATH;
        if (await this._property(this._watcher, path, watcher, 'IsStatusNotifierHostRegistered', cancellable) !== true)
            throw new Error('Native tray host unavailable');
        const entries = await this._property(this._watcher, path, watcher, 'RegisteredStatusNotifierItems', cancellable);
        if (!Array.isArray(entries) || entries.length > 64) throw new Error('Tray registration exceeds bound');
        const matches = (await Promise.all(entries.map(async entry => {
            if (typeof entry !== 'string' || entry.length > 512) return null;
            const slash = entry.indexOf('/'), service = slash < 0 ? entry : entry.slice(0, slash);
            const itemPath = slash < 0 ? SNI_ITEM_PATH : entry.slice(slash);
            if (!/^(?::[0-9]+\.[0-9]+|[A-Za-z_][A-Za-z0-9_.-]+)$/.test(service) || itemPath !== SNI_ITEM_PATH) return null;
            try {
                const owner = await this._owner(service, cancellable);
                // A foreign application never supplies even item metadata.
                const itemPid = await this._pid(owner, cancellable);
                if (itemPid !== pid) return null;
                if (await this._property(owner, itemPath, SNI_ITEM, 'Id', cancellable) !== 'putgd') return null;
                return {service, owner, path: itemPath, pid: itemPid};
            } catch {return null;}
        }))).filter(Boolean);
        if (matches.length !== 1 || matches[0].pid !== pid) throw new Error('Resident tray item is not unique');
        return matches[0];
    }
    _subscribe(item) {
        const bus = Gio.DBus.session;
        this._signals.push(bus.signal_subscribe(item.owner, SNI_ITEM, 'NewToolTip',
            item.path, null, Gio.DBusSignalFlags.NONE, (_bus, sender) => {
                if (sender === item.owner) this._refresh();
            }));
        this._signals.push(bus.signal_subscribe(item.owner, 'org.freedesktop.DBus.Properties', 'PropertiesChanged',
            item.path, SNI_ITEM, Gio.DBusSignalFlags.NONE, (_bus, _sender, _path, _iface, _name, parameters) => {
                const [, changed, invalidated] = parameters.deep_unpack();
                if (Object.hasOwn(changed, 'Title') || invalidated.includes('Title')) this._refresh();
            }));
        this._signals.push(bus.signal_subscribe('org.freedesktop.DBus', 'org.freedesktop.DBus', 'NameOwnerChanged',
            '/org/freedesktop/DBus', item.service, Gio.DBusSignalFlags.NONE, () => this._reset()));
        for (const name of ['StatusNotifierItemRegistered', 'StatusNotifierItemUnregistered'])
            this._signals.push(bus.signal_subscribe(this._watcher, SNI_WATCHER, name,
                SNI_WATCHER_PATH, null, Gio.DBusSignalFlags.NONE, () => this._reset()));
    }
    _findActor(title) {
        const pending = [Main.panel], matches = [];
        let count = 0;
        while (pending.length && ++count <= 512) {
            const actor = pending.pop();
            if (actor instanceof St.Widget && actor.accessible_name === title && actor.reactive && actor.visible && actor.mapped)
                matches.push(actor);
            pending.push(...actor.get_children());
        }
        return pending.length === 0 && matches.length === 1 ? matches[0] : null;
    }
    _tooltip(value) {
        if (!Array.isArray(value) || value.length !== 4 || typeof value[2] !== 'string' || typeof value[3] !== 'string')
            throw new Error('Invalid native tooltip');
        const text = value[2] + (value[3] ? '\n' + value[3] : '');
        if (!value[2] || value[2].length > 160 || value[3].split('\n').length > 4 ||
            text.length > 2048 || new TextEncoder().encode(text).length > 2048 || /[\x00-\x09\x0b-\x1f\x7f]/.test(text))
            throw new Error('Native tooltip exceeds text bounds');
        return text;
    }
    async _refresh() {
        if (!this._enabled || Main.sessionMode.isLocked || !this._client || !this._watcher) return;
        if (this._pending) {this._again = true; return;}
        const generation = this._generation, cancellable = new Gio.Cancellable();
        const pending = {cancellable, deadline: 0}; this._pending = pending;
        pending.deadline = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 4000, () => {
            pending.deadline = 0; cancellable.cancel(); return GLib.SOURCE_REMOVE;
        });
        try {
            const client = await this._owner(CLIENT, cancellable);
            if (client !== this._client) throw failure('tray_identity_changed', 'Resident owner changed');
            const pid = await this._pid(client, cancellable);
            const item = this._item ?? await this._findItem(pid, cancellable);
            if (await this._pid(item.owner, cancellable) !== pid) throw failure('tray_identity_changed', 'Tray process changed');
            const [title, nativeTooltip] = await Promise.all([
                this._property(item.owner, item.path, SNI_ITEM, 'Title', cancellable),
                this._property(item.owner, item.path, SNI_ITEM, 'ToolTip', cancellable),
            ]);
            const tooltip = this._tooltip(nativeTooltip);
            if (typeof title !== 'string' || !title || title.length > 160 || /[\x00-\x1f\x7f]/.test(title))
                throw new Error('Invalid tray title');
            const [itemOwner, clientOwner, watcherOwner] = await Promise.all([
                this._owner(item.service, cancellable),
                this._owner(CLIENT, cancellable),
                this._owner(SNI_WATCHER, cancellable),
            ]);
            if (itemOwner !== item.owner || clientOwner !== client || watcherOwner !== this._watcher)
                throw failure('tray_identity_changed', 'Tray identity changed during read');
            if (generation !== this._generation || !this._enabled || Main.sessionMode.isLocked) return;
            if (!this._item) {this._item = item; this._subscribe(item);}
            const actor = this._findActor(title);
            if (!actor) {this._releaseActor(); this._text = ''; this._retryActor(); return;}
            this._attach(actor); this._title = title; this._text = tooltip;
            if (this._timer) GLib.source_remove(this._timer);
            this._timer = 0; this._retryAttempts = 0; this._show();
        } catch (error) {
            if (generation === this._generation) {
                this._label?.hide(); this._text = '';
                if (error.bridgeCode === 'tray_identity_changed') this._releaseActor();
                this._retryActor();
            }
        } finally {
            if (pending.deadline) GLib.source_remove(pending.deadline);
            if (generation === this._generation) {
                this._pending = null;
                if (this._again) {this._again = false; this._refresh();}
            }
        }
    }
    _attach(actor) {
        if (this._actor === actor) return;
        this._releaseActor(); this._actor = actor;
        this._label = new St.Label({style_class: 'dash-label', reactive: false, can_focus: false, visible: false});
        this._label.clutter_text.set_line_wrap(true); Main.uiGroup.add_child(this._label);
        this._actorSignals = [actor.connect('notify::hover', () => {
            if (this._hoverTimer) GLib.source_remove(this._hoverTimer);
            this._hoverTimer = 0; this._label?.hide();
            if (!actor.hover) this._suppressed = false;
            if (actor.hover && !this._suppressed) this._hoverTimer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 300, () => {
                this._hoverTimer = 0; this._refresh(); return GLib.SOURCE_REMOVE;
            });
        }), actor.connect('captured-event', (_actor, event) => {
            if (event.type() === Clutter.EventType.BUTTON_PRESS) {
                this._suppressed = true; this._label?.hide();
                if (this._hoverTimer) GLib.source_remove(this._hoverTimer);
                this._hoverTimer = 0;
            }
            return Clutter.EVENT_PROPAGATE;
        }), actor.connect('notify::accessible-name', () => this._refresh()),
        actor.connect('destroy', () => {this._releaseActor(); this._retryAttempts = 0; this._retryActor();})];
    }
    _show() {
        if (!this._label || !this._actor?.hover || this._hoverTimer || this._suppressed || !this._text || Main.sessionMode.isLocked) return;
        if (this._findActor(this._title) !== this._actor) {this._label.hide(); return;}
        const [x, y] = this._actor.get_transformed_position(), [width, height] = this._actor.get_transformed_size();
        const monitor = Main.layoutManager.monitors.find(m => x + width / 2 >= m.x && x + width / 2 < m.x + m.width &&
            y + height / 2 >= m.y && y + height / 2 < m.y + m.height);
        if (!monitor || monitor.width <= 16 || monitor.height <= 16) {this._label.hide(); return;}
        this._label.set_text(this._text);
        this._label.set_size(-1, -1);
        const naturalWidth = Math.min(this._label.get_preferred_width(-1)[1], monitor.width - 16);
        const naturalHeight = this._label.get_preferred_height(naturalWidth)[1];
        if (naturalHeight > monitor.height - 16) {this._label.hide(); return;}
        this._label.set_size(naturalWidth, naturalHeight);
        this._label.set_position(Math.max(monitor.x + 8, Math.min(x + width / 2 - naturalWidth / 2, monitor.x + monitor.width - naturalWidth - 8)),
            Math.max(monitor.y + 8, Math.min(y + height + 8, monitor.y + monitor.height - naturalHeight - 8)));
        this._label.show();
    }
    _releaseActor() {
        if (this._hoverTimer) GLib.source_remove(this._hoverTimer);
        this._hoverTimer = 0; this._suppressed = false;
        const actor = this._actor; this._actor = null;
        for (const id of this._actorSignals) actor?.disconnect(id);
        this._actorSignals = [];
        this._label?.destroy(); this._label = null;
    }
}

export default class PutgdExtension extends Extension {
    enable() {
        this._enabled = true;
        this._requests = new Map();
        this._bindings = new Map();
        this._selector = null;
        this._revision = 1;
        this._copyEpoch = 0;
        this._frameEpoch = 0;
        this._uiProcess = 0;
        this._uiProcessOwner = null;
        this._selection = global.display.get_selection();
        this._ownerSignal = this._selection.connect('owner-changed', (_selection, type) => {
            if (type !== Meta.SelectionType.SELECTION_CLIPBOARD)
                return;
            this._revision++;
            this._dbus.emit_signal('ClipboardChanged', new GLib.Variant('(t)', [this._revision]));
        });
        this._layoutSignal = Main.layoutManager.connect('monitors-changed', () => {
            for (const [id, request] of this._requests) {
                if (request.action && request.action !== 'clipboard' && request.action !== 'countdown')
                    this._drop(id, 'display_changed', str('gnome.bridge.display_layout_changed_during_capture'));
            }
        });
        this._sessionSignal = Main.sessionMode.connect('updated', () => {
            if (Main.sessionMode.isLocked) {
                // A delay that ends on a locked screen captures nothing (#1363).
                for (const [id, request] of this._requests) {
                    if (request.countdown)
                        this._drop(id, 'session_locked', str('gnome.bridge.screen_locked_after_delay'));
                    else
                        this._drop(id, 'helper_unavailable', str('gnome.bridge.gnome_session_locked'));
                }
                this._hideRecordingFrame();
                this._unwatchClicks();
                this._unwatchPointer();
            }
        });
        this._acceleratorSignal = global.display.connect('accelerator-activated', (_display, id) => {
            const action = this._bindings.get(id);
            if (action && this._enabled && !Main.sessionMode.isLocked)
                this._hotkey(action);
        });
        this._clientWatch = Gio.bus_watch_name(Gio.BusType.SESSION, CLIENT,
            Gio.BusNameWatcherFlags.NONE, null, () => {
                for (const id of this._requests.keys())
                    this._drop(id, 'helper_unavailable', str('gnome.bridge.resident_application_disconnected'));
                this._hideRecordingFrame();
                this._unwatchClicks();
                this._unwatchPointer();
                this._unbind();
                this._uiProcess = 0;
                this._uiProcessOwner = null;
            });
        this._dbus = Gio.DBusExportedObject.wrapJSObject(XML, this);
        this._dbus.export(Gio.DBus.session, PATH);
        this._dbus.emit_signal('CapabilitiesChanged', null);
        this._trayTooltip = new TrayTooltipCompanion();
        this._trayTooltip.enable();
    }

    disable() {
        if (!this._enabled)
            return;
        this._enabled = false;
        this._trayTooltip?.disable();
        this._trayTooltip = null;
        // The Shell disables extensions when it locks, sometimes before the
        // session handler above has run: a counting request then ends on a
        // locked screen, which is not a helper that broke.
        const locked = Main.sessionMode.isLocked;
        for (const [id, request] of [...this._requests]) {
            if (locked && request.countdown)
                this._drop(id, 'session_locked', str('gnome.bridge.screen_locked_after_delay'));
            else
                this._drop(id, 'helper_unavailable', str('gnome.bridge.gnome_extension_disabled'));
        }
        this._hideRecordingFrame();
        this._unwatchClicks();
        this._unwatchPointer();
        this._unbind();
        if (this._ownerSignal)
            this._selection.disconnect(this._ownerSignal);
        if (this._layoutSignal)
            Main.layoutManager.disconnect(this._layoutSignal);
        if (this._sessionSignal)
            Main.sessionMode.disconnect(this._sessionSignal);
        if (this._acceleratorSignal)
            global.display.disconnect(this._acceleratorSignal);
        if (this._clientWatch)
            Gio.bus_unwatch_name(this._clientWatch);
        this._ownerSignal = this._layoutSignal = this._sessionSignal = this._acceleratorSignal = this._clientWatch = 0;
        this._dbus.emit_signal('CapabilitiesChanged', null);
        this._dbus.unexport();
        this._dbus = null;
        this._selection = null;
        this._requests.clear();
    }

    _authenticate(invocation) {
        check(this._enabled && !Main.sessionMode.isLocked, 'helper_unavailable', str('gnome.bridge.gnome_user_session_unavailable'));
        const owner = Gio.DBus.session.call_sync('org.freedesktop.DBus',
            '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetNameOwner',
            new GLib.Variant('(s)', [CLIENT]), new GLib.VariantType('(s)'),
            Gio.DBusCallFlags.NONE, 1000, null).deep_unpack()[0];
        check(owner === invocation.get_sender(), 'bridge_unauthorized', str('gnome.bridge.request_not_from_resident_gnome'));
    }

    async _run(invocation, operation) {
        try {
            this._authenticate(invocation);
            const result = await operation(invocation.get_sender());
            invocation.return_value(new GLib.Variant('(s)', [JSON.stringify(result ?? {})]));
        } catch (error) {
            // Never log exception text from native MIME owners or source names.
            const known = typeof error.bridgeCode === 'string';
            const id = invocation.get_parameters().deep_unpack()[0];
            const request = this._requests.get(id);
            if (typeof id === 'string' && this._requests.get(id)?.sender === invocation.get_sender())
                this._drop(id);
            invocation.return_value(new GLib.Variant('(s)', [JSON.stringify({error: {
                code: known ? error.bridgeCode : 'helper_failed',
                message: known ? error.message : str('gnome.bridge.native_request_failed'),
                details: known ? {} : {api: request?.stage ?? 'control',
                    exceptionType: ['TypeError', 'ReferenceError', 'Error'].includes(error.name) ? error.name : 'native'},
            }})]));
        }
    }

    _new(id, sender) {
        check(/^[0-9a-f-]{36}$/.test(id) && !this._requests.has(id),
            'bridge_protocol', str('gnome.bridge.request_id_invalid_already_use'));
        check(this._requests.size < 2048, 'busy_selecting', str('gnome.bridge.too_many_pending_gnome_bridge'));
        const request = {id, sender, cancellable: new Gio.Cancellable(), data: null};
        request.timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 120000, () => {
            request.timer = 0;
            this._drop(id, 'transfer_timeout', str('gnome.bridge.gnome_source_acquisition_timed_out'));
            return GLib.SOURCE_REMOVE;
        });
        this._requests.set(id, request);
        return request;
    }

    _get(id, sender) {
        const request = this._requests.get(id);
        check(request && request.sender === sender, 'bridge_protocol', str('gnome.bridge.request_id_stale'));
        return request;
    }

    _drop(id, code = 'cancelled', message = str('gnome.bridge.gnome_acquisition_cancelled')) {
        const request = this._requests.get(id);
        if (!request)
            return;
        this._requests.delete(id);
        if (request.timer)
            GLib.source_remove(request.timer);
        request.timer = 0;
        if (request.transferTimer)
            GLib.source_remove(request.transferTimer);
        request.transferTimer = 0;
        request.error = failure(code, message);
        request.cancellable.cancel();
        if (request.selector) {
            // Cancellation settles the promise and destroys our own actors/grab.
            request.selector.cancel();
            request.selector = null;
            this._selector = null;
        }
        if (request.countdown) {
            request.countdown.cancel();
            request.countdown = null;
        }
        request.data = null;
        request.parts = null;
        request.window = null;
        request.actor = null;
        request.windowSnapshot = null;
    }

    _alive(request) {
        if (request.error)
            throw request.error;
        check(this._enabled && this._requests.get(request.id) === request,
            'cancelled', str('gnome.bridge.gnome_request_cancelled'));
    }

    async _layout(cancellable) {
        const state = await new Promise((resolve, reject) => {
            Gio.DBus.session.call('org.gnome.Mutter.DisplayConfig', '/org/gnome/Mutter/DisplayConfig',
                'org.gnome.Mutter.DisplayConfig', 'GetCurrentState', null, null,
                Gio.DBusCallFlags.NONE, 1000, cancellable, (connection, result) => {
                    try { resolve(connection.call_finish(result).deep_unpack()); }
                    catch { reject(failure('capture_geometry', str('gnome.bridge.mutter_display_configuration_unavailable'))); }
                });
        });
        const [serial, physical, logical] = state;
        return Main.layoutManager.monitors.map(monitor => {
            const configured = logical.find(entry => entry[0] === monitor.x && entry[1] === monitor.y);
            check(configured && configured[5].length > 0, 'capture_geometry', str('gnome.bridge.mutter_logical_monitor_metadata_unavailable'));
            const connectors = configured[5].map(spec => spec[0]).sort();
            const modes = connectors.map(connector => {
                const output = physical.find(entry => entry[0][0] === connector);
                const mode = output?.[1].find(entry => entry[6]['is-current']?.deep_unpack());
                check(mode, 'capture_geometry', str('gnome.bridge.mutter_current_native_monitor_mode'));
                return [mode[1], mode[2]];
            });
            return {identity: connectors.join('+'), logical: rectangle(monitor), density: configured[2],
                rotation: configured[3] % 4 * 90, transform: configured[3], physical: modes, serial};
        });
    }

    HelloAsync(_args, invocation) {
        this._run(invocation, () => ({version: 1, shellMajor: Number(Config.PACKAGE_VERSION.split('.')[0]),
            extensionVersion: this.metadata.version, clipboardRevision: this._revision, uiProcessVersion: 1,
            recordingVersion: 3, previewVersion: 1, captureVersion: 2, pointerWatchVersion: 1, bannerDismissVersion: 1}));
    }

    InvalidateCopyAsync(_args, invocation) {
        this._run(invocation, () => { this._copyEpoch++; return {}; });
    }

    RevisionAsync(_args, invocation) {
        this._run(invocation, () => ({clipboardRevision: this._revision}));
    }

    SetUiProcessAsync([pid], invocation) {
        this._run(invocation, sender => {
            this._uiProcess = pid;
            this._uiProcessOwner = sender;
            return {};
        });
    }

    async _prepare(id, action, sender) {
        // Clipboard imports protect their source from an unsent result. Capture
        // uploads preserve earlier links; explicit/local copies use InvalidateCopy.
        if (action === 'clipboard')
            this._copyEpoch++;
        check(SOURCES.includes(action), 'source_unsupported', str('gnome.bridge.unknown_gnome_source_action'));
        const request = this._new(id, sender);
        request.action = action;
        request.stage = 'prepare';
        request.revision = this._revision;
        // Freeze focus and geometry synchronously in the Shell hotkey callback,
        // before display metadata retrieval or native-app acceptance yields.
        if (action === 'window') {
            const window = global.display.focus_window;
            check(window && !this._residentWindow(window, sender),
                'capture_target', str('gnome.bridge.focus_external_application_window_before'));
            const actor = window.get_compositor_private();
            check(actor && !window.minimized, 'capture_target', str('gnome.bridge.focused_external_window_unavailable'));
            request.window = window;
            request.actor = actor;
            request.frame = rectangle(window.get_frame_rect());
            const popups = this._windowPopups(window, sender);
            if (popups.length > 0)
                request.windowSnapshot = this._snapshotWindowActors(actor, popups);
        }
        // The monitor under the pointer, frozen with the request like a window's focus.
        if (action === 'monitor')
            request.monitor = global.display.get_current_monitor();
        request.layout = action === 'clipboard' ? null : await this._layout(request.cancellable);
        this._alive(request);
        if (action === 'monitor')
            check(request.layout[request.monitor], 'capture_target', str('gnome.bridge.pointer_not_over_monitor'));
        return {version: 1, requestId: id};
    }

    // What "the same layout" means for Repeat last region: each monitor's
    // connectors, logical rectangle, scale and rotation, in the Shell's order.
    _layoutKey(layout) {
        return JSON.stringify(layout.map(m => [m.identity, m.logical, m.density, m.rotation]));
    }

    // Shows the countdown for a request and waits for it. A click cancels the
    // request; a drop (Release, lock, disable) ends the countdown through _drop.
    async _countdown(request, seconds, monitor, appearance) {
        check(!request.countdown, 'bridge_protocol', str('gnome.bridge.countdown_already_running_request'));
        const countdown = new CaptureCountdown(seconds, monitor, appearance);
        request.countdown = countdown;
        request.stage = 'countdown';
        const expired = await countdown.finished;
        if (request.countdown === countdown)
            request.countdown = null;
        this._alive(request);
        check(expired, 'cancelled', str('gnome.bridge.capture_countdown_cancelled'));
        check(!Main.sessionMode.isLocked, 'session_locked', str('gnome.bridge.screen_locked_after_delay'));
    }

    // Delayed capture (#1363) for everything but a live region: the countdown
    // alone, before the resident prepares the capture. It freezes no target and
    // reads no pixels.
    CountdownAsync([id, json], invocation) {
        this._run(invocation, async sender => {
            check(json.length <= 4096, 'bridge_protocol', str('gnome.bridge.countdown_options_exceed_control_message'));
            const options = JSON.parse(json);
            check(DELAYS.includes(options.seconds), 'bridge_protocol', str('gnome.bridge.invalid_delay'));
            const request = this._new(id, sender);
            request.action = 'countdown';
            const monitor = Main.layoutManager.monitors[global.display.get_current_monitor()] ?? Main.layoutManager.primaryMonitor;
            check(monitor, 'capture_geometry', str('gnome.bridge.no_enabled_monitor'));
            await this._countdown(request, options.seconds, monitor, options.appearance ?? {});
            this._finish(id);
            return {version: 1, requestId: id};
        });
    }

    async _hotkey(action) {
        const id = GLib.uuid_string_random();
        try {
            const sender = Gio.DBus.session.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus',
                'org.freedesktop.DBus', 'GetNameOwner', new GLib.Variant('(s)', [CLIENT]),
                new GLib.VariantType('(s)'), Gio.DBusCallFlags.NONE, 1000, null).deep_unpack()[0];
            // A selection needs the pointer and keyboard put.gd's open tray menu
            // holds, and must not show that menu (#924).
            if (!['desktop', 'window', 'monitor', 'repeat'].includes(action))
                this._closeTrayMenu(sender);
            // Recording, scroll and UI-opening commands need no frozen capture target; only the key press is relayed.
            if (['record', 'scroll', 'scrolledit', 'uploadfiles', 'uploadencrypted', 'album', 'albumimages', 'shorten'].includes(action)) {
                if (this._enabled)
                    this._dbus.emit_signal('Action', new GLib.Variant('(ss)', [action, id]));
                return;
            }
            try {
                await this._prepare(id, ['edit', 'text', 'copyimage', 'regionencrypted'].includes(action) ? 'region' : action, sender);
            } catch (error) {
                const request = this._requests.get(id);
                if (!request)
                    return;
                request.error = error.bridgeCode ? error : failure('helper_failed', str('gnome.bridge.cannot_freeze_hotkey_source'));
            }
            if (this._enabled && this._requests.has(id))
                this._dbus.emit_signal('Action', new GLib.Variant('(ss)', [action, id]));
        } catch {
            // No resident bridge: binding has no capture or clipboard effect.
            this._drop(id);
        }
    }

    // put.gd's tray menu, drawn by the Shell's AppIndicator host, keeps its grab
    // while the binding runs (it is allowed in POPUP mode, #341) and stays over
    // a selection and in its picture (#924). Close it, as put.gd's own Qt tray
    // menu closes; desktop and window captures keep menus in the picture.
    // Only a menu whose StatusNotifierItem belongs to the resident is closed.
    _closeTrayMenu(sender) {
        const menu = Main.panel?.menuManager?.activeMenu;
        const busName = menu?.isOpen ? menu.sourceActor?._indicator?.busName : null;
        if (typeof busName !== 'string' || !busName)
            return false;
        try {
            if (this._clientPid(busName) !== this._clientPid(sender))
                return false;
        } catch {
            return false;
        }
        // BoxPointer.PopupAnimation.NONE: gone before the selection or freeze.
        menu.close(0);
        return true;
    }

    PrepareAsync([id, action], invocation) {
        this._run(invocation, sender => this._prepare(id, action, sender));
    }

    // The resident, its registered views helper, and every other process it
    // started directly (the Edit & upload editor, the recording helper) own
    // put.gd's windows. Mutter's PID comes from the Wayland socket.
    _residentWindow(window, sender) {
        const pid = window.get_pid();
        const resident = this._clientPid(sender);
        const uiPid = this._uiProcessOwner === sender ? this._uiProcess : 0;
        return pid === resident || (uiPid > 0 && pid === uiPid) || (pid > 0 && this._parentPid(pid) === resident);
    }

    _clientPid(sender) {
        return Gio.DBus.session.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus',
            'org.freedesktop.DBus', 'GetConnectionUnixProcessID', new GLib.Variant('(s)', [sender]),
            new GLib.VariantType('(u)'), Gio.DBusCallFlags.NONE, 1000, null).deep_unpack()[0];
    }

    // Only put.gd's own notifications: verified by live FDO id from the resident,
    // putgd.desktop app identity, or the resident's own PID in FdoNotificationDaemon.
    // Never matches another application's or GNOME Shell's own notifications.
    _isOwnNotification(notification, resolvePid, ownIds) {
        if (!notification)
            return false;
        const fdo = Main.notificationDaemon?._fdoNotificationDaemon;
        if (fdo?._notifications && Array.isArray(ownIds) && ownIds.length > 0) {
            for (const id of ownIds) {
                if (fdo._notifications.get(id) === notification)
                    return true;
            }
        }
        const source = notification.source;
        if (!source)
            return false;
        const appId = source.app?.get_id?.();
        if (appId === 'putgd.desktop' || appId === 'putgd-ui.desktop')
            return true;
        if (fdo?._sourceForPidAndName && resolvePid) {
            const pid = resolvePid();
            if (pid > 0) {
                const prefix = String(pid);
                for (const [key, entry] of fdo._sourceForPidAndName) {
                    if (entry === source && typeof key === 'string' && key.startsWith(prefix)) {
                        const next = key.charCodeAt(prefix.length);
                        if (Number.isNaN(next) || next < 48 || next > 57)
                            return true;
                    }
                }
            }
        }
        return false;
    }

    // Hides put.gd's own on-screen notification banner without destroying the
    // notification, so every notice (including private-text prompts and errors
    // with buttons) stays in GNOME's notification list. Never touches Do Not
    // Disturb or another application's banner. Returns true only when an
    // on-screen banner was actually dismissed.
    _dismissOwnBanners(sender, ownIds = null) {
        const tray = Main.messageTray;
        if (!tray)
            return false;
        let cachedPid = -1;
        const resolvePid = sender ? () => {
            if (cachedPid >= 0)
                return cachedPid;
            try {
                cachedPid = this._clientPid(sender) || 0;
            } catch {
                cachedPid = 0;
            }
            return cachedPid;
        } : null;
        // Acknowledge queued put.gd banners first so hiding the active one cannot
        // immediately pop up another put.gd banner in _updateState().
        if (Array.isArray(tray._notificationQueue) && tray._notificationQueue.length > 0) {
            let changed = false;
            for (const queued of tray._notificationQueue) {
                if (this._isOwnNotification(queued, resolvePid, ownIds)) {
                    queued.acknowledged = true;
                    changed = true;
                }
            }
            if (changed) {
                tray._notificationQueue = tray._notificationQueue.filter(n => !n.acknowledged);
                tray.emit?.('queue-changed');
            }
        }
        const active = tray._notification;
        if (!active || !this._isOwnNotification(active, resolvePid, ownIds))
            return false;
        // State.HIDDEN === 0, State.HIDING === 3 in GNOME Shell's messageTray.js.
        if (!tray._banner && !tray.visible && tray._notificationState === 0)
            return false;
        tray._updateNotificationTimeout?.(0);
        if (tray._notificationState === 3) {
            tray._bannerBin?.remove_all_transitions?.();
        } else if (tray._banner && typeof tray._hideNotification === 'function') {
            tray._pointerInNotification = false;
            tray._hideNotification(false);
        }
        if (tray._banner && tray._notificationState === 3)
            tray._bannerBin?.remove_all_transitions?.();
        return true;
    }

    // Wait for one compositor paint after hiding a visible banner so Shell.Screenshot
    // captures the banner-free stage. Never called when no put.gd banner was on screen.
    async _waitBannerGone(request) {
        if (!global.stage?.connect)
            return;
        await new Promise(resolve => {
            let done = false;
            let paintId = 0, timerId = 0, cancelId = 0;
            const finish = () => {
                if (done)
                    return;
                done = true;
                if (paintId)
                    global.stage.disconnect(paintId);
                if (timerId)
                    GLib.source_remove(timerId);
                if (cancelId && request.cancellable?.disconnect)
                    request.cancellable.disconnect(cancelId);
                resolve();
            };
            paintId = global.stage.connect('after-paint', finish);
            if (request.cancellable?.connect)
                cancelId = request.cancellable.connect(finish);
            timerId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 100, () => {
                timerId = 0;
                finish();
                return GLib.SOURCE_REMOVE;
            });
            global.stage.queue_redraw?.();
        });
        this._alive(request);
    }

    // A live region selection shows at the press, ahead of the resident's two
    // journal saves. It returns only geometry, which Acquire takes up once the
    // operation is durable; no pixels are read here. When it cannot start now,
    // Acquire selects the usual way and reports why.
    PreviewAsync([id, json], invocation) {
        this._run(invocation, sender => {
            const request = this._get(id, sender);
            check(json.length <= 4096, 'bridge_protocol', str('gnome.bridge.region_preview_exceeds_control_message'));
            const options = JSON.parse(json);
            check(options.outcome === undefined || (typeof options.outcome === 'string' && options.outcome.length <= 256),
                'bridge_protocol', str('gnome.bridge.invalid_capture_outcome'));
            check(options.ownNotificationIds === undefined || (Array.isArray(options.ownNotificationIds) &&
                options.ownNotificationIds.length <= 64 &&
                options.ownNotificationIds.every(n => Number.isSafeInteger(n) && n > 0 && n <= 0xffffffff)),
            'bridge_protocol', str('gnome.bridge.invalid_resource_limits'));
            // A request that already failed, in _prepare for example, keeps its error
            // for Acquire to report; throwing here would drop it.
            if (request.error || !this._enabled || request.action !== 'region' || request.started || request.preview || this._selector)
                return {version: 1, requestId: id, shown: false};
            this._dismissOwnBanners(sender, options.ownNotificationIds);
            const selector = new RegionSelector(false, request.layout.map(m => ({x: m.logical[0], y: m.logical[1], width: m.logical[2], height: m.logical[3], density: m.density})), options.outcome ?? '', null, options.appearance ?? {});
            this._selector = request.selector = selector;
            request.stage = 'region-select';
            request.preview = selector.selectAsync().then(selected => ({selected}), error => ({error})).then(result => {
                if (request.selector === selector) {
                    request.selector = null;
                    this._selector = null;
                }
                return result;
            });
            return {version: 1, requestId: id, shown: true};
        });
    }

    AcquireAsync([id, json], invocation) {
        this._run(invocation, async sender => {
            const request = this._get(id, sender);
            check(!request.started, 'bridge_protocol', str('gnome.bridge.source_request_already_been_consumed'));
            this._alive(request);
            request.started = true;
            request.limits = limitsFrom(json);
            if (request.action === 'clipboard')
                return this._clipboard(request);
            return this._capture(request);
        });
    }

    async _capture(request) {
        const limits = request.limits;
        check(JSON.stringify(await this._layout(request.cancellable)) === JSON.stringify(request.layout),
            'display_changed', str('gnome.bridge.display_layout_changed_before_capture'));
        const parts = [];
        const frames = [];
        let total = 0;
        let pixelCount = 0;
        let selection;
        let frozen = null;
        if (request.action === 'window') {
            check(request.window.get_compositor_private() === request.actor && !request.window.minimized &&
                JSON.stringify(rectangle(request.window.get_frame_rect())) === JSON.stringify(request.frame),
            'capture_target', str('gnome.bridge.frozen_window_disappeared'));
            request.stage = 'window-texture';
            const head = request.layout[request.window.get_monitor()];
            check(head, 'display_changed', str('gnome.bridge.focused_window_no_monitor'));
            let texture, grid;
            const snapshot = request.windowSnapshot;
            request.windowSnapshot = null;
            if (snapshot) {
                grid = RegionSelection.outputGrid(this._unionGeometry(snapshot.map(layer => layer.geometry)), head);
                const [width, height] = grid.pixels;
                check(width > 0 && height > 0 && width * height <= limits.imagePixels && width * height * 4 <= limits.imageBytes,
                    'input_excessive', str('gnome.bridge.frozen_window_exceeds_image_limits'));
                texture = this._compositeActors(snapshot, head.density, grid);
            } else {
                const actorGeometry = [request.actor.x, request.actor.y, request.actor.width, request.actor.height];
                const content = request.actor.paint_to_content(null);
                texture = content.get_texture();
                // paint_to_content renders at the ceiled resource scale: on a 1.5x
                // head that is the 2x backing grid (#1049). Resample it, as the
                // stage does, onto the head's output grid, so a window saves the
                // same pixels as a desktop capture of that head.
                const resample = Math.abs(texture.get_width() / Math.ceil(request.actor.width) - head.density) > 1e-6;
                grid = resample ? RegionSelection.outputGrid(actorGeometry, head)
                    : {pixels: [texture.get_width(), texture.get_height()], logical: actorGeometry};
                const [width, height] = grid.pixels;
                check(width > 0 && height > 0 && width * height <= limits.imagePixels && width * height * 4 <= limits.imageBytes,
                    'input_excessive', str('gnome.bridge.frozen_window_exceeds_image_limits'));
                if (resample)
                    texture = this._resample(texture, actorGeometry, head.density, grid);
            }
            const [width, height] = grid.pixels;
            const stream = Gio.MemoryOutputStream.new_resizable();
            request.stage = 'window-encode';
            await Shell.Screenshot.composite_to_stream(texture, 0, 0, width, height, 1, null, 0, 0, 1, stream);
            this._alive(request);
            check(JSON.stringify(rectangle(request.window.get_frame_rect())) === JSON.stringify(request.frame),
                'capture_target', str('gnome.bridge.frozen_window_geometry_changed_during'));
            const data = bytesOf(stream);
            // Actor texture includes the compositor's frame/shadow; use its
            // actual logical extents instead of recapturing the current focus.
            selection = grid.logical;
            frames.push({identity: `window-${request.window.get_stable_sequence()}`, logical: selection,
                native: [0, 0, width, height], density: width / selection[2], rotation: 0, offset: 0, length: data.length});
            parts.push(data);
            total = data.length;
        } else {
            check(request.layout.length > 0, 'capture_geometry', str('gnome.bridge.no_enabled_monitor'));
            const xs = request.layout.map(m => m.logical[0]);
            const ys = request.layout.map(m => m.logical[1]);
            const right = request.layout.map(m => m.logical[0] + m.logical[2]);
            const bottom = request.layout.map(m => m.logical[1] + m.logical[3]);
            selection = [Math.min(...xs), Math.min(...ys), Math.max(...right) - Math.min(...xs), Math.max(...bottom) - Math.min(...ys)];
            const selection0 = selection;
            if (request.action === 'region') {
                let selected;
                if (request.preview) {
                    request.stage = 'region-select';
                    const result = await request.preview;
                    this._alive(request);
                    if (result.error)
                        throw result.error;
                    selected = result.selected;
                    // Pixels must not include another selector that started meanwhile.
                    check(!this._selector, 'busy_selecting', str('gnome.bridge.another_gnome_region_selection_active'));
                } else {
                    check(!this._selector, 'busy_selecting', str('gnome.bridge.another_gnome_region_selection_active'));
                    // Screenshot first (#629): read the whole stage before the
                    // selector opens, so open menus stay in the frame it shows.
                    if (limits.regionMode === 'screenshot_first') {
                        if (this._dismissOwnBanners(request.sender, limits.ownNotificationIds))
                            await this._waitBannerGone(request);
                        request.stage = 'region-freeze';
                        const [content, scale] = await new Shell.Screenshot().screenshot_stage_to_content();
                        this._alive(request);
                        check(content && Number.isFinite(scale) && scale > 0, 'capture_failed', str('gnome.bridge.cannot_freeze_desktop'));
                        frozen = {content, scale, texture: content.get_texture()};
                    } else {
                        this._dismissOwnBanners(request.sender, limits.ownNotificationIds);
                    }
                    const selector = new RegionSelector(false, request.layout.map(m => ({x: m.logical[0], y: m.logical[1], width: m.logical[2], height: m.logical[3], density: frozen ? frozen.scale : m.density})), request.limits.outcome, frozen?.content ?? null, request.limits.appearance ?? {});
                    this._selector = request.selector = selector;
                    request.stage = 'region-select';
                    selected = await selector.selectAsync();
                    request.selector = null;
                    this._selector = null;
                    this._alive(request);
                }
                check(selected, 'cancelled', str('gnome.bridge.gnome_region_selection_cancelled'));
                selection = rectangle(selected);
                // Area first, then the countdown, then the pixels (#1363). Screenshot
                // first never counts down here: its delay ran before the freeze.
                if (limits.delaySeconds && !frozen) {
                    const centre = [selection[0] + selection[2] / 2, selection[1] + selection[3] / 2];
                    const monitors = Main.layoutManager.monitors;
                    const monitor = monitors.find(m => centre[0] >= m.x && centre[0] < m.x + m.width && centre[1] >= m.y && centre[1] < m.y + m.height) ?? monitors[0];
                    await this._countdown(request, limits.delaySeconds, monitor, request.limits.appearance ?? {});
                    check(!this._selector, 'busy_selecting', str('gnome.bridge.another_gnome_region_selection_active'));
                    check(JSON.stringify(await this._layout(request.cancellable)) === JSON.stringify(request.layout),
                        'display_changed', str('gnome.bridge.display_layout_changed_during_delay'));
                    this._alive(request);
                }
            } else if (request.action === 'monitor') {
                selection = request.layout[request.monitor].logical;
            } else if (request.action === 'repeat') {
                // The resident remembered this rectangle with the layout it was chosen on.
                check(limits.area && limits.layoutKey, 'repeat_unavailable', str('gnome.bridge.no_region_to_repeat'));
                check(limits.layoutKey === this._layoutKey(request.layout),
                    'repeat_layout_changed', str('gnome.bridge.monitor_layout_changed_since_last'));
                selection = limits.area;
                check(selection[0] >= selection0[0] && selection[1] >= selection0[1] &&
                    selection[0] + selection[2] <= selection0[0] + selection0[2] && selection[1] + selection[3] <= selection0[1] + selection0[3],
                'capture_geometry', str('gnome.bridge.remembered_region_lies_outside_desktop'));
            }
            // selectAsync removes its actors and modal grab before resolving.
            // Live selection reads only the aligned selected area on each
            // overlapping monitor; Screenshot first cuts that same sub-rectangle
            // from the frozen stage texture, with no second capture.
            const targets = [];
            let estimatedPixels = 0;
            for (const monitor of request.layout) {
                if (!overlaps(selection, monitor.logical))
                    continue;
                if (frozen) {
                    const [baseLeft, baseTop, fullW, fullH] = RegionSelection.textureArea(monitor.logical, frozen.scale,
                        frozen.texture.get_width(), frozen.texture.get_height());
                    check(fullW > 0 && fullH > 0, 'display_changed', str('gnome.bridge.frozen_desktop_does_not_cover'));
                    const area = RegionSelection.captureArea(selection, monitor.logical, fullW, fullH);
                    if (!area)
                        continue;
                    const [pxOffset, pyOffset, pxWidth, pxHeight] = area.pixels;
                    check(pxWidth > 0 && pxHeight > 0, 'display_changed', str('gnome.bridge.frozen_desktop_does_not_cover'));
                    const estimated = pxWidth * pxHeight;
                    check(estimated <= limits.imagePixels - estimatedPixels && estimated * 4 <= limits.imageBytes - estimatedPixels * 4,
                        'input_excessive', str('gnome.bridge.monitor_capture_exceeds_image_limits'));
                    estimatedPixels += estimated;
                    targets.push({monitor, logical: area.logical,
                        textureRect: [baseLeft + pxOffset, baseTop + pyOffset, pxWidth, pxHeight]});
                } else {
                    const [fullW, fullH] = this._monitorCaptureSize(monitor.logical, monitor.density);
                    const area = RegionSelection.captureArea(selection, monitor.logical, fullW, fullH);
                    if (!area)
                        continue;
                    const estimated = area.pixels[2] > 0 && area.pixels[3] > 0
                        ? area.pixels[2] * area.pixels[3]
                        : Math.ceil(area.logical[2] * monitor.density) * Math.ceil(area.logical[3] * monitor.density);
                    check(estimated <= limits.imagePixels - estimatedPixels && estimated * 4 <= limits.imageBytes - estimatedPixels * 4,
                        'input_excessive', str('gnome.bridge.monitor_capture_exceeds_image_limits'));
                    estimatedPixels += estimated;
                    targets.push({monitor, logical: area.logical});
                }
            }
            check(targets.length > 0, 'capture_geometry', str('gnome.bridge.no_enabled_monitor'));
            if (!frozen && this._dismissOwnBanners(request.sender, limits.ownNotificationIds))
                await this._waitBannerGone(request);
            request.stage = 'monitor-capture';
            const jobs = [];
            for (let i = 0; i < targets.length; i++) {
                // On multi-monitor captures, yield once between synchronous GPU
                // grabs so the Shell main thread never blocks longer than one
                // monitor while earlier monitors already PNG-encode off-thread.
                if (i > 0) {
                    await new Promise(resolve => GLib.idle_add(GLib.PRIORITY_DEFAULT_IDLE, () => {
                        resolve();
                        return GLib.SOURCE_REMOVE;
                    }));
                    this._alive(request);
                }
                const target = targets[i];
                const stream = Gio.MemoryOutputStream.new_resizable();
                const task = frozen
                    ? Shell.Screenshot.composite_to_stream(frozen.texture, target.textureRect[0], target.textureRect[1],
                        target.textureRect[2], target.textureRect[3], frozen.scale, null, 0, 0, 1, stream)
                    : new Shell.Screenshot().screenshot_area(target.logical[0], target.logical[1],
                        target.logical[2], target.logical[3], stream);
                task.catch(() => {});
                jobs.push({...target, stream, task});
            }
            const settled = await Promise.allSettled(jobs.map(job => job.task));
            this._alive(request);
            for (const outcome of settled) {
                if (outcome.status === 'rejected')
                    throw outcome.reason;
            }
            for (const job of jobs) {
                const data = bytesOf(job.stream);
                const [pixelWidth, pixelHeight] = this._pngSize(data);
                pixelCount += pixelWidth * pixelHeight;
                check(pixelCount <= limits.imagePixels && pixelCount * 4 <= limits.imageBytes && data.length <= limits.imageBytes - total,
                    'input_excessive', str('gnome.bridge.monitor_frames_exceed_image_limits'));
                frames.push({...job.monitor, logical: job.logical, native: [0, 0, pixelWidth, pixelHeight],
                    density: pixelWidth / job.logical[2], offset: total, length: data.length});
                total += data.length;
                parts.push(data);
            }
        }
        this._alive(request);
        check(JSON.stringify(await this._layout(request.cancellable)) === JSON.stringify(request.layout),
            'display_changed', str('gnome.bridge.display_layout_changed_during_capture'));
        check(total <= limits.imageBytes, 'input_excessive', str('gnome.bridge.capture_png_exceeds_image_limits'));
        request.data = new Uint8Array(total);
        let offset = 0;
        for (const part of parts) {
            request.data.set(part, offset);
            offset += part.length;
        }
        request.metadata = {version: 1, requestId: request.id, mime: 'application/x-putgd-capture', bytes: total, frames, selection};
        // The resident keeps a region's rectangle and this key for Repeat last region.
        if (request.action === 'region')
            request.metadata.layoutKey = this._layoutKey(request.layout);
        request.actor = request.window = null;
        return request.metadata;
    }

    // Wayland xdg_popup surfaces (menus, popovers, submenus, tooltips) and
    // XWayland override-redirect menus/tooltips live in their own MetaWindowActors
    // (#3762). Follow the transient chain through popup types only so separate
    // dialogs, notifications, other apps and put.gd's own windows stay excluded.
    _isPopupWindowType(window) {
        const types = Meta.WindowType;
        if (!types || typeof window?.get_window_type !== 'function')
            return false;
        const type = window.get_window_type();
        return type === types.DROPDOWN_MENU || type === types.POPUP_MENU ||
            type === types.MENU || type === types.TOOLTIP || type === types.COMBO;
    }

    _isWindowPopup(candidate, rootWindow) {
        if (!candidate || candidate === rootWindow || !this._isPopupWindowType(candidate))
            return false;
        if (candidate.minimized || (typeof candidate.is_hidden === 'function' && candidate.is_hidden()))
            return false;
        let current = candidate;
        const seen = new Set([current]);
        for (let depth = 0; depth < 16; depth++) {
            const parent = typeof current.get_transient_for === 'function' ? current.get_transient_for() : null;
            if (!parent)
                break;
            if (parent === rootWindow)
                return true;
            if (seen.has(parent) || !this._isPopupWindowType(parent))
                return false;
            seen.add(parent);
            current = parent;
        }
        // XWayland override-redirect menus and tooltips do not always set
        // WM_TRANSIENT_FOR; match only explicit X11 popup types owned by the
        // captured X11 window's process.
        if (current === candidate &&
            typeof candidate.is_override_redirect === 'function' && candidate.is_override_redirect() &&
            (!Meta.WindowClientType || (typeof candidate.get_client_type === 'function' &&
                candidate.get_client_type() === Meta.WindowClientType.X11 &&
                typeof rootWindow.get_client_type === 'function' &&
                rootWindow.get_client_type() === Meta.WindowClientType.X11))) {
            const rootPid = rootWindow.get_pid();
            if (rootPid > 0 && candidate.get_pid() === rootPid)
                return true;
        }
        return false;
    }

    _windowPopups(rootWindow, sender) {
        const actors = global.get_window_actors?.() ?? [];
        const popups = [];
        for (const actor of actors) {
            if (!actor || actor.is_destroyed?.() || actor.visible === false || actor.mapped === false || actor.opacity === 0)
                continue;
            if (!(Number.isFinite(actor.x) && Number.isFinite(actor.y) &&
                Number.isFinite(actor.width) && Number.isFinite(actor.height) &&
                actor.width > 0 && actor.height > 0))
                continue;
            const window = actor.meta_window;
            if (!this._isWindowPopup(window, rootWindow) || this._residentWindow(window, sender))
                continue;
            popups.push(actor);
        }
        return popups;
    }

    _snapshotWindowActors(parentActor, popupActors) {
        const snap = actor => {
            const content = actor.paint_to_content(null);
            const texture = content?.get_texture();
            if (!texture || texture.get_width() <= 0 || texture.get_height() <= 0)
                return null;
            return {content, texture, geometry: [actor.x, actor.y, actor.width, actor.height]};
        };
        const parent = snap(parentActor);
        if (!parent)
            return null;
        const popups = popupActors.map(snap).filter(Boolean);
        return popups.length > 0 ? [parent, ...popups] : null;
    }

    _unionGeometry(geometries) {
        const minX = Math.min(...geometries.map(g => Math.floor(g[0])));
        const minY = Math.min(...geometries.map(g => Math.floor(g[1])));
        const maxX = Math.max(...geometries.map(g => Math.floor(g[0]) + Math.ceil(g[2])));
        const maxY = Math.max(...geometries.map(g => Math.floor(g[1]) + Math.ceil(g[3])));
        return [minX, minY, maxX - minX, maxY - minY];
    }

    // Draws window snapshots (paint_to_content covers each actor's whole-pixel
    // logical bounds) onto one transparent output grid with linear filtering,
    // the way the stage draws window buffers onto a head.
    _compositeActors(layers, density, {pixels: [pixelWidth, pixelHeight], logical: [gx, gy]}) {
        const context = global.stage.context.get_backend().get_cogl_context();
        const target = Cogl.Texture2D.new_with_size(context, pixelWidth, pixelHeight);
        check(target, 'capture_failed', str('gnome.bridge.cannot_allocate_window_texture'));
        target.set_auto_mipmap(false);
        const framebuffer = Cogl.Offscreen.new_with_texture(target);
        try {
            framebuffer.allocate();
        } catch {
            throw failure('capture_failed', str('gnome.bridge.cannot_allocate_window_framebuffer'));
        }
        framebuffer.clear4f(Cogl.BufferBit.COLOR, 0, 0, 0, 0);
        framebuffer.orthographic(0, 0, pixelWidth, pixelHeight, 0, 1);
        for (const {texture, geometry: [x, y, width, height]} of layers) {
            const pipeline = Cogl.Pipeline.new(context);
            pipeline.set_layer_texture(0, texture);
            pipeline.set_layer_filters(0, Cogl.PipelineFilter.LINEAR, Cogl.PipelineFilter.LINEAR);
            pipeline.set_layer_wrap_mode(0, Cogl.PipelineWrapMode.CLAMP_TO_EDGE);
            const left = (Math.floor(x) - gx) * density, top = (Math.floor(y) - gy) * density;
            framebuffer.draw_textured_rectangle(pipeline, left, top,
                left + Math.ceil(width) * density, top + Math.ceil(height) * density, 0, 0, 1, 1);
        }
        framebuffer.finish();
        return target;
    }

    _resample(texture, geometry, density, grid) {
        return this._compositeActors([{texture, geometry}], density, grid);
    }

    _monitorCaptureSize([x, y, width, height], density) {
        if (global.stage?.get_capture_final_size) {
            const [ok, fullW, fullH] = global.stage.get_capture_final_size(new Mtk.Rectangle({x, y, width, height}));
            if (ok && fullW > 0 && fullH > 0)
                return [fullW, fullH];
        }
        return [Math.round(width * density), Math.round(height * density)];
    }

    _pngSize(data) {
        check(data.length >= 24 && data[0] === 137 && data[1] === 80 && data[2] === 78 && data[3] === 71,
            'bridge_protocol', str('gnome.bridge.shell_returned_invalid_png'));
        const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
        return [view.getUint32(16), view.getUint32(20)];
    }

    async _clipboard(request) {
        check(request.revision === this._revision, 'clipboard_changed', str('gnome.bridge.clipboard_changed_before_source_acquisition'));
        const offered = this._selection.get_mimetypes(Meta.SelectionType.SELECTION_CLIPBOARD) ?? [];
        const candidates = [];
        if (offered.includes('text/uri-list'))
            candidates.push('text/uri-list');
        const images = offered.filter(m => m.startsWith('image/') && request.limits.imageMimes?.includes(m));
        images.sort((a, b) => Number(b === 'image/png') - Number(a === 'image/png'));
        candidates.push(...images);
        for (const mime of ['text/plain;charset=utf-8', 'UTF8_STRING', 'text/plain']) {
            if (offered.includes(mime))
                candidates.push(mime);
        }
        check(candidates.length > 0, 'source_unsupported', str('gnome.bridge.clipboard_no_supported_content'));
        for (const mime of candidates) {
            const bound = mime.startsWith('image/') ? request.limits.imageBytes : request.limits.textBytes;
            const stream = Gio.MemoryOutputStream.new_resizable();
            // Read bound+1: reaching it proves an excessive offer without an
            // unlimited allocation or a silently truncated accepted payload.
            await new Promise((resolve, reject) => {
                request.transferTimer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 5000, () => {
                    request.transferTimer = 0;
                    request.cancellable.cancel();
                    reject(failure('transfer_timeout', str('gnome.bridge.clipboard_owner_deadline')));
                    return GLib.SOURCE_REMOVE;
                });
                request.stage = 'clipboard-transfer';
                this._selection.transfer_async(Meta.SelectionType.SELECTION_CLIPBOARD, mime, bound + 1,
                    stream, request.cancellable, (selection, result) => {
                        if (request.transferTimer)
                            GLib.source_remove(request.transferTimer);
                        request.transferTimer = 0;
                        try {
                            selection.transfer_finish(result);
                            resolve();
                        } catch {
                            reject(failure('transfer_timeout', str('gnome.bridge.clipboard_owner_incomplete')));
                        }
                    });
            });
            this._alive(request);
            check(request.revision === this._revision, 'clipboard_changed', str('gnome.bridge.clipboard_owner_changed_during_source'));
            const data = bytesOf(stream);
            check(data.length <= bound, 'input_excessive', str('gnome.bridge.clipboard_offer_exceeds_resource_limits'));
            if (mime === 'text/uri-list') {
                const text = new TextDecoder().decode(data);
                const uris = text.split(/\r?\n/).map(s => s.trim()).filter(s => s && !s.startsWith('#'));
                // Remote-only URI offers fall through to the owner's actual
                // image/text representation; mixed lists remain a batch error.
                if (!uris.some(uri => uri.startsWith('file:')))
                    continue;
                check(uris.length <= request.limits.maxFiles, 'input_excessive', str('gnome.bridge.clipboard_file_offer_exceeds_file'));
            }
            if (data.length === 0)
                continue;
            request.data = data;
            request.metadata = {version: 1, requestId: request.id, mime, bytes: data.length};
            return request.metadata;
        }
        throw failure('source_unsupported', str('gnome.bridge.clipboard_no_usable_content'));
    }

    ReadAsync([id, offset, maximum], invocation) {
        this._run(invocation, sender => {
            const request = this._get(id, sender);
            check(request.data && maximum > 0 && maximum <= CHUNK && offset < request.data.length,
                'bridge_protocol', str('gnome.bridge.transfer_offset_chunk_size_invalid'));
            return {version: 1, requestId: id, offset,
                data: GLib.base64_encode(request.data.subarray(offset, Math.min(offset + maximum, request.data.length)))};
        });
    }

    ReleaseAsync([id], invocation) {
        this._run(invocation, sender => {
            this._get(id, sender);
            this._drop(id);
            return {};
        });
    }

    BeginCopyAsync([id, mime, length], invocation) {
        this._run(invocation, sender => {
            check(['image/png', 'text/plain;charset=utf-8', 'text/uri-list'].includes(mime),
                'source_unsupported', str('gnome.bridge.unsupported_clipboard_result_mime'));
            check(length > 0 && length <= 1099511627776, 'input_excessive', str('gnome.bridge.clipboard_result_exceeds_bridge_limits'));
            const request = this._new(id, sender);
            request.mime = mime;
            request.copyEpoch = ++this._copyEpoch;
            request.revision = this._revision;
            request.expected = length;
            request.parts = [];
            request.received = 0;
            return {};
        });
    }

    WriteCopyAsync([id, offset, encoded], invocation) {
        this._run(invocation, sender => {
            const request = this._get(id, sender);
            check(request.parts && encoded.length <= 4 * Math.ceil(CHUNK / 3) && /^[A-Za-z0-9+/]*={0,2}$/.test(encoded),
                'bridge_protocol', str('gnome.bridge.clipboard_result_chunk_invalid'));
            const data = GLib.base64_decode(encoded);
            check(data.length > 0 && data.length <= CHUNK && GLib.base64_encode(data) === encoded &&
                offset === request.received && data.length <= request.expected - request.received,
            'bridge_protocol', str('gnome.bridge.clipboard_result_transfer_offset_invalid'));
            request.parts.push(data);
            request.received += data.length;
            return {};
        });
    }

    CommitCopyAsync([id], invocation) {
        this._run(invocation, sender => {
            const request = this._get(id, sender);
            check(request.parts && request.received === request.expected, 'bridge_protocol', str('gnome.bridge.clipboard_result_transfer_incomplete'));
            check(request.copyEpoch === this._copyEpoch && request.revision === this._revision,
                'copy_suppressed', str('gnome.bridge.result_copy_superseded'));
            const data = new Uint8Array(request.expected);
            let offset = 0;
            for (const part of request.parts) {
                data.set(part, offset);
                offset += part.length;
            }
            request.stage = 'clipboard-own';
            St.Clipboard.get_default().set_content(St.ClipboardType.CLIPBOARD, request.mime, new GLib.Bytes(data));
            request.parts = null;
            return {clipboardRevision: this._revision};
        });
    }

    // Screen recording: the resident asks for a rectangle before the helper
    // starts the Mutter stream, so the region is chosen with the same selector
    // as screenshots. Release(id) cancels it.
    SelectAreaAsync([selection], invocation) {
        this._run(invocation, async sender => {
            check(!this._selector, 'busy_selecting', str('gnome.bridge.another_gnome_region_selection_active'));
            check(selection.length <= 4096, 'bridge_protocol', str('gnome.bridge.invalid_region_appearance'));
            const options = selection.startsWith('{') ? JSON.parse(selection) : {id: selection};
            const id = options.id;
            const request = this._new(id, sender);
            try {
                request.action = 'select';
                request.stage = 'region-select';
                const selector = new RegionSelector(true, null, '', null, options.appearance ?? {});
                this._selector = request.selector = selector;
                const selected = await selector.selectAsync();
                request.selector = null;
                this._selector = null;
                this._alive(request);
                check(selected, 'cancelled', str('gnome.bridge.gnome_region_selection_cancelled'));
                this._finish(id);
                return {version: 1, requestId: id, rect: rectangle(selected)};
            } finally {
                // _run receives the JSON envelope, not this decoded request ID.
                // Release a revoked grab or failed selector immediately as well.
                this._drop(id);
            }
        });
    }

    _finish(id) {
        const request = this._requests.get(id);
        if (request?.timer)
            GLib.source_remove(request.timer);
        this._requests.delete(id);
    }

    _parentPid(pid) {
        try {
            const [, bytes] = GLib.file_get_contents(`/proc/${pid}/stat`);
            const text = new TextDecoder().decode(bytes);
            // "pid (comm) state ppid ...": comm may hold spaces and parentheses.
            return Number(text.slice(text.lastIndexOf(')') + 2).split(' ')[1]);
        } catch {
            return 0;
        }
    }

    // Only a control bar owned by a direct child of the authenticated resident,
    // and never a window Mutter has already unmanaged: its actor is still
    // listed while it fades out.
    // The resident names the bar's window (`marker`, the title its helper gave it), so the bar is found by
    // what the resident says, never by words of this extension's own.
    _recordingBar(sender, pid, marker) {
        const resident = this._clientPid(sender);
        const bars = global.get_window_actors().filter(actor => !actor.is_destroyed()).map(actor => actor.meta_window).filter(window =>
            window && window.get_title() === marker && (!pid || window.get_pid() === pid) &&
            this._parentPid(window.get_pid()) === resident);
        return bars.length === 1 ? bars[0] : null;
    }

    // `current` throws once the frame has been hidden or the extension
    // disabled: the resident answers "ready" before the bar is placed, so a
    // cancel, a quit or a killed helper can arrive during any wait below.
    async _placeRecordingBar(sender, pid, marker, rect, current, scroll = false) {
        const pause = ms => new Promise(resolve => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
            resolve();
            return GLib.SOURCE_REMOVE;
        }));
        const none = {placed: false, outside: false};
        let window = this._recordingBar(sender, pid, marker);
        // Qt maps the bar a frame after the helper shows it.
        for (let waited = 0; !window && waited < 2000; waited += 50) {
            await pause(50);
            current();
            window = this._recordingBar(sender, pid, marker);
        }
        if (!window)
            return none;
        // Watched from here on, before the first wait; a bar that is already
        // followed keeps its watch.
        const followed = this._barFollow?.bar.window === window && this._barFollow.bar.live ? this._barFollow : null;
        const bar = followed?.bar ?? new BarWindow(window);
        try {
            // Mutter places a new window when it is first shown and would undo an
            // earlier move: wait until it is shown, then confirm the position stays.
            for (let waited = 0; bar.live && window.is_hidden() && waited < 1000; waited += 50) {
                await pause(50);
                current();
            }
            if (!bar.live)
                return none;
            const areas = Main.layoutManager.monitors.map((_monitor, index) => rectangle(Main.layoutManager.getWorkAreaForMonitor(index)));
            // A later state of the same frame keeps the first decision, so a bar
            // that had to sit inside stays in the corner as its handle.
            const earlier = followed?.rect.every((v, i) => v === rect[i]) ? followed : null;
            // The helper can resize its bar during the waits below, so its place follows from its size now (#2965).
            const place = () => {
                const frame = window.get_frame_rect();
                return followedPlacement(earlier, rect, [frame.width, frame.height], areas);
            };
            let target = place(), actual = null;
            if (!window.is_above())
                window.make_above();
            for (let attempt = 0; attempt < 5; attempt++) {
                window.move_frame(true, target.rect[0], target.rect[1]);
                await pause(100);
                current();
                if (!bar.live)
                    return none;
                target = place();
                actual = rectangle(window.get_frame_rect());
                if (actual[0] === target.rect[0] && actual[1] === target.rect[1])
                    break;
            }
            this._followRecordingBar(bar, rect, earlier ? earlier.outside : target.outside, scroll);
            return {placed: true, outside: !overlaps(actual, rect), rect: actual};
        } finally {
            if (this._barFollow?.bar !== bar)
                bar.release();
        }
    }

    // The helper resizes its bar when the state changes (wider while recording,
    // a handle when it has to sit inside); place it again on every size change
    // so it never runs past its monitor and the dim strips keep its hole.
    _followRecordingBar(bar, rect, outside, scroll = false) {
        if (this._barFollow?.bar.window !== bar.window || !this._barFollow.bar.live) {
            this._unfollowRecordingBar();
            const follow = this._barFollow = {bar};
            bar.connect('size-changed', () => this._replaceRecordingBar());
            follow.grab = global.display.connect('grab-op-end', (_display, window) => this._recordingBarDropped(follow, window));
            bar.onGone = () => {
                if (this._barFollow !== follow)
                    return;
                this._unfollowFocus(follow);
                this._recordingFrame?.moveBar(null);
                // put.gd can hide its bar and show it again. That opens a new window, which Mutter
                // puts in the middle of the screen, on the recorded area (#2896). `map` comes
                // before the window is first painted, so it is only ever seen in its place.
                follow.map = global.window_manager.connect('map', (_wm, actor) => this._recordingBarBack(follow, actor.meta_window));
            };
        }
        if (!this._barFollow.rect?.every((v, i) => v === rect[i]))
            this._barFollow.spot = null;
        Object.assign(this._barFollow, {rect, outside, scroll});
        if (scroll && !this._barFollow.focus) {
            const follow = this._barFollow;
            follow.focus = global.display.connect('notify::focus-window', () => this._giveFocusBack(follow));
            this._giveFocusBack(follow);
        }
    }

    _recordingBarBack(follow, window) {
        if (this._barFollow !== follow || window.get_title() !== follow.bar.title || window.get_pid() !== follow.bar.pid)
            return;
        this._followRecordingBar(new BarWindow(window), follow.rect, follow.outside, follow.scroll);
        this._barFollow.spot = follow.spot;
        if (!window.is_above())
            window.make_above();
        this._replaceRecordingBar();
    }

    // A scroll capture's bar never keeps the keyboard focus (#1515's
    // acceptance): Mutter gives a window the focus when it is first shown and
    // when it is clicked, and End, Home or Page Down then went to the bar, which
    // takes no key, instead of the page being captured. The window used before
    // it gets the focus back, once no mouse button is held: a press on Done or
    // Cancel ends as a click.
    _giveFocusBack(follow) {
        if (this._barFollow !== follow || !follow.bar.live || global.display.focus_window !== follow.bar.window)
            return;
        const [, , mods] = global.get_pointer();
        const {BUTTON1_MASK, BUTTON2_MASK, BUTTON3_MASK} = Clutter.ModifierType;
        if (mods & (BUTTON1_MASK | BUTTON2_MASK | BUTTON3_MASK)) {
            follow.focusWait ||= GLib.timeout_add(GLib.PRIORITY_DEFAULT, FOCUS_WAIT_MS, () => {
                follow.focusWait = 0;
                this._giveFocusBack(follow);
                return GLib.SOURCE_REMOVE;
            });
            return;
        }
        // Listed now, so every window in it is still managed.
        const before = global.display.get_tab_list(Meta.TabList.NORMAL_ALL, null).find(window => window !== follow.bar.window && !window.minimized);
        before?.focus(global.get_current_time());
    }

    _unfollowFocus(follow) {
        if (follow.focus)
            global.display.disconnect(follow.focus);
        if (follow.focusWait)
            GLib.source_remove(follow.focusWait);
        follow.focus = follow.focusWait = 0;
    }

    _followedTarget(follow, frame) {
        const areas = Main.layoutManager.monitors.map((_monitor, index) => rectangle(Main.layoutManager.getWorkAreaForMonitor(index)));
        return followedPlacement(follow, follow.rect, [frame.width, frame.height], areas);
    }

    // Someone moved the bar (Super and drag, or the keyboard): that is its place from now on.
    _recordingBarDropped(follow, window) {
        if (this._barFollow !== follow || !follow.bar.live || window !== follow.bar.window)
            return;
        const frame = window.get_frame_rect();
        const [x, y] = this._followedTarget(follow, frame).rect;
        if (frame.x === x && frame.y === y)
            return;
        follow.spot = rectangle(frame);
        this._replaceRecordingBar();
    }

    _replaceRecordingBar() {
        const follow = this._barFollow;
        if (!follow || !follow.bar.live || !this._enabled)
            return;
        const window = follow.bar.window;
        const frame = window.get_frame_rect();
        const target = this._followedTarget(follow, frame);
        if (frame.x !== target.rect[0] || frame.y !== target.rect[1])
            window.move_frame(true, target.rect[0], target.rect[1]);
        this._recordingFrame?.moveBar(target.rect);
    }

    _unfollowRecordingBar() {
        if (this._barFollow)
            this._unfollowFocus(this._barFollow);
        if (this._barFollow?.map)
            global.window_manager.disconnect(this._barFollow.map);
        if (this._barFollow?.grab)
            global.display.disconnect(this._barFollow.grab);
        this._barFollow?.bar.release();
        this._barFollow = null;
    }

    ShowRecordingFrameAsync([json], invocation) {
        this._run(invocation, async sender => {
            check(json.length <= 4096, 'bridge_protocol', str('gnome.bridge.recording_frame_exceeds_control_message'));
            const frame = JSON.parse(json);
            const rect = frame.rect;
            check(Array.isArray(rect) && rect.length === 4 && rect.every(Number.isSafeInteger) && rect[2] > 0 && rect[3] > 0 &&
                RECORDING_STATES.includes(frame.state) && RECORDING_KINDS.includes(frame.kind) &&
                (frame.pid === undefined || (Number.isSafeInteger(frame.pid) && frame.pid >= 0)) &&
                (frame.beat === undefined || typeof frame.beat === 'boolean') &&
                (frame.bar === undefined || (typeof frame.bar === 'string' && frame.bar.length > 0 && frame.bar.length <= 256)),
            'bridge_protocol', str('gnome.bridge.invalid_recording_frame'));
            // HideRecordingFrame, a lock, a vanished resident and disable() all end
            // a placement that is still waiting: it must not move the bar or
            // bring the frame and its beat back after they were taken down.
            const epoch = this._frameEpoch;
            const scroll = frame.beat === true;
            const bar = await this._placeRecordingBar(sender, frame.pid || 0, frame.bar ?? LEGACY_RECORDING_BAR_TITLE, rect, () => {
                check(this._enabled, 'helper_unavailable', str('gnome.bridge.gnome_extension_disabled'));
                check(epoch === this._frameEpoch, 'cancelled', str('gnome.bridge.recording_frame_hidden_while_bar'));
            }, scroll);  // `beat` comes only with a scroll capture's frame (GnomeAdapter)
            check(this._enabled && !Main.sessionMode.isLocked, 'helper_unavailable', str('gnome.bridge.gnome_user_session_unavailable'));
            this._recordingFrame ??= new RecordingFrame();
            this._recordingFrame.show(rect, frame.kind, !scroll || frame.state !== 'ready', bar.placed ? bar.rect : null, scroll);
            return {version: 1, bar};
        });
    }

    // Recording protocol 2: the windows a recording can follow, for Mutter's
    // RecordWindow (window-id). The focused one is `active`; put.gd's own
    // windows (the resident and the processes it started) are left out, and
    // activeExcluded says the focused window was one of them.
    RecordingWindowsAsync(_args, invocation) {
        this._run(invocation, sender => {
            const focus = global.display.focus_window;
            const tracker = Shell.WindowTracker.get_default();
            let activeExcluded = false;
            const windows = [];
            for (const window of global.display.get_tab_list(Meta.TabList.NORMAL_ALL, null)) {
                if (this._residentWindow(window, sender)) {
                    activeExcluded ||= window === focus;
                    continue;
                }
                windows.push({identity: String(window.get_id()), title: window.get_title() ?? '',
                    appId: tracker.get_window_app(window)?.get_id() ?? window.get_wm_class() ?? '',
                    rect: rectangle(window.get_frame_rect()), active: window === focus, minimized: window.minimized});
            }
            return {version: 1, windows, activeExcluded};
        });
    }

    // Recording protocol 3 (#1364): pointer button presses while a recording
    // draws click highlights. Mutter hands a press over a client window to the
    // client before a Shell actor or an extension's event filter sees it, but
    // it stamps the window's user time first, inside the same event, so the
    // press is read from Clutter's current event there. A key press stamps the
    // user time too and is told apart by the event's type. Presses on the
    // Shell's own actors arrive on the stage. Nothing is grabbed or consumed.
    // Only the resident that asked hears them: the signal goes to its unique
    // bus name, never to the whole session bus.
    WatchClicksAsync(_args, invocation) {
        this._run(invocation, sender => {
            this._unwatchClicks();
            this._watchClicks(sender);
            return {version: 1};
        });
    }

    UnwatchClicksAsync(_args, invocation) {
        this._run(invocation, () => {
            this._unwatchClicks();
            return {};
        });
    }

    _watchClicks(sender) {
        const clicks = {windows: new Map(), lastTime: -1, lastButton: 0};
        const emit = (event, window) => {
            const button = event.get_button();
            if (button < 1 || button > 3)
                return;
            // Both hooks can see one press on a Shell-drawn window decoration.
            const time = event.get_time();
            if (time === clicks.lastTime && button === clicks.lastButton)
                return;
            clicks.lastTime = time;
            clicks.lastButton = button;
            const [x, y] = event.get_coords();
            const click = {x: Math.round(x), y: Math.round(y), button};
            if (window)
                click.window = {identity: String(window.get_id()), rect: rectangle(window.get_frame_rect())};
            Gio.DBus.session.emit_signal(sender, PATH, IFACE, 'Click', new GLib.Variant('(s)', [JSON.stringify(click)]));
        };
        const watch = window => {
            if (!window || clicks.windows.has(window))
                return;
            clicks.windows.set(window, [
                window.connect('notify::user-time', () => {
                    const event = Clutter.get_current_event();
                    if (event && event.type() === Clutter.EventType.BUTTON_PRESS)
                        emit(event, window);
                }),
                window.connect('unmanaged', () => {
                    for (const id of clicks.windows.get(window) ?? [])
                        window.disconnect(id);
                    clicks.windows.delete(window);
                }),
            ]);
        };
        for (const actor of global.get_window_actors())
            watch(actor.meta_window);
        clicks.created = global.display.connect('window-created', (_display, window) => watch(window));
        clicks.stage = global.stage.connect('captured-event', (_actor, event) => {
            if (event.type() === Clutter.EventType.BUTTON_PRESS)
                emit(event, null);
            return Clutter.EVENT_PROPAGATE;
        });
        this._clicks = clicks;
    }

    // A scroll capture's auto-scroll (#1531, extension version 24): where the
    // pointer moves, for as long as the resident asks. The Shell sees the
    // pointer everywhere; the helper sees it only on its bar's window, so a
    // hand that moves while the helper's pointer is in the page for a wheel
    // step went unseen until the helper had pulled the pointer back. Mutter's
    // cursor tracker says when the position changes (no event handler on the
    // stage); each change is sent with the monotonic time in milliseconds, the
    // helper's clock, and the helper tells its own motions from the hand's.
    // It is never on while a person scrolls: nothing is injected then.
    WatchPointerAsync(_args, invocation) {
        this._run(invocation, sender => {
            this._unwatchPointer();
            const tracker = global.backend.get_cursor_tracker();
            const emit = () => {
                const [x, y] = global.get_pointer();
                Gio.DBus.session.emit_signal(sender, PATH, IFACE, 'Pointer',
                    new GLib.Variant('(s)', [JSON.stringify({x, y, t: Math.floor(GLib.get_monotonic_time() / 1000)})]));
            };
            this._pointer = {tracker, signal: tracker.connect('position-invalidated', emit)};
            // Where it is now: the resident knows the watch is on.
            emit();
            return {version: 1};
        });
    }

    UnwatchPointerAsync(_args, invocation) {
        this._run(invocation, () => {
            this._unwatchPointer();
            return {};
        });
    }

    _unwatchPointer() {
        const pointer = this._pointer;
        if (!pointer)
            return;
        this._pointer = null;
        pointer.tracker.disconnect(pointer.signal);
    }

    _unwatchClicks() {
        const clicks = this._clicks;
        if (!clicks)
            return;
        this._clicks = null;
        global.display.disconnect(clicks.created);
        global.stage.disconnect(clicks.stage);
        for (const [window, ids] of clicks.windows) {
            for (const id of ids)
                window.disconnect(id);
        }
        clicks.windows.clear();
    }

    HideRecordingFrameAsync(_args, invocation) {
        this._run(invocation, () => {
            this._hideRecordingFrame();
            return {};
        });
    }

    _hideRecordingFrame() {
        this._frameEpoch = (this._frameEpoch ?? 0) + 1;
        this._unfollowRecordingBar();
        this._recordingFrame?.destroy();
        this._recordingFrame = null;
    }

    _unbind() {
        for (const id of this._bindings.keys()) {
            Main.wm.allowKeybinding(Meta.external_binding_name_for_action(id), Shell.ActionMode.NONE);
            global.display.ungrab_accelerator(id);
        }
        this._bindings.clear();
    }

    BindAsync([json], invocation) {
        this._run(invocation, () => {
            check(json.length <= 16384, 'bridge_protocol', str('gnome.bridge.shortcut_configuration_exceeds_control_message'));
            const requested = JSON.parse(json);
            this._unbind();
            const bindings = {};
            for (const action of ACTIONS) {
                const entry = requested[action] ?? {};
                const status = {requested: String(entry.requested ?? ''), bound: false};
                if (!status.requested) {
                    status.error = 'disabled';
                } else if (!entry.accelerator || entry.accelerator.length > 256) {
                    status.error = 'shortcut_unsupported';
                } else {
                    const id = global.display.grab_accelerator(entry.accelerator, Meta.KeyBindingFlags.IGNORE_AUTOREPEAT);
                    if (id === Meta.KeyBindingAction.NONE) {
                        status.error = 'shortcut_conflict';
                    } else {
                        this._bindings.set(id, action);
                        // POPUP and OVERVIEW too: an open Shell menu (such as
                        // the tray menu, #341) or the Activities overview
                        // (#3765) must not swallow a capture shortcut.
                        Main.wm.allowKeybinding(Meta.external_binding_name_for_action(id),
                            Shell.ActionMode.NORMAL | Shell.ActionMode.POPUP | Shell.ActionMode.OVERVIEW);
                        status.bound = true;
                        status.actual = status.requested;
                    }
                }
                bindings[action] = status;
            }
            return {bindings};
        });
    }
}
