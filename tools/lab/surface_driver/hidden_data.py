"""A picture that carries someone's data where nobody sees it, and a reader that finds it again.

Each place has words of its own, so that a picture that keeps one of them says which.
"""
from __future__ import annotations

import io
import zlib

WORDS = {'comment': 'hidden comment 4711', 'EXIF': 'hidden owner 4712', 'place': 'hidden street 4713',
         'XMP': 'hidden author 4714', 'colour profile': 'hidden screen name 4715.'}
PROFILE_TEXT = 'No copyright, use freely'   # what Pillow's profile says, as long as the words that replace it
DRAWING = {'IHDR', 'PLTE', 'tRNS', 'sRGB', 'gAMA', 'cHRM', 'pHYs', 'sBIT', 'IDAT', 'IEND'}


def hide(picture, places=tuple(WORDS)):
    """PICTURE as a PNG file with the words of these PLACES in it. Its pixels stay as they are."""
    from PIL import Image, ImageCms, PngImagePlugin
    text, exif, data, more = PngImagePlugin.PngInfo(), Image.Exif(), io.BytesIO(), {}
    if 'comment' in places:
        text.add_text('Comment', WORDS['comment'])
    if 'XMP' in places:
        text.add_itxt('XML:com.adobe.xmp', '<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
                      '<rdf:Description xmlns:dc="http://purl.org/dc/elements/1.1/" dc:creator="%s"/></rdf:RDF></x:xmpmeta>' % WORDS['XMP'])
    if 'EXIF' in places:
        exif[0x013b] = WORDS['EXIF']
    if 'place' in places:
        exif[0x8825] = {1: 'N', 2: (12.0, 34.0, 56.0), 3: 'E', 4: (12.0, 34.0, 56.0), 28: b'ASCII\0\0\0' + WORDS['place'].encode()}
    if len(exif):
        more['exif'] = exif
    if 'colour profile' in places:
        profile = ImageCms.ImageCmsProfile(ImageCms.createProfile('sRGB')).tobytes()
        old, new = PROFILE_TEXT.encode('utf-16-be'), WORDS['colour profile'].encode('utf-16-be')
        if old not in profile or len(old) != len(new):
            raise ValueError("Pillow's colour profile has another text than expected")
        more['icc_profile'] = profile.replace(old, new)
    picture.save(data, 'PNG', pnginfo=text, **more)
    return data.getvalue()


def _unpacked(data):
    """DATA and every packed part of it: a PNG may keep a text or a profile compressed."""
    parts, at = [data], 0
    while (at := data.find(b'\x78', at)) >= 0:
        try:
            parts.append(zlib.decompressobj().decompress(data[at:], 1 << 24))
        except zlib.error:
            pass
        at += 1
    return parts


def left(data):
    """What the picture file DATA still tells besides the picture, one line each. Empty for a clean PNG."""
    found, parts = [], _unpacked(data)
    for place, words in WORDS.items():
        if any(words.encode(code) in part for part in parts for code in ('ascii', 'utf-16-le', 'utf-16-be')):
            found.append('the words of the ' + place)
    if not data.startswith(b'\x89PNG\r\n\x1a\n'):
        return found + ['not a PNG']
    at, last = 8, ''
    while at + 12 <= len(data) and last != 'IEND':
        last = data[at + 4:at + 8].decode('latin-1')
        if last not in DRAWING:
            found.append('a block ' + last)
        at += 12 + int.from_bytes(data[at:at + 4], 'big')
    if last != 'IEND' or at != len(data):
        found.append('something after the picture, or no end')
    return found
