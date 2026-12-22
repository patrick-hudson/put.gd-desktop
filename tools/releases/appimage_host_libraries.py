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


FALLBACK = "usr/lib/putgd-host-fallback"  # on AppRun's library path only when the system has no libva


def dynamic_section(path: Path) -> tuple[list[str], list[Path]]:
    """The libraries a file needs, and the directories it names itself to look for them."""
    text = subprocess.run(["readelf", "-dW", str(path)], check=True, capture_output=True, text=True).stdout
    own = [Path(re.sub(r"\$ORIGIN|\$\{ORIGIN\}", lambda _: str(path.parent), entry))
           for line in re.findall(r"\((?:RPATH|RUNPATH)\).*?\[(.*?)\]", text) for entry in line.split(":") if entry]
    return re.findall(r"\(NEEDED\).*?\[(.*?)\]", text), own


def carries(appdir: Path, directories: list[Path], library: str) -> bool:
    """Whether the loader finds the image's own copy in one of these directories."""
    copies = [(directory / library).resolve() for directory in directories]
    return any(copy.is_file() and copy.is_relative_to(appdir) for copy in copies)


def audit(appdir: Path, allowed: dict) -> dict:
    """The libraries the image takes from the system, each with its Ubuntu package."""
    appdir = appdir.resolve()
    # AppRun's LD_LIBRARY_PATH.
    shared = [appdir / "usr/lib", appdir / "usr/lib/putgd"]
    system, missing, checked = {}, {}, 0
    for path in sorted(appdir.rglob("*")):
        if path.is_symlink() or not path.is_file():
            continue
        with path.open("rb") as stream:
            if stream.read(4) != b"\x7fELF":
                continue
        checked += 1
        name = str(path.relative_to(appdir))
        optional = allowed["optional"].get(name, {}).get("libraries", [])
        needed, own = dynamic_section(path)
        for library in needed:
            if library in optional or carries(appdir, shared + own, library):
                continue
            if library in allowed["fallback"] and carries(appdir, [appdir / FALLBACK], library):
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
