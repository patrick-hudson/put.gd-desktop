"""Loopback-only destination profiles and an owned blank-password collection.

Uses unique collections without changing a default alias. KDE guests use a
fixture-owned Secret Service with private storage and an exact process identity;
the desktop's KWallet is never opened or modified. So does every physical desktop.
"""
import json
from pathlib import Path

from ..api import RecipeBlocked
from .base import Fixture, on_physical_desktop, require_owned_session
from .keyring import isolated_service

# Query/return metadata only. Fake material is generated/read solely on target.
KEYRING = '''import base64,json,os,secrets
from pathlib import Path
import gi
gi.require_version('Gio','2.0')
from gi.repository import Gio,GLib
bus=Gio.bus_get_sync(Gio.BusType.SESSION,None)
SERVICE_BUS='org.freedesktop.secrets'
def call(path,iface,method,params,reply):
 return bus.call_sync(SERVICE_BUS,path,iface,method,params,GLib.VariantType(reply),Gio.DBusCallFlags.NONE,20000,None).unpack()
service='/org/freedesktop/secrets'
'''
# One item as QtKeychain writes it, in a collection of the fixture's own.
ITEM = '''
def put(collection,session,label,reference,value):
 attrs={'xdg:schema':'org.qt.keychain','user':reference,'server':'putgd','type':'base64'}
 secret=base64.b64encode(json.dumps(value,separators=(',',':')).encode())
 item,prompt=call(collection,'org.freedesktop.Secret.Collection','CreateItem',
  GLib.Variant('(a{sv}(oayays)b)',({'org.freedesktop.Secret.Item.Label':GLib.Variant('s',label),
  'org.freedesktop.Secret.Item.Attributes':GLib.Variant('a{ss}',attrs)},(session,b'',secret,'text/plain'),False)),'(oo)')
 assert prompt=='/'
'''


def fake_keyring(scope):
    ctx=scope.ctx
    require_owned_session(ctx,'fake credential collection',issue=666)
    scope.initialize()
    bus_name='org.freedesktop.secrets'
    if on_physical_desktop(ctx) or ctx.profile.get('compositor',{}).get('kind')=='kwin-script':
        bus_name=isolated_service(scope).get('bus_name',bus_name)
    program=KEYRING.replace("SERVICE_BUS='org.freedesktop.secrets'",'SERVICE_BUS='+repr(bus_name))
    label='putgd fixture '+scope.token
    reference='putgd-lab-'+str(__import__('uuid').uuid4())
    path=scope.root+'/fake-input.json'
    scope.defer('fake credential input',lambda:scope.python('from pathlib import Path\nPath('+repr(path)+').unlink(missing_ok=True)'),priority=1000,guest_only=True)
    # No default-alias mutation: QtKeychain's libsecret lookup searches the
    # unique reference in unlocked collections. Each item is explicitly owned.
    created=scope.json(program+ITEM+'''
session=call(service,'org.freedesktop.Secret.Service','OpenSession',GLib.Variant('(sv)',('plain',GLib.Variant('s',''))),'(vo)')[1]
collection=call(service,'org.gnome.keyring.InternalUnsupportedGuiltRiddenInterface','CreateWithMasterPassword',
 GLib.Variant('(a{sv}(oayays))',({'org.freedesktop.Secret.Collection.Label':GLib.Variant('s',LABEL)},(session,b'',b'','text/plain'))),'(o)')[0]
try:
 value={'accessKey':'SYNTHETIC'+secrets.token_hex(12),'secretKey':'synthetic-'+secrets.token_hex(24),'sessionToken':''}
 with open(os.open(PATH,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600),'w') as f:json.dump(value,f)
 put(collection,session,LABEL,REFERENCE,value)
except BaseException:
 call(collection,'org.freedesktop.Secret.Collection','Delete',None,'(o)')
 raise
print(json.dumps({'collection':collection,'reference':REFERENCE}))
'''.replace('LABEL',repr(label)).replace('PATH',repr(path)).replace('REFERENCE',repr(reference)))
    scope.defer('fake keyring collection',lambda:scope.python(program+'''
p=COLLECTION
label=call(p,'org.freedesktop.DBus.Properties','Get',GLib.Variant('(ss)',('org.freedesktop.Secret.Collection','Label')),'(v)')[0]
assert label==LABEL
assert call(service,'org.freedesktop.Secret.Service','ReadAlias',GLib.Variant('(s)',('default',)),'(o)')[0]!=p
prompt=call(p,'org.freedesktop.Secret.Collection','Delete',None,'(o)')[0]
assert prompt=='/'
'''.replace('COLLECTION',repr(created['collection'])).replace('LABEL',repr(label))),guest_only=True)
    def keep_as(other):
        """The same made-up keys under another reference, as if put.gd had saved them there."""
        scope.python(program+ITEM+'''
session=call(service,'org.freedesktop.Secret.Service','OpenSession',GLib.Variant('(sv)',('plain',GLib.Variant('s',''))),'(vo)')[1]
put(COLLECTION,session,LABEL,OTHER,json.loads(Path(PATH).read_text()))
'''.replace('COLLECTION',repr(created['collection'])).replace('LABEL',repr(label)).replace('OTHER',repr(other)).replace('PATH',repr(path)))
    return Fixture(reference=reference,collection=created['collection'],credentials_file=path,blank_password=True,private=True,bus_name=bus_name,keep_as=keep_as)


def loopback(scope):
    scope.ctx.fixture('app-profile')
    scope.initialize()
    scope.write(scope.root+'/control.json',b'{}')
    scope.write(scope.root+'/s3_server.py',Path(__file__).with_name('s3_server.py').read_bytes())
    process=scope.launch(['python3',scope.root+'/s3_server.py',scope.root],name='s3')
    def port():
        result=scope.ctx.shell('cat '+__import__('shlex').quote(scope.root+'/port')+' 2>/dev/null')
        return int(result['stdout']) if result['returncode']==0 and result['stdout'].strip().isdigit() else None
    port=scope.ctx.wait(port,'guest loopback S3 listener',timeout=10)
    endpoint='http://127.0.0.1:'+str(port)
    keyring=scope.ctx.fixture('fake-keyring')
    profile_id='surface-'+scope.token[:12]
    profile={'id':profile_id,'label':'Synthetic loopback S3','provider':'s3',
             'credentials':{'mode':'keychain','reference':keyring.reference},
             'settings':{'bucket':'surface-fixture','region':'us-east-1','endpoint':endpoint,
                         'objectPrefix':'campaign-'+scope.token[:12]+'/', 'storageClass':'STANDARD','aclMode':'public-read',
                         'publicUrlBase':endpoint+'/surface-fixture','addressing':'path','connectTimeoutMs':1000,
                         'requestTimeoutMs':30000,'lowSpeedBytesPerSecond':1,'lowSpeedTimeSeconds':25}}
    scope.patch({'profiles':[profile],'archive':{'keepUploads':True}})
    current=scope.ctx.call('settings.get')
    job=scope.ctx.call('setup.unlockCredentials',{'profileId':profile_id,'expectedRevision':current['metadata']['observedRevision']})['setupId']
    result=scope.ctx.wait(lambda:(s if (s:=scope.ctx.call('setup.inspect',{'id':job}))['state']!='running' else None),'fake credential unlock',timeout=30)
    if result['state']!='completed':
        # put.gd's setup errors are fixed text and stable codes, never keychain contents (#2305).
        error=result.get('error') or {}
        raise RecipeBlocked('owned fake credential collection was not accepted by QtKeychain: '
                            +str(result['state'])+' '+str(error.get('code') or 'no code')
                            +(' '+json.dumps(error['details'],sort_keys=True) if error.get('details') else '')
                            +': '+str(error.get('message') or 'no message'),issue=2305)
    return Fixture(private=True,isolated=True,loopback=True,address='127.0.0.1',port=port,endpoint=endpoint,
                   profile=profile,profile_id=profile_id,profileId=profile_id,config_path=scope.ctx.target.root+'/config/putgd/config.json',
                   credentials_file=keyring.credentials_file,keyring=keyring,process=process,
                   control=lambda **values:control(scope,**values))


def control(scope, **values):
    scope.python('''import json,os,tempfile
from pathlib import Path
p=Path(ROOT)/'control.json'
fd,name=tempfile.mkstemp(dir=p.parent,prefix='.ctl-')
with os.fdopen(fd,'w') as f:json.dump(VALUES,f)
os.replace(name,p)
'''.replace('ROOT',repr(scope.root)).replace('VALUES',repr(values)))


def saved_by_putgd(scope):
    """For scope.restart's before: at its next start put.gd takes the fixture's login for one that it saved itself.

    The fixture writes the login into its own collection, because put.gd would write it into the desktop's default one.
    Since #3769 put.gd offers Unlock only for a login in its list of saved ones. Without the file that holds the list it
    makes the list anew from the settings, as it does after an update from a version that had none."""
    data=scope._environment.get('XDG_DATA_HOME',scope.ctx.target.root+'/data')
    scope.python('from pathlib import Path\nfile=Path('+repr(data+'/putgd/destination-status.json')+').resolve()\n'
                 "assert not file.is_relative_to(Path.home()/'.local')\nfile.unlink()")


def destinations(scope, kind='s3', *, uncached=False):
    if kind=='empty':
        profile=scope.ctx.fixture('app-profile')
        scope.patch({'profiles':[],'captureDefaults':{'destination':'local','profileId':None,'publicationMode':'default'}})
        return Fixture(private=True,config_path=profile.config_path,profiles=[])
    fixture=scope.ctx.fixture('loopback-s3')
    profile=json.loads(json.dumps(fixture.profile))
    # B2/generic are configuration fixtures only; never contact their APIs.
    if kind=='b2':
        profile['provider']='backblaze-b2'
        # B2 accepts HTTPS settings only. This template has no B2/TLS service;
        # uploads remain guarded to the S3 adapter above.
        endpoint='https://127.0.0.1:'+str(fixture.port)
        profile['settings']={'apiUrl':endpoint,'bucket':'surface-fixture','objectPrefix':'campaign-'+scope.token[:12],
                             'linkMode':'public','linkValidityDays':7,'publicUrlBase':endpoint+'/surface-fixture',
                             'connectTimeoutMs':1000,'requestTimeoutMs':15000}
    def reset_cache():
        # Production credentials are session-only. Restart this private
        # resident without disturbing the actual desktop Secret Service.
        scope.restart({})
    if uncached:scope.restart({},before=lambda:saved_by_putgd(scope))
    return Fixture(fixture,profile=profile,kind=kind,configuration_only=kind=='b2',
                   reset_credentials=reset_cache,credentials_cached=not uncached)


def destination(scope):
    if scope.ctx.destination=='local':
        scope.ctx.fixture('app-profile')
        return Fixture(id='local',label='Save locally')
    if scope.ctx.destination!='s3':
        raise RecipeBlocked('recording destination adapter is local/loopback S3 only in this slice',issue=669)
    value=scope.ctx.fixture('loopback-s3')
    scope.patch({'actions':{'record':{'destination':'upload','profileId':value.profile_id}}})
    return Fixture(id=value.profile_id,label=value.profile['label'])


def locked_keyring(scope):
    """Lock only the unique synthetic collection; never change a default alias."""
    value=scope.ctx.fixture('fake-keyring')
    def lock():
        scope.python(KEYRING+'''
locked,prompt=call(service,'org.freedesktop.Secret.Service','Lock',GLib.Variant('(ao)',([COLLECTION],)),'(aoo)')
assert COLLECTION in locked and prompt=='/'
'''.replace('COLLECTION',repr(value.collection)))
    def unlock():
        scope.python(KEYRING+'''
locked=call(COLLECTION,'org.freedesktop.DBus.Properties','Get',GLib.Variant('(ss)',('org.freedesktop.Secret.Collection','Locked')),'(v)')[0]
if locked:
 unlocked,prompt=call(service,'org.freedesktop.Secret.Service','Unlock',GLib.Variant('(ao)',([COLLECTION],)),'(aoo)')
 assert prompt=='/' and COLLECTION in unlocked
'''.replace('COLLECTION',repr(value.collection)))
    scope.defer('unlock owned blank-password collection',unlock,priority=60)
    lock()
    return Fixture(value,locked=True,lock=lock,unlock=unlock)
