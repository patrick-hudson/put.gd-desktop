#!/usr/bin/env python3
"""The comparisons behind the album and sensitive text checks must notice what is wrong. No desktop, no put.gd."""
import base64
import hashlib
import json
from pathlib import Path
import struct
import sys
import unittest

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import REGISTRY
from tools.lab.surface_driver.fixtures import album_truth
from tools.lab.surface_driver.recipes import albums, text


def album(title, items):
    """An album file in the published plain format."""
    listed = [dict(name=i['name'], caption=i.get('caption', ''), size=len(i['data']), sha256=i['sha256']) for i in items]
    part = lambda value: struct.pack('>I', len(value)) + value
    bundle = part(json.dumps(dict(items=listed)).encode()) + b''.join(i['data'] for i in items)
    sealed = part(json.dumps(dict(title=title)).encode()) + bundle
    return ('<html><script id="putgd-sealed" type="text/plain" data-form="plain">%s</script></html>'
            % base64.b64encode(sealed).decode()).encode()


def picture(name, data, caption=''):
    return dict(name=name, data=data, caption=caption, sha256=hashlib.sha256(data).hexdigest())
