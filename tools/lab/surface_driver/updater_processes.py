"""The desktop's own updater as processes of this user. Runs on the target, standalone: python3 - list|stop PROGRAM."""
import json
import os
from pathlib import Path
import select
import signal
import sys
import time


def is_updater(arguments, program):
    """Whether a process with these ARGUMENTS is PROGRAM itself, or Python running it: not one that only got its name to open or to print."""
    names = [part.rsplit('/', 1)[-1].lower() for part in arguments[:2]]
    if names and names[0].startswith('python'):
        return len(names) > 1 and names[1].removesuffix('.py') == program
    return bool(names) and names[0].removesuffix('.py') == program


def identity(pid):
    """(owner, start time) of a process that runs, or None. The start time tells it from a later one with its number."""
    try:
        fields = Path('/proc/%d/stat' % pid).read_text().rpartition(') ')[2].split()
        return None if fields[0] == 'Z' else (os.stat('/proc/%d' % pid).st_uid, fields[19])
    except (FileNotFoundError, ProcessLookupError):
        return None


def running(program):
    """{pid: identity} of PROGRAM's processes that belong to this user."""
    found = {}
    for folder in Path('/proc').iterdir():
        if not folder.name.isdigit():
            continue
        pid = int(folder.name)
        before = identity(pid)
        if not before or before[0] != os.getuid():
            continue
        try:
            arguments = [os.fsdecode(part) for part in (folder / 'cmdline').read_bytes().split(b'\0')]
        except (FileNotFoundError, ProcessLookupError):
            continue
        if is_updater(arguments, program) and identity(pid) == before:
            found[pid] = before
    return found


def end(pid, known, patience=3):
    """TERM to exactly this process, and KILL if it stays. Returns once it is gone."""
    try:
        handle = os.pidfd_open(pid)
    except ProcessLookupError:
        return
    try:
        # The descriptor names one process for good; it must be the one that was found.
        if identity(pid) != known:
            return
        for number, wait in ((signal.SIGTERM, patience), (signal.SIGKILL, 5)):
            try:
                signal.pidfd_send_signal(handle, number)
            except ProcessLookupError:
                return
            if select.select([handle], [], [], wait)[0]:
                return
        raise RuntimeError('the updater did not end after SIGKILL')
    finally:
        os.close(handle)


def stop(program, quiet=2, limit=20):
    """End PROGRAM until none has come up for QUIET seconds: one that the click started may still be on its way."""
    ended, last, deadline = 0, time.monotonic(), time.monotonic() + limit
    while time.monotonic() - last < quiet:
        for pid, known in running(program).items():
            end(pid, known)
            ended, last = ended + 1, time.monotonic()
        if time.monotonic() > deadline:
            raise RuntimeError('the updater keeps coming back')
        time.sleep(.1)
    return ended


if __name__ == '__main__':
    print(json.dumps(sorted(running(sys.argv[2])) if sys.argv[1] == 'list' else stop(sys.argv[2])))
