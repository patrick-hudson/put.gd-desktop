"""Synthetic raw evidence tests. No production bucket, lab or GUI needed."""
import io
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import struct
import sys
import zlib
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.lab import nightly_media as m, nightly_raw as raw

try:
    from PIL import Image
except ImportError:
    Image = None


class Objects:
    def __init__(self):
        self.objects = {}

    def put(self, key, stream, checksum):
        data = stream.read()
        m.check(m.digest(data) == checksum and key.startswith('v1/raw/'))
        self.objects[key] = data
        return '1'

    def get(self, key, version):
        m.check(version == '1')
        return version, io.BytesIO(self.objects[key])


class Media(unittest.TestCase):
    def setUp(self):
        self.addCleanup(os.umask, os.umask(0o077))
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        (self.root/'work/tmp').mkdir(parents=True)
        home = patch.dict(os.environ, HOME=str(self.root))
        home.start()
        self.addCleanup(home.stop)
        self.store = Objects()
        self.ref = dict(scene='smpte75-clock', controls='fixture-only', metadataReviewed=True,
                        noFreeText=True, controlAudit=True)

    def proof(self, data, **kwargs):
        return dict(scene='smpte75-clock', controls='independent-review-required', source='guest-region',
                    schema=1, sha256=m.digest(data), **kwargs)

    def roundtrip(self, data):
        pin = raw.save(self.store, 'objects', data)
        restored = raw.pinned(self.store, 'objects', pin)
        path = self.root/'restored'
        entry = dict(sha256=m.digest(data), fingerprint=[1,2,3,len(data),1234,0o600])
        with patch.object(m.os, 'link', side_effect=InterruptedError), self.assertRaises(InterruptedError):
            m.restore(path, entry, restored)
        self.assertFalse(path.exists())
        m.restore(path, entry, restored)
        self.assertEqual(path.read_bytes(), data)
        path.write_bytes(b'conflict')
        with self.assertRaises(ValueError):
            m.restore(path, entry, restored)
        self.assertEqual(path.read_bytes(), b'conflict')

    def test_controller_log(self):
        data = b'{"desktop": "Ubuntu GNOME", "green": 5, "total": 7}\n'
        m.log(data)
        for bad in (data+b'canary-password', data.replace(b'GNOME', b'canary'), data[:-1]):
            with self.assertRaises(ValueError):
                m.log(bad)
        self.roundtrip(data)

    @unittest.skipUnless(Image, 'needs Pillow')
    def test_quadrants_and_metadata(self):
        data = m.fixture()
        m.image(data)
        with self.assertRaises(ValueError):
            m.image(data+b'canary')
        self.roundtrip(data)

    @unittest.skipUnless(Image, 'needs Pillow')
    def test_nonblank_screenshot(self):
        fixture = Image.new('RGB', (600,280))
        for i in range(8):
            fixture.paste(tuple(191 if i & bit else 0 for bit in (1,2,4)), (i*75,0,i*75+75,280))
        buf = io.BytesIO()
        fixture.save(buf, format='PNG')
        data = buf.getvalue()
        ref = dict(self.ref, pixels=m.digest(fixture.tobytes()))
        refs = {m.digest(data):ref}
        proof = self.proof(data, pixelOracle=True)
        m.screenshot(data, proof, refs)
        secret = b'PASSWORD-CANARY'
        hidden = struct.pack('>I',len(secret))+b'prVt'+secret+struct.pack('>I',zlib.crc32(b'prVt'+secret))
        for bad in (data+secret, data[:33]+hidden+data[33:], data[:-1]+b'X'):
            with self.assertRaises(ValueError):
                m.screenshot(bad, self.proof(bad, pixelOracle=True), {m.digest(bad):ref})
        with self.assertRaises(ValueError):
            m.screenshot(data, dict(proof, pixelOracle=False), refs)
        from PIL import ImageDraw
        ImageDraw.Draw(fixture).text((1,1), 'canary password', fill='white')
        buf = io.BytesIO()
        fixture.save(buf, format='PNG')
        changed = buf.getvalue()
        with self.assertRaises(ValueError):
            m.screenshot(changed, self.proof(changed, pixelOracle=True), {m.digest(changed):ref})
        self.roundtrip(data)

    @unittest.skipUnless(shutil.which('ffmpeg') and shutil.which('ffprobe'), 'needs ffmpeg and ffprobe')
    def test_every_frame_and_audio(self):
        path = self.root/'silent.mp4'
        encoders = subprocess.check_output(['ffmpeg','-hide_banner','-encoders'], stderr=subprocess.DEVNULL)
        codec = next((name for name in ('libx264', 'libopenh264') if name.encode()+b' ' in encoders), None)
        if not codec:
            self.skipTest('needs a software H.264 encoder')
        cmd = ['ffmpeg','-v','error','-f','lavfi','-i','testsrc2=size=640x320:rate=5:duration=2',
               '-threads','1','-c:v',codec]
        subprocess.run([*cmd, path], check=True, capture_output=True)
        data = path.read_bytes()
        decoded = subprocess.check_output(['ffmpeg','-v','error','-i',path,'-threads','1',
                                           '-pix_fmt','rgb24','-f','rawvideo','pipe:1'])
        n = 640*320*3
        frames = [m.digest(decoded[i:i+n]) for i in range(0,len(decoded),n)]
        self.assertEqual(len(frames), 10)
        refs = {m.digest(data):dict(self.ref, frames=frames.copy())}
        proof = self.proof(data, motionVerified=True)
        m.movie(data, proof, refs)
        refs[m.digest(data)]['frames'][4] = m.digest(b'canary')
        with self.assertRaises(ValueError):
            m.movie(data, proof, refs)
        audio = self.root/'audio.mp4'
        subprocess.run(['ffmpeg','-v','error','-i',path,'-f','lavfi','-i','sine=d=2',
                        '-c:v','copy','-c:a','aac',audio], check=True, capture_output=True)
        with self.assertRaises(ValueError):
            mixed = audio.read_bytes()
            m.movie(mixed, self.proof(mixed,motionVerified=True), {m.digest(mixed):dict(self.ref,frames=frames)})
        self.roundtrip(data)

    def test_ffmpeg_version_once_or_the_same_twice(self):
        # ffprobe's and ffmpeg's answers are made up here, so that this needs neither, nor ffmpeg 9 (#3648).
        pictures = [bytes([value])*(640*320*3) for value in (1, 2)]
        data = b'synthetic container'
        refs = {m.digest(data):dict(self.ref, frames=[m.digest(p) for p in pictures])}

        def movie(encoder):
            info = dict(chapters=[], format=dict(tags=dict(major_brand='isom', minor_version='512',
                            compatible_brands='isomiso2avc1mp41', encoder=encoder)),
                        streams=[dict(codec_type='video', codec_name='h264', width=640, height=320, nb_frames='2',
                                      disposition=dict(attached_pic=0),
                                      tags=dict(language='und', handler_name='VideoHandler'))])
            with patch.object(m.subprocess, 'check_output', return_value=json.dumps(info).encode()), \
                    patch.object(m.subprocess, 'Popen') as popen:
                process = popen.return_value.__enter__.return_value
                process.stdout, process.wait.return_value = io.BytesIO(b''.join(pictures)), 0
                m.movie(data, self.proof(data, motionVerified=True), refs)

        one = 'Lavf63.1.103'
        for good in (one, one+';'+one):
            with self.subTest(good):
                movie(good)
        for bad in (one+';Lavf63.1.104', one+';Lavf63.1.1', one+';Lavf63.1.1030', ';'.join([one]*3), one+';', ';'+one,
                    one+one, one+'; '+one, one+';canary password', 'canary password', ''):
            with self.subTest(bad), self.assertRaises(ValueError):
                movie(bad)

    def test_plan_isolates_held_rows_and_refuses_public_modes(self):
        first, second = (self.root/'ne/12345678'/x for x in ('one','two'))
        first.mkdir(parents=True)
        second.mkdir()
        (first/'retain').touch()
        good = dict(counts={}, accepted=[], overlap=[0,0])
        requests = [dict(path=str(first)), dict(path=str(second))]
        with patch.object(m, 'scan', side_effect=[ValueError, good]):
            reports = m.worker(dict(controller=True, action='plan', rows=requests, references={}))
        self.assertTrue(reports[0]['held'])
        self.assertEqual(reports[1], good)
        (first/'results.json').write_text('{"desktops":[]}')
        log = first/'d69.log'
        log.write_bytes(b'{"desktop": "Ubuntu GNOME", "green": 1, "total": 2}\n')
        log.chmod(0o644)
        counts, items = raw.inventory({}, [first], {})
        self.assertEqual(items, [])
        self.assertEqual(counts['controller']['.log-quarantine-files'], 1)

    def test_remote_guard_applies_to_all_actions(self):
        for action in ('plan','fetch','restore'):
            with patch.object(m.subprocess, 'run', side_effect=InterruptedError), self.assertRaises(InterruptedError):
                m.worker(dict(action=action, rows=[]))

    def test_pinned_controller_restore(self):
        run = self.root/'v26.1111.1234-nightly-12345678'
        run.mkdir()
        path = run/'d69.log'
        data = b'{"desktop": "Ubuntu GNOME", "green": 1, "total": 2}\n'
        path.write_bytes(data)
        item = dict(run=run.name, host='controller', entry=dict(name=path.name, fingerprint=m.identity(path),
                                                               sha256=m.digest(data)))
        args = (self.store, self.root, self.root, {}, item, {})
        key = raw.transfer(*args)
        path.unlink()
        raw.transfer(*args, restore=True)
        self.assertEqual(path.read_bytes(), data)
        self.assertEqual(json.loads((self.root/(key+'.json')).read_bytes())['item'], item)

    def test_retention_runs_beside_a_timing_lease(self):
        # Archive work never takes the quiet lease, so another session's timing run on d69 must not stop it,
        # and it must leave that lease alone (#2748).
        archive = raw.archive
        self.addCleanup(signal.signal, signal.SIGTERM, signal.getsignal(signal.SIGTERM))  # main() installs its own
        config, state = self.root/'config', self.root/'state'
        (config/'archive').mkdir(mode=0o700, parents=True)
        state.mkdir(mode=0o700)
        (state/'controller.lock').touch(mode=0o600)
        for path, value in ((config/'config.json', dict(state=str(state))),
                            (config/'archive/policy.json', dict(recovery=str(self.root/'legacy'), holds=[], history={})),
                            (config/'archive/references.json', {})):
            path.write_bytes(archive.encode(value))
            path.chmod(0o600)
        locks = self.root/'putgd-lab/locks'
        locks.mkdir(parents=True)
        from tools.lab import desktop_lock
        desktop_lock.Desktop(locks, 'd69', resource='quiet').acquire('timer', 'timing-1', 'paired timing', 30)
        before = {path.name: path.read_bytes() for path in locks.iterdir()}
        with patch.object(archive, 'CONFIG', config), patch.object(archive, 'Store', return_value=self.store):
            for module, action in ((raw, 'plan'), (raw, 'archive'), (archive, 'expire')):
                with patch.object(sys, 'argv', ['retention', action]), patch('sys.stdout', new_callable=io.StringIO):
                    self.assertFalse(module.main())
        self.assertEqual({path.name: path.read_bytes() for path in locks.iterdir()}, before)
