"""Read and archive completed desktop attempts without loading a driver.

Keep the historical terminal proof checks from surface_driver/collect.py.
Only the driver can issue the proof. The same recovery cases run against
this reader in a Git-free archive and against the pinned harness.
"""
import hashlib
import json
from pathlib import Path
import tarfile


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def require_terminal(out):
    out = Path(out)
    try:
        proof = json.loads((out / 'terminal.json').read_text())
        receipt = json.loads((out / 'receipt.json').read_text())
        export = receipt.get('environment', {}).get('coverage_export', {})
        if (proof.get('schemaVersion') != 1 or type(proof.get('exit_code')) is not int
                or proof['exit_code'] not in (0, 1, 2)
                or proof.get('secret_scan') is not True or proof.get('coverage_export') is not True
                or receipt.get('secret_scan', {}).get('passed') is not True
                or not all(export.get(k) is True for k in ('published', 'scanned_before_copy', 'copy_scan_passed'))
                or proof.get('files') != {name: digest(out / name) for name in ('receipt.json', 'coverage.json')}):
            raise ValueError('incomplete or changed terminal proof')
    except (OSError, ValueError, TypeError, AttributeError) as error:
        raise RuntimeError('collection refused: terminal exit, final secret_scan and coverage_export required') from error
    return proof


def collect(runs, archive):
    runs = [Path(run) for run in runs]
    if len({run.name for run in runs}) != len(runs):
        raise ValueError('collection needs distinct run names')
    for run in runs:
        require_terminal(run)
    # Exclusive creation preserves earlier attempts. Refuse before writing any
    # archive if even one run is still finishing its cleanup/audit/export.
    with tarfile.open(archive, 'x:gz') as stream:
        for run in runs:
            stream.add(run, arcname=run.name)
