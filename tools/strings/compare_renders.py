#!/usr/bin/env python3
"""Compare a UI catalog render with the string migration's baseline, pixel for pixel.

Moving a string into the catalog must not change what anyone sees. This compares two
renders of putgd-ui-catalog (tools/ci/check_catalog_render.py writes them): a folder of
PNGs, or a folder holding one such folder per scheme (dark/, light/). It lists

  every image whose pixels differ, with the number of differing pixels and its size;
  every image only one side has, and every image whose size changed;
  every string that changed in a scene's text dump (<scene>.text.json, written beside
  the PNG by builds that have it), by widget path and property; a path inside a
  temporary folder the catalog made counts as the same text.

and exits 1 when anything differs. Byte-identical files are equal without decoding.

  compare_renders.py BASELINE NEW [--json REPORT]
  compare_renders.py --manifest RENDER    print RENDER's SHA-256 manifest (sha256sum format)
"""
import argparse
import hashlib
import json
import re
import struct
import sys
import zlib
from pathlib import Path

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}


class PngError(Exception):
    pass


def decode_png(data):
    """(width, height, rows): each row the bytes of one scanline, palette expanded to RGBA.
    Handles the 8-bit, non-interlaced PNGs QImage writes."""
    if not data.startswith(PNG_SIGNATURE):
        raise PngError("not a PNG")
    at, idat, palette, alpha, header = 8, [], None, None, None
    while at < len(data):
        length, kind = struct.unpack_from(">I4s", data, at)
        body = data[at + 8:at + 8 + length]
        at += 12 + length
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"PLTE":
            palette = [body[i:i + 3] for i in range(0, len(body), 3)]
        elif kind == b"tRNS":
            alpha = body
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"IEND":
            break
    if header is None:
        raise PngError("no IHDR")
    width, height, depth, color, _, _, interlace = header
    if depth != 8 or interlace or color not in CHANNELS:
        raise PngError(f"unsupported PNG (depth {depth}, colour type {color}, interlace {interlace})")
    channels = CHANNELS[color]
    stride = width * channels
    raw = zlib.decompress(b"".join(idat))
    rows, previous = [], bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        kind, line = raw[start], bytearray(raw[start + 1:start + 1 + stride])
        if kind == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif kind == 2:
            for i in range(stride):
                line[i] = (line[i] + previous[i]) & 0xFF
        elif kind == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + previous[i]) >> 1)) & 0xFF
        elif kind == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b, c = previous[i], previous[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 0xFF
        elif kind:
            raise PngError(f"bad filter {kind}")
        rows.append(bytes(line))
        previous = line
    if color == 3:
        if palette is None:
            raise PngError("indexed PNG without a palette")
        lookup = [bytes(p) + bytes([alpha[i] if alpha and i < len(alpha) else 255]) for i, p in enumerate(palette)]
        rows = [b"".join(lookup[index] for index in row) for row in rows]
        channels = 4
    return width, height, channels, rows


def pixel_difference(a, b):
    """(differing pixels, size note) between two PNG files' bytes; the note ends with the
    box holding every differing pixel, x0,y0-x1,y1."""
    wa, ha, ca, ra = decode_png(a)
    wb, hb, cb, rb = decode_png(b)
    if (wa, ha) != (wb, hb):
        return None, f"{wa}x{ha} -> {wb}x{hb}"
    if ca != cb:
        return wa * ha, f"{wa}x{ha}, channels {ca} -> {cb}"
    count, box = 0, None
    for y, (row_a, row_b) in enumerate(zip(ra, rb)):
        if row_a == row_b:
            continue
        for x in range(0, len(row_a), ca):
            if row_a[x:x + ca] != row_b[x:x + ca]:
                count += 1
                px = x // ca
                box = [px, y, px, y] if box is None else [min(box[0], px), box[1], max(box[2], px), y]
    return count, f"{wa}x{ha}" + (f" at {box[0]},{box[1]}-{box[2]},{box[3]}" if box else "")


def schemes(folder):
    """{scheme: folder of PNGs}; a folder with PNGs of its own is one unnamed scheme."""
    folder = Path(folder)
    if any(folder.glob("*.png")):
        return {"": folder}
    found = {child.name: child for child in sorted(folder.iterdir()) if child.is_dir() and any(child.glob("*.png"))}
    if not found:
        raise SystemExit(f"{folder}: no PNGs and no scheme folders holding PNGs")
    return found


# A QTemporaryDir the catalog made (name-XXXXXX) and every folder above it differ on each
# run; a tooltip showing a file under one is the same text.
TEMPORARY = re.compile(r"(?:/[^/\s'\"]+)*?/([A-Za-z][\w.-]*?)-[A-Za-z0-9]{6}(?=/)")


def steady(value):
    return TEMPORARY.sub(lambda m: f"<temporary {m.group(1)}>", value)


def text_strings(path):
    """{(widget path, property): value} of one scene's text dump, temporary folders masked."""
    out = {}
    for widget in json.loads(path.read_text(encoding="utf-8")).get("widgets", []):
        for key, value in widget.items():
            if key in ("path", "class", "visible"):
                continue
            out[(widget.get("path", ""), key)] = steady(value if isinstance(value, str) else json.dumps(value, ensure_ascii=False))
    return out


def compare(baseline, new):
    report = {"images": [], "onlyBaseline": [], "onlyNew": [], "texts": [], "compared": 0, "textsCompared": 0}
    old_schemes, new_schemes = schemes(baseline), schemes(new)
    for scheme in sorted(set(old_schemes) | set(new_schemes)):
        if scheme not in new_schemes or scheme not in old_schemes:
            (report["onlyBaseline"] if scheme in old_schemes else report["onlyNew"]).append(scheme + "/")
            continue
        old, cur = old_schemes[scheme], new_schemes[scheme]
        prefix = scheme + "/" if scheme else ""
        old_names = {p.name for p in old.glob("*.png")}
        new_names = {p.name for p in cur.glob("*.png")}
        report["onlyBaseline"] += [prefix + n for n in sorted(old_names - new_names)]
        report["onlyNew"] += [prefix + n for n in sorted(new_names - old_names)]
        for name in sorted(old_names & new_names):
            report["compared"] += 1
            a, b = (old / name).read_bytes(), (cur / name).read_bytes()
            if a == b:
                continue
            try:
                count, size = pixel_difference(a, b)
            except PngError as error:
                report["images"].append({"image": prefix + name, "pixels": None, "size": str(error)})
                continue
            if count != 0:
                report["images"].append({"image": prefix + name, "pixels": count, "size": size})
        for text in sorted(old.glob("*.text.json")):
            other = cur / text.name
            if not other.is_file():
                continue
            report["textsCompared"] += 1
            before, after = text_strings(text), text_strings(other)
            for key in sorted(set(before) | set(after)):
                if before.get(key) != after.get(key):
                    report["texts"].append({"scene": prefix + text.name[:-len(".text.json")], "widget": key[0],
                                            "property": key[1], "before": before.get(key), "after": after.get(key)})
    return report


def manifest(folder):
    folder = Path(folder)
    lines = []
    for path in sorted(p for p in folder.rglob("*") if p.is_file()):
        lines.append(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.relative_to(folder).as_posix()}")
    return "\n".join(lines) + "\n"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("baseline", type=Path, nargs="?")
    parser.add_argument("new", type=Path, nargs="?")
    parser.add_argument("--json", type=Path, help="also write the report as JSON")
    parser.add_argument("--manifest", type=Path, metavar="RENDER", help="print RENDER's SHA-256 manifest and stop")
    args = parser.parse_args(argv)
    if args.manifest:
        sys.stdout.write(manifest(args.manifest))
        return 0
    if not args.baseline or not args.new:
        parser.error("give BASELINE and NEW, or --manifest RENDER")
    report = compare(args.baseline, args.new)
    if args.json:
        args.json.write_text(json.dumps(report, indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
    for item in report["images"]:
        pixels = "undecodable" if item["pixels"] is None and "->" not in item["size"] else \
            "size changed" if item["pixels"] is None else f"{item['pixels']} pixels"
        print(f"differs\t{item['image']}\t{pixels}\t{item['size']}")
    for name in report["onlyBaseline"]:
        print(f"missing\t{name}")
    for name in report["onlyNew"]:
        print(f"new\t{name}")
    for item in report["texts"]:
        print(f"text\t{item['scene']}\t{item['widget']}\t{item['property']}\t{item['before']!r} -> {item['after']!r}")
    differs = report["images"] or report["onlyBaseline"] or report["onlyNew"] or report["texts"]
    print(f"{report['compared']} images and {report['textsCompared']} text dumps compared: "
          f"{len(report['images'])} images differ, {len(report['onlyBaseline'])} missing, {len(report['onlyNew'])} new, "
          f"{len(report['texts'])} strings changed", file=sys.stderr)
    return 1 if differs else 0


if __name__ == "__main__":
    sys.exit(main())
