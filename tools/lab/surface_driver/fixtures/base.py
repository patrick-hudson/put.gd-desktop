"""Target-only fixture ownership, bounded execution, and failure-safe finalizers."""
from __future__ import annotations

import json
from pathlib import Path, PurePosixPath
import re
import shlex
import sys
import time
import uuid

from ..api import RecipeBlocked, RecipeFailed
from ..critical import critical, entry


class Fixture(dict):
    """Recipe descriptors accept both mapping and attribute access."""
    def __getattr__(self, name):
        try:
            return self[name]
        except KeyError as error:
            raise AttributeError(name) from error


def on_physical_desktop(ctx):
    return getattr(ctx, 'placement', None) == 'native' and bool(getattr(getattr(ctx, 'target', None), 'physical', None))


def disposable(ctx):
    """A guest or a container, which is thrown away after the run: what a check leaves behind there reaches nobody."""
    if getattr(ctx, 'host', None) == 'container':
        return True          # run.guard_target proved that it is one
    return ctx.placement in ('guest', 'boat') and bool(ctx.profile.get('guest')) and not ctx.target.physical


def require_owned_session(ctx, what, issue=None):
    """Synthetic state needs a session this run owns: a disposable guest, or a lab machine's own
    desktop while this run holds its lock.

    On the machine itself put.gd still runs in the run's private folders, only the local
    destination is allowed, and a fixture must put back everything it touched, because no guest is
    thrown away afterwards. Mounts, firewall rules, display changes, shell restarts, extra packages
    and permission grants keep their own guest-only checks.
    """
    if ctx.placement in ('guest', 'boat') and ctx.profile.get('guest'):
        return
    if on_physical_desktop(ctx) and ctx.destination == 'local':
        if getattr(ctx, 'host', None) == 'container':
            return
        if ctx.target._lock:
            ctx.target.heartbeat(force=True)  # Asks the lock itself now; blocks when it is not ours.
            return
    raise RecipeBlocked(what + ' requires a disposable guest, or a lab desktop whose lock this run holds', issue=issue)


def kind_of_error(stderr):
    """Which line of the script failed and with what kind of error. Never the message: it can hold anything."""
    lines, kinds = re.findall(r'^  File "<stdin>", line (\d+)', stderr, re.M), re.findall(r'^([\w.]+(?:Error|Exit|Exception|Expired))\b', stderr, re.M)
    bus = re.findall(r'GDBus\.Error:([\w.]+)', stderr)
    said = (['line ' + lines[-1]] if lines else []) + kinds[-1:] + bus[-1:]
    return ' (' + ', '.join(said) + ')' if said else ''


class Scope:
    def __init__(self, ctx):
        self.ctx = ctx
        self.token = uuid.uuid4().hex
        self.root = ctx.target.root + '/fx-' + self.token[:8]
        self.finalizers = []
        self.errors = []
        self.guest_local_errors = []
        self.values = {}
        self.initialized = False
        self._environment = {}
        self.processes = []

    def defer(self, label, function, *, priority=0, guest_only=False):
        """``guest_only``: the finalizer cleans only state inside the guest, so retiring the guest
        does what it would have done. Anything that copies out of the guest or cleans host or
        remote state must not say so. On a physical desktop nothing is retired, so every
        finalizer has to do its work there."""
        guest_only = guest_only and not on_physical_desktop(self.ctx)
        self.finalizers.append((priority, label, _GuestOnly(function) if guest_only else function))

    def python(self, code, *, timeout=60):
        result = self.ctx.shell("python3 - <<'SD_FIXTURE_PY'\n" + code + '\nSD_FIXTURE_PY\n', timeout=timeout)
        if result['returncode']:
            # Neither stderr nor command payloads cross the evidence boundary.
            import inspect
            caller = inspect.currentframe().f_back
            while caller and caller.f_code.co_filename == __file__:
                caller = caller.f_back
            location = Path(caller.f_code.co_filename).name + ':' + str(caller.f_lineno) if caller else 'fixture'
            del caller
            raise RecipeBlocked('fixture target command failed at ' + location + kind_of_error(result.get('stderr') or ''))
        return result['stdout']

    def json(self, code, **kwargs):
        try:
            return json.loads(self.python(code, **kwargs))
        except ValueError as error:
            raise RecipeBlocked('fixture target returned invalid metadata') from error

    def initialize(self):
        if self.initialized:
            return
        self.python('''import os,stat
from pathlib import Path
root=Path(ROOT)
s=root.lstat()
assert root.is_absolute() and root.resolve()==root and stat.S_ISDIR(s.st_mode)
assert s.st_uid==os.getuid() and not s.st_mode & 0o077
assert root!=Path.home() and root!=Path('/tmp')
p=Path(OWNED)
p.mkdir(mode=0o700)
(p/'owner').write_text(TOKEN)
'''.replace('ROOT', repr(self.ctx.target.root)).replace('OWNED', repr(self.root)).replace('TOKEN', repr(self.token)))
        self.initialized = True
        self.defer('owned directory', guest_only=True, function=lambda: self.python('''import os,shutil
from pathlib import Path
p=Path(ROOT)
assert p.resolve()==p and not p.is_symlink() and (p/'owner').read_text()==TOKEN
for line in Path('/proc/self/mountinfo').read_text().splitlines():
 mount=Path(line.split()[4].replace(chr(92)+'040',' '))
 assert mount!=p and not mount.is_relative_to(p)
for identity in PROCESSES:
 proc=Path('/proc')/str(identity['pid'])/'stat'
 if proc.exists():
  fields=proc.read_text().split(') ',1)[1].split()
  assert fields[19]!=identity['start'] or fields[0]=='Z'
shutil.rmtree(p)
'''.replace('ROOT', repr(self.root)).replace('TOKEN', repr(self.token)).replace('PROCESSES', repr(self.processes))), priority=-1000)

    def write(self, path, data):
        import base64
        if not PurePosixPath(path).is_relative_to(PurePosixPath(self.root)):
            raise ValueError('fixture writes must stay in their owned root')
        self.python('''import base64,os
from pathlib import Path
p=Path(PATH)
p.parent.mkdir(mode=0o700,parents=True,exist_ok=True)
with open(os.open(p,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600),'wb') as f:
 f.write(base64.b64decode(DATA))
'''.replace('PATH', repr(path)).replace('DATA', repr(base64.b64encode(data).decode())))

    def launch(self, argv, *, environment=None, name='helper'):
        """Start exactly one owned process; retain PID + Linux start time, not a pattern."""
        self.initialize()
        result = self.json('''import json,os,subprocess
from pathlib import Path
with open(LOG,'xb') as out:
 p=subprocess.Popen(ARGV,env=dict(os.environ,**ENV),stdin=subprocess.DEVNULL,stdout=out,stderr=out,start_new_session=True)
identity={'pid':p.pid,'start':Path('/proc/%d/stat'%p.pid).read_text().split(') ',1)[1].split()[19]}
print(json.dumps(identity))
'''.replace('LOG', repr(self.root+'/'+name+'.log')).replace('ARGV', repr(argv)).replace('ENV', repr(environment or {})))
        self.defer(name, lambda: self.stop(result), guest_only=True)
        self.processes.append(result)
        return result

    def stop(self, identity):
        self.python('''import os,signal,time
from pathlib import Path
pid=IDENTITY['pid'];p=Path('/proc')/str(pid)
try:
 if not p.exists():raise ProcessLookupError
 fd=os.pidfd_open(pid)
 try:
  assert p.stat().st_uid==os.getuid()
  assert (p/'stat').read_text().split(') ',1)[1].split()[19]==IDENTITY['start']
  signal.pidfd_send_signal(fd,signal.SIGTERM)
  for _ in range(30):
   if not p.exists() or (p/'stat').read_text().split(') ',1)[1].split()[0]=='Z':break
   time.sleep(.1)
  else:
   signal.pidfd_send_signal(fd,signal.SIGKILL)
   import select
   assert select.select([fd],[],[],5)[0], 'owned helper did not exit after SIGKILL'
 finally:os.close(fd)
except (ProcessLookupError,FileNotFoundError):pass
'''.replace('IDENTITY', repr(identity)))

    def patch(self, patch):
        current = self.ctx.call('settings.get')
        return self.ctx.call('settings.patch', {'expectedRevision': current['metadata']['observedRevision'], 'patch': patch})

    def save(self, document):
        current = self.ctx.call('settings.get')
        return self.ctx.call('settings.save', {'expectedRevision': current['metadata']['observedRevision'], 'document': document})

    def restart(self, environment=None, *, before=None):
        """Restart only this private resident; keep the real desktop/portal bus."""
        target = self.ctx.target
        if environment is None:
            self._environment.clear()
        else:
            self._environment.update(environment)
        if self._environment and not self.values.get('_resident_restore'):
            self.values['_resident_restore'] = True
            self.defer('resident environment', lambda: self.restart(), priority=-500, guest_only=True)
        self.ctx.call('ui.quit')
        target.started = False
        original = None
        try:
            # Never race a resident still releasing its private socket.
            self.ctx.wait(lambda: self.ctx.shell('test ! -e '+shlex.quote(target.socket))['returncode']==0,
                          'private resident releases socket', timeout=15)
            if before:
                before()
        except BaseException as error:
            original = error
            raise
        finally:
            try:
                self._relaunch()
            except BaseException:
                # A transient launch failure must not strand later finalizers.
                try:
                    self._relaunch()
                except BaseException:
                    if original is None:
                        raise
                else:
                    if original is None:
                        raise

    def _relaunch(self):
        target = self.ctx.target
        self.ctx.wait(lambda: self.ctx.shell('test ! -e '+shlex.quote(target.socket))['returncode']==0,
                      'private resident releases socket before relaunch', timeout=15)
        # No lab resident may add to the public version count, whatever the fixture sets.
        env = ' '.join(shlex.quote(k+'='+v) for k,v in {**self._environment, 'PUTGD_VERSION_COUNT': '0'}.items())
        log = self.root+'/resident.log' if self._environment else target.root+'/app.log'
        command = 'nohup env '+env+' '+shlex.quote(target.app_executable)+' --background >> '+shlex.quote(log)+' 2>&1 < /dev/null &'
        if self.ctx.shell(command)['returncode']:
            raise RecipeBlocked('cannot restart private fixture resident')
        target.started = True
        def ready():
            response = self.ctx.cli('capabilities')
            try:
                return json.loads(response['stdout']).get('ok')
            except ValueError:
                return False
        self.ctx.wait(ready, 'private fixture resident ready', timeout=25)
        from ..appimage import prepare
        prepare(target)

    @entry
    def close(self):
        # Independent cleanup budget: recipe deadline expiry must not strand nft,
        # mounts, helpers, keyring collections or recording jobs. A deadline or
        # termination signal waits for the finalizers (bounded by that budget).
        with critical(getattr(self.ctx, 'review', None), label='fixture cleanup'):
            previous = self.ctx._deadline
            self.ctx._deadline = time.monotonic()+180
            from ..target import only_unreachable
            failures = []
            # A discarded setup scope closes while its setup error is handled; that error is not a finalizer's.
            active = sys.exc_info()[1]
            try:
                self.finalizers.sort(key=_priority)
                while self.finalizers:
                    _, label, function = self.finalizers.pop()
                    try:
                        function()
                    except Exception as error:
                        self.errors.append(label+': '+type(error).__name__)
                        self._say(label, error, active)
                        failures.append(getattr(function, 'guest_only', False) and only_unreachable(error, active))
            finally:
                self.ctx._deadline = previous
            errors, self.errors = self.errors, []
            self.guest_local_errors = self._guest_local(errors, failures)
        return errors

    def _say(self, label, error, active):
        """The errors tell only the kind, and what a recipe makes of them hides what went wrong before. The checks' own words are safe to note."""
        note = getattr(self.ctx, 'note', None)
        if not note:
            return
        if isinstance(active, (RecipeBlocked, RecipeFailed)) and not getattr(self, 'said', None):
            self.said = True
            note('went wrong before the cleanup: ' + str(active)[:400])
        if isinstance(error, (RecipeBlocked, RecipeFailed)):
            note('cleanup, ' + label + ': ' + str(error)[:400])

    def _guest_local(self, errors, failures):
        """``errors`` when every one of them is a guest-only finalizer that could not reach the guest, else none.

        What such a finalizer would have removed lives in the guest, so retiring the guest resolves it
        (target.close). The scope's directory stays behind in the private session root; the target
        learns its name, so that refusing the root over it alone is guest-local too.
        """
        target = getattr(self.ctx, 'target', None)
        if not errors or len(failures) != len(errors) or not all(failures):
            if errors and target is not None and self.initialized:
                # Retiring the guest would lose what this scope kept (target.close reports it).
                kept = getattr(target, 'kept_fixture_roots', None)
                if not isinstance(kept, set):
                    kept = target.kept_fixture_roots = set()
                kept.add(PurePosixPath(self.root).name)
            return []
        if target is not None and self.initialized:
            roots = getattr(target, 'guest_local_roots', None)
            if not isinstance(roots, set):
                roots = target.guest_local_roots = set()
            roots.add(PurePosixPath(self.root).name)
        return list(errors)


def _priority(item):
    return item[0]


class _GuestOnly:
    """A finalizer marked as cleaning guest state alone (Scope.defer)."""
    guest_only = True

    def __init__(self, function):
        self.function = function

    def __call__(self):
        return self.function()
