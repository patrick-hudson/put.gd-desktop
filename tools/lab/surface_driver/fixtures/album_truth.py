"""Reads a shared album from its uploaded bytes, by the published format and without put.gd's own code.

docs/design/share-as-one-page.md (the bundle) and docs/design/encrypted-links.md (the container).
"""
import base64
import hashlib
import hmac
import json
import re
import struct

ELEMENT = re.compile(rb'<script id="putgd-sealed" type="application/octet-stream" data-form="(\w+)">([A-Za-z0-9+/=\s]*)</script>')


class NotAnAlbum(Exception):
    pass


def _stream(form, data, key):
    if form == 'plain':
        return data
    if form != 'inline':
        raise NotAnAlbum('the page has the form ' + form)
    if key is None:
        raise NotAnAlbum('the page is encrypted and its link has no key')
    from cryptography.exceptions import InvalidTag
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    from cryptography.hazmat.primitives.kdf.hkdf import HKDF
    header, body = data[:96], data[96:]
    if header[:10] != b'PGDSEAL1\x01\x00':
        raise NotAnAlbum('the container header is not version 1 without a passphrase')
    size, salt, prefix = struct.unpack('>I', header[12:16])[0], header[20:52], header[52:59]

    def derive(label):
        return HKDF(algorithm=hashes.SHA256(), length=32, salt=salt, info=label).derive(key)
    if hmac.new(derive(b'put.gd sealed v1 check'), header[:64], hashlib.sha256).digest() != header[64:]:
        raise NotAnAlbum('the key in the link is not this page\'s')
    cipher, out = AESGCM(derive(b'put.gd sealed v1 payload')), b''
    parts = [body[at:at + size + 16] for at in range(0, len(body), size + 16)]
    for index, part in enumerate(parts):
        mark = struct.pack('>IB', index, index + 1 == len(parts))
        try:
            out += cipher.decrypt(prefix + mark, part, header + mark)
        except InvalidTag as error:
            raise NotAnAlbum('part %d of the encrypted page was changed' % index) from error
    return out


def _counted(data, what):
    if len(data) < 4 or len(data) < 4 + struct.unpack('>I', data[:4])[0]:
        raise NotAnAlbum('the ' + what + ' is cut short')
    end = 4 + struct.unpack('>I', data[:4])[0]
    try:
        return json.loads(data[4:end]), data[end:]
    except ValueError as error:
        raise NotAnAlbum('the ' + what + ' is not JSON') from error


def read(html, key=None):
    """{title, encrypted, items: [{name, type, caption, sha256, data}]} as a visitor's browser would get it."""
    found = ELEMENT.findall(html)
    if len(found) != 1:
        raise NotAnAlbum('%d data elements in the page' % len(found))
    form, data = found[0][0].decode(), base64.b64decode(found[0][1], validate=False)
    described, bundle = _counted(_stream(form, data, key), 'page description')
    if described.get('type') != 'application/vnd.putgd.page' or described.get('size') != len(bundle):
        raise NotAnAlbum('the page description does not match its content')
    manifest, rest = _counted(bundle, 'album manifest')
    items = []
    for item in manifest['items']:
        content, rest = rest[:item['size']], rest[item['size']:]
        if len(content) != item['size']:
            raise NotAnAlbum('an item is cut short')
        items.append(dict(name=item['name'], type=item['type'], caption=item['caption'],
                          sha256=hashlib.sha256(content).hexdigest(), data=content))
    if rest:
        raise NotAnAlbum('%d bytes follow the last item' % len(rest))
    return {'title': manifest['title'], 'encrypted': form != 'plain', 'items': items}


def key_of(link):
    """The key of an encrypted link, or None."""
    fragment = link.partition('#')[2]
    if not fragment.startswith('v1.'):
        return None
    text = fragment[3:]
    return base64.urlsafe_b64decode(text + '=' * (-len(text) % 4))


def differences(page, title, items):
    """What a visitor gets that differs from TITLE and ITEMS [{caption, sha256}], in order."""
    wrong = [] if page['title'] == title else ['the title']
    if len(page['items']) != len(items):
        return wrong + ['%d items instead of %d' % (len(page['items']), len(items))]
    for number, (got, want) in enumerate(zip(page['items'], items), 1):
        wrong += ['item %d: its %s' % (number, 'caption' if k == 'caption' else 'content')
                  for k in ('caption', 'sha256') if got[k] != want[k]]
    return wrong


def flip(html):
    """The same page with one byte of its content changed, still readable as a page."""
    match = ELEMENT.search(html)
    data = bytearray(base64.b64decode(match[2]))
    data[-1] ^= 1
    return html[:match.start(2)] + base64.b64encode(bytes(data)) + html[match.end(2):]
