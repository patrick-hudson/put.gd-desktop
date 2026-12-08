#!/usr/bin/python3
"""Synthetic stdio peer for testing adapter failure disposition; no SDK or account."""
import json
import os
import sys
import threading
import time


def note(path, event):
    # One line per event, "<pid> <event> <CLOCK_MONOTONIC seconds>", appended whole so several
    # processes can share one log; the test reads the order of events across helpers from it.
    if path:
        with open(path, 'a') as log:
            log.write(f'{os.getpid()} {event} {time.monotonic():.6f}\n')


if sys.argv[1:] == ['--session']:
    # One process answers every request line until its input closes.
    served, log, exit_delay = 0, None, 0
    for line in sys.stdin.buffer:
        request, served = json.loads(line), served + 1
        settings = request['destination']['settings']
        log = settings.get('log', log)
        exit_delay = settings.get('exitDelayMs', exit_delay)
        fixture = settings.get('fixture')
        reference = {'pid': os.getpid(), 'served': served}
        if request['method'] == 'warm':
            # A helper started ahead of its first request, or kept and re-warmed; the test finds it by this file.
            note(log, 'warm')
            if 'pidFile' in settings:
                with open(settings['pidFile'], 'w') as started:
                    started.write(str(os.getpid()))
            if fixture == 'warm-stuck':
                # Never answers, and never reads the end of its input.
                time.sleep(3600)
            if fixture == 'warm-late':
                time.sleep(settings['warmDelayMs'] / 1000)
            if fixture != 'warm-silent':
                print(json.dumps({'ok': True, 'result': {}}), flush=True)
                note(log, 'warmed')
            continue
        note(log, 'request')
        if request['method'] == settings.get('delayMethod'):
            # Answers this one method late, as a helper whose connection's backend lags would.
            time.sleep(settings['delayMs'] / 1000)
        answer = {'status': 'absent', 'objectReference': reference, 'concurrencyToken': '', 'error': {}}
        if request['method'] == 'upload':
            answer = {'status': 'uploaded', 'error': {}, 'receipt': {'schemaVersion': 1, 'destination': request['destination'],
                      'objectReference': reference, 'concurrencyToken': '', 'publicationId': request['publicationId'], 'directUrl': ''}}
        print(json.dumps({'ok': True, 'result': answer}), flush=True)
        if fixture == 'chatty':
            # Says something unasked a moment after its answer, while it waits for the next request.
            def chatter(path=log):
                print(json.dumps({'event': 'noise'}), flush=True)
                note(path, 'noise')
            threading.Timer(settings['chatterMs'] / 1000, chatter).start()
    # Its input closed: it ends by itself, exitDelayMs later if the last request said so, as a helper
    # still finishing a session refresh would.
    if exit_delay:
        note(log, 'closed')
        time.sleep(exit_delay / 1000)
    note(log, 'exit')
    sys.exit(0)
request = json.loads(sys.stdin.buffer.readline())
settings = request['destination']['settings']
case = settings.get('fixture', 'auth')
if settings.get('stdioServes') and request['method'] == 'checkName':
    # A request without a session that this peer serves, as a signed-in account would.
    note(settings.get('log'), 'request')
    print(json.dumps({'ok': True, 'result': {'status': 'absent', 'objectReference': {'pid': os.getpid(), 'served': 1},
                                             'concurrencyToken': '', 'error': {}}}), flush=True)
    sys.exit(0)
if case == 'bad-progress-negative':
    print(json.dumps({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': -1}), flush=True)
elif case == 'flood':
    sys.stdout.write((json.dumps({'event': 'progress', 'phase': 'uploading', 'bytesTransferred': 1}) + '\n') * 40000)
    sys.stdout.flush()
if case == 'timeout':
    time.sleep(3)
elif case == 'malformed':
    print('malformed', flush=True)
else:
    print(json.dumps({'ok': False, 'error': {'code': 'authentication_required',
        'message': 'Synthetic account is disconnected.', 'details': {}}}), flush=True)
    if case == 'crash':
        sys.exit(1)
