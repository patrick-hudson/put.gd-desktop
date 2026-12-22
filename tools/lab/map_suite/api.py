"""What a run of the map suite records: three results, and what each one may claim."""
from __future__ import annotations

import datetime as dt

PASSED, FAILED, COULDNT_RUN = 'passed', 'failed', 'couldnt-run'
RESULTS = (PASSED, FAILED, COULDNT_RUN)


class CouldntRun(RuntimeError):
    """The lab, not the app, stopped a check: it is recorded as couldnt-run with this sentence."""


def utc(seconds=None):
    now = dt.datetime.now(dt.timezone.utc) if seconds is None else dt.datetime.fromtimestamp(seconds, dt.timezone.utc)
    return now.strftime('%Y-%m-%dT%H:%M:%SZ')
