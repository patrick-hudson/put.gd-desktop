"""Link shorteners against a Shlink server of the test's own, inside the guest.

The server is the receiver that the integration tests use. It writes down every request, so a check
knows exactly which addresses put.gd handed out, and which it kept to itself.
"""
from __future__ import annotations

import json
import shlex
import time
from contextlib import contextmanager
from pathlib import Path

from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed, recipe
from tools.lab.surface_driver.fixtures.base import Scope

from . import keyring, tray
from .monitors import _all_caught, _behaves, _every_break, _in_turn, _proves

KEYRING = Path(__file__).resolve().parents[2] / 'lab_keyring.py'
SERVER = Path(__file__).resolve().parents[4] / 'tests/fixtures/http_uploader_server.py'
KEY = 'Ctrl+Shift+F11'
CAPTURE = 'Ctrl+Shift+F7'
SHORT = 'surface-shlink'
HAPPENED = 'what-happened.json'


class Shlink:
    def __init__(self, ctx, scope):
        self.ctx, self.scope = ctx, scope
        scope.initialize()
        scope.write(scope.root + '/shlink.py', SERVER.read_bytes())
        scope.launch(['python3', scope.root + '/shlink.py'], name='shlink')
        # It prints its port first.
        found = ctx.wait(lambda: ctx.shell('head -n 1 ' + shlex.quote(scope.root + '/shlink.log'))['stdout'].strip(), 'the Shlink server started')
        self.url = 'http://127.0.0.1:' + found

    def ask(self, path, body=None):
        """The server's own control pages, asked from inside the guest."""
        reply = self.ctx.shell("python3 - <<'PY'\nimport urllib.request\nbody=%r\nprint(urllib.request.urlopen(%r, None if body is None else body.encode(), timeout=10).read().decode())\nPY\n"
                               % (None if body is None else json.dumps(body), self.url + path))
        self.ctx.expect(reply['returncode'] == 0, 'the Shlink server answers')
        return json.loads(reply['stdout'])

    def sent(self):
        """Every address put.gd asked this server to shorten."""
        return [event['target'] for event in self.ask('/__state')['events'] if event['call'] == 'shorten']


def _setup(ctx, method, *options):
    """One step of the shortener's setup, typed as a putgd-cli command."""
    revision = ctx.call('settings.get')['metadata']['observedRevision']
    typed = ctx.shell(shlex.join(['putgd-cli', '--socket', ctx.target.socket, *options, method, json.dumps({'profileId': SHORT, 'expectedRevision': revision})]))
    reply = json.loads(typed['stdout'] or '{}')
    ctx.expect(reply.get('ok'), method + ' starts' + ('' if reply.get('ok') else ', not ' + (typed['stdout'] or typed['stderr'])[:300]))
    job = reply['result']['setupId']
    done = ctx.wait(lambda: (s if (s := ctx.call('setup.inspect', {'id': job}))['state'] != 'running' else None), method + ' finished', timeout=30)
    ctx.expect(done['state'] == 'completed', '%s works, not %s' % (method, done.get('error')))


def _asked(ctx, server, known, *targets):
    """The server was asked to shorten exactly TARGETS since it had KNOWN requests."""
    new = server.sent()[known:]
    what = 'put.gd sent the shortener the one address it should' if targets else 'put.gd sent the shortener nothing'
    ctx.expect(new == list(targets), what + ('' if new == list(targets) else '; it sent %d' % len(new)))


def _words(address):
    """An address in words; the addresses themselves hold test credentials."""
    return ('the copied page' if 'example.com' in address else 'an uploaded file') + (', signed' if 'X-Amz-' in address else '')


def _clipboard(ctx, server, step, what, links, proof=False):
    """The clipboard gets WHAT of LINKS and still has it two seconds later. PROOF: this proves the check's name. what-happened.json keeps, in words, what
    the service was sent in this step and what the clipboard held."""
    known = sum(len(row.get('the service was sent', ())) for row in ctx.steps)
    with _proves(ctx, step + ': the clipboard has ' + what, HAPPENED if proof else None):
        try:
            ctx.wait(lambda: ctx.clipboard_matches(links[what]), 'the clipboard has ' + what)
            time.sleep(2)
        finally:
            held = [name for name, link in links.items() if ctx.clipboard_matches(link)]
            ctx.steps.append({'step': step, 'the service was sent': [_words(a) for a in server.sent()[known:]],
                              'the clipboard held': held[0] if held else 'something else'})
            (ctx.out / HAPPENED).write_text(json.dumps(ctx.steps, indent=1))
        ctx.expect(held == [what], 'the clipboard still has ' + what)


def _linked(ctx, step, links, item):
    """what-happened.json also says which of LINKS an upload was given, before anything is tested."""
    ctx.steps.append({'step': step, 'the upload was given': next((name for name, link in links.items() if link == item.get('link')), 'something else')})
    (ctx.out / HAPPENED).write_text(json.dumps(ctx.steps, indent=1))


def _copy(ctx, text):
    reply = ctx.shell('printf %s ' + shlex.quote(text) + (' | wl-copy --type text/plain >/dev/null 2>&1' if ctx.profile['session'] == 'wayland' else ' | xclip -selection clipboard -in >/dev/null 2>&1'))
    ctx.expect(reply['returncode'] == 0 and ctx.clipboard_matches(text), 'another app copied an address')


def _upload(ctx, profile_id):
    """Capture the desktop with its real hotkey and upload it: (finished item, detail of its History entry)."""
    before = {o['id'] for o in tray._recent(ctx)}
    ctx.key_drawn(CAPTURE, 0, lambda image: True)
    operation = tray._settled(ctx, tray._new_operation(ctx, before, 'desktop'))
    ctx.expect(operation['state'] in ('completed', 'completed_with_warnings') and len(operation['items']) == 1, 'the upload finished, not ' + operation['state'])
    item = operation['items'][0]
    ctx.expect(item['receipt'].get('profileId', profile_id) == profile_id, 'it went to the chosen destination')
    return item


@contextmanager
def _shlink(ctx, bus_name):
    """A Shlink server, saved as a shortener with its key and chosen for clipboard links.

    put.gd keeps the key in the keyring at BUS_NAME.
    """
    if ctx.placement != 'guest':
        ctx.blocked('the key goes to the keyring of a disposable guest')
    ctx.fixture('app-profile')
    scope = Scope(ctx)
    own = bus_name != 'org.freedesktop.secrets'   # the upload fixture's own keyring, on KDE
    was = not own and keyring.locked(ctx, scope)
    # Put back by scope.close(), which has time of its own also when the check has used up all of its time. The settings come first.
    if was:
        scope.defer("the desktop's keyring", lambda: keyring.restore(ctx, scope, was), priority=1)
    scope.defer('the settings', lambda: scope.patch({'actions': {'shorten': {'shortcut': ''}, 'desktop': {'shortcut': '', 'destination': 'local', 'profileId': None}},
                                                     'profiles': [], 'clipboardShortener': None, 'shorteners': []}), priority=1)
    try:
        if was:
            keyring.unlock(ctx, scope)   # as a login with a password leaves it
        if own:
            scope.initialize()
            scope.write(scope.root + '/lab_keyring.py', KEYRING.read_bytes())
            made = ctx.shell('SECRET_SERVICE_BUS_NAME=%s python3 %s/lab_keyring.py' % (bus_name, scope.root))
            ctx.expect(made['returncode'] == 0, 'the test keyring has a default collection')
        server = Shlink(ctx, scope)
        ctx.server, ctx.steps = server, []
        scope.write(scope.root + '/key', b'putgd-synthetic-uploader-token-not-real\n')
        scope.patch({'shorteners': [{'id': SHORT, 'label': 'Shlink here', 'service': 'shlink', 'baseUrl': server.url}], 'clipboardShortener': SHORT,
                     'actions': {'shorten': {'shortcut': KEY}}})
        _setup(ctx, 'setup.storeShortenerKey', '--key-file', scope.root + '/key')
        _setup(ctx, 'setup.testShortener')
        ctx.expect(server.sent() == [], 'testing the shortener shortens nothing')
        try:
            yield scope, server
        finally:   # evidence: what the server was asked to shorten, in words; the addresses themselves hold test credentials
            (ctx.out / 'server-was-sent.json').write_text(json.dumps([_words(address) for address in server.sent()], indent=1))
    finally:
        errors = scope.close()
        ctx.expect(not errors, 'the test server and its files are gone' + (': ' + str(errors) if errors else ''))


def _refuse(ctx, times=99):
    """The shortener refuses the next TIMES addresses."""
    ctx.server.ask('/__rules', {'rules': [{'call': 'shorten', 'status': 403, 'remaining': times}] if times else []})


@recipe(needs=('open-wallet', 'loopback-s3'), destinations=('local',), checks=('release.link-shortener',), red=_in_turn, desktop_drawn=True, timeout=400)
@_every_break
def shlink(ctx):
    """Shlink: a clipboard link by hotkey and by an agent, a public upload, a refusal, and a signed link that stays private.

    The failure breaks each of the five: the service refuses, or takes what it should refuse, or the link is a public one.
    """
    bucket = ctx.fixture('loopback-s3')
    with _shlink(ctx, bucket.keyring.bus_name) as (scope, server):
        short = server.url + '/tiny'
        address = 'https://example.com/page?signature=synthetic#part'
        profile = {**bucket.profile, 'shortener': SHORT}

        def bound(action, what):
            ctx.wait(lambda: ctx.call('ui.snapshot')['diagnostics']['shortcuts']['bindings'].get(action, {}).get('bound'), 'the desktop bound the ' + what)

        def shortens(step, start):
            known = len(server.sent())
            _copy(ctx, address)
            start()
            _clipboard(ctx, server, step, 'the short link', {'the short link': short, 'the copied page': address}, proof=True)
            _asked(ctx, server, known, address)

        def hotkey():
            shortens('the hotkey, with a page address copied', lambda: ctx.key_drawn(KEY, 0, lambda image: True))
            entry = ctx.call('history.list', {'limit': 1})['records'][0]
            ctx.expect((entry.get('originalUrl'), entry['shortening'].get('url')) == (address, short), 'History keeps both addresses')

        def agent():
            def asks():
                try:
                    ctx.call('action.invoke', {'action': 'shorten'})
                except (RecipeFailed, RecipeBlocked) as error:   # the agent is told so; the clipboard then shows whether the link is short
                    if 'shortener_refused' not in str(error):
                        raise
            shortens('the same by an agent', asks)

        def upload():
            """The short link of a public upload is copied and History keeps the original."""
            known = len(server.sent())
            _copy(ctx, 'copied before the upload')   # the short link is always the same: it must arrive anew
            item = _upload(ctx, bucket.profile_id)
            direct = item['receipt']['directUrl']
            _linked(ctx, 'an upload with a public link', {'the short link': short, "the file's own link": direct}, item)
            with _proves(ctx, 'the upload has the short link', HAPPENED):
                ctx.expect(item['link'] == short and item['shortening']['status'] == 'shortened', 'the upload has the short link')
            _clipboard(ctx, server, 'an upload with a public link', 'the short link', {'the short link': short, "the file's own link": direct})
            _asked(ctx, server, known, direct)
            read = "python3 - <<'PY'\nimport urllib.request\nprint(len(urllib.request.urlopen(%r, timeout=10).read()))\nPY\n" % direct
            ctx.expect(ctx.shell(read)['stdout'].strip() == str(item['artifact']['bytes']), 'the original address still serves the file')

        def refused():
            """The service refuses: the upload still succeeds, with the original link."""
            known = len(server.sent())
            _refuse(ctx, 0 if ctx.spoiled else 1)
            item = _upload(ctx, bucket.profile_id)
            direct = item['receipt']['directUrl']
            _linked(ctx, 'the same while the service refuses', {'the short link': short, "the file's own link": direct}, item)
            with _proves(ctx, 'a refused link stays the original one', HAPPENED):
                ctx.expect(item['link'] == direct and item['shortening']['status'] == 'failed', 'a refused link stays the original one')
            _clipboard(ctx, server, 'the same while the service refuses', "the file's own link", {'the short link': short, "the file's own link": direct})
            _asked(ctx, server, known, direct)

        def private():
            """A signed link is private: a destination that makes them can't have a shortener, and the service never sees one."""
            signed = {**bucket.profile, 'settings': {**profile['settings'], 'linkMode': 'presigned', 'linkValidityDays': 1, 'aclMode': 'omit'}}
            try:
                scope.patch({'profiles': [{**signed, 'shortener': SHORT}]})
                saved = True
            except RecipeFailed as error:
                saved = 'config_invalid' not in str(error)
            ctx.expect(not saved, 'put.gd refuses a shortener on a destination with signed links')
            scope.patch({'profiles': [profile if ctx.spoiled else signed]})
            known = len(server.sent())
            item = _upload(ctx, bucket.profile_id)
            _linked(ctx, 'an upload to a destination with signed links', {'the short link': short, 'the signed link': item['link']}, item)
            with _proves(ctx, 'the signed link was not shortened', HAPPENED):
                ctx.expect('X-Amz-Signature=' in item['link'] and not item.get('shortening'), 'the signed link was not shortened')
            _clipboard(ctx, server, 'an upload with a signed link', 'the signed link', {'the short link': short, 'the signed link': item['link']})
            _asked(ctx, server, known)

        def nothing():
            pass

        def takes():
            _refuse(ctx, 0)
        bound('shorten', 'hotkey')
        for look, words, spoil, mend in ((hotkey, 'the clipboard has the short link', lambda: _refuse(ctx), takes),
                                         (agent, 'the clipboard has the short link', lambda: _refuse(ctx), takes)):
            _behaves(ctx, look, words, spoil, mend)
        scope.patch({'profiles': [profile], 'actions': {'desktop': {'destination': 'upload', 'profileId': bucket.profile_id, 'shortcut': CAPTURE}}})
        bound('desktop', 'capture hotkey')
        for look, words, spoil, mend in ((upload, 'the upload has the short link', lambda: _refuse(ctx), takes),
                                         (refused, 'a refused link stays the original one', nothing, takes),
                                         (private, 'the signed link was not shortened', nothing, nothing)):
            _behaves(ctx, look, words, spoil, mend)
        _all_caught(ctx)
