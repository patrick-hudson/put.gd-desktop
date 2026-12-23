"""The map suite's tests can't reach GitHub or a builder, whichever test runner starts them (offline.py)."""
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
GIT = shutil.which('git')
IMPORT = 'from tests.desktop.offline import setUpModule, tearDownModule'
# Harmless should they ever get through. The code under test swallows every error, as real code may.
FORGOTTEN = {
    'gh --version': "subprocess.run(['gh', '--version'], check=True)",
    'ssh -V': "subprocess.run(['sh', '-c', 'ssh -V'], check=True)",
    GIT + ' fetch https://example.invalid/by-full-path': "subprocess.run([%r, 'fetch', 'https://example.invalid/by-full-path'], check=True)" % GIT,
    'git fetch https://example.invalid/own-path':
        "subprocess.run(['git', 'fetch', 'https://example.invalid/own-path'], env={'PATH': %r}, check=True)" % os.path.dirname(GIT),
    'git push https://example.invalid/x HEAD': "subprocess.run(['git', 'push', 'https://example.invalid/x', 'HEAD'], cwd=REPOSITORY, check=True)",
    'git ls-remote git@example.invalid:x': "subprocess.run(['git', 'ls-remote', 'git@example.invalid:x'], check=True)",
    'a connection to example.invalid': "urllib.request.urlopen('https://example.invalid/', timeout=5)",
    'a connection to 192.0.2.1': "socket.create_connection(('192.0.2.1', 443), timeout=1)",
}
FILE = '''
import os, socket, subprocess, sys, tempfile, unittest, urllib.request
sys.path.insert(0, %r)
%s
REPOSITORY = %r

class Tests(unittest.TestCase):
    def test_local_work_goes_on(self):
        self.assertEqual(subprocess.run(['sh', '-c', 'echo yes'], capture_output=True, check=True).stdout, b'yes\\n')
        with tempfile.TemporaryDirectory() as folder:
            subprocess.run(['git', 'clone', '-q', 'file://' + REPOSITORY, folder + '/clone'], check=True)
            subprocess.run(['git', '-C', folder + '/clone', 'push', '-q', 'origin', 'HEAD:refs/heads/other'], check=True)
        with socket.create_server(('127.0.0.1', 0)) as server:
            socket.create_connection(server.getsockname()).close()

%s
if __name__ == '__main__':
    unittest.main()
'''
TEST = '''
    def test_forgotten_%d(self):
        try:
            %s
        except Exception:
            pass
'''


class Offline(unittest.TestCase):
    def run_file(self, calls):
        """Run a test file with these calls the way each runner would; yields (runner, exit code, output)."""
        with tempfile.TemporaryDirectory() as folder:
            repository = folder + '/repository'
            for command in (['init', '-q', repository], ['-C', repository, '-c', 'user.name=x', '-c', 'user.email=x@example.invalid',
                                                         'commit', '-q', '--allow-empty', '-m', 'x']):
                subprocess.run(['git', *command], check=True, env=dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull))
            Path(folder, 'test_forgotten.py').write_text(
                FILE % (str(ROOT), IMPORT, repository, ''.join(TEST % pair for pair in enumerate(calls))))
            runners = [['test_forgotten.py'], ['-m', 'unittest', 'test_forgotten']]
            if importlib.util.find_spec('pytest'):
                runners.append(['-m', 'pytest', '-q', '-p', 'no:cacheprovider', 'test_forgotten.py'])
            for runner in runners:
                done = subprocess.run([sys.executable, *runner], cwd=folder, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                yield ' '.join(runner), done.returncode, done.stdout

    def test_a_forgotten_mock_fails_the_file_under_every_runner(self):
        for runner, code, shown in self.run_file(FORGOTTEN.values()):
            with self.subTest(runner):
                self.assertEqual(code, 1, shown)
                asked = shown.split('a test tried to reach another machine:')[-1]
                for call in FORGOTTEN:
                    self.assertRegex(asked, r'(?m)^(E +)?%s$' % re.escape(call))

    def test_local_programs_repositories_and_sockets_work(self):
        for runner, code, shown in self.run_file(()):
            with self.subTest(runner):
                self.assertEqual(code, 0, shown)

    def test_every_file_about_the_suite_and_its_results_uses_it(self):
        for path in (ROOT / 'tests/desktop').glob('test_*.py'):
            text = path.read_text(encoding='utf-8')
            if path != Path(__file__).resolve() and re.search(r'lab\.map_suite|\bevidence_results\b|surface_map import .*\bredraw\b', text):
                self.assertRegex(text, '(?m)^' + re.escape(IMPORT), path.name)


if __name__ == '__main__':
    unittest.main()
