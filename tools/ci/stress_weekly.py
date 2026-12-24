#!/usr/bin/env python3
"""The weekly builder stress lane: fetch nightly, build it, stress it, report its flaky tests.

tools/lab/install-stress-weekly.sh installs this script on k72 as the systemd
user service putgd-stress-weekly.service, started by putgd-stress-weekly.timer
on Sundays at 03:00 local time. One run:

1. Guards. The week is skipped, with the reason logged, when the builder's
   desktop lock (tools/lab/desktop_lock.py, ~/putgd-lab/locks) is held for
   quiet, A/V or performance work, while another session holds its quiet
   lease (--resource quiet), or when another weekly run holds
   ~/.local/state/putgd-stress/weekly.lock. A running `ctest` or
   stress_suite.py process younger than 24 hours (any owner, matched by its
   exact process name or script, never killed) or a load above the CPU count
   makes it wait up to --wait-minutes, then skip. Processes older than 24 hours
   are logged as stale and ignored.
   The run only reads the quiet lease; it never takes it. The lease is for
   timed measurements, and holding it would make every other session's lab
   helpers on the host refuse. The lane shares the host instead: every child
   runs at nice 10 and idle I/O priority, with at most 4 jobs (build -j3,
   ctest --parallel 4), and the stress suite's busy loops run at nice 19, so
   another session's build on the host always wins the CPU over them.
2. It fetches origin/REF (nightly) into its own tree, ~/work/put.gd-stress,
   and verifies or provisions the locked AWS SDK in build/sdk with
   tools/ci/sdk_cache.py and tools/ci/provision-linux-sdk.sh.
3. When the disk lacks room (docs/lab/lab-storage.md: a 10 GiB reserve plus the
   build), it removes the tree's previous build/dev first.
4. It configures with -DPUTGD_TEST_TIMEOUT_SCALE=3 and builds with -j3.
5. tools/ci/stress_suite.py runs the integration tests --iterations times with
   --hogs busy loops into ~/work/flake-stress/weekly-DATE/ (ledger.json,
   summary.md, the iterations' JUnit and logs, weekly.log, weekly.json).
6. tools/ci/flake_ledger.py comments on each failed test's `flaky-test`
   issue, with the token in ~/.config/putgd-stress/github-token (mode 600,
   created by Patrick). The token goes only into that one child's GH_TOKEN;
   it is never printed, logged or copied. Without the file it logs why and
   keeps the local results. A skipped or broken week posts one comment on
   --status-issue (default #1003, Nightly desktop results) using the same token file.
7. It keeps the newest --keep weeks of weekly-* directories that it created
   and deletes only older ones of those.

Every child gets a headless environment (HEADLESS below): the desktop
session's DISPLAY, WAYLAND_DISPLAY and XDG_SESSION_* never reach the tests.
It stops only what it started (systemd stops the service's own cgroup) and
deletes only its tree's build/dev and its own weekly-* directories.

  stress_weekly.py [--dry-run] [--ref nightly] [--lock-dir DIR] [--keep 8] ...

--dry-run runs the guards and prints the plan without fetching, building,
running or writing anything. PUTGD_STRESS_REF, PUTGD_STRESS_LOCK_DIR and
PUTGD_STRESS_STATUS_ISSUE set --ref, --lock-dir and --status-issue (for
`systemctl --user set-environment`).
"""
import argparse
import contextlib
import datetime
import fcntl
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import stat
import subprocess
import sys
import time
import urllib.request

HOME = Path.home()
REPO = 'putgd/put.gd-desktop'
REPO_URL = f'https://github.com/{REPO}.git'
DEFAULT_STATUS_ISSUE = 1003
TREE_MARKER = 'putgd-stress-tree'  # inside the tree's .git, so `git clean` keeps it
RUN_MARKER = '.putgd-stress-weekly'
RUN_NAME = re.compile(r'^weekly-(\d{4}-\d{2}-\d{2})(?:-(\d+))?$')
QUIET = re.compile(r'quiet|record|\ba/?v\b|audio|video|perf|latency|benchmark|memory|timing|profil', re.IGNORECASE)
GIB = 1 << 30
RESERVE = 10 * GIB  # docs/lab/lab-storage.md host reserve
INCREMENTAL = 2 * GIB  # headroom for rebuilding over an existing build/dev
DEFAULT_BUILD = 4 * GIB  # until a build has been measured
SDK_BUILD = 2 * GIB  # temporary headroom for build/dependencies, build/aws, and build/sdk
MIN_INODES = 1024
STALE_SUITE_SECONDS = 24 * 3600  # a ctest or stress_suite.py older than a day is hung, not an active run
STOP_GRACE_SECONDS = 30  # how long a stopped run's child group gets after SIGTERM before SIGKILL
NICE = ['nice', '-n', '10', 'ionice', '-c', '3']  # every child shares the host; none takes the quiet lease
# The children get only these variables. A desktop session (Plasma, GNOME) imports DISPLAY, WAYLAND_DISPLAY,
# XAUTHORITY and the XDG_SESSION_* set into the systemd user manager; tests inheriting them reach the live
# desktop instead of their own Xvfb and private buses (the first k72 run, 2026-10-21, timed out five tests).
HEADLESS = ('HOME', 'USER', 'LOGNAME', 'SHELL', 'PATH', 'LANG', 'LANGUAGE', 'TZ', 'XDG_RUNTIME_DIR',
            'DBUS_SESSION_BUS_ADDRESS', 'SSL_CERT_FILE', 'SSL_CERT_DIR')


class Skip(Exception):
    """This week's run is skipped; the message says why (public is a safe summary for GitHub)."""
    def __init__(self, message, public=None):
        super().__init__(message)
        self.public = public


class Log:
    def __init__(self):
        self.lines, self.file = [], None

    def __call__(self, message):
        for line in str(message).splitlines() or ['']:
            stamped = f'{datetime.datetime.now().astimezone().isoformat(timespec="seconds")} {line}'
            print(line, flush=True)
            if self.file:
                self.file.write(stamped + '\n')
                self.file.flush()
            else:
                self.lines.append(stamped)

    def attach(self, path):
        self.file = path.open('a')
        self.file.write(''.join(line + '\n' for line in self.lines))
        self.file.flush()

    def close(self):
        if self.file:
            self.file.close()
            self.file = None


def load_module(name, candidates):
    for path in candidates:
        if path.is_file():
            spec = importlib.util.spec_from_file_location(name, path)
            module = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(module)
            return module, path
    raise Skip(f'{name}.py not found in ' + ', '.join(map(str, candidates)),
               public='a required lab helper script was missing')


def desktop_lock_module(tree):
    here = Path(__file__).resolve().parent
    return load_module('desktop_lock', [tree / 'tools/lab/desktop_lock.py', here / 'desktop_lock.py',
                                        here.parent / 'lab/desktop_lock.py'])


def lock_verdict(status, host):
    """Return (skip reason or None, description) for a desktop_lock.py status reply."""
    state = status.get('state')
    lock = status.get('lock') or {}
    who = f"{lock.get('owner', '?')} ({lock.get('session', '?')})"
    purpose = lock.get('purpose', '')
    if state == 'free':
        return None, f'{host} desktop lock: free'
    if state == 'expired':
        return None, f'{host} desktop lock: expired lock of {who} for "{purpose}", ignored'
    if state == 'invalid':
        if status.get('breakable'):
            return None, f'{host} desktop lock: unreadable and over 15 minutes old, ignored'
        return f'{host} desktop lock is unreadable ({status.get("error")}) and recent', ''
    if QUIET.search(purpose):
        return (f'{host} desktop lock is {state} by {who} for "{purpose}": quiet, A/V or performance work', '')
    return None, f'{host} desktop lock: {state} by {who} for "{purpose}"; not quiet work, running headless'


def check_desktop_lock(tree, lock_dir, host, log):
    module, path = desktop_lock_module(tree)
    status = module.Desktop(lock_dir, host).status()
    reason, description = lock_verdict(status, host)
    if reason:
        public = ('the desktop lock was unreadable and recent' if status.get('state') == 'invalid'
                  else 'the desktop lock was held for quiet work')
        raise Skip(reason, public=public)
    log(f'{description} (read with {path})')
    check_quiet_lease(tree, lock_dir, log)


def check_quiet_lease(tree, lock_dir, log):
    """Skip the week while a session holds the builder's quiet lease (desktop_lock.py --resource quiet):
    someone is timing, and the busy loops would spoil it. Only reads the lease; never takes it."""
    here = Path(__file__).resolve().parent
    for candidate in (tree / 'tools/lab/desktop_lock.py', here / 'desktop_lock.py', here.parent / 'lab/desktop_lock.py'):
        if candidate.is_file():
            module, path = load_module('desktop_lock_quiet', [candidate])
            if hasattr(module, 'quiet_holder'):
                break
    else:  # only copies from before the quiet lease (#1827): any lease file counts as held
        if (lock_dir / 'quiet.lock').exists():
            raise Skip(f'{lock_dir / "quiet.lock"} exists and no desktop_lock.py here can read it',
                       public='the quiet lease was held')
        log('quiet lease: free (no lease file)')
        return
    reason = module.quiet_holder(lock_dir, session='')
    if reason:
        raise Skip(reason, public='the quiet lease was held')
    log(f'quiet lease: nobody holds it (read with {path})')


def process_args(pid, proc=Path('/proc')):
    return [part.decode(errors='replace') for part in (proc / str(pid) / 'cmdline').read_bytes().split(b'\0') if part]


def system_uptime(proc=Path('/proc')):
    return float((proc / 'uptime').read_text().split()[0])


def process_age(entry, uptime, clk_tck):
    """Process age in seconds from /proc/<pid>/stat field 22 (starttime), or None if unreadable."""
    try:
        after = (entry / 'stat').read_text().rsplit(')', 1)[1].split()
        starttime = int(after[19])
    except (OSError, IndexError, ValueError):
        return None
    return max(0.0, uptime - starttime / clk_tck)


def suite_kind(comm, args):
    """'ctest' or 'stress_suite.py' for a full-suite process, else None. Exact names, not patterns."""
    if comm == 'ctest':
        return 'ctest'
    if args and Path(args[0]).name.startswith('python'):
        script = next((arg for arg in args[1:] if not arg.startswith('-')), '')
        if Path(script).name == 'stress_suite.py':
            return 'stress_suite.py'
    return None


def other_suites(own=None, proc=Path('/proc'), max_age=STALE_SUITE_SECONDS, uptime=None, clk_tck=None):
    """Return (active, stale) suite processes. Processes older than max_age are ignored and never killed."""
    own = own if own is not None else {os.getpid()}
    if uptime is None:
        try:
            uptime = system_uptime(proc)
        except (OSError, ValueError):
            uptime = None
    if clk_tck is None:
        clk_tck = os.sysconf('SC_CLK_TCK')
    active, stale = [], []
    for entry in proc.iterdir():
        if not entry.name.isdigit() or int(entry.name) in own:
            continue
        try:
            comm = (entry / 'comm').read_text().strip()
            kind = suite_kind(comm, process_args(entry.name, proc))
            uid = entry.stat().st_uid
        except OSError:
            continue
        if not kind:
            continue
        age = process_age(entry, uptime, clk_tck) if uptime is not None else None
        item = {'pid': int(entry.name), 'uid': uid, 'kind': kind, 'ageSeconds': age}
        if age is not None and max_age is not None and age > max_age:
            stale.append(item)
        else:
            active.append(item)
    return sorted(active, key=lambda item: item['pid']), sorted(stale, key=lambda item: item['pid'])


def format_stale_suites(stale):
    return ', '.join(f"{item['kind']} pid {item['pid']} uid {item['uid']} ({item['ageSeconds'] / 86400:.1f} d old)"
                     for item in stale)


def busy_reason(stale_out=None):
    active, stale = other_suites()
    if stale_out is not None:
        stale_out[:] = stale
    if active:
        return 'another suite is running: ' + ', '.join(f"{item['kind']} pid {item['pid']} uid {item['uid']}"
                                                         for item in active)
    load, cpus = os.getloadavg()[0], os.cpu_count() or 1
    if load > cpus:
        return f'load {load:.2f} is above the {cpus} CPUs'
    return None


def wait_until_idle(log, minutes, dry_run, poll=60):
    deadline = time.monotonic() + minutes * 60
    stale, noted_stale = [], set()

    def note_stale():
        fresh = [item for item in stale if item['pid'] not in noted_stale]
        if fresh:
            noted_stale.update(item['pid'] for item in fresh)
            log(f'ignoring stale suite process older than 24 h (not killed): {format_stale_suites(fresh)}')

    reason = busy_reason(stale)
    note_stale()
    public_busy = lambda text: ('another suite was running' if text.startswith('another suite is running')
                                else 'host load stayed above the CPU count')
    if reason and dry_run:
        raise Skip(f'{reason} (a real run would wait up to {minutes} min)', public=public_busy(reason))
    while reason:
        if time.monotonic() >= deadline:
            raise Skip(f'{reason}, still after waiting {minutes} min', public=public_busy(reason))
        log(f'waiting: {reason}')
        time.sleep(poll)
        reason = busy_reason(stale)
        note_stale()
    log(f'no other ctest or stress suite running; load {os.getloadavg()[0]:.2f} on {os.cpu_count()} CPUs')


def free_space(path):
    info = os.statvfs(path)
    return info.f_bavail * info.f_frsize, (info.f_favail if info.f_files else None)


def tree_bytes(path):
    total = 0
    for root, directories, files in os.walk(path):
        for name in directories + files:
            try:
                total += os.lstat(os.path.join(root, name)).st_blocks * 512
            except OSError:
                pass
    return total


def gib(value):
    return f'{value / GIB:.1f} GiB'


def ensure_disk(tree, state_dir, log, dry_run, measure=free_space, extra=0):
    """Room for the build: 10 GiB reserve plus the build (and any extra SDK headroom), removing build/dev if needed."""
    build = tree / 'build/dev'
    try:
        estimate = int(json.loads((state_dir / 'build-size.json').read_text())['bytes'])
    except (OSError, ValueError, KeyError):
        estimate = DEFAULT_BUILD
    anchor = tree if tree.exists() else tree.parent
    free, inodes = measure(anchor)
    if inodes is not None and inodes <= MIN_INODES:
        raise Skip(f'only {inodes} free inodes on {anchor}', public='not enough free inodes')
    if build.is_dir() and not build.is_symlink():
        if free >= RESERVE + INCREMENTAL + extra:
            log(f'disk: {gib(free)} free, keeping the previous build/dev for an incremental build')
            return
        if dry_run:
            log(f'disk: {gib(free)} free; would remove the previous {build} ({gib(estimate)} measured)')
            free += estimate
        else:
            log(f'disk: {gib(free)} free, under {gib(RESERVE + INCREMENTAL + extra)}; removing the previous {build}')
            shutil.rmtree(build)
            free, inodes = measure(anchor)
    needed = estimate + extra
    if free < RESERVE + needed:
        raise Skip(f'disk: {gib(free)} free on {anchor}, needs {gib(RESERVE)} reserve plus a {gib(needed)} build',
                   public='not enough disk space')
    log(f'disk: {gib(free)} free, enough for a {gib(needed)} build plus the {gib(RESERVE)} reserve')


def headless_environment(source=None):
    """The environment for every child: no display, desktop session or tokens, like an SSH login."""
    source = os.environ if source is None else source
    return {key: value for key, value in source.items() if key in HEADLESS or key.startswith('LC_')}


def run(command, log, output=None, **options):
    """Run a command; its output goes to the log, or to OUTPUT (a path) when given. Returns the exit code."""
    log('$ ' + ' '.join(map(str, command)))
    options.setdefault('env', headless_environment())
    with contextlib.ExitStack() as stack:
        stream = stack.enter_context(output.open('a')) if output else subprocess.PIPE
        # Its own process group, so a stopped run stops the whole child (CTest, its tests and the busy loops).
        process = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                   text=True, start_new_session=True, **options)
        try:
            if not output:
                for line in process.stdout:
                    log(line.rstrip('\n'))
            return process.wait()
        except BaseException:
            stop_group(process)
            raise


def stop_group(process, grace=None):
    """Stop a child started by run() and everything left in its process group: SIGTERM, then SIGKILL for
    whatever is still there after GRACE s (STOP_GRACE_SECONDS). Returns once the group is empty."""
    grace = STOP_GRACE_SECONDS if grace is None else grace
    for number, wait in ((signal.SIGTERM, grace), (signal.SIGKILL, 10)):
        try:
            os.killpg(process.pid, number)
        except ProcessLookupError:
            return
        deadline = time.monotonic() + wait
        while time.monotonic() < deadline:
            process.poll()  # reap the leader; members that outlive it still keep the group
            try:
                os.killpg(process.pid, 0)
            except ProcessLookupError:
                return
            time.sleep(.1)


def git(tree, log, *args):
    if run(['git', '-C', str(tree), *args], log):
        raise RuntimeError(f'git {args[0]} failed')


def remove_path(path):
    """Remove a file, symlink (without touching its target) or directory tree if present."""
    if path.is_symlink() or path.is_file():
        path.unlink()
    elif path.is_dir():
        shutil.rmtree(path)


def wanted_aws_release(tree):
    return json.loads((tree / 'cmake/dependency-lock.json').read_text())['awsSdk']['release']


def update_tree(tree, ref, log):
    marker = tree / '.git' / TREE_MARKER
    if not tree.exists():
        if run(['git', 'clone', '--quiet', '--no-checkout', REPO_URL, str(tree)], log):
            raise RuntimeError('git clone failed')
        marker.write_text('Created by tools/ci/stress_weekly.py; only the weekly stress lane uses this tree.\n')
    elif not marker.is_file():
        raise Skip(f'{tree} exists but this script did not create it; not touching it',
                   public='the stress tree was not created by this script')
    git(tree, log, 'fetch', '--quiet', '--prune', '--no-tags', 'origin', f'+refs/heads/{ref}:refs/remotes/origin/{ref}')
    git(tree, log, 'checkout', '--quiet', '--force', '--detach', f'refs/remotes/origin/{ref}')
    git(tree, log, 'clean', '-ffdq')  # untracked files only; the ignored build/ stays
    commit = subprocess.run(['git', '-C', str(tree), 'rev-parse', 'HEAD'], capture_output=True, text=True,
                            check=True, env=headless_environment()).stdout.strip()
    log(f'tree {tree} at origin/{ref} {commit}')
    return commit


def sdk_cache_key(tree):
    result = subprocess.run(
        [sys.executable, '-I', str(tree / 'tools/ci/sdk_cache.py'), 'key',
         '--contract', 'tools/ci/provision-linux-sdk.sh'],
        cwd=tree, env=headless_environment(), capture_output=True, text=True, stdin=subprocess.DEVNULL)
    if result.returncode != 0:
        raise RuntimeError((result.stderr or result.stdout or 'sdk_cache.py key failed').strip())
    return result.stdout.strip().splitlines()[-1]


def ensure_sdk(tree, state_dir, jobs, out, log):
    """Verify or provision the locked AWS SDK in tree/build/sdk using CI's sdk_cache.py and
    provision-linux-sdk.sh. Returns None on success, or a short failure reason."""
    release = wanted_aws_release(tree)
    key = sdk_cache_key(tree)
    sdk = tree / 'build/sdk'
    manifest = tree / 'build/sdk-cache.json'
    licenses = sdk / 'share/putgd-ci/aws-sdk-source-licenses/LICENSE'
    if sdk.is_dir() and not sdk.is_symlink() and manifest.is_file() and licenses.is_file():
        verify = subprocess.run(
            [sys.executable, '-I', str(tree / 'tools/ci/sdk_cache.py'), 'verify', '--key', key],
            cwd=tree, env=headless_environment(), capture_output=True, text=True, stdin=subprocess.DEVNULL)
        if verify.returncode == 0:
            log(f'AWS SDK {release}: verified cached prefix at {sdk}')
            return None
        why = (verify.stderr or verify.stdout).strip().splitlines()[-1] if (verify.stderr or verify.stdout).strip() else 'cache mismatch'
        log(f'AWS SDK {release}: cached prefix invalidated ({why}); reprovisioning')
    else:
        log(f'AWS SDK {release}: provisioning prefix with tools/ci/provision-linux-sdk.sh (-j {jobs})')
    # Unlink any legacy symlinks without touching their targets, and clear build/dev for a clean rebuild.
    for path in (sdk, tree / 'build/dependencies', tree / 'build/aws', manifest, tree / 'build/dev'):
        remove_path(path)
    ensure_disk(tree, state_dir, log, False, extra=SDK_BUILD)
    env = dict(headless_environment(), PUTGD_SDK_JOBS=str(jobs))
    try:
        if run([*NICE, 'bash', str(tree / 'tools/ci/provision-linux-sdk.sh')], log, out / 'build.log',
               cwd=tree, env=env):
            return f'AWS SDK {release} provisioning failed'
        if run([*NICE, sys.executable, '-I', str(tree / 'tools/ci/sdk_cache.py'), 'seal', '--key', key],
               log, out / 'build.log', cwd=tree):
            return f'AWS SDK {release} cache seal failed'
    finally:
        for path in (tree / 'build/aws', tree / 'build/dependencies'):
            remove_path(path)
    log(f'AWS SDK {release}: provisioned and sealed at {sdk}')
    return None


def read_token(path):
    """Return (token, None) or (None, why). Refuses files that aren't private regular files of this user."""
    try:
        info = os.lstat(path)
    except FileNotFoundError:
        return None, f'{path} is missing'
    if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid():
        return None, f'{path} is not a regular file owned by this user; not reading it'
    if info.st_mode & 0o077:
        return None, f'{path} has mode {stat.S_IMODE(info.st_mode):03o}, not 600; not reading it'
    token = Path(path).read_text().strip()
    if not token or not token.isprintable() or any(character.isspace() for character in token):
        return None, f'{path} does not hold a single token'
    return token, None


MAX_REASON_CHARS = 200
IPV4_RE = re.compile(r'\b(?:\d{1,3}\.){3}\d{1,3}\b')
ABS_PATH_RE = re.compile(r'(?<!\w)(?<![:/])/[^\s\'"`)\],;:]+')
HOME_PATH_RE = re.compile(r'(?:/var)?/home/[^\s\'"`)\],;:]+')


def sanitize_reason(text, token=None, home=None, host=None, user=None, max_chars=MAX_REASON_CHARS):
    """Strip secrets, home/local paths, host names, user names and IPv4 addresses, and cap length."""
    cleaned = ' '.join(str(text).split())
    if token:
        cleaned = cleaned.replace(token, '[token]')
    home_path = HOME if home is None else Path(home)
    home_variants = {str(home_path)}
    try:
        home_variants.add(str(home_path.resolve()))
    except OSError:
        pass
    for prefix in sorted((p for p in home_variants if p and p != '/'), key=len, reverse=True):
        cleaned = re.sub(re.escape(prefix) + r'[^\s\'"`)\],;:]*', '[path]', cleaned)
    cleaned = HOME_PATH_RE.sub('[path]', cleaned)
    cleaned = ABS_PATH_RE.sub('[path]', cleaned)
    host_inputs = (host,) if isinstance(host, str) else tuple(host or ())
    hosts = set()
    for candidate in (*host_inputs, socket.gethostname()):
        if candidate and len(candidate) >= 2:
            hosts.add(candidate)
            short = candidate.split('.', 1)[0]
            if len(short) >= 2:
                hosts.add(short)
    for name in sorted(hosts, key=len, reverse=True):
        cleaned = re.sub(r'(?i)(?<!\w)' + re.escape(name) + r'(?!\w)', '[host]', cleaned)
    users = set()
    for candidate in (user, os.environ.get('USER'), os.environ.get('LOGNAME'), home_path.name):
        if candidate and len(candidate) >= 2:
            users.add(candidate)
    for name in sorted(users, key=len, reverse=True):
        cleaned = re.sub(r'(?i)(?<!\w)' + re.escape(name) + r'(?!\w)', '[user]', cleaned)
    cleaned = IPV4_RE.sub('[addr]', cleaned)
    if len(cleaned) > max_chars:
        cleaned = cleaned[:max_chars - 3].rstrip() + '...'
    return cleaned


def run_date(status):
    results = status.get('results')
    if results:
        match = RUN_NAME.match(Path(results).name)
        if match:
            return match[1]
    started = status.get('started') or ''
    if len(started) >= 10 and re.fullmatch(r'\d{4}-\d{2}-\d{2}', started[:10]):
        return started[:10]
    return datetime.date.today().isoformat()


def format_problem_comment(status, token=None, home=None, host=None, user=None):
    state = status.get('status', 'error')
    raw = status.get('publicReason') or status.get('reason') or state
    reason = sanitize_reason(raw, token=token, home=home,
                             host=host if host is not None else status.get('host'), user=user)
    parts = [f'Date: {run_date(status)}', f'status: `{state}`']
    if status.get('commit'):
        parts.append(f"commit `{status['commit'][:12]}`")
    parts.append('the log is on the machine.')
    return f"The weekly stress test didn't finish: {reason}\n\n" + ' · '.join(parts) + '\n'


def post_issue_comment(repo, issue_number, body, token, api_url=None):
    api = (api_url or os.environ.get('GITHUB_API_URL') or 'https://api.github.com').rstrip('/')
    request = urllib.request.Request(
        f'{api}/repos/{repo}/issues/{issue_number}/comments',
        method='POST',
        data=json.dumps({'body': body}).encode(),
    )
    request.add_header('Authorization', 'Bearer ' + token)
    request.add_header('Accept', 'application/vnd.github+json')
    request.add_header('X-GitHub-Api-Version', '2022-11-28')
    request.add_header('Content-Type', 'application/json')
    with urllib.request.urlopen(request, timeout=15) as response:
        data = response.read()
    return json.loads(data) if data else {}


def report_problem(status, token_file, repo, issue_number, log, host_name=None, poster=post_issue_comment):
    if not issue_number or issue_number <= 0:
        log('status reporting disabled (--status-issue 0)')
        return 'disabled'
    token, why = read_token(token_file)
    if token is None:
        log(f'GitHub token {why}: not commenting on {repo}#{issue_number}')
        return f'skipped: token {why}'
    hosts = tuple(h for h in (status.get('host'), host_name) if h)
    body = format_problem_comment(status, token=token, host=hosts)
    try:
        posted = poster(repo, issue_number, body, token)
    except Exception as error:  # includes http.client.HTTPException, URLError, OSError, ValueError
        safe = str(error).replace(token, '[token]')
        log(f'failed to comment on {repo}#{issue_number}: {safe}')
        return f'failed: {safe}'
    url = posted.get('html_url') or f'{repo}#{issue_number}'
    log(f'reported {status.get("status")} week to {url}')
    return f'commented: {url}'


def update_tracker(tree, ledger, token_file, repo, log):
    token, why = read_token(token_file)
    if token is None:
        log(f'GitHub token {why}: not commenting on flaky-test issues; the results stay in {ledger.parent}')
        return f'skipped: token {why}'
    environment = dict(headless_environment(), GH_TOKEN=token)
    result = subprocess.run([sys.executable, '-I', str(tree / 'tools/ci/flake_ledger.py'), 'issues', str(ledger),
                             '--repo', repo], env=environment, capture_output=True, text=True, timeout=900,
                            stdin=subprocess.DEVNULL)
    for line in (result.stdout + result.stderr).splitlines():
        log(line.replace(token, '[token]'))
    return 'updated' if result.returncode == 0 else f'failed: flake_ledger.py exited {result.returncode}'


def new_run_dir(results, day):
    results.mkdir(parents=True, exist_ok=True)
    for number in range(1, 100):
        directory = results / (f'weekly-{day}' + (f'-{number}' if number > 1 else ''))
        try:
            directory.mkdir()
        except FileExistsError:
            continue
        (directory / RUN_MARKER).write_text('Created by tools/ci/stress_weekly.py; pruned after --keep weeks.\n')
        return directory
    raise RuntimeError(f'no free weekly-{day} directory name in {results}')


def prune(results, keep, log, current=None):
    """Delete this script's weekly-* directories older than the newest KEEP dates. Returns the deleted paths."""
    if not results.is_dir():
        return []
    runs = []
    for directory in results.iterdir():
        match = RUN_NAME.match(directory.name)
        if match and directory.is_dir() and not directory.is_symlink() and (directory / RUN_MARKER).is_file():
            runs.append((match[1], directory))
    kept = set(sorted({day for day, _ in runs}, reverse=True)[:keep])
    deleted = []
    for day, directory in sorted(runs):
        if day not in kept and directory != current:
            shutil.rmtree(directory)
            deleted.append(directory)
            log(f'retention: removed {directory} (keeping the newest {keep} weeks)')
    return deleted


def suite_command(args, tree, out, label):
    return [*NICE, sys.executable, '-I', str(tree / 'tools/ci/stress_suite.py'), '--source', str(tree), '--out', str(out),
            '--iterations', str(args.iterations), '--hogs', str(args.hogs), '--hog-nice', '19',
            '--time-scale', str(args.time_scale),
            '--label', label, '--', '--preset', 'dev', '-L', 'integration', '--parallel', str(args.parallel),
            '--resource-spec-file', str(tree / 'tools/ci/ctest-resources.json')]


def parse(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    parser.add_argument('--dry-run', action='store_true', help='check the guards and print the plan only')
    parser.add_argument('--ref', default=os.environ.get('PUTGD_STRESS_REF') or 'nightly', help='branch to test')
    parser.add_argument('--host', default='k72', help='desktop lock host name')
    parser.add_argument('--lock-dir', type=Path,
                        default=Path(os.environ.get('PUTGD_STRESS_LOCK_DIR') or HOME / 'putgd-lab/locks'))
    parser.add_argument('--tree', type=Path, default=HOME / 'work/put.gd-stress')
    parser.add_argument('--results', type=Path, default=HOME / 'work/flake-stress')
    parser.add_argument('--state-dir', type=Path, default=HOME / '.local/state/putgd-stress')
    parser.add_argument('--token-file', type=Path, default=HOME / '.config/putgd-stress/github-token')
    parser.add_argument('--repo', default=REPO)
    parser.add_argument('--status-issue', type=int,
                        default=int(os.environ.get('PUTGD_STRESS_STATUS_ISSUE') or DEFAULT_STATUS_ISSUE),
                        help='existing issue number to comment on when a week is skipped or broken (0 disables)')
    parser.add_argument('--iterations', type=int, default=10)
    parser.add_argument('--hogs', type=int, default=4)
    parser.add_argument('--time-scale', type=int, default=3)
    parser.add_argument('--parallel', type=int, default=4)
    parser.add_argument('--jobs', type=int, default=3)
    parser.add_argument('--keep', type=int, default=8, help='weeks of results to keep')
    parser.add_argument('--wait-minutes', type=int, default=60)
    args = parser.parse_args(argv)
    if not re.fullmatch(r'[A-Za-z0-9._/-]+', args.ref) or '..' in args.ref:
        parser.error(f'--ref {args.ref!r} is not a plain branch name')
    if args.keep < 1:
        parser.error('--keep must be at least 1')
    if args.status_issue < 0:
        parser.error('--status-issue must be 0 or a positive issue number')
    if not 1 <= args.jobs <= 4 or not 1 <= args.parallel <= 4:
        parser.error('--jobs and --parallel must be 1 to 4: a builder runs at most 4 jobs per session')
    return args


def main(argv=None):
    args = parse(argv)
    log = Log()
    log(f'putgd weekly stress lane on {socket.gethostname()}' + (' (dry run)' if args.dry_run else '')
        + f': origin/{args.ref}, {args.iterations} runs, {args.hogs} busy loops, scale {args.time_scale}')
    args.state_dir.mkdir(parents=True, exist_ok=True, mode=0o700)
    with (args.state_dir / 'weekly.lock').open('a') as guard:
        try:
            fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            reason = f'another weekly run holds {args.state_dir / "weekly.lock"}'
            log(f'skipped: {reason}')
            if not args.dry_run:
                report_problem({'status': 'skipped', 'host': socket.gethostname(), 'ref': args.ref,
                                'reason': reason, 'publicReason': 'another weekly run was already running'},
                               args.token_file, args.repo, args.status_issue, log, host_name=args.host)
            return 0
        if args.dry_run:
            return dry_run(args, log)
        try:
            return weekly_run(args, log)
        finally:
            log.close()


def weekly_run(args, log):
    def on_signal(number, _frame):
        raise KeyboardInterrupt(f'signal {number}')
    previous = signal.signal(signal.SIGTERM, on_signal)

    out = new_run_dir(args.results, datetime.date.today().isoformat())
    log.attach(out / 'weekly.log')
    status = {'status': 'running', 'host': socket.gethostname(), 'ref': args.ref, 'results': str(out),
              'started': datetime.datetime.now().astimezone().isoformat(timespec='seconds')}
    code = 0
    try:
        check_desktop_lock(args.tree, args.lock_dir, args.host, log)
        wait_until_idle(log, args.wait_minutes, False)
        check_desktop_lock(args.tree, args.lock_dir, args.host, log)  # a timing run may have started while it waited
        status['commit'] = update_tree(args.tree, args.ref, log)
        ensure_disk(args.tree, args.state_dir, log, False)
        clock = time.monotonic()
        build_error = ensure_sdk(args.tree, args.state_dir, args.jobs, out, log)
        if not build_error:
            licenses_dir = args.tree / 'build/sdk/share/putgd-ci/aws-sdk-source-licenses'
            if run([*NICE, 'cmake', '--preset', 'dev', '-DPUTGD_TEST_TIMEOUT_SCALE=3',
                    f'-DPUTGD_AWS_SOURCE_DIR={licenses_dir}'], log, out / 'build.log', cwd=args.tree):
                build_error = 'cmake configure failed'
        if not build_error:
            if run([*NICE, 'cmake', '--build', '--preset', 'dev', '-j', str(args.jobs)], log,
                   out / 'build.log', cwd=args.tree):
                build_error = 'cmake build failed'
        if build_error:
            tail = (out / 'build.log').read_text(errors='replace').splitlines()[-40:] if (out / 'build.log').is_file() else []
            log(f'{build_error}; the last lines of build.log:\n' + '\n'.join(tail))
            status.update(status='build-failed', reason=build_error)
            return 1
        status['buildSeconds'] = round(time.monotonic() - clock)
        build_size = tree_bytes(args.tree / 'build/dev')
        (args.state_dir / 'build-size.json').write_text(json.dumps({'bytes': build_size}) + '\n')
        log(f'built in {status["buildSeconds"]} s; build/dev is {gib(build_size)}')
        # A desktop lock for quiet work or a timing run's quiet lease may have started meanwhile.
        check_desktop_lock(args.tree, args.lock_dir, args.host, log)
        wait_until_idle(log, args.wait_minutes, False)
        check_desktop_lock(args.tree, args.lock_dir, args.host, log)
        clock = time.monotonic()
        status['stressExit'] = run(suite_command(args, args.tree, out, out.name), log, cwd=args.tree)
        status['stressSeconds'] = round(time.monotonic() - clock)
        if not (out / 'ledger.json').is_file():
            status.update(status='stress-failed',
                          reason=f'stress_suite.py exited {status["stressExit"]} without writing ledger.json')
            return 1
        status['tracker'] = update_tracker(args.tree, out / 'ledger.json', args.token_file, args.repo, log)
        if status['stressExit'] == 0:
            status['status'] = 'completed'
        else:
            status.update(status='interrupted', reason=f'stress_suite.py exited {status["stressExit"]}')
        log(f'results: {out}/ledger.json and {out}/summary.md')
    except Skip as skipped:
        status.update(status='skipped', reason=str(skipped))
        if skipped.public:
            status['publicReason'] = skipped.public
        log(f'skipped this week: {skipped}')
    except KeyboardInterrupt as stopped:
        status.update(status='interrupted', reason=str(stopped))
        log(f'interrupted: {stopped}')
        code = 1
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError, KeyError) as error:
        status.update(status='error', reason=str(error))
        log(f'error: {error}')
        code = 1
    finally:
        signal.signal(signal.SIGTERM, previous)
        if status.get('status') != 'completed':
            status['statusReport'] = report_problem(
                status, args.token_file, args.repo, args.status_issue, log, host_name=args.host)
        status['ended'] = datetime.datetime.now().astimezone().isoformat(timespec='seconds')
        (out / 'weekly.json').write_text(json.dumps(status, indent=1) + '\n')
        prune(args.results, args.keep, log, current=out)
    return code


def dry_run(args, log):
    try:
        check_desktop_lock(args.tree, args.lock_dir, args.host, log)
        wait_until_idle(log, args.wait_minutes, True)
        if args.tree.exists() and not (args.tree / '.git' / TREE_MARKER).is_file():
            raise Skip(f'{args.tree} exists but this script did not create it')
        log(f'would fetch origin/{args.ref} into {args.tree}' + ('' if args.tree.exists() else ' (new clone)')
            + f' and verify or provision the locked AWS SDK via tools/ci/sdk_cache.py and'
            + f' tools/ci/provision-linux-sdk.sh (PUTGD_SDK_JOBS={args.jobs})')
        log('would take no quiet lease; every child runs under ' + ' '.join(NICE))
        ensure_disk(args.tree, args.state_dir, log, True)
        licenses_dir = args.tree / 'build/sdk/share/putgd-ci/aws-sdk-source-licenses'
        log('would run: ' + ' '.join(NICE) + f' cmake --preset dev -DPUTGD_TEST_TIMEOUT_SCALE=3 -DPUTGD_AWS_SOURCE_DIR={licenses_dir}')
        log('would run: ' + ' '.join(NICE) + f' cmake --build --preset dev -j {args.jobs}')
        day = datetime.date.today().isoformat()
        log('would run: ' + ' '.join(suite_command(args, args.tree, args.results / f'weekly-{day}', f'weekly-{day}')))
        _token, why = read_token(args.token_file)
        issue_note = f' or {args.repo}#{args.status_issue}' if args.status_issue > 0 else ''
        if why:
            log(f'GitHub token {why}: would not comment on flaky-test issues{issue_note}')
        else:
            log(f'GitHub token present ({args.token_file}, mode 600): would comment on flaky-test issues'
                + (f' and report skipped or broken weeks to {args.repo}#{args.status_issue}'
                   if args.status_issue > 0 else ''))
        log(f'would keep the newest {args.keep} weeks of weekly-* results in {args.results}')
    except Skip as skipped:
        log(f'dry run: a real run would skip this week: {skipped}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
