"""Where captures go: choose it by hand, capture the desktop and look at which server folder or local folder got the picture.

A red run puts the old choice back behind the Settings page, so the choice has no effect; where a check shows several, one after the other.
"""
from __future__ import annotations

from copy import deepcopy
import json
import shlex
import time

from tools.lab.surface_driver.api import recipe
from . import in_turn, settings
from .destinations_effects import _asked, _upload
from .settings import choose, frame, opened, patch, saved
from .settings_effects import _changed, _finished, _operations, no_effect
from .settings_input import click as live_click

FOLDERS = ('first', 'second')
LOCAL = {'destination': 'local', 'profileId': None}
INHERIT = {'destination': 'default', 'profileId': None, 'publicationMode': 'default'}


def _open(ctx):
    """Save & share, with two destinations that work: each puts its files into a folder of its own."""
    ctx.server, ctx.uploads = ctx.fixture('loopback-s3'), 0
    profiles = []
    for folder in FOLDERS:
        profile = deepcopy(ctx.server.profile)
        profile.update(id='surface-' + folder, label='The ' + folder + ' one')
        profile['settings']['objectPrefix'] = folder + '/'
        profiles.append(profile)
    opened(ctx, 4, fixture='loopback-s3')
    ctx._fixture_manager.scope.initialize()
    patch(ctx, {'profiles': profiles, 'captureDefaults': {**LOCAL, 'publicationMode': 'default'},
                'actions': {'desktop': INHERIT}})
    for profile in profiles:
        job = ctx.call('setup.unlockCredentials', {'profileId': profile['id'], 'expectedRevision': settings.get(ctx)['metadata']['observedRevision']})['setupId']
        ctx.wait(lambda: ctx.call('setup.inspect', {'id': job})['state'] == 'completed', profile['label'] + ' can be used')
    opened(ctx, 4, fixture='loopback-s3')
    frame(ctx, 'before', 4)


def _capture(ctx):
    """Capture the desktop. Returns the server folder that got the picture, or None, and the operation, or None if put.gd refuses."""
    before = len(_asked(ctx))
    reply = json.loads(ctx.cli('action.invoke', json.dumps({'action': 'desktop'}))['stdout'])
    if reply.get('ok') is False:
        ctx.note('the capture is refused: ' + str((reply.get('error') or {}).get('code')))
        return None, None
    done = _finished(ctx, reply.get('result', reply)['operationId'])
    puts = [event['object'].split('/')[1] for event in _asked(ctx)[before:] if event['method'] == 'PUT']
    ctx.note('the picture went to: ' + repr(puts))
    ctx.view('ui.show', {'view': 'settings'})
    ctx.expect(len(puts) <= 1, 'the picture is uploaded at most once')
    return puts[0] if puts else None, done


def _folder(ctx, wanted, what):
    got, done = _capture(ctx)
    in_turn.found(ctx, expected=what, the_server_got_it_in_the_folder=got, refused=done is None)
    ctx.expect(done is not None and got == wanted, what)
    ctx.expect(bool(done['items'][0].get('link')) == bool(wanted), 'there is a link only for an upload')


@recipe('capture.default-destination', timeout=300, red=no_effect)
def default_destination(ctx):
    """Captures and uploaded files go to the destination that was chosen, and nowhere without one."""
    _open(ctx)
    _folder(ctx, None, 'without a destination nothing is uploaded')
    for index, folder in ((1, 'first'), (2, 'second')):
        choose(ctx, 'defaultCaptureDestination', index)
        saved(ctx, 'captureDefaults.profileId', 'surface-' + folder, 4)
        _changed(ctx, {'captureDefaults': LOCAL})
        _folder(ctx, folder, 'a capture goes to the ' + folder + ' destination')
        ctx.expect(_upload(ctx)[1]['object'].startswith('surface-fixture/' + folder + '/'), 'an uploaded file goes there too')
        frame(ctx, folder, 4)
    choose(ctx, 'defaultCaptureDestination', 0)
    ctx.wait(lambda: not settings.persisted(ctx)['captureDefaults'].get('profileId'), 'no destination is saved again')
    _folder(ctx, None, 'without a destination nothing is uploaded again')


@recipe('capture.exceptions', timeout=600, red=in_turn.red)
@in_turn.check
def exceptions(ctx):
    """An exception sends one kind of capture elsewhere and nothing else. Without the exception it goes to the default again.

    Its sharing is looked at only as the routing put.gd works with: on this server every upload gets a link either way."""
    _open(ctx)
    patch(ctx, {'captureDefaults': {'destination': 'upload', 'profileId': 'surface-first'}})
    _folder(ctx, 'first', 'at first a desktop capture goes to the default')
    if not ctx.accessible({'owned': True, 'name': 'Add an exception…', 'visible': True, 'showing': True}):
        live_click(ctx, 'captureExceptionsToggle')      # the list is open already when it has exceptions
    live_click(ctx, 'text:Add an exception…')
    pid = ctx.geometry('settings')['pid']
    ctx.wait(lambda: ctx.accessible({'owned': True, 'pid': pid, 'role': 'menu item', 'name': 'Capture desktop', 'visible': True, 'showing': True}),
             'the menu shows Capture desktop')
    ctx.click('text:Capture desktop', window='settingsMenu')
    choose(ctx, 'profileDesktop', 2)
    saved(ctx, 'actions.desktop.profileId', 'surface-second', 4)
    choose(ctx, 'publicationDesktop', 1)
    saved(ctx, 'actions.desktop.publicationMode', 'share', 4)
    routing = lambda: settings.routing(ctx)
    ctx.wait(lambda: routing()['desktop']['publicationMode'] == 'share' and routing()['default']['publicationMode'] == 'default',
             'only the exception has the sharing that was chosen')
    exception = {'actions': {'desktop': {k: settings.get(ctx)['document']['actions']['desktop'][k] for k in INHERIT}}}
    shows = 'a desktop capture goes to the destination of its exception'
    in_turn.setting(ctx, {'actions': {'desktop': INHERIT}}, lambda: _folder(ctx, 'second', shows), shows=shows)
    ctx.expect(_upload(ctx)[1]['object'].startswith('surface-fixture/first/'), 'an uploaded file still goes to the default')
    frame(ctx, 'exception', 4)
    live_click(ctx, 'removeDesktopException')
    saved(ctx, 'actions.desktop.destination', 'default', 4)
    again = 'without the exception a desktop capture goes to the default again'
    in_turn.setting(ctx, exception, lambda: _folder(ctx, 'first', again), shows=again)
    frame(ctx, 'after', 4)
    in_turn.end(ctx)


@recipe('capture.no-output', timeout=480, red=in_turn.red)
@in_turn.check
def no_output(ctx):
    """With no output a capture is refused, and the page says so. Either button of the notice makes captures work again."""
    _open(ctx)
    nowhere = {'archive': {'keepUploads': False}, 'captureDefaults': {'destination': 'upload', 'profileId': None}}
    notice = lambda: ctx.accessible({'owned': True, 'name': 'New captures have no output.*', 'visible': True, 'showing': True})
    refusal, chosen, here = 'a capture is refused', 'a capture goes to the chosen destination', 'a capture is saved on this computer'

    def refused():
        before = _operations(ctx)
        reply = json.loads(ctx.cli('action.invoke', json.dumps({'action': 'desktop'}))['stdout'])
        time.sleep(2)
        in_turn.found(ctx, expected=refusal, put_gd_took_it=reply.get('ok') is not False, new_operations=len(_operations(ctx) - before),
                      reason=(reply.get('error') or {}).get('code'))
        ctx.view('ui.show', {'view': 'settings'})
        ctx.expect(reply.get('ok') is False and _operations(ctx) == before, refusal)

    def back():
        patch(ctx, nowhere)
        ctx.wait(notice, 'the page says that captures have no output')
    back()
    in_turn.look(ctx, lambda: patch(ctx, {'archive': {'keepUploads': True}}), refused, back, shows=refusal)
    frame(ctx, 'notice', 4)
    live_click(ctx, 'chooseCaptureDestination')
    ctx.keys('Home', 'Down', 'Return', 'Tab')
    saved(ctx, 'captureDefaults.profileId', 'surface-first', 4)
    ctx.wait(lambda: not notice(), 'the notice is gone')
    in_turn.setting(ctx, nowhere, lambda: _folder(ctx, 'first', chosen), shows=chosen)
    frame(ctx, 'destination', 4)
    back()
    live_click(ctx, 'enableLocalCopies')
    saved(ctx, 'archive.keepUploads', True, 4)
    ctx.wait(lambda: not notice(), 'the notice is gone again')

    def kept():
        got, done = _capture(ctx)
        path = done and done['items'][0]['local'].get('path')
        there = bool(path) and ctx.shell('test -s ' + shlex.quote(path))['returncode'] == 0
        in_turn.found(ctx, expected=here, uploaded=bool(got), file_on_this_computer=there, refused=done is None)
        ctx.expect(got is None and there, here)
    in_turn.setting(ctx, {'archive': {'keepUploads': False}}, kept, shows=here)
    frame(ctx, 'local', 4)
    in_turn.end(ctx)
