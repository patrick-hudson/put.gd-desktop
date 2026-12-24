// Native Shell APIs are fixtures here: this suite proves extension ownership
// and locked-screen capture refusal, never graphical acceptance.
// Run with GNOME's own interpreter: gjs -m this-file extension-source-path strings-js-path.
import FileIO from 'gi://Gio';

function equal(actual, expected) {
    if (actual !== expected)
        throw new Error(`Expected ${String(expected)}, received ${String(actual)}`);
}
function deepEqual(actual, expected) {
    equal(JSON.stringify(actual), JSON.stringify(expected));
}
async function rejects(promise, predicate) {
    try {
        await promise;
    } catch (error) {
        if (predicate(error))
            return;
        throw error;
    }
    throw new Error('Expected the operation to reject');
}
const assert = {equal, deepEqual, rejects};
if (ARGV.length !== 2)
    throw new Error('Supply the production GNOME extension source path and the strings.js the build generated beside it');
const {str} = await import(FileIO.File.new_for_path(ARGV[1]).get_uri());
const [loaded, contents] = FileIO.File.new_for_path(ARGV[0]).load_contents(null);
if (!loaded)
    throw new Error('Could not read extension source');

const source = new TextDecoder('utf-8', {fatal: true}).decode(contents)
    .replace(/^import .*;$/gm, '')
    .replace('export default class PutgdExtension', 'globalThis.PutgdExtension = class PutgdExtension')
    .replace('const RegionSelection = ', 'globalThis.RegionSelection = ')
    .replace('const RegionSelector = ', 'globalThis.RegionSelector = ');
const resident = ':1.50';
const residentPid = 1000;
const helperPid = 2000;
let timerSerial = 0, signalSerial = 10;
const timers = new Map();
class Widget {
    constructor(p = {}) {Object.assign(this, {visible: true, text: ''}, p); this._c = []; this._s = new Map();}
    connect(n, fn) {const sid = ++signalSerial; this._s.set(sid, [n, fn]); return sid;}
    disconnect(sid) {this._s.delete(sid);}
    add_child(c) {this._c.push(c);}
    set_text(t) {this.text = t;}
    set_size(w, h) {this.width = w; this.height = h;}
    set_position(x, y) {this.x = x; this.y = y;}
    get_preferred_width() {return [40, Math.max(40, this.text.length * 7)];}
    get_preferred_height() {return [24, 24];}
    get_preferred_size() {return [0, 0, 80, 40];}
    destroy() {this._s.clear();}
}
const context = {
    Clutter: {EVENT_PROPAGATE: 0, AnimationMode: {EASE_OUT_QUAD: 2}, BUTTON_PRIMARY: 1, EventType: {BUTTON_PRESS: 1, BUTTON_RELEASE: 2}, ModifierType: {BUTTON1_MASK: 256, BUTTON2_MASK: 512, BUTTON3_MASK: 1024}},
    Gio: {_promisify() {}, Cancellable: class {cancel() {}}, DBusCallFlags: {NONE: 0},
        DBus: {session: {call_sync(_service, _path, _iface, method) {
            return {deep_unpack: () => [method === 'GetNameOwner' ? resident : residentPid]};
        }}}},
    GLib: {Variant: class {constructor(_type, value) {this.value = value;}}, VariantType: class {},
        SOURCE_REMOVE: false, SOURCE_CONTINUE: true, PRIORITY_DEFAULT: 0, PRIORITY_DEFAULT_IDLE: 200,
        idle_add(_prio, fn) {const id = ++timerSerial; timers.set(id, {delay: 0, fn}); return id;},
        timeout_add(_prio, delay, fn) {const id = ++timerSerial; timers.set(id, {delay, fn}); return id;},
        source_remove(id) {timers.delete(id); return true;}},
    Mtk: {Rectangle: class {constructor(p = {}) {Object.assign(this, p);}}},
    Shell: {Screenshot: class {}}, GObject: {registerClass: cls => cls},
    St: {Widget, BoxLayout: class extends Widget {}, Label: class extends Widget {}},
    Extension: class {},
    Main: {sessionMode: new Widget({isLocked: false}), panel: new Widget({height: 32}), uiGroup: new Widget(), layoutManager: null},
    global: {display: new Widget({focus_window: null, get_current_monitor: () => 1})},
    Meta: {TabList: {NORMAL_ALL: 2}},
};
const {Clutter, Gio, GLib, Mtk, Shell, GObject, St, Extension, Main, global, Meta} = context;
eval(source);
context.PutgdExtension = globalThis.PutgdExtension;

function fixture() {
    const extension = new context.PutgdExtension();
    Object.assign(extension, {_enabled: true, _requests: new Map(), _copyEpoch: 0, _revision: 1,
        _uiProcess: 0, _uiProcessOwner: null});
    let layouts = 0;
    extension._layout = async () => {layouts++; return [];};
    return {extension, layouts: () => layouts};
}
function focused(pid) {
    const actor = {};
    return {get_pid: () => pid, get_compositor_private: () => actor, minimized: false,
        get_frame_rect: () => ({x: 10, y: 20, width: 30, height: 40})};
}
function register(extension, pid, sender = resident) {
    return new Promise(resolve => extension.SetUiProcessAsync([pid], {
        get_sender: () => sender, get_parameters: () => ({deep_unpack: () => [pid]}),
        return_value: value => resolve(JSON.parse(value.value[0])),
    }));
}
function bridge(extension, method, parameters, sender = resident) {
    return new Promise(resolve => extension[method](parameters, {
        get_sender: () => sender, get_parameters: () => ({deep_unpack: () => parameters}),
        return_value: value => resolve(JSON.parse(value.value[0])),
    }));
}
async function flush() {for (let i = 0; i < 40; i++) await Promise.resolve();}
function tick(delay) {
    for (const [tid, entry] of [...timers]) {
        if (entry.delay === delay) {
            timers.delete(tid);
            if (entry.fn() === GLib.SOURCE_CONTINUE) timers.set(tid, entry);
        }
    }
}
let serial = 0;
const id = () => `00000000-0000-0000-0000-${String(++serial).padStart(12, '0')}`;

// 1. Resident & registered helper windows rejected before layout; foreign caller cannot replace helper identity.
const own = fixture();
context.global.display.focus_window = focused(residentPid);
await assert.rejects(own.extension._prepare(id(), 'window', resident), e => e.bridgeCode === 'capture_target');
assert.equal(own.layouts(), 0);
print('PASS resident PID rejection before layout');

const helper = fixture();
assert.deepEqual(await register(helper.extension, helperPid), {});
context.global.display.focus_window = focused(helperPid);
await assert.rejects(helper.extension._prepare(id(), 'window', resident), e => e.bridgeCode === 'capture_target');
assert.equal(helper.layouts(), 0);
assert.equal((await register(helper.extension, 3000, ':1.99')).error.code, 'bridge_unauthorized');
await assert.rejects(helper.extension._prepare(id(), 'window', resident), e => e.bridgeCode === 'capture_target');
print('PASS helper PID rejection and unauthorized caller refusal');

// 2. Locked screen refuses capture countdown and disable-on-lock answers session_locked.
{
    const tokens = {surfaceRaised: '#2a2a2a', text: '#f0f0ec', borderStrong: '#737373'};
    const chrome = [];
    context.Main.layoutManager = {
        monitors: [{index: 0, x: 0, y: 0, width: 1920, height: 1080}, {index: 1, x: 1920, y: 0, width: 2560, height: 1440}],
        primaryIndex: 0,
        addTopChrome: actor => chrome.push(actor),
        removeChrome: actor => chrome.splice(chrome.indexOf(actor), 1),
    };
    globalThis.Config = {PACKAGE_VERSION: '50.0'};
    const {extension} = fixture();
    const locked = id();
    const ending = bridge(extension, 'CountdownAsync', [locked, JSON.stringify({seconds: 3, appearance: {tokens}})]);
    await flush();
    tick(1000); tick(1000);
    context.Main.sessionMode.isLocked = true;
    tick(1000);
    assert.equal((await ending).error.code, 'session_locked');
    context.Main.sessionMode.isLocked = false;
    assert.equal(chrome.length, 0);
    print('PASS countdown ending on locked screen answers session_locked');

    const disabledByLock = id();
    const lockedOut = bridge(extension, 'CountdownAsync', [disabledByLock, JSON.stringify({seconds: 10, appearance: {tokens}})]);
    await flush();
    assert.equal(chrome.length, 1);
    Object.assign(extension, {_bindings: new Map(), _dbus: {emit_signal() {}, unexport() {}}});
    context.Main.sessionMode.isLocked = true;
    extension.disable();
    assert.equal((await lockedOut).error.code, 'session_locked');
    assert.equal(chrome.length, 0);
    context.Main.sessionMode.isLocked = false;
    print('PASS lock disabling extension mid-countdown answers session_locked');
}

// A recording's controls that were hidden come back as a new window. It is in its place before Mutter first paints it (#2896).
{
    const mapped = new Widget(), windows = [];
    context.global.window_manager = mapped;
    context.global.get_window_actors = () => windows.map(window => ({meta_window: window, is_destroyed: () => false}));
    context.Main.layoutManager.getWorkAreaForMonitor = index => context.Main.layoutManager.monitors[index];
    const barWindow = () => {
        const window = new Widget({frame: {x: 800, y: 500, width: 300, height: 60}, above: false});
        return Object.assign(window, {get_title: () => 'putgd bar', get_pid: () => helperPid, is_hidden: () => false,
            is_above: () => window.above, make_above() {window.above = true;}, get_frame_rect: () => window.frame,
            move_frame(_user, x, y) {Object.assign(window.frame, {x, y});}});
    };
    const emit = (object, signal, ...values) => {for (const [name, fn] of [...object._s.values()]) if (name === signal) fn(object, ...values);};
    const {extension} = fixture();
    Object.assign(extension, {_frameEpoch: 0, _recordingFrame: null, _parentPid: () => residentPid});
    context.global.stage = {width: 4480, height: 1440};
    const frame = state => bridge(extension, 'ShowRecordingFrameAsync', [JSON.stringify({rect: [600, 300, 700, 400], kind: 'region', state, pid: helperPid, bar: 'putgd bar'})]);
    const first = barWindow();
    windows.push(first);
    const ready = frame('ready');
    await flush();
    tick(100);
    assert.deepEqual((await ready).bar, {placed: true, outside: true, rect: [600, 710, 300, 60]});
    // Everything outside the area is dimmed, except the controls while they show (#3096).
    const dimmed = (x, y) => extension._recordingFrame._actors.some(a => a.style.includes('0.43') && x >= a.x && x < a.x + a.width && y >= a.y && y < a.y + a.height);
    assert.deepEqual([dimmed(700, 740), dimmed(100, 100), dimmed(700, 500)], [false, true, false]);
    windows.pop();
    emit(first, 'unmanaged');
    assert.deepEqual([dimmed(700, 740), dimmed(100, 100), dimmed(700, 500)], [true, true, false]);
    const again = barWindow();
    windows.push(again);
    emit(mapped, 'map', {meta_window: again});
    assert.deepEqual([again.frame.x, again.frame.y, again.above], [600, 710, true]);
    assert.equal(dimmed(700, 740), false);
    extension._hideRecordingFrame();
    assert.equal(mapped._s.size, 0);
    // Taken down while the controls are hidden, the frame leaves nothing waiting for them.
    const second = frame('recording');
    await flush();
    tick(100);
    await second;
    emit(again, 'unmanaged');
    assert.equal(mapped._s.size, 1);
    extension._hideRecordingFrame();
    assert.equal(mapped._s.size, 0);
    print('PASS recording controls shown again go straight back to their place');

    // Pausing makes the controls wider while the extension is placing them. They still end inside the screen (#2965).
    const handle = barWindow();
    Object.assign(handle.frame, {width: 160});
    windows[0] = handle;
    const wholeScreen = state => bridge(extension, 'ShowRecordingFrameAsync', [JSON.stringify({rect: [0, 0, 1920, 1080], kind: 'monitor', state, pid: helperPid, bar: 'putgd bar'})]);
    context.Main.layoutManager.monitors.splice(1);
    const recording = wholeScreen('recording');
    await flush();
    tick(100);
    await recording;
    assert.deepEqual([handle.frame.x, handle.frame.y], [1750, 1010]);
    let answer = null;
    wholeScreen('paused').then(value => {answer = value;});
    await flush();
    handle.frame.width = 280;
    emit(handle, 'size-changed');
    for (let attempt = 0; attempt < 5 && !answer; attempt++) {
        tick(100);
        await flush();
    }
    assert.deepEqual([handle.frame.x, answer.bar.rect], [1630, [1630, 1010, 280, 60]]);
    extension._hideRecordingFrame();
    print('PASS recording controls that grow while they are placed stay on the screen');

    // Controls that someone dragged stay there when they change size, and come back there (#2984).
    const settle = async request => {
        let done = false;
        request.then(() => {done = true;});
        for (let attempt = 0; attempt < 6 && !done; attempt++) {
            await flush();
            tick(100);
        }
        return request;
    };
    const place = window => [window.frame.x, window.frame.y];
    const drop = (window, x, y) => {
        Object.assign(window.frame, {x, y});
        emit(context.global.display, 'grab-op-end', window, 1);
    };
    const moved = barWindow();
    Object.assign(moved.frame, {width: 160});
    windows[0] = moved;
    await settle(wholeScreen('recording'));
    assert.deepEqual(place(moved), [1750, 1010]);
    drop(moved, 900, 0);
    moved.frame.width = 280;
    emit(moved, 'size-changed');
    assert.deepEqual(place(moved), [780, 0]);
    assert.deepEqual((await settle(wholeScreen('paused'))).bar.rect, [780, 0, 280, 60]);
    moved.frame.width = 160;
    emit(moved, 'size-changed');
    assert.deepEqual(place(moved), [900, 0]);
    // Near an edge they stay whole on the screen.
    drop(moved, 20, 1040);
    moved.frame.width = 280;
    emit(moved, 'size-changed');
    assert.deepEqual(place(moved), [0, 1020]);
    // Most of them past the edge: still whole on that screen.
    drop(moved, -200, 1040);
    assert.deepEqual(place(moved), [0, 1020]);
    windows.pop();
    emit(moved, 'unmanaged');
    const shownAgain = barWindow();
    Object.assign(shownAgain.frame, {width: 280});
    windows.push(shownAgain);
    emit(mapped, 'map', {meta_window: shownAgain});
    assert.deepEqual(place(shownAgain), [0, 1020]);
    extension._hideRecordingFrame();
    assert.equal(context.global.display._s.size, 0);
    // Controls that belong outside the recorded area don't stay on it.
    windows[0] = barWindow();
    await settle(frame('recording'));
    drop(windows[0], 100, 100);
    assert.deepEqual(place(windows[0]), [100, 100]);
    drop(windows[0], 700, 400);
    assert.deepEqual(place(windows[0]), [600, 710]);
    extension._hideRecordingFrame();
    print('PASS recording controls that were moved keep their place');
}

// 3. With animations off, ease() ends at once whatever its delay is. The region hint still shows for its hold time (#2861).
{
    Main.pushModal = () => ({is_revoked: () => false});
    Main.popModal = () => {};
    const open = () => {
        const hint = {opacity: 255, ease(target) {this.opacity = target.opacity;}, remove_all_transitions() {}};
        const selector = Object.assign(Object.create(globalThis.RegionSelector.prototype), {_hint: hint, show() {}, hide() {}, destroy() {}});
        return {hint, selector, done: selector.selectAsync()};
    };
    const before = timers.size;
    const held = open();
    assert.equal(held.hint.opacity, 255);
    tick(1700);
    assert.equal(held.hint.opacity, 0);
    held.selector.cancel();
    assert.equal(await held.done, null);
    // A selector that closes first leaves no timer to touch its destroyed hint.
    const closed = open();
    closed.selector.cancel();
    await closed.done;
    assert.equal(timers.size, before);
    print('PASS region hint holds without animations and its timer ends with the selector');
}

// 4. A slip of the hand is no area to record, but a still image can be one pixel (#2878).
{
    for (const [recording, size, accepted] of [[true, 3, false], [true, 4, true], [false, 1, true]]) {
        let settled;
        const selector = Object.assign(Object.create(globalThis.RegionSelector.prototype),
            {_recording: recording, _start: [100, 100], _settle(rect) {settled = rect;}});
        selector._input({type: () => Clutter.EventType.BUTTON_RELEASE, get_button: () => Clutter.BUTTON_PRIMARY, get_coords: () => [100 + size, 100 + size]});
        assert.deepEqual(settled, accepted ? {x: 100, y: 100, width: size, height: size} : null);
    }
    print('PASS a slip cancels a recording area');
}

// 4b. Region hint uses the monitor's work area so it sits below the top bar across scales and still moves out of the selection's way (#3764).
{
    const savedLayout = context.Main.layoutManager;
    const placeHint = (monitors, workAreas, monitorIndex, region = null) => {
        context.Main.layoutManager = {
            monitors,
            primaryIndex: 0,
            primaryMonitor: monitors[0],
            getWorkAreaForMonitor: index => workAreas[index],
        };
        const hint = new Widget({text: globalThis.RegionSelection.hint});
        const size = Object.assign(new Widget(), {hide() {this.visible = false;}, show() {this.visible = true;}});
        const noop = {hide() {}, show() {}};
        const selector = Object.assign(Object.create(globalThis.RegionSelector.prototype), {
            _hint: hint,
            _size: size,
            _rectangle: noop,
            _contrast: noop,
            _hintMonitor: monitors[monitorIndex],
            _keyboardMonitor: monitors[monitorIndex],
            _region: region,
            _outputs: monitors.map(m => ({...m, density: 1})),
        });
        selector._placeInstructions();
        return {x: hint.x, y: hint.y, width: hint.get_preferred_width(-1)[1], height: hint.get_preferred_height(-1)[1]};
    };

    // 100% primary monitor with 32 px top bar + secondary monitor without a bar.
    const mon100 = {index: 0, x: 0, y: 0, width: 1920, height: 1080};
    const wa100 = {x: 0, y: 32, width: 1920, height: 1048};
    const mon2 = {index: 1, x: 1920, y: 0, width: 2560, height: 1440};
    const wa2 = {x: 1920, y: 0, width: 2560, height: 1440};

    const p100 = placeHint([mon100, mon2], [wa100, wa2], 0);
    assert.deepEqual([p100.x, p100.y], [Math.floor((1920 - p100.width) / 2), 32 + 16]);

    // Selection covering the top hint moves it to the bottom of the work area.
    const pMoved = placeHint([mon100, mon2], [wa100, wa2], 0, {x: 700, y: 32, width: 500, height: 200});
    assert.deepEqual([pMoved.x, pMoved.y], [Math.floor((1920 - pMoved.width) / 2), 32 + 1048 - 16 - pMoved.height]);

    // Selection covering both top and bottom keeps it at the top of the work area.
    const pBoth = placeHint([mon100, mon2], [wa100, wa2], 0, {x: 700, y: 32, width: 500, height: 1048});
    assert.deepEqual([pBoth.x, pBoth.y], [Math.floor((1920 - pBoth.width) / 2), 32 + 16]);

    // Secondary monitor without a bar keeps the exact original position (monitor.y + 16).
    const pNoBar = placeHint([mon100, mon2], [wa100, wa2], 1);
    assert.deepEqual([pNoBar.x, pNoBar.y], [1920 + Math.floor((2560 - pNoBar.width) / 2), 16]);

    // 125% logical stage (1536x864) with 32 px top bar.
    const mon125 = {index: 0, x: 0, y: 0, width: 1536, height: 864};
    const wa125 = {x: 0, y: 32, width: 1536, height: 832};
    const p125 = placeHint([mon125], [wa125], 0);
    assert.deepEqual([p125.x, p125.y], [Math.floor((1536 - p125.width) / 2), 32 + 16]);

    // 200% logical stage (960x540, 32 px bar) and 200% physical stage (1920x1080, 64 px bar).
    const mon200Logical = {index: 0, x: 0, y: 0, width: 960, height: 540};
    const wa200Logical = {x: 0, y: 32, width: 960, height: 508};
    const p200Logical = placeHint([mon200Logical], [wa200Logical], 0);
    assert.deepEqual([p200Logical.x, p200Logical.y], [Math.floor((960 - p200Logical.width) / 2), 32 + 16]);

    const mon200Physical = {index: 0, x: 0, y: 0, width: 1920, height: 1080};
    const wa200Physical = {x: 0, y: 64, width: 1920, height: 1016};
    const p200Physical = placeHint([mon200Physical], [wa200Physical], 0);
    assert.deepEqual([p200Physical.x, p200Physical.y], [Math.floor((1920 - p200Physical.width) / 2), 64 + 16]);

    context.Main.layoutManager = savedLayout;
    print('PASS region hint sits below the top bar using work area across scales');
}

// 5. RegionSelection.captureArea aligns partial captures to exact physical pixels (#3760).
{
    const RS = globalThis.RegionSelection;
    assert.deepEqual(RS.captureArea([500, 300, 300, 200], [0, 0, 1920, 1080], 1920, 1080),
        {logical: [500, 300, 300, 200], pixels: [500, 300, 300, 200]});
    // 125% (1536x864 -> 1920x1080): step 4 logical = 5 physical pixels.
    assert.deepEqual(RS.captureArea([501, 301, 300, 200], [0, 0, 1536, 864], 1920, 1080),
        {logical: [500, 300, 304, 204], pixels: [625, 375, 380, 255]});
    // 150% (1280x720 -> 1920x1080): step 2 logical = 3 physical pixels.
    assert.deepEqual(RS.captureArea([501, 301, 300, 200], [0, 0, 1280, 720], 1920, 1080),
        {logical: [500, 300, 302, 202], pixels: [750, 450, 453, 303]});
    // 133.3% (1440x810 -> 1920x1080): step 3 logical = 4 physical pixels.
    assert.deepEqual(RS.captureArea([100, 100, 200, 100], [0, 0, 1440, 810], 1920, 1080),
        {logical: [99, 99, 201, 102], pixels: [132, 132, 268, 136]});
    // Coprime logical/physical sizes (step > 32) fall back to full axis so no pixel shifts.
    assert.deepEqual(RS.captureArea([100, 100, 200, 100], [0, 0, 1097, 617], 1920, 1080),
        {logical: [0, 0, 1097, 617], pixels: [0, 0, 1920, 1080]});
    // Non-overlapping monitor returns null; gap-extending selection clips to monitor bounds.
    assert.equal(RS.captureArea([2000, 100, 300, 200], [0, 0, 1920, 1080], 1920, 1080), null);
    assert.deepEqual(RS.captureArea([1800, 100, 300, 200], [0, 0, 1920, 1080], 1920, 1080),
        {logical: [1800, 100, 120, 200], pixels: [1800, 100, 120, 200]});
    print('PASS captureArea aligns partial captures to exact pixel grid');
}

// 6. _capture reads only overlapping selected regions on live, screenshot-first, and repeat (#3760).
{
    const fakePng = (w, h) => {
        const b = new Uint8Array(24);
        b.set([137, 80, 78, 71, 13, 10, 26, 10], 0);
        const dv = new DataView(b.buffer);
        dv.setUint32(16, w);
        dv.setUint32(20, h);
        return b;
    };
    const areaCalls = [];
    const compositeCalls = [];
    Gio.MemoryOutputStream = {
        new_resizable() {
            return {data: null, close() {}, steal_as_bytes() {return {toArray: () => this.data};}};
        },
    };
    const layout = [
        {identity: 'HDMI-1', logical: [0, 0, 1920, 1080], density: 1, rotation: 0, transform: 0, physical: [[1920, 1080]], serial: 1},
        {identity: 'DP-1', logical: [1920, 0, 1280, 720], density: 1.5, rotation: 0, transform: 0, physical: [[1920, 1080]], serial: 1},
    ];
    context.global.stage = {
        width: 3200, height: 1080,
        get_capture_final_size(rect) {
            const m = layout.find(mon => rect.x >= mon.logical[0] && rect.x < mon.logical[0] + mon.logical[2]);
            const scale = m ? m.density : 1;
            return [true, Math.round(rect.width * scale), Math.round(rect.height * scale), scale];
        },
    };
    Shell.Screenshot = class {
        async screenshot_area(x, y, w, h, stream) {
            const [, pw, ph] = context.global.stage.get_capture_final_size({x, y, width: w, height: h});
            areaCalls.push([x, y, w, h]);
            stream.data = fakePng(pw, ph);
        }
        async screenshot_stage_to_content() {
            return [{get_texture: () => ({get_width: () => 4800, get_height: () => 1620})}, 1.5];
        }
        static async composite_to_stream(_tex, left, top, w, h, _scale, _c, _cx, _cy, _cs, stream) {
            compositeCalls.push([left, top, w, h]);
            stream.data = fakePng(w, h);
        }
    };
    const limits = {textBytes: 1024, imageBytes: 512 * 1024 * 1024, imagePixels: 100_000_000, maxFiles: 10, imageMimes: ['image/png']};
    const makeReq = (ext, action, previewSelected = null) => {
        const req = {id: id(), action, layout, limits, cancellable: new Gio.Cancellable(), started: true};
        if (previewSelected) req.preview = Promise.resolve({selected: previewSelected});
        ext._requests.set(req.id, req);
        return req;
    };
    const {extension} = fixture();
    extension._layout = async () => layout;

    // 6a. Live single-monitor 300x200 region skips monitor 2 and crops monitor 1.
    areaCalls.length = 0;
    const r1 = makeReq(extension, 'region', {x: 500, y: 300, width: 300, height: 200});
    const m1 = await extension._capture(r1);
    assert.deepEqual(areaCalls, [[500, 300, 300, 200]]);
    assert.equal(m1.frames.length, 1);
    assert.deepEqual(m1.frames[0].logical, [500, 300, 300, 200]);
    assert.deepEqual(m1.frames[0].native, [0, 0, 300, 200]);
    assert.deepEqual(m1.selection, [500, 300, 300, 200]);
    assert.equal(m1.layoutKey, extension._layoutKey(layout));

    // 6b. Live cross-monitor selection across 1x + 1.5x monitors captures aligned intersections on both.
    areaCalls.length = 0;
    const r2 = makeReq(extension, 'region', {x: 1800, y: 101, width: 301, height: 201});
    const p2 = extension._capture(r2);
    await flush();
    tick(0);
    const m2 = await p2;
    assert.deepEqual(areaCalls, [[1800, 101, 120, 201], [1920, 100, 182, 202]]);
    assert.equal(m2.frames.length, 2);
    assert.deepEqual(m2.frames[0].native, [0, 0, 120, 201]);
    assert.deepEqual(m2.frames[1].native, [0, 0, 273, 303]);
    assert.deepEqual(m2.selection, [1800, 101, 301, 201]);

    // 6c. Repeat captures only the aligned remembered area on the touched monitor.
    areaCalls.length = 0;
    const r3 = makeReq(extension, 'repeat');
    r3.limits = {...limits, area: [1951, 51, 200, 150], layoutKey: extension._layoutKey(layout)};
    const m3 = await extension._capture(r3);
    assert.deepEqual(areaCalls, [[1950, 50, 202, 152]]);
    assert.equal(m3.frames.length, 1);
    assert.deepEqual(m3.frames[0].identity, 'DP-1');
    assert.deepEqual(m3.frames[0].native, [0, 0, 303, 228]);

    // 6d. Screenshot-first cuts only the aligned sub-rectangle from the frozen stage texture.
    compositeCalls.length = 0;
    const savedSelector = globalThis.RegionSelector;
    globalThis.RegionSelector = class {
        selectAsync() {return Promise.resolve({x: 1951, y: 51, width: 200, height: 150});}
    };
    const r4 = makeReq(extension, 'region');
    r4.limits = {...limits, regionMode: 'screenshot_first'};
    const m4 = await extension._capture(r4);
    globalThis.RegionSelector = savedSelector;
    assert.deepEqual(compositeCalls, [[2880 + 45, 75, 303, 228]]);
    assert.equal(m4.frames.length, 1);
    assert.deepEqual(m4.frames[0].logical, [1950, 50, 202, 152]);
    assert.deepEqual(m4.frames[0].native, [0, 0, 303, 228]);
    assert.deepEqual(m4.selection, [1951, 51, 200, 150]);

    // 6e. Desktop captures both full monitors.
    areaCalls.length = 0;
    const r5 = makeReq(extension, 'desktop');
    const p5 = extension._capture(r5);
    await flush();
    tick(0);
    const m5 = await p5;
    assert.deepEqual(areaCalls, [[0, 0, 1920, 1080], [1920, 0, 1280, 720]]);
    assert.equal(m5.frames.length, 2);

    print('PASS _capture reads only overlapping selected regions across live, frozen, repeat, and desktop');
}

// 7. Window capture composites transient popup chains (menus, submenus, tooltips) and excludes non-popups (#3762).
{
    context.Meta.WindowType = {
        NORMAL: 0, DESKTOP: 1, DOCK: 2, DIALOG: 3, MODAL_DIALOG: 4, TOOLBAR: 5, MENU: 6, UTILITY: 7,
        SPLASHSCREEN: 8, DROPDOWN_MENU: 9, POPUP_MENU: 10, TOOLTIP: 11, NOTIFICATION: 12, COMBO: 13, DND: 14, OVERRIDE_OTHER: 15,
    };
    context.Meta.WindowClientType = {WAYLAND: 0, X11: 1};
    const fakePng = (w, h) => {
        const b = new Uint8Array(24);
        b.set([137, 80, 78, 71, 13, 10, 26, 10], 0);
        const dv = new DataView(b.buffer);
        dv.setUint32(16, w);
        dv.setUint32(20, h);
        return b;
    };
    const makeWindowActor = ({
        id: seq, pid = 5000, type = Meta.WindowType.NORMAL, transientFor = null,
        rect = [100, 100, 300, 200], texSize = null, visible = true, mapped = true,
        destroyed = false, minimized = false, hidden = false, overrideRedirect = false,
        clientType = Meta.WindowClientType.WAYLAND, monitor = 0,
    }) => {
        const [x, y, width, height] = rect;
        const [tw, th] = texSize ?? [width, height];
        const texture = {id: `tex-${seq}`, get_width: () => tw, get_height: () => th};
        let paints = 0;
        const actor = {
            x, y, width, height, visible, mapped,
            is_destroyed: () => destroyed,
            paint_to_content: () => {
                paints++;
                return {get_texture: () => texture};
            },
            paints: () => paints,
            texture,
        };
        const win = {
            get_pid: () => pid,
            get_window_type: () => type,
            get_transient_for: () => transientFor,
            get_compositor_private: () => actor,
            get_frame_rect: () => ({x, y, width, height}),
            get_monitor: () => monitor,
            get_stable_sequence: () => seq,
            is_hidden: () => hidden,
            is_override_redirect: () => overrideRedirect,
            get_client_type: () => clientType,
            minimized,
        };
        actor.meta_window = win;
        return {win, actor, setTransient: p => {transientFor = p;}};
    };

    const layout = [
        {identity: 'HDMI-1', logical: [0, 0, 1920, 1080], density: 1, rotation: 0, transform: 0, physical: [[1920, 1080]], serial: 1},
        {identity: 'DP-1', logical: [1920, 0, 1536, 864], density: 1.25, rotation: 0, transform: 0, physical: [[1920, 1080]], serial: 1},
    ];
    const limits = {textBytes: 1024, imageBytes: 512 * 1024 * 1024, imagePixels: 100_000_000, maxFiles: 10, imageMimes: ['image/png']};
    const encoded = [];
    Shell.Screenshot.composite_to_stream = async (tex, x, y, w, h, _s, _c, _cx, _cy, _cs, stream) => {
        encoded.push({tex, x, y, w, h});
        stream.data = fakePng(w, h);
    };

    const {extension} = fixture();
    extension._layout = async () => layout;
    extension._parentPid = () => 1;
    const composites = [];
    extension._compositeActors = (layers, density, grid) => {
        composites.push({ids: layers.map(l => l.texture.id), geometries: layers.map(l => l.geometry), density, grid});
        return {id: 'composited', get_width: () => grid.pixels[0], get_height: () => grid.pixels[1]};
    };

    // 7a. No popups: fast path leaves windowSnapshot unset and skips _compositeActors at 1x.
    const main = makeWindowActor({id: 1, pid: 5000, rect: [100, 100, 300, 200]});
    const otherApp = makeWindowActor({id: 2, pid: 6000, rect: [500, 100, 300, 200]});
    const otherMenu = makeWindowActor({id: 3, pid: 6000, type: Meta.WindowType.DROPDOWN_MENU, transientFor: otherApp.win, rect: [550, 150, 120, 100]});
    const dialog = makeWindowActor({id: 4, pid: 5000, type: Meta.WindowType.DIALOG, transientFor: main.win, rect: [150, 150, 240, 120]});
    const dialogMenu = makeWindowActor({id: 5, pid: 5000, type: Meta.WindowType.DROPDOWN_MENU, transientFor: dialog.win, rect: [200, 200, 140, 90]});
    const notif = makeWindowActor({id: 6, pid: 5000, type: Meta.WindowType.NOTIFICATION, transientFor: main.win, rect: [300, 20, 200, 60]});
    const ownPopup = makeWindowActor({id: 7, pid: residentPid, type: Meta.WindowType.DROPDOWN_MENU, transientFor: main.win, rect: [120, 120, 100, 80]});
    const hiddenPopup = makeWindowActor({id: 8, pid: 5000, type: Meta.WindowType.DROPDOWN_MENU, transientFor: main.win, rect: [120, 120, 100, 80], visible: false});
    const destroyedPopup = makeWindowActor({id: 9, pid: 5000, type: Meta.WindowType.DROPDOWN_MENU, transientFor: main.win, rect: [120, 120, 100, 80], destroyed: true});
    const cycleA = makeWindowActor({id: 10, pid: 5000, type: Meta.WindowType.DROPDOWN_MENU, rect: [120, 120, 100, 80]});
    const cycleB = makeWindowActor({id: 11, pid: 5000, type: Meta.WindowType.DROPDOWN_MENU, transientFor: cycleA.win, rect: [120, 120, 100, 80]});
    cycleA.setTransient(cycleB.win);

    context.global.display.focus_window = main.win;
    context.global.get_window_actors = () => [
        main.actor, otherApp.actor, otherMenu.actor, dialog.actor, dialogMenu.actor,
        notif.actor, ownPopup.actor, hiddenPopup.actor, destroyedPopup.actor, cycleA.actor, cycleB.actor,
    ];
    const noPopupId = id();
    await extension._prepare(noPopupId, 'window', resident);
    const noPopupReq = extension._requests.get(noPopupId);
    assert.equal(noPopupReq.windowSnapshot, undefined);
    noPopupReq.limits = limits;
    noPopupReq.started = true;
    composites.length = 0;
    encoded.length = 0;
    const noPopupMeta = await extension._capture(noPopupReq);
    assert.equal(composites.length, 0);
    assert.equal(encoded[0].tex.id, 'tex-1');
    assert.deepEqual(noPopupMeta.selection, [100, 100, 300, 200]);

    // 7b. Multi-level transient chain (window <- menu <- submenu <- tooltip) protruding past edges, frozen at _prepare.
    const menu = makeWindowActor({id: 20, pid: 5000, type: Meta.WindowType.DROPDOWN_MENU, transientFor: main.win, rect: [280, 140, 180, 200]});
    const submenu = makeWindowActor({id: 21, pid: 5000, type: Meta.WindowType.DROPDOWN_MENU, transientFor: menu.win, rect: [450, 200, 150, 120]});
    const tooltip = makeWindowActor({id: 22, pid: 5000, type: Meta.WindowType.TOOLTIP, transientFor: submenu.win, rect: [70, 310, 200, 40]});
    context.global.get_window_actors = () => [
        main.actor, otherApp.actor, dialog.actor, dialogMenu.actor, menu.actor, submenu.actor, tooltip.actor,
    ];
    const chainId = id();
    await extension._prepare(chainId, 'window', resident);
    const chainReq = extension._requests.get(chainId);
    assert.equal(chainReq.windowSnapshot.length, 4);
    // Simulate popups closing between _prepare and _capture; frozen snapshot still composites them.
    context.global.get_window_actors = () => [main.actor];
    chainReq.limits = limits;
    chainReq.started = true;
    composites.length = 0;
    encoded.length = 0;
    const chainMeta = await extension._capture(chainReq);
    assert.equal(chainReq.windowSnapshot, null);
    assert.equal(composites.length, 1);
    assert.deepEqual(composites[0].ids, ['tex-1', 'tex-20', 'tex-21', 'tex-22']);
    assert.deepEqual(chainMeta.selection, [70, 100, 530, 250]);
    assert.deepEqual(chainMeta.frames[0].native, [0, 0, 530, 250]);

    // 7c. Fractional 125% head uses RegionSelection.outputGrid on the union geometry.
    const fracMain = makeWindowActor({id: 30, pid: 5000, rect: [2000, 100, 300, 200], texSize: [600, 400], monitor: 1});
    const fracMenu = makeWindowActor({id: 31, pid: 5000, type: Meta.WindowType.DROPDOWN_MENU, transientFor: fracMain.win, rect: [2200, 150, 200, 210], texSize: [400, 420], monitor: 1});
    context.global.display.focus_window = fracMain.win;
    context.global.get_window_actors = () => [fracMain.actor, fracMenu.actor];
    const fracId = id();
    await extension._prepare(fracId, 'window', resident);
    const fracReq = extension._requests.get(fracId);
    fracReq.limits = limits;
    fracReq.started = true;
    composites.length = 0;
    const fracMeta = await extension._capture(fracReq);
    assert.equal(composites.length, 1);
    assert.equal(composites[0].density, 1.25);
    assert.deepEqual(fracMeta.frames[0].native, [0, 0, 500, 325]);

    // 7d. XWayland override-redirect popup without WM_TRANSIENT_FOR matches same PID + X11 client only.
    const xMain = makeWindowActor({id: 40, pid: 7000, rect: [100, 100, 300, 200], clientType: Meta.WindowClientType.X11});
    const xPopup = makeWindowActor({id: 41, pid: 7000, type: Meta.WindowType.POPUP_MENU, overrideRedirect: true, clientType: Meta.WindowClientType.X11, rect: [250, 150, 200, 180]});
    const xOther = makeWindowActor({id: 42, pid: 7001, type: Meta.WindowType.POPUP_MENU, overrideRedirect: true, clientType: Meta.WindowClientType.X11, rect: [250, 150, 200, 180]});
    const waylandOrphan = makeWindowActor({id: 43, pid: 7000, type: Meta.WindowType.POPUP_MENU, overrideRedirect: true, clientType: Meta.WindowClientType.WAYLAND, rect: [250, 150, 200, 180]});
    context.global.display.focus_window = xMain.win;
    context.global.get_window_actors = () => [xMain.actor, xPopup.actor, xOther.actor, waylandOrphan.actor];
    assert.deepEqual(extension._windowPopups(xMain.win, resident).map(a => a.texture.id), ['tex-41']);

    // 7e. Union exceeding limits.imagePixels is rejected before _compositeActors allocates, and _drop clears snapshot.
    const dropId = id();
    await extension._prepare(dropId, 'window', resident);
    assert.equal(extension._requests.get(dropId).windowSnapshot.length, 2);
    const dropReq = extension._requests.get(dropId);
    extension._drop(dropId);
    assert.equal(dropReq.windowSnapshot, null);

    const limitId = id();
    await extension._prepare(limitId, 'window', resident);
    const limitReq = extension._requests.get(limitId);
    limitReq.limits = {...limits, imagePixels: 1000};
    limitReq.started = true;
    composites.length = 0;
    await assert.rejects(extension._capture(limitReq), e => e.bridgeCode === 'input_excessive');
    assert.equal(composites.length, 0);

    print('PASS window capture composites transient popup chains and excludes dialogs, notifications, other apps and own windows');
}

// 8. Own-banner dismissal (#3763): hides only put.gd's own banners non-destructively, leaves other apps and DND untouched.
{
    const makeNotice = (source, extra = {}) => ({source, acknowledged: false, destroyed: false, ...extra});
    const ownAppSource = {app: {get_id: () => 'putgd.desktop'}};
    const ownUiAppSource = {app: {get_id: () => 'putgd-ui.desktop'}};
    const ownPidSource = {app: null};
    const otherAppSource = {app: {get_id: () => 'firefox.desktop'}};
    const otherPidSource = {app: null};

    const makeTray = active => {
        const tray = {
            _notification: active,
            _banner: active ? {destroyed: false, destroy() {this.destroyed = true;}} : null,
            _bannerBin: {transitionsCleared: 0, remove_all_transitions() {
                this.transitionsCleared++;
                if (tray._notificationState === 3 && tray._banner) {
                    tray._notificationState = 0;
                    tray._banner.destroy();
                    tray._banner = null;
                    tray._notification = null;
                    tray.visible = false;
                }
            }},
            _notificationState: active ? 2 : 0,
            _notificationQueue: [],
            _bannerBlocked: false,
            _pointerInNotification: true,
            visible: Boolean(active),
            timeoutCalls: [],
            hideCalls: [],
            queueEvents: 0,
            emit(name) {if (name === 'queue-changed') this.queueEvents++;},
            _updateNotificationTimeout(ms) {this.timeoutCalls.push(ms);},
            _hideNotification(animate) {
                this.hideCalls.push(animate);
                this._notificationState = 0;
                this._banner?.destroy();
                this._banner = null;
                this._notification = null;
                this.visible = false;
            },
        };
        return tray;
    };

    const {extension} = fixture();
    extension.metadata = {version: 32};
    const hello = await bridge(extension, 'HelloAsync', []);
    assert.equal(hello.bannerDismissVersion, 1);

    // 7a. No banner open: returns false immediately, zero side effects.
    context.Main.notificationDaemon = {_fdoNotificationDaemon: {_notifications: new Map(), _sourceForPidAndName: new Map()}};
    context.Main.messageTray = makeTray(null);
    assert.equal(extension._dismissOwnBanners(resident, [11]), false);
    assert.deepEqual(context.Main.messageTray.hideCalls, []);
    assert.equal(context.Main.messageTray._bannerBlocked, false);

    // 7b. Put.gd banner matched by live FDO id (even without putgd.desktop): hidden with animate=false, notification NOT destroyed.
    const ownById = makeNotice({app: null});
    context.Main.notificationDaemon._fdoNotificationDaemon._notifications.set(42, ownById);
    const queuedOwn = makeNotice(ownAppSource);
    const queuedOwnUi = makeNotice(ownUiAppSource);
    const queuedOther = makeNotice(otherAppSource);
    context.Main.messageTray = makeTray(ownById);
    context.Main.messageTray._notificationQueue = [queuedOwn, queuedOwnUi, queuedOther];
    assert.equal(extension._dismissOwnBanners(resident, [42]), true);
    assert.deepEqual(context.Main.messageTray.timeoutCalls, [0]);
    assert.deepEqual(context.Main.messageTray.hideCalls, [false]);
    assert.equal(context.Main.messageTray._pointerInNotification, false);
    assert.equal(context.Main.messageTray.visible, false);
    assert.equal(context.Main.messageTray._bannerBlocked, false);
    assert.equal(ownById.destroyed, false);
    assert.equal(queuedOwn.acknowledged, true);
    assert.equal(queuedOwnUi.acknowledged, true);
    assert.equal(queuedOther.acknowledged, false);
    assert.deepEqual(context.Main.messageTray._notificationQueue, [queuedOther]);

    // 7c. Put.gd banner matched by resident PID (in-flight Notify before id known) while already HIDING (state 3).
    const ownByPid = makeNotice(ownPidSource);
    context.Main.notificationDaemon._fdoNotificationDaemon._sourceForPidAndName.set(`${residentPid}put.gd`, ownPidSource);
    context.Main.notificationDaemon._fdoNotificationDaemon._sourceForPidAndName.set(`${residentPid}5other`, otherPidSource);
    const hidingTray = makeTray(ownByPid);
    hidingTray._notificationState = 3;
    context.Main.messageTray = hidingTray;
    assert.equal(extension._dismissOwnBanners(resident, []), true);
    assert.deepEqual(hidingTray.hideCalls, []);
    assert.equal(hidingTray._bannerBin.transitionsCleared, 1);
    assert.equal(hidingTray._notificationState, 0);
    assert.equal(hidingTray.visible, false);

    // 7d. Another app's banner (different app id or PID prefix collision) is never touched.
    const foreignApp = makeNotice(otherAppSource);
    context.Main.messageTray = makeTray(foreignApp);
    assert.equal(extension._dismissOwnBanners(resident, [42]), false);
    assert.deepEqual(context.Main.messageTray.hideCalls, []);
    assert.equal(context.Main.messageTray.visible, true);

    const prefixCollision = makeNotice(otherPidSource);
    const savedClientPid = extension._clientPid;
    let pidLookups = 0;
    extension._clientPid = s => {pidLookups++; return savedClientPid.call(extension, s);};
    context.Main.messageTray = makeTray(prefixCollision);
    context.Main.messageTray._notificationQueue = [makeNotice(otherAppSource), makeNotice(otherPidSource)];
    assert.equal(extension._dismissOwnBanners(resident, []), false);
    assert.equal(pidLookups, 1);
    assert.deepEqual(context.Main.messageTray.hideCalls, []);
    assert.equal(context.Main.messageTray.visible, true);
    extension._clientPid = savedClientPid;

    // 7e. _capture waits for after-paint ONLY when an own banner was dismissed, and never when none was on screen.
    const layout = [{identity: 'HDMI-1', logical: [0, 0, 1920, 1080], density: 1, rotation: 0, transform: 0, physical: [[1920, 1080]], serial: 1}];
    extension._layout = async () => layout;
    let paintListeners = 0;
    let redraws = 0;
    const paintCallbacks = new Map();
    context.global.stage = {
        get_capture_final_size: rect => [true, rect.width, rect.height],
        connect(name, fn) {
            if (name === 'after-paint') {paintListeners++; const sid = ++signalSerial; paintCallbacks.set(sid, fn); return sid;}
            return ++signalSerial;
        },
        disconnect(sid) {paintCallbacks.delete(sid);},
        queue_redraw() {redraws++;},
    };
    const limits = {textBytes: 1024, imageBytes: 512 * 1024 * 1024, imagePixels: 100_000_000, maxFiles: 10, imageMimes: ['image/png'], ownNotificationIds: [42]};
    // No banner -> zero after-paint waits.
    context.Main.messageTray = makeTray(null);
    const reqNoBanner = {id: id(), sender: resident, action: 'desktop', layout, limits, cancellable: new Gio.Cancellable(), started: true};
    extension._requests.set(reqNoBanner.id, reqNoBanner);
    await extension._capture(reqNoBanner);
    assert.equal(paintListeners, 0);
    assert.equal(redraws, 0);

    // Own banner up -> hides banner and waits for after-paint before capturing.
    context.Main.messageTray = makeTray(ownById);
    const reqWithBanner = {id: id(), sender: resident, action: 'desktop', layout, limits, cancellable: new Gio.Cancellable(), started: true};
    extension._requests.set(reqWithBanner.id, reqWithBanner);
    const capturePromise = extension._capture(reqWithBanner);
    await flush();
    assert.equal(context.Main.messageTray.visible, false);
    assert.equal(paintListeners, 1);
    assert.equal(redraws, 1);
    for (const fn of [...paintCallbacks.values()]) fn();
    await capturePromise;

    // 7f. Malformed ownNotificationIds is rejected by AcquireAsync.
    const badId = id();
    extension._requests.set(badId, {id: badId, sender: resident, action: 'desktop', layout, cancellable: new Gio.Cancellable(), started: false});
    const bad = await bridge(extension, 'AcquireAsync', [badId, JSON.stringify({...limits, ownNotificationIds: [-1]})]);
    assert.equal(bad.error.code, 'bridge_protocol');

    print('PASS own banner dismissal hides only put.gd banners, preserves notifications, and waits only when visible');
}

// 9. Hotkeys are allowed in NORMAL, POPUP and OVERVIEW, never on lock/unlock/login/system-modal, and Esc stops at RegionSelector (#3765).
{
    context.Shell.ActionMode = {
        NONE: 0,
        NORMAL: 1 << 0,
        OVERVIEW: 1 << 1,
        LOCK_SCREEN: 1 << 2,
        UNLOCK_SCREEN: 1 << 3,
        LOGIN_SCREEN: 1 << 4,
        SYSTEM_MODAL: 1 << 5,
        LOOKING_GLASS: 1 << 6,
        POPUP: 1 << 7,
    };
    context.Meta.KeyBindingFlags = {IGNORE_AUTOREPEAT: 1};
    context.Meta.KeyBindingAction = {NONE: 0};
    context.Meta.external_binding_name_for_action = actionId => `external-grab-${actionId}`;
    let nextGrabId = 100;
    const grabbed = new Map();
    const allowed = new Map();
    context.global.display.grab_accelerator = accel => {
        const gid = ++nextGrabId;
        grabbed.set(gid, accel);
        return gid;
    };
    context.global.display.ungrab_accelerator = gid => grabbed.delete(gid);
    context.Main.wm = {allowKeybinding: (name, mode) => allowed.set(name, mode)};

    const {extension} = fixture();
    extension._bindings = new Map();
    const res = await bridge(extension, 'BindAsync', [JSON.stringify({
        desktop: {requested: 'Ctrl+Shift+3', accelerator: '<Control><Shift>3'},
        region: {requested: 'Ctrl+Shift+1', accelerator: '<Control><Shift>1'},
        window: {requested: 'Ctrl+Shift+2', accelerator: '<Control><Shift>2'},
    })]);
    assert.equal(res.bindings.desktop.bound, true);
    assert.equal(res.bindings.region.bound, true);
    assert.equal(res.bindings.window.bound, true);
    assert.equal(extension._bindings.size, 3);

    const expectedMode = Shell.ActionMode.NORMAL | Shell.ActionMode.POPUP | Shell.ActionMode.OVERVIEW;
    const forbiddenMask = Shell.ActionMode.LOCK_SCREEN | Shell.ActionMode.UNLOCK_SCREEN |
        Shell.ActionMode.LOGIN_SCREEN | Shell.ActionMode.SYSTEM_MODAL | Shell.ActionMode.LOOKING_GLASS;
    for (const gid of extension._bindings.keys()) {
        const mode = allowed.get(`external-grab-${gid}`);
        assert.equal(mode, expectedMode);
        assert.equal(mode & forbiddenMask, 0);
    }

    extension._unbind();
    assert.equal(extension._bindings.size, 0);
    assert.equal(grabbed.size, 0);
    for (const mode of allowed.values())
        assert.equal(mode, Shell.ActionMode.NONE);

    // Esc in RegionSelector stops the key event and pops only the selector's own grab.
    context.Clutter.EVENT_STOP = 1;
    context.Clutter.EventType.KEY_PRESS = 3;
    context.Clutter.KEY_Escape = 0xff1b;
    const popped = [];
    const selectorGrab = {id: 'selector-grab', is_revoked: () => false};
    context.Main.pushModal = () => selectorGrab;
    context.Main.popModal = grab => popped.push(grab);
    const hint = {opacity: 255, ease() {}, remove_all_transitions() {}};
    const selector = Object.assign(Object.create(globalThis.RegionSelector.prototype), {
        _hint: hint, _closed: false, _grab: null, _finish: null, _hintTimer: 0,
        show() {}, hide() {}, destroy() {},
    });
    const pending = selector.selectAsync();
    const handled = selector._input({type: () => Clutter.EventType.KEY_PRESS, get_key_symbol: () => Clutter.KEY_Escape});
    assert.equal(handled, Clutter.EVENT_STOP);
    assert.equal(await pending, null);
    assert.deepEqual(popped, [selectorGrab]);

    print('PASS hotkeys allow OVERVIEW without lock/modal modes and Esc stops at RegionSelector');
}
