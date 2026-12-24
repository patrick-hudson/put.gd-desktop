#!/usr/bin/python3
"""Synthetic stdio peer for testing adapter failure disposition; no SDK or account."""
import json
import sys
import time

request = json.loads(sys.stdin.buffer.readline())
settings = request['destination']['settings']
case = settings.get('fixture', 'auth')
def emit(obj):
    print(json.dumps(obj), flush=True)

def uploaded_reply():
    artifact = request.get('artifact') or {}
    return {'ok': True, 'result': {'status': 'uploaded', 'error': {}, 'receipt': {
        'schemaVersion': 1, 'destination': request['destination'],
        'objectReference': {'accountRootUid': settings.get('accountRootUid', ''),
                            'folderUid': settings.get('folderUid', ''),
                            'name': request.get('candidate', 'synthetic.txt'),
                            'nodeUid': 'node-1', 'revisionUid': 'rev-1',
                            'sha256': artifact.get('sha256', 'a' * 64)},
        'concurrencyToken': 'rev-1', 'publicationId': request.get('publicationId', 'synthetic'), 'directUrl': ''}}}

if case == 'bad-progress-negative':
    emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': -1})
elif case == 'flood':
    sys.stdout.write((json.dumps({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 1}) + '\n') * 40000)
    sys.stdout.flush()
elif case == 'slow-upload':
    emit({'event': 'progress', 'phase': 'preparing'})
    emit({'event': 'progress', 'phase': 'uploading'})
    for sent in (100, 200, 300, 400):
        time.sleep(0.35)
        emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': sent})
    emit({'event': 'progress', 'phase': 'finalizing', 'bytesTransferred': 400})
    time.sleep(0.2)
    emit(uploaded_reply())
    sys.exit(0)
elif case == 'stall-after-progress':
    emit({'event': 'progress', 'phase': 'uploading'})
    time.sleep(0.3)
    emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 100})
    time.sleep(3)
    emit(uploaded_reply())
    sys.exit(0)
elif case == 'rollback-stall':
    emit({'event': 'progress', 'phase': 'uploading'})
    time.sleep(0.2)
    emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 200})
    for _ in range(15):
        time.sleep(0.2)
        emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 100})
        time.sleep(0.2)
        emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 200})
    emit(uploaded_reply())
    sys.exit(0)
elif case == 'long-finalize':
    emit({'event': 'progress', 'phase': 'uploading'})
    time.sleep(0.2)
    emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 400})
    time.sleep(0.1)
    emit({'event': 'progress', 'phase': 'finalizing', 'bytesTransferred': 400})
    time.sleep(1.5)
    emit(uploaded_reply())
    sys.exit(0)
elif case == 'finalize-timeout':
    emit({'event': 'progress', 'phase': 'uploading'})
    time.sleep(0.1)
    emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 400})
    emit({'event': 'progress', 'phase': 'finalizing', 'bytesTransferred': 400})
    time.sleep(0.6)
    emit({'event': 'progress', 'phase': 'finalizing', 'bytesTransferred': 400})
    emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 500})
    time.sleep(3)
    emit(uploaded_reply())
    sys.exit(0)
elif case == 'cancel-slow':
    emit({'event': 'progress', 'phase': 'uploading'})
    for i in range(1, 50):
        time.sleep(0.1)
        emit({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': i * 100})
    emit(uploaded_reply())
    sys.exit(0)
elif case == 'slow-reply':
    time.sleep(1.5)
    emit(uploaded_reply())
    sys.exit(0)
if case == 'timeout':
    time.sleep(3)
elif case == 'malformed':
    print('malformed', flush=True)
elif case == 'nested-auth':
    # checkName, stat, reconcile and share report a failure inside an ok reply.
    emit({'ok': True, 'result': {'status': 'inconclusive', 'error': {
        'code': 'authentication_required', 'message': 'Synthetic account is disconnected.', 'details': {}}}})
else:
    emit({'ok': False, 'error': {'code': 'authentication_required',
        'message': 'Synthetic account is disconnected.', 'details': {}}})
    if case == 'crash':
        sys.exit(1)
