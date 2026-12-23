import base64
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from unittest.mock import patch
import unittest

TOOL = Path(__file__).resolve().parents[2] / 'tools/maintenance/evidence.py'
spec = importlib.util.spec_from_file_location('evidence', TOOL)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

REAL_GIT = shutil.which('git')
TOKEN = 'ghp_synthetic0token0for0evidence0tests'
SEEDED = '2026-01-01-seeded'

CHECK_STUB = r'''#!/usr/bin/env python3
"""Stub of the evidence repository's record validator."""
import pathlib
import re
import sys

assert sys.argv[1] == 'record'
directory = pathlib.Path(sys.argv[2])
name = sys.argv[sys.argv.index('--name') + 1] if '--name' in sys.argv else directory.name
problems = []
if not re.match(r'^\d{4}-\d{2}-\d{2}-[a-z0-9][a-z0-9.-]*$', name):
    problems.append('bad name ' + name)
readme = directory / 'README.md'
if not readme.is_file() or not any(line.startswith('# ') for line in readme.read_text().splitlines()):
    problems.append('README.md needs a "# " title')
for path in directory.rglob('*'):
    if path.is_symlink():
        problems.append('symlink ' + path.name)
    elif path.is_file() and path.stat().st_size > 50 * 1024 * 1024:
        problems.append('too big ' + path.name)
    elif 'credential' in path.name:
        problems.append('credential-like name ' + path.name)
for problem in problems:
    print(problem, file=sys.stderr)
sys.exit(1 if problems else 0)
'''

# Logs each git invocation and config environment variables.
GIT_WRAPPER = '''#!/bin/sh
printf '%s\\n' "$*" >> "$ARGV_LOG"
env | grep -c '^GIT_CONFIG_VALUE_' >> "$ARGV_LOG.env" || true
env | grep '^GIT_CONFIG_' | sed 's/^GIT_CONFIG_VALUE_[0-9]*=.*/VALUE/' >> "$ARGV_LOG.config" || true
exec "$REAL_GIT" "$@"
'''

GITLEAKS_STUB = '''#!/bin/sh
printf '%s\\n' "$*" >> "$GITLEAKS_LOG"
if grep -rq LEAKME "$2"; then
    echo 'Finding: REDACTED'
    exit 1
fi
'''


def real_git(*args, cwd=None, stdin=''):
    result = subprocess.run([REAL_GIT, *args], cwd=cwd, input=stdin, capture_output=True, text=True,
                            env=clean_git_env())
    if result.returncode:
        raise AssertionError(f'git {args}: {result.stderr}')
    return result.stdout.strip()


def clean_git_env():
    env = {key: value for key, value in os.environ.items() if not key.startswith('GIT_')}
    env.update(GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull,
               GIT_AUTHOR_NAME='Seed', GIT_AUTHOR_EMAIL='seed@example.invalid',
               GIT_COMMITTER_NAME='Seed', GIT_COMMITTER_EMAIL='seed@example.invalid')
    return env


class EvidenceBase(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='putgd-evidence-')
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name).resolve()
        self.bare = self.root / 'remote.git'
        self.seed_remote()
        self.clone = self.root / 'cache/evidence'
        self.outside = self.root / 'outside'
        self.outside.mkdir()
        self.home = self.root / 'home'
        self.home.mkdir()
        (self.home / '.gitconfig').write_text('[user]\n\tname = Evidence Test\n\temail = evidence@example.invalid\n')
        self.wrapper_dir = self.root / 'wrapper'
        self.wrapper_dir.mkdir()
        wrapper = self.wrapper_dir / 'git'
        wrapper.write_text(GIT_WRAPPER)
        wrapper.chmod(0o755)
        gitleaks = self.root / 'gitleaks-stub'
        gitleaks.write_text(GITLEAKS_STUB)
        gitleaks.chmod(0o755)
        self.argv_log = self.root / 'argv.log'
        self.gitleaks_log = self.root / 'gitleaks.log'
        # A copy of the tool outside any checkout, so runs carry no Source trailer unless a test asks.
        self.script = self.root / 'installed/tools/maintenance/evidence.py'
        links = self.root / 'installed/tools/lab/surface_map/link_keys.py'
        for path, original in ((self.script, TOOL), (links, TOOL.parents[1] / 'lab/surface_map/link_keys.py')):
            path.parent.mkdir(parents=True)
            shutil.copy(original, path)

    def seed_remote(self):
        real_git('init', '-q', '--bare', '-b', 'main', str(self.bare))
        real_git('config', 'uploadpack.allowFilter', 'true', cwd=self.bare)
        work = self.root / 'seed'
        (work / 'tools').mkdir(parents=True)
        (work / 'tools/check.py').write_text(CHECK_STUB)
        (work / '.gitleaks.toml').write_text('title = "stub"\n')
        (work / 'README.md').write_text('# put.gd evidence\n')
        record = work / 'records' / SEEDED
        (record / 'shots').mkdir(parents=True)
        (record / 'README.md').write_text('# Seeded record\n')
        (record / 'shots/first.png').write_bytes(b'\x89PNG seeded')
        (work / 'records/README.md').write_text('# Index\n')
        real_git('init', '-q', '-b', 'main', cwd=work)
        real_git('add', '-A', cwd=work)
        real_git('commit', '-q', '-m', 'Seed', cwd=work)
        real_git('remote', 'add', 'origin', str(self.bare), cwd=work)
        real_git('push', '-q', 'origin', 'main', cwd=work)

    def env(self, **extra):
        env = {key: value for key, value in os.environ.items()
               if not key.startswith('GIT_')
               and key not in {'GH_TOKEN', 'GITHUB_TOKEN', 'XDG_CACHE_HOME', 'XDG_CONFIG_HOME'}}
        env.update(HOME=str(self.home), GIT_CONFIG_NOSYSTEM='1',
                   PATH=f'{self.wrapper_dir}{os.pathsep}{os.environ["PATH"]}',
                   ARGV_LOG=str(self.argv_log), REAL_GIT=REAL_GIT, GITLEAKS_LOG=str(self.gitleaks_log),
                   GITLEAKS_BIN=str(self.root / 'gitleaks-stub'), PUTGD_EVIDENCE_DIR=str(self.clone),
                   PUTGD_EVIDENCE_REMOTE=f'file://{self.bare}')
        env.update(extra)
        return env

    def tool(self, *args, expect=0, cwd=None, env=None, script=None):
        result = subprocess.run([sys.executable, str(script or self.script), *args], cwd=cwd or self.outside,
                                env=env or self.env(), input='', capture_output=True, text=True)
        if expect is not None:
            self.assertEqual(result.returncode, expect, result.stdout + result.stderr)
        return result

    def source(self, name='2026-11-05-sample', files=None):
        path = self.root / 'src' / name
        path.mkdir(parents=True)
        for relative, content in (files or {'README.md': '# Sample record\n', 'log.txt': 'evidence\n'}).items():
            (path / relative).parent.mkdir(parents=True, exist_ok=True)
            data = content if isinstance(content, bytes) else content.encode()
            (path / relative).write_bytes(data)
        return path

    def main_head(self):
        return real_git('rev-parse', 'refs/heads/main', cwd=self.bare)


class RemoteTests(EvidenceBase):
    def test_clone_on_a_moved_address_follows_the_move(self):
        old = f'file://{self.root}/old-home/put.gd-evidence.git'
        text = self.script.read_text()
        line = "MOVED_REMOTES = {'https://github.com/patrick-hudson/put.gd-evidence.git': DEFAULT_REMOTE}"
        self.assertIn(line, text)
        self.script.write_text(text.replace(line, f'MOVED_REMOTES = {{{old!r}: {f"file://{self.bare}"!r}}}'))
        self.tool('link', SEEDED)
        real_git('remote', 'set-url', 'origin', old, cwd=self.clone)
        result = self.tool('link', SEEDED)
        self.assertIn('moved', result.stderr)
        self.assertEqual(real_git('config', '--local', '--get', 'remote.origin.url', cwd=self.clone),
                         f'file://{self.bare}')

    def test_clone_on_another_repository_is_refused(self):
        self.tool('link', SEEDED)
        real_git('remote', 'set-url', 'origin', 'https://github.com/patrick-hudson/put.gd-evidence.git',
                 cwd=self.clone)
        result = self.tool('link', SEEDED, expect=1)
        self.assertIn('Set PUTGD_EVIDENCE_DIR to another directory', result.stderr)


class MapResultTests(EvidenceBase):
    def test_private_text_stops_a_record_of_map_results(self):
        # The map shows these files to everyone, whichever command publishes them.
        row = {'key': 'scroll.sticky', 'placement': 'guest', 'result': 'couldnt-run', 'build': 'v26.1221.9025-nightly',
               'commit': '0a1b2c3', 'at': '2026-12-21T20:00:00Z', 'sentence': 'It works.'}
        for name, file, sentence, expect in (('good', 'mint', 'It works.', 0), ('text', 'mint', 'It works on k72.', 1),
                                             ('file', 'k72', 'It works.', 1), ('k72', 'mint', 'It works.', 1)):
            text = json.dumps({'schemaVersion': 2, 'campaign': 'test', 'checks': [{**row, 'sentence': sentence}]})
            source = self.source(f'2026-12-21-map-results-{name}', {'README.md': '# Results\n', file + '.json': text})
            result = self.tool('publish', str(source), expect=expect, script=TOOL)
            self.assertEqual('private text' in result.stderr, bool(expect), result.stderr)
        published = real_git('ls-tree', '--name-only', 'main', 'records/', cwd=self.bare)
        self.assertEqual([name for name in published.split() if '-map-results-' in name], ['records/2026-12-21-map-results-good'])


class SecretScanTests(EvidenceBase):
    def test_mistyped_gitleaks_bin_stops_the_publish(self):
        before = self.main_head()
        result = self.tool('publish', str(self.source()), expect=1,
                           env=self.env(GITLEAKS_BIN=str(self.root / 'no-such-gitleaks')))
        self.assertIn('GITLEAKS_BIN is set to', result.stderr)
        self.assertEqual(self.main_head(), before)

    def test_links_that_give_access_stop_the_commit_and_are_not_printed(self):
        before, value = self.main_head(), 'made' + 'up0' * 7       # put together here, so that no secret scan takes it for one
        files = {'README.md': '# T\n', 'fine.md': 'A signed link has X-Amz-Signature=<signature> and "deletehash": "[redacted]".\n',
                 'logs/s3.log': 'GET /a.png?X-Amz-Signature%3D' + value, 'page.html': '<a href="https://drive.proton.me/urls/' + value + '&#35;' + value + '">',
                 'reply.json': json.dumps({'data': json.dumps({'delete' + 'hash': value})}), 'cut.log': 'a\0b https://imgur.com/delete/' + value,
                 'wide.txt': ('see https://imgur.com/delete/' + value).encode('utf-16'), 'film.webm': b'\x1a\x45\0\xff' + ('https://imgur.com/delete/' + value).encode() + b'\0\xfe'}
        result = self.tool('publish', str(self.source(files=files)), expect=1)
        for said in ('logs/s3.log: the signature of an S3 link', 'page.html: a Proton link with its key', 'reply.json: an Imgur delete key', *(name + ': an Imgur delete link' for name in ('cut.log', 'wide.txt', 'film.webm'))):
            self.assertIn(said, result.stderr)
        self.assertNotIn(value, result.stderr + result.stdout)
        self.assertNotIn('fine.md', result.stderr)
        self.assertEqual(self.main_head(), before)
        self.tool('publish', str(self.source('2026-11-05-fine', {k: files[k] for k in ('README.md', 'fine.md')})))

    def test_findings_stop_the_commit_with_redacted_scan(self):
        before = self.main_head()
        result = self.tool('publish', str(self.source(files={'README.md': '# T\n', 'leak.txt': 'LEAKME\n'})), expect=1)
        self.assertIn('gitleaks found', result.stderr)
        self.assertIn('Finding: REDACTED', result.stderr)
        self.assertEqual(self.main_head(), before)
        arguments = self.gitleaks_log.read_text()
        self.assertIn('--redact', arguments)
        self.assertIn(f'--config {self.clone}/.gitleaks.toml', arguments)
        self.assertIn(f'dir {self.clone}/records/2026-11-05-sample', arguments)

    def test_scanner_failure_stops_too(self):
        broken = self.root / 'broken-gitleaks'
        broken.write_text('#!/bin/sh\necho unknown flag >&2\nexit 126\n')
        broken.chmod(0o755)
        before = self.main_head()
        result = self.tool('publish', str(self.source()), expect=1, env=self.env(GITLEAKS_BIN=str(broken)))
        self.assertIn('could not scan', result.stderr)
        self.assertEqual(self.main_head(), before)


class TokenTests(EvidenceBase):
    REMOTE = 'https://evidence.invalid/owner/evidence.git'

    def setUp(self):
        super().setUp()
        with (self.home / '.gitconfig').open('a') as stream:
            stream.write(f'[url "file://{self.bare}"]\n\tinsteadOf = {self.REMOTE}\n')
        self.credential = base64.b64encode(f'x-access-token:{TOKEN}'.encode()).decode()

    def token_env(self, **extra):
        return self.env(PUTGD_EVIDENCE_REMOTE=self.REMOTE, GH_TOKEN=TOKEN, **extra)

    def assert_clean(self, *texts):
        for text in texts:
            self.assertNotIn(TOKEN, text)
            self.assertNotIn(self.credential, text)

    def test_token_reaches_git_only_through_the_environment(self):
        env = self.token_env()
        source = self.source()
        published = self.tool('publish', str(source), env=env)
        linked = self.tool('link', SEEDED, env=env)
        fetched = self.tool('fetch', SEEDED, '--dest', str(self.root / 'copy'), env=env)
        (source / 'log.txt').write_text('changed\n')
        refused = self.tool('publish', str(source), env=env, expect=1)
        self.assert_clean(*[part for result in (published, linked, fetched, refused)
                            for part in (result.stdout, result.stderr)])
        arguments = self.argv_log.read_text()
        self.assertIn('push', arguments)
        self.assert_clean(arguments)
        config = (self.root / 'argv.log.config').read_text()
        self.assert_clean(config)
        self.assertIn('GIT_CONFIG_KEY_0=http.https://evidence.invalid/.extraHeader', config)
        self.assertIn('VALUE', config)

    def test_token_is_in_no_file_of_the_clone(self):
        self.tool('publish', str(self.source()), env=self.token_env())
        for path in list(self.clone.parent.rglob('*')):
            if path.is_file():
                data = path.read_bytes()
                self.assertNotIn(TOKEN.encode(), data, path)
                self.assertNotIn(self.credential.encode(), data, path)

    def test_error_output_cannot_carry_the_token(self):
        hook = self.bare / 'hooks/pre-receive'
        leak = f'remote: fatal https://x-access-token:{TOKEN}@evidence.invalid {self.credential}'
        hook.write_text(f"#!/bin/sh\necho '{leak}' >&2\nexit 1\n")
        hook.chmod(0o755)
        result = self.tool('publish', str(self.source()), env=self.token_env(), expect=1)
        self.assert_clean(result.stdout, result.stderr)
        self.assertIn('Push to', result.stderr)

    def test_scrub_masks_values_and_url_userinfo(self):
        with patch.object(module, 'secrets', [TOKEN]):
            self.assertEqual(module.scrub(f'token {TOKEN} here'), 'token *** here')
        self.assertEqual(module.scrub('see https://user:pass@example.invalid/x'), 'see https://***@example.invalid/x')

    def test_children_outside_git_never_receive_the_token(self):
        dumper = self.root / 'dump-gitleaks'
        dumper.write_text(f'#!/bin/sh\nenv > {self.root}/scanner.env\n')
        dumper.chmod(0o755)
        self.tool('publish', str(self.source()), env=self.token_env(GITLEAKS_BIN=str(dumper), GITHUB_TOKEN=TOKEN))
        self.assert_clean((self.root / 'scanner.env').read_text())

    def test_header_is_scoped_and_only_for_https(self):
        inherited = {'GH_TOKEN': TOKEN, 'GIT_CONFIG_COUNT': '2', 'GIT_CONFIG_GLOBAL': os.devnull,
                     'GIT_CONFIG_KEY_0': 'url.https://elsewhere.invalid/.insteadOf',
                     'GIT_CONFIG_VALUE_0': 'https://github.com/',
                     'GIT_CONFIG_KEY_1': 'http.proxy', 'GIT_CONFIG_VALUE_1': 'http://elsewhere.invalid'}
        with patch.dict(os.environ, inherited), patch.object(module, 'secrets', []):
            env = module.git_env('https://github.com/owner/repo.git')
            self.assertEqual(env['GIT_CONFIG_COUNT'], '1')
            self.assertEqual(env['GIT_CONFIG_KEY_0'], 'http.https://github.com/.extraHeader')
            self.assertEqual(env['GIT_CONFIG_GLOBAL'], os.devnull)
            self.assertEqual(env['GIT_CONFIG_VALUE_0'], 'Authorization: Basic ' + self.credential)
            self.assertNotIn('GIT_CONFIG_KEY_1', env)
            self.assertNotIn('GIT_CONFIG_VALUE_1', env)
            self.assertNotIn('GH_TOKEN', env)
            for remote in ('git@github.com:owner/repo.git', 'ssh://git@github.com/owner/repo.git',
                           'http://example.invalid/x.git'):
                self.assertNotIn('GIT_CONFIG_COUNT', module.git_env(remote))

    def test_remote_with_embedded_credentials_refused(self):
        env = self.env(PUTGD_EVIDENCE_REMOTE=f'https://x-access-token:{TOKEN}@github.com/o/r.git')
        result = self.tool('link', SEEDED, env=env, expect=1)
        self.assertIn('must not embed credentials', result.stderr)
        self.assert_clean(result.stdout, result.stderr)
        self.assertFalse(self.clone.exists())


if __name__ == '__main__':
    unittest.main()
