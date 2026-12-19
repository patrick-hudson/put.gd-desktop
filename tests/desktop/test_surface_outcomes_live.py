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
    def test_revoke_in_half_height_history_tile_stops_inside_inspector(self):
        box = dict(x=806, y=471, width=773, height=408, pid=95397)
        button = {'name': outcomes_live.REVOKE_LINK, 'role': 'push button'}
        # The first scroll passes Revoke. Its top is now four pixels above
        # the layered pane and the whole button is above the split pane.
        panes = [dict(role='DESKTOP_FRAME', rect=[0, 0, 800, 600]),
                 dict(role='layered pane', rect=[806, 582, 773, 297]),
                 dict(role='split pane', rect=[806, 634, 773, 245])]
        below = dict(rect=None, unclipped_rect=[830, 870, 113, 36])
        above = dict(rect=[830, 578, 113, 36], ancestors=panes)
        straddling = dict(rect=[830, 620, 113, 36], ancestors=panes)
        inside = dict(rect=[830, 644, 113, 36], ancestors=panes)
        ctx = SimpleNamespace(destination='proton', geometry=Mock(return_value=box), scroll=Mock(),
                              accessible=Mock(side_effect=[[below], [above], [straddling], [inside]]))
        self.assertTrue(outcomes_live._reveal_history_action(ctx, button))
        self.assertEqual([call.args[2] for call in ctx.scroll.call_args_list], [-1, 1, 1])
        ctx.accessible.assert_called_with(dict(button, pid=95397, owned=True, visible=True))

        ctx.scroll.reset_mock()
        ctx.accessible = Mock(return_value=[above])
        with self.assertRaisesRegex(RecipeBlocked, r'control=\[830, 578, 113, 36\], viewport=\[806, 634, 773, 245\]'):
            outcomes_live._reveal_history_action(ctx, button)
        self.assertEqual(ctx.scroll.call_count, 16)

        ctx.scroll.reset_mock()
        ctx.accessible = Mock(side_effect=[[below], [above]] * 8 + [[below]])
        with self.assertRaisesRegex(RecipeBlocked, r'control=\[830, 870, 113, 36\], viewport=\[806, 471, 773, 408\]'):
            outcomes_live._reveal_history_action(ctx, button)
        self.assertEqual([call.args[2] for call in ctx.scroll.call_args_list], [-1, 1] * 8)

    def test_s3_delete_falls_back_to_row_menu_when_clipped_or_unplaced(self):
        box = dict(x=806, y=471, width=773, height=408, pid=95397)
        pane = dict(role='split pane', rect=[806, 634, 773, 245])
        clipped = dict(rect=[830, 620, 113, 36], ancestors=[pane])
        for node, steps in [(clipped, 16), (dict(rect=None), 0)]:
            with self.subTest(node=node):
                ctx = SimpleNamespace(destination='s3', geometry=Mock(return_value=box), scroll=Mock(),
                                      accessible=Mock(return_value=[node]))
                self.assertIs(outcomes_live._reveal_history_action(ctx, outcomes_live.history.DELETE_BUTTON), False)
                self.assertEqual(ctx.scroll.call_count, steps)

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


if __name__=='__main__':unittest.main()
