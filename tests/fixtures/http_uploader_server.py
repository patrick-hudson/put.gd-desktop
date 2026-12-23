#!/usr/bin/env python3
"""Scripted loopback receiver for the custom HTTP uploader (#1361). Synthetic data only.

It accepts an upload in any of the body types put.gd sends and answers in the form the
request path names, so one process plays every case:

  /upload/json    {"files":[{"url","thumb","delete"}],"id"}       {json:files[0].url}
  /upload/header  201 with Location and X-Delete headers           {header:Location}
  /upload/nolink  200 with nothing a template finds
  /upload/pretend  JSON whose deletion URL answers 200 and deletes nothing
  /upload/away    302 to /result/<id> on another host name
  /upload/moved-away  307 to /upload/json on another host name

The token is checked where /__reset says: {"auth": "header" | "query" | "argument" | "none"}.
A refused token is echoed in the error body, as some servers do: as offered, or as
{"echo": "percent" | "control"} says (percent-encoded, or with a control character
in the middle of it); {"php": true} writes that JSON as PHP's json_encode does.

Control: POST /__reset {auth, token, php, echo}, POST /__rules {rules}, GET /__state.
A rule: {"call": "upload" | "delete" | "file", "status", "body", "remaining",
"drop": true (close without a reply), "store": true (store first; with drop or status this is a
reply lost after the file was stored), "location" (a Location header for a status reply)}.
A "file" rule can also hold its reply: "stall": seconds before it answers, as a stalled
server does, or "barrier": a name it waits on until POST /__release {barrier} (at most 60 s;
"upload" and "shorten" rules support "barrier" too),
or answer 404 only to a request sending a cookie: "notFoundFor": "name=value". A "delete"
rule can set one: "setCookie": "name=value". A "delete" rule {"form": true} answers with a
confirmation page whose form posts to /confirm/<file id>/<token>, as XBackBone 3.8.2 does; that
POST deletes the file and answers as a "confirm" rule says ("status", "location", "cut";
"store": false deletes nothing), or 200 without one.
A "file" rule {"phased": {"before": R, "after": R}} is never used up. The link then answers a
whole 302 to /look/<phase>/<file id>, the phase being "after" once a deletion of the file has
been asked for, and that address answers as R (a "file" rule's status, body and cut; {} serves
the file) however often it is asked. A client's own resends of a cut reply get the same answer,
and the link itself is asked exactly once per look.

An upload rule can also bend the reply the way a careless or hostile server would:
  "echo": "url" | "thumb" | "delete"   that address repeats the credential the request offered
  "encoding": "raw" | "percent"        how it is repeated (default raw)
  "elsewhere": "url" | "thumb" | "delete"   that address is on another host name
                                       (this listener as "localhost")
  "cut": "length"                      the reply ends early: a Content-Length it does not fulfil
         "empty"                       the headers promise the body, and the connection closes before any of it
         "chunk"                       a chunked reply with every byte of the body but no last chunk
  "early": true                        with "status": the reply is sent before the body is
                                       read, and the connection then closes with most of
                                       the file never taken
  "drain": true                        with "early": the file is then taken whole, and the
                                       connection closes a moment later. With "cut", the
                                       short reply is already there when the client has
                                       sent its last byte
"""
import hashlib, json, os, socket, sys, threading, time, urllib.parse, uuid
from email.parser import BytesParser
from email.policy import HTTP
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

TOKEN = 'putgd-synthetic-uploader-token-not-real'
lock = threading.RLock()
barriers = {}
OTHER_HOST = 'localhost'  # the same listener under another host name


def fresh():
    return {'events': [], 'rules': [], 'auth': 'header', 'token': TOKEN, 'files': {}}


state = fresh()
blobs = {}


class TruncatedRequest(Exception):
    pass


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *_):
        pass

    def origin(self, host=None):
        # PUTGD_HTTP_FIXTURE_TRUST_HOST: addresses name the host the request was sent to, so a fault proxy in front stays in the path of
        # the file and deletion addresses too (the action-sequence fuzzer's fault mode).
        sent_to = self.headers.get('Host') if os.environ.get('PUTGD_HTTP_FIXTURE_TRUST_HOST') and not host else None
        if sent_to:
            return 'http://' + sent_to
        return 'http://%s:%d' % (host or '127.0.0.1', self.server.server_address[1])

    def reply(self, code, body=b'', content_type='application/json', headers=None):
        if isinstance(body, (dict, list)):
            body = json.dumps(body)
            if getattr(self, 'php', False):
                body = body.replace('/', '\\/')
            body = body.encode()
        elif isinstance(body, str):
            body = body.encode()
        cut = getattr(self, 'cut', None)
        chunked = cut == 'chunk'
        try:
            self.send_response(code)
            self.send_header('Content-Type', content_type)
            if chunked:
                self.send_header('Transfer-Encoding', 'chunked')
            else:
                # "length": more is promised than is sent before the connection closes.
                self.send_header('Content-Length', str(len(body) + (64 if cut == 'length' else 0)))
            for name, value in (headers or {}).items():
                self.send_header(name, value)
            self.end_headers()
            if cut == 'empty':
                self.wfile.flush()
                self.close_connection = True
                return
            if chunked:
                def chunk(data):
                    return b'%x\r\n' % len(data) + data + b'\r\n'
                half = max(1, len(body) // 2)
                # Every byte of the body is there, and the chunk that ends it is not.
                self.wfile.write(chunk(body[:half]) + chunk(body[half:] or b' '))
                self.wfile.flush()
                self.close_connection = True
                return
            self.wfile.write(body)
            if cut == 'length':
                self.wfile.flush()
                self.close_connection = True
        except (BrokenPipeError, ConnectionResetError):
            # The client gave up waiting: a late reply has nowhere to go.
            self.close_connection = True

    def drop(self):
        # An abrupt close: no status line reaches the client.
        try:
            self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b'\x01\x00\x00\x00\x00\x00\x00\x00')
            self.connection.close()
        except OSError:
            pass
        self.close_connection = True

    def rule(self, call):
        with lock:
            for rule in state['rules']:
                if rule.get('call') == call and rule.get('remaining', 1) > 0:
                    rule['remaining'] = rule.get('remaining', 1) - 1
                    return rule
        return {}

    def early(self):
        """An upload rule that answers before the body arrives, or None."""
        with lock:
            rule = next((r for r in state['rules'] if r.get('call') == 'upload' and r.get('early') and r.get('remaining', 1) > 0), None)
            if rule is None:
                return None
            rule['remaining'] = rule.get('remaining', 1) - 1

        def answer():
            self.record('upload', {'early': True})
            self.cut = rule.get('cut')
            self.reply(rule['status'], rule.get('body', {'error': 'synthetic early failure'}))
            self.wfile.flush()
            if rule.get('drain'):
                # The reply is under way while the file still arrives. All of the file is
                # taken, so the client finishes sending with the reply already waiting,
                # and the connection ends only after it has had time to read that reply.
                self.body()
                time.sleep(0.5)
            else:
                # The client has the whole reply before this side goes away, unread body and all.
                time.sleep(1.0)
            self.close_connection = True
        return answer

    def body(self):
        length = int(self.headers.get('Content-Length') or 0)
        data = b''
        while len(data) < length:
            chunk = self.rfile.read(min(65536, length - len(data)))
            if not chunk:
                # PUTGD_HTTP_FIXTURE_STRICT_BODY: the connection ended inside the body (a reset, a cut by the fault proxy). A real server never
                # answers a request it did not receive whole; this one must not store a half body and answer 200 either.
                if os.environ.get('PUTGD_HTTP_FIXTURE_STRICT_BODY'):
                    raise TruncatedRequest()
                break
            data += chunk
        return data

    def record(self, call, extra=None):
        parsed = urllib.parse.urlsplit(self.path)
        kept = {k.lower(): v for k, v in self.headers.items() if k.lower() in ('authorization', 'content-type', 'content-length', 'accept-encoding', 'user-agent', 'host') or k.lower().startswith('x-')}
        event = {'call': call, 'method': self.command, 'path': parsed.path, 'query': dict(urllib.parse.parse_qsl(parsed.query, keep_blank_values=True)), 'headers': kept}
        event.update(extra or {})
        with lock:
            state['events'].append(event)
        return event

    def phased(self):
        with lock:
            return next((r['phased'] for r in state['rules'] if r.get('call') == 'file' and 'phased' in r), None)

    def serve(self, file_id, rule):
        # A request for a stored file, answered as its "file" rule says.
        if rule.get('stall'):
            time.sleep(rule['stall'])
        if rule.get('barrier'):
            with lock:
                barrier = barriers.setdefault(rule['barrier'], threading.Event())
            barrier.wait(60)
        # "notFoundFor": the file is gone only for a visitor sending that cookie.
        if rule.get('notFoundFor') and rule['notFoundFor'] in (self.headers.get('Cookie') or ''):
            return self.reply(404, {'error': 'no such file'})
        # A "file" rule may cut its reply short (the file's own, or a "status" reply
        # with its "body"), as an upload rule does.
        self.cut = rule.get('cut')
        if rule.get('status'):
            return self.reply(rule['status'], rule.get('body', ''), headers={'Location': rule['location']} if rule.get('location') else None)
        with lock:
            entry = state['files'].get(file_id)
        if not entry or entry.get('deleted'):
            return self.reply(404, {'error': 'no such file'})
        return self.reply(200, blobs[file_id], entry['type'] or 'application/octet-stream')

    def do_GET(self):
        self.php, self.cut = False, None  # one connection serves several requests
        parsed = urllib.parse.urlsplit(self.path)
        parts = parsed.path.strip('/').split('/')
        if parsed.path == '/rest/v3/short-urls':
            self.record('check-shortener')
            if self.headers.get('X-Api-Key') != TOKEN:
                return self.reply(401, {})
            return self.reply(200, {'shortUrls': {}})
        if parsed.path == '/__state':
            with lock:
                return self.reply(200, state)
        if parts[0] == 'upload':
            return self.upload(b'')
        if parts[0] == 'f' and len(parts) >= 2:
            self.record('file')
            phased = self.phased()
            if phased is not None:
                with lock:
                    deleted = any(e['call'] == 'delete' and e['path'].split('/')[2:3] == [parts[1]] for e in state['events'])
                return self.reply(302, '', 'text/plain', {'Location': '%s/look/%s/%s' % (self.origin(), 'after' if deleted else 'before', parts[1])})
            return self.serve(parts[1], self.rule('file'))
        if parts[0] == 'look' and len(parts) == 3:
            self.record('look', {'phase': parts[1]})
            return self.serve(parts[2], (self.phased() or {}).get(parts[1], {}))
        if parts[0] == 'result' and len(parts) == 2:
            self.record('result')
            with lock:
                entry = state['files'].get(parts[1])
            if not entry:
                return self.reply(404, {'error': 'no such upload'})
            return self.reply(200, self.links(parts[1]))
        if parts[0] == 'pretend' and len(parts) == 3:
            self.record('delete', {'deleteKind': parts[0]})
            return self.reply(200, {'deleted': True})
        if parts[0] == 'delete' and len(parts) == 3:
            self.record('delete')
            rule = self.rule('delete')
            if rule.get('form'):
                return self.reply(200, '<html><body><form method="post" action="/confirm/%s/%s">'
                                  '<input type="hidden" name="confirm" value="1"><button>Delete</button></form></body></html>'
                                  % (parts[1], parts[2]), 'text/html')
            with lock:
                entry = state['files'].get(parts[1])
                valid = bool(entry) and entry['deleteToken'] == parts[2] and not entry.get('deleted')
                if valid and (not rule or rule.get('store')):
                    entry['deleted'] = True
            if rule.get('drop'):
                return self.drop()
            headers = {'Location': rule['location']} if rule.get('location') else {}
            if rule.get('setCookie'):
                headers['Set-Cookie'] = rule['setCookie'] + '; Path=/'
            if rule.get('status'):
                return self.reply(rule['status'], rule.get('body', ''), headers=headers)
            return self.reply(200, {'deleted': True}, headers=headers) if valid else self.reply(404, {'error': 'no such file'}, headers=headers)
        self.reply(404, {'error': 'unknown path'})

    def do_DELETE(self):
        if self.path == '/api/v2/links/5d8f0097-c731-4eb6-8204-1afd033a46ab' and self.headers.get('X-Api-Key') == TOKEN:
            self.record('delete-kutt')
            rule = self.rule('delete-kutt')
            return self.reply(rule.get('status', 200), rule.get('body', '<html>Sign in</html>'))
        if self.path == '/rest/v3/short-urls/tiny' and self.headers.get('X-Api-Key') == TOKEN:
            self.record('delete-short-link')
            if self.rule('delete-short-link').get('drop'):
                return self.drop()
            self.send_response(204)
            self.end_headers()
            return
        self.reply(404, {})

    def do_POST(self):
        self.php, self.cut = False, None
        if self.path == '/__reset':
            options = json.loads(self.body() or b'{}')
            with lock:
                state.clear()
                state.update(fresh())
                state.update({k: options[k] for k in ('auth', 'token', 'php', 'echo') if k in options})
                blobs.clear()
            return self.reply(200, {})
        if self.path == '/__rules':
            with lock:
                state['rules'] = json.loads(self.body())['rules']
            return self.reply(200, {})
        if self.path == '/__release':
            name = json.loads(self.body())['barrier']
            with lock:
                barriers.setdefault(name, threading.Event()).set()
            return self.reply(200, {})
        if self.path == '/api/v2/links' and self.headers.get('X-Api-Key') == TOKEN:
            value = json.loads(self.body())
            if value.get('reuse') is not False:
                return self.reply(400, {})
            return self.reply(201, {'link': self.origin() + '/sample', 'id': '5d8f0097-c731-4eb6-8204-1afd033a46ab'})
        if self.path == '/rest/v3/short-urls':
            value = json.loads(self.body())
            if self.headers.get('X-Api-Key') != TOKEN:
                return self.reply(401, {})
            self.record('shorten', {'target': value['longUrl']})
            rule = self.rule('shorten')
            if rule.get('barrier'):
                with lock:
                    barrier = barriers.setdefault(rule['barrier'], threading.Event())
                barrier.wait(15)
            self.cut = rule.get('cut')
            return self.reply(rule.get('status', 201), {'shortUrl': self.origin() + '/' + rule.get('path', 'tiny'), 'shortCode': rule.get('path', 'tiny')})
        if self.path.startswith('/upload/'):
            early = self.early()
            if early:
                return early()
            return self.upload(self.body())
        if self.path.startswith('/confirm/'):
            self.body()
            parts = self.path.strip('/').split('/')
            self.record('confirm')
            rule = self.rule('confirm')
            with lock:
                entry = state['files'].get(parts[1]) if len(parts) == 3 else None
                if entry and entry['deleteToken'] == parts[2] and not entry.get('deleted') and rule.get('store', True):
                    entry['deleted'] = True
            headers = {'Location': rule['location']} if rule.get('location') else {}
            self.cut = rule.get('cut')
            return self.reply(rule.get('status', 200), rule.get('body', ''), headers=headers)
        # Read the body first: left on a kept-alive connection, it would be parsed as the
        # start of the next request (which then fails as an unsupported method, 501).
        self.body()
        self.reply(404, {'error': 'unknown path'})

    do_PUT = do_POST
    do_PATCH = do_POST

    def links(self, file_id):
        entry = state['files'][file_id]
        base = self.origin()
        # The deletion address a style hands out: direct, or one that deletes nothing.
        kind = entry.get('deleteKind', 'delete')
        return {'id': file_id, 'files': [{'url': '%s/f/%s/%s' % (base, file_id, urllib.parse.quote(entry['name'])),
                                          'thumb': '%s/f/%s/thumb' % (base, file_id),
                                          'delete': '%s/%s/%s/%s' % (base, kind, file_id, entry['deleteToken'])}]}

    def upload(self, data):
        parsed = urllib.parse.urlsplit(self.path)
        style = parsed.path.strip('/').split('/')[1] if '/' in parsed.path.strip('/') else 'json'
        query = dict(urllib.parse.parse_qsl(parsed.query, keep_blank_values=True))
        content_type = self.headers.get('Content-Type', '')
        fields, name, content, file_type, kind = {}, '', data, content_type, 'binary'
        if content_type.startswith('multipart/form-data'):
            kind = 'multipart'
            message = BytesParser(policy=HTTP).parsebytes(b'Content-Type: ' + content_type.encode() + b'\r\n\r\n' + data)
            content = None
            for part in message.iter_parts():
                field = part.get_param('name', header='content-disposition')
                if part.get_filename() is not None:
                    name, content, file_type = part.get_filename(), part.get_payload(decode=True), part.get_content_type()
                    fields['__file_field'] = field
                else:
                    fields[field] = part.get_payload(decode=True).decode()
            if content is None:
                content, name = fields.get('content', '').encode(), fields.get('name', '')
        elif content_type.startswith('application/x-www-form-urlencoded'):
            kind = 'form'
            fields = dict(urllib.parse.parse_qsl(data.decode(), keep_blank_values=True))
            content, name = fields.get('content', '').encode(), fields.get('name', '')
        elif content_type.startswith('application/json'):
            kind = 'json'
            try:
                fields = json.loads(data)
            except ValueError:
                return self.reply(400, {'error': 'body is not JSON'})
            content, name = str(fields.get('content', '')).encode(), str(fields.get('name', ''))
        elif self.command == 'GET':
            kind = 'none'
            content, name = query.get('content', '').encode(), query.get('name', '')
        else:
            name = query.get('name', '')
        with lock:
            auth, token = state['auth'], state['token']
        offered = {'header': self.headers.get('Authorization', ''), 'query': query.get('key', ''), 'argument': str(fields.get('key', '')), 'none': ''}[auth]
        event = self.record('upload', {'style': style, 'kind': kind, 'fields': {k: v for k, v in fields.items() if isinstance(v, str)}, 'fileName': name,
                                       'fileBytes': len(content), 'fileType': file_type, 'sha256': hashlib.sha256(content).hexdigest()})
        if auth != 'none' and offered not in (token, 'Bearer ' + token):
            event['refused'] = True
            with lock:
                self.php = bool(state.get('php'))
                echoed = urllib.parse.quote(offered, safe='') if state.get('echo') == 'percent' else offered
                if state.get('echo') == 'control':
                    middle = len(offered) // 2
                    echoed = offered[:middle] + '\x01' + offered[middle:]
            return self.reply(401, {'error': 'token %s is not valid' % echoed})
        # This redirect asks for the request again on another host: nothing is stored here.
        if style == 'moved-away':
            target = '%s/upload/json%s' % (self.origin(OTHER_HOST), ('?' + parsed.query) if parsed.query else '')
            return self.reply(307, '', 'text/plain', {'Location': target})
        rule = self.rule('upload')
        if rule.get('barrier'):
            with lock:
                barrier = barriers.setdefault(rule['barrier'], threading.Event())
            barrier.wait(60)
        if rule and not rule.get('store') and (rule.get('drop') or rule.get('status')):
            if rule.get('drop'):
                return self.drop()
            return self.reply(rule['status'], rule.get('body', {'error': 'synthetic failure'}), rule.get('type', 'application/json'))
        file_id = uuid.uuid4().hex[:12]
        with lock:
            blobs[file_id] = content
            state['files'][file_id] = {'name': name or 'file', 'type': file_type, 'bytes': len(content), 'sha256': hashlib.sha256(content).hexdigest(),
                                       'deleteToken': uuid.uuid4().hex, 'deleted': False,
                                       'deleteKind': 'pretend' if style == 'pretend' else 'delete'}
            links = self.links(file_id)
        event['stored'] = file_id
        first = links['files'][0]
        credential = offered[len('Bearer '):] if offered.startswith('Bearer ') else offered
        if rule.get('elsewhere') in first:
            first[rule['elsewhere']] = first[rule['elsewhere']].replace(self.origin(), self.origin(OTHER_HOST), 1)
        if rule.get('echo') in first:
            first[rule['echo']] += '?key=' + (urllib.parse.quote(credential, safe='') if rule.get('encoding') == 'percent' else credential)
        self.cut = rule.get('cut')
        if rule.get('drop'):
            return self.drop()
        if rule.get('status'):
            return self.reply(rule['status'], rule.get('body', {'error': 'synthetic failure'}), rule.get('type', 'application/json'))
        if style in ('json', 'pretend'):
            return self.reply(200, links)
        if style == 'header':
            return self.reply(201, '', 'text/plain', {'Location': first['url'], 'X-Delete': first['delete']})
        if style == 'nolink':
            return self.reply(200, {'ok': True})
        if style == 'away':
            return self.reply(302, '', 'text/plain', {'Location': '%s/result/%s' % (self.origin(OTHER_HOST), file_id)})
        return self.reply(404, {'error': 'unknown reply style'})


def main():
    server = ThreadingHTTPServer(('127.0.0.1', int(os.environ.get('PUTGD_HTTP_FIXTURE_PORT', '0'))), Handler)
    server.daemon_threads = True
    handle_error = server.handle_error
    server.handle_error = lambda request, client_address: None if isinstance(sys.exc_info()[1], TruncatedRequest) else handle_error(request, client_address)
    sys.stdout.write('%d\n' % server.server_address[1])
    sys.stdout.flush()
    server.serve_forever()


if __name__ == '__main__':
    main()
