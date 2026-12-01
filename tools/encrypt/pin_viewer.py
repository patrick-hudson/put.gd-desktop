#!/usr/bin/env python3
"""Pin the recipient viewer page (#2079, #2179).

The viewer's Content-Security-Policy allows its one inline script and one inline
style by SHA-256 only. After an edit to either, this rewrites the two hashes in
src/encrypt/viewer.html, writes the page's own SHA-256 into src/encrypt/EncryptPage.cpp
(viewerSha256) and prints it for the design document.

Links already shared carry their own copy of the viewer they were made with, and
putgd-cli open checks a page against it byte for byte, so a released viewer is never
dropped: when the pin changes, the previous viewer is kept as
src/encrypt/viewers/<sha256>.html (from that file, or from git HEAD's viewer.html) and
its pin is appended to earlierViewerSha256. `--replace` drops the previous pin instead,
only for a viewer that was never released. `--check` changes nothing and fails when a
hash is out of date or an earlier viewer is missing, changed or unlisted; CI runs it.
"""
import argparse
import base64
import hashlib
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
VIEWER = ROOT / "src/encrypt/viewer.html"
EARLIER = ROOT / "src/encrypt/viewers"
PAGE = ROOT / "src/encrypt/EncryptPage.cpp"
LIST = re.compile(r"( // earlier-viewers-begin\n)(.*?)( // earlier-viewers-end\n)", re.S)


def csp_hash(text: str) -> str:
    return base64.b64encode(hashlib.sha256(text.encode("utf-8")).digest()).decode()


# The one policy the viewer may carry; only the two hashes change.
CSP = re.compile(r'<meta http-equiv="Content-Security-Policy" content="default-src \'none\'; script-src \'sha256-[A-Za-z0-9+/=]*\'; '
                 r'style-src \'sha256-[A-Za-z0-9+/=]*\'; img-src blob:; media-src blob:; connect-src \'none\'; base-uri \'none\'; form-action \'none\'">')


OUTSIDE = re.compile(r"[A-Za-z][A-Za-z0-9+.-]*:\s*//|(?<![:\\/])//(?=[A-Za-z0-9\[%])|&#|&(?:colon|sol|NewLine|Tab);|\\(?:x2f|u002f|u\{2f\})", re.I)


# JavaScript escapes that stand for one character: \xHH, \uHHHH and \u{H…} (any number of leading zeros).
ESCAPE = re.compile(r"\\(?:x([0-9A-Fa-f]{2})|u([0-9A-Fa-f]{4})|u\{([0-9A-Fa-f]+)\})")


def unescaped(text: str) -> str:
    """The text to scan: every JavaScript character escape read as the character it stands for, \\/ as /, then every
    other backslash as /, as browsers read one in an address ("https:\\\\evil" opens https://evil). Only scanned,
    never written."""
    def character(match: re.Match) -> str:
        point = int(next(group for group in match.groups() if group), 16)
        return chr(point) if point <= 0x10FFFF else match.group(0)
    return ESCAPE.sub(character, text).replace("\\/", "/").replace("\\", "/")


def pinned(page: str) -> str:
    script = re.search(r"<script>(.*?)</script>", page, re.S)
    style = re.search(r"<style>(.*?)</style>", page, re.S)
    if not script or not style or page.count("<script") != 1 or page.count("<style") != 1 or "<link rel=\"stylesheet" in page:
        raise SystemExit("viewer.html needs exactly one inline <script> and one <style>")
    if len(CSP.findall(page)) != 1 or page.count("Content-Security-Policy") != 1:
        raise SystemExit("viewer.html's CSP must be exactly the pinned policy (see CSP in tools/encrypt/pin_viewer.py)")
    # The CSP stops fetches; this catches an address a later edit might navigate to, written
    # plainly, protocol-relative (//host) or hidden in character references or escapes.
    # The CSP's own hashes are base64 and may hold "//": only that one validated policy tag is left
    # out of the scan, never other text that looks like a hash.
    # A line break, not nothing, in its place: the text on either side must not join into "//host".
    # JavaScript escapes ("https:\/\/host", "\u{00002f}", "\x3a") are read as the characters they stand for, and
    # backslashes as slashes ("https:\\\\host", "\u005c"), in this copy only.
    scanned = unescaped(CSP.sub("\n", page, count=1))
    if page.count("<!--putgd-sealed-->") != 1 or re.search(OUTSIDE, scanned):
        raise SystemExit("viewer.html needs one <!--putgd-sealed--> marker and no outside address")
    page, scripts = re.subn(r"script-src 'sha256-[^']*'", f"script-src 'sha256-{csp_hash(script.group(1))}'", page)
    page, styles = re.subn(r"style-src 'sha256-[^']*'", f"style-src 'sha256-{csp_hash(style.group(1))}'", page)
    if scripts != 1 or styles != 1:
        raise SystemExit("viewer.html's CSP needs exactly one script-src and one style-src hash")
    return page


def listed(source: str) -> list[str]:
    block = LIST.search(source)
    if not block:
        raise SystemExit("src/encrypt/EncryptPage.cpp must hold the earlier-viewers-begin/-end list")
    pins = re.findall(r'^ "([0-9a-f]{64})",$', block.group(2), re.M)
    if len(pins) != len(block.group(2).splitlines()):
        raise SystemExit("earlierViewerSha256 must list one \"<64 hex>\", per line")
    return pins


def archived() -> dict[str, bytes]:
    files = {}
    for path in sorted(EARLIER.glob("*")):
        if not re.fullmatch(r"[0-9a-f]{64}\.html", path.name):
            raise SystemExit(f"src/encrypt/viewers/ holds only <sha256>.html files: {path.name}")
        files[path.stem] = path.read_bytes()
    return files


def previous(pin: str) -> bytes | None:
    """The released viewer with this pin: already kept, or git HEAD's viewer.html."""
    kept = EARLIER / f"{pin}.html"
    if kept.exists():
        bytes_ = kept.read_bytes()
        return bytes_ if hashlib.sha256(bytes_).hexdigest() == pin else None
    try:
        head = subprocess.run(["git", "-C", str(ROOT), "show", "HEAD:src/encrypt/viewer.html"], capture_output=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    return head if hashlib.sha256(head).hexdigest() == pin else None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--replace", action="store_true", help="drop the previous pin (a viewer that was never released)")
    options = parser.parse_args()
    current = VIEWER.read_text(encoding="utf-8")
    wanted = pinned(current)
    digest = hashlib.sha256(wanted.encode("utf-8")).hexdigest()
    source = PAGE.read_text(encoding="utf-8")
    recorded = re.search(r'viewerSha256\[\]="([0-9a-f]{64})"', source)
    pins, files = listed(source), archived()
    if options.check:
        problems = []
        if wanted != current:
            problems.append("the CSP hashes in src/encrypt/viewer.html are out of date: run tools/encrypt/pin_viewer.py")
        if not recorded or recorded.group(1) != digest:
            problems.append(f"src/encrypt/EncryptPage.cpp viewerSha256 must be {digest}")
        for pin in pins:
            if pin not in files:
                problems.append(f"earlier viewer {pin} is listed but src/encrypt/viewers/{pin}.html is missing")
            elif hashlib.sha256(files[pin]).hexdigest() != pin:
                problems.append(f"src/encrypt/viewers/{pin}.html changed: a released viewer is kept byte for byte")
        for pin in files:
            if pin not in pins:
                problems.append(f"src/encrypt/viewers/{pin}.html is not listed in earlierViewerSha256")
        if digest in pins:
            problems.append("the current viewer is also listed as an earlier one")
        for problem in problems:
            print(problem, file=sys.stderr)
        return 1 if problems else 0
    if not recorded or source.count("viewerSha256[]=") != 1:
        raise SystemExit("src/encrypt/EncryptPage.cpp must hold exactly one viewerSha256[]=\"<64 hex>\" pin")
    old = recorded.group(1)
    if old != digest and not options.replace and old not in pins:
        bytes_ = previous(old)
        if bytes_ is None:
            raise SystemExit(f"can't find the previous viewer {old} to keep: restore src/encrypt/viewers/{old}.html, "
                             "or pass --replace if it was never released")
        EARLIER.mkdir(exist_ok=True)
        (EARLIER / f"{old}.html").write_bytes(bytes_)
        pins.append(old)
    if digest in pins:
        raise SystemExit("this viewer is already an earlier pin: change viewer.html")
    # Every listed pin, the previous one included, must still have its released viewer byte for byte.
    files = archived()
    for pin in pins:
        if pin not in files or hashlib.sha256(files[pin]).hexdigest() != pin:
            raise SystemExit(f"earlier viewer {pin} is listed but src/encrypt/viewers/{pin}.html is missing or changed: restore it")
    entries = "".join(f' "{pin}",\n' for pin in pins)
    source = LIST.sub(lambda m: m.group(1) + entries + m.group(3), source, count=1)
    source = source.replace(f'viewerSha256[]="{old}"', f'viewerSha256[]="{digest}"', 1)
    VIEWER.write_text(wanted, encoding="utf-8")
    PAGE.write_text(source, encoding="utf-8")
    print(digest)
    return 0


if __name__ == "__main__":
    sys.exit(main())
