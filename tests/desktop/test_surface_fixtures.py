#!/usr/bin/env python3
"""Seconds-long fixture contracts. No product binary, GUI, VM or cloud account."""
import copy
import json
import os
from pathlib import Path
import subprocess
import tempfile
import sys
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from urllib.error import HTTPError
from urllib.request import Request, urlopen

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT))

from tools.lab.surface_driver.api import GuestUnreachable, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.fixtures import FixtureManager
from tools.lab.surface_driver.fixtures.base import Fixture, Scope, require_owned_session
from tools.lab.surface_driver.fixtures import privileges
from tools.lab.surface_driver.fixtures.profile import seeded_config
from tools.lab.surface_driver.fixtures.s3_server import Server, signature


class Context:
    def __init__(self, root):
        self._deadline=time.monotonic()+120
        self._fixtures={};self.host='boat';self.placement='boat';self.destination='local'
        self.profile={'guest':'cinnamon-x11','session':'x11'}
        self.calls=[];self.rows=[];self.operations={}
        self.document=seeded_config(root)
        self.target=SimpleNamespace(root=root,socket=root+'/runtime/putgd/session.sock',app_executable='putgd',started=True,close=lambda:[])
        self.target.execute=self.shell
        self.manager=FixtureManager(self)
        self.target.cli=lambda *args,**kw:self.cli(*args,**kw)
    def fixture(self,name,**options):return self.manager.get(name,**options)
    def shell(self,script,timeout=60):
        env=dict(os.environ)
        env.update({key:self.target.root+'/'+value for key,value in
                    (('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_STATE_HOME','state'))})
        p=subprocess.run(script,shell=True,capture_output=True,text=True,timeout=timeout,env=env)
        return dict(returncode=p.returncode,stdout=p.stdout,stderr=p.stderr)
    def wait(self,predicate,what,timeout=10,interval=.01):
        until=time.monotonic()+timeout
        while True:
            result=predicate()
            if result:return result
            if time.monotonic()>until:raise RecipeFailed(what)
            time.sleep(interval)
    def call(self,method,params=None):
        params=params or {};self.calls.append((method,params))
        if method=='settings.get':return {'document':copy.deepcopy(self.document),'metadata':{'path':self.target.root+'/config/putgd/config.json','observedRevision':'revision'}}
        if method=='settings.save':self.document=copy.deepcopy(params['document']);return {}
        if method=='settings.patch':
            def merge(a,b):
                for k,v in b.items():
                    if isinstance(v,dict) and isinstance(a.get(k),dict):merge(a[k],v)
                    else:a[k]=copy.deepcopy(v)
            merge(self.document,params['patch']);return {}
        if method=='history.list':return {'records':self.rows,'total':len(self.rows)}
        if method=='history.clear':self.rows=[];return {}
        if method=='cache.clear':return {}
        if method=='editor.open':
            identity='op-'+str(len(self.operations)+1)
            self.operations[identity]={'source':params['path'],'id':identity,'state':'editing'}
            return {'operationId':identity}
        if method=='editor.inspect':return self.operations[params['id']]
        if method=='editor.submit':
            op=self.operations[params['id']];remote=self.document['actions']['edit']['destination']=='upload'
            control=Path(self.manager.scope.root+'/control.json')
            ctl=json.loads(control.read_text()) if control.exists() else {}
            failed=ctl.get('failWrites') or Path(self.document['archive']['root']).is_file()
            op['state']='failed' if failed else 'uploading' if ctl.get('stallSeconds') else 'completed'
            op['items']=[{'artifact':{'id':'item-'+op['id'],'bytes':300},'uploadStatus':'uploading' if op['state']=='uploading' else 'failed' if failed else 'uploaded' if remote else 'local_only','local':{'path':op['source'],'status':'saved'}}]
            self.rows.append({'id':'row-'+op['id'],'operationId':op['id'],'name':Path(op['source']).name,'local':{'path':op['source'],'status':'saved'},'receipt':{'directUrl':'http://127.0.0.1:1234/synthetic.png' if remote else ''}})
            return {}
        if method=='operation.inspect':return self.operations[params['id']]
        if method=='operation.cancel':
            op=self.operations[params['id']]
            if op['state']=='uploading':op['state']='cancelled'
            return {}
        if method=='editor.cancel':return {}
        if method=='history.detail':return next(r for r in self.rows if r['id']==params['id'])
        if method=='update.status':return {'build':{'supported':False},'channel':None}
        if method=='ui.snapshot':return {'build':{'version':'26.1029.1-dev'}}
        return {}
    def cli(self,method,params='{}',timeout=60):
        return {'returncode':0,'stdout':json.dumps({'ok':True,'result':self.call(method,json.loads(params))}),'stderr':''}


class FixtureCase(unittest.TestCase):
    """Private roots and a Context; the round-3 and tray suites reuse it without
    re-running Fixtures' tests (they were collected three times)."""
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory(prefix='sd-')
        self.root=Path(self.temp.name);self.root.chmod(0o700)
        for name in ('config','data','state','runtime','files'):(self.root/name).mkdir(mode=0o700)
        self.ctx=Context(str(self.root))
        self.restart=patch.object(Scope,'restart');self.restart.start()
    def tearDown(self):
        errors=self.ctx.manager.close();self.restart.stop();self.temp.cleanup()
        self.assertEqual(errors,[])


class Fixtures(FixtureCase):
    def test_privilege_staging_is_overlay_only_and_removed_after_os_cleanup(self):
        scope=self.ctx.manager.scope;commands=[];order=[]
        def shell(command,**kwargs):
            commands.append(command)
            return {'returncode':0,'stdout':'','stderr':''}
        with patch.object(self.ctx,'shell',shell):
            privileges.ensure(scope)
            privileges.ensure(scope)
            scope.defer('nft',lambda:order.append('nft'),priority=250)
            scope.defer('unmount',lambda:order.append('unmount'))
            scope.close()
        hooks=[c for c in commands if 'APT::Update::Pre-Invoke' in c]
        self.assertEqual(len(hooks),2)
        self.assertIn('NOPASSWD: /usr/bin/mount, /usr/bin/umount, /usr/sbin/nft',hooks[0])
        self.assertIn('Dir::Etc::sourcelist=/dev/null',hooks[0])
        self.assertIn('APT::Get::List-Cleanup=0',hooks[0])
        self.assertIn('rm -- /etc/sudoers.d/putgd-surface-',hooks[1])
        self.assertEqual(order,['nft','unmount'])

    def test_fedora_stages_its_rule_through_dnf_and_asks_sudo_about_it(self):
        scope=self.ctx.manager.scope;hooks=[];rules=[]
        def shell(command,**kwargs):
            if 'pluginconfpath' in command:
                hooks.append(command)
                rules[:]=['rule'] if 'NOPASSWD: '+privileges.COMMANDS in command.split('chmod 440')[0] and 'printf %s' in command else []
            refused='/usr/bin/apt-get' in command or command.startswith('test -f /etc/sudoers.d/')   # no apt; root's folder
            return {'returncode':int(refused),'stdout':str(len(rules)),'stderr':''}
        with patch.object(self.ctx,'shell',shell):
            privileges.ensure(scope)
            self.assertEqual(rules,['rule'])
            self.assertEqual(scope.close(),[])
        self.assertEqual((rules,len(hooks)),([],2))
        for hook in hooks:
            subprocess.run(['sh','-n'],input=hook,text=True,check=True,timeout=10)

    def on_a_guest(self,**programs):
        """root_hook() with stand-ins for sudo, rpm and dnf; returns what ran as root."""
        with tempfile.TemporaryDirectory() as folder:
            log=Path(folder)/'root'
            programs={'sudo':'echo "sudo $*" >> '+folder+'/calls; '+programs.pop('sudo'),'rpm':'exit 1',**programs}
            for name,script in programs.items():
                (Path(folder)/name).write_text('#!/bin/sh\nD='+folder+'\n'+script+'\n');(Path(folder)/name).chmod(0o755)
            def shell(command,**kwargs):
                command=command.replace('/usr/bin/dnf',folder+'/dnf').replace('/usr/bin/apt-get',folder+'/apt-get')
                done=subprocess.run(['sh','-s'],input=command,text=True,capture_output=True,timeout=20,env={'PATH':folder+':/usr/bin:/bin'})
                return {'returncode':done.returncode,'stdout':done.stdout,'stderr':done.stderr}
            with patch.object(self.ctx,'shell',shell):
                privileges.root_hook(self.ctx.manager.scope,"set -eu; printf %s 'a rule' > "+str(log))
                calls=(Path(folder)/'calls').read_text() if (Path(folder)/'calls').exists() else ''
                return log.read_text() if log.exists() else None,calls

    # Omarchy and Aurora: pacman or rpm-ostree alone without a password, and everything with it.
    ASKS='case "$1" in -n) exit 1;; esac; test "$1 $2 $3 $4" = "-S -k -p " || exit 1; shift 4; read -r word; test "$word" = putgd-lab || exit 1; exec "$@"'
    PLUGIN='for o in "$@"; do case "$o" in --setopt=pluginconfpath=*) sh "${o#*=pluginconfpath=}/do";; esac; done'

    def test_a_guest_that_asks_for_its_password_gets_it_on_standard_input(self):
        ran,calls=self.on_a_guest(sudo=self.ASKS)
        self.assertEqual(ran,'a rule')
        self.assertNotIn('putgd-lab',calls)

    def test_a_guest_with_another_password_is_left_alone(self):
        self.assertIsNone(self.on_a_guest(sudo=self.ASKS.replace('= putgd-lab','= another'))[0])

    def test_dnf_runs_the_hook_when_its_plugin_is_there_and_otherwise_gets_the_plugin_first(self):
        only_dnf='test "$1 $2" = "-n $D/dnf" || exit 1; shift; exec "$@"'
        ran,calls=self.on_a_guest(sudo=only_dnf,dnf=self.PLUGIN,rpm='test "$2" = libdnf5-plugin-actions')
        self.assertEqual((ran,' install ' in calls,' -S ' in calls),('a rule',False,False))
        dnf='if test "$1" = install; then echo "$3" > "$D/plugin"; exit; fi; test -e "$D/plugin" || exit 1; '+self.PLUGIN
        ran,calls=self.on_a_guest(sudo=only_dnf,dnf=dnf,rpm='if test "$2" = --qf; then echo 5.4-1; else test -e "$D/plugin"; fi')
        self.assertEqual(ran,'a rule')
        self.assertIn('install -y libdnf5-plugin-actions-5.4-1',calls)

    def test_a_guest_that_allows_everything_needs_no_rule(self):
        commands=[]
        def shell(command,**kwargs):
            commands.append(command)
            return {'returncode':0,'stdout':'user:0\n','stderr':''}
        with patch.object(self.ctx,'shell',shell):
            privileges.ensure(self.ctx.manager.scope)
            self.assertEqual(len(commands),1)
            self.ctx.placement='physical'
            self.ctx.manager.scope.values.pop('_privileges')
            with self.assertRaisesRegex(RecipeBlocked,'disposable nested guest'):
                privileges.ensure(self.ctx.manager.scope)
            self.assertEqual(len(commands),1)
            self.ctx.placement='guest'

    def test_privilege_removal_retries_and_is_proven_by_sudo_listing(self):
        # #762: a held apt lists lock skips the removal hook; retry, bounded,
        # and accept removal only once sudo -l no longer grants the commands.
        scope=self.ctx.manager.scope;hooks=[];listed=[1,1,1,1,0];notes=[]
        self.ctx.note=notes.append
        def shell(command,**kwargs):
            if 'APT::Update::Pre-Invoke' in command:hooks.append(command)
            if 'sudo -n -l' in command:return {'returncode':0,'stdout':str(listed.pop(0))+'\n','stderr':''}
            return {'returncode':0,'stdout':'','stderr':''}
        with patch.object(self.ctx,'shell',shell),patch.object(privileges.time,'sleep') as sleep:
            privileges.ensure(scope)
            self.assertEqual(notes,['removing a fixture sudo rule an earlier run left in this overlay'])
            self.assertIn('for f in /etc/sudoers.d/putgd-surface-*',hooks[0])
            self.assertEqual(scope.close(),[])
        self.assertEqual(len(hooks),4)  # Staging, then three removal attempts.
        self.assertEqual([c.args for c in sleep.call_args_list],[(1,),(3,)])
        scope=self.ctx.manager.scope=Scope(self.ctx);listed[:]=[0,1]+[1]*3
        with patch.object(self.ctx,'shell',shell),patch.object(privileges.time,'sleep'):
            privileges.ensure(scope)
            self.assertEqual(scope.close(),['overlay sudo rule: RecipeBlocked'])

    def test_leftover_rules_removed_only_when_named_and_worded_as_staged(self):
        with tempfile.TemporaryDirectory() as directory:
            names={token:Path(directory)/('putgd-surface-'+token) for token in ('a'*32,'b'*32,'c'*32,'xyz')}
            names['a'*32].write_text(privileges.rule('a'*32))
            names['b'*32].write_text(privileges.rule('b'*32)+'lab ALL=(ALL) ALL\n')
            names['c'*32].write_text(privileges.rule('c'*32))
            names['xyz'].write_text(privileges.rule('xyz'))
            script=privileges.leftovers('/etc/sudoers.d/putgd-surface-'+'c'*32).replace('/etc/sudoers.d',directory)
            subprocess.run(['sh','-c','set -eu; '+script],check=True,timeout=10)
            self.assertEqual(sorted(p.name[-3:] for p in Path(directory).iterdir()),['bbb','ccc','xyz'])

    def test_a_failed_script_names_the_kind_of_its_error_and_none_of_its_words(self):
        from tools.lab.surface_driver.fixtures.base import kind_of_error
        ran=subprocess.run([sys.executable,'-'],input='def f():\n raise ValueError("a secret")\nf()\n',text=True,capture_output=True,timeout=10)
        self.assertEqual(kind_of_error(ran.stderr),' (line 2, ValueError)')
        self.assertEqual(kind_of_error('gi.repository.GLib.GError: g-io-error-quark: GDBus.Error:org.kde.Failed: a secret (36)\n'),
                         ' (gi.repository.GLib.GError, org.kde.Failed)')
        self.assertEqual(kind_of_error('a secret'),'')

    def test_s3_live_blocks_before_starting_any_dependencies(self):
        self.ctx.destination='s3'
        with self.assertRaisesRegex(RecipeBlocked,'sensitive_transport'):
            self.ctx.fixture('live')
        self.assertFalse(list(self.root.glob('fx-*')))
        self.assertEqual(self.ctx.calls,[])

    def test_keyring_generation_never_changes_default_or_reads_existing_items(self):
        scope=self.ctx.manager.scope;scope.initialize();scripts=[]
        with patch.object(scope,'json',lambda code:scripts.append(code) or {'collection':'/owned','reference':'owned'}),patch.object(scope,'python',lambda code:scripts.append(code) or ''):
            self.ctx.fixture('fake-keyring');self.ctx.manager.close()
        source='\n'.join(scripts)
        self.assertIn('CreateWithMasterPassword',source)
        self.assertIn("'CreateItem'",source)
        self.assertNotIn('SetAlias',source);self.assertNotIn('GetSecret',source)
        self.assertIn("'Delete'",source)

    def test_put_gd_takes_the_login_of_an_unloaded_destination_for_its_own(self):
        """put.gd offers Unlock only for a login in its list of saved ones, and makes that list anew when its file is gone."""
        from tools.lab.surface_driver.fixtures.destinations import destinations
        scope=self.ctx.manager.scope;scope.initialize()
        kept=self.root/'data'/'putgd'/'destination-status.json';kept.parent.mkdir(parents=True,exist_ok=True)
        login=Fixture(profile={'id':'one'},port=1)
        there=[]
        def restart(environment,*,before=None):
            if before:before()
            there.append(kept.exists())
        with patch.object(self.ctx,'fixture',lambda name:login),patch.object(scope,'restart',restart),patch.object(scope,'patch',lambda value:None):
            for uncached in (True,False):
                kept.write_text('{}')
                made=destinations(scope,uncached=uncached)
                if not uncached:made.reset_credentials()      # what other checks do: nothing is taken away
        self.assertEqual(there,[False,True])

    def test_an_upload_is_held_at_the_server_that_runs_and_not_in_the_folder_of_the_check(self):
        """A text check has a scope of its own; the order to wait must still reach the server of the fixtures."""
        from tools.lab.surface_driver.fixtures import uploads
        from tools.lab.surface_driver.fixtures.destinations import control
        self.ctx.manager.scope.initialize()
        picture=self.root/'files'/'picture.png';picture.write_bytes(b'x')
        made={'loopback-s3':SimpleNamespace(profile_id='local',control=lambda **values:control(self.ctx.manager.scope,**values)),
              'image':SimpleNamespace(path=str(picture))}
        own=Scope(self.ctx);own.initialize()
        with patch.object(self.ctx,'fixture',lambda name,**options:made.get(name) or self.ctx.manager.get(name,**options)):
            row=uploads.submit(own,remote=True,active=True)
            self.assertEqual(self.ctx.operations[row.operationId]['state'],'uploading')
            self.assertEqual(own.close(),[])

    def test_remote_receipts_cannot_be_mislabelled_as_proton_or_b2(self):
        for destination in ('proton','b2'):
            self.ctx.destination=destination
            for name in ('upload','destination','live'):
                with self.subTest(destination=destination,name=name),self.assertRaises(RecipeBlocked):
                    self.ctx.fixture(name)

    def test_seeded_config_references_no_provider_or_credentials(self):
        doc=seeded_config('/tmp/new')
        self.assertEqual(doc['profiles'],[])
        self.assertTrue(all(a['destination']=='local' and a['profileId'] is None for a in doc['actions'].values()))
        self.assertNotIn('secret',json.dumps(doc).lower())
    def test_finalizers_all_run_in_order_even_when_one_fails(self):
        scope=self.ctx.manager.scope;seen=[]
        scope.defer('last',lambda:seen.append('last'),priority=-1)
        def broken():seen.append('broken');raise ValueError('must never be printed')
        scope.defer('broken',broken)
        scope.defer('first',lambda:seen.append('first'),priority=1)
        self.assertEqual(scope.close(),['broken: ValueError'])
        self.assertEqual(seen,['first','broken','last'])
        self.assertEqual(self.ctx.manager.close(),[])

    def test_unknown_fixture_and_live_provider_are_specific_blocks(self):
        for name,issue in [('live-provider',669),('tray-proton-busy',670)]:
            with self.subTest(name=name),self.assertRaises(RecipeBlocked) as caught:self.ctx.fixture(name)
            self.assertEqual(caught.exception.issue,issue)
        with self.assertRaisesRegex(RecipeBlocked,'unknown fixture'):self.ctx.fixture('misspelled')

    def test_the_stand_in_file_dialog_never_touches_the_portal_of_a_shared_desktop(self):
        for place in ('native',None):
            self.ctx.placement=place
            with self.subTest(place=place),patch.object(self.ctx,'shell',side_effect=AssertionError('reached the desktop')),\
                 self.assertRaises(RecipeBlocked) as caught:self.ctx.fixture('chooser-failure')
            self.assertEqual(caught.exception.issue,671)

    def test_a_scope_that_could_not_reach_the_guest_leaves_guest_local_errors_only(self):
        from tools.lab.surface_driver.api import GuestUnreachable
        def lost(*args,**kwargs):raise GuestUnreachable('target session command unavailable: LabError exit 255')
        scope=self.ctx.manager.scope;scope.initialize()
        with patch.object(self.ctx,'shell',side_effect=lost):
            self.assertEqual(self.ctx.manager.close(),['owned directory: GuestUnreachable'])
        self.assertEqual(self.ctx.manager.closed_guest_local,['owned directory: GuestUnreachable'])
        self.assertEqual(self.ctx.target.guest_local_roots,{Path(scope.root).name})
        # A step the guest answered keeps the whole scope's errors out of the guest-local list.
        scope=self.ctx.manager.scope;scope.initialize()
        def refused():raise RecipeBlocked('refused by the guest')
        scope.defer('answered',refused,priority=10)
        with patch.object(self.ctx,'shell',side_effect=lost):
            self.assertEqual(sorted(self.ctx.manager.close()),['answered: RecipeBlocked','owned directory: GuestUnreachable'])
        self.assertEqual(self.ctx.manager.closed_guest_local,[])
        self.assertNotIn(Path(scope.root).name,self.ctx.target.guest_local_roots)
        # A finalizer not marked guest-only (one that copies media out, say) keeps a lost connection an error.
        scope=self.ctx.manager.scope;scope.initialize()
        def export():lost()
        scope.defer('retain recording media',export,priority=10)
        with patch.object(self.ctx,'shell',side_effect=lost):self.ctx.manager.close()
        self.assertEqual(self.ctx.manager.closed_guest_local,[])
        self.assertIn(Path(scope.root).name,self.ctx.target.kept_fixture_roots)
        # A setup failure the guest answered, still being handled, is not the finalizers' own.
        scope=self.ctx.manager.scope;scope.initialize()
        try:
            raise RecipeBlocked('setup refused by the guest')
        except RecipeBlocked:
            with patch.object(self.ctx,'shell',side_effect=lost):errors=scope.close()
        self.assertEqual(scope.guest_local_errors,errors)
        self.ctx.manager.scope=Scope(self.ctx)
        # The run's final close carries such errors into the receipt's guest-local list.
        self.ctx.manager.scope.initialize()
        with patch.object(self.ctx,'shell',side_effect=lost):
            errors=self.ctx.target.close()
        self.assertEqual(errors,['owned directory: GuestUnreachable'])
        self.assertEqual(self.ctx.target.guest_local_cleanup,errors)

    def test_cleanup_never_removes_unowned_sibling(self):
        sibling=self.root/'existing';sibling.write_text('preserve')
        self.ctx.fixture('image');self.ctx.manager.close()
        self.assertEqual(sibling.read_text(),'preserve')


class Loopback(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory(prefix='s3-')
        self.root=Path(self.temp.name);(self.root/'control.json').write_text('{}')
        self.server=Server(self.root)
        self.thread=threading.Thread(target=self.server.serve_forever,daemon=True);self.thread.start()
        self.url='http://127.0.0.1:'+str(self.server.server_address[1])
    def tearDown(self):
        self.server.shutdown();self.server.server_close();self.thread.join();self.temp.cleanup()
    def request(self,path,method='GET',body=None):
        return urlopen(Request(self.url+path,data=body,method=method,headers={'Authorization':'synthetic never retain'}),timeout=2)
    def test_upload_public_get_delete_and_no_sensitive_request_log(self):
        self.request('/bucket/synthetic.png','PUT',b'synthetic').close()
        self.assertEqual(self.request('/bucket/synthetic.png').read(),b'synthetic')
        self.assertEqual(self.request('/bucket/synthetic.png','DELETE').status,204)
        with self.assertRaises(HTTPError) as caught:self.request('/bucket/synthetic.png')
        self.assertEqual(caught.exception.code,404)
        raw=json.dumps(self.server.events)
        self.assertNotIn('Authorization',raw);self.assertNotIn('synthetic never retain',raw)
        # The name of the object is there, what the request was signed with is not.
        self.assertEqual(self.server.events[0]['object'],'bucket/synthetic.png')
        self.assertEqual({'method','bytes','multipart','object','acl','storageClass','region','host','signed','madeWith'},set(self.server.events[0]))
        self.assertEqual(self.server.events[0]['madeWith'],{'accessKey':False,'secretKey':False,'sessionToken':False})
        self.assertIs(self.server.events[0]['signed'],True)       # yes or no, never the signature

    def test_of_files_that_arrive_together_the_full_server_takes_no_more_than_it_holds(self):
        (self.root/'control.json').write_text('{"holdsAtMost":1}')
        from concurrent.futures import ThreadPoolExecutor
        from tools.lab.surface_driver.fixtures import s3_server
        together=threading.Barrier(8);ask=s3_server.Server.control
        def control(server):    # all of them have read what the server holds before any of them is stored
            said=ask(server)
            together.wait(timeout=5)
            return said
        def put(n):
            try:return self.request('/bucket/%d'%n,'PUT',b'').status
            except HTTPError as error:error.close();return error.code
        with patch.object(s3_server.Handler,'receive',lambda *_:b''),patch.object(s3_server.Server,'control',control),ThreadPoolExecutor(8) as pool:
            answers=sorted(pool.map(put,range(8)))
        self.assertEqual(answers,[200]+[403]*7);self.assertEqual(len(self.server.objects),1)

    def test_an_upload_that_is_held_is_taken_in_the_end(self):
        from tools.lab.surface_driver.fixtures import s3_server
        (self.root/'control.json').write_text('{"holdBytes":1}')
        self.request('/bucket/first','PUT',b'x').close()    # the next one waits before its first byte
        started=time.monotonic()
        with patch.object(s3_server,'HOLD_SECONDS',.4):self.request('/bucket/a','PUT',b'abc').close()
        self.assertGreater(time.monotonic()-started,.35);self.assertEqual(self.server.objects['bucket/a'][0],b'abc')
        self.assertGreater(s3_server.Handler.timeout,60);self.assertGreater(s3_server.HOLD_SECONDS,420)

    def signed(self,secret,token='',access='SYNTHETIC1'):
        path,names='/bucket/a%20b.png',['host','x-amz-content-sha256','x-amz-date']+(['x-amz-security-token'] if token else [])
        headers={'host':self.url.removeprefix('http://'),'x-amz-content-sha256':'UNSIGNED-PAYLOAD','x-amz-date':'20261222T000000Z'}
        if token:headers['x-amz-security-token']=token
        made=signature(secret,'20261222','us-east-1','PUT',path,'',headers,names)
        headers['Authorization']='AWS4-HMAC-SHA256 Credential='+access+'/20261222/us-east-1/s3/aws4_request, SignedHeaders='+';'.join(names)+', Signature='+made
        try:
            with urlopen(Request(self.url+path,data=b'x',method='PUT',headers=headers),timeout=2) as reply:status=reply.status
        except HTTPError as error:status=error.code;error.close()
        return status,self.server.events[-1]['madeWith']
    def test_it_knows_the_made_up_keys_and_refuses_others_only_when_told(self):
        (self.root/'fake-input.json').write_text(json.dumps({'accessKey':'SYNTHETIC1','secretKey':'synthetic-2','sessionToken':'three'}))
        right={'accessKey':True,'secretKey':True,'sessionToken':True}
        self.assertEqual(self.signed('other','three'),(200,dict(right,secretKey=False)))
        (self.root/'control.json').write_text('{"checksKeys":true}')
        self.assertEqual(self.signed('synthetic-2','three'),(200,right))
        self.assertEqual(self.signed('synthetic-2'),(403,dict(right,sessionToken=False)))
        self.assertEqual(self.signed('SYNTHETIC1','three','synthetic-2'),(403,{'accessKey':False,'secretKey':False,'sessionToken':True}))
        self.assertNotIn('synthetic-2',json.dumps(self.server.events))

    def test_a_signed_link_is_judged_by_its_signature(self):
        # The presigned GET of Amazon's own documentation of Signature Version 4.
        known={'accessKey':'AKIAIOSFODNN7EXAMPLE','secretKey':'wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY'}
        (self.root/'fake-input.json').write_text(json.dumps(known))
        query=('X-Amz-Algorithm=AWS4-HMAC-SHA256&X-Amz-Credential=AKIAIOSFODNN7EXAMPLE%2F20130524%2Fus-east-1%2Fs3%2Faws4_request&X-Amz-Date=20130524T000000Z'
               '&X-Amz-Expires=86400&X-Amz-SignedHeaders=host&X-Amz-Signature=')
        right='aeeed9bbccd4d02ee5c0109b86d86835f995330da4c265957d157751f604d404'
        self.server.objects['test.txt']=(b'x',{})
        def status(signature):
            try:
                with urlopen(Request(self.url+'/test.txt?'+query+signature,headers={'Host':'examplebucket.s3.amazonaws.com'}),timeout=2) as reply:return reply.status
            except HTTPError as error:error.close();return error.code
        self.assertEqual(status('0'*64),200)      # until it is told to look
        (self.root/'control.json').write_text('{"checksLinks":true}')
        self.assertEqual([status(right),status('0'*64)],[200,403])
        (self.root/'control.json').write_text('{"checksLinks":true,"otherSecret":"another"}')
        self.assertEqual(status(right),403)

    def test_a_bucket_that_is_not_public_gives_a_visitor_nothing(self):
        self.server.objects['bucket/test.txt']=(b'x',{})
        def status(query='',**headers):
            try:
                with urlopen(Request(self.url+'/bucket/test.txt'+query,headers=headers),timeout=2) as reply:return reply.status
            except HTTPError as error:error.close();return error.code
        self.assertEqual((status(),self.server.events[-1]['signed']),(200,False))
        (self.root/'control.json').write_text('{"onlySigned":true}')
        asked=len(self.server.events)
        self.assertEqual((status(),len(self.server.events)),(403,asked))      # not given out, so not on the list either
        self.assertEqual([status('?X-Amz-Signature=x'),status(Authorization='x')],[200,200])
        self.assertTrue(self.server.events[-1]['signed'])


class PhysicalDesktopTests(unittest.TestCase):
    """A lab machine's own desktop: admitted only by its live lock, and nothing is thrown away."""
    def context(self, *, lock=('m74','unit'), heartbeat=lambda **kwargs:None, **values):
        target=SimpleNamespace(root='/tmp/sd-unit',physical=object(),_lock=lock,heartbeat=heartbeat)
        return SimpleNamespace(**{'placement':'native','destination':'local','profile':{'guest':None},'target':target,**values})

    def test_the_lock_is_asked_at_each_call_and_live_destinations_stay_refused(self):
        asked=[]
        require_owned_session(self.context(heartbeat=lambda **kwargs:asked.append(kwargs)),'fixture')
        self.assertEqual(asked,[{'force':True}])
        def lost(**kwargs):raise RecipeBlocked('physical desktop lock is no longer held by this session')
        for refused in (self.context(lock=None),self.context(heartbeat=lost),self.context(destination='s3'),
                        self.context(placement='guest')):
            with self.assertRaises(RecipeBlocked):require_owned_session(refused,'fixture')

    def test_a_guest_only_finalizer_that_cannot_reach_the_machine_stays_an_error(self):
        def unreachable():raise GuestUnreachable('ssh gone')
        for placement,local in (('native',[]),('guest',['helper: GuestUnreachable'])):
            scope=Scope(self.context(placement=placement,_deadline=0,profile={'guest':'unit'}))
            scope.defer('helper',unreachable,guest_only=True)
            self.assertEqual(scope.close(),['helper: GuestUnreachable'])
            self.assertEqual(scope.guest_local_errors,local)


if __name__=='__main__':unittest.main()
