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
        SOURCE_REMOVE: false, SOURCE_CONTINUE: true, PRIORITY_DEFAULT: 0,
        timeout_add(_prio, delay, fn) {const id = ++timerSerial; timers.set(id, {delay, fn}); return id;},
        source_remove(id) {timers.delete(id); return true;}},
    Shell: {Screenshot: class {}}, GObject: {registerClass: cls => cls},
    St: {Widget, BoxLayout: class extends Widget {}, Label: class extends Widget {}},
    Extension: class {},
    Main: {sessionMode: new Widget({isLocked: false}), panel: new Widget({height: 32}), uiGroup: new Widget(), layoutManager: null},
    global: {display: new Widget({focus_window: null, get_current_monitor: () => 1})},
    Meta: {TabList: {NORMAL_ALL: 2}},
};
const {Clutter, Gio, GLib, Shell, GObject, St, Extension, Main, global, Meta} = context;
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
