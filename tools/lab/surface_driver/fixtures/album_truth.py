"""Reads a shared album from its uploaded bytes, by the published format and without put.gd's own code.

docs/design/share-as-one-page.md (the bundle) and docs/design/encrypted-links.md (the container).
"""
import base64
import ctypes
import ctypes.util
import hashlib
import hmac
import json
import re
import struct

ELEMENT = re.compile(rb'<script id="putgd-sealed" type="application/octet-stream" data-form="(\w+)">([A-Za-z0-9+/=\s]*)</script>')


class NotAnAlbum(Exception):
    pass


def _openssl():
    """The file of OpenSSL's library. NixOS has no list of libraries to ask, but Python's own hashes have opened the file already."""
    if found := ctypes.util.find_library('crypto'):
        return found
    import _hashlib  # noqa: F401
    with open('/proc/self/maps') as maps:
        return next(line.split(maxsplit=5)[5].strip() for line in maps if '/libcrypto' in line)


def _opened(key, nonce, sealed, header):
    """AES-256-GCM by OpenSSL's own library, which Python's ssl needs too: not every lab machine has the cryptography package."""
    crypto = ctypes.CDLL(_openssl())
    crypto.EVP_CIPHER_CTX_new.restype = crypto.EVP_aes_256_gcm.restype = ctypes.c_void_p
    state = ctypes.c_void_p(crypto.EVP_CIPHER_CTX_new())
    body, tag, size = sealed[:-16], sealed[-16:], ctypes.c_int(0)
    out = ctypes.create_string_buffer(len(body) + 16)
    try:
        right = len(tag) == 16 and len(nonce) == 12 and (
            crypto.EVP_DecryptInit_ex(state, ctypes.c_void_p(crypto.EVP_aes_256_gcm()), None, key, nonce) == 1
            and crypto.EVP_DecryptUpdate(state, None, ctypes.byref(size), header, len(header)) == 1
            and crypto.EVP_DecryptUpdate(state, out, ctypes.byref(size), body, len(body)) == 1
            and crypto.EVP_CIPHER_CTX_ctrl(state, 0x11, 16, tag) == 1      # EVP_CTRL_AEAD_SET_TAG
            and crypto.EVP_DecryptFinal_ex(state, ctypes.create_string_buffer(16), ctypes.byref(size)) == 1)
    finally:
        crypto.EVP_CIPHER_CTX_free(state)
    if not right:
        raise ValueError('the sealed bytes were changed')
    return out.raw[:len(body)]


def _stream(form, data, key, passphrase=None):
    if form == 'plain':
        return data
    if form != 'inline':
        raise NotAnAlbum('the page has the form ' + form)
    if key is None:
        raise NotAnAlbum('the page is encrypted and its link has no key')
    header, body = data[:96], data[96:]
    if header[:9] != b'PGDSEAL1\x01' or header[9] not in (0, 1):
        raise NotAnAlbum('the container header is not version 1')
    if bool(header[9]) != (passphrase is not None):
        raise NotAnAlbum('the page asks for a passphrase' if header[9] else 'the page asks for no passphrase')
    (size, rounds), salt, prefix = struct.unpack('>II', header[12:20]), header[20:52], header[52:59]
    if rounds != (600000 if header[9] else 0):
        raise NotAnAlbum('the passphrase is stretched %d times' % rounds)
    second = hashlib.pbkdf2_hmac('sha256', passphrase.encode(), salt, rounds, 32) if header[9] else b''

    def derive(label, secret=key):
        return hmac.new(hmac.new(salt, secret, hashlib.sha256).digest(), label + b'\x01', hashlib.sha256).digest()     # HKDF, one block
    if hmac.new(derive(b'put.gd sealed v1 check'), header[:64], hashlib.sha256).digest() != header[64:]:
        raise NotAnAlbum('the key in the link is not this page\'s')
    secret, out = derive(b'put.gd sealed v1 payload', key + second), b''
    parts = [body[at:at + size + 16] for at in range(0, len(body), size + 16)]
    for index, part in enumerate(parts):
        mark = struct.pack('>IB', index, index + 1 == len(parts))
        try:
            out += _opened(secret, prefix + mark, part, header + mark)
        except ValueError as error:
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


def read(html, key=None, passphrase=None):
    """{title, encrypted, bytes, items: [{name, type, caption, sha256, data}]} as a visitor's browser would get it; BYTES is the unencrypted content with its manifest."""
    found = ELEMENT.findall(html)
    if len(found) != 1:
        raise NotAnAlbum('%d data elements in the page' % len(found))
    form, data = found[0][0].decode(), base64.b64decode(found[0][1], validate=False)
    described, bundle = _counted(_stream(form, data, key, passphrase), 'page description')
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
    return {'title': manifest['title'], 'encrypted': form != 'plain', 'bytes': len(bundle), 'items': items}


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
