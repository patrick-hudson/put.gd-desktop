"""Synthetic safety/oracle checks; these do not establish desktop acceptance."""
import io
import base64
import contextlib
import hashlib
import json
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
import tempfile
from unittest.mock import Mock, patch

sys.path.insert(0,str(Path(__file__).resolve().parents[2]))
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.fixtures.base import Fixture
from tools.lab.surface_driver.fixtures.live_outcomes import (key_set_two, admit, verify_s3, reconcile_refused_s3, preflight_s3,
                                                             r2_scoped, verify_presigned, verify_r2)
from tools.lab.surface_driver.run import discover, validate_recipes
from tools.lab.surface_driver.recipes import outcomes_live
from tools.lab.surface_driver import browser


class LiveOutcomes(unittest.TestCase):
    def test_copy_link_must_replace_sentinel_even_when_auto_copy_already_matched(self):
        from tools.lab.surface_driver.fixtures import clipboard
        url = 'https://example.test/synthetic-upload'
        for clicked in (False, True):
            with self.subTest(clicked=clicked):
                selection = [url]
                files = {}
                events = []
                scope = SimpleNamespace(root='/synthetic', write=lambda p, data:files.update({p:data}))
                def own(scope, path, mime, *, name):
                    self.assertEqual(mime, 'text/plain')
                    self.assertEqual(name, 'copy-link-sentinel')
                    selection[0] = files[path].decode()
                    self.assertNotEqual(selection[0], url)
                    events.append('sentinel')
                def click(*args, **kwargs):
                    self.assertEqual(args, ('copyHistoryLink',))
                    self.assertEqual(kwargs, dict(window='history'))
                    events.append('click')
                    if clicked:
                        pending[0] = 2  # The desktop applies the copy a few reads later.
                pending = [0]
                def clipboard_text():
                    if pending[0]:
                        pending[0] -= 1
                        if not pending[0]:
                            selection[0] = url
                    return selection[0]
                def wait(predicate, what):
                    for _ in range(5):
                        if predicate():
                            return True
                    raise RecipeFailed(what)
                ctx = SimpleNamespace(click=click, wait=wait, clipboard_text=clipboard_text)
                with patch.object(clipboard, 'owner', side_effect=own), \
                        patch.object(outcomes_live.outcomes, '_history'):
                    if clicked:
                        outcomes_live._copy_history_link(ctx, scope, dict(receipt=dict(directUrl=url)))
                    else:
                        with self.assertRaisesRegex(RecipeFailed, 'UI copied exact'):
                            outcomes_live._copy_history_link(ctx, scope, dict(receipt=dict(directUrl=url)))
                self.assertEqual(events, ['sentinel', 'click'])

    def test_guest_public_get_requires_scoped_unredirected_200_and_original_bytes(self):
        client=Mock();url='https://put.gd/acceptance/tier1-live/'+'a'*32+'/capture.png'
        client.script.return_value=url
        response=Mock(status=200);response.geturl.return_value=url;response.read.return_value=b'original'
        response.__enter__=Mock(return_value=response);response.__exit__=Mock(return_value=False)
        with patch('urllib.request.urlopen',return_value=response) as request:
            self.assertTrue(browser._public_s3_digest(client,b'original')['matches'])
            self.assertFalse(browser._public_s3_digest(client,b'changed')['matches'])
            self.assertEqual(request.call_args.kwargs['timeout'],30)
            response.status=403
            with self.assertRaises(browser._TargetError):browser._public_s3_digest(client,b'original')
            response.status=200;response.geturl.return_value=url+'?redirected'
            with self.assertRaises(browser._TargetError):browser._public_s3_digest(client,b'original')
        client.script.return_value='https://put.gd/foreign/capture.png'
        with patch('urllib.request.urlopen') as request:
            with self.assertRaises(browser._TargetError):browser._public_s3_digest(client,b'original')
            request.assert_not_called()

    def test_download_list_drops_source_and_error_messages_and_restores_context(self):
        raw={'available':True,'entries':[{'target':'/tmp/capture.png','sourceUrl':'https://invalid.example/private-token',
             'error':{'result':123,'message':'https://invalid.example/private-token','becauseTargetFailed':True}}]}
        client=Mock();client.script.return_value=raw
        value=browser._firefox_downloads(client,'/dev/shm/test-downloads','capture.png')
        self.assertNotIn('private-token',repr(value))
        self.assertEqual(value['entries'][0]['error']['result'],123)
        self.assertTrue(value['entries'][0]['error']['becauseTargetFailed'])
        self.assertEqual(client.call.call_args_list[-1].args,('Marionette:SetContext',{'value':'content'}))
        client.script.side_effect=RuntimeError('synthetic API failure')
        with self.assertRaises(RuntimeError):browser._firefox_downloads(client,'/dev/shm/test-downloads','capture.png')
        self.assertEqual(client.call.call_args_list[-1].args,('Marionette:SetContext',{'value':'content'}))

    def test_completed_download_hash_uses_browser_target_and_rejects_wrong_bytes(self):
        with tempfile.TemporaryDirectory(dir='/dev/shm') as td:
            p=Path(td)/'capture.png';p.write_bytes(b'synthetic original')
            record={'entries':[{'succeeded':True,'stopped':True,'error':None,'target':str(p)}]}
            self.assertTrue(browser._completed_recipient_file(record,b'synthetic original','capture.png')['matches'])
            self.assertFalse(browser._completed_recipient_file(record,b'other original','capture.png')['matches'])
            self.assertIsNone(browser._completed_recipient_file(record,b'synthetic original','other.png'))

    def test_preview_compares_decoded_pixels_with_zero_tolerance(self):
        try:from PyQt6.QtGui import QImage
        except ImportError:self.skipTest('real Qt PNG decoder required on the builder')
        from PIL import Image
        stream=io.BytesIO();Image.new('RGBA',(2,1),(10,20,30,255)).save(stream,format='PNG')
        rgba=bytes((10,20,30,255))*2
        client=Mock()
        def result():return {'width':2,'height':1,'naturalWidth':2,'naturalHeight':1,'rgba':base64.b64encode(rgba).decode()}
        client.script.side_effect=lambda *a,**k:result()
        self.assertTrue(browser._recipient_preview_pixels(client,stream.getvalue())['matches'])
        rgba=bytes((11,20,30,255))*2
        proof=browser._recipient_preview_pixels(client,stream.getvalue())
        self.assertFalse(proof['matches']);self.assertEqual(proof['tolerance'],0)

    def test_preview_fallback_never_hides_a_proven_hash_mismatch(self):
        proof={'matches':False,'preview':{'matches':True},'downloadObservations':[{'available':True,'entries':[]}]}
        self.assertTrue(outcomes_live._preview_only_eligible(proof))
        self.assertFalse(outcomes_live._preview_only_eligible(dict(proof,sha256='0'*64)))
        self.assertFalse(outcomes_live._preview_only_eligible(dict(proof,downloadObservations=[])))
        self.assertFalse(outcomes_live._preview_only_eligible(dict(proof,preview={'matches':False})))

    def test_download_confirmation_follows_first_list_observation(self):
        with tempfile.TemporaryDirectory(dir='/dev/shm') as td:
            directory=Path(td);payload=b'synthetic original PNG';target=directory/'capture.png'
            events=[];client=Mock()
            def call(method,params=None):
                if method=='WebDriver:GetWindowHandle':return 'recipient'
                if method=='WebDriver:ElementClick':
                    events.append(params['id'])
                    if params['id']=='confirm':target.write_bytes(payload)
            client.call.side_effect=call
            client.script.side_effect=[{'element-6066-11e4-a52e-4f735466cecf':'toolbar'},
                                       {'element-6066-11e4-a52e-4f735466cecf':'confirm'}]
            def observe(*args):
                events.append('observe')
                return {'available':True,'entries':[{'succeeded':True,'stopped':True,'error':None,'target':str(target)}] if target.exists() else []}
            with patch.object(browser,'_recipient_preview_pixels',return_value={'matches':True}),patch.object(browser,'_firefox_downloads',side_effect=observe):
                result=browser._proton_recipient_download(client,dict(saved_path='/unused/capture.png',filename='capture.png'),directory,payload)
            self.assertEqual(events[:3],['toolbar','observe','confirm'])
            self.assertEqual(result['downloadObservations'][0]['entries'],[])
            self.assertTrue(result['matches']);self.assertEqual(result['sha256'],hashlib.sha256(payload).hexdigest())

    def test_scoped_missing_head_requires_404_and_rejects_root_prefix(self):
        class ServiceError(Exception):
            def __init__(self,status):self.response={'ResponseMetadata':{'HTTPStatusCode':status}}
        client=Mock();client.exceptions.ClientError=ServiceError
        ctx=SimpleNamespace(note=Mock());prefix='acceptance/tier1-live/'+'a'*32+'/'
        with self.assertRaises(RecipeBlocked):preflight_s3(ctx,client,'put.gd','putgd-tier1-unscoped/')
        client.head_object.assert_not_called()
        client.head_object.side_effect=ServiceError(404)
        preflight_s3(ctx,client,'put.gd',prefix)
        client.head_object.assert_called_once_with(Bucket='put.gd',Key=prefix+'missing-preflight.png')
        ctx.note.assert_called_once_with('s3_missing_head_404_count=1')
        client.head_object.side_effect=ServiceError(403)
        with self.assertRaises(RecipeBlocked):preflight_s3(ctx,client,'put.gd',prefix)

    def test_cloudfront_link_is_bound_to_the_exact_authenticated_key(self):
        def expect(ok,note):
            if not ok:raise RecipeFailed(note)
        client=Mock();fx=Fixture(client=client,bucket='put.gd',prefix='acceptance/tier1-live/owned/',region='us-east-1')
        data=b'synthetic png';key=fx.prefix+'capture.png'
        detail={'receipt':{'objectReference':{'key':key},'destination':{'settings':{'bucket':'put.gd'}},
                           'directUrl':'https://put.gd/'+key}}
        client.head_object.return_value={'ContentLength':len(data)}
        client.get_object.return_value={'Body':io.BytesIO(data)}
        verify_s3(SimpleNamespace(expect=expect),fx,detail,data)
        detail['receipt']['directUrl']='https://s3.us-east-1.amazonaws.com/put.gd/'+key
        with self.assertRaises(RecipeFailed):verify_s3(SimpleNamespace(expect=expect),fx,detail,data)
        detail['receipt']['directUrl']='https://put.gd/foreign/capture.png'
        with self.assertRaises(RecipeFailed):verify_s3(SimpleNamespace(expect=expect),fx,detail,data)

    def test_key_two_only_and_explicit_shared_bucket(self):
        pair='AKIA'+'A'*16+' '+'b'*40+'\n'
        first='Set 1\nAccess key ID: first-synthetic\nSecret access key: first-secret\nBucket: synthetic-bucket\nEndpoint / Region:\nAWS Region ID: us-east-2\nS3 Endpoint: https://s3.us-east-2.amazonaws.com\n\n'
        other='Backblaze B2\napplicationKey: unrelated\nCloudflare R2\nAccess key ID: r2-synthetic\nSecret access key: r2-secret\nRegion: auto\n'
        parsed=key_set_two(first+pair+other)
        self.assertEqual(parsed['credentials'],dict(accessKey='AKIA'+'A'*16,secretKey='b'*40,sessionToken=''))
        self.assertEqual(parsed['settings'],{'bucket':'synthetic-bucket','region':'us-east-2'})
        for text in (first+other, first+pair+pair+other, first+other+pair,
                     first+pair+pair.replace('b'*40,'b'*39)+other, first+pair.replace('b'*40,'b'*39)+other,
                     first.replace('AWS Region ID: us-east-2\n','')+pair+other, 'unlabelled text'):
            with self.assertRaises(RecipeBlocked):key_set_two(text)

    def test_r2_takes_only_the_bucket_scoped_key_never_the_broad_one(self):
        account='0123456789abcdef0123456789abcdef'
        broad=('Cloudflare R2\nAccess key ID: broad-expired\nSecret access key: broad-secret\n'
               'S3 API: https://'+account+'.r2.cloudflarestorage.com\n')
        scoped=('\nR2 object-scoped\nAccess key ID: '+'c'*32+'\nSecret access key: '+'d'*64+'\n'
                'R2 public URL: https://pub-0a1b2c.r2.dev\nR2 bucket: putgd-test\n')
        text='AKIA'+'A'*16+' '+'b'*40+'\n'+broad+scoped
        parsed=r2_scoped(text)
        self.assertEqual(parsed['credentials'],dict(accessKey='c'*32,secretKey='d'*64,sessionToken=''))
        self.assertEqual(parsed['settings'],dict(accountId=account,bucket='putgd-test',publicUrlBase='https://pub-0a1b2c.r2.dev'))
        for bad in (broad, text+scoped, text.replace('R2 bucket: putgd-test\n',''),
                    text.replace('R2 public URL: https://pub-0a1b2c.r2.dev\n',''),
                    text.replace(account+'.r2', 'f'*32+'.r2')+'https://'+account+'.r2.cloudflarestorage.com\n',
                    text.replace('Secret access key: '+'d'*64+'\n',''),
                    # An AWS pair under the R2 heading must never reach Cloudflare.
                    text.replace('c'*32,'AKIA'+'A'*16).replace('d'*64,'b'*40)):
            with self.subTest(bad=bad[-60:]), self.assertRaises(RecipeBlocked):
                r2_scoped(bad)

    def test_r2_public_link_is_judged_before_delete_and_only_recorded_after(self):
        data=b'synthetic r2 bytes'
        digest=hashlib.sha256(data).hexdigest()
        key='acceptance/tier1-live/'+'a'*32+'/Tier1-x.png'
        notes=[]
        def expect(ok, message):
            if not ok: raise RecipeFailed(message)
        ctx=SimpleNamespace(expect=expect, note=notes.append)
        client=Mock()
        client.exceptions.NoSuchKey=KeyError
        client.head_object.return_value={'ContentLength':len(data)}
        client.get_object.return_value={'Body':io.BytesIO(data)}
        fx=Fixture(prefix='acceptance/tier1-live/'+'a'*32+'/', bucket='putgd-test', client=client)
        detail={'receipt':{'objectReference':{'key':key},'destination':{'settings':{'bucket':'putgd-test'}},
                           'directUrl':'https://cf.ul.gy/'+key}}
        answers={'https://cf.ul.gy/'+key: dict(status=200, sha256=digest)}
        with patch('tools.lab.surface_driver.fixtures.live_outcomes._public_get', side_effect=lambda u: answers[u]):
            verify_r2(ctx, fx, detail, data, base='https://cf.ul.gy')
            with self.assertRaises(RecipeFailed):  # The link must be on the base it was published with.
                client.get_object.return_value={'Body':io.BytesIO(data)}
                verify_r2(ctx, fx, detail, data, base='https://pub-0a1b.r2.dev')
            answers['https://cf.ul.gy/'+key]=dict(status=404)
            with self.assertRaises(RecipeFailed):
                client.get_object.return_value={'Body':io.BytesIO(data)}
                verify_r2(ctx, fx, detail, data, base='https://cf.ul.gy')
            # After the delete: the origin decides; a cached 200 on the public host is only recorded.
            answers['https://cf.ul.gy/'+key]=dict(status=200, sha256=digest)
            client.get_object.side_effect=KeyError
            verify_r2(ctx, fx, detail, absent=True, base='https://cf.ul.gy')
            self.assertIn('r2_origin_absence_count=1', notes)
            self.assertTrue(any('after_delete_informational' in n and '200' in n for n in notes))
            client.get_object.side_effect=None
            client.get_object.return_value={'Body':io.BytesIO(data)}
            with self.assertRaises(RecipeFailed):
                verify_r2(ctx, fx, detail, absent=True, base='https://cf.ul.gy')

    def test_presigned_link_must_work_signed_and_be_refused_unsigned(self):
        data=b'synthetic presigned bytes'
        digest=hashlib.sha256(data).hexdigest()
        key='acceptance/tier1-live/'+'a'*32+'/x.png'
        url=('https://s3.us-east-2.amazonaws.com/put.gd/'+key+'?X-Amz-Algorithm=AWS4-HMAC-SHA256'
             '&X-Amz-Expires=86400&X-Amz-Signature=abc')
        fx=Fixture(prefix='acceptance/tier1-live/'+'a'*32+'/', bucket='put.gd')
        host='s3.us-east-2.amazonaws.com'
        receipt=lambda u: dict(directUrl=u, linkExpiresAt='x', objectReference=dict(key=key),
                               destination=dict(settings=dict(bucket='put.gd')))
        def expect(ok, message):
            if not ok: raise RecipeFailed(message)
        ctx=SimpleNamespace(expect=expect, note=lambda _text: None)
        detail=dict(receipt=receipt(url))
        answers={url: dict(status=200, sha256=digest), url.split('?')[0]: dict(status=403)}
        with patch('tools.lab.surface_driver.fixtures.live_outcomes._public_get', side_effect=lambda u: answers[u]):
            verify_presigned(ctx, fx, detail, data, host=host)
            answers[url.split('?')[0]]=dict(status=200, sha256=digest)
            with self.assertRaisesRegex(RecipeFailed, 'without the signature'):
                verify_presigned(ctx, fx, detail, data, host=host)
            answers[url.split('?')[0]]=dict(status=403)
            for broken in (url.replace('86400','604800'), url.replace('&X-Amz-Signature=abc',''),
                           'https://put.gd/'+key, url.replace(host, 's3.us-west-1.amazonaws.com'),
                           url.replace('/put.gd/', '/other-bucket/'), url.replace(key, key.replace('x.png', 'y.png')),
                           url.replace(host, '0123456789abcdef0123456789abcdef.r2.cloudflarestorage.com')):
                answers[broken]=dict(status=200, sha256=digest)
                with self.subTest(broken=broken), self.assertRaises(RecipeFailed):
                    verify_presigned(ctx, fx, dict(receipt=receipt(broken)), data, host=host)

    def test_live_rejects_boat_native_wrong_desktop_before_secret_read(self):
        for placement,host,desktop in [('boat','boat','mint-cinnamon-x11'),('native','f44','kubuntu-kde-wayland'),
                                        ('guest','d69','kubuntu-kde-wayland')]:
            ctx=SimpleNamespace(destination='s3',placement=placement,host=host,desktop=desktop,
                                target=SimpleNamespace(physical=None),profile={'guest':'unit'},_live_admitted=True)
            with self.assertRaises(RecipeBlocked):admit(ctx)

    def test_named_appimage_guests_still_require_the_desktop_lock(self):
        """Approved package/profile pairs reach the lease guard for both live providers."""
        for host, desktop, guest in (('m74', 'mint-cinnamon-x11', 'cinnamon-x11-appimage'),
                                     ('d69', 'ubuntu-gnome-wayland', 'gnome-wayland-appimage'),
                                     ('aurora-amd', 'aurora-kde-wayland', 'aurora-kde-wayland'),
                                     ('m74', 'mint-cinnamon-x11', 'cinnamon-x11'),
                                     ('d69', 'ubuntu-gnome-wayland', 'gnome-wayland'),
                                     ('k72', 'kubuntu-kde-wayland', 'kde-wayland')):
            for destination in ('s3', 'proton'):
                with self.subTest(host=host, destination=destination):
                    ctx = SimpleNamespace(destination=destination, placement='guest', host=host, desktop=desktop,
                                          package='appimage' if 'appimage' in guest or host=='aurora-amd' else 'deb',
                                          target=SimpleNamespace(physical=None, run=Path('/synthetic/run')),
                                          profile={'guest':guest}, _live_admitted=True)
                    with patch('tools.lab.lab.state', return_value={'profile':guest}), \
                         patch.dict('os.environ', PUTGD_TIER1_SESSION='synthetic-session'), \
                         patch('tools.lab.desktop_lock.Desktop', side_effect=RecipeBlocked('synthetic lock denied')) as lock:
                        with self.assertRaisesRegex(RecipeBlocked, 'synthetic lock denied'):
                            admit(ctx)
                        lock.assert_called_once()
                        self.assertEqual(lock.call_args.args[1], host)

    def test_fedora_live_is_the_rpm_guest_on_f44_only(self):
        for host, package, reason in (('f44', 'rpm', 'synthetic lock denied'),
                                      ('f44', 'deb', 'requires an approved guest package/profile'),
                                      ('d69', 'rpm', 'not on an authorized builder')):
            with self.subTest(host=host, package=package):
                ctx = SimpleNamespace(destination='s3', placement='guest', host=host, desktop='fedora-gnome-wayland',
                                      package=package, target=SimpleNamespace(physical=None, run=Path('/synthetic/run')),
                                      profile={'guest':'fedora-gnome-wayland'}, _live_admitted=True)
                with patch.dict('os.environ', PUTGD_TIER1_SESSION='synthetic-session'), \
                     patch('tools.lab.desktop_lock.Desktop', side_effect=RecipeBlocked('synthetic lock denied')):
                    with self.assertRaisesRegex(RecipeBlocked, reason):
                        admit(ctx)

    def test_budgie_and_hyprland_live_are_their_own_golden_on_their_builder(self):
        budgie, omarchy = 'fedora45-budgie', 'omarchy-hyprland-20261206'
        for host, desktop, package, actual, image, reason in (
                ('d69', 'fedora-budgie-wayland', 'rpm', 'fedora45-budgie', budgie, 'synthetic lock denied'),
                ('f44', 'fedora-budgie-wayland', 'rpm', 'fedora45-budgie', budgie, 'synthetic lock denied'),
                # Omarchy's clipboard history keeps copied links on disk: live only once a copy is seen to stay off it.
                ('m74', 'omarchy-hyprland-wayland', 'appimage', 'omarchy-hyprland', omarchy, 'synthetic lock denied'),
                ('k72', 'fedora-budgie-wayland', 'rpm', 'fedora45-budgie', budgie, 'not on an authorized builder'),
                ('d69', 'omarchy-hyprland-wayland', 'appimage', 'omarchy-hyprland', omarchy, 'not on an authorized builder'),
                ('d69', 'fedora-budgie-wayland', 'appimage', 'fedora45-budgie', budgie, 'requires an approved guest package/profile'),
                ('d69', 'fedora-budgie-wayland', 'rpm', 'omarchy-hyprland', budgie, "own lab golden"),
                # The right profile label on another image is still refused.
                ('d69', 'fedora-budgie-wayland', 'rpm', 'fedora45-budgie', 'fedora44-budgie', "own lab golden"),
                ('m74', 'omarchy-hyprland-wayland', 'appimage', 'omarchy-hyprland', 'omarchy-hyprland-20261108', "own lab golden")):
            image, off = image.split('/')[0], image.endswith('/off')
            with self.subTest(host=host, desktop=desktop, package=package, actual=actual, image=image, off=off):
                report = json.dumps(dict(historyOff=off, reason='' if off else 'a clipboard history watcher still runs'))
                ctx = SimpleNamespace(destination='s3', placement='guest', host=host, desktop=desktop, package=package,
                                      target=SimpleNamespace(physical=None, run=Path('/synthetic/run')),
                                      profile={'guest': actual}, _live_admitted=True,
                                      shell=Mock(return_value=dict(returncode=0, stdout=report)))
                state = {'profile': actual, 'golden': str(Path.home()/'work/put.gd/work/lab-images'/image/'image.qcow2')}
                with patch('tools.lab.lab.state', return_value=state), \
                     patch.dict('os.environ', PUTGD_TIER1_SESSION='synthetic-session'), \
                     patch('tools.lab.desktop_lock.Desktop', side_effect=RecipeBlocked('synthetic lock denied')):
                    with self.assertRaisesRegex(RecipeBlocked, reason):
                        admit(ctx)

    def test_omarchy_live_needs_its_clipboard_history_seen_off_after_the_lease_and_slot(self):
        # Omarchy's clipboard history stores copied links on disk: live starts only once the guest shows
        # it off, and that check (it replaces the clipboard) runs only after the lease and the exact slot.
        with tempfile.TemporaryDirectory() as home:
            run = Path(home)/'run'
            slot = Path(home)/'putgd-lab/locks/tier1-guest.lock.d'
            slot.mkdir(parents=True)
            (slot/'session').write_text('synthetic-session\n')
            (slot/'owner.json').write_text(json.dumps({'run': str(run)}))
            image = Path(home)/'work/put.gd/work/lab-images/omarchy-hyprland-20261206/image.qcow2'
            for off, reason in ((False, 'history is not verified off'), (True, 'private app root must be on guest tmpfs')):
                with self.subTest(off=off):
                    report = json.dumps(dict(historyOff=off, reason='' if off else 'a clipboard history watcher still runs'))
                    shell = Mock(side_effect=[dict(returncode=0, stdout=report), dict(returncode=0, stdout='ext4')])
                    ctx = SimpleNamespace(destination='s3', placement='guest', host='m74', desktop='omarchy-hyprland-wayland',
                                          package='appimage', profile={'guest': 'omarchy-hyprland'}, _live_admitted=True,
                                          target=SimpleNamespace(physical=None, run=run, root=str(run/'root')), shell=shell)
                    with patch('pathlib.Path.home', return_value=Path(home)), \
                         patch('tools.lab.lab.state', return_value={'profile': 'omarchy-hyprland', 'golden': str(image)}), \
                         patch.dict('os.environ', PUTGD_TIER1_SESSION='synthetic-session'), \
                         patch('tools.lab.desktop_lock.Desktop') as lock:
                        with self.assertRaisesRegex(RecipeBlocked, reason):
                            admit(ctx)
                    lock.return_value.heartbeat.assert_called_once_with('synthetic-session')
                    self.assertIn('clipboard-history.json', shell.call_args_list[0].args[0])

    def test_appimage_admission_rejects_wrong_host_profile_or_run_manifest(self):
        """Reject unsupported or misidentified AppImages before any lease or credential access."""
        for host, desktop, guest, actual in (
                ('m74', 'mint-cinnamon-x11', 'cinnamon-x11', 'cinnamon-x11'),
                ('m74', 'mint-cinnamon-x11', 'cinnamon-x11-appimage', 'cinnamon-x11'),
                ('d69', 'ubuntu-gnome-wayland', 'gnome-wayland-appimage', 'gnome-wayland'),
                ('d69', 'mint-cinnamon-x11', 'cinnamon-x11-appimage', 'cinnamon-x11-appimage'),
                ('f44', 'ubuntu-gnome-wayland', 'gnome-wayland-appimage', 'gnome-wayland-appimage'),
                ('k72', 'kubuntu-kde-wayland', 'kde-wayland', 'kde-wayland')):
            with self.subTest(host=host, guest=guest, actual=actual):
                ctx = SimpleNamespace(destination='s3', placement='guest', host=host, desktop=desktop,
                                      package='appimage', target=SimpleNamespace(physical=None, run=Path('/synthetic/run')),
                                      profile={'guest':guest}, _live_admitted=True)
                with patch('tools.lab.lab.state', return_value={'profile':actual}), \
                     patch('tools.lab.desktop_lock.Desktop') as lock:
                    with self.assertRaisesRegex(RecipeBlocked, 'requires an approved guest package/profile'):
                        admit(ctx)
                    lock.assert_not_called()

    def test_s3_oracle_rejects_foreign_key_without_network_and_closes_mismatch(self):
        def expect(ok,note):
            if not ok:raise RecipeFailed(note)
        ctx=SimpleNamespace(expect=expect)
        client=Mock();fx=Fixture(client=client,bucket='put.gd',prefix='owned/',region='us-east-1')
        detail={'receipt':{'objectReference':{'key':'foreign/object'},'destination':{'settings':{'bucket':'put.gd'}},
                           'directUrl':'https://put.gd/owned/object'}}
        with self.assertRaises(RecipeFailed):verify_s3(ctx,fx,detail,b'expected')
        client.get_object.assert_not_called();client.head_object.assert_not_called()
        detail['receipt']['objectReference']['key']='owned/object'
        client.head_object.return_value={'ContentLength':8}
        body=io.BytesIO(b'tampered');client.get_object.return_value={'Body':body}
        with self.assertRaises(RecipeFailed):verify_s3(ctx,fx,detail,b'expected')
        self.assertTrue(body.closed)

    def test_destinations_claim_only_supported_cleanup_interactions(self):
        recipes=discover('outcomes_live');validate_recipes(recipes)
        self.assertEqual(sorted(r.name for r in recipes),['outcomes_live.imgur_region_upload','outcomes_live.proton_region_upload',
                         'outcomes_live.s3_r2_region_upload','outcomes_live.s3_region_upload'])
        for r in recipes:
            self.assertEqual(len(r.destinations),1)
            self.assertIn('region.to-upload',r.interactions)
            self.assertIn('confirm.revoke-link' if r.destinations==('proton',) else 'confirm.history-delete',r.interactions)

    def test_refused_put_cannot_clear_pending_without_owned_key_and_get_404(self):
        def expect(ok,note):
            if not ok:raise RecipeFailed(note)
        class Missing(Exception):pass
        client=Mock();client.exceptions.NoSuchKey=Missing
        fx=Fixture(client=client,bucket='put.gd',prefix='owned/',pending={'remote':True})
        ctx=SimpleNamespace(expect=expect,note=Mock())
        item=dict(error={'code':'s3_permission_denied','details':{'httpStatus':403,'requestStage':'upload_put'}},
                  candidate='capture.png',objectReference={'key':'foreign/capture.png'})
        with self.assertRaises(RecipeFailed):reconcile_refused_s3(ctx,fx,{'items':[item]},{'uploadStatus':'failed'})
        client.get_object.assert_not_called();self.assertTrue(fx.pending['remote'])
        item['objectReference']['key']='owned/capture.png';client.get_object.side_effect=Missing()
        self.assertTrue(reconcile_refused_s3(ctx,fx,{'items':[item]},{'uploadStatus':'failed'}))
        self.assertFalse(fx.pending['remote']);ctx.note.assert_called_once_with('failed_upload_absence_count=1')

    def test_proton_revoke_uses_message_box_geometry_and_restores_profile(self):
        previous={'confirmAction':{'accessible':{'role':'dialog'}}}
        ctx=SimpleNamespace(destination='proton',profile={'windows':previous},click=Mock(),focus=Mock(),scroll=Mock(),
                            geometry=Mock(return_value=dict(x=0,y=0,width=1280,height=760)),accessible=Mock(return_value=[{'rect':[900,600,180,36]}]),frame=Mock(),note=Mock(),
                            wait=lambda fn,*a,**kw:fn(),call=lambda *a,**kw:{'shareStatus':'revoked','linkAvailable':False},
                            expect=lambda ok,note:self.assertTrue(ok,note))
        def observed(*args):
            spec=ctx.profile['windows']['confirmAction']
            self.assertEqual(spec['accessible'],{'role':'alert'})
            self.assertEqual(spec['title'],'^Revoke share link — put.gd$')
        with patch.object(outcomes_live.outcomes,'_history'),patch.object(outcomes_live.history,'_wait_window',side_effect=observed),patch.object(outcomes_live.history,'_confirm_button'):
            outcomes_live._cleanup(ctx,{'id':'owned-history'})
        self.assertIs(ctx.profile['windows'],previous)
        ctx.click.assert_any_call('text:Revoke link…',window='history')
        ctx.note.assert_called_once_with('revocation_count=1')

    def test_proton_cleanup_captions_are_the_catalog_text(self):
        import tomllib
        catalog=tomllib.loads((Path(__file__).resolve().parents[2]/'src/strings/en/history.toml').read_text())['history']
        self.assertEqual(outcomes_live.REVOKE_LINK,catalog['window']['revoke_link']['text'])
        self.assertEqual(outcomes_live.FINISH_SHARE_LINK,catalog['model']['finish_share_link']['text'])

    def _unfinished_link_ctx(self, finished):
        """A Proton row whose publish ended unknown (#2493): Revoke is disabled until Finish share link runs.

        FINISHED is the row after the retry settles: a link, or still none.
        """
        unfinished={'id':'owned-history','operationId':'op-1','shareOperationId':'share-1','shareStatus':'unknown',
                    'linkFinishable':True,'linkAvailable':False}
        pressed=[]
        def call(method,params=None):
            if method=='operation.inspect':return {'state':'completed'}
            if 'Revoke' in ''.join(pressed):return {'shareStatus':'revoked','linkAvailable':False}
            return finished if pressed else unfinished
        ctx=SimpleNamespace(destination='proton',profile={'windows':{}},focus=Mock(),scroll=Mock(),
                            click=Mock(side_effect=lambda control,window:pressed.append(control)),
                            geometry=Mock(return_value=dict(x=0,y=0,width=1280,height=760)),accessible=Mock(return_value=[]),
                            frame=Mock(),note=Mock(),call=Mock(side_effect=call),
                            wait=lambda fn,*a,**kw:fn() or self.fail('wait never settled: '+a[0]),
                            expect=lambda ok,note:self.assertTrue(ok,note))
        return ctx,pressed

    def test_proton_cleanup_finishes_an_unknown_share_link_then_revokes_it(self):
        ctx,pressed=self._unfinished_link_ctx({'id':'owned-history','operationId':'op-1','shareOperationId':'share-2',
                                               'shareStatus':'shared','linkFinishable':False,'linkAvailable':True})
        with patch.object(outcomes_live.outcomes,'_history'),patch.object(outcomes_live.history,'_wait_window'),\
             patch.object(outcomes_live.history,'_confirm_button') as confirm:
            outcomes_live._cleanup(ctx,{'id':'owned-history'})
        self.assertEqual(pressed,['text:Finish share link','text:Revoke link…'])
        confirm.assert_called_once_with(ctx,'confirmAction','Revoke link')
        notes=[c.args[0] for c in ctx.note.call_args_list]
        self.assertEqual(notes,['finish_share_link_count=1','finished_share_status=shared','revocation_count=1'])
        self.assertIn('history-after-finish-share-link',[c.args[0] for c in ctx.frame.call_args_list])

    def test_proton_cleanup_keeps_the_row_when_finish_share_link_makes_no_link(self):
        ctx,pressed=self._unfinished_link_ctx({'id':'owned-history','operationId':'op-1','shareOperationId':'share-2',
                                               'shareStatus':'unknown','linkFinishable':True,'linkAvailable':False})
        with patch.object(outcomes_live.outcomes,'_history'),patch.object(outcomes_live.history,'_confirm_button') as confirm,\
             self.assertRaisesRegex(AssertionError,'Finish share link made the link'):
            outcomes_live._cleanup(ctx,{'id':'owned-history'})
        # Nothing is revoked or cleared: the caller retains the guest and marks it for recovery, as before.
        self.assertEqual(pressed,['text:Finish share link'])
        confirm.assert_not_called()

    def test_retried_delete_ignores_its_stale_status_and_reports_a_new_failure(self):
        details=[{'id':'owned','remoteStatus':'unknown','deleteOperationId':'delete-1'},
                 {'id':'owned','remoteStatus':'unknown','deleteOperationId':'delete-1'},
                 {'id':'owned','remoteStatus':'failed','linkAvailable':False}]
        def wait(fn,*a,**kw):
            for _ in range(5):
                if value:=fn():return value
            raise AssertionError('wait never settled')
        def call(method,params=None):
            if method=='history.detail':return details.pop(0)
            return {}
        ctx=SimpleNamespace(destination='s3',profile={},click=Mock(),focus=Mock(),scroll=Mock(),frame=Mock(),note=Mock(),
                            geometry=Mock(return_value=dict(x=0,y=0,width=1280,height=760)),accessible=Mock(return_value=[{'rect':[900,600,180,36]}]),
                            wait=wait,call=Mock(side_effect=call),expect=lambda ok,note:self.assertTrue(ok,note))
        with patch.object(outcomes_live.outcomes,'_history'),self.assertRaisesRegex(AssertionError,'object removal'):
            outcomes_live._cleanup(ctx,{'id':'owned'})
        self.assertEqual(details,[])

    def test_settled_delete_that_did_not_remove_names_its_status_and_error_code(self):
        # #2051: every settled status other than removed/already_missing reaches the receipt, with the
        # deletion's error code and stage and never its message, link or key ID.
        error={'code':'s3_transport_unknown','message':'The secure connection to S3 failed at https://example.invalid/key?X-Amz-Credential=AKIA',
               'details':{'requestStage':'delete_object','curlCode':35,'httpStatus':-1,'elapsedMs':90}}
        for status in [s for s in outcomes_live.DELETION_SETTLED if s not in ('removed','already_missing')]:
            with self.subTest(status=status):
                details=[{'id':'owned','remoteStatus':'not_requested'},
                         {'id':'owned','remoteStatus':status,'remoteError':error,'linkAvailable':True}]
                notes=[]
                def call(method,params=None):
                    if method=='history.detail':return details.pop(0)
                    return {}
                def expect(ok,note):
                    if not ok:raise RecipeFailed(note)
                # The runner's redactor: here it drops a scheme-less host, which the step note must not bypass.
                redactor=SimpleNamespace(exception=lambda e:str(e).replace('cdn.example.invalid/key','[link]'))
                ctx=SimpleNamespace(destination='s3',profile={},click=Mock(),focus=Mock(),scroll=Mock(),frame=Mock(),note=notes.append,
                                    evidence=SimpleNamespace(redactor=redactor),
                                    geometry=Mock(return_value=dict(x=0,y=0,width=1280,height=760)),accessible=Mock(return_value=[{'rect':[900,600,180,36]}]),
                                    wait=lambda fn,*a,**kw:fn(),call=Mock(side_effect=call),expect=expect,
                                    clipboard_text=lambda:json.dumps({'targets':[{'historyId':'owned'}],'acknowledgement':'synthetic'}))
                with patch.object(outcomes_live.outcomes,'_history'),patch.object(outcomes_live.history,'_wait_window'), \
                     patch.object(outcomes_live.history,'_confirm_button'):
                    with self.assertRaises(RecipeFailed) as failed:
                        with outcomes_live._step(ctx,'expiring-link pass, History delete'):
                            outcomes_live._cleanup(ctx,{'id':'owned'})
                expected='status='+status+', error=s3_transport_unknown, stage=delete_object, curl=35, http=-1'
                self.assertEqual(notes[0],'deletion_settled='+expected)
                self.assertIn('('+expected+', removal not confirmed)',str(failed.exception))
                # The failed step names the pass and step in one note, with no "; " inside it.
                self.assertTrue(notes[1].startswith('failed_step=expiring-link pass, History delete: History confirms object removal (status='+status))
                self.assertNotIn('; ',notes[1])
                for note in notes:
                    self.assertNotIn('AKIA',note);self.assertNotIn('example.invalid',note);self.assertNotIn('secure connection',note)
                self.assertNotIn('deletion_count=1',notes)

    def test_removed_delete_adds_no_settled_note_and_one_step_note_per_failure(self):
        details=[{'id':'owned','remoteStatus':'not_requested'},{'id':'owned','remoteStatus':'removed','linkAvailable':False}]
        notes=[]
        ctx=SimpleNamespace(destination='s3',profile={},click=Mock(),focus=Mock(),scroll=Mock(),frame=Mock(),note=notes.append,
                            evidence=SimpleNamespace(redactor=SimpleNamespace(exception=str)),
                            geometry=Mock(return_value=dict(x=0,y=0,width=1280,height=760)),accessible=Mock(return_value=[{'rect':[900,600,180,36]}]),
                            wait=lambda fn,*a,**kw:fn(),call=Mock(side_effect=lambda m,p=None:details.pop(0) if m=='history.detail' else {}),
                            expect=lambda ok,note:None,
                            clipboard_text=lambda:json.dumps({'targets':[{'historyId':'owned'}],'acknowledgement':'synthetic'}))
        with patch.object(outcomes_live.outcomes,'_history'),patch.object(outcomes_live.history,'_wait_window'), \
             patch.object(outcomes_live.history,'_confirm_button'):
            outcomes_live._cleanup(ctx,{'id':'owned'})
        self.assertEqual(notes,['deletion_count=1'])
        # Nested steps: only the innermost names the failure.
        notes.clear()
        with self.assertRaises(RecipeFailed):
            with outcomes_live._step(ctx,'outer pass'):
                with outcomes_live._step(ctx,'outer pass, inner step'):
                    raise RecipeFailed('check; failed')
        self.assertEqual(notes,['failed_step=outer pass, inner step: check, failed'])
        # The note goes through the runner's redactor, as the failure itself does.
        notes.clear()
        ctx.evidence=SimpleNamespace(redactor=SimpleNamespace(exception=lambda e:'[redacted failure]'))
        with self.assertRaises(RecipeFailed):
            with outcomes_live._step(ctx,'a pass, a step'):
                raise RecipeFailed('link cdn.example.invalid/key refused')
        self.assertEqual(notes,['failed_step=a pass, a step: [redacted failure]'])

    def test_cleanup_ownership_rejects_foreign_receipts_before_any_input(self):
        def expect(ok,note):
            if not ok:raise RecipeFailed(note)
        ctx=SimpleNamespace(destination='s3',expect=expect)
        recorded=[]
        service=Fixture(profile_id='owned-profile',credential_reference='owned-reference',prefix='owned/',
                        object_key='owned/object',pending=SimpleNamespace(record_key=recorded.append))
        detail={'operationId':'owned-operation','receipt':{'destination':{'profileId':'owned-profile',
          'providerId':'s3','credentials':{'reference':'owned-reference'},'settings':{'objectPrefix':'owned/'}},
          'objectReference':{'key':'foreign/object'}}}
        with self.assertRaises(RecipeFailed):outcomes_live._owned(ctx,service,detail,'owned-operation')
        # A rejected receipt never replaces the key recorded before publishing.
        self.assertEqual(recorded,[])
        detail['receipt']['objectReference']['key']='owned/object'
        outcomes_live._owned(ctx,service,detail,'owned-operation')
        with self.assertRaises(RecipeFailed):outcomes_live._owned(ctx,service,detail,'different-operation')
        # A key under the prefix that is not the one recorded before publishing fails, after the marker follows it.
        detail['receipt']['objectReference']['key']='owned/renamed'
        with self.assertRaises(RecipeFailed):outcomes_live._owned(ctx,service,detail,'owned-operation')
        self.assertEqual(recorded[-1],'owned/renamed')

    def test_s3_caption_binding_still_refuses_foreign_prepared_target(self):
        def expect(ok,note):
            if not ok:raise RecipeFailed(note)
        ctx=SimpleNamespace(destination='s3',profile={},click=Mock(),focus=Mock(),scroll=Mock(),
                            geometry=Mock(return_value=dict(x=0,y=0,width=1280,height=760)),accessible=Mock(return_value=[{'rect':[900,600,180,36]}]),frame=Mock(),
                            call=Mock(),clipboard_text=lambda:json.dumps({'targets':[{'historyId':'foreign'}],
                                                                         'acknowledgement':'synthetic'}),expect=expect)
        with patch.object(outcomes_live.outcomes,'_history'),patch.object(outcomes_live.history,'_wait_window'),patch.object(outcomes_live.history,'_confirm_button') as confirm:
            with self.assertRaises(RecipeFailed):outcomes_live._cleanup(ctx,{'id':'owned'})
        ctx.click.assert_called_once_with('text:Delete from destination…',window='history')
        confirm.assert_not_called()

    def test_s3_delete_below_the_window_goes_through_the_rows_own_menu(self):
        # labwc: each capture of History puts its details pane back at the top, so the pane's button
        # can stay below the window; the exact row's menu then deletes, through the same confirmation.
        def expect(ok,note):
            if not ok:raise RecipeFailed(note)
        ctx=SimpleNamespace(destination='s3',profile={},click=Mock(),focus=Mock(),scroll=Mock(),
                            geometry=Mock(return_value=dict(x=0,y=0,width=1280,height=760)),accessible=Mock(return_value=[]),frame=Mock(),
                            call=Mock(),clipboard_text=lambda:json.dumps({'targets':[{'historyId':'foreign'}],
                                                                         'acknowledgement':'synthetic'}),expect=expect)
        with patch.object(outcomes_live.outcomes,'_history'),patch.object(outcomes_live.history,'_wait_window'), \
             patch.object(outcomes_live,'_delete_from_row_menu') as menu,patch.object(outcomes_live.history,'_confirm_button') as confirm:
            with self.assertRaises(RecipeFailed):outcomes_live._cleanup(ctx,{'id':'owned'})
        menu.assert_called_once_with(ctx,{'id':'owned'})
        ctx.click.assert_not_called()
        confirm.assert_not_called()  # a foreign prepared target is still refused
        # On labwc the button read itself resets the pane: the row menu deletes even when it saw the button.
        ctx.profile={'compositor':{'kind':'toplevel-pixels'}}
        ctx.accessible=Mock(return_value=[{'rect':[0,700,100,20]}])
        with patch.object(outcomes_live.outcomes,'_history'),patch.object(outcomes_live.history,'_wait_window'), \
             patch.object(outcomes_live,'_delete_from_row_menu') as menu,patch.object(outcomes_live.history,'_confirm_button'):
            with self.assertRaises(RecipeFailed):outcomes_live._cleanup(ctx,{'id':'owned'})
        menu.assert_called_once_with(ctx,{'id':'owned'})
        ctx.accessible.assert_not_called()
        ctx.click.assert_not_called()

    def test_saved_hash_cannot_read_a_foreign_file_or_symlink(self):
        def execute(code):
            output=io.StringIO()
            with contextlib.redirect_stdout(output):exec(code,{})
            return json.loads(output.getvalue())
        with tempfile.TemporaryDirectory() as td:
            root=Path(td)/'owned';root.mkdir()
            data=b'\x89PNG\r\n\x1a\nsynthetic test bytes'
            payload=root/'capture.png';payload.write_bytes(data)
            foreign=Path(td)/'foreign.png';foreign.write_bytes(data)
            link=root/'link.png';link.symlink_to(payload)
            scope=SimpleNamespace(json=execute,ctx=SimpleNamespace(target=SimpleNamespace(root=str(root))))
            self.assertEqual(outcomes_live._saved_digest(scope,str(payload)),hashlib.sha256(data).hexdigest())
            for path in (foreign,link):
                with self.assertRaises(AssertionError):outcomes_live._saved_digest(scope,str(path))

    def test_frame_transport_retries_one_timeout_and_closes_both_clients(self):
        from tools.lab.surface_driver.target import Target
        from tools.lab.surface_driver import target
        ctx=SimpleNamespace(physical=None,info={'vnc_display':20})
        first,second=Mock(),Mock()
        first.frame.side_effect=TimeoutError()
        second.frame.return_value=(1,1,b'\x00\x00\x00\x00')
        with patch.object(target.rfb,'RFB',side_effect=[first,second]) as connect:
            image=Target.capture_image.__wrapped__(ctx)
        self.assertEqual(image.size,(1,1));self.assertEqual(connect.call_count,2)
        first.close.assert_called_once();second.close.assert_called_once()

    def test_recipient_comparison_rejects_wrong_bytes_and_foreign_saved_paths(self):
        from tools.lab.surface_driver import browser
        with tempfile.TemporaryDirectory() as td:
            root=Path(td);app=root/'app';app.mkdir();state=root/'firefox';state.mkdir()
            downloads=state/'downloads';downloads.mkdir()
            saved=app/'saved.png';saved.write_bytes(b'\x89PNG\r\n\x1a\noriginal')
            foreign=root/'foreign.png';foreign.write_bytes(b'private unrelated input')
            link=app/'link.png';link.symlink_to(saved)
            (state/'transaction.json').write_text(json.dumps({'directory':str(state)}))
            client=Mock()
            def receive(*a,**kw):
                (downloads/'received.png').write_bytes(b'\x89PNG\r\n\x1a\nwrong bytes')
                return None if 'role=menu' in a[0] else {'element-6066-11e4-a52e-4f735466cecf':'synthetic-control'}
            client.script.side_effect=receive
            args=dict(directory=str(state),port=1,kind='proton',saved_path=str(saved),app_root=str(app),filename='received.png')
            observation=lambda *a,**k:{'available':True,'entries':[{'succeeded':True,'stopped':True,'error':None,'target':str(downloads/'received.png')}]}
            with patch.object(browser,'_recipient_preview_pixels',return_value={'matches':True}),patch.object(browser,'_firefox_downloads',side_effect=observation),patch.object(browser,'_Marionette',return_value=client),patch.object(browser.subprocess,'run',return_value=SimpleNamespace(stdout='tmpfs\n')):
                result=browser._target('download-digest',args)
                self.assertFalse(result['matches'])
                self.assertEqual(set(result),{'bytes','sha256','matches','preview','downloadObservations'})
                client.call.assert_any_call('WebDriver:ElementClick',{'id':'synthetic-control'})
                for path in (foreign,link):
                    (downloads/'received.png').unlink(missing_ok=True)
                    with self.assertRaises(browser._TargetError):
                        browser._target('download-digest',dict(args,saved_path=str(path)))
                client.script.side_effect=None
                for digest,matched in ((hashlib.sha256(saved.read_bytes()).hexdigest(),True),('0'*64,False)):
                    client.script.return_value={'status':200,'bytes':saved.stat().st_size,'sha256':digest}
                    with patch.object(browser,'_public_s3_digest',return_value={'status':200,'bytes':saved.stat().st_size,'sha256':digest,'matches':matched}):
                        result=browser._target('download-digest',dict(args,kind='s3'))
                    self.assertEqual(result['matches'],matched)
                client.script.return_value={'status':206,'bytes':saved.stat().st_size,'sha256':hashlib.sha256(saved.read_bytes()).hexdigest()}
                with patch.object(browser,'_public_s3_digest',return_value={'status':206,'bytes':1,'sha256':'0'*64,'matches':True}):
                    with self.assertRaises(browser._TargetError):browser._target('download-digest',dict(args,kind='s3'))



class LiveImgur(unittest.TestCase):
    """The Imgur cell says which kind of trouble it met: only a changed page is the build's red."""

    def ctx(self):
        def expect(ok, what):
            if not ok: raise RecipeFailed(what)
        def blocked(reason, issue=None): raise RecipeBlocked(reason, issue)
        def wait(predicate, what, timeout=10, interval=.2):
            for _ in range(3):
                if value := predicate(): return value
            raise RecipeFailed('timeout: '+what)
        return SimpleNamespace(expect=expect, blocked=blocked, wait=wait, note=Mock())

    def test_each_failure_code_has_its_own_reason_and_colour(self):
        from tools.lab.surface_driver.fixtures import live_outcomes as live
        cases = {'imgur_layout_changed': (RecipeFailed, live.IMGUR_PAGE_CHANGED),
                 'imgur_protocol': (RecipeFailed, live.IMGUR_PAGE_CHANGED),
                 'imgur_challenge': (RecipeBlocked, live.IMGUR_CHALLENGE),
                 'imgur_rate_limited': (RecipeBlocked, live.IMGUR_RATE_LIMITED),
                 'imgur_unreachable': (RecipeBlocked, live.IMGUR_NETWORK),
                 'imgur_upload_refused': (RecipeFailed, 'Imgur upload failed'),
                 'Not a code; rm -rf': (RecipeFailed, 'Imgur upload failed (no error code')}
        for code, (kind, reason) in cases.items():
            with self.subTest(code=code), self.assertRaises(kind) as raised:
                live.imgur_failure(self.ctx(), code, 'upload', {'httpStatus': 429, 'secret': 'x'})
            self.assertTrue(str(raised.exception).startswith(reason), str(raised.exception))
            self.assertNotIn('rm -rf', str(raised.exception))
        self.assertEqual(len({live.IMGUR_PAGE_CHANGED, *live.IMGUR_NOT_RUN}), 4)

    def test_link_must_serve_the_saved_pixels_and_then_be_gone(self):
        from tools.lab.surface_driver.fixtures import live_outcomes as live
        from PIL import Image
        def png(colour):
            out = io.BytesIO(); Image.new('RGB', (4, 3), colour).save(out, 'PNG'); return out.getvalue()
        saved, link = png((1, 2, 3)), 'https://i.imgur.com/AbCd123.png'
        with patch.object(live, 'imgur_link_state', return_value=(200, 'image/png', png((1, 2, 3)), '')):
            live.verify_imgur(self.ctx(), link, saved)
        for answer, kind in (((200, 'image/png', png((1, 2, 4)), ''), RecipeFailed),
                             ((200, 'text/html', b'<html>', ''), RecipeFailed),
                             ((429, '', None, ''), RecipeBlocked), ((0, '', None, ''), RecipeBlocked)):
            with self.subTest(answer=answer[:2]), patch.object(live, 'imgur_link_state', return_value=answer), \
                    self.assertRaises(kind):
                live.verify_imgur(self.ctx(), link, saved)
        for answer, gone in (((302, '', None, 'https://i.imgur.com/removed.png'), True), ((404, '', None, ''), True),
                             ((302, '', None, 'https://imgur.com/AbCd123'), False), ((200, 'image/png', b'', ''), False)):
            with self.subTest(gone=answer), patch.object(live, 'imgur_link_state', return_value=answer):
                self.assertEqual(live.imgur_gone(link), gone)
                if gone: live.verify_imgur(self.ctx(), link, absent=True)
                else:
                    with self.assertRaises(RecipeFailed): live.verify_imgur(self.ctx(), link, absent=True)
        for bad in ('https://imgur.com/AbCd123', 'http://i.imgur.com/AbCd123.png', 'https://i.imgur.com/a/AbCd123.png'):
            with self.subTest(bad=bad), self.assertRaises(RecipeFailed):
                live.imgur_check(self.ctx(), {'receipt': {'directUrl': bad}})
        self.assertEqual(live.imgur_check(self.ctx(), {'receipt': {'directUrl': link}}), (link, 'imgur/AbCd123.png'))


if __name__=='__main__':unittest.main()
