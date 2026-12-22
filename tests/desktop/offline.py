"""Keeps a test file away from GitHub, the builders and the rest of the network, also when a mock was forgotten.

    from tests.desktop.offline import setUpModule, tearDownModule  # noqa: F401

unittest and pytest both call these two for the file that imports them. In between, gh, ssh, git with a remote
address and connections to other machines fail, and are written down. What was written down fails the file at its
end, so code that swallows the error can't hide it. Local programs, local git repositories and this machine's own
sockets work as always.

Not caught: a connection opened by a program that a test starts, unless it is one of REFUSED or git, and REFUSED
programs that such a program calls by their full path.
"""
import os
from pathlib import Path
import shutil
import sys
import tempfile
from unittest import mock

REFUSED = ('gh', 'ssh', 'scp', 'sftp', 'rsync', 'curl', 'wget', 'aws')
REMOTE_GIT = {'push', 'fetch', 'pull', 'clone', 'ls-remote', 'submodule'}
STAND_IN = '''#!/bin/sh
echo "${0##*/} $*" >> 'FOLDER/asked'
echo "tests/desktop/offline.py: no test may run ${0##*/}" >&2
exit 97
'''
GIT = '''#!/bin/sh
LC_ALL=C 'REAL' -c protocol.allow=never -c protocol.file.allow=always "$@" 2> "FOLDER/git.$$"
code=$?
cat "FOLDER/git.$$" >&2
if grep -q "transport '.*' not allowed" "FOLDER/git.$$"; then echo "git $*" >> 'FOLDER/asked'; fi
exit $code
'''
active = None      # (folder, the patched PATH) while a file's tests run
hooked = False     # an audit hook can't be removed again, so there is one, and it looks at `active`


def stop(what):
    with (active[0] / 'asked').open('a') as asked:
        asked.write(what + '\n')
    raise AssertionError('tests/desktop/offline.py: no test may reach another machine: ' + what)


def local(host):
    return not isinstance(host, (str, bytes)) or os.fsdecode(host).startswith('127.') or os.fsdecode(host) in ('', 'localhost', '::1')


def hook(event, args):
    if not active:
        return
    if event in ('subprocess.Popen', 'os.exec', 'os.posix_spawn'):
        # By name, a program is our stand-in below. This is for full paths and for a PATH of the test's own.
        program, words, env = args[0], args[1], args[-1]
        path = (os.environ if env is None else env).get('PATH', os.defpath)
        found = shutil.which(os.fsdecode(program), path=path) or ''
        words = [os.fsdecode(w) for w in ([words] if isinstance(words, (str, bytes, os.PathLike)) else words)]
        name = Path(found).name
        if (name in REFUSED or name == 'git' and REMOTE_GIT & set(words)) and not Path(found).is_relative_to(tempfile.gettempdir()):
            stop(' '.join(words))
    elif event in ('socket.connect', 'socket.sendto'):
        if isinstance(args[1], tuple) and not local(args[1][0]):
            stop('a connection to %s' % (args[1],))
    elif event in ('socket.getaddrinfo', 'socket.gethostbyname') and not local(args[0]):
        stop('a connection to %s' % args[0])


def setUpModule():
    global active, hooked
    folder = Path(tempfile.mkdtemp(prefix='putgd-offline-'))
    (folder / 'bin').mkdir()
    scripts = dict.fromkeys(REFUSED, STAND_IN)
    if git := shutil.which('git'):
        scripts['git'] = GIT.replace('REAL', git)
    for name, text in scripts.items():
        (folder / 'bin' / name).write_text(text.replace('FOLDER', str(folder)))
        (folder / 'bin' / name).chmod(0o755)
    patch = mock.patch.dict(os.environ, PATH='%s:%s' % (folder / 'bin', os.environ.get('PATH', os.defpath)))
    patch.start()
    active = folder, patch
    if not hooked:
        sys.addaudithook(hook)
        hooked = True


def tearDownModule():
    global active
    (folder, patch), active = active, None
    patch.stop()
    asked = (folder / 'asked').read_text() if (folder / 'asked').exists() else ''
    shutil.rmtree(folder)
    if asked:
        raise AssertionError('tests/desktop/offline.py: a test tried to reach another machine:\n' + asked)
