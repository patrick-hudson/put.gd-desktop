import base64
import importlib.util
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import time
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


class CacheSizeTests(EvidenceBase):
    @staticmethod
    def payload(seed, size):
        return random.Random(seed).randbytes(size)

    @staticmethod
    def object_bytes(clone):
        objects = clone / '.git/objects'
        return sum(path.stat().st_size for path in objects.rglob('*') if path.is_file())

    @staticmethod
    def pack_bytes(clone):
        pack_dir = clone / '.git/objects/pack'
        return sum(path.stat().st_size for path in pack_dir.glob('*.pack')) if pack_dir.is_dir() else 0

    def test_cache_clone_stays_small_across_publishes_races_and_fetches(self):
        clone_b = self.root / 'cache/evidence-b'
        env_b = self.env(PUTGD_EVIDENCE_DIR=str(clone_b))

        old_blob = self.payload(1, 1024 * 1024)
        self.tool('publish', str(self.source('2026-01-01-old-large', {
            'README.md': '# Old large record\n',
            'capture.bin': old_blob,
        })), env=env_b)

        # Interleave publishes from two clones, including extending a record that clone A touched last.
        for index in range(3):
            name_a = f'2026-12-23-agent-a-{index}'
            self.tool('publish', str(self.source(name_a, {
                'README.md': f'# Agent A {index}\n',
                'clip.bin': self.payload(10 + index, 512 * 1024),
            })))
            if index == 0:
                self.tool('publish', str(self.source('2026-12-23-agent-a-0-ext', {
                    'extra.bin': self.payload(99, 1024 * 1024),
                })), '--name', name_a, env=env_b)
            self.tool('publish', str(self.source(f'2026-12-23-agent-b-{index}', {
                'README.md': f'# Agent B {index}\n',
                'other.bin': self.payload(20 + index, 512 * 1024),
            })), env=env_b)

        # Force a real non-fast-forward push race and rebase on clone A.
        race_flag = self.root / 'race-fired'
        race_dir = self.source('2026-12-23-race-peer', {
            'README.md': '# Peer winning the race\n',
            'peer.bin': self.payload(30, 512 * 1024),
        })
        race_wrapper = self.root / 'race-wrapper'
        race_wrapper.mkdir()
        (race_wrapper / 'git').write_text(
            '#!/bin/sh\n'
            'if [ "${1:-}" = "push" ] && [ ! -e "$RACE_FLAG" ]; then\n'
            '    touch "$RACE_FLAG"\n'
            '    PATH="$CLEAN_PATH" PUTGD_EVIDENCE_DIR="$PEER_CLONE" '
            '"$PYTHON_BIN" "$EVIDENCE_SCRIPT" publish "$PEER_SRC" >/dev/null 2>&1\n'
            'fi\n'
            'exec "$REAL_GIT" "$@"\n'
        )
        (race_wrapper / 'git').chmod(0o755)
        race_env = self.env(
            PATH=f'{race_wrapper}{os.pathsep}{os.environ["PATH"]}',
            CLEAN_PATH=os.environ['PATH'],
            RACE_FLAG=str(race_flag),
            PEER_CLONE=str(clone_b),
            PEER_SRC=str(race_dir),
            PYTHON_BIN=sys.executable,
            EVIDENCE_SCRIPT=str(self.script),
        )
        raced = self.tool('publish', str(self.source('2026-12-23-agent-a-raced', {
            'README.md': '# Agent A after rebase\n',
            'raced.bin': self.payload(31, 512 * 1024),
        })), env=race_env)
        self.assertIn('Remote main moved; rebasing', raced.stderr)
        self.assertTrue(race_flag.exists())

        # Extending an existing 1 MiB record (dry-run and real) and fetching it keep the cache tiny.
        self.tool('publish', str(self.source('2026-01-01-old-large-dry', {
            'note.txt': 'dry run note\n',
        })), '--name', '2026-01-01-old-large', '--dry-run')
        self.tool('publish', str(self.source('2026-01-01-old-large-ext', {
            'followup.bin': self.payload(32, 512 * 1024),
        })), '--name', '2026-01-01-old-large')
        fetched = self.root / 'fetched-old'
        self.tool('fetch', '2026-01-01-old-large', '--dest', str(fetched))
        self.assertEqual((fetched / 'capture.bin').read_bytes(), old_blob)

        self.assertLess(self.object_bytes(self.clone), 128 * 1024,
                        f'cache clone kept too many object bytes: {self.object_bytes(self.clone)}')
        self.assertFalse((self.clone / 'records').exists())
        self.assertFalse((self.clone / '.git/putgd-staging-objects').exists())
        real_git('fsck', '--connectivity-only', cwd=self.clone)
        published = real_git('ls-tree', '--name-only', 'main', 'records/', cwd=self.bare).splitlines()
        self.assertIn('records/2026-12-23-agent-a-raced', published)
        self.assertIn('records/2026-12-23-race-peer', published)

    def test_existing_clone_with_midx_and_non_promisor_pack_does_not_duplicate_packs(self):
        # Simulate a pre-fix cache clone where git 2.56 geometric maintenance packed local
        # objects into a non-promisor pack and wrote a multi-pack-index.
        clone_b = self.root / 'cache/evidence-b'
        env_b = self.env(PUTGD_EVIDENCE_DIR=str(clone_b))
        self.tool('link', SEEDED)
        real_git('checkout', '-q', '-f', '-B', 'main', 'origin/main', cwd=self.clone)
        record = self.clone / 'records/2026-12-21-legacy'
        record.mkdir(parents=True)
        (record / 'README.md').write_text('# Legacy local record\n')
        (record / 'legacy.bin').write_bytes(self.payload(40, 512 * 1024))
        real_git('sparse-checkout', 'set', '--no-cone', '/*', '!/*/', '/tools/', '/records/2026-12-21-legacy',
                 cwd=self.clone)
        real_git('add', '-A', '-f', '--', 'records/2026-12-21-legacy', cwd=self.clone)
        real_git('commit', '-q', '-m', 'legacy', cwd=self.clone)
        real_git('push', '-q', '--no-verify', 'origin', 'HEAD:refs/heads/main', cwd=self.clone)
        real_git('gc', '-q', cwd=self.clone)
        real_git('multi-pack-index', 'write', cwd=self.clone)
        pack_dir = self.clone / '.git/objects/pack'
        self.assertTrue((pack_dir / 'multi-pack-index').exists())
        # Age the simulated pre-fix pack past the 1-second st_mtime resolution
        # that Git's prepare_packed_git() uses to order packs: on a fast runner,
        # gc and round 1's fetch can otherwise land in the same second and break
        # the tie by readdir() order, causing round 2 to write a second copy
        # (tree+blob without the legacy commit) before stopping.
        old = time.time() - 60
        for pack in pack_dir.glob('*.pack'):
            if not pack.with_suffix('.promisor').exists():
                for ext in ('.pack', '.idx'):
                    path = pack.with_suffix(ext)
                    if path.exists():
                        os.utime(path, (old, old))

        # Measure from before round 0: Git 2.48+ may promote the pre-fix 512 KiB
        # non-promisor pack into a promisor pack once (~525 KiB) plus the small
        # new records (~5 KiB across 5 rounds); a second copy (~1,050 KiB) fails.
        initial_packs = self.pack_bytes(self.clone)
        for index in range(5):
            self.tool('publish', str(self.source(f'2026-12-23-small-a-{index}', {
                'README.md': f'# Small A {index}\n',
                'a.bin': self.payload(50 + index, 16 * 1024),
            })))
            self.tool('publish', str(self.source(f'2026-12-23-small-b-{index}', {
                'README.md': f'# Small B {index}\n',
                'b.bin': self.payload(60 + index, 16 * 1024),
            })), env=env_b)

        total_growth = self.pack_bytes(self.clone) - initial_packs
        self.assertLess(total_growth, 600 * 1024,
                        f'existing non-promisor pack was duplicated across fetches (+{total_growth} bytes)')
        self.assertFalse(list(pack_dir.glob('multi-pack-index*')))
        self.assertEqual(real_git('config', '--local', '--get', 'core.multiPackIndex', cwd=self.clone), 'false')
        self.assertEqual(real_git('config', '--local', '--get', 'maintenance.strategy', cwd=self.clone), 'gc')

    def test_failed_push_and_killed_run_preserve_unpushed_commit(self):
        hook = self.bare / 'hooks/pre-receive'
        hook.write_text('#!/bin/sh\necho refused >&2\nexit 1\n')
        hook.chmod(0o755)
        failed = self.tool('publish', str(self.source('2026-12-23-unpushed', {
            'README.md': '# Unpushed record\n',
            'data.bin': self.payload(70, 256 * 1024),
        })), expect=1)
        self.assertIn('The commit stays in', failed.stderr)
        self.assertFalse((self.clone / '.git/putgd-staging-objects').exists())
        real_git('fsck', '--connectivity-only', cwd=self.clone)
        unpushed = real_git('log', '--format=%s', 'origin/main..HEAD', cwd=self.clone)
        self.assertIn('2026-12-23-unpushed', unpushed)

        hook.unlink()
        recovered = self.tool('publish', str(self.source('2026-12-23-after-failure', {
            'README.md': '# Next record\n',
            'ok.txt': 'ok\n',
        })))
        self.assertIn('unpushed/', recovered.stderr)
        self.assertFalse((self.clone / '.git/putgd-staging-objects').exists())
        real_git('fsck', '--connectivity-only', cwd=self.clone)

        # Simulate a killed run that committed into the staging object store before exiting.
        staging = self.clone / '.git/putgd-staging-objects'
        (staging / 'pack').mkdir(parents=True)
        (staging / 'info').mkdir(parents=True)
        staged_env = clean_git_env()
        staged_env['GIT_OBJECT_DIRECTORY'] = str(staging)
        staged_env['GIT_ALTERNATE_OBJECT_DIRECTORIES'] = str(self.clone / '.git/objects')
        crashed = self.clone / 'records/2026-12-23-killed'
        crashed.mkdir(parents=True)
        (crashed / 'README.md').write_text('# Killed mid-publish\n')
        (crashed / 'crashed.bin').write_bytes(self.payload(71, 64 * 1024))
        for args in (('sparse-checkout', 'set', '--no-cone', '/*', '!/*/', '/tools/', '/records/2026-12-23-killed'),
                     ('add', '-A', '-f', '--', 'records/2026-12-23-killed'),
                     ('commit', '-q', '--no-verify', '-m', '2026-12-23-killed: Killed mid-publish')):
            res = subprocess.run([REAL_GIT, *args], cwd=self.clone, env=staged_env, capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)
        after_kill = self.tool('publish', str(self.source('2026-12-23-after-kill', {
            'README.md': '# After kill\n',
            'ok.txt': 'ok\n',
        })))
        self.assertIn('2026-12-23-killed', after_kill.stderr)
        self.assertFalse(staging.exists())
        real_git('fsck', '--connectivity-only', cwd=self.clone)


if __name__ == '__main__':
    unittest.main()
