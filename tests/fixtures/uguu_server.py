#!/usr/bin/env python3
"""Scripted loopback stand-in for a self-hosted nokonoko/Uguu server. Synthetic data only.

It prints its port on the first line of stdout, then serves what Uguu's upload.php (the script its own upload page posts to)
and its nginx front serve:

  POST /upload.php    multipart files[]=@file. 200 {"success":true,"files":[{hash, filename,
                      url, size, dupe}]}; a refused extension (Uguu's default FILTER_EXTENSIONS)
                      415 {"success":false,"errorcode":415,"description":"Filetype not allowed"};
                      no file 400 {..."No input file(s)"}; over the size limit an nginx-style
                      413 HTML page, as client_max_body_size answers before PHP runs.
  GET  /upload.php    400 {"success":false,"errorcode":400,"description":"No input file(s)"}
                      (what Test connection asks for)
  GET  /files/<name>  a stored file. Links are http://127.0.0.1:<port>/files/<name>, as Uguu
                      answers https://<FILE_DOMAIN>/<name> with FILE_DOMAIN = example.com/files.

Control: POST /__reset, POST /__rules {rules}, POST /__limit {bytes}, GET /__state. A rule:
  {"call": "upload" | "probe", "status", "body", "remaining",
   "drop": true      close without a reply (after reading the request)
   "store": true     store the file first (with drop, status or body: a reply lost after storing)
   "stall": seconds  wait before answering}
"body" may use {url} (the link the upload would answer with) and {size}.
/__state answers {"uploads": [{name, field, filename, bytes, sha256, mime}], "stored": [names],
"requests": [method and path]}.
"""
import hashlib, json, random, socket, string, sys, threading, time
from email.parser import BytesParser
from email.policy import HTTP
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

FILTER_EXTENSIONS = {'exe', 'scr', 'com', 'vbs', 'bat', 'cmd', 'htm', 'html', 'jar', 'msi', 'apk', 'phtml', 'svg'}
ID_CHARSET = 'abcdefghijklmnopqrstuvwxyzABCDEFGHJKLMNOPQRSTUVWXYZ'
NO_FILE = {'success': False, 'errorcode': 400, 'description': 'No input file(s)'}
lock = threading.RLock()
state = {}
rules = []
limit = [128 * 1024 * 1024]


def reset():
    global state, rules
    with lock:
        state = {'uploads': [], 'requests': [], 'files': {}}
        rules = []
        limit[0] = 128 * 1024 * 1024


reset()


def rule_for(call):
    with lock:
        for rule in rules:
            if rule.get('call') == call and rule.get('remaining', 1) > 0:
                rule['remaining'] = rule.get('remaining', 1) - 1
                return dict(rule)
    return None


def parse_form(content_type, body):
    message = BytesParser(policy=HTTP).parsebytes(b'Content-Type: ' + content_type.encode() + b'\r\n\r\n' + body)
    uploads = []
    if not message.is_multipart():
        return uploads
    for part in message.iter_parts():
        name = part.get_param('name', header='content-disposition')
        filename = part.get_param('filename', header='content-disposition')
        if filename is not None:
            uploads.append({'field': name, 'filename': filename, 'bytes': part.get_payload(decode=True) or b'', 'mime': part.get_content_type()})
    return uploads


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, *args):
        pass

    def reply(self, status, body=b'', content_type='application/json; charset=UTF-8'):
        if isinstance(body, (dict, list)):
            body = json.dumps(body, indent=4)
        if isinstance(body, str):
            body = body.encode()
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Connection', 'close')
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True

    def drop(self):
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.close_connection = True

    def url(self, name):
        return 'http://127.0.0.1:%d/files/%s' % (self.server.server_address[1], name)

    def do_GET(self):
        with lock:
            state['requests'].append('GET ' + self.path)
        if self.path == '/__state':
            with lock:
                view = {'uploads': state['uploads'], 'requests': state['requests'], 'stored': sorted(state['files'])}
            return self.reply(200, view)
        if self.path == '/upload.php':
            rule = rule_for('probe')
            if rule and rule.get('stall'):
                time.sleep(rule['stall'])
            if rule and rule.get('drop'):
                return self.drop()
            if rule:
                return self.reply(rule.get('status', 200), rule.get('body', ''), rule.get('contentType', 'text/html'))
            return self.reply(400, NO_FILE)
        if self.path.startswith('/files/'):
            with lock:
                data = state['files'].get(self.path[len('/files/'):])
            if data is None:
                return self.reply(404, '<html><body>404 Not Found</body></html>', 'text/html')
            return self.reply(200, data, 'application/octet-stream')
        return self.reply(404, '<html><body>404 Not Found</body></html>', 'text/html')

    def do_POST(self):
        length = int(self.headers.get('Content-Length', '0') or 0)
        with lock:
            state['requests'].append('POST ' + self.path)
        if self.path == '/upload.php' and length > limit[0]:
            # nginx's client_max_body_size: refused before PHP sees it, as an HTML page.
            return self.reply(413, '<html><head><title>413 Request Entity Too Large</title></head><body><center><h1>413 Request Entity Too Large</h1></center><hr><center>nginx</center></body></html>', 'text/html')
        body = self.rfile.read(length) if length else b''
        if self.path == '/__reset':
            reset()
            return self.reply(200, {})
        if self.path == '/__rules':
            with lock:
                rules.extend(json.loads(body or b'{}').get('rules', []))
            return self.reply(200, {})
        if self.path == '/__limit':
            limit[0] = int(json.loads(body or b'{}').get('bytes', limit[0]))
            return self.reply(200, {})
        if self.path != '/upload.php':
            return self.reply(404, '<html><body>404 Not Found</body></html>', 'text/html')
        uploads = [u for u in parse_form(self.headers.get('Content-Type', ''), body) if u['field'] == 'files[]']
        if not uploads:
            return self.reply(400, NO_FILE)
        upload = uploads[0]
        extension = upload['filename'].rsplit('.', 1)[-1].lower() if '.' in upload['filename'] else ''
        if extension in FILTER_EXTENSIONS:
            return self.reply(415, {'success': False, 'errorcode': 415, 'description': 'Filetype not allowed'})
        rule = rule_for('upload')
        name = ''.join(random.choice(ID_CHARSET) for _ in range(8)) + ('.' + extension if extension else '')
        record = {'name': name, 'field': upload['field'], 'filename': upload['filename'], 'bytes': len(upload['bytes']),
                  'sha256': hashlib.sha256(upload['bytes']).hexdigest(), 'mime': upload['mime']}
        store = rule is None or rule.get('store', False) or ('status' not in rule and 'body' not in rule and not rule.get('drop'))
        with lock:
            state['uploads'].append(record)
            if store:
                state['files'][name] = upload['bytes']
        if rule and rule.get('stall'):
            time.sleep(rule['stall'])
        if rule and rule.get('drop'):
            return self.drop()
        success = {'success': True, 'files': [{'hash': hashlib.sha256(upload['bytes']).hexdigest()[:16], 'filename': name,
                                                'url': self.url(name), 'size': len(upload['bytes']), 'dupe': False}]}
        if rule:
            body = rule.get('body')
            if body is None:
                return self.reply(rule.get('status', 200), success)
            if isinstance(body, str):
                body = body.replace('{url}', self.url(name)).replace('{size}', str(len(upload['bytes'])))
            return self.reply(rule.get('status', 200), body, rule.get('contentType', 'application/json; charset=UTF-8'))
        return self.reply(200, success)


def main():
    server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    server.daemon_threads = True
    print(server.server_address[1], flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
