"""Local-only raw evidence admission. Also sent as source to pinned workers."""
import base64
import collections
import hashlib
import io
import json
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
import sys
import tarfile
import tempfile
import zlib


def check(condition):
    if not condition:
        raise ValueError('quarantined')


def digest(data):
    return hashlib.sha256(data).hexdigest()


def identity(path):
    st = path.lstat()
    check(path.resolve(strict=True) == path and stat.S_ISREG(st.st_mode) and
          st.st_uid == os.getuid() and st.st_nlink == 1 and not st.st_mode & 0o7022)
    return [st.st_dev, st.st_ino, st.st_ctime_ns, st.st_size, st.st_mtime_ns, stat.S_IMODE(st.st_mode)]


def load(path, limit=8 << 20):
    before = identity(path)
    check(before[3] <= limit)
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW), 'rb') as stream:
        data = stream.read(limit+1)
    check(len(data) == before[3] and before == identity(path))
    return data


def read(path):
    return json.loads(load(path))


def fixture():
    # Reproduce the Qt encoding of the independent lab.FIXTURE_RGB quadrants.
    # This also excludes appended data, hidden metadata and other deflate streams.
    def chunk(kind, data):
        return struct.pack('>I', len(data))+kind+data+struct.pack('>I', zlib.crc32(kind+data))
    same = b'\x02'+bytes(1920)
    rows = (bytes((1, 220, 30, 40))+bytes(957)+bytes((56, 150, 30))+bytes(957)+same*159+
            bytes((4, 71, 40, 180))+bytes(957)+bytes((215, 10, 56))+bytes(957)+same*159)
    return (b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR', struct.pack('>IIBBBBB', 640, 320, 8, 2, 0, 0, 0))+
            chunk(b'pHYs', struct.pack('>IIB', 3780, 3780, 1))+chunk(b'IDAT', zlib.compress(rows))+chunk(b'IEND', b''))


def image(data):
    from PIL import Image
    check(data == fixture())
    with Image.open(io.BytesIO(data)) as im:
        check(im.mode == 'RGB' and im.size == (640, 320))
        colors = [bytes(rgb)*320 for rgb in ((220,30,40), (20,180,70), (35,70,220), (235,190,20))]
        check(im.tobytes() == (colors[0]+colors[1])*160+(colors[2]+colors[3])*160)


def png_framing(data):
    check(data.startswith(b'\x89PNG\r\n\x1a\n'))
    offset = 8
    chunks = []
    payload = bytearray()
    while offset < len(data):
        check(offset+12 <= len(data))
        size, kind = struct.unpack_from('>I4s', data, offset)
        end = offset+8+size
        check(end+4 <= len(data) and kind in (b'IHDR', b'pHYs', b'IDAT', b'IEND'))
        check(zlib.crc32(data[offset+4:end]) == struct.unpack_from('>I', data, end)[0])
        body = data[offset+8:end]
        if kind == b'IHDR':
            check(body == struct.pack('>IIBBBBB', 600, 280, 8, 2, 0, 0, 0))
        elif kind == b'pHYs':
            check(body == struct.pack('>IIB', 3780, 3780, 1))
        elif kind == b'IDAT':
            payload.extend(body)
        else:
            check(not size and end+4 == len(data))
        chunks.append(kind)
        offset = end+4
    check(re.fullmatch(b'IHDR(?:pHYs)?(?:IDAT)+IEND', b''.join(chunks)))
    decoder = zlib.decompressobj()
    size = 280*(600*3+1)
    check(len(decoder.decompress(payload, size+1)) == size and decoder.eof and not decoder.unused_data)


def approved(ref):
    check(ref['scene'] == 'smpte75-clock' and ref['controls'] == 'fixture-only' and ref['controlAudit'] is True
          and ref['metadataReviewed'] is True and ref['noFreeText'] is True)


def screenshot(data, proof, references):
    from PIL import Image
    key = digest(data)
    check(proof == dict(schema=1, sha256=key, scene='smpte75-clock', controls='independent-review-required',
                        source='guest-region', pixelOracle=True))
    ref = references[key]
    approved(ref)
    png_framing(data)
    with Image.open(io.BytesIO(data)) as im:
        check(im.format == 'PNG' and im.mode == 'RGB' and im.size == (600, 280)
              and im.n_frames == 1 and set(im.info) <= {'dpi'})
        check(digest(im.tobytes()) == ref['pixels'] and im.getbbox() and not im.getcolors(5))


def movie(data, proof, references):
    # The private reference catalog is independent of worker evidence. It pins the
    # entire approved container AND every RGB frame of the synthetic source.
    key = digest(data)
    check(proof == dict(schema=1, sha256=key, scene='smpte75-clock', controls='independent-review-required',
                        source='guest-region', motionVerified=True))
    ref = references[key]
    approved(ref)
    frames = ref['frames']
    check(2 <= len(frames) <= 1800 and len(set(frames)) > 1)
    with tempfile.TemporaryFile(dir=Path.home()/'work/tmp') as source:
        source.write(data)
        source.flush()
        path = '/proc/self/fd/'+str(source.fileno())
        opts = dict(pass_fds=(source.fileno(),), stdin=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        probe = subprocess.check_output(['ffprobe','-v','error','-protocol_whitelist','file',
            '-show_format','-show_streams','-show_chapters','-of','json',path], timeout=20, **opts)
        info = json.loads(probe)
        stream, = info['streams']
        check(stream['codec_type'] == 'video' and stream['codec_name'] == 'h264' and
              stream['width'] == 640 and stream['height'] == 320 and not info['chapters']
              and int(stream['nb_frames']) == len(frames) and not stream['disposition']['attached_pic'])
        tags = info['format']['tags'].copy()
        # ffmpeg 9 writes its version twice, "Lavf63.1.103;Lavf63.1.103" (#3648).
        check(re.fullmatch(r'(Lavf[0-9.]+)(?:;\1)?', tags.pop('encoder')))
        check(tags == dict(major_brand='isom', minor_version='512', compatible_brands='isomiso2avc1mp41'))
        stream_tags = stream['tags'].copy()
        if 'encoder' in stream_tags:
            check(re.fullmatch('Lavc[0-9.]+ (?:libx264|libopenh264)', stream_tags.pop('encoder')))
        if 'vendor_id' in stream_tags:
            check(stream_tags.pop('vendor_id') == '[0][0][0][0]')
        check(stream_tags == dict(language='und', handler_name='VideoHandler'))
        cmd = ['ffmpeg','-nostdin','-v','error','-xerror','-protocol_whitelist','file','-i',path,
               '-threads','1','-fps_mode','passthrough','-pix_fmt','rgb24','-f','rawvideo','pipe:1']
        with subprocess.Popen(cmd, stdout=subprocess.PIPE, **opts) as process:
            try:
                for wanted in frames:
                    pixels = process.stdout.read(640*320*3)
                    check(len(pixels) == 640*320*3 and digest(pixels) == wanted)
                check(not process.stdout.read(1) and process.wait(timeout=10) == 0)
            finally:
                if process.poll() is None:
                    process.kill()


def log(data):
    lines = data.splitlines(keepends=True)
    check(1 <= len(lines) <= 2)
    for line in lines:
        value = json.loads(line)
        check(value['desktop'] in ('Cinnamon (Mint)', 'Ubuntu GNOME', 'Kubuntu KDE', 'Aurora',
                                   'Fedora GNOME', 'Hyprland (Omarchy)', 'Budgie (Fedora 45)'))
        check(type(value['green']) is int and type(value['total']) is int
              and 0 <= value['green'] <= value['total'] <= 100)
        expected = dict(desktop=value['desktop'], green=value['green'], total=value['total'])
        check(line == (json.dumps(expected)+'\n').encode())


def overlap(path):
    """Count matching loose frames in a receipt-pinned, always quarantined bundle."""
    row = path.parent
    files = read(row/'completion-manifest.json')['files']
    compressed = load(path, 128 << 20)
    check(files[path.name] == digest(compressed))
    decoder = zlib.decompressobj(31)
    raw = decoder.decompress(compressed, 128 << 20)
    check(decoder.eof and not decoder.unused_data)
    count = size = 0
    with tarfile.open(fileobj=io.BytesIO(raw), mode='r:') as stream:
        for member in stream:
            check(member.isfile() or member.isdir())
            check(not member.name.startswith('/') and '..' not in Path(member.name).parts)
            check(not member.sparse and member.size <= 32 << 20)
            if member.isfile() and '/frames/' in member.name and member.name.endswith('.png'):
                data = stream.extractfile(member).read()
                check(load(row/member.name, 32 << 20) == data)
                count += 1
                size += member.size
    return count, size


def eligible(row, path, data, request, refs):
    match = re.fullmatch(r'(copy_image|history_delete|link_browser|upload_clipboard|region_upload|recording_upload)-(\d+)-functional',
                         path.parent.name)
    check(match and path.parent.parent == row)
    flow, number = match.groups()
    sha = digest(data)
    kind = 'mp4' if flow == 'recording_upload' else 'png'
    check(path.name == sha+'.'+kind)
    sidecar = read(path.with_suffix('.'+kind+'.json'))
    check(sidecar['kind'] == kind and sidecar['bytes'] == len(data) and sidecar['sha256'] == sha)
    attempt = row/(flow+'-'+number)
    receipt = load(attempt/'receipt.json')
    check(digest(receipt) == request['receipts'][attempt.name])
    evidence = json.loads(receipt)
    check(evidence['environment']['placement'] == 'guest' and evidence['secret_scan']['passed'] is True
          and any(sha in interaction.get('note', '') for interaction in evidence['interactions']))
    terminal = read(attempt/'terminal.json')
    check(terminal['secret_scan'] is True and terminal['files']['receipt.json'] == digest(receipt))
    if flow in ('region_upload', 'recording_upload'):
        scene = load(path.with_suffix('.scene.json'))
        check(any('Scene proof sha256='+digest(scene) in interaction.get('note', '')
                  for interaction in evidence['interactions']))
    if flow == 'region_upload':
        screenshot(data, json.loads(scene), refs)
    elif kind == 'png':
        image(data)
    else:
        movie(data, json.loads(scene), refs)


def scan(row, request, refs):
    check(row.resolve(strict=True) == row and row.is_dir() and not os.path.lexists(row/'retain')
          and not os.path.lexists(row.parent/'retain'))
    result = read(row/'result.json')
    check(result['runId'] == request['id'] and result['release'] == request['release']
          and result['build'] == request['build'] and result['evidence'] == str(row))
    completion = read(row/'completion.json')
    retirement = read(row/'retirement.json')
    check(completion['runId'] == request['id'] and completion['run'] == retirement['run']
          and retirement['status'] == 'completed' and completion['completed'] is True)
    counts = collections.defaultdict(lambda: [0, 0, 0])
    accepted = []
    shared = [0, 0]
    for path in row.rglob('*'):
        kind = path.suffix.lower()
        if kind not in ('.log', '.png', '.mp4', '.tgz', '.ppm'):
            continue
        st = path.lstat()
        status = 'quarantine'
        try:
            if kind == '.tgz':
                matches, size = overlap(path)
                shared[0] += matches
                shared[1] += size
            check(kind in ('.png', '.mp4'))
            before = identity(path)
            check(before[-1] in (0o600, 0o400))
            data = load(path, 32 << 20)
            eligible(row, path, data, request, refs)
            check(identity(path) == before)
            status = 'eligible'
            accepted.append(dict(name=str(path.relative_to(row)), fingerprint=before, sha256=digest(data)))
        except Exception:
            pass
        if kind == '.png':
            kind = 'functional-png' if path.parent.name.endswith('-functional') else 'frame-png'
        item = counts[kind+'-'+status]
        item[0] += 1
        item[1] += st.st_size
        item[2] += st.st_blocks*512
    return dict(counts=counts, accepted=accepted, overlap=shared)


def destination(row, entry):
    name = entry['name']
    check(re.fullmatch(r'(copy_image|history_delete|link_browser|upload_clipboard|region_upload|recording_upload)-[0-9]+-functional/'
                       +re.escape(entry['sha256'])+r'\.(png|mp4)', name))
    path = row/name
    check(path.parent.resolve(strict=True) == path.parent and path.parent.stat().st_uid == os.getuid()
          and not path.parent.stat().st_mode & 0o022)
    return path


def restore(path, entry, data):
    check(digest(data) == entry['sha256'])
    if os.path.lexists(path):
        check(load(path, 32 << 20) == data)
        return
    *_, size, modified, mode = entry['fingerprint']
    check(len(data) == size and mode in (0o600, 0o400))
    with tempfile.NamedTemporaryFile(dir=path.parent) as temp:
        temp.write(data)
        temp.flush()
        os.fchmod(temp.fileno(), mode)
        os.utime(temp.fileno(), ns=(modified, modified))
        os.fsync(temp.fileno())
        check(digest(Path(temp.name).read_bytes()) == entry['sha256'])
        os.link(temp.name, path)
    fd = os.open(path.parent, os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def worker(job):
    home = Path.home().resolve(strict=True)
    check(not os.path.lexists(home/'putgd-lab/locks/tier1-guest.lock.d'))
    if not job.get('controller'):
        subprocess.run(['python3', home/'nd/tools/lab/desktop_lock.py', 'guard'],
                       check=True, capture_output=True, timeout=10)
    reports = []
    for request in job['rows']:
        row = Path(request['path'])
        if job['action'] == 'plan':
            try:
                check(row.parent.parent == home/'ne' and re.fullmatch('[0-9a-f]{8}', row.parent.name))
                reports.append(scan(row, request, job['references']))
            except (ValueError, OSError, KeyError, TypeError):
                reports.append(dict(counts={}, accepted=[], overlap=[0, 0], held=True))
            continue
        check(row.parent.parent == home/'ne' and re.fullmatch('[0-9a-f]{8}', row.parent.name)
              and row.resolve(strict=True) == row)
        result = read(row/'result.json')
        check(result['runId'] == request['id'] and result['release'] == request['release']
              and result['build'] == request['build'] and result['evidence'] == str(row))
        entry = job['entry']
        path = destination(row, entry)
        if job['action'] == 'restore':
            data = base64.b64decode(job['data'], validate=True)
            eligible(row, path, data, request, job['references'])
            restore(path, entry, data)
        else:
            check(not os.path.lexists(row/'retain') and not os.path.lexists(row.parent/'retain'))
            check(identity(path) == entry['fingerprint'])
            data = load(path, 32 << 20)
            check(digest(data) == entry['sha256'])
            eligible(row, path, data, request, job['references'])
            check(job['action'] == 'fetch')
            return base64.b64encode(data).decode()
    return reports


if __name__ == '__main__':
    os.umask(0o077)
    try:
        print(json.dumps(worker(json.load(sys.stdin))))
    except Exception:
        sys.exit(1)
