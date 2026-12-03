"""Repository-scoped GitHub API access shared by release preparation and publication.

Reads ride out transient GitHub failures: a read that fails without a permanent
HTTP status (a 5xx, a dropped connection, an empty body gh cannot parse) is tried
again after a short wait. Writes run once, because a retried POST or DELETE can
act twice. No new attempt starts after DEADLINE_SECONDS, and each attempt keeps
its own subprocess timeout, so a long outage still ends inside the job's timeout.
"""
import json
import re
import subprocess
import sys
import time
from urllib.parse import quote

ATTEMPTS = 4
DELAY_SECONDS = (5, 15, 30)
DEADLINE_SECONDS = 180
RETRYABLE_4XX = {408, 425, 429}


def full_sha(value):
    if not isinstance(value, str) or not re.fullmatch(r'[0-9a-f]{40}', value):
        raise ValueError('Full lowercase source commit SHA required')
    return value


def _text(value):
    if isinstance(value, bytes):
        return value.decode('utf-8', 'replace')
    return value or ''


def _transient(error):
    """True unless gh reported an HTTP status that retrying cannot change."""
    if isinstance(error, subprocess.TimeoutExpired):
        return True
    statuses = re.findall(r'\bHTTP (\d{3})\b', _text(error.stderr))
    if not statuses:
        return True
    code = int(statuses[-1])
    return code in RETRYABLE_4XX or 500 <= code < 600


class GitHub:
    def __init__(self, repository, *, sleep=time.sleep, clock=time.monotonic):
        if not re.fullmatch(r'[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+', repository):
            raise ValueError('Exact repository owner/name required')
        self.repository = repository
        self._sleep = sleep
        self._clock = clock

    def _read(self, attempt_once, what):
        """Run one read, retrying transient failures; the last error escapes unchanged."""
        give_up = self._clock() + DEADLINE_SECONDS
        for attempt in range(1, ATTEMPTS + 1):
            try:
                return attempt_once()
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as failure:
                error = failure
                detail = _text(error.stderr).strip()
                if detail:
                    print(detail, file=sys.stderr, flush=True)
                if not _transient(error) or attempt == ATTEMPTS or self._clock() >= give_up:
                    raise
                reason = 'timed out' if isinstance(error, subprocess.TimeoutExpired) else f'exit {error.returncode}'
            except json.JSONDecodeError as failure:
                error = failure
                if attempt == ATTEMPTS or self._clock() >= give_up:
                    raise
                reason = 'unreadable JSON'
            delay = DELAY_SECONDS[attempt - 1]
            print(f'gh api {what} attempt {attempt}/{ATTEMPTS} failed ({reason}); retrying in {delay} s',
                  file=sys.stderr, flush=True)
            self._sleep(delay)
            if self._clock() >= give_up:
                raise error
        raise AssertionError('unreachable')

    def json(self, path, *, paginate=False, method=None, data=None):
        command = ['gh', 'api', 'repos/' + self.repository + '/' + path]
        if paginate:
            command += ['--paginate', '--slurp']
        if method:
            command += ['--method', method]
        if data is not None:
            command += ['--input', '-']
        if method or data is not None:
            return json.loads(subprocess.check_output(command, text=True, input=json.dumps(data) if data is not None
                              else None, timeout=60) or 'null')
        # Every read returns a JSON document; an empty body is a failed response, so it is retried.
        return self._read(lambda: json.loads(subprocess.check_output(command, text=True, stderr=subprocess.PIPE,
                                                                     timeout=60)), path)

    def asset_bytes(self, asset_id):
        if type(asset_id) is not int or asset_id <= 0:
            raise ValueError('Invalid release asset ID')
        command = ['gh', 'api', '-H', 'Accept: application/octet-stream',
                   'repos/' + self.repository + '/releases/assets/' + str(asset_id)]
        return self._read(lambda: subprocess.check_output(command, stderr=subprocess.PIPE, timeout=600),
                          'release asset ' + str(asset_id))


def remote_tag_commit(api, tag):
    value = api.json('git/ref/tags/' + quote(tag, safe=''))['object']
    for _ in range(8):
        if value.get('type') == 'commit':
            return full_sha(value['sha'])
        if value.get('type') != 'tag':
            break
        value = api.json('git/tags/' + full_sha(value['sha']))['object']
    raise ValueError('Remote tag does not resolve to a bounded commit')


def matching_tags(api, prefix):
    """Return every remote tag name starting with prefix; an empty list is a real answer."""
    pages = api.json('git/matching-refs/tags/' + quote(prefix, safe=''), paginate=True)
    refs = [ref for page in pages for ref in page]
    names = []
    for ref in refs:
        name = ref.get('ref', '')
        if not name.startswith('refs/tags/'):
            raise ValueError('Unexpected matching tag reference')
        names.append(name[len('refs/tags/'):])
    return names


def tag_exists(api, tag):
    return tag in matching_tags(api, tag)
