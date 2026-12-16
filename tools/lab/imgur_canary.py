#!/usr/bin/env python3
"""Daily Imgur canary. Runs on d69 from putgd-imgur-canary.timer, never on the workstation.

  python3 tools/lab/imgur_canary.py                    # the timer: newest published nightly, one upload
  python3 tools/lab/imgur_canary.py --force-failure page-changed   # proves the alarm; uploads nothing
  python3 tools/lab/imgur_canary.py --no-report        # runs, leaves GitHub alone

Imgur can change its upload page on any day, and Tier 1 runs only when a new nightly is
published. Once a day this takes the newest published nightly's Debian 13 package, unpacks only
its putgd-imgur-worker, and asks it for Test upload and link (``testUpload``) on an anonymous
destination through d69's own Firefox: one small random PNG, fetched back by its link (HTTP 200,
a PNG of the same size), deleted with its album, and the link checked gone.

A failure is sorted into one reason (CATEGORIES) and reported on one tracking issue: a comment
on it, or the issue opened (or reopened) when none is open. The next passing run comments and
closes it. An Imgur check (CAPTCHA) is never answered: the browser the worker gets is a wrapper
that starts Firefox headless only, and refuses the visible window the worker opens for a person.

Private configuration is the Tier 1 controller's: ~/.config/putgd-nightly/config.json
(``repository``) and github-token, both owned mode-0600 files. State and logs stay under
~/putgd-lab/imgur-canary. Nothing prints or keeps an uploaded link or a delete key.
"""
import argparse
import datetime as dt
import fcntl
import hashlib
import http.server
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tarfile
import threading
import time
import urllib.error
import urllib.request
import uuid

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab import nightly_desktops as nd  # noqa: E402

STATE = Path.home()/'putgd-lab/imgur-canary'
CONFIG = Path.home()/'.config/putgd-nightly/config.json'
ASSET = 'debian13-x86_64.deb'
WORKER = './usr/bin/putgd-imgur-worker'
ISSUE_TITLE = 'Daily Imgur canary: anonymous upload through imgur.com fails'
HEADER = '> [!NOTE]\n> 🤖 **Imgur canary on d69 responding on behalf of Patrick Hudson**\n\n'
# The worker's own limit is the destination's request timeout (180 s) per step; a test upload
# loads the page, uploads, fetches the link and deletes, so give it a generous whole.
WORKER_SECONDS = 900
KEEP_RELEASES = 2

# Every failure has exactly one of these reasons, so the issue says which kind of trouble it is.
CATEGORIES = {
    'page_changed': 'Imgur\'s upload page or its answers changed (a selector or a call put.gd relies on is missing)',
    'challenge': 'Imgur asked for a person check (CAPTCHA); the canary never answers one',
    'rate_limited': 'Imgur is limiting uploads from this network',
    'network': 'the network failed: imgur.com could not be reached',
    'refused': 'Imgur refused the upload or the deletion',
    'left_behind': 'the test image or its album may still be on Imgur',
    'browser': 'the browser did not start or stopped answering',
    'canary': 'the canary itself failed before Imgur was tried',
    'other': 'the worker failed in another way',
}
# A person check or a rate limit on one day is grey: Imgur's choice that day, reported nowhere. On a
# second day in a row it is reported like any failure: if Imgur challenges every lab upload, the
# destination is effectively broken for us.
GREY = ('challenge', 'rate_limited')
CODES = {
    'imgur_layout_changed': 'page_changed', 'imgur_protocol': 'page_changed',
    'imgur_challenge': 'challenge', 'imgur_sign_in_required': 'challenge',
    'imgur_rate_limited': 'rate_limited',
    'imgur_unreachable': 'network', 'imgur_unavailable_region': 'network',
    'imgur_upload_refused': 'refused', 'imgur_delete_refused': 'refused',
    'imgur_outcome_unknown': 'left_behind', 'imgur_album_left': 'left_behind',
    'imgur_browser_failed': 'browser', 'imgur_browser_closed': 'browser', 'imgur_browser_timeout': 'browser',
    'imgur_browser_missing': 'browser', 'imgur_browser_profile_busy': 'browser',
    'imgur_browser_profile_denied': 'browser', 'imgur_worker_start': 'canary',
}
LINK = re.compile(r'https?://\S+|(?<![\w./-])(?:[a-z0-9-]+\.)*imgur\.com/\S+', re.I)
# The wrapper the worker starts as its browser. Headless: the real Firefox. Visible: the worker is
# handing an Imgur check (or a sign-in) to a person; record that and start nothing.
WRAPPER = '''#!/bin/sh
# put.gd Imgur canary: the real Firefox, headless only. A visible window is a person check.
for argument in "$@"; do
  if [ "$argument" = --headless ]; then exec {browser} "$@"; fi
done
: > {marker}
exit 3
'''


class CanaryError(RuntimeError):
    """A fixed, link-free message; the canary category comes with it."""

    def __init__(self, category, message):
        super().__init__(message)
        self.category = category


def scrub(text):
    """Worker messages may quote a link (a test that couldn't delete names it): never keep one."""
    return LINK.sub('[link]', str(text or ''))[:400]


def utc_now():
    return dt.datetime.now(dt.timezone.utc)


def private_dir(path):
    path.mkdir(parents=True, exist_ok=True, mode=0o700)
    info = path.lstat()
    if not path.is_dir() or path.is_symlink() or info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise CanaryError('canary', 'canary state folder must be an owned mode-0700 directory')
    return path


def release_worker(github, state, *, tag=None):
    """The newest published nightly (or TAG): its identity and the path of its unpacked worker."""
    if tag:
        release = github.api(f'repos/{github.repo}/releases/tags/{tag}')
    else:
        release = nd.select_release(github.api(f'repos/{github.repo}/releases?per_page=100'), force=True)
    tag = release['tag_name']
    nd.validate_release(release, tag)
    releases = private_dir(state/'releases')
    folder = releases/tag
    worker = folder/'putgd-imgur-worker'
    identity_path = folder/'identity.json'
    if not (worker.is_file() and identity_path.is_file()):
        staging = releases/('.staging-'+uuid.uuid4().hex[:8])
        # release_assets verifies the package and release-builds.json against SHA256SUMS.
        identity = nd.release_assets(github, tag, staging, [{'asset': ASSET}])
        package = staging/f'putgd-{tag[1:]}-{ASSET}'
        unpacked = staging/'putgd-imgur-worker'
        # Only the worker leaves the package: dpkg-deb's filesystem archive, one member.
        with subprocess.Popen(['dpkg-deb', '--fsys-tarfile', str(package)], stdout=subprocess.PIPE) as tar_stream:
            with tarfile.open(fileobj=tar_stream.stdout, mode='r|') as archive:
                for member in archive:
                    if member.name == WORKER and member.isfile():
                        with archive.extractfile(member) as source, open(unpacked, 'xb') as target:
                            shutil.copyfileobj(source, target)
                        break
            # Read the archive to its end, so dpkg-deb finishes instead of writing to a closed pipe.
            shutil.copyfileobj(tar_stream.stdout, open(os.devnull, 'wb'))
            tar_stream.stdout.close()
        if not unpacked.is_file():
            raise CanaryError('canary', 'the Debian 13 package has no putgd-imgur-worker')
        unpacked.chmod(0o700)
        nd.save(staging/'identity.json', dict(tag=tag, gitCommit=identity['gitCommit'],
                                              packageSha256=nd.digest(package)))
        for name in ('SHA256SUMS', 'release-builds.json', package.name):
            (staging/name).unlink()
        if folder.exists():
            for name in ('putgd-imgur-worker', 'identity.json'):
                (folder/name).unlink(missing_ok=True)
            folder.rmdir()
        staging.rename(folder)
        # Older releases: their two files, then the empty folder (never a recursive delete).
        for old in sorted((p for p in releases.iterdir() if p.is_dir() and nd.TAG.fullmatch(p.name)),
                          key=lambda p: p.stat().st_mtime)[:-KEEP_RELEASES]:
            for name in ('putgd-imgur-worker', 'identity.json'):
                (old/name).unlink(missing_ok=True)
            old.rmdir()
    identity = json.loads(identity_path.read_text())
    version = json.loads(subprocess.run([str(worker), '--version-json'], capture_output=True, timeout=30,
                                        check=True).stdout)
    if version.get('gitCommit') != identity['gitCommit'] or version.get('dirty') is not False:
        raise CanaryError('canary', 'the unpacked worker is not the release\'s clean build')
    return identity, worker


def real_firefox(choice=None):
    """d69's own Firefox from its distribution: an absolute, real, non-Snap, non-Flatpak program."""
    for candidate in ([choice] if choice else ['/usr/bin/firefox-esr', '/usr/bin/firefox']):
        resolved = Path(candidate).resolve()
        if (resolved.is_file() and os.access(resolved, os.X_OK) and not str(resolved).startswith(('/snap/', '/var/lib/flatpak'))
                and resolved.name.startswith('firefox')):
            return resolved
    raise CanaryError('canary', 'no distribution Firefox on this builder')


def wrapper(run, browser):
    """A program named firefox (so the worker drives it as Firefox) that refuses a visible window."""
    folder = private_dir(run/'bin')
    marker = run/'visible-window-requested'
    path = folder/'firefox'
    quote = lambda value: "'"+str(value).replace("'", "'\\''")+"'"  # noqa: E731
    path.write_text(WRAPPER.format(browser=quote(browser), marker=quote(marker)))
    path.chmod(0o700)
    return path, marker


class ChangedPage(http.server.BaseHTTPRequestHandler):
    """--force-failure page-changed: a loopback stand-in for an Imgur upload page with no file input."""

    def do_GET(self):  # noqa: N802
        body = b'<!doctype html><title>Upload - Imgur</title><p>put.gd canary: this page has no file input.</p>'
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def reachable(host='imgur.com', timeout=15):
    """Whether this builder reaches HOST over HTTPS at all (any HTTP answer counts)."""
    request = urllib.request.Request('https://'+host+'/', method='HEAD', headers={'User-Agent': 'putgd-imgur-canary'})
    try:
        with urllib.request.urlopen(request, timeout=timeout):
            return True
    except urllib.error.HTTPError:
        return True
    except (urllib.error.URLError, OSError, socket.timeout):
        return False


def run_worker(worker, request, log, *, seconds=WORKER_SECONDS):
    """One request; the final line. stdin stays open (closing it cancels) and checkpoints are acknowledged."""
    env = {k: v for k, v in os.environ.items() if k not in ('DISPLAY', 'WAYLAND_DISPLAY', 'XAUTHORITY')}
    process = subprocess.Popen([str(worker), '--stdio'], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               stderr=log, env=env, text=True, bufsize=1)
    timer = threading.Timer(seconds, process.kill)
    timer.start()
    final, events = None, []
    try:
        process.stdin.write(json.dumps(request)+'\n')
        process.stdin.flush()
        for line in process.stdout:
            try:
                value = json.loads(line)
            except ValueError:
                continue
            if value.get('event') == 'checkpoint':
                process.stdin.write(json.dumps({'ack': True})+'\n')
                process.stdin.flush()
                events.append('checkpoint')
            elif value.get('event') == 'progress':
                events.append('progress:'+str(value.get('phase', '')))
            elif 'ok' in value:
                final = value
                break
    finally:
        timed_out = not timer.is_alive() and final is None
        timer.cancel()
        try:
            process.stdin.close()
        except OSError:
            pass
        try:
            process.wait(timeout=30)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    if final is None:
        raise CanaryError('browser' if timed_out else 'other',
                          'the worker stopped answering' if timed_out else 'the worker ended without an answer')
    return final, events


def verdict(final, visible_requested, network_ok):
    """(passed, category, reason, checks) from the worker's answer; never a link or a key."""
    result = final.get('result') or {}
    checks = {k: result.get(k) for k in ('uploaded', 'linkStatus', 'linkIsImage', 'imageDeleted', 'albumDeleted',
                                         'linkAfterDelete', 'format', 'clientIdSeen')}
    browser = result.get('browser') or {}
    checks['browser'] = {k: browser.get(k) for k in ('kind', 'snap', 'flatpak')}
    error = final.get('error') or {}
    code = str(error.get('code') or '')
    details = {k: v for k, v in (error.get('details') or {}).items() if k in ('httpStatus', 'requestStage', 'step')}
    checks['errorCode'] = code or None
    checks['errorDetails'] = details or None
    checks['uncertain'] = bool(final.get('uncertain'))
    # A visible window wanted is a person check, whatever the worker then made of the refused launch.
    if visible_requested:
        return False, 'challenge', CATEGORIES['challenge']+' (the worker opened its window for a person)', checks
    if final.get('ok') and not code:
        passed = (result.get('uploaded') is True and result.get('linkStatus') == 200 and result.get('linkIsImage') is True
                  and result.get('imageDeleted') is True and result.get('albumDeleted') is True
                  and result.get('linkAfterDelete') == 'missing')
        if passed:
            return True, None, 'upload, link check and delete passed', checks
        return False, 'other', 'the worker reported success without every check passing', checks
    category = CODES.get(code, 'other')
    if category in ('browser', 'other') and not network_ok:
        category = 'network'
    if result.get('uploaded') and category != 'left_behind' and result.get('linkAfterDelete') != 'missing':
        category = 'left_behind'
    reason = CATEGORIES[category]+' ('+(code or 'no code')+(', '+json.dumps(details, sort_keys=True) if details else '')
    reason += ': '+scrub(error.get('message'))+')' if error.get('message') else ')'
    return False, category, reason, checks


def report(github, record, *, forced):
    """Comment on (or open) the tracking issue for a failure; comment on and close it after a pass."""
    issues = [i for i in github.issues() if i['title'] == ISSUE_TITLE]
    existing = max(issues, key=lambda i: i['number']) if issues else None
    when = record['finishedAt']
    lines = [f'**Release:** `{record.get("release") or "not identified"}` (`{(record.get("gitCommit") or "none")[:12]}`)',
             f'**Run:** {when} UTC ({record["finishedAtCentral"]} US Central)',
             f'**Browser:** d69 Debian 13 Firefox (native), anonymous']
    if record['passed']:
        if not existing or existing['state'] != 'open':
            return None
        body = HEADER+'The daily Imgur canary passed again: upload, link check and delete all worked.\n\n'+'\n'.join(lines)
        comment = github.api(f'repos/{github.repo}/issues/{existing["number"]}/comments', 'POST', dict(body=body))
        github.api(f'repos/{github.repo}/issues/{existing["number"]}', 'PATCH', dict(state='closed'))
        return comment['html_url']
    lines.insert(0, f'**Reason:** `{record["category"]}`: {record["reason"]}')
    if forced:
        lines.append('**Forced:** yes, `--force-failure '+forced+'` (a check of this alarm; nothing was uploaded)')
    lines.append('\n```json\n'+json.dumps(record['checks'], indent=2, sort_keys=True)+'\n```')
    if record['category'] == 'left_behind':
        lines.append('\nThe test image or its album may still be on Imgur. Its link and delete keys are not kept, '
                     'so it cannot be deleted from here; it holds 32x32 random pixels and nothing else.')
    if record['category'] == 'challenge':
        lines.append('\nThe canary never answers an Imgur check. It tries again tomorrow.')
    text = '\n'.join(lines)
    if existing is None or existing['state'] != 'open':
        body = (HEADER+'The daily Imgur canary on d69 failed. It uploads one small test image anonymously through '
                'imgur.com\'s own upload page with the newest published nightly\'s `putgd-imgur-worker`, fetches it '
                'back by its link and deletes it (`tools/lab/imgur_canary.py`, docs/testing/imgur-canary.md).\n\n'
                'Expected: upload, link check and delete pass every day. When this happens without a put.gd change, '
                'Imgur changed something. The next passing run comments here and closes this issue.\n\n'+text)
        issue = github.issue(ISSUE_TITLE, body, existing)
        return issue['html_url']
    comment = github.api(f'repos/{github.repo}/issues/{existing["number"]}/comments', 'POST',
                         dict(body=HEADER+'The daily Imgur canary failed again.\n\n'+text))
    return comment['html_url']


def grey_day(record, previous):
    """Whether RECORD is a first day of a person check or rate limit, so nothing is reported.

    PREVIOUS is the last unforced run before it. Two grey runs on different UTC dates in a row are
    reported, with no pass between them; a forced run never counts.
    """
    if record.get('passed') or record.get('category') not in GREY or record.get('forced'):
        return False
    return not (previous and previous.get('category') in GREY and not previous.get('passed')
                and str(previous.get('finishedAt', ''))[:10] != str(record.get('finishedAt', ''))[:10])


def central(moment):
    try:
        from zoneinfo import ZoneInfo
        return moment.astimezone(ZoneInfo('America/Chicago')).strftime('%Y-%m-%d %H:%M %Z')
    except Exception:
        return 'unknown'


def canary(args):
    state = private_dir(args.state)
    with (state/'canary.lock').open('a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            print(json.dumps(dict(skipped='another canary run holds the lock')))
            return 0
        config = json.loads(nd.private_file(args.config).read_text())
        github = nd.GitHub(config['repository'], args.config.parent/'github-token')
        started = utc_now()
        budget = state/'uploads.json'
        try:
            uploads = json.loads(budget.read_text()) if budget.exists() else []
        except ValueError:
            uploads = []
        if not args.force_failure and started.strftime('%Y-%m-%d') in uploads and not args.allow_second_upload:
            # A timer that catches up after a manual run must not upload twice, and is no failure.
            print(json.dumps(dict(skipped='today\'s one upload already ran (UTC); --allow-second-upload runs another')))
            return 0
        run = private_dir(state/'runs'/(started.strftime('%Y%m%dT%H%M%SZ')+'-'+uuid.uuid4().hex[:6]))
        record = dict(schemaVersion=1, kind='imgur-canary', startedAt=started.strftime('%Y-%m-%dT%H:%M:%SZ'),
                      release=None, gitCommit='', forced=args.force_failure, uploaded=False)
        visible_marker = None
        try:
            identity, worker = release_worker(github, state, tag=args.tag)
            record.update(release=identity['tag'], gitCommit=identity['gitCommit'])
            today = started.strftime('%Y-%m-%d')
            network_ok = reachable()
            program, visible_marker = wrapper(run, real_firefox(args.firefox))
            settings = dict(account='anonymous', browser='firefox', browserPath=str(program), requestTimeoutMs=180000)
            server = None
            if args.force_failure == 'page-changed':
                server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), ChangedPage)
                threading.Thread(target=server.serve_forever, daemon=True).start()
                settings['uploadUrl'] = f'http://127.0.0.1:{server.server_address[1]}/upload'
            request = dict(schemaVersion=1, method='testUpload', secrets={},
                           destination=dict(providerId='imgur', profileId='imgur-canary', profileRevision='1',
                                            settings=settings, credentials={}))
            if not args.force_failure:
                # Counted before the request goes: a worker killed mid-upload still used today's upload.
                uploads = [d for d in uploads if d >= (started-dt.timedelta(days=14)).strftime('%Y-%m-%d')]+[today]
                budget.write_text(json.dumps(uploads))
                budget.chmod(0o600)
                record['uploaded'] = True
            try:
                with (run/'worker.log').open('xb') as log:
                    final, events = run_worker(worker, request, log)
            finally:
                if server:
                    server.shutdown()
            passed, category, reason, checks = verdict(final, visible_marker.exists(), network_ok)
            checks['events'] = sorted(set(events))
            record.update(passed=passed, category=category, reason=reason, checks=checks)
        except CanaryError as error:
            requested = bool(visible_marker and visible_marker.exists())
            category = 'challenge' if requested else error.category
            record.update(passed=False, category=category,
                          reason=CATEGORIES[category]+' ('+scrub(error)+')', checks={})
        except Exception as error:
            record.update(passed=False, category='canary',
                          reason=CATEGORIES['canary']+' ('+type(error).__name__+')', checks={})
        finished = utc_now()
        record.update(finishedAt=finished.strftime('%Y-%m-%dT%H:%M:%SZ'), finishedAtCentral=central(finished))
        try:
            previous = json.loads((state/'last-unforced-run.json').read_text())
        except (OSError, ValueError):
            previous = None
        if grey_day(record, previous):
            record['grey'] = 'first day of '+record['category']+'; reported if the next day\'s run meets it too'
        elif record.get('category') in GREY:
            record['reason'] += ' (a second day running)'
        if record.get('grey'):
            pass
        elif not args.no_report:
            # A run that never got a worker (no release, a bad package) is reported too: the canary is down.
            try:
                record['reportUrl'] = report(github, record, forced=args.force_failure)
            except Exception as error:
                record['reportError'] = type(error).__name__
        nd.save(run/'result.json', record)
        nd.save(state/'last-run.json', record)
        if not args.force_failure:
            nd.save(state/'last-unforced-run.json', record)
        print(json.dumps({k: record.get(k) for k in ('release', 'passed', 'category', 'reason', 'grey', 'reportUrl',
                                                       'reportError', 'finishedAt', 'finishedAtCentral')},
                         ensure_ascii=False))
        return 0 if (record['passed'] or record.get('grey')) and not record.get('reportError') else 1


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--tag', help='a published nightly tag instead of the newest')
    parser.add_argument('--force-failure', choices=('page-changed',),
                        help='serve a loopback upload page with no file input: the alarm fires, nothing is uploaded')
    parser.add_argument('--no-report', action='store_true', help='leave GitHub alone')
    parser.add_argument('--allow-second-upload', action='store_true', help='a second real upload on the same UTC day')
    parser.add_argument('--firefox', help='the distribution Firefox to drive (default /usr/bin/firefox-esr, then firefox)')
    parser.add_argument('--state', type=Path, default=STATE)
    parser.add_argument('--config', type=Path, default=CONFIG)
    args = parser.parse_args(argv)
    return canary(args)


if __name__ == '__main__':
    raise SystemExit(main())
