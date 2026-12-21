"""Release tools keep working after put.gd-desktop moves from patrick-hudson to putgd (#2554).

After the transfer GITHUB_REPOSITORY is putgd/put.gd-desktop, while every release published
before it records patrick-hudson/put.gd-desktop: the previous nightly's source-delivery.json,
the Proton source catalog, the download site's manifest and old .zsync files. Without the
alias the first nightly after the transfer would stop at its source checks.
"""
import hashlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
import unittest.mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/releases'))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import audit_assets  # noqa: E402
import pkgrepo  # noqa: E402
import prune_nightlies as prune  # noqa: E402
import repository_names  # noqa: E402
import support_assets as sources  # noqa: E402
import test_prune_nightlies  # noqa: E402
import test_support_assets  # noqa: E402

CURRENT, LEGACY, OTHER = repository_names.CURRENT, repository_names.LEGACY, 'putgd-other/put.gd-desktop'


class Names(unittest.TestCase):
    def test_both_owners_name_this_repository_and_nothing_else_does(self):
        self.assertEqual((CURRENT, LEGACY), ('putgd/put.gd-desktop', 'patrick-hudson/put.gd-desktop'))
        for recorded in (CURRENT, LEGACY):
            for repository in (CURRENT, LEGACY):
                self.assertTrue(repository_names.same(recorded, repository))
        for recorded in (OTHER, 'putgd/put.gd-site', 'patrick-hudson/put.gd-site', '', None):
            self.assertFalse(repository_names.same(recorded, CURRENT))
        self.assertEqual(repository_names.names('owner/repo'), ('owner/repo',))
        self.assertFalse(repository_names.same(LEGACY, 'owner/repo'))


class FirstNightlyAfterTransfer(unittest.TestCase):
    """The previous nightly's linked sources were recorded before the move."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix='pg-move-test-')
        self.addCleanup(temp.cleanup)
        directory = Path(temp.name)
        self.release = {'tag': 'v26.1219.8940-nightly', 'version': '26.1219.8940-nightly', 'gitCommit': 'a' * 40}
        for suffix in ('-source.tar.gz', '-appimage-complete-source.tar.gz'):
            (directory / ('putgd-' + self.release['version'] + suffix)).write_bytes(b'synthetic source')
        (directory / ('putgd-gnome50-' + self.release['version'] + '.zip')).write_bytes(b'synthetic extension')
        self.delivery = sources.describe(directory, self.release, LEGACY)
        self.api = test_support_assets.API(self.release, self.delivery)
        self.api.repository = CURRENT

    def test_source_delivery_recorded_under_the_old_owner_still_validates(self):
        sources.validate(self.delivery, self.release, CURRENT)
        sources.verify_public(self.api, self.delivery, self.release)
        current = {**self.delivery, 'repository': CURRENT,
                   'url': f'https://github.com/{CURRENT}/releases/tag/{self.delivery["tag"]}'}
        sources.validate(current, self.release, CURRENT)
        sources.validate(current, self.release, LEGACY)

    def test_a_third_owner_or_a_mixed_identity_is_still_rejected(self):
        other = {**self.delivery, 'repository': OTHER,
                 'url': f'https://github.com/{OTHER}/releases/tag/{self.delivery["tag"]}'}
        mixed = {**self.delivery, 'url': f'https://github.com/{CURRENT}/releases/tag/{self.delivery["tag"]}'}
        for delivery in (other, mixed):
            with self.subTest(delivery=delivery['url']), self.assertRaisesRegex(ValueError, 'release identity'):
                sources.validate(delivery, self.release, CURRENT)

    def test_proton_catalog_links_under_the_old_owner_still_verify(self):
        asset = self.api.metadata['assets'][0]
        part = {'file': asset['name'], 'bytes': asset['size'], 'sha256': asset['digest'][7:]}
        for owner in (LEGACY, CURRENT):
            url = f'https://github.com/{owner}/releases/download/pinned/{asset["name"]}'
            sources.verify_proton(self.api, {'delivery': {'parts': [{**part, 'url': url}]}})
        url = f'https://github.com/{OTHER}/releases/download/pinned/{asset["name"]}'
        with self.assertRaisesRegex(ValueError, 'this repository'):
            sources.verify_proton(self.api, {'delivery': {'parts': [{**part, 'url': url}]}})


class RetentionAfterTransfer(unittest.TestCase):
    def setUp(self):
        self.releases = [test_prune_nightlies.release(f'v26.1031.{n}-nightly', n) for n in range(1, 8)]
        self.api = test_prune_nightlies.API(self.releases)
        self.api.repository = LEGACY  # manifests below are recorded under the old owner
        source = test_prune_nightlies.release(prune.source_tag(self.releases[0]['tag_name']), 10)
        self.releases.append(source)
        self.api.delivery(self.releases[-2], source)
        self.api.manifest(source, 'proton-source-catalog.json', {
            'schemaVersion': 1, 'delivery': {'parts': [{
                'url': f'https://github.com/{LEGACY}/releases/download/v26.1031.2-nightly/part1', 'file': 'part1'}]}})
        self.releases[1]['assets'].append({'name': 'part1'})
        self.api.repository = CURRENT  # the workflow's GITHUB_REPOSITORY after the transfer
        self.site = {'repo': LEGACY, 'nightly': None, 'stable': None}

    def test_old_manifests_and_site_still_protect_their_dependencies(self):
        for site in (LEGACY, CURRENT):
            plan = prune.plan(self.api, self.releases, {}, {**self.site, 'repo': site})
            self.assertEqual({item['tag'] for item in plan['delete']}, {'v26.1031.1-nightly'})
            self.assertIn('v26.1031.2-nightly', plan['keep'])

    def test_a_site_naming_a_third_owner_still_aborts(self):
        with self.assertRaisesRegex(ValueError, 'another repository'):
            prune.plan(self.api, self.releases, {}, {**self.site, 'repo': OTHER})


class AuditAfterTransfer(unittest.TestCase):
    def test_proton_parts_recorded_under_either_owner_download_from_this_repository(self):
        tag, name = 'proton-sources-0.25.0-crypto2.2.0-bun1.4.5', 'putgd-proton-corresponding-source.tar.gz.part1'
        with unittest.mock.patch.object(audit_assets, 'run') as run:
            for owner in (LEGACY, CURRENT):
                item = {'file': name, 'url': f'https://github.com/{owner}/releases/download/{tag}/{name}'}
                audit_assets.download_part(item, CURRENT, 'parts')
            self.assertEqual(run.call_args_list, [unittest.mock.call(
                'gh', 'release', 'download', tag, '--repo', CURRENT, '--pattern', name, '--dir', 'parts')] * 2)
            for url in (f'https://github.com/{OTHER}/releases/download/{tag}/{name}',
                        f'https://github.com/{CURRENT}-evil/releases/download/{tag}/{name}'):
                with self.subTest(url=url), self.assertRaisesRegex(ValueError, 'Proton source delivery URL'):
                    audit_assets.download_part({'file': name, 'url': url}, CURRENT, 'parts')
            self.assertEqual(run.call_count, 2)


class SignerAfterTransfer(unittest.TestCase):
    def test_downloads_accept_either_owner_and_refuse_others(self):
        payload = b'package'

        def opener(request, timeout):
            return io.BytesIO(payload)

        with tempfile.TemporaryDirectory(prefix='pg-move-signer-') as directory:
            github = pkgrepo.GitHub(CURRENT, opener=opener)
            for owner in (CURRENT, LEGACY):
                target = Path(directory) / owner.split('/')[0]
                github.download(f'https://github.com/{owner}/releases/download/v26.1219.8940-nightly/p.deb',
                                target, len(payload))
                self.assertEqual(hashlib.sha256(target.read_bytes()).digest(), hashlib.sha256(payload).digest())
            with self.assertRaisesRegex(pkgrepo.SignerError, 'outside the repository'):
                github.download(f'https://github.com/{OTHER}/releases/download/v26.1219.8940-nightly/p.deb',
                                Path(directory) / 'other', len(payload))
            self.assertEqual(pkgrepo.Config.__dataclass_fields__['repository'].default, CURRENT)


if __name__ == '__main__':
    unittest.main()
