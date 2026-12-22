"""Finds links that give access by themselves, in text that is about to be published.

Whoever has such a link can read, change or delete what it leads to: a signed S3 link, a Proton share link with
its key, an Imgur delete link or delete key. A name without a value, or with a placeholder, is harmless.
"""
import html
import re
import urllib.parse

_ESCAPED = re.compile(r'\\(?:u00|x)([0-7][0-9a-f])', re.I)
_SET = r'''["'\\\s]*[=:]["'\\\s]*'''                                  # NAME=value, "NAME": "value", and that inside a string
_VALUE = r'(?!redacted|example|placeholder)[a-z0-9%/+_-][a-z0-9%/+_.~=-]{7,}'
_OLD_KEY, _OLD_SIGNATURE = r'awsaccesskeyid' + _SET + _VALUE, r'(?<![a-z0-9-])signature' + _SET + _VALUE
FORMS = {name: re.compile(pattern, re.I | re.S) for name, pattern in {
    'the signature of an S3 link': r'x[-_]?amz[-_]?signature' + _SET + _VALUE,
    'the credential of an S3 link': r'x[-_]?amz[-_]?credential' + _SET + _VALUE,
    'the session token of an S3 link': r'x[-_]?amz[-_]?security[-_]?token' + _SET + _VALUE,
    'a signed S3 link of the older kind': r'%s.{0,2000}?%s|%s.{0,2000}?%s' % (_OLD_KEY, _OLD_SIGNATURE, _OLD_SIGNATURE, _OLD_KEY),
    'a Proton link with its key': r'proton\.me/urls/[a-z0-9_-]+[^\s"\'<>#]*#(?!redacted)[a-z0-9_-]{4,}',
    'an Imgur delete link': r'imgur\.com/delete/(?!redacted)[a-z0-9]{5,}',
    'an Imgur delete key': r'delete[-_]?hash' + _SET + r'(?!redacted|string|(?:false|true|null|none)\b)[a-z0-9]{5,}'}.items()}


def readings(text):
    """TEXT, and what it says once its URL, HTML and JSON escapes are undone, however often they were put on."""
    yield text
    for _ in range(4):
        plain = html.unescape(urllib.parse.unquote(_ESCAPED.sub(lambda m: chr(int(m[1], 16)), text))).replace('\\/', '/')
        if plain == text:
            return
        yield plain
        text = plain


def find(text):
    """Which kinds of such links TEXT holds. It names no value, because its answer is printed."""
    return sorted({name for reading in readings(text) for name, form in FORMS.items() if form.search(reading)})
