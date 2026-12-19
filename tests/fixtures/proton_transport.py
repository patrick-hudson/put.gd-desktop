#!/usr/bin/python3
"""Synthetic stdio peer for testing adapter failure disposition; no SDK or account."""
import json
import sys
import time

request = json.loads(sys.stdin.buffer.readline())
settings = request['destination']['settings']
case = settings.get('fixture', 'auth')
if case == 'bad-progress-negative':
    print(json.dumps({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': -1}), flush=True)
elif case == 'flood':
    sys.stdout.write((json.dumps({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 1}) + '\n') * 40000)
    sys.stdout.flush()
if case == 'timeout':
    time.sleep(3)
elif case == 'malformed':
    print('malformed', flush=True)
elif case == 'nested-auth':
    # checkName, stat, reconcile and share report a failure inside an ok reply.
    print(json.dumps({'ok': True, 'result': {'status': 'inconclusive', 'error': {
        'code': 'authentication_required', 'message': 'Synthetic account is disconnected.', 'details': {}}}}),
        flush=True)
else:
    print(json.dumps({'ok': False, 'error': {'code': 'authentication_required',
        'message': 'Synthetic account is disconnected.', 'details': {}}}), flush=True)
    if case == 'crash':
        sys.exit(1)
