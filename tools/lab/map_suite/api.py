"""What a run of the map suite records: three results, and what each one may claim."""
from __future__ import annotations

import datetime as dt
import hashlib
from pathlib import Path

from tools.lab.map_suite.guard import CouldntRun  # noqa: F401 - what a check raises when the lab stops it

PASSED, FAILED, COULDNT_RUN = 'passed', 'failed', 'couldnt-run'
RESULTS = (PASSED, FAILED, COULDNT_RUN)
ROOT = Path(__file__).resolve().parents[3]
# In the environment of every check: one look at everything on the screen may take 25 s, where the driver's own limit is
# 7.5 s. On a slow guest put.gd's window alone takes 6 s, Plasma's panel 9 s.
DRIVER = {'PUTGD_PROBE_WALK_SECONDS': '25'}


def blob(data):
    """What git calls a file with these bytes."""
    return hashlib.sha1(b'blob %d\0' % len(data) + data).hexdigest()


def version(source):
    """The file a check is in and its git blob: `git log --find-object=BLOB` names the commits that have it. A copy
    of the code without git says the same, and changes nobody committed have a blob no commit knows."""
    source = Path(source).resolve()
    return '%s@%s' % (source.relative_to(ROOT), blob(source.read_bytes()))


def recipe_version(name):
    return version(ROOT / 'tools/lab/surface_driver/recipes' / (name.partition('.')[0] + '.py'))


def utc(seconds=None):
    now = dt.datetime.now(dt.timezone.utc) if seconds is None else dt.datetime.fromtimestamp(seconds, dt.timezone.utc)
    return now.strftime('%Y-%m-%dT%H:%M:%SZ')
