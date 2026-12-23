"""Which system libraries an unpacked AppImage can't find on the machine this runs on.

fresh_guest.look() sends this file into a guest that has nothing of the lab's yet, so it uses only what a new desktop
has: Python and ldd. The build's own check (tools/releases/appimage_host_libraries.py) reads what each file lists as
needed; this one asks the loader of the real system. Both use packaging/appimage/host-libraries.json.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys

FALLBACK = 'usr/lib/putgd-host-fallback'    # AppRun uses it only on a system without libva


def programs(root):
    """Every program, library and plugin of the image."""
    for path in sorted(root.rglob('*')):
        if path.is_file() and not path.is_symlink():
            with path.open('rb') as stream:
                if stream.read(4) == b'\x7fELF':
                    yield path


def look(root, allowed):
    """{missing: {library: [files that need it]}, notOnTheList: the same for what is there without being allowed, files, unread}."""
    root = Path(root).resolve()
    # AppRun's own library path.
    environment = dict(os.environ, LC_ALL='C', LD_LIBRARY_PATH='%s/usr/lib:%s/usr/lib/putgd' % (root, root))
    absent, present, content, unread = {}, {}, {}, []
    for path in programs(root):
        name = str(path.relative_to(root))
        done = subprocess.run(['ldd', str(path)], env=environment, capture_output=True, text=True, timeout=60)
        words = done.stdout + done.stderr
        gone = set(re.findall(r'^\s*(\S+) => not found', words, re.M))
        gone |= {'%s with %s' % (Path(library).name, version) for library, version in re.findall(r"(\S+): version `(\S+)' not found", words)}
        for library in gone:
            absent.setdefault(library, []).append(name)
        for library, place in re.findall(r'^\s*(\S+) => (/.*) \(0x', words, re.M):
            if not Path(place).resolve().is_relative_to(root):
                present.setdefault(library, []).append(name)
        if done.returncode and not gone and 'not a dynamic executable' not in words:
            unread.append(name)
        content[name] = path

    def users(library, files):
        """ldd also names a file whose library needs LIBRARY. Those that list it themselves have its name inside."""
        own = [name for name in files if library.encode() + b'\0' in content[name].read_bytes()]
        excused = [name for name in own if library in allowed['optional'].get(name, {}).get('libraries', ())]
        return own, [name for name in own if name not in excused]

    missing, unlisted = {}, {}
    for library, files in sorted(absent.items()):
        if library in allowed['fallback'] and (root / FALLBACK / library).is_file():
            continue
        own, left = users(library, files)
        if left or not own:         # none of the image's own files lists it: a library of the system lacks it
            missing[library] = left or files
    for library, files in sorted(present.items()):
        if library not in allowed['libraries'] and library not in allowed['fallback'] and (left := users(library, files)[1]):
            unlisted[library] = left
    return dict(files=len(content), unread=unread, missing=missing, notOnTheList=unlisted)


if __name__ == '__main__':
    print(json.dumps(look(sys.argv[1], json.loads(sys.argv[2]))))
