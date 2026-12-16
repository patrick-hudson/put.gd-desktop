#!/usr/bin/env python3
"""Encrypted-link vectors in real browsers (#2079).

Serves the pinned viewer (src/encrypt/viewer.html) on 127.0.0.1 and opens
tests/encrypt/harness.html in headless Firefox and Chromium. The harness encrypts every
vector with WebCrypto and checks the bytes equal the C++ containers in
tests/fixtures/encrypt/vectors.json, then opens each encrypted page as a recipient would:
inline and split forms, passphrase, wrong key, missing key, changed data, a missing
data file, and a file too large for the browser to read back (saved through the save picker,
or a plain message without one). Pages (#2179) open in both forms, encrypted and plain: every
item in order with its caption as text, an item without a caption with its number only, and an
item the browser can't read back leaving the others shown. A plain form that isn't a page opens
nothing. A page on a slow link says it's opening while its data downloads, never that it
didn't load; a page cut short, or whose script never runs, says it didn't load completely. The server records every request; a page that asks for anything but itself
and, in the split form, its one ./NAME.bin fails the run (the CSP check). Needs only
the Python standard library and the browsers.

    python3 tests/encrypt/browser_vectors.py [--browser firefox|chromium ...] [--timeout S]
"""
import argparse
import base64
import hashlib
import http.server
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
HERE = ROOT / "tests/encrypt"
VIEWER = (ROOT / "src/encrypt/viewer.html").read_bytes()
MARKER = b"<!--putgd-sealed-->"
VECTORS = json.loads((ROOT / "tests/fixtures/encrypt/vectors.json").read_text(encoding="utf-8"))
SPLIT_VECTORS = ("multi", "passphrase")
STATIC = {"/harness.html": ("text/html", HERE / "harness.html"), "/harness.js": ("text/javascript", HERE / "harness.js"),
          "/reference_encrypt.js": ("text/javascript", HERE / "reference_encrypt.js")}


# Test only, placed before the page's CSP: the browser can't read back the file the page puts
# together (as Chrome above about 256 MB), and a save picker records what the page writes.
LARGE = b"""<script>
Blob.prototype.arrayBuffer=function(){return Promise.reject(new DOMException("unreadable","NotReadableError"))};
window.showSaveFilePicker=async o=>{const parts=[];window.savedName=o&&o.suggestedName;
 return {createWritable:async()=>({write:async p=>{parts.push(new Uint8Array(p))},abort:async()=>{},
  close:async()=>{let n=0;for(const x of parts)n+=x.length;const all=new Uint8Array(n);n=0;for(const x of parts){all.set(x,n);n+=x.length}window.saved=all}})}};
</script>"""
NO_PICKER = LARGE.replace(b"window.showSaveFilePicker=async", b"window.showSaveFilePicker=undefined;window.unusedPicker=async")
# Test only: one page item (the one of UNREADABLE bytes) can't be read back; the rest can.
UNREADABLE = 3001
ONE_ITEM = (b"""<script>
(()=>{const slice=Blob.prototype.slice,read=Blob.prototype.arrayBuffer;
Blob.prototype.slice=function(...a){const r=slice.apply(this,a);if(this.size===%d||this.bad)r.bad=true;return r};
Blob.prototype.arrayBuffer=function(){return this.bad?Promise.reject(new DOMException("unreadable","NotReadableError")):read.call(this)}})();
</script>""" % UNREADABLE) + LARGE.replace(b"Blob.prototype.arrayBuffer=function(){return Promise.reject(new DOMException(\"unreadable\",\"NotReadableError\"))};\n", b"")
# The same with the page's one image as the item that can't be read back (its media is taken down too).
IMAGE_BYTES = {len(bytes.fromhex(it["content"]["hex"])) for v in VECTORS.get("pages", []) for it in v["items"] if it["type"] == "image/png"}
assert len(IMAGE_BYTES) == 1, "the page vectors share one image"
ONE_IMAGE = ONE_ITEM.replace(b"this.size===%d" % UNREADABLE, b"this.size===%d" % next(iter(IMAGE_BYTES)), 1)
ONE_ITEM_NO_PICKER = ONE_ITEM.replace(b"window.showSaveFilePicker=async", b"window.showSaveFilePicker=undefined;window.unusedPicker=async")
# Test only: an IntersectionObserver that never calls back, as a reader that renders a page once
# never gets the callback. What is on the first screen must load without it.
NO_OBSERVER = b"""<script>
window.IntersectionObserver=function(){this.observe=()=>{};this.unobserve=()=>{}};
</script>"""
# Test only: a one-shot reader at its worst. No observer callback and no blob read ever settles, so
# anything on the way to a first-screen item's source that waits for one shows up as a missing source.
STALLED = NO_OBSERVER + b"""<script>
Blob.prototype.arrayBuffer=function(){return new Promise(()=>{})};Blob.prototype.text=function(){return new Promise(()=>{})};
</script>"""
PAGES = {v["id"]: v for v in VECTORS.get("pages", [])}
# Test only: the first-screen text item fails its read-back check, and its text read fails only after
# that, so the late failure must not add its own note above Save to file.
TEXT_BYTES = {len(it["content"]["text"].encode()) for v in PAGES.values() for it in v["items"] if it["type"] == "text/plain"}
assert len(TEXT_BYTES) == 1, "the page vectors share one text item"
TEXT_LATE = (b"""<script>
(()=>{const n=%d,slice=Blob.prototype.slice,read=Blob.prototype.arrayBuffer,text=Blob.prototype.text;
Blob.prototype.slice=function(...a){const r=slice.apply(this,a);if(this.size===n||this.bad)r.bad=true;return r};
Blob.prototype.arrayBuffer=function(){return this.bad?Promise.reject(new DOMException("unreadable","NotReadableError")):read.call(this)};
Blob.prototype.text=function(){return this.size===n||this.bad?new Promise((_,no)=>setTimeout(()=>no(new DOMException("unreadable","NotReadableError")),400)):text.call(this)}})();
</script>""" % TEXT_BYTES.pop()) + LARGE.replace(b"Blob.prototype.arrayBuffer=function(){return Promise.reject(new DOMException(\"unreadable\",\"NotReadableError\"))};\n", b"")


def plain_element(stream: bytes) -> bytes:
    return b'<script id="putgd-sealed" type="application/octet-stream" data-form="plain">' + base64.b64encode(stream) + b"</script>"


def page_html(element: bytes, before: bytes = b"") -> bytes:
    prefix, suffix = VIEWER.split(MARKER)
    if before:
        prefix = prefix.replace(b"<head>\n", b"<head>\n" + before + b"\n", 1)
    return prefix + element + suffix


def spaced(stream: bytes) -> bytes:
    """The plain page's stream with one space added to its manifest: valid JSON, not put.gd's bytes."""
    ml = int.from_bytes(stream[:4], "big")
    meta, bundle = json.loads(stream[4:4 + ml]), stream[4 + ml:]
    mlen = int.from_bytes(bundle[:4], "big")
    manifest = bundle[4:4 + mlen].replace(b'"v":1,', b'"v": 1,', 1)
    bundle = len(manifest).to_bytes(4, "big") + manifest + bundle[4 + mlen:]
    meta = json.dumps({"name": meta["name"], "size": len(bundle), "type": meta["type"]}, separators=(",", ":"), ensure_ascii=False).encode()
    return len(meta).to_bytes(4, "big") + meta + bundle


def page_form(vid: str, before: bytes = b"") -> bytes | None:
    v = PAGES.get(vid)
    if not v:
        return None
    if v["encrypt"]:
        element = b'<script id="putgd-sealed" type="application/octet-stream" data-form="inline">' + v["container"].encode() + b"</script>"
        return page_html(element, before)
    return page_html(plain_element(base64.b64decode(v["stream"])), before)


def page(container: bytes | None, split: bool = False, vid: str = "", before: bytes = b"") -> bytes:
    prefix, suffix = VIEWER.split(MARKER)
    if before:
        prefix = prefix.replace(b"<head>\n", b"<head>\n" + before + b"\n", 1)
    if split:
        prefix = prefix.replace(b"connect-src 'none'", b"connect-src 'self'")
        element = b'<script id="putgd-sealed" type="application/octet-stream" data-form="split" data-bin="' + vid.encode() + b'.bin"></script>'
    else:
        element = b'<script id="putgd-sealed" type="application/octet-stream" data-form="inline">' + base64.b64encode(container) + b"</script>"
    return prefix + element + suffix


class Run:
    def __init__(self):
        self.containers = {v["id"]: base64.b64decode(v["container"]) for v in VECTORS["vectors"] if v["container"]}
        self.requests = []
        self.result = None
        self.done = threading.Event()
        # The slow page's second half waits for the harness to say it has looked at the page mid-download.
        self.release = threading.Event()


def handler(run: Run):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def send(self, status, body=b"", kind="text/plain"):
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            path = self.path.split("?")[0]
            run.requests.append(path)
            if path in STATIC:
                kind, file = STATIC[path]
                return self.send(200, file.read_bytes(), kind)
            if path == "/vectors.json":
                return self.send(200, json.dumps(VECTORS).encode(), "application/json")
            match = re.fullmatch(r"/(large|large-nosave)/(\w+)\.html", path)
            if match and match.group(2) in run.containers:
                form, vid = match.groups()
                return self.send(200, page(None, True, vid, LARGE if form == "large" else NO_PICKER), "text/html")
            match = re.fullmatch(r"/(large|large-nosave)/(\w+)\.bin", path)
            if match and match.group(2) in run.containers:
                return self.send(200, run.containers[match.group(2)], "application/octet-stream")
            match = re.fullmatch(r"/(pageform|pageform-one|pageform-one-nosave|pageform-noobserver|pageform-stalled|pageform-textlate|pageform-oneimage)/(\w+)\.html", path)
            if match and match.group(2) in PAGES:
                before = {"pageform": b"", "pageform-one": ONE_ITEM, "pageform-one-nosave": ONE_ITEM_NO_PICKER,
                          "pageform-noobserver": NO_OBSERVER, "pageform-stalled": STALLED,
                          "pageform-textlate": TEXT_LATE, "pageform-oneimage": ONE_IMAGE}[match.group(1)]
                return self.send(200, page_form(match.group(2), before), "text/html")
            match = re.fullmatch(r"/(pageslow|pagecut|pagenoscript)/(\w+)\.html", path)
            if match and match.group(2) in PAGES:
                form, vid = match.groups()
                body = page_form(vid)
                if form == "pagenoscript":
                    # A script the page's CSP doesn't allow: it never runs, as when a page's script is blocked or broken.
                    blocked = re.sub(rb"script-src 'sha256-[^']*'", b"script-src 'sha256-" + base64.b64encode(bytes(32)) + b"='", body, count=1)
                    return self.send(200, blocked, "text/html")
                start = body.index(b'<script id="putgd-sealed"')
                middle = (start + body.index(b"</script>", start)) // 2
                self.send_response(200)
                self.send_header("Content-Type", "text/html")
                self.send_header("Cache-Control", "no-store")
                if form == "pageslow":
                    # Half the data, then a pause, as a large page on a slow link: the script has run, the data hasn't all arrived.
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body[:middle])
                    self.wfile.flush()
                    run.release.wait(30)
                    self.wfile.write(body[middle:])
                    return
                # Cut short in the middle of the data: the connection ends there, with no length to say so.
                self.end_headers()
                self.wfile.write(body[:middle])
                return
            match = re.fullmatch(r"/pagespaced/(\w+)\.html", path)
            if match and match.group(1) in PAGES and not PAGES[match.group(1)]["encrypt"]:
                return self.send(200, page_html(plain_element(spaced(base64.b64decode(PAGES[match.group(1)]["stream"])))), "text/html")
            match = re.fullmatch(r"/plainfile/(\w+)\.html", path)
            if match and match.group(1) in run.containers:
                # A single file in the plain form: the viewer shows only pages there.
                v = next(x for x in VECTORS["vectors"] if x["id"] == match.group(1))
                body = {"text": lambda c: c["text"].encode()}["text"](v["content"])
                meta = json.dumps({"name": v["name"], "size": len(body), "type": v["type"]}, separators=(",", ":")).encode()
                return self.send(200, page_html(plain_element(len(meta).to_bytes(4, "big") + meta + body)), "text/html")
            match = re.fullmatch(r"/(page|split|tampered|split-missing)/(\w+)\.html", path)
            if match and match.group(2) in run.containers:
                form, vid = match.groups()
                if form == "tampered":
                    data = bytearray(run.containers[vid])
                    data[len(data) // 2] ^= 1
                    return self.send(200, page(bytes(data)), "text/html")
                return self.send(200, page(run.containers[vid], form in ("split", "split-missing"), vid), "text/html")
            match = re.fullmatch(r"/split/(\w+)\.bin", path)
            if match and match.group(1) in run.containers:
                return self.send(200, run.containers[match.group(1)], "application/octet-stream")
            return self.send(404)

        def do_POST(self):
            path = self.path
            run.requests.append(path)
            body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
            match = re.fullmatch(r"/container/(\w+)", path)
            if match:
                run.containers[match.group(1)] = base64.b64decode(body)
                return self.send(204)
            if path == "/release":
                run.release.set()
                return self.send(204)
            if path == "/result":
                run.result = json.loads(body)
                self.send(204)
                run.done.set()
                return
            return self.send(404)
    return Handler


def browser_command(name: str, url: str, profile: str) -> list[str] | None:
    if name == "firefox":
        exe = shutil.which("firefox")
        return [exe, "--headless", "--no-remote", "--profile", profile, url] if exe else None
    for candidate in ("chromium", "chromium-browser", "google-chrome", "google-chrome-stable"):
        exe = shutil.which(candidate)
        if exe:
            # Ubuntu 24.04's AppArmor refuses Chrome's sandbox to an unprivileged CI user (and root needs it off too).
            sandbox = "--no-sandbox" if os.geteuid() == 0 or os.environ.get("CI") else "--disable-sync"
            return [exe, "--headless=new", f"--user-data-dir={profile}", "--no-first-run", "--no-default-browser-check",
                    "--disable-gpu", "--disable-extensions", "--disable-dev-shm-usage", sandbox, url]
    return None


ALLOWED = re.compile(r"^/(harness\.html|harness\.js|reference_encrypt\.js|vectors\.json|result|release|container/\w+|"
                     r"(pageslow|pagecut|pagenoscript|page|split|tampered|split-missing|large|large-nosave|pageform|pageform-one|pageform-one-nosave|pageform-noobserver|pageform-stalled|pageform-textlate|pageform-oneimage|pagespaced|plainfile)/\w+\.html|"
                     r"(split|split-missing|large|large-nosave)/\w+\.bin)$")


def one_shot(name: str, base: str, profile: str) -> list[str]:
    """Renders each page vector once, as a one-shot headless capture does (Chromium's --dump-dom
    under virtual time), and checks that every image on its first screen got its blob source, which
    the viewer sets as it builds the page. Plain pages only: a plain page is built inside the page's
    own script, before its load event, so this is exact; an encrypted page renders after WebCrypto,
    whose timing a single render can't fix, and the harness's stalled check covers both forms. A page that waits for a later rendering step shows empty
    items to such a reader (#2179: the plain form did). Text comes from an asynchronous read, so its
    arrival in one render is timing; the harness's observer-free check covers it."""
    problems = []
    for vid, v in PAGES.items():
        if v["encrypt"]:
            continue
        fragment = "#v1." + base64.urlsafe_b64encode(bytes.fromhex(v["link"])).decode().rstrip("=") if v["encrypt"] else ""
        command = browser_command(name, f"{base}/pageform/{vid}.html{fragment}", os.path.join(profile, "one-shot-" + vid))
        command[-1:-1] = ["--dump-dom", "--virtual-time-budget=10000", "--window-size=1280,1400"]
        try:
            dom = subprocess.run(command, capture_output=True, timeout=90).stdout.decode(errors="replace")
        except subprocess.TimeoutExpired:
            problems.append(f"{name}: one-shot {vid}: no DOM within 90 s")
            continue
        # The items' images; the zoom viewer's own image (#lb-img) gets a source only when it opens.
        images = [tag for tag in re.findall(r"<img\b[^>]*>", dom) if 'id="lb-img"' not in tag]
        if not images or not all('src="blob:' in tag for tag in images):
            problems.append(f"{name}: one-shot {vid}: first-screen items didn't load ({len(images)} images: {[('src=' in t) for t in images]})")
        else:
            print(f"  ok   {vid}: one-shot render loads the first screen")
    return problems


# Chromium's out-of-process network service can crash as the browser starts (#2283: twice on
# CI on 2026-12-02, about 25 ms after launch). Headless Chromium restarts the service but drops
# the first navigation, so the harness is never asked for. That crash is the browser's, before
# any of the viewer ran: it is detected by this line and no request yet, and the browser is
# started once more with a new profile. A second one fails the run by name.
NETWORK_CRASH = b"Network service crashed or was terminated"


def browser_output(path: str) -> bytes:
    # Its own descriptor: the browser writes through one that shares the writer's file offset.
    with open(path, "rb") as log:
        return log.read()


def attempt_browser(name: str, timeout: float, attempt: int) -> tuple[Run, list[str], bool]:
    """One start of the browser on the harness: the run, its problems so far, and whether the
    browser's network service crashed before the harness was asked for."""
    run = Run()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler(run))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_address[1]}/harness.html"
    problems = []
    crashed = False
    with tempfile.TemporaryDirectory(prefix=f"putgd-encrypt-{attempt}-") as profile:
        command = browser_command(name, url, profile)
        if not command:
            server.shutdown()
            return run, [f"{name}: not installed"], False
        path = os.path.join(profile, "browser.log")
        log = open(path, "wb")
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + timeout
            while not run.done.wait(max(0.0, min(0.2, deadline - time.monotonic()))):
                # The log first: a request that comes in while it is read then still counts.
                crash = NETWORK_CRASH in browser_output(path)
                if crash and not run.requests:
                    crashed = True
                    break
                if time.monotonic() >= deadline:
                    problems.append(f"{name}: no result within {timeout:.0f} s" + (" after its network service crashed" if crash else ""))
                    break
            if not run.done.is_set():
                print(f"{name} output (last lines):", *browser_output(path).decode(errors="replace").splitlines()[-20:], sep="\n  ")
                print(f"{name} requests: {run.requests[-10:]}")
            if name == "chromium" and not crashed:
                problems += one_shot(name, url.rsplit("/", 1)[0], profile)
        finally:
            process.terminate()
            try:
                process.wait(10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            server.shutdown()
            log.close()
    return run, problems, crashed


def run_browser(name: str, timeout: float) -> list[str]:
    for attempt in (1, 2):
        run, problems, crashed = attempt_browser(name, timeout, attempt)
        if not crashed:
            break
        if attempt == 1:
            print(f"{name}: its network service crashed before it loaded the harness; starting it once more with a new profile (#2283)")
        else:
            problems.append(f"{name}: its network service crashed before it loaded the harness, twice")
    else:
        return problems
    if any(problem.endswith("not installed") for problem in problems):
        return problems
    result = run.result or {"results": [], "userAgent": "?"}
    print(f"{name}: {result['userAgent']}")
    for entry in result["results"]:
        mark = "ok  " if entry["ok"] else "FAIL"
        print(f"  {mark} {entry['id']}: {entry['check']}" + ("" if entry["ok"] else f" ({entry['detail'][:300]})"))
        if not entry["ok"]:
            problems.append(f"{name}: {entry['id']}: {entry['check']}")
    if run.result and len(result["results"]) < 40:
        problems.append(f"{name}: only {len(result['results'])} checks ran")
    # The CSP check: nothing but the harness, the pages and the split page's one data file.
    for path in run.requests:
        if not ALLOWED.match(path):
            problems.append(f"{name}: unexpected request {path}")
    for vid in SPLIT_VECTORS:
        bins = run.requests.count(f"/split/{vid}.bin")
        if run.result and bins != 1:
            problems.append(f"{name}: the {vid} split page asked for its data {bins} times, not once")
    return problems


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--browser", action="append", choices=["firefox", "chromium"])
    parser.add_argument("--timeout", type=float, default=240)
    parser.add_argument("--allow-missing", action="store_true", help="skip a browser that isn't installed")
    options = parser.parse_args()
    digest = hashlib.sha256(VIEWER).hexdigest()
    print(f"viewer sha256 {digest}")
    problems = []
    for name in options.browser or ["firefox", "chromium"]:
        found = run_browser(name, options.timeout)
        if options.allow_missing:
            found = [p for p in found if not p.endswith("not installed")]
        problems += found
    for problem in problems:
        print(problem, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
