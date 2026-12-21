#!/usr/bin/env python3
"""Check Proton on an already running, empty acceptance profile after login."""
import argparse
import json
import subprocess
import time
import uuid


def check(call):
    # A fresh reference cannot read or change the builder's signed-in account.
    identity = 'probe-' + uuid.uuid4().hex
    profile = dict(id=identity, provider='proton-drive', label='Proton keychain probe',
                   settings=dict(accountRootUid='', folderUid='', shareByDefault=False,
                                 linkExpirationDays=0, sharePasswordReference=None, requestTimeoutMs=120000),
                   credentials=dict(mode='keychain', reference='putgd-lab-' + str(uuid.uuid4())))

    def settings(expected):
        current = call('settings.get')
        if [p['id'] for p in current['document']['profiles']] != expected:
            raise RuntimeError('Expected an isolated acceptance profile')
        return current['metadata']['observedRevision']

    call('settings.patch', patch=dict(profiles=[profile]), expectedRevision=settings([]))
    try:
        job = call('setup.inspectAccount', profileId=identity, expectedRevision=settings([identity]))
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            state = call('setup.inspect', id=job['setupId'])
            if state['state'] != 'running':
                code = (state.get('error') or {}).get('code')
                if code != 'authentication_required':
                    raise RuntimeError('Expected authentication_required, got ' + str(code))
                return dict(inspectAccount=code)
            time.sleep(0.25)
        raise TimeoutError('inspectAccount did not settle')
    finally:
        call('settings.patch', patch=dict(profiles=[]), expectedRevision=settings([identity]))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--appimage', help='Installed AppImage to invoke with --cli')
    args = parser.parse_args()
    cli = [args.appimage, '--cli'] if args.appimage else ['putgd-cli']

    def invoke(method, **params):
        result = subprocess.run([*cli, '--params-stdin', method], input=json.dumps(params), text=True,
                                capture_output=True, timeout=60)
        reply = json.loads(result.stdout)
        if not reply['ok']:
            raise RuntimeError(method + ' failed: ' + reply['error']['code'])
        return reply['result']

    print(json.dumps(check(invoke)))
