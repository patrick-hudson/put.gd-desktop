"""Disposable loopback S3 subset. Synthetic objects only. It keeps no log of requests: __events tells what an
upload asked for (object, access, storage class, region, host), never a signature or a key. It does tell, as yes or no,
whether the request was made with the made-up keys in fake-input.json beside it. With the control checksKeys it
refuses a write or a delete that was not.

Not a cloud emulator or a provider acceptance oracle. The production official AWS
SDK still signs its requests and handles the responses. Tests of signatures and
service edge cases remain in tests/fixtures/s3_server.py.
"""
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import socket
import threading
import time
from urllib.parse import parse_qs, parse_qsl, quote, unquote, urlsplit
import uuid
from xml.sax.saxutils import escape


HOLD_SECONDS=600    # longer than any check that holds an upload


class Server(ThreadingHTTPServer):
    request_queue_size = 64    # put.gd sends many files at once; with the usual 5 one of them waits a second, which is its whole time to connect
    daemon_threads=True
    def __init__(self, root):
        super().__init__(('127.0.0.1',0),Handler)
        self.root=Path(root)
        self.objects={};self.uploads={};self.events=[];self.received=0;self.answers=0
        self.lock=threading.RLock()

    def control(self):
        return json.loads((self.root/'control.json').read_text())


def signature(secret,date,region,command,path,query,headers,names):
    """The signature (AWS Signature Version 4) that a request with these headers has when it is made with SECRET."""
    canonical='\n'.join((command,path,query,*(name+':'+' '.join(headers[name].split()) for name in names),'',
                         ';'.join(names),headers['x-amz-content-sha256']))
    scope='/'.join((date,region,'s3','aws4_request'))
    text='\n'.join(('AWS4-HMAC-SHA256',headers['x-amz-date'],scope,hashlib.sha256(canonical.encode()).hexdigest()))
    key=('AWS4'+secret).encode()
    for part in (*scope.split('/'),text):key=hmac.new(key,part.encode(),hashlib.sha256).digest()
    return key.hex()


class Handler(BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    timeout=300    # an idle or stuck connection doesn't keep its thread for ever
    def log_message(self,*args):pass
    def reply(self,status,body=b'',headers=None):
        self.send_response(status)
        for k,v in (headers or {}).items():self.send_header(k,str(v))
        self.send_header('Content-Length',str(len(body)))
        self.send_header('x-amz-request-id','SYNTHETIC')
        self.end_headers()
        if self.command!='HEAD':
            try:self.wfile.write(body)
            except (BrokenPipeError,ConnectionResetError):pass
    def error(self,code,name):
        self.reply(code,('<Error><Code>'+name+'</Code><Message>synthetic</Message></Error>').encode())
    def xml(self,tag,body):
        self.reply(200,('<'+tag+' xmlns="http://s3.amazonaws.com/doc/2006-03-01/">'+body+'</'+tag+'>').encode())
    def do_HEAD(self):self.wire()
    def do_GET(self):self.wire()
    def do_PUT(self):self.wire()
    def do_POST(self):self.wire()
    def do_DELETE(self):self.wire()
    def receive(self,length):
        """The body; with holdBytes the server takes that many bytes in all and then waits, at most HOLD_SECONDS."""
        parts=[];until=time.monotonic()+HOLD_SECONDS
        if 'holdBytes' in self.server.control():
            # put.gd counts what it handed to the network: with a small buffer here that is close to what arrived.
            self.connection.setsockopt(socket.SOL_SOCKET,socket.SO_RCVBUF,65536)
        while length:
            while self.server.received>=self.server.control().get('holdBytes',float('inf')) and time.monotonic()<until:time.sleep(.05)
            part=self.rfile.read(min(length,65536))
            if not part:break
            with self.server.lock:self.server.received+=len(part)
            parts.append(part);length-=len(part)
        return b''.join(parts)
    def made_with(self,parsed):
        """Which of the made-up keys this request was made with, as yes or no. Never a value."""
        try:known=json.loads((self.server.root/'fake-input.json').read_text())
        except (OSError,ValueError):known={}
        said={'accessKey':False,'secretKey':False,'sessionToken':self.headers.get('x-amz-security-token','')==known.get('sessionToken')}
        try:
            parts=dict(part.strip().split('=',1) for part in self.headers['Authorization'].split(' ',1)[1].split(','))
            access,date,region,_,_=parts['Credential'].split('/')
            said['accessKey']=access==known['accessKey']
            query='&'.join(sorted(quote(k,safe='-_.~')+'='+quote(v,safe='-_.~') for k,v in parse_qsl(parsed.query,keep_blank_values=True)))
            said['secretKey']=any(hmac.compare_digest(parts['Signature'],signature(known['secretKey'],date,region,self.command,path,query,
                                  self.headers,parts['SignedHeaders'].split(';')))
                                  for path in (parsed.path,quote(unquote(parsed.path),safe='/-_.~')))
        except (KeyError,TypeError,ValueError,AttributeError,IndexError):pass
        return said
    def signed(self,query):
        """Whether this request has any signature at all. A visitor who opens a public link has none."""
        return 'Authorization' in self.headers or 'X-Amz-Signature' in query
    def signed_link(self,parsed,secret=None):
        """Whether a signed link was made with the made-up keys, or with their access key and another SECRET."""
        try:
            known=json.loads((self.server.root/'fake-input.json').read_text())
            pairs=parse_qsl(parsed.query,keep_blank_values=True);given=dict(pairs)
            access,date,region,_,_=given['X-Amz-Credential'].split('/')
            query='&'.join(sorted(quote(k,safe='-_.~')+'='+quote(v,safe='-_.~') for k,v in pairs if k!='X-Amz-Signature'))
            headers={'host':self.headers['Host'],'x-amz-date':given['X-Amz-Date'],'x-amz-content-sha256':'UNSIGNED-PAYLOAD'}
            return access==known['accessKey'] and any(hmac.compare_digest(given['X-Amz-Signature'],signature(
                secret or known['secretKey'],date,region,self.command,path,query,headers,given['X-Amz-SignedHeaders'].split(';')))
                for path in (parsed.path,quote(unquote(parsed.path),safe='/-_.~')))
        except (OSError,KeyError,TypeError,ValueError):return False
    def wire(self):
        parsed=urlsplit(self.path);query=parse_qs(parsed.query,keep_blank_values=True)
        key=unquote(parsed.path).lstrip('/');command=self.command
        body=self.receive(int(self.headers.get('Content-Length','0')))
        if key=='__health':return self.reply(200,b'{}')
        if key=='__received':return self.reply(200,str(self.server.received).encode())
        if key=='__events':
            with self.server.lock:return self.reply(200,json.dumps(self.server.events).encode())
        ctl=self.server.control()
        if command in ('PUT','POST'):
            started=time.monotonic()
            while time.monotonic()-started<self.server.control().get('stallSeconds',0):
                time.sleep(.1)
            if ctl.get('apart'):    # files that arrive together end one after the other, this many seconds apart
                with self.server.lock:turn=self.server.answers=max(time.monotonic(),self.server.answers+ctl['apart'])
                time.sleep(max(0,turn-time.monotonic()))
            if ctl.get('failWrites'):return self.error(403,'AccessDenied')
        started=time.monotonic()
        while command=='DELETE' and self.server.control().get('stallDeletes') and time.monotonic()-started<60:
            time.sleep(.1)
        while command in ('GET','HEAD') and time.monotonic()-started<self.server.control().get('stallReads',0):
            time.sleep(.1)
        # A bucket that isn't public: a visitor with the plain link gets nothing, which counts as not given out.
        if ctl.get('onlySigned') and command in ('GET','HEAD') and '/' in key and not self.signed(query):return self.error(403,'AccessDenied')
        with self.server.lock:
            # Inside the lock: of two files that arrive together the second has to see the first.
            if command in ('PUT','POST') and 'holdsAtMost' in ctl and len(self.server.objects)>=ctl['holdsAtMost']:
                return self.error(403,'AccessDenied')
            scope=self.headers.get('Authorization','').partition('Credential=')[2].split(',')[0].split('/')
            made_with=self.made_with(parsed)
            self.server.events.append({'method':command,'bytes':len(body),'multipart':'uploadId' in query or 'uploads' in query,
                'object':key,'acl':self.headers.get('x-amz-acl'),'storageClass':self.headers.get('x-amz-storage-class'),
                'region':scope[2] if len(scope)==5 else None,'host':self.headers.get('Host'),'signed':self.signed(query),'madeWith':made_with})
            self.server.events[:]=self.server.events[-1024:]
            if ctl.get('checksKeys') and command in ('PUT','POST','DELETE') and not all(made_with.values()):
                return self.error(403,'SignatureDoesNotMatch')
            if ctl.get('checksLinks') and command=='GET' and 'X-Amz-Signature' in query and not self.signed_link(parsed,ctl.get('otherSecret')):
                return self.error(403,'SignatureDoesNotMatch')
            if 'uploads' in query and command=='POST':
                identity=uuid.uuid4().hex
                self.server.uploads[identity]={'key':key,'parts':{},'headers':self.metadata()}
                return self.xml('InitiateMultipartUploadResult','<Bucket>'+escape(key.split('/')[0])+'</Bucket><Key>'+escape(key.split('/',1)[-1])+'</Key><UploadId>'+identity+'</UploadId>')
            if 'uploads' in query and command=='GET':
                return self.xml('ListMultipartUploadsResult','<IsTruncated>false</IsTruncated>'+''.join(
                    '<Upload><Key>'+escape(upload['key'].split('/',1)[-1])+'</Key><UploadId>'+identity+'</UploadId></Upload>'
                    for identity,upload in self.server.uploads.items() if upload['key'].split('/')[0]==key))
            if 'uploadId' in query:
                identity=query['uploadId'][0];upload=self.server.uploads.get(identity)
                if not upload:return self.error(404,'NoSuchUpload')
                if command=='DELETE':
                    if ctl.get('denyAbort'):return self.error(403,'AccessDenied')
                    del self.server.uploads[identity];return self.reply(204)
                if command=='PUT':
                    if ctl.get('failParts'):return self.error(403,'AccessDenied')
                    upload['parts'][int(query['partNumber'][0])]=body
                    return self.reply(200,headers={'ETag':'"'+hashlib.md5(body).hexdigest()+'"'})
                if command=='GET':
                    return self.xml('ListPartsResult','<IsTruncated>false</IsTruncated>'+''.join('<Part><PartNumber>%d</PartNumber><ETag>"%s"</ETag><Size>%d</Size></Part>'%(n,hashlib.md5(b).hexdigest(),len(b)) for n,b in sorted(upload['parts'].items())))
                if command=='POST':
                    body=b''.join(v for k,v in sorted(upload['parts'].items()))
                    checksum=hashlib.md5(b''.join(hashlib.md5(v).digest() for n,v in sorted(upload['parts'].items()))).hexdigest()+'-'+str(len(upload['parts']))
                    headers=dict(upload['headers'],ETag='"'+checksum+'"')
                    self.server.objects[key]=(body,headers);del self.server.uploads[identity]
                    return self.xml('CompleteMultipartUploadResult','<Key>'+escape(key.split('/',1)[-1])+'</Key><ETag>"'+checksum+'"</ETag>')
            if 'versioning' in query:return self.xml('VersioningConfiguration','')
            if key and '/' not in key and command in ('HEAD','GET'):
                return self.reply(200)
            obj=self.server.objects.get(key)
            if command=='PUT':
                if self.headers.get('if-none-match')=='*' and obj:return self.error(412,'PreconditionFailed')
                self.server.objects[key]=(body,self.metadata())
                return self.reply(200,headers={'ETag':'"'+hashlib.md5(body).hexdigest()+'"'})
            if command=='DELETE':
                if ctl.get('failDeletes'):return self.error(403,'AccessDenied')
                self.server.objects.pop(key,None);return self.reply(204)
            if not obj:return self.error(404,'NoSuchKey')
            data,headers=obj
            return self.reply(200,data,dict(headers,ETag=headers.get('ETag','"'+hashlib.md5(data).hexdigest()+'"')))
    def metadata(self):
        return {k:v for k,v in self.headers.items() if k.lower().startswith('x-amz-meta-') or k.lower()=='content-type'}


if __name__=='__main__':
    import sys
    server=Server(sys.argv[1])
    (server.root/'port').write_text(str(server.server_address[1]))
    server.serve_forever()
