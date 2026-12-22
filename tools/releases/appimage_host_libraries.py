#!/usr/bin/env python3
"""Fail when the AppImage needs a library that a fresh Ubuntu desktop doesn't have (#2823).

Reads what every program, library and plugin in the extracted image lists as needed. A library
the image doesn't carry must be in packaging/appimage/host-libraries.json. The build machine has
many more libraries than a fresh desktop, so starting the programs there doesn't show a gap.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[2]
ALLOWED = ROOT / "packaging/appimage/host-libraries.json"


def needed_libraries(path: Path) -> list[str]:
    dynamic = subprocess.run(["readelf", "-dW", str(path)], check=True, capture_output=True, text=True).stdout
    return re.findall(r"\(NEEDED\).*?\[(.*?)\]", dynamic)


def audit(appdir: Path, allowed: dict) -> dict:
    """The libraries the image takes from the system, each with its Ubuntu package."""
    files = sorted(path for path in appdir.rglob("*") if path.is_file())
    carried = {path.name for path in files}
    system, missing, checked = {}, {}, 0
    for path in files:
        if path.is_symlink():
            continue
        with path.open("rb") as stream:
            if stream.read(4) != b"\x7fELF":
                continue
        checked += 1
        name = str(path.relative_to(appdir))
        optional = allowed["optional"].get(name, {}).get("libraries", [])
        for library in needed_libraries(path):
            if library in carried or library in optional:
                continue
            if library in allowed["libraries"]:
                system[library] = allowed["libraries"][library]
            else:
                missing.setdefault(library, []).append(name)
    if missing:
        raise ValueError("The AppImage needs libraries that a fresh Ubuntu desktop doesn't have:\n" +
                         "\n".join("  " + library + ", needed by " + ", ".join(users) for library, users in sorted(missing.items())))
    if not checked:
        raise ValueError("No programs or libraries in " + str(appdir))
    return {"checkedFiles": checked, "systemLibraries": dict(sorted(system.items()))}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--appdir", type=Path, required=True, help="The extracted image (squashfs-root)")
    args = parser.parse_args()
    try:
        result = audit(args.appdir, json.loads(ALLOWED.read_text()))
    except ValueError as error:
        raise SystemExit(str(error))
    print("The image takes %d libraries from the system; a fresh Ubuntu desktop has them all (%d files checked)."
          % (len(result["systemLibraries"]), result["checkedFiles"]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
