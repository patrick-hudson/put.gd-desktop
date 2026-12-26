"""Read historical nightly results and verify evidence archives.

The standalone test harness owns desktop execution. The release helpers
here are also used by the headless Imgur canary.
"""
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tarfile
import uuid

ROOT = Path(__file__).resolve().parents[2]
FLOWS = dict(idle_memory='Idle memory', region_upload='Region', window_desktop='Window / desktop',
             recording_upload='Recording → upload', edit_upload='Edit → upload',
             link_browser='Link → browser', history_delete='History delete',
             auto_copy='Auto-copy', upload_clipboard='Upload clipboard',
             copy_image='Copy image', survives_exit='Survives exit',
             file_manager_upload='Right-click upload', window_recording='Window recording',
             tray_menu='Tray menu', copy_text='Copy text / redact',
             s3_region_upload='Live S3', s3_r2_region_upload='Live R2', proton_region_upload='Live Proton',
             imgur_region_upload='Live Imgur')
LOCAL = [name for name in FLOWS if not name.startswith(('s3_', 'proton_', 'imgur_'))]
OWN_FLOWS = dict(long_recording='Two-minute recording')
LABELS = FLOWS | OWN_FLOWS
STATUS_MARK = {'green': '🟢', 'red': '🔴', 'not_run': '⚪', 'unsupported': '➖'}
STABLE_TAG = re.compile(r'v\d{2}\.\d{3,4}\.\d+')
TAG = re.compile(r'v\d{2}\.\d{3,4}\.\d+-nightly')
HOSTS = ('m74', 'd69', 'k72', 'aurora-amd', 'f44', 'nixos66')
HOST_BLOCKED_ALERT = 2  # nights running


class NotRun(RuntimeError):
    """Infrastructure prevented a valid app-flow observation."""


def cell(status='not_run', assertion='', **proof):
    return dict(status=status, green=status == 'green', assertion=assertion, **proof)


def passed(value):
    """A cell that needs no follow-up: green, or a feature the desktop does not support."""
    return value['status'] in ('green', 'unsupported')


def save(path, value):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    tmp = path.with_suffix(path.suffix + '.tmp')
    tmp.write_text(json.dumps(value, indent=2, ensure_ascii=False) + '\n')
    tmp.chmod(0o600)
    tmp.replace(path)


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def private_file(path):
    path = Path(path)
    info = path.lstat()
    if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
            or info.st_mode & 0o077 or info.st_nlink != 1):
        raise RuntimeError('private configuration must be an owned mode-0600 regular file')
    return path


class GitHub:
    def __init__(self, repo, token):
        self.repo = repo
        self.env = dict(os.environ, GH_TOKEN=private_file(token).read_text().strip())

    def gh(self, *args):
        result = subprocess.run(['gh', *args], cwd=ROOT, env=self.env, capture_output=True, timeout=900)
        if result.returncode:
            raise RuntimeError(f'gh failed (exit {result.returncode}); private log retained')
        return result.stdout.decode()

    def api(self, path, method='GET', body=None):
        result = subprocess.run(['gh', 'api', path, '--method', method,
                                 *(['--input', '-'] if body is not None else [])],
                                input=json.dumps(body) if body is not None else None,
                                text=True, capture_output=True, env=self.env, timeout=120)
        if result.returncode:
            raise RuntimeError('GitHub request failed; response withheld')
        return json.loads(result.stdout) if result.stdout.strip() else {}

    def asset(self, asset_id, target):
        # Draft assets have no public download route. gh supplies authentication
        # from the private environment, never from argv or a receipt.
        with target.open('xb') as stream:
            result = subprocess.run(['gh', 'api', f'repos/{self.repo}/releases/assets/{asset_id}',
                                     '-H', 'Accept: application/octet-stream'],
                                    stdout=stream, stderr=subprocess.PIPE, env=self.env, timeout=900)
        if result.returncode:
            raise RuntimeError('authenticated release asset download failed')

    def issues(self):
        issues = []
        for page in range(1, 1001):
            values = self.api(f'repos/{self.repo}/issues?state=all&per_page=100&page={page}')
            issues.extend(i for i in values if 'pull_request' not in i)
            if len(values) < 100:
                return issues
        raise RuntimeError('issue pagination limit exceeded')

    def issue(self, title, body, existing=None):
        base = f'repos/{self.repo}/issues'
        return self.api(base + (f'/{existing["number"]}' if existing else ''),
                        'PATCH' if existing else 'POST', dict(title=title, body=body, state='open'))


def validate_release(release, tag, stable_draft=False):
    pattern = STABLE_TAG if stable_draft else TAG
    if (not tag or not pattern.fullmatch(tag) or release['tag_name'] != tag
            or bool(release['draft']) != stable_draft
            or stable_draft and bool(release.get('prerelease'))):
        raise RuntimeError('expected a named stable draft' if stable_draft
                           else 'expected a published nightly release tag')


def tag_commit(github, tag):
    obj = github.api(f'repos/{github.repo}/git/ref/tags/{tag}')['object']
    for _ in range(8):
        if obj['type'] == 'commit' and re.fullmatch('[0-9a-f]{40}', obj['sha']):
            return obj['sha']
        if obj['type'] != 'tag':
            break
        obj = github.api(f'repos/{github.repo}/git/tags/{obj["sha"]}')['object']
    raise RuntimeError('release tag does not resolve to a commit')


def release_assets(github, tag, out, rows, *, release=None):
    """Download the published bytes; every selected package must match SHA256SUMS."""
    out.mkdir(mode=0o700)
    version = tag[1:]
    assets = {f'putgd-{version}-{row["asset"]}' for row in rows if row.get("package") != "nix"}
    for name in sorted(assets | {'SHA256SUMS', 'release-builds.json'}):
        if release is not None:
            matches = [a for a in release['assets'] if a['name'] == name]
            if len(matches) != 1:
                raise RuntimeError('missing or duplicate draft asset: '+name)
            github.asset(matches[0]['id'], out/name)
        else:
            github.gh('release', 'download', tag, '--repo', github.repo, '--pattern', name, '--dir', str(out))
    sums = {}
    for line in (out/'SHA256SUMS').read_text().splitlines():
        sha, name = line.split(maxsplit=1)
        name = name.lstrip('*')
        if name in sums or not re.fullmatch('[0-9a-f]{64}', sha):
            raise RuntimeError('invalid SHA256SUMS')
        sums[name] = sha
    for name in assets | {'release-builds.json'}:
        if sums.get(name) != digest(out/name):
            raise RuntimeError('release asset checksum mismatch')
    identity = json.loads((out/'release-builds.json').read_text())['release']
    if identity['tag'] != tag or not re.fullmatch('[0-9a-f]{40}', identity['gitCommit']):
        raise RuntimeError('release identity mismatch')
    if release is not None and identity['gitCommit'] != tag_commit(github, tag):
        raise RuntimeError('release build differs from tag commit')
    return identity


def idle_reading(rows):
    """The idle-memory recipe's flat summary for the public receipt, if it got that far."""
    match = next(filter(None, (re.search(r'idle_memory=(\{.*?\})', r.get('note') or '') for r in rows)), None)
    try:
        return json.loads(match[1]) if match else None
    except ValueError:
        return None


def verdict(out, recipe):
    """Only terminal audited automatic assertions count; review/visual flags do not."""
    from tools.lab.terminal_evidence import require_terminal
    try:
        terminal = require_terminal(out)
        receipt = json.loads((Path(out)/'receipt.json').read_text())
        rows = [r for r in receipt['interactions'] if r['recipe'] == recipe]
        env = receipt['environment']
        observed = env.get('observed_build', {})
        if observed.get('gitCommit') != env.get('build') or observed.get('dirty') is not False:
            return cell(assertion='installed clean build was not verified')
        passed = bool(rows) and all(r['functional'] == 'passed' for r in rows)
        assertion = next((r.get('note') or r['functional'] for r in rows if r['functional'] != 'passed'), '')
        if not rows:
            assertion = env.get('blocked') or 'flow produced no assertion receipt'
        if env.get('cleanup_errors'):
            assertion = 'private target cleanup failed'
        # The runner retains safe assertion messages for RecipeFailed; unexpected
        # driver errors, blocked fixtures, deadlines and cleanup are infrastructure.
        infrastructure = ('driver error:', 'fixture cleanup failed', 'recipe cleanup',
                          'deadline exceeded', 'shell crashed')
        failed = any(r['functional'] == 'failed' for r in rows)
        status = 'green' if passed else 'red' if failed else 'not_run'
        input_blocked = re.search(r"(?:input target '[^']+'|desktop input) is obscured by "
                                 r"'(?:shell overview|no focused window)'(?: \(window None\))?$", assertion)
        if (env.get('cleanup_errors') or env.get('interrupted') or not rows
                or input_blocked or any(text in assertion.lower() for text in infrastructure)):
            status = 'not_run'
        memory = {'memory': idle_reading(rows)} if recipe == 'outcomes.idle_memory' else {}
        return cell(status, assertion[-1800:], terminal=terminal, observedBuild=observed['gitCommit'],
                    observations=list(dict.fromkeys((r.get('note') or '')[-1800:] for r in rows)),
                    receiptSha256=digest(Path(out)/'receipt.json'), receipt=str(Path(out)/'receipt.json'), **memory)
    except (OSError, ValueError, KeyError, RuntimeError, TypeError):
        return cell(assertion='terminal audited receipt missing or invalid', receipt=str(Path(out)/'receipt.json'))


UNAUDITED_ATTEMPT = 'unaudited-attempt.json'


def unaudited_attempt(attempt):
    """True when the operator recorded this attempt as unaudited and its receipt is the one they saw."""
    path = attempt/UNAUDITED_ATTEMPT
    if not path.exists():
        return False
    record = json.loads(private_file(path).read_text())
    if (record.get('schemaVersion') != 1 or record.get('kind') != 'unaudited-attempt'
            or record.get('attempt') != attempt.name or os.path.lexists(attempt/'terminal.json')
            or record.get('receiptSha256') != digest(attempt/'receipt.json')):
        raise NotRun('guest retained: '+str(path)+' does not match the attempt receipt')
    return True


def keep_aside(path):
    """Copy an evidence file aside before a retirement replaces it; earlier copies are never overwritten."""
    if path.exists():
        shutil.copy2(path, path.with_name(path.name+'.before-recovery-'+uuid.uuid4().hex[:8]))


def evidence_file(path):
    """True for a file guarded cleanup would accept as evidence: owned, regular, single-link, no symlink in its path."""
    from tools.lab.overlay_cleanup import CleanupError, _regular
    try:
        _regular(path)
        return True
    except (CleanupError, OSError):
        return False


def put_back(source, target):
    """Make target byte-for-byte the kept copy source, keeping the current target aside."""
    if os.path.lexists(target) and not evidence_file(target):
        raise NotRun('guest retained: '+str(target)+' is not an owned single-link regular file; inspect it before recovery')
    keep_aside(target)
    temporary = target.with_name(target.name+'.restore-'+uuid.uuid4().hex[:8])
    shutil.copy2(source, temporary)
    temporary.replace(target)


def kept_copy(out, name, sha256):
    """The current file or a copy an earlier retirement kept aside whose bytes hash to sha256, or None."""
    for path in [out/name, *sorted(out.glob(name+'.before-recovery-*'))]:
        if evidence_file(path) and digest(path) == sha256:
            return path
    return None


def settle_earlier_manifest(run, out):
    """Put back the evidence an earlier retirement's cleanup receipt names (#1681). True when a receipt exists.

    Guarded cleanup records the hash of the completion manifest it checked in run/overlay-cleanup.json.
    A retirement interrupted after that writes no new evidence on retry: it re-verifies the manifest the
    receipt names. When a later retry already replaced the manifest or completion.json (an older controller,
    or the documented manual call of retire), the earlier attempt's exact bytes are still in the evidence as
    .before-recovery copies, so the retry puts those back. A manifest whose bytes are nowhere in the
    evidence is a foreign change and is refused here; a member file changed since is refused by cleanup.
    """
    receipt_path = run/'overlay-cleanup.json'
    if not os.path.lexists(receipt_path):
        return False
    manifest = out/'completion-manifest.json'
    try:
        named = json.loads(receipt_path.read_text()).get('evidence')
    except (OSError, ValueError, AttributeError):
        named = None
    if not (isinstance(named, dict) and named.get('manifest') == str(manifest)
            and isinstance(named.get('sha256'), str)):
        # Not a receipt for this evidence: guarded cleanup refuses it with its own reason.
        return True
    earlier = kept_copy(out, manifest.name, named['sha256'])
    if earlier is None:
        raise NotRun('guest retained: the cleanup receipt names a completion manifest that is not in the evidence; '
                     'inspect '+str(out)+' before recovery')
    files = json.loads(earlier.read_text()).get('files')
    proof = files.get('completion.json') if isinstance(files, dict) else None
    completion = kept_copy(out, 'completion.json', proof) if isinstance(proof, str) else None
    if completion is None:
        raise NotRun('guest retained: the cleanup receipt\'s completion manifest names a completion.json that is '
                     'not in the evidence; inspect '+str(out)+' before recovery')
    if earlier != manifest:
        put_back(earlier, manifest)
    if completion != out/'completion.json':
        put_back(completion, out/'completion.json')
    return True


def finish_retirement(run, out):
    """Guarded cleanup against the manifest an earlier retirement's receipt names."""
    from tools.lab import lab
    settle_earlier_manifest(run, out)
    info = lab.state(run)
    # Only conventional goldens have a work/lab-images root. Guarded cleanup
    # validates the immutable store image and its recorded digest separately.
    images_root = None if info.get('profile') == 'nixos-hyprland' else Path(info['golden']).parents[1]
    save(out/'retirement.json', lab.cleanup_overlay(run, evidence_manifest=out/'completion-manifest.json',
         images_root=images_root))


def archived_files(archive):
    """{member name: sha256} of an evidence archive's regular files."""
    with tarfile.open(archive) as stream:
        return {member.name: hashlib.sha256(stream.extractfile(member).read()).hexdigest()
                for member in stream.getmembers() if member.isfile()}


def exact_archive_files(archive):
    """archived_files, only for an archive that is one whole tar and nothing else.

    tarfile stops at the end-of-archive marker and never checks the gzip footer. Read the gzip stream
    to its end (a truncated footer raises) and refuse any data after the tar but zero padding (a
    concatenated gzip member or appended bytes).
    """
    with gzip.open(archive) as compressed, tarfile.open(fileobj=compressed, mode='r:') as stream:
        files = {member.name: hashlib.sha256(stream.extractfile(member).read()).hexdigest()
                 for member in stream.getmembers() if member.isfile()}
        compressed.seek(stream.offset)
        while chunk := compressed.read(1 << 20):
            if chunk.strip(b'\0'):
                raise ValueError('data after the evidence archive')
    return files


def attempt_files(out, attempts):
    """{relative name: sha256} of every regular file under the attempt directories."""
    files = {}
    for attempt in attempts:
        for path in attempt.rglob('*'):
            if path.is_file() and not path.is_symlink():
                files[str(path.relative_to(out))] = digest(path)
    return files


def earlier_archive(out, attempts):
    """An archive an interrupted earlier retirement already wrote that holds exactly these attempts' files."""
    from tools.lab.terminal_evidence import require_terminal
    # The same terminal audit collect() requires before it archives anything.
    for attempt in attempts:
        require_terminal(attempt)
    current = None
    for archive in sorted(out.glob('attachments*.tgz')):
        if not re.fullmatch(r'attachments(-recovery-[0-9a-f]{8})?\.tgz', archive.name) or not evidence_file(archive):
            continue
        current = attempt_files(out, attempts) if current is None else current
        try:
            if exact_archive_files(archive) == current:
                return archive
        except Exception:
            # A partial or unreadable archive is never reused; a fresh one is written.
            continue
    return None


def retire(run, out, rows):
    from tools.lab import lab
    if settle_earlier_manifest(run, out):
        # Guarded cleanup already prepared or finished from earlier evidence: never write new evidence.
        lab.reset(run)
        finish_retirement(run, out)
        return
    info = lab.state(run)
    # Collect only terminal audited run directories. Rehash the archive before
    # writing the existing guarded cleanup manifest; never remove failed evidence.
    from tools.lab.terminal_evidence import collect
    attempts = [p.parent for p in out.glob('*/receipt.json')]
    # An attempt killed before its terminal proof is archived nowhere and stays in place; its operator
    # record and receipt are hashed into the completion manifest instead.
    unaudited = sorted((a for a in attempts if unaudited_attempt(a)), key=lambda a: a.name)
    attempts = [a for a in attempts if a not in unaudited]
    # A retry after an interruption before guarded cleanup reuses the archive the earlier attempt wrote
    # and checked, so each retry does not add another copy of the row's evidence.
    archive = earlier_archive(out, attempts) if attempts else None
    if attempts and archive is None:
        archive = out/'attachments.tgz'
        if archive.exists():
            archive = out/('attachments-recovery-'+uuid.uuid4().hex[:8]+'.tgz')
        collect(attempts, archive)
        for name, sha256 in archived_files(archive).items():
            if sha256 != digest(out/name):
                raise RuntimeError('exported evidence checksum mismatch')
    for name in ('completion.json', 'completion-manifest.json'):
        keep_aside(out/name)
    completion = dict(schemaVersion=1, kind='vm-overlay-cleanup-evidence', run=str(run),
        runId=info['id'], completed=True, evidenceExportVerified=True,
        outcome='passed' if rows and not unaudited and all(passed(c) for c in rows.values()) else 'failed')
    if unaudited:
        completion['unauditedAttempts'] = [a.name for a in unaudited]
    save(out/'completion.json', completion)
    files = {'completion.json': digest(out/'completion.json')}
    for attempt in unaudited:
        for name in (UNAUDITED_ATTEMPT, 'receipt.json'):
            files[attempt.name+'/'+name] = digest(attempt/name)
    if archive is not None:
        files[archive.name] = digest(archive)
    save(out/'completion-manifest.json', dict(completion, files=files))
    lab.reset(run)
    finish_retirement(run, out)


def table(result):
    lines = ['| Desktop / host | '+' | '.join(LABELS.values())+' | Not run |',
             '| --- | '+' | '.join('---' for _ in LABELS)+' | --- |']
    for row in result['desktops']:
        values = []
        reasons = []
        for flow in LABELS:
            value = row['cells'].get(flow)
            if value is None:
                values.append('—')
                continue
            color = STATUS_MARK[value['status']]
            values.append(f'[{color}]({value["receiptUrl"]})' if value.get('receiptUrl') else color)
            if value['status'] == 'not_run' and value.get('assertion'):
                reasons.append(value['assertion'])
        reason = row.get('notRunReason') or '; '.join(dict.fromkeys(reasons))
        if row.get('hostBlockedNights', 0) >= HOST_BLOCKED_ALERT:
            reason = f'⚠️ {row["hostBlockedNights"]} nights running: '+reason
        reason = reason.replace('|', '/').replace('\n', ' ')[:500]
        lines.append('| '+row['desktop']+' / '+row['host']+' | '+' | '.join(values)+' | '+reason+' |')
    return '\n'.join(lines)+'\n'


def select_release(releases, completed=(), force=False):
    published = sorted((r for r in releases if not r['draft'] and TAG.fullmatch(r['tag_name'])),
                       key=lambda r:r['published_at'])
    latest = published[-1]
    return latest if force or latest['tag_name'] not in completed else None


if __name__ == '__main__':
    raise SystemExit('The guest and physical nightly runners have been retired.')
