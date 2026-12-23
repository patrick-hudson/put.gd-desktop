#!/usr/bin/env python3
"""The numbered page and the person who scrolls it. Runs on the desktop under test.

  scroll_host.py page DIR SPEC     serve the page to a browser on loopback
  scroll_host.py gtk|qt DIR SPEC   the same rows in a real toolkit text view
  scroll_host.py hand DIR          a real mouse and keyboard, driven by DIR/hand.json

DIR/state.json always says what the page shows and which input reached it.
DIR/command.json changes the page. Files are replaced whole, never appended.
"""
import json
import os
from pathlib import Path
import signal
import sys
import threading
import time

if os.geteuid() == 0:      # the hand: a __pycache__ made by root would stay in the run's folder, and stop every check after it
    sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from scroll_ruler import BACKGROUND, BAR_COLOUR, BITS, FOOTER, HEADER, cell, code  # noqa: E402


def put(path, value):
    path = Path(path)
    part = path.with_suffix(".part")
    part.write_text(json.dumps(value))
    part.replace(path)


def get(path):
    try:
        return json.loads(Path(path).read_text())
    except (OSError, ValueError):
        return None


# What every page tells the test about itself, and how it takes commands.
SPY = """const home=location.origin,root=document.documentElement,plain=root.style.background,acts={
 blank(c){root.style.background=c.on?'#c219a0':plain;document.body.style.opacity=c.on?0:''},
 top(c){scrollTo({top:c.y,behavior:'instant'});top_=scrollY},
 cut(c){const all=[...document.querySelectorAll('p,li,tr')].filter(e=>{const r=e.getBoundingClientRect();return r.height>16&&r.left<c.x&&c.x<r.right});all[all.length>>1].remove()}};
let wheels=0,keys=0,clicks=0,point=null,seen=0,last='',due=0,top_=0,still=true,same=0,place=0;
// Still: the page has drawn itself three times at one place since the wheel turned or it moved.
function look(){if(scrollY===place)same++;else{same=0;place=scrollY}still=same>2;if(!still)requestAnimationFrame(look)}
function moving(){same=0;if(still){still=false;requestAnimationFrame(look)}}
addEventListener('scroll',moving,{passive:true});
function tell(){const y=scrollY;top_=Math.max(top_,y);const s={y,high:top_,max:document.documentElement.scrollHeight-innerHeight,focus:document.hasFocus(),point,wheels,keys,clicks,still,
  size:[innerWidth,innerHeight],dpr:devicePixelRatio,seen,ready:document.readyState==='complete'};
 const t=JSON.stringify(s);if(t===last&&performance.now()<due)return;last=t;due=performance.now()+400;
 fetch(home+'/state',{method:'POST',body:t}).catch(()=>{})}
setInterval(tell,50);
addEventListener('mousemove',e=>{point=[e.clientX,e.clientY]},{passive:true});
addEventListener('wheel',e=>{wheels++;moving()},{passive:true});addEventListener('keydown',e=>{keys++});addEventListener('mousedown',e=>{clicks++},true);
new EventSource(home+'/commands').onmessage=e=>{const c=JSON.parse(e.data);if(c.id<=seen)return;acts[c.do](c);seen=c.id;tell()};"""
PAGE = """<!doctype html><html><head><meta charset=utf-8><title>put.gd scroll page</title><style>
html{background:#c219a0;scrollbar-width:BARS;overflow-anchor:none}body{margin:0;font:18px sans-serif;color:#0a0f1c}
#rows{position:relative;margin-left:LEFTpx;width:WIDTHpx;padding:HEADpx 0 FOOTpx}
.r{position:relative;height:40px;overflow:hidden}.r b{position:absolute;left:16px;top:9px;font-weight:400;white-space:nowrap;width:184px;overflow:hidden}
.r i{position:absolute;top:0;height:40px}.bar{position:fixed;left:LEFTpx;width:WIDTHpx;color:#fff;z-index:2}
#cover{position:fixed;background:#777;z-index:3;display:none}
</style></head><body><div id=rows></div><div id=cover></div><script>
const S=SPEC,rows=document.getElementById('rows'),cover=document.getElementById('cover');
function row(bars,cells,n,text,colour){const e=document.createElement('div');e.className='r';e.dataset.n=n;e.style.background=colour;
 let h='<b>'+text+'</b><i style="left:208px;width:312px;background:#fff"></i>';
 for(let i=0;i<S.bits;i++)if(bars>>i&1)h+=`<i style="left:${208+24*i}px;width:24px;background:#000"></i>`;
 cells.forEach((c,i)=>{const x=528+16*i;h+=`<i style="left:${x}px;width:${Math.min(16,S.width-x)}px;background:rgb(${c})"></i>`});
 e.innerHTML=h;return e}
const page=S.page.map(r=>row(r.code,r.cells,r.n,r.text,r.colour));rows.append(...page);
for(const b of S.fixed){const e=row(b.code,[],b.n,b.text,b.colour);e.className='r bar';e.style.position='fixed';e.style.top=b.top+'px';e.style.height=b.height+'px';document.body.append(e)}
document.body.style.paddingTop=S.top+'px';
const tail=()=>{document.body.style.paddingBottom=Math.max(0,innerHeight-S.top-S.height)+'px'};tail();addEventListener('resize',tail);
SPY
const at=n=>page.find(e=>e.dataset.n==n);
function foreign(on){let f=document.getElementById('foreign');if(!on){f&&f.remove();return}
 if(f)return;f=document.createElement('div');f.id='foreign';f.style=`position:fixed;left:${S.left}px;top:${S.top}px;width:${S.width}px;height:${S.height}px;z-index:4;background:#7d5a18;color:#fed;font:60px sans-serif`;
 f.textContent='Another page';document.body.append(f)}
const act={
 drop(c){for(const n of c.rows)at(n).remove()},
 repeat(c){at(c.rows[c.rows.length-1]).after(...c.rows.map(n=>at(n).cloneNode(true)))},
 insert(c){for(let i=0;i<c.count;i++){const e=document.createElement('div');e.className='r';e.style.background=i%2?'#d8c39a':'#f4e6c2';e.textContent='New paragraph '+i;at(c.before).before(e)}},
 freeze(){const y=scrollY;addEventListener('wheel',e=>e.preventDefault(),{passive:false});addEventListener('keydown',e=>e.preventDefault());addEventListener('scroll',()=>scrollTo({top:y,behavior:'instant'}))},
 cover(c){Object.assign(cover.style,{display:'block',left:c.rect[0]+'px',top:c.rect[1]+'px',width:c.rect[2]+'px',height:c.rect[3]+'px'})},
 glide(c){clearInterval(window.gliding);if(c.on)window.gliding=setInterval(()=>scrollBy({top:10,behavior:'instant'}),100)},
 foreign(c){foreign(c.on)}};
Object.assign(acts,act);
</script></body></html>"""


def label(row):
    return f"Row {row:04} " + ("saved picture", "numbered line", "plain sample", "test content")[row % 4]


def page_html(spec):
    cells = max(0, -(-(spec["width"] - 528) // 16))
    data = {**spec, "bits": BITS,
            "page": [{"n": n, "code": code(n), "text": label(n), "colour": "rgb%s" % (BACKGROUND[n % 2],),
                      "cells": ["%d,%d,%d" % cell(n, c) for c in range(cells)]} for n in range(spec["rows"])],
            "fixed": [{"n": n, "code": code(n), "text": text, "colour": "rgb%s" % (BAR_COLOUR[n],),
                       "top": top, "height": height} for n, text, top, height in (
                          (HEADER, "Page header", spec["top"], spec["header"]),
                          (FOOTER, "Page footer", spec["top"] + spec["height"] - spec["footer"], spec["footer"])) if height]}
    page = PAGE.replace("SPY", SPY).replace("BARS", "none" if spec.get("bare") else "auto")
    for name, value in (("LEFT", spec["left"]), ("WIDTH", spec["width"]), ("HEAD", spec["header"]), ("FOOT", spec["footer"])):
        page = page.replace(name + "px", f"{value}px")
    return page.replace("SPEC", json.dumps(data), 1).encode()


def copied_html(url):
    """A public page as it is now, without its scripts: it keeps its layout, styles and pictures, and no longer changes."""
    import re
    import urllib.request
    asked = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0 (X11; Linux x86_64) page-layout-test"})
    with urllib.request.urlopen(asked, timeout=30) as reply:
        text = reply.read(20_000_000).decode(reply.headers.get_content_charset() or "utf-8", "replace")
    text = re.sub(r"(?is)<script\b.*?</script\s*>|<noscript\b.*?</noscript\s*>|<meta[^>]+http-equiv[^>]*>|<base\b[^>]*>", "", text)
    text = re.sub(r"(?i)\bloading\s*=\s*[\"']?lazy[\"']?", "", text)
    text = re.sub(r"(?i)<head\b[^>]*>", lambda m: m.group() + f'<base href="{url}">', text, count=1)
    return f"{text}<style>html{{overflow-anchor:none;scroll-behavior:auto!important}}</style><script>{SPY}</script>".encode()


def serve_page(folder, spec):
    from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
    body = copied_html(spec["copy"]) if spec.get("copy") else page_html(spec)

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def reply(self, content, kind):
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(content)))
            self.end_headers()
            self.wfile.write(content)

        def do_GET(self):
            if self.path == "/commands":
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Connection", "close")
                self.end_headers()
                sent = 0
                try:
                    while True:
                        command = get(folder / "command.json")
                        if command and command["id"] != sent:
                            sent = command["id"]
                            self.wfile.write(f"data: {json.dumps(command)}\n\n".encode())
                            self.wfile.flush()
                        time.sleep(.03)
                except OSError:
                    return
            elif self.path == "/":
                self.reply(body, "text/html")
            else:
                self.send_error(404)

        def do_POST(self):
            state = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            with lock:
                put(folder / "state.json", {**state, "at": time.time()})
            self.reply(b"", "text/plain")

    lock = threading.Lock()
    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    put(folder / "address.json", {"url": f"http://127.0.0.1:{server.server_port}/"})
    server.serve_forever()


# --- text views: 8 columns of number, then two characters per bar, then coloured text ---

TEXT_LEAD, TEXT_TAIL = 9, 24
MONO = "DejaVu Sans Mono"


def text_line(row):
    return f"{row:07}  " + "  " * BITS + " " + f"line {row} of a long text ".ljust(TEXT_TAIL)


def text_spans(row):
    """(first column, last column, background) of each bar."""
    value = code(row)
    for bit in range(BITS):
        yield TEXT_LEAD + 2 * bit, TEXT_LEAD + 2 * bit + 2, "#000000" if value >> bit & 1 else "#ffffff"


def asked(folder, seen, blank):
    """The rows a command wants gone, and the number of the last command. BLANK(True) leaves only the backdrop."""
    try:
        command = json.loads((folder / "command.json").read_text())
    except (OSError, ValueError):
        return [], seen
    if command["do"] == "blank" and command["id"] > seen:
        blank(command["on"])
    return (sorted(command["rows"], reverse=True) if command["do"] == "drop" and command["id"] > seen else []), command["id"]


def gtk_view(folder, spec):
    import gi
    gi.require_version("Gtk", "4.0")
    gi.require_version("Gdk", "4.0")
    from gi.repository import Gdk, GLib, Gtk
    state = {"wheels": 0, "keys": 0, "clicks": 0, "point": None, "high": 0, "seen": 0}
    style = Gtk.CssProvider()
    style.load_from_data(b"window{background:#c219a0} textview{font:15px 'DejaVu Sans Mono'}")
    Gtk.StyleContext.add_provider_for_display(Gdk.Display.get_default(), style, 800)
    window = Gtk.Window(title="put.gd scroll page")
    view = Gtk.TextView(editable=False, cursor_visible=False, wrap_mode=Gtk.WrapMode.NONE)
    buffer = view.get_buffer()
    buffer.set_text("\n".join(map(text_line, range(spec["rows"]))))
    tags = {c: buffer.create_tag(None, background=c) for c in ("#000000", "#ffffff")}
    for row in range(spec["rows"]):
        for first, last, colour in text_spans(row):
            buffer.apply_tag(tags[colour], buffer.get_iter_at_line_offset(row, first)[1],
                             buffer.get_iter_at_line_offset(row, last)[1])
    scroller = Gtk.ScrolledWindow(overlay_scrolling=False, vscrollbar_policy=Gtk.PolicyType.EXTERNAL,
                                  hscrollbar_policy=Gtk.PolicyType.EXTERNAL, child=view,
                                  halign=Gtk.Align.START, valign=Gtk.Align.START,
                                  margin_start=spec["left"], margin_top=spec["top"])
    scroller.set_size_request(spec["width"], spec["height"])
    window.set_child(scroller)
    (window.maximize if spec.get("window") else window.fullscreen)()
    moved = Gtk.EventControllerMotion()
    moved.connect("motion", lambda _c, x, y: state.update(point=[x, y]))
    window.add_controller(moved)
    wheel = Gtk.EventControllerScroll(flags=Gtk.EventControllerScrollFlags.VERTICAL, propagation_phase=Gtk.PropagationPhase.CAPTURE)
    wheel.connect("scroll", lambda *_: state.update(wheels=state["wheels"] + 1) and False)
    window.add_controller(wheel)
    pressed = Gtk.GestureClick(button=0, propagation_phase=Gtk.PropagationPhase.CAPTURE)
    pressed.connect("pressed", lambda *_: state.update(clicks=state["clicks"] + 1))
    window.add_controller(pressed)

    def blank(on):
        scroller.set_opacity(0 if on else 1)
        if on:
            return
        # The glow at the end stood still while the page was away. The page that is compared with a picture has none.
        scroller.set_kinetic_scrolling(False)
        adjustment = scroller.get_vadjustment()
        y = adjustment.get_value()
        adjustment.set_value(y - 1)
        adjustment.set_value(y)
        scroller.set_kinetic_scrolling(True)

    def tell():
        gone, state["seen"] = asked(folder, state["seen"], blank)
        for row in gone:
            buffer.delete(buffer.get_iter_at_line(row)[1], buffer.get_iter_at_line(row + 1)[1])
        adjustment = scroller.get_vadjustment()
        first, second = (view.get_iter_location(buffer.get_iter_at_line(n)[1]) for n in (0, 1))
        bar = [view.get_iter_location(buffer.get_iter_at_line_offset(0, TEXT_LEAD + 2 * n)[1]).x for n in (0, BITS)]
        y = adjustment.get_value()
        whole = spec["height"] // max(1, second.y - first.y) * (second.y - first.y)
        if second.y > first.y and scroller.get_height() != whole:
            scroller.set_size_request(spec["width"], whole)
        state["high"] = max(state["high"], y)
        put(folder / "state.json", {**state, "y": y, "max": adjustment.get_upper() - adjustment.get_page_size(),
            "focus": window.is_active(), "size": [window.get_width(), window.get_height()], "dpr": window.get_scale_factor(),
            "ready": first.height > 0, "at": time.time(),
            "row": second.y - first.y, "tall": scroller.get_height(), "code_x": bar[0], "pitch": (bar[1] - bar[0]) / BITS})
        return True

    GLib.timeout_add(50, tell)
    window.present()
    GLib.MainLoop().run()


def qt_view(folder, spec):
    from PyQt6.QtCore import QEvent, QObject, Qt, QTimer
    from PyQt6.QtGui import QColor, QFont, QTextCharFormat, QTextCursor
    from PyQt6.QtWidgets import QApplication, QPlainTextEdit, QWidget
    state = {"wheels": 0, "keys": 0, "clicks": 0, "point": None, "high": 0, "seen": 0}
    app = QApplication(["putgd-scroll-page"])
    window = QWidget()
    window.setWindowTitle("put.gd scroll page")
    window.setStyleSheet("QWidget{background:#c219a0} QPlainTextEdit{background:#fbfbfb;color:#111;border:0}")
    view = QPlainTextEdit(window)
    font = QFont(MONO)
    font.setPixelSize(15)
    view.setFont(font)
    view.setReadOnly(True)
    view.setLineWrapMode(QPlainTextEdit.LineWrapMode.NoWrap)
    for which in ("setVerticalScrollBarPolicy", "setHorizontalScrollBarPolicy"):
        getattr(view, which)(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
    view.setPlainText("\n".join(map(text_line, range(spec["rows"]))))
    cursor = QTextCursor(view.document())
    cursor.beginEditBlock()
    for row in range(spec["rows"]):
        start = view.document().findBlockByNumber(row).position()
        for first, last, colour in text_spans(row):
            shape = QTextCharFormat()
            shape.setBackground(QColor(colour))
            cursor.setPosition(start + first)
            cursor.setPosition(start + last, QTextCursor.MoveMode.KeepAnchor)
            cursor.mergeCharFormat(shape)
    cursor.endEditBlock()
    view.setGeometry(spec["left"], spec["top"], spec["width"], spec["height"])
    view.document().setDocumentMargin(0)
    view.setMouseTracking(True)

    class Watch(QObject):
        def eventFilter(self, _object, event):
            if event.type() == QEvent.Type.Wheel:
                state["wheels"] += 1
            elif event.type() == QEvent.Type.MouseButtonPress:
                state["clicks"] += 1
            elif event.type() == QEvent.Type.MouseMove:
                point = window.mapFromGlobal(event.globalPosition())
                state["point"] = [point.x(), point.y()]
            return False

    watch = Watch()
    app.installEventFilter(watch)

    def place(row, column):
        at = QTextCursor(view.document().findBlockByNumber(row))
        at.setPosition(at.position() + column)
        return view.cursorRect(at)

    def tell():
        gone, state["seen"] = asked(folder, state["seen"], lambda on: view.setVisible(not on))
        for row in gone:
            line = QTextCursor(view.document().findBlockByNumber(row))
            line.movePosition(QTextCursor.MoveOperation.NextBlock, QTextCursor.MoveMode.KeepAnchor)
            line.removeSelectedText()
        bar = view.verticalScrollBar()
        top = view.firstVisibleBlock().blockNumber()
        row = view.blockBoundingRect(view.document().findBlockByNumber(0)).height()
        whole = int(spec["height"] // row * row)
        if view.height() != whole:
            view.resize(spec["width"], whole)
        state["high"] = max(state["high"], bar.value() * row)
        put(folder / "state.json", {**state, "y": bar.value() * row, "max": bar.maximum() * row, "focus": window.isActiveWindow(),
            "size": [window.width(), window.height()], "dpr": window.devicePixelRatioF(), "ready": True, "at": time.time(),
            "row": row, "tall": view.height(), "blank": bar.maximum() * row + view.height() - view.blockCount() * row, "offset": view.contentOffset().y(), "code_x": place(top, TEXT_LEAD).x(),
            "pitch": (place(top, TEXT_LEAD + 2 * BITS).x() - place(top, TEXT_LEAD).x()) / BITS})

    timer = QTimer()
    timer.timeout.connect(tell)
    timer.start(50)
    window.showFullScreen()
    app.exec()


# --- the person's hand ---

class Stuck(Exception):
    """The input did not do on the page what it does for a person."""


class Touchpad:
    """Two fingers on a touchpad of 100 by 60 mm, as the kernel reports a real one."""

    WIDE, TALL, PER_MM = 4000, 2400, 40
    TOUCH, FINGER, TWO, LEFT = 0x14A, 0x145, 0x14D, 0x110
    X, Y, SLOT, MT_X, MT_Y, MT_ID = 0x00, 0x01, 0x2F, 0x35, 0x36, 0x39

    def __init__(self, name):
        import fcntl
        import struct
        import uinput
        self.u = uinput
        self.fd = os.open("/dev/uinput", os.O_WRONLY | os.O_NONBLOCK)
        fcntl.ioctl(self.fd, uinput.UI_SET_EVBIT, uinput.EV_KEY)
        for code in (self.TOUCH, self.FINGER, self.TWO, self.LEFT):
            fcntl.ioctl(self.fd, uinput.UI_SET_KEYBIT, code)
        for prop in (0, 2):   # it moves a pointer, and its whole surface is the button
            fcntl.ioctl(self.fd, 0x4004556E, prop)
        fcntl.ioctl(self.fd, uinput.UI_SET_EVBIT, 3)
        for code, top, per_mm in ((self.X, self.WIDE, self.PER_MM), (self.Y, self.TALL, self.PER_MM), (self.SLOT, 4, 0),
                                  (self.MT_X, self.WIDE, self.PER_MM), (self.MT_Y, self.TALL, self.PER_MM), (self.MT_ID, 65535, 0)):
            fcntl.ioctl(self.fd, 0x401C5504, struct.pack("<HHiiiiii", code, 0, 0, 0, top, 0, 0, per_mm))
        fcntl.ioctl(self.fd, uinput.UI_DEV_SETUP, struct.pack("<HHHH80sI", 0x03, 0x1209, 0x7090, 1, (name + " touchpad").encode(), 0))
        fcntl.ioctl(self.fd, uinput.UI_DEV_CREATE)
        self.touches = 0

    def _send(self, *events):
        for kind, code, value in (*events, (self.u.EV_SYN, 0, 0)):
            self.u._event(self.fd, kind, code, value)

    def swipe(self, distance):
        """Both fingers down, DISTANCE px of the pad up or down in about 0.4 s, a short stop, and off again."""
        start = self.TALL // 2 - distance // 2
        fingers = ((0, 1700), (1, 2300))
        for slot, x in fingers:
            self.touches += 1
            self._send((3, self.SLOT, slot), (3, self.MT_ID, self.touches), (3, self.MT_X, x), (3, self.MT_Y, start),
                       *(((1, self.TOUCH, 1), (1, self.FINGER, 1), (3, self.X, x), (3, self.Y, start)) if slot == 0 else
                         ((1, self.FINGER, 0), (1, self.TWO, 1))))
        for step in range(1, 41):
            time.sleep(.01)
            y = start + distance * step // 40
            self._send(*(e for slot, x in fingers for e in ((3, self.SLOT, slot), (3, self.MT_X, x), (3, self.MT_Y, y))), (3, self.Y, y))
        time.sleep(.12)   # held still, so the page does not coast on
        self._send((3, self.SLOT, 0), (3, self.MT_ID, -1), (3, self.SLOT, 1), (3, self.MT_ID, -1), (1, self.TOUCH, 0), (1, self.TWO, 0))

    def close(self):
        import fcntl
        fcntl.ioctl(self.fd, self.u.UI_DEV_DESTROY)
        os.close(self.fd)


class Hand:
    """A real mouse, keyboard and touchpad, steered by what the page says it received."""

    def __init__(self, folder):
        from uinput import Devices
        self.folder = folder
        self.devices = Devices("putgd-scroll")
        self.pad = Touchpad("putgd-scroll")

    SILENT = 10     # seconds without a word from the page
    ARRIVED = 60    # seconds for the way to a point
    DEAF = 8        # seconds a page that has said nothing yet gets to tell of one push

    def state(self):
        value = get(self.folder / "state.json")
        silent = time.time() - value["at"] if value else None
        # A browser that draws in software on a busy host was silent for more than three seconds, twice (Debian's guest, 2026-12-23).
        if silent is None or silent > self.SILENT:
            raise Stuck("the page stopped answering" + ("" if silent is None else f": its last word is {silent:.0f} s old"))
        return value

    def halt(self):
        return (self.folder / "halt").exists()

    def rest(self, seconds):
        end = time.time() + seconds
        while time.time() < end and not self.halt():
            time.sleep(.02)

    def to(self, x, y, near=12):
        """Move there the way a hand does: push, wait until the page tells where that went, correct. One told to stop stays where it is.

        Only one push is on its way at a time, so the page's next word is about that one, however late it comes. How far a push goes
        is measured: pushes for a common mouse covered so little of the way at 125% on Mint that the minute was up 24 px beside the
        point (2026-12-23). A model of it stops there when the page tells only every two or three seconds."""
        began, until = time.time(), time.time() + self.ARRIVED
        at, gain, care, slowest, pushes, corners = self.state()["point"], None, .8, 0, 0, 0
        if at is None:       # no mouse has moved over it so far
            self.devices.rel(3, 2)
            at = self.told(None, .4)
        while time.time() < until and not self.halt():
            if at is None:       # it is somewhere beside the page
                corners += 1
                at = self.come_in(None, until)
                continue
            way = x - at[0], y - at[1]
            if max(map(abs, way)) <= near:
                return
            # Acceleration makes a long push go further than a short one, so push less than the way left, and still less after going past it.
            part, most = (.6, 90) if gain is None else (care / gain, max(90, min(400, 200 / gain)))
            push = [round(max(-most, min(most, v * part))) or (v > 0) - (v < 0) for v in way]
            sent = time.time()
            self.devices.rel(*push)
            pushes += 1
            now = self.told(at, self.DEAF if not slowest else min(self.DEAF, max(2, 4 * slowest)))
            if self.halt():
                return
            if now != at:
                slowest = max(slowest, time.time() - sent)
                moved = now[0] - at[0], now[1] - at[1]
                went = max(map(abs, moved)) / max(map(abs, push))
                if moved[0] * push[0] + moved[1] * push[1] <= 0 or not (gain or 1) / 3 < went < (gain or 1) * 3:
                    # That was the word about an earlier push, or something else moved the pointer: from here on in step again.
                    heard, wait = now, min(self.DEAF, max(1, 3 * slowest))
                    now = self.steady(now, wait)
                    if now != heard:
                        slowest = max(slowest, time.time() - sent - wait)
                gain = max(.05, min(20, max((gain or 1) / 3, min((gain or 1) * 3, went))))
                if way[0] * (x - now[0]) + way[1] * (y - now[1]) < 0:
                    care = max(.2, care / 2)
                at = now
            else:
                # It is beside the page, or the page was silent while the hand pushed on (#3413).
                corners += 1
                at = self.come_in(at, until)
        if self.halt():
            return
        raise Stuck("the pointer never reached the page" + ("" if at is None else f"'s point {x},{y}: at the end it was at {at[0]:.0f},{at[1]:.0f}")
                    + f" ({pushes} pushes in {time.time() - began:.0f} s, {corners} times in from the corner; the page's slowest answer took {slowest:.1f} s"
                    + ("" if gain is None else f"; one step of the mouse was {gain:.2f} px") + ")")

    def pause(self, seconds):
        end = time.time() + seconds
        while time.time() < end and not self.halt():
            time.sleep(min(.05, max(.001, end - time.time())))

    def told(self, before, seconds):
        """The page's word about the pointer, as soon as it is another one than BEFORE, or BEFORE after SECONDS."""
        end = time.time() + seconds
        while True:
            self.pause(.05)
            point = self.state()["point"]
            if point != before or time.time() >= end or self.halt():
                return point

    def steady(self, at, seconds):
        """The page's word about the pointer once it has been the same for SECONDS."""
        while not self.halt():
            now = self.told(at, seconds)
            if now == at:
                break
            at = now
        return at

    def come_in(self, before, until):
        """From the corner no desktop has an action on, until the page says another point than BEFORE. Returns where it then is."""
        pushes = 0
        while time.time() < until and not self.halt():
            # From the corner again before it has crossed the page: until then the page may only have been silent.
            self.devices.rel(*((30, -30) if pushes % 16 else (-6000, 6000)))
            pushes += 1
            now = self.told(before, .4)
            if now != before:
                return now
        return before

    def notch(self, step):
        before = self.state()
        if not before["focus"]:
            raise Stuck("the page lost the keyboard focus")
        self.devices.wheel(step)
        return before

    LATE = 2        # seconds: a page that doesn't move or never rests is scrolled on

    @staticmethod
    def drawn(before, after):
        """The last notch moved the page, and it stands and is drawn there. A text view doesn't say."""
        return "still" not in after or after["still"] and after["y"] != before["y"]

    def scroll(self, to, bursts, pause=.23, between=.34):
        """Wheel until the page is at ``to`` ("end", "start" or px), in uneven bursts."""
        turn, quiet, place = 0, 0, self.state()["y"]
        done = (lambda y, g: y <= g) if to == "start" or to != "end" and to < place else (lambda y, g: y >= g)
        while not self.halt():
            for _ in range(abs(bursts[turn % len(bursts)])):
                now = self.state()
                goal = now["max"] if to == "end" else 0 if to == "start" else min(to, now["max"])
                if self.halt() or abs(now["y"] - goal) < 1 or done(now["y"], goal):
                    self.rest(.5)
                    return
                before = self.notch(-1 if goal > now["y"] else 1)
                self.rest(pause)
                after = self.state()
                # A big page on a guest that draws in software hears of a notch late (Ubuntu, 2026-12-23): no further one until then.
                for _ in range(40):
                    if after["wheels"] != before["wheels"] or self.halt():
                        break
                    time.sleep(.05)
                    after = self.state()
                # A person sees where the page is before the finger goes on. Debian's guest drew so late that two notches fell
                # between two pictures: 786 px at once in a region of 780, and nobody can put those together (2026-12-23).
                # This waits for the page alone, never for put.gd; a page that is drawn in time has come to rest by now, or nearly.
                late = time.time() + self.LATE
                while after["wheels"] != before["wheels"] and not self.drawn(before, after) and time.time() < late and not self.halt():
                    time.sleep(.05)
                    after = self.state()
                if after["wheels"] == before["wheels"]:
                    quiet += 1
                    if quiet > 5:
                        raise Stuck("the wheel never reached the page")
                elif after["y"] == before["y"]:
                    quiet += 1
                    if quiet > 5:
                        raise Stuck("the page did not move with the wheel")
                else:
                    quiet = 0
            turn += 1
            self.rest(between)

    def wheel(self, notches, pause=.23):
        for _ in range(abs(notches)):
            if self.halt():
                return
            self.notch(1 if notches > 0 else -1)
            self.rest(pause)

    def key(self, name, times=1, pause=.5):
        for _ in range(times):
            if self.halt():
                return
            if not self.state()["focus"]:
                raise Stuck("the page lost the keyboard focus")
            self.devices.key(name, True)
            time.sleep(.04)
            self.devices.key(name, False)
            self.rest(pause)

    def chord(self, *names):
        for name in names:
            self.devices.key(name, True)
            time.sleep(.03)
        for name in reversed(names):
            self.devices.key(name, False)
            time.sleep(.03)

    def touchpad(self, to):
        """Two fingers on the touchpad until the page is at ``to`` px, whichever way this desktop turns it."""
        way, wrong = -1, 0
        while not self.halt():
            before = self.state()["y"]
            if before >= min(to, self.state()["max"]):
                return
            self.pad.swipe(way * 450)   # short, so no swipe runs into the page's end and bounces there
            self.rest(.35)
            after = self.state()["y"]
            if after <= before:
                wrong += 1
                way = -way
                if wrong > 3:
                    raise Stuck("the touchpad never moved the page")

    def arrows(self, to):
        """The Down key until the page is at ``to`` px."""
        still = 0
        while not self.halt() and self.state()["y"] < min(to, self.state()["max"]):
            before = self.state()["y"]
            self.key("down", pause=.12)
            still = still + 1 if self.state()["y"] == before else 0
            if still > 8:
                raise Stuck("the Down key never moved the page")

    def wiggle(self, seconds):
        """A hand that has not let go of the mouse yet."""
        end, way = time.time() + seconds, 3
        while time.time() < end and not self.halt():
            self.devices.rel(way, 0)
            way = -way
            time.sleep(.05)

    def click(self):
        self.devices.button("left", True)
        time.sleep(.08)
        self.devices.button("left", False)

    def nudge(self, dx, dy):
        for _ in range(6):
            self.devices.rel(dx / 6, dy / 6)
            time.sleep(.02)

    def drag(self, start, to, fastest=400):
        """Take the page's own scrollbar at ``start`` and pull until the page is at ``to`` px.

        FASTEST is in px of the mouse 30 times a second. A fast pull overshoots and swings back.
        """
        self.to(*start, near=3)
        if self.halt():
            return
        self.devices.button("left", True)
        until = time.time() + self.ARRIVED
        try:
            while time.time() < until:
                now = self.state()
                goal = now["max"] if to == "end" else to
                if self.halt() or abs(goal - now["y"]) < 60:
                    break
                gap = (goal - now["y"]) * now["size"][1] / (now["max"] + now["size"][1])
                self.devices.rel(0, round(max(-fastest, min(fastest, gap * .7))) or (1 if gap > 0 else -1))
                # A person sees where the page went before pulling on; a slow one was pulled to and fro past the place (#3413).
                for _ in range(20):
                    time.sleep(.03)
                    if self.halt() or self.state()["y"] != now["y"]:
                        break
            else:
                raise Stuck(f"the scrollbar could not be dragged there: the page is at {now['y']:.0f} px instead of {goal:.0f}")
        finally:
            self.devices.button("left", False)
        self.rest(.4)

    def run(self):
        done = 0
        started = time.time()
        while not (self.folder / "stop").exists() and time.time() - started < 1200:
            plan = get(self.folder / "hand.json")
            if not plan or plan["id"] == done:
                time.sleep(.03)
                continue
            result = {"id": plan["id"], "steps": 0}
            try:
                for name, *values in plan["steps"]:
                    if self.halt():
                        break
                    getattr(self, name)(*values)
                    result["steps"] += 1
            except Stuck as error:
                result["stuck"] = str(error)
            done = plan["id"]
            put(self.folder / "hand-done.json", result)


def hand(folder):
    if not os.access("/dev/uinput", os.W_OK):
        if os.geteuid() == 0:
            raise SystemExit("no /dev/uinput")
        os.execvp("sudo", ["sudo", "-n", sys.executable, os.path.abspath(__file__), "hand", str(folder)])
    person = Hand(folder)  # opened as root where the device needs it, used as the desktop's user
    if os.geteuid() == 0:
        owner = folder.stat()
        os.setgroups([])
        os.setresgid(owner.st_gid, owner.st_gid, owner.st_gid)
        os.setresuid(owner.st_uid, owner.st_uid, owner.st_uid)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    put(folder / "hand-done.json", {"id": 0})
    try:
        person.run()
    finally:
        person.devices.close()
        person.pad.close()
        put(folder / "hand-gone.json", {})


if __name__ == "__main__":
    kind, where = sys.argv[1], Path(sys.argv[2])
    if kind == "hand":
        hand(where)
    else:
        {"page": serve_page, "gtk": gtk_view, "qt": qt_view}[kind](where, json.loads(sys.argv[3]))
