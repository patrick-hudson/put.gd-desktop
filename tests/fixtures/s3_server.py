#!/usr/bin/env python3
"""Offline S3 wire oracle. Fake credentials only; no AWS network access."""
import base64, hashlib, hmac, json, os, socket, threading, time, urllib.parse, uuid
import xml.etree.ElementTree as ElementTree
from xml.sax.saxutils import escape
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def _time_scale():
    # Budgets scale like tests/fixtures/Waits.h: PUTGD_TEST_TIME_SCALE, clamped to [1, 20].
    try:
        value = float(os.environ.get('PUTGD_TEST_TIME_SCALE', '1'))
    except ValueError:
        return 1.0
    return min(max(value, 1.0), 20.0) if value == value else 1.0


TIME_SCALE = _time_scale()

lock = threading.RLock()
barriers = {}
# Requests held by 'together' rules so far, since the last reset or rules.
gathered = {'arrived': 0}
state = {'events': [], 'objects': {}, 'versioning': '', 'versionless': False, 'ignoreConditions': False, 'refuseConditions': False, 'rules': [], 'sequence': 0, 'uploads': {}}
# Large bodies (multipart parts and the objects they complete) stay out of the
# JSON state so /__state remains bounded; events and versions record their digest.
blobs = {}
INLINE_BYTES = 2 * 1024 * 1024
ACCESS = 'PUTGD_SYNTHETIC_ACCESS'
SECRET = 'putgd-synthetic-secret-not-a-real-key'

def digest(data): return hashlib.sha256(data).hexdigest()
def stored(data):
    if len(data) <= INLINE_BYTES: return {'body': base64.b64encode(data).decode()}
    blobs[digest(data)] = data
    return {'body': '', 'blob': digest(data), 'size': len(data)}
def payload(value): return blobs[value['blob']] if value.get('blob') else base64.b64decode(value['body'])
def xml_reply(handler, root, body, headers=None):
    handler.respond(200, ('<?xml version="1.0" encoding="UTF-8"?><' + root + ' xmlns="http://s3.amazonaws.com/doc/2006-03-01/">' + body + '</' + root + '>').encode(), headers)
def signature(handler, body):
    try:
        auth = handler.headers['Authorization']
        parts = dict(part.strip().split('=', 1) for part in auth.split(' ', 1)[1].split(','))
        access, date, region, service, terminal = parts['Credential'].split('/')
        assert access == ACCESS and service == 's3' and terminal == 'aws4_request'
        names = parts['SignedHeaders'].split(';')
        canonical_headers = ''.join(name + ':' + ' '.join(handler.headers[name].split()) + '\n' for name in names)
        parsed = urllib.parse.urlsplit(handler.path)
        query = '&'.join(urllib.parse.quote(k, safe='-_.~') + '=' + urllib.parse.quote(v, safe='-_.~') for k, v in sorted(urllib.parse.parse_qsl(parsed.query, keep_blank_values=True)))
        payload = handler.headers['x-amz-content-sha256']
        assert payload == digest(body)
        # 'normalisePath': verify against the path encoded the way the SDK signs it, as AWS does;
        # by default the path is checked as it arrives, like Garage (#1601).
        path = urllib.parse.quote(urllib.parse.unquote(parsed.path), safe='/-_.~') if state.get('normalisePath') else parsed.path
        canonical = '\n'.join((handler.command, path, query, canonical_headers, parts['SignedHeaders'], payload))
        scope = '/'.join((date, region, service, terminal))
        to_sign = 'AWS4-HMAC-SHA256\n' + handler.headers['x-amz-date'] + '\n' + scope + '\n' + digest(canonical.encode())
        key = ('AWS4' + SECRET).encode()
        for value in (date, region, service, terminal): key = hmac.new(key, value.encode(), hashlib.sha256).digest()
        assert hmac.compare_digest(hmac.new(key, to_sign.encode(), hashlib.sha256).hexdigest(), parts['Signature'])
        return True
    except (AssertionError, KeyError, TypeError, ValueError): return False

def presigned_signature(handler):
    try:
        parsed = urllib.parse.urlsplit(handler.path)
        query = dict(urllib.parse.parse_qsl(parsed.query, keep_blank_values=True))
        signature_value = query.pop('X-Amz-Signature')
        access, date, region, service, terminal = query['X-Amz-Credential'].split('/')
        assert access == ACCESS and service == 's3' and terminal == 'aws4_request'
        assert query['X-Amz-Algorithm'] == 'AWS4-HMAC-SHA256'
        signed_at = __import__('calendar').timegm(time.strptime(query['X-Amz-Date'], '%Y%m%dT%H%M%SZ'))
        assert 1 <= int(query['X-Amz-Expires']) <= 604800
        assert signed_at <= time.time() <= signed_at + int(query['X-Amz-Expires'])
        names = query['X-Amz-SignedHeaders'].split(';')
        headers = ''.join(name + ':' + ' '.join(handler.headers[name].split()) + '\n' for name in names)
        encoded = '&'.join(urllib.parse.quote(k, safe='-_.~') + '=' + urllib.parse.quote(v, safe='-_.~') for k, v in sorted(query.items()))
        canonical = '\n'.join((handler.command, parsed.path, encoded, headers, query['X-Amz-SignedHeaders'], 'UNSIGNED-PAYLOAD'))
        scope = '/'.join((date, region, service, terminal))
        to_sign = 'AWS4-HMAC-SHA256\n' + query['X-Amz-Date'] + '\n' + scope + '\n' + digest(canonical.encode())
        key = ('AWS4' + SECRET).encode()
        for value in (date, region, service, terminal): key = hmac.new(key, value.encode(), hashlib.sha256).digest()
        return hmac.compare_digest(hmac.new(key, to_sign.encode(), hashlib.sha256).hexdigest(), signature_value)
    except (AssertionError, KeyError, TypeError, ValueError): return False

class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *_): pass
    def respond(self, code, body=b'', headers=None):
        self.send_response(code)
        for key, value in (headers or {}).items(): self.send_header(key, str(value))
        if 'Content-Length' not in (headers or {}): self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        if self.command != 'HEAD':
            try: self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError): pass
    def error(self, code, name='AccessDenied', headers=None, message='synthetic fixture'):
        # Real S3 identifies every failed request with these two headers.
        headers = {'x-amz-request-id': 'SYNTHREQ0123ABCD', 'x-amz-id-2': 'synthetic+Extended/Id2=', **(headers or {})}
        self.respond(code, ('<Error><Code>' + name + '</Code><Message>' + message + '</Message></Error>').encode(), headers)
    def do_POST(self):
        body = self.rfile.read(int(self.headers.get('Content-Length', 0)))
        with lock:
            if not self.path.startswith('/__'):
                return self.handle_wire(body)
            if self.path == '/__reset':
                state['normalisePath'] = False
                blobs.clear()
                state.update({'private': False, 'events': [], 'objects': {}, 'versioning': '', 'versioningReported': None, 'versionless': False, 'versionIgnored': False, 'ignoreConditions': False, 'refuseConditions': False, 'rules': [], 'sequence': 0, 'uploads': {}, 'putPace': None})
                state.update(json.loads(body))
                gathered['arrived'] = 0
                state['sequence'] = max([state['sequence']] + [int(v['version']) for versions in state['objects'].values() for v in versions if v['version'].isdigit()])
                self.respond(200, b'{}')
            elif self.path == '/__clear_events':
                state['events'] = []
                self.respond(200, b'{}')
            elif self.path == '/__rules':
                state['rules'] = json.loads(body)['rules']
                gathered['arrived'] = 0
                self.respond(200, b'{}')
            elif self.path == '/__tamper':
                # Make a stored multipart part differ from what the client sent.
                request = json.loads(body)
                state['uploads'][request['uploadId']]['parts'][request['part']]['etag'] = request['etag']
                self.respond(200, b'{}')
            elif self.path == '/__replace':
                # Another client writes the key now, outside any request put.gd sends.
                state['objects'][json.loads(body)['key']] = [{'version': '', 'body': base64.b64encode(b'competitor').decode(), 'metadata': {}, 'etag': '"competitor"', 'marker': False}]
                self.respond(200, b'{}')
            elif self.path == '/__release':
                barriers.setdefault(json.loads(body)['barrier'], threading.Event()).set()
                self.respond(200, b'{}')
            else: self.respond(404)
    def do_GET(self): self.handle_wire()
    def do_HEAD(self): self.handle_wire()
    def do_PUT(self): self.handle_wire()
    def do_DELETE(self): self.handle_wire()
    def paced_read(self, length, pace):
        # 'putPace': read a PUT body at 'bytesPerSecond', or stop reading it after 'stallAfter'
        # bytes for 'stallSeconds' and then drop the connection without a reply.
        data = bytearray()
        while len(data) < length:
            if 'stallAfter' in pace and len(data) >= pace['stallAfter']:
                time.sleep(pace.get('stallSeconds', 3))
                self.close_connection = True
                return None
            chunk = self.rfile.read(min(65536, length - len(data)))
            if not chunk: return None
            data += chunk
            if pace.get('bytesPerSecond'): time.sleep(len(chunk) / pace['bytesPerSecond'])
        return bytes(data)
    def handle_wire(self, body=None):
        if body is None:
            length = int(self.headers.get('Content-Length', 0))
            with lock: pace = state.get('putPace') if self.command == 'PUT' else None
            body = self.paced_read(length, pace) if pace else self.rfile.read(length)
            if body is None: return
        if self.path == '/__state':
            with lock: self.respond(200, json.dumps(state).encode())
            return
        parsed = urllib.parse.urlsplit(self.path)
        split = urllib.parse.unquote(parsed.path).lstrip('/').split('/', 1)
        bucket = split[0]
        key = split[1] if len(split) > 1 else ''
        query = urllib.parse.parse_qs(parsed.query, keep_blank_values=True)
        presigned = 'X-Amz-Signature' in query
        signed = bool(self.headers.get('Authorization')) or presigned
        # 'port': the client's port, which tells a reused connection from a new one.
        event = {'port': self.client_address[1], 'method': self.command, 'path': self.path, 'bucket': bucket, 'key': key,
                 'headers': {k.lower(): v for k,v in self.headers.items()}, 'body': base64.b64encode(body).decode() if len(body) <= INLINE_BYTES else '',
                 'bodyBytes': len(body), 'bodySha256': digest(body),
                 'signatureValid': presigned_signature(self) if presigned else signature(self, body) if signed else False}
        with lock:
            state['events'].append(event)
            rule = None
            for candidate in state['rules']:
                if candidate.get('method') == self.command and (not candidate.get('key') or candidate['key'] == key) and (not candidate.get('query') or candidate['query'] in parsed.query) and candidate.get('remaining', 1) > 0:
                    # 'after': let that many matching requests through first.
                    if candidate.get('after', 0) > 0:
                        candidate['after'] -= 1
                        continue
                    candidate['remaining'] = candidate.get('remaining', 1) - 1
                    rule = candidate
                    break
            if signed and not event['signatureValid']:
                self.error(403, 'SignatureDoesNotMatch'); return
            if rule and rule.get('together'):
                # 'together': n, hold this request, its body read, until n requests matched by
                # 'together' rules have arrived; any 'delay' then counts from there, so replies
                # come in a set order however far apart the client sent them (#1318).
                gathered['arrived'] += 1
                deadline = time.monotonic() + 10 * TIME_SCALE
                while gathered['arrived'] < rule['together'] and time.monotonic() < deadline:
                    lock.release()
                    time.sleep(0.01)
                    lock.acquire()
            if rule and rule.get('barrier'):
                barrier = barriers.setdefault(rule['barrier'], threading.Event())
                lock.release()
                # Outlasts the test's two consecutive 5 s observation waits and
                # stays below its 15 s request timeout (both scaled).
                barrier.wait(12 * TIME_SCALE)
                lock.acquire()
            if rule and rule.get('delay'):
                lock.release()
                time.sleep(rule['delay'])
                lock.acquire()
            if rule and rule.get('redirect'):
                # 'location': an absolute base, such as another host name for this server (#1699).
                self.respond(307, headers={'Location': rule.get('location', '') + self.path}); return
            if rule and rule.get('status'):
                self.error(rule['status'], rule.get('code', 'AccessDenied'), message=rule.get('message', 'synthetic fixture')); return
            # Like Backblaze B2's S3 API (#2398): 501 to a write or delete carrying If-None-Match or If-Match
            # (true), or only to those methods (a list, such as ['POST'] for CompleteMultipartUpload).
            refused = state.get('refuseConditions')
            if refused and self.command in (('PUT', 'POST', 'DELETE') if refused is True else refused) and (self.headers.get('if-none-match') or self.headers.get('if-match')):
                self.error(501, 'NotImplemented', message='A header you provided implies functionality that is not implemented'); return
            # Like Cloudflare R2 (#145): writes return a version ID, but versions cannot be addressed.
            if state['versionless'] and 'versionId' in query:
                self.error(501, 'NotImplemented'); return
            # Like Garage: writes return a version ID, and a request naming one is served as if it named none (no version header in the reply).
            if state.get('versionIgnored'): query.pop('versionId', None)
            versions = state['objects'].setdefault(key, []) if key else []
            if rule and rule.get('competitor'):
                versions.append({'version': 'competitor', 'body': base64.b64encode(b'competitor').decode(), 'metadata': {}, 'etag': '"competitor"', 'marker': False})
            current = versions[-1] if versions else None
            # An object written before versioning was on has the version ID "null", as in S3.
            selected = next((v for v in versions if (v['version'] or 'null') == query['versionId'][0]), None) if 'versionId' in query else current
            if 'uploads' in query or 'uploadId' in query:
                return self.multipart(key, query, body, versions, rule)
            if self.command == 'GET' and 'versioning' in query:
                # 'versioningReported': the status the bucket reports, when it differs from what it does.
                status = state['versioning'] if state.get('versioningReported') is None else state['versioningReported']
                xml = '<VersioningConfiguration xmlns="http://s3.amazonaws.com/doc/2006-03-01/">' + ('<Status>' + status + '</Status>' if status else '') + '</VersioningConfiguration>'
                self.respond(200, xml.encode()); return
            if self.command == 'GET' and 'versions' in query:
                # ListObjectVersions, newest first for each key, in one page.
                prefix, entries = query.get('prefix', [''])[0], ''
                for name in sorted(k for k in state['objects'] if k.startswith(prefix)):
                    for v in reversed(state['objects'][name]):
                        common = '<Key>' + escape(name) + '</Key><VersionId>' + (v['version'] or 'null') + '</VersionId>'
                        entries += ('<DeleteMarker>' + common + '</DeleteMarker>' if v.get('marker') else
                                    '<Version>' + common + '<ETag>' + escape(v['etag']) + '</ETag><Size>' + str(len(payload(v))) + '</Size></Version>')
                return xml_reply(self, 'ListVersionsResult', '<Name>' + escape(bucket) + '</Name><Prefix>' + escape(prefix) + '</Prefix><IsTruncated>false</IsTruncated>' + entries)
            if self.command in ('GET', 'HEAD'):
                if self.command == 'GET' and state.get('private') and not signed:
                    if state.get('unsignedAuthError'):
                        self.respond(400,b'<Error><Code>InvalidArgument</Code><Message>Authorization header is required</Message></Error>'); return
                    self.error(403); return
                if self.command == 'GET' and rule and 'responseBody' in rule:
                    self.respond(200, rule['responseBody'].encode()); return
                if not selected or selected.get('marker'):
                    headers = {'x-amz-delete-marker': 'true', 'x-amz-version-id': selected['version']} if selected else {}
                    self.error(404, 'NoSuchKey', headers); return
                # Like S3 and R2 (#2129): the type the object was stored with, else binary/octet-stream.
                headers = {'ETag': selected['etag'], 'Content-Length': len(payload(selected)), 'Content-Type': selected.get('contentType') or 'binary/octet-stream'}
                if selected.get('version') or 'versionId' in query: headers['x-amz-version-id'] = selected['version'] or 'null'
                for k,v in selected['metadata'].items(): headers['x-amz-meta-' + k] = v
                self.respond(200, payload(selected), headers); return
            # Like Garage and Zenko CloudServer (#1583): If-None-Match and If-Match are accepted and ignored.
            conditional = not state.get('ignoreConditions')
            if self.command == 'PUT':
                if conditional and self.headers.get('if-none-match') == '*' and current and not current.get('marker'):
                    self.error(412, 'PreconditionFailed'); return
                if conditional and self.headers.get('if-match') and (not current or current.get('marker') or current['etag'] != self.headers['if-match']):
                    self.error(412, 'PreconditionFailed'); return
                state['sequence'] += 1
                version = str(state['sequence']) if state['versioning'] == 'Enabled' else ('null' if state['versioning'] == 'Suspended' else '')
                value = {'version': version, 'body': base64.b64encode(body).decode(),
                         'metadata': {k.lower()[11:]: v for k,v in self.headers.items() if k.lower().startswith('x-amz-meta-')},
                         'etag': '"' + hashlib.md5(body).hexdigest() + '"', 'marker': False,
                         'contentType': self.headers.get('content-type', '')}
                if state['versioning'] != 'Enabled': versions[:] = [v for v in versions if v['version'] != version]
                if rule and rule.get('stripMetadata'): value['metadata'] = {}
                versions.append(value)
                headers = {'ETag': value['etag']}
                if version: headers['x-amz-version-id'] = version
                elif state['versionless'] or state.get('versionIgnored'): headers['x-amz-version-id'] = uuid.uuid4().hex
            else:
                if conditional and self.headers.get('if-match') and (not selected or selected.get('marker') or selected['etag'] != self.headers['if-match']):
                    self.error(412, 'PreconditionFailed'); return
                headers = {}
                if 'versionId' in query:
                    versions[:] = [v for v in versions if v['version'] != query['versionId'][0]]
                    headers['x-amz-version-id'] = query['versionId'][0]
                    # 'markerReply': answer as some services do when a suspended bucket's null version goes.
                    if rule and rule.get('markerReply'): headers['x-amz-delete-marker'] = 'true'
                elif state['versioning']:
                    state['sequence'] += 1
                    marker = str(state['sequence']) if state['versioning'] == 'Enabled' else 'null'
                    if marker == 'null': versions[:] = [v for v in versions if v['version'] != 'null']
                    versions.append({'version': marker, 'body': '', 'metadata': {}, 'etag': '', 'marker': True})
                    headers = {'x-amz-delete-marker': 'true', 'x-amz-version-id': marker}
                else: versions.clear()
            # 'statusAfter': the write took effect, then this error answers it (a resend's reply).
            if rule and rule.get('statusAfter'):
                self.error(rule['statusAfter'], rule.get('code', 'InternalError'), message=rule.get('message', 'synthetic fixture')); return
            if rule and rule.get('drop'):
                self.close_connection = True
                self.connection.shutdown(socket.SHUT_RDWR)
                self.connection.close()
                return
            self.respond(200 if self.command == 'PUT' else 204, headers=headers)

    def multipart(self, key, query, body, versions, rule):
        # Called with the state lock held. Mirrors S3's multipart wire contract.
        uploads = state['uploads']
        if self.command == 'POST' and 'uploads' in query:
            upload_id = 'synthetic-upload-' + uuid.uuid4().hex
            uploads[upload_id] = {'key': key, 'parts': {},
                                  'metadata': {k.lower()[11:]: v for k,v in self.headers.items() if k.lower().startswith('x-amz-meta-')},
                                  'contentType': self.headers.get('content-type', ''), 'acl': self.headers.get('x-amz-acl', ''),
                                  'storageClass': self.headers.get('x-amz-storage-class', '')}
            return xml_reply(self, 'InitiateMultipartUploadResult', '<Bucket>b</Bucket><Key>' + key + '</Key><UploadId>' + upload_id + '</UploadId>')
        upload_id = query['uploadId'][0]
        upload = uploads.get(upload_id)
        if not upload or upload['key'] != key:
            return self.error(404, 'NoSuchUpload')
        if self.command == 'PUT':
            md5 = hashlib.md5(body)
            if self.headers.get('content-md5') and self.headers['content-md5'] != base64.b64encode(md5.digest()).decode():
                return self.error(400, 'BadDigest')
            number = query['partNumber'][0]
            upload['parts'][number] = {'etag': '"' + md5.hexdigest() + '"', 'size': len(body), **stored(body)}
            if rule and rule.get('drop'):
                self.close_connection = True
                self.connection.shutdown(socket.SHUT_RDWR)
                self.connection.close()
                return
            # Real S3 identifies every response, successful or not, with these two headers.
            return self.respond(200, headers={'ETag': upload['parts'][number]['etag'], 'x-amz-request-id': 'SYNTHPART' + number.zfill(4),
                                              'x-amz-id-2': 'synthetic+Part/Id2' + number + '='})
        if self.command == 'GET':
            marker = int(query.get('part-number-marker', ['0'])[0])
            limit = int(query.get('max-parts', ['1000'])[0])
            numbers = sorted(int(n) for n in upload['parts'] if int(n) > marker)
            page, more = numbers[:limit], len(numbers) > limit
            xml = ''.join('<Part><PartNumber>%d</PartNumber><ETag>%s</ETag><Size>%d</Size></Part>' % (n, upload['parts'][str(n)]['etag'].replace('"', '&quot;'), upload['parts'][str(n)]['size']) for n in page)
            tail = '<IsTruncated>' + ('true' if more else 'false') + '</IsTruncated>' + ('<NextPartNumberMarker>%d</NextPartNumberMarker>' % page[-1] if more else '')
            return xml_reply(self, 'ListPartsResult', '<UploadId>' + upload_id + '</UploadId>' + tail + xml)
        if self.command == 'DELETE':
            del uploads[upload_id]
            return self.respond(204)
        # CompleteMultipartUpload: conditional on the key's current object.
        current = versions[-1] if versions else None
        conditional = not state.get('ignoreConditions')
        if conditional and self.headers.get('if-none-match') == '*' and current and not current.get('marker'):
            return self.error(412, 'PreconditionFailed')
        if conditional and self.headers.get('if-match') and (not current or current.get('marker') or current['etag'] != self.headers['if-match']):
            return self.error(412, 'PreconditionFailed')
        listed = [(int(p.findtext('{*}PartNumber')), p.findtext('{*}ETag')) for p in ElementTree.fromstring(body).iter('{http://s3.amazonaws.com/doc/2006-03-01/}Part')]
        if not listed or [n for n, _ in listed] != sorted(n for n, _ in listed) or any(str(n) not in upload['parts'] or upload['parts'][str(n)]['etag'] != e for n, e in listed):
            return self.error(400, 'InvalidPart')
        data = b''.join(payload(upload['parts'][str(n)]) for n, _ in listed)
        if self.headers.get('x-amz-mp-object-size') and int(self.headers['x-amz-mp-object-size']) != len(data):
            return self.error(400, 'InvalidRequest')
        composite = hashlib.md5(b''.join(bytes.fromhex(upload['parts'][str(n)]['etag'].strip('"')) for n, _ in listed)).hexdigest()
        state['sequence'] += 1
        version = str(state['sequence']) if state['versioning'] == 'Enabled' else ('null' if state['versioning'] == 'Suspended' else '')
        value = {'version': version, **stored(data), 'metadata': upload['metadata'], 'etag': '"%s-%d"' % (composite, len(listed)), 'marker': False,
                 'contentType': upload['contentType'], 'acl': upload['acl'], 'storageClass': upload['storageClass']}
        if state['versioning'] != 'Enabled': versions[:] = [v for v in versions if v['version'] != version]
        versions.append(value)
        del uploads[upload_id]
        # Published, but the answer put.gd gets is an error: as when libcurl resends a
        # completion whose first reply was lost and only the resend's refusal comes back.
        if rule and rule.get('statusAfter'):
            return self.error(rule['statusAfter'], rule.get('code', 'InternalError'), message=rule.get('message', 'synthetic fixture'))
        headers = {'x-amz-version-id': version} if version else ({'x-amz-version-id': uuid.uuid4().hex} if state['versionless'] else {})
        headers.update({'x-amz-request-id': 'SYNTHDONE0001', 'x-amz-id-2': 'synthetic+Complete/Id2='})
        return xml_reply(self, 'CompleteMultipartUploadResult', '<Key>' + key + '</Key><ETag>' + value['etag'].replace('"', '&quot;') + '</ETag>', headers)

server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
print(server.server_address[1], flush=True)
server.serve_forever()
