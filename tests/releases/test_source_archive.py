"""Curated source export contracts, using synthetic temporary Git repositories."""
import ast
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/releases'))
import quiet_git  # noqa: F401  (disables git background maintenance, #99)
import source_archive
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import verify_dependencies


class SourceArchive(unittest.TestCase):
    def test_changed_vendored_qr_source_is_rejected(self):
        # Otherwise an edited vendored dependency silently retains a trusted pin.
        with tempfile.TemporaryDirectory(prefix="pgqrpin-") as directory:
            root = Path(directory)
            source = root / "qrcodegen.cpp"
            source.write_bytes(b"original source")
            lock = root / "dependency-lock.json"
            lock.write_text(json.dumps({"qrCodeGenerator": {"files": [{
                "path": source.name, "sha256": hashlib.sha256(source.read_bytes()).hexdigest()}]}}))
            verify_dependencies.verify_vendored(root, lock)
            source.write_bytes(b"changed source")
            with self.assertRaisesRegex(ValueError, "Vendored QR generator differs"):
                verify_dependencies.verify_vendored(root, lock)


    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='pgsource-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name) / 'repo'
        self.root.mkdir()
        files = {
            'CMakeLists.txt': 'project(putgd VERSION 0.1.1 LANGUAGES C CXX)\n',
            'CMakePresets.json': '{}\n', 'LICENSE': 'synthetic license\n',
            'THIRD_PARTY_NOTICES.md': 'synthetic notices\n', '.gitignore': '/build/\n',
            'src/main.cpp': '// committed synthetic source\n',
            'cmake/BuildVersion.cmake': '# synthetic build input\n',
            'cmake/dependency-lock.json': '{}\n',
            'packaging/linux/CMakeLists.txt': '# synthetic package input\n',
            'integrations/gnome/extension.js': '// synthetic extension\n',
            'integrations/gnome/metadata.json': '{}\n',
            'docs/release/build.md': '# synthetic build guide\n',
            'tools/verify_dependencies.py': '# synthetic verifier\n',
            'tools/releases/provision-sdk.sh': '#!/bin/sh\nexit 0\n',
            'tools/proton/runtime.ts': '// committed Proton helper\n',
            'tools/proton/runtime.test.ts': '// required provisioning checks\n',
            'tools/proton/runtime-lock.json': '{}\n',
            'tools/proton/package-lock.json': '{}\n',
            'tools/proton/provision_runtime.py': '# pinned provisioner\n',
            'tools/proton/notices/SOURCES.json': '{}\n',
            'tools/proton/notices/REBUILD.md': '# rebuild instructions\n',
            'docs/user/proton-drive.md': '# Proton setup\n',
            'tools/proton/credentials.txt': 'synthetic excluded credential input\n',
            'tools/proton/work/session.json': '{}\n',
            'work/tracked.txt': 'synthetic excluded work\n',
            'docs/evidence/receipt.json': '{}\n', 'docs/plans/plan.md': 'excluded plan\n',
            'tests/fixtures/payload.txt': 'excluded synthetic payload\n',
            '.agents/context.md': 'excluded context\n', '.github/workflows/ci.yml': '{}\n',
            'AGENTS.md': 'excluded agent instructions\n',
            'credentials.txt': 'synthetic credential fixture only\n',
            'src/credentials.txt': 'synthetic credential fixture only\n',
            'src/.env': 'SYNTHETIC_ONLY=fixture\n',
            'src/context/private.md': 'excluded context\n',
            'src/.context/session.md': 'synthetic excluded agent context\n',
            'src/.claude/commands.md': 'synthetic excluded agent commands\n',
            'src/CLAUDE.md': 'synthetic excluded agent notes\n',
            'src/MEMORY.md': 'synthetic excluded agent memory\n',
        }
        for name, content in files.items():
            p = self.root / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content)
        (self.root / 'tools/releases/provision-sdk.sh').chmod(0o755)
        self.git('init', '-q')
        self.commit()
        self.identity = self.current_identity()
        self.output = Path(self.temp.name) / 'putgd-0.1.1-source.tar.gz'

    def git(self, *args, input=None):
        return subprocess.check_output(['git', '-C', str(self.root), *args], input=input).decode().strip()

    def commit(self):
        self.git('add', '.')
        self.git('-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid', 'commit', '-qm', 'synthetic fixture')

    def current_identity(self):
        commit = self.git('rev-parse', 'HEAD')
        count = int(self.git('rev-list', '--count', commit))
        return {'version': '0.1.1', 'baseVersion': '0.1.1', 'packageVersion': '0.1.1',
                'gitCommit': commit, 'gitTree': self.git('rev-parse', 'HEAD^{tree}'),
                'commitCount': count, 'dirty': False, 'sourceProvenance': 'git'}

    def archive(self):
        return source_archive.create_archive(self.root, self.output, self.identity)

    def contents(self):
        with tarfile.open(self.output, 'r:gz') as archive:
            prefix = archive.getnames()[0].split('/')[0] + '/'
            return {m.name[len(prefix):]: archive.extractfile(m).read()
                    for m in archive if m.isfile()}

    def test_exports_core_inputs_and_generated_provenance_only(self):
        (self.root / 'work/untracked.txt').write_text('excluded untracked work\n')
        (self.root / 'src/untracked.cpp').write_text('// excluded untracked source\n')
        receipt = self.archive()
        contents = self.contents()
        for name in ['CMakeLists.txt', 'CMakePresets.json', 'LICENSE', 'THIRD_PARTY_NOTICES.md',
                     'src/main.cpp', 'cmake/dependency-lock.json', 'packaging/linux/CMakeLists.txt',
                     'integrations/gnome/extension.js', 'docs/release/build.md', 'tools/verify_dependencies.py',
                     'tools/releases/provision-sdk.sh', 'tools/proton/runtime.ts',
                     'tools/proton/runtime.test.ts', 'tools/proton/runtime-lock.json',
                     'tools/proton/package-lock.json', 'tools/proton/provision_runtime.py',
                     'tools/proton/notices/SOURCES.json', 'tools/proton/notices/REBUILD.md',
                     'docs/user/proton-drive.md', 'README_SOURCE.md', 'source-info.json']:
            self.assertIn(name, contents)
        for name in ['credentials.txt', 'src/credentials.txt', 'src/.env', 'src/context/private.md', 'src/.context/session.md',
                     'src/.claude/commands.md', 'src/CLAUDE.md', 'src/MEMORY.md',
                     'work/tracked.txt', 'work/untracked.txt', 'src/untracked.cpp', 'AGENTS.md',
                     '.agents/context.md', '.github/workflows/ci.yml', 'docs/evidence/receipt.json',
                     'docs/plans/plan.md', 'tests/fixtures/payload.txt',
                     'tools/proton/credentials.txt', 'tools/proton/work/session.json']:
            self.assertNotIn(name, contents)
        info = json.loads(contents['source-info.json'])
        self.assertEqual(info['identity'], self.identity)
        self.assertEqual(info['localBuild']['sourceProvenance'], 'supplied')
        self.assertFalse(info['localBuild']['releaseTagBuild'])
        self.assertIn(b'-DBUILD_TESTING=OFF', contents['README_SOURCE.md'])
        for flag in [b'PUTGD_SOURCE_COMMIT', b'PUTGD_SOURCE_TREE', b'PUTGD_SOURCE_COMMIT_COUNT',
                     b'-DPUTGD_LAB_FIXTURE=OFF', b'-DPUTGD_PHYSICAL_BENCHMARKS=OFF']:
            self.assertIn(flag, contents['README_SOURCE.md'])
        for text in [b'python3 tools/proton/provision_runtime.py', b'-DPUTGD_BUNDLE_PROTON=ON',
                     b'Linux x86-64', b'notices/REBUILD.md', b'Git/npm']:
            self.assertIn(text, contents['README_SOURCE.md'])
        self.assertEqual(receipt['identity'], self.identity)
        self.assertEqual(receipt['artifact']['sha256'], hashlib.sha256(self.output.read_bytes()).hexdigest())
        for member in receipt['members']:
            self.assertEqual(member['sha256'], hashlib.sha256(contents[member['path']]).hexdigest())

    def test_exported_appimage_builder_imports_its_helpers(self):
        for name in source_archive.EXACT_PATHS:
            if name.startswith('tools/releases/') and name.endswith('.py'):
                (self.root / name).write_bytes((Path(__file__).resolve().parents[2] / name).read_bytes())
        self.commit()
        self.identity = self.current_identity()
        exported = Path(self.temp.name) / self.archive()['archiveRoot']
        with tarfile.open(self.output) as archive:
            archive.extractall(self.temp.name, filter='data')
        subprocess.run([sys.executable, '-E', '-s', 'tools/releases/portable_appimage.py', '--help'],
                       cwd=exported, check=True, stdout=subprocess.DEVNULL)

    def test_uses_requested_committed_bytes_despite_dirty_or_new_head(self):
        (self.root / 'src/main.cpp').write_text('// a later committed source\n')
        self.commit()
        (self.root / 'src/main.cpp').write_text('// dirty source must not be exported\n')
        self.archive()
        self.assertEqual(self.contents()['src/main.cpp'], b'// committed synthetic source\n')


    def test_rejects_included_symlink_before_writing_archive(self):
        (self.root / 'src/link.cpp').symlink_to('main.cpp')
        self.commit()
        self.identity = self.current_identity()
        with self.assertRaisesRegex(ValueError, 'unsupported'):
            self.archive()
        self.assertFalse(self.output.exists())

    def test_rejects_included_submodule(self):
        commit = self.identity['gitCommit']
        self.git('update-index', '--add', '--cacheinfo', '160000,' + commit + ',src/nested-module')
        self.git('-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid', 'commit', '-qm', 'synthetic gitlink')
        self.identity = self.current_identity()
        with self.assertRaisesRegex(ValueError, 'unsupported'):
            self.archive()
        self.assertFalse(self.output.exists())

    def test_rejects_unsafe_included_path(self):
        (self.root / 'src/bad\\name.cpp').write_text('// unsafe archive path\n')
        self.commit()
        self.identity = self.current_identity()
        with self.assertRaisesRegex(ValueError, 'unsafe'):
            self.archive()
        self.assertFalse(self.output.exists())

    def test_rejects_identity_mismatch_and_existing_output(self):
        self.identity['gitTree'] = '0' * 40
        with self.assertRaisesRegex(ValueError, 'tree'):
            self.archive()
        self.assertFalse(self.output.exists())
        self.identity = self.current_identity()
        self.archive()
        with self.assertRaisesRegex(ValueError, 'exists'):
            self.archive()


if __name__ == '__main__':
    unittest.main()
