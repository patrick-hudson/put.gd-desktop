"""Settings of a destination: change one by hand, upload a file and look at what the storage server was asked.

The server runs on this computer. A red run puts each old value back behind the page, one after the other, so that change has no effect.
"""
from __future__ import annotations

from copy import deepcopy
import json
import time
from urllib.parse import parse_qs, urlsplit

from tools.lab.surface_driver.api import recipe
from . import destinations as page, in_turn, settings
from .destinations import _choose, _click, _edit, _frame, _saved
from .settings_effects import begin_upload, _digests, _files, _finished, _script

ASKED = '''import json, sys, urllib.request
print(urllib.request.urlopen(sys.argv[1] + '/__events', timeout=5).read().decode())
'''


# Answers no one. It notes the host name that each program asks for before anything is encrypted, one a line.
NAMES = '''import socket, sys, threading
port, log = sys.argv[1:]
first = socket.create_server(('127.0.0.1', 0))
servers = [first]
try:
    servers.append(socket.create_server(('::1', first.getsockname()[1]), family=socket.AF_INET6))
except OSError:
    pass
def name(hello):
    at = 38      # after the kind, the length, the version and 32 random bytes
    at += 1 + hello[at]
    at += 2 + int.from_bytes(hello[at:at + 2], 'big')
    at += 1 + hello[at] + 2
    while at < len(hello):
        kind, size = int.from_bytes(hello[at:at + 2], 'big'), int.from_bytes(hello[at + 2:at + 4], 'big')
        if kind == 0:
            return hello[at + 9:at + 4 + size].decode()
        at += 4 + size
    return ''
def serve(server):
    while True:
        peer = server.accept()[0]
        try:
            peer.settimeout(5)
            with peer, peer.makefile('rb') as read:
                head = read.read(5)
                hello = read.read(int.from_bytes(head[3:5], 'big'))
                if head[:1] == bytes([22]):
                    with open(log, 'a') as out:
                        out.write((name(hello) or 'no name') + chr(10))
        except (OSError, IndexError, ValueError):
            pass
for server in servers[1:]:
    threading.Thread(target=serve, args=(server,), daemon=True).start()
open(port, 'w').write(str(first.getsockname()[1]))
serve(first)
'''


def _names(ctx):
    """A second address for uploads: (its port, the host names that it was asked for so far)."""
    scope = ctx._fixture_manager.scope
    scope.launch(['python3', '-c', NAMES, scope.root + '/names-port', scope.root + '/names'], name='second address')
    read = lambda what: ctx.shell('cat ' + scope.root + '/' + what + ' 2>/dev/null')['stdout'].split()
    return int(ctx.wait(lambda: read('names-port'), 'the second address answers')[0]), lambda: read('names')


def _open(ctx, count=1):
    """The Destinations page with destinations that work, and the page's own server."""
    _, profiles = page._open(ctx, count, saved_credentials=True)
    ctx._fixture_manager.scope.initialize()
    ctx.server = ctx.fixture('loopback-s3')
    ctx.uploads = 0
    return profiles


def _asked(ctx):
    return json.loads(_script(ctx, ASKED, ctx.server.endpoint))


def _upload(ctx, identity=None, state='completed'):
    """Upload a new file. Returns its item and the request that carried it to the server."""
    ctx.uploads += 1
    before = len(_asked(ctx))
    paths = _files(ctx, 'up%d' % ctx.uploads, **{'upload%d__png' % ctx.uploads: ctx.uploads})
    ctx.wait(lambda: settings.call(ctx, 'ui.snapshot').get('operationsReady'), 'put.gd has started')
    item = _finished(ctx, begin_upload(ctx, paths=paths, **({'profileId': identity} if identity else {})), state)['items'][0]
    puts = [event for event in _asked(ctx)[before:] if event['method'] == 'PUT']
    if state == 'completed':
        ctx.expect(len(puts) == 1 and puts[0]['object'].endswith('.png'), 'the server got the file once')
        ctx.note('asked: ' + json.dumps(puts[0]))
    return item, puts[-1] if puts else None, paths[0]


def _whole(ctx, item, path):
    """The link gives back the file."""
    files, links = _digests(ctx, [path], [item['link']])
    ctx.expect(links[item['link']] == files[path], 'the link gives back the same file')


def _now(ctx, control, key, text, value=None):
    _edit(ctx, control, text)
    _saved(ctx, lambda doc: doc['profiles'][0]['settings'][key] == (text if value is None else value), key + ' is saved')


def _field(ctx, key, old, seen, shows, names=None):
    """SEEN shows that this one field of the first destination counts, with the test SHOWS. In a red run it has its OLD value behind the page."""
    profiles = deepcopy(settings.get(ctx)['document']['profiles'])
    if old is None:
        profiles[0]['settings'].pop(key, None)
    else:
        profiles[0]['settings'][key] = old
    return in_turn.setting(ctx, {'profiles': profiles}, seen, shows=shows, names=names)


@recipe('destinations.s3-bucket', 'destinations.s3-region', 'destinations.s3-prefix', timeout=420, red=in_turn.red)
@in_turn.check
@page._failure_frame
def s3_fields(ctx):
    """The next upload goes to the new bucket and folder, signed for the new region."""
    profiles = _open(ctx)
    identity, first = profiles[0]['id'], profiles[0]['settings']
    _, old, _ = _upload(ctx, identity)
    ctx.expect(old['object'].startswith('surface-fixture/campaign-') and old['region'] == 'us-east-1', 'the first upload goes to the old place')
    _now(ctx, 's3Bucket', 'bucket', 'edited-bucket')
    _now(ctx, 's3RegionChoices', 'region', 'us-west-2')
    _now(ctx, 's3ObjectPrefix', 'objectPrefix', 'typed/folder/')
    typed = {'bucket': 'edited-bucket', 'region': 'us-west-2', 'folder': 'typed/folder'}

    def right():
        """Each of the three, as yes or no: the names themselves are blanked in what a run keeps."""
        new = _upload(ctx, identity)[1]
        bucket, _, name = new['object'].partition('/')
        got = {'bucket': bucket, 'region': new['region'], 'folder': name.rpartition('/')[0]}
        in_turn.found(ctx, **{'the_' + what + '_is_the_one_typed': got[what] == typed[what] for what in typed})
        return {what: got[what] == typed[what] for what in typed}
    for key, what, name in (('bucket', 'bucket', 's3-bucket'), ('region', 'region', 's3-region'), ('objectPrefix', 'folder', 's3-prefix')):
        shows = 'the server got the upload with the new ' + what
        _field(ctx, key, first.get(key), lambda: ctx.expect(right()[what], shows), shows, ['destinations.' + name])
    _frame(ctx, 'after')
    in_turn.end(ctx)


# A server at an address of its own that hands every request on to the bucket, like a real link domain.
FRONT = """import http.server, sys
class Front(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(302)
        self.send_header('Location', sys.argv[1] + self.path.removeprefix('/files'))
        self.end_headers()
    do_HEAD = do_GET
server = http.server.ThreadingHTTPServer(('127.0.0.2', 0), Front)
print(server.server_port, flush=True)
server.serve_forever()
"""


def _front(ctx, bucket):
    scope = ctx._fixture_manager.scope
    scope.launch(['python3', '-u', '-c', FRONT, bucket], name='link-domain')
    said = lambda: ctx.shell('head -1 ' + scope.root + '/link-domain.log')['stdout'].strip()
    return 'http://127.0.0.2:%s/files' % ctx.wait(lambda: said() if said().isdigit() else None, 'the link domain answers')


@recipe('destinations.s3-public-url', timeout=240, red=in_turn.red)
@in_turn.check
@page._failure_frame
def link_domain(ctx):
    """Links start with the new link domain, and still give back the file."""
    profiles = _open(ctx)
    identity = profiles[0]['id']
    domain = _front(ctx, 'http://127.0.0.1:%d/surface-fixture' % ctx.server.port)
    ctx.expect(not _upload(ctx, identity)[0]['link'].startswith(domain), 'a link has the old domain at first')
    _now(ctx, 's3PublicUrlBase', 'publicUrlBase', domain)

    def seen():
        item, _, path = _upload(ctx, identity)
        in_turn.found(ctx, typed=domain, the_link=item['link'], the_link_starts_with_what_was_typed=item['link'].startswith(domain + '/campaign-'))
        ctx.expect(item['link'].startswith(domain + '/campaign-'), 'the link starts with the new domain')
        _whole(ctx, item, path)

    def example():
        shown = [' '.join((node.get('text') or '', node.get('name') or '')) for node in ctx.accessible({'owned': True, 'visible': True, 'objectName': 'linkExample'})]
        return len(shown) == 1 and domain + '/campaign-' in shown[0].replace('\u200b', '')

    def shows():
        try:
            ctx.wait(example, 'the link example on the page starts with the new domain')
        finally:
            in_turn.found(ctx, the_example_on_the_page_starts_with_what_was_typed=example())
    _field(ctx, 'publicUrlBase', profiles[0]['settings'].get('publicUrlBase'), seen, 'the link starts with the new domain')
    _field(ctx, 'publicUrlBase', profiles[0]['settings'].get('publicUrlBase'), shows, 'the link example on the page starts with the new domain')
    _frame(ctx, 'after')
    in_turn.end(ctx)


@recipe('destinations.s3-acl', timeout=300, red=in_turn.red)
@in_turn.check
@page._failure_frame
def acl(ctx):
    """Use bucket policy sends no access request, Request public read asks for it."""
    profiles, found = _open(ctx), []
    for index, value, sent, other in ((0, 'omit', None, 'public-read'), (1, 'public-read', 'public-read', 'omit')):
        _choose(ctx, 's3AclMode', index)
        _saved(ctx, lambda doc: doc['profiles'][0]['settings']['aclMode'] == value, 'the access request is saved as ' + value)

        shows = 'the upload asks for ' + (sent or 'no access of its own')

        def seen():
            asked = _upload(ctx, profiles[0]['id'])[1]['acl']
            found.append({'chosen': value, 'the upload asked for': asked})
            in_turn.keep(ctx, found)
            ctx.expect(asked == sent, shows)
        _field(ctx, 'aclMode', other, seen, shows)
        _frame(ctx, value)
    in_turn.end(ctx)


@recipe('destinations.b2-links', timeout=420, red=in_turn.red)
@in_turn.check
@page._failure_frame
def expiring_links(ctx):
    """A link that expires after 3 days is signed for exactly 3 days, with the keys of this destination. One that never expires has no signature."""
    from .agents import _fetch
    profiles, found = _open(ctx), []
    ctx.server.control(checksLinks=True)      # like a real storage service it refuses a link with a wrong signature
    link = lambda doc: doc['profiles'][0]['settings']

    def query():
        item, _, path = _upload(ctx, profiles[0]['id'])
        parts = parse_qs(urlsplit(item['link']).query)
        found.append({'the link is signed': bool(parts.get('X-Amz-Signature')), 'seconds until it ends': parts.get('X-Amz-Expires')})
        given = _fetch(ctx, item['link'])['status'] == 200
        found[-1]['the server gives out the file'] = given
        in_turn.keep(ctx, found)
        ctx.expect(given, 'the server accepts the link')
        _whole(ctx, item, path)
        return parts
    _choose(ctx, 'b2LinkMode', 1)
    _saved(ctx, lambda doc: link(doc).get('linkMode') == 'presigned', 'links that expire are saved')
    days = link(settings.get(ctx)['document']).get('linkValidityDays')
    _edit(ctx, 'b2LinkDays', '3')
    _saved(ctx, lambda doc: link(doc).get('linkValidityDays') == 3, 'links last 3 days')
    _field(ctx, 'linkMode', 'public', lambda: ctx.expect(bool(query().get('X-Amz-Signature')), 'the link is signed'), 'the link is signed')
    _field(ctx, 'linkValidityDays', days or 7, lambda: ctx.expect(query().get('X-Amz-Expires') == [str(3 * 86400)], 'the link ends after 3 days'), 'the link ends after 3 days')
    # Red: the server knows another secret than the one that put.gd signs with.
    in_turn.look(ctx, lambda: ctx.server.control(checksLinks=True, otherSecret='another made-up secret'), query,
                 lambda: ctx.server.control(checksLinks=True), shows='the server accepts the link')
    _frame(ctx, 'expire', None)
    _choose(ctx, 'b2LinkMode', 0)
    _saved(ctx, lambda doc: link(doc).get('linkMode', 'public') == 'public', 'links that never expire are saved')
    _field(ctx, 'linkMode', 'presigned', lambda: ctx.expect(not query(), 'the link has no end'), 'the link has no end')
    _frame(ctx, 'after', None)
    in_turn.end(ctx)


SILENT = 20     # seconds: shorter than the usual limits of this check's destination, 30 for a request and 25 for a slow connection
# For the file itself. libcurl's speed is the average of the last seconds, so a limit of 2 ends a try after 8. Three tries take 24,
# and then put.gd asks whether the file came: the server, which stores it after its silence, must not have done that yet.
SILENT_FOR_THE_FILE = 40


@recipe('destinations.advanced-connection', timeout=900, red=in_turn.red)
@in_turn.check
@page._failure_frame
def advanced_connection(ctx):
    """Endpoint, addressing, storage class, request timeout and the time limit of a slow connection show in the next upload, and Reset brings back the usual storage class and limits."""
    profiles, found = _open(ctx), []
    identity, server, first = profiles[0]['id'], ctx.server, profiles[0]['settings']
    ctx.expect(_upload(ctx, identity)[1]['storageClass'] in (None, 'STANDARD'), 'the first upload has the usual storage class')
    _click(ctx, 'advancedSettings')
    ctx.use_catalog('destinations', '62-destination-connection-expanded')
    if not page._accessible(ctx, 'customEndpoint')['states'].get('checked'):
        _click(ctx, 'customEndpoint')     # only then can the endpoint be typed
    # put.gd takes an address without encryption only as a number (127.0.0.1), and with a number the bucket can't be part of the host.
    # So this one is encrypted. No upload gets through there, but the host that put.gd asks for is seen.
    port, names = _names(ctx)
    _now(ctx, 's3Endpoint', 'endpoint', 'https://localhost:%d' % port)

    def hosts():
        before = len(names())
        _upload(ctx, identity, state=None)
        asked = sorted(set(names()[before:]))
        found.append({'the second address was asked for': asked})
        in_turn.keep(ctx, found)
        return asked
    _field(ctx, 'endpoint', first['endpoint'], lambda: ctx.expect(hosts() == ['localhost'], 'the upload goes to the new endpoint'),
           'the upload goes to the new endpoint')
    _choose(ctx, 's3Addressing', 1)
    _saved(ctx, lambda doc: doc['profiles'][0]['settings']['addressing'] == 'virtual', 'the bucket goes into the host name')
    _field(ctx, 'addressing', 'path', lambda: ctx.expect(hosts() == ['surface-fixture.localhost'], 'the bucket is in the host name'),
           'the bucket is in the host name')
    # From here on the bucket is part of the path again, at the first address.
    _choose(ctx, 's3Addressing', 0)
    _saved(ctx, lambda doc: doc['profiles'][0]['settings']['addressing'] == 'path', 'the bucket goes into the path again')
    _now(ctx, 's3Endpoint', 'endpoint', first['endpoint'])
    _now(ctx, 's3StorageClass', 'storageClass', 'STANDARD_IA')
    _frame(ctx, 'changed', '62-destination-connection-expanded')

    def stored():
        event = _upload(ctx, identity)[1]
        found.append({'storage class': event.get('storageClass')})
        in_turn.keep(ctx, found)
        ctx.expect(event.get('storageClass') == 'STANDARD_IA', 'the upload has the new storage class')
    _field(ctx, 'storageClass', first.get('storageClass'), stored, 'the upload has the new storage class')

    def reset(field, key, back, what):
        """Reset brings the usual value back. In a red run the typed one is still there."""
        typed = deepcopy(settings.get(ctx)['document']['profiles'])
        _click(ctx, 's3' + field + 'Reset')
        usual = lambda: back(settings.get(ctx)['document']['profiles'][0]['settings'].get(key))
        ctx.wait(usual, 'the usual ' + what + ' is saved')
        after = deepcopy(settings.get(ctx)['document']['profiles'])

        def back_again():
            try:
                ctx.wait(usual, 'Reset brings the usual ' + what + ' back')
            finally:
                found.append({'after Reset, the ' + what + ' is': settings.get(ctx)['document']['profiles'][0]['settings'].get(key) or "put.gd's own"})
                in_turn.keep(ctx, found)
        in_turn.look(ctx, lambda: settings.patch(ctx, {'profiles': typed}), back_again, lambda: settings.patch(ctx, {'profiles': after}),
                     shows='Reset brings the usual ' + what + ' back')
    # The request timeout counts for every request but the one that carries the file (docs/user/s3.md): put.gd asks first whether the
    # name is taken. The file itself has the other limit. put.gd sends it up to three times and then asks whether it came after all,
    # so the server stays silent for longer than that; it did get the file, and put.gd says that it doesn't know.
    # LONG is the limit of a red run: with it the server's answer comes in time.
    for field, limit, long, what, silent, seconds, when, ends in (
            ('RequestTimeoutMs', 2000, 30000, 'request timeout', 'stallReads', SILENT, 'before the file is sent', 'failed'),
            ('LowSpeedTimeSeconds', 2, 60, 'time limit of a slow connection', 'stallSeconds', SILENT_FOR_THE_FILE, 'after it got the file', 'unknown')):
        key = field[0].lower() + field[1:]
        _now(ctx, 's3' + field + 'Control', key, '2', limit)

        shows = 'with the ' + what + ' of 2 seconds the upload gives up on a server that is silent for %d, %s' % (seconds, when)
        server.control(**{silent: seconds})

        def gives_up():
            began = time.monotonic()
            item, _, _ = _upload(ctx, identity, state=None)
            took = round(time.monotonic() - began)
            found.append({'the server is silent for %d seconds, the %s is 2; the upload' % (seconds, what): item['uploadStatus'], 'seconds': took})
            in_turn.keep(ctx, found)
            ctx.expect(item['uploadStatus'] == ends and not item.get('link') and took < seconds, shows)
        _field(ctx, key, long, gives_up, shows)
        reset(field, key, lambda value: value is None or value > limit, what)
    server.control()
    time.sleep(1)       # the server ends what it still had of the uploads that put.gd gave up
    server.control(stallSeconds=SILENT)
    _upload(ctx, identity)
    server.control()
    reset('StorageClass', 'storageClass', lambda value: value in (None, 'STANDARD'), 'storage class')
    ctx.expect(_upload(ctx, identity)[1]['storageClass'] in (None, 'STANDARD'), 'the last upload has the usual storage class')
    _frame(ctx, 'after', '62-destination-connection-expanded')
    in_turn.end(ctx)


@recipe('destinations.make-default', 'confirm.make-default-untested', timeout=300, red=in_turn.red)
@in_turn.check
@page._failure_frame
def make_default(ctx):
    """Cancel keeps uploads where they went. Make default sends the next upload to this destination."""
    profiles = _open(ctx)
    page._confirmation_capture(ctx, 'confirmDestinationDefault')
    second = deepcopy(profiles[0])
    second.update(id='surface-second', label='Second destination')
    second['settings']['objectPrefix'] = 'second/'
    old = {'captureDefaults': {'destination': 'upload', 'profileId': 'surface-second'}}
    new = {'captureDefaults': {'destination': 'upload', 'profileId': profiles[0]['id']}}
    page._patch(ctx, {'profiles': [profiles[0], second], **old})
    unlock = ctx.call('setup.unlockCredentials', {'profileId': 'surface-second', 'expectedRevision': page._get(ctx)['metadata']['observedRevision']})['setupId']
    ctx.wait(lambda: ctx.call('setup.inspect', {'id': unlock})['state'] == 'completed', 'both destinations can be used')
    ctx.view('ui.show', {'view': 'destinations'})
    page._selected(ctx, 0)

    def goes(answer, place, shows):
        sent = _upload(ctx)[1]['object']
        in_turn.found(ctx, answered=answer, the_next_upload_went_to='the second destination' if sent.startswith('surface-fixture/second/') else 'the first destination')
        ctx.expect(sent.startswith('surface-fixture/' + place), shows)
    for answer, place, instead, name in (('Cancel', 'second/', new, 'confirm.make-default-untested'), ('Make default', 'campaign-', old, 'destinations.make-default')):
        _click(ctx, 'makeDefaultDestination')
        # put.gd only asks about a destination that no upload has reached yet. The red run has sent one there by now.
        if answer == 'Cancel' or not ctx.red:
            page._confirmation_frame(ctx, 'confirmDestinationDefault')
            _click(ctx, 'text:Cancel' if answer == 'Cancel' else 'confirmDiscard', window='confirmDestinationDefault')
            ctx.focus('destinations')
        if answer == 'Cancel':
            time.sleep(1)
        else:
            _saved(ctx, lambda doc: doc['captureDefaults']['profileId'] == profiles[0]['id'], 'the new default is saved')
        shows = 'after ' + answer + ' an upload goes to the ' + ('old' if answer == 'Cancel' else 'new') + ' default'
        in_turn.setting(ctx, instead, lambda: goes(answer, place, shows), shows=shows, names=[name])
        _frame(ctx, 'after-' + answer.split()[0].lower())
    in_turn.end(ctx)


def _forgotten(ctx):
    page._forget_credentials(ctx)
    ctx.wait(lambda: settings.call(ctx, 'ui.snapshot').get('operationsReady'), 'put.gd has started')


@recipe('destinations.credential-fields', 'destinations.store-credentials', timeout=420, red=in_turn.red)
@in_turn.check
@page._failure_frame
def typed_keys(ctx):
    """Typing the keys alone changes nothing: an upload is refused. After Store the server gets exactly the typed keys.
    The server refuses any others, so with swapped keys no upload works."""
    profiles = page._enter_credentials(ctx)
    page._uploads(ctx)
    identity, keys_file = profiles[0]['id'], ctx.server.credentials_file

    def store():
        _click(ctx, 'storeCredentials')
        ctx.wait(lambda: page._hint(ctx, identity).get('available'), 'the stored keys are ready')

    def store_behind(wrong):
        """Put.gd is given the made-up keys behind the page, right or swapped."""
        said = page._ask(ctx, 'setup.storeCredentials', {'profileId': identity, 'expectedRevision': settings.get(ctx)['metadata']['observedRevision']},
                         keys=keys_file, wrong=wrong)
        ctx.wait(lambda: said['ok'] and ctx.call('setup.inspect', {'id': said['setupId']})['state'] == 'completed', 'put.gd took other keys', timeout=30)

    def tried(keys):
        item, event, path = _upload(ctx, identity, state=None)
        made_with = (event or {}).get('madeWith') or dict.fromkeys(('accessKey', 'secretKey', 'sessionToken'), False)
        in_turn.found(ctx, keys=keys, the_upload=item.get('uploadStatus'), it_has_a_link=bool(item.get('link')),
                      the_server_got_the_typed_access_key_ID=made_with['accessKey'], signed_with_the_typed_secret=made_with['secretKey'],
                      with_the_typed_session_token=made_with['sessionToken'])
        return item, all(made_with.values()), path

    def refused():
        ctx.expect(not tried('only typed')[0].get('link'), 'with the keys only typed, an upload is refused')

    def the_typed():
        ctx.expect(tried('stored')[1], 'the server gets the typed access key ID, secret and session token')

    def works():
        item, _, path = tried('stored')
        ctx.expect(bool(item.get('link')), 'with the stored keys an upload works')
        _whole(ctx, item, path)
    # Red: the keys count as soon as they are typed; put.gd has them swapped; and later it has lost what was stored.
    in_turn.look(ctx, store, refused, shows='with the keys only typed, an upload is refused', names=['destinations.credential-fields'])
    if not ctx.red:
        store()
    ctx.expect(page._hint(ctx, identity).get('tokenStored') is True, 'the session token was taken too')
    _saved(ctx, lambda doc: doc['profiles'] == profiles, 'the settings file holds no key')
    in_turn.look(ctx, lambda: store_behind(True), the_typed, lambda: store_behind(False),
                 shows='the server gets the typed access key ID, secret and session token', names=['destinations.credential-fields'])
    # Before put.gd starts anew without the keys: its window is gone after that.
    _frame(ctx, 'after', '09-stored-credential-hint')
    in_turn.look(ctx, lambda: _forgotten(ctx), works, shows='with the stored keys an upload works', names=['destinations.store-credentials'])
    in_turn.end(ctx)
