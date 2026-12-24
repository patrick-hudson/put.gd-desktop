"""Production seed rows and guarded, explicitly labelled local paging clones."""
import time

from .base import Fixture
from .uploads import submit


def pair(scope):
    rows=[submit(scope) for _ in range(2)]
    return Fixture(ids=[r.id for r in rows],bytes=sum(i['artifact'].get('bytes',0) for r in rows for i in r.state.get('items',[])))


def grow_history(scope, total):
    """Reuse the guarded local-only terminal-fixture cloner, with app stopped."""
    from pathlib import Path
    import json
    helper=scope.root+'/native_acceptance.py'
    scope.write(helper,(Path(__file__).resolve().parents[2]/'native_acceptance.py').read_bytes())
    # The cloner checks a complete local-only config alongside the isolated
    # journal. It never edits the resident's accepted configuration.
    from .profile import seeded_config
    scope.write(scope.root+'/config/putgd/config.json',json.dumps(seeded_config(scope.root)).encode())
    argv=['python3',helper,'--output',scope.root+'/paging-growth.json','grow',
          '--fixture-root',scope.root,'--db',scope.root+'/data/putgd/history.sqlite',
          '--runtime',scope.ctx.target.root+'/runtime','--to',str(total)]
    result={}
    def grow():
        reply=json.loads(scope.python('import json,subprocess\np=subprocess.run('+repr(argv)+',capture_output=True,text=True,timeout=30)\n'
                                      'print(json.dumps([p.returncode,p.stdout]))'))
        if reply[0]:
            from ..api import RecipeBlocked
            # The helper prints a fixed sentence, never a path or a row.
            raise RecipeBlocked('the history rows could not be copied: '+str(json.loads(reply[1]).get('error')))
        result.update(json.loads(reply[1])['result'])
    scope.restart({'PUTGD_RECORD_KEEP_WORKING':scope.root+'/working'},before=grow)
    return result


def paging(scope):
    submit(scope)
    growth=grow_history(scope,51)
    if growth.get('historyRows')!=51 or growth.get('independentOperations')!=51:
        from ..api import RecipeFailed
        raise RecipeFailed('guarded history growth did not create independent rows')
    return Fixture(total=51,synthetic_clones=True,growth=growth)


def rows(scope):
    image=submit(scope)
    # Seed only truthful categories. Empty categories exercise their empty UI;
    # media/text import support can add their own real operations later.
    failed=submit(scope,remote=True,failure=True)
    return Fixture(image={'id':image.id,'name':image.name},category_counts={'':2,'images':2,'videos':0,'links':0,'text+other':0,'failed':1},
                   ids=[image.id,failed.id])


def active(scope):
    scope.ctx.fixture('loopback-s3')
    scope.patch({'limits':{'concurrentUploads':2}})
    rows=[submit(scope,remote=True,active=True) for _ in range(2)]
    return Fixture(operation_ids=[r.operation_id for r in rows])


def _mapped(ctx, window):
    """The resident reports a chooser before its native window maps."""
    from ..api import RecipeBlocked
    try:
        return ctx.geometry(window)
    except RecipeBlocked as error:
        if 'live window match is missing or ambiguous' not in error.reason:
            raise
        return None


def saved_copy(scope):
    """An item; save(name): put.gd saves a copy of it under that name, through its own dialog, and gives the copy's path and the clock
    just before; same(path): that copy is the item's file."""
    ctx=scope.ctx
    ctx.fixture('file-dialog-fallback')
    row=submit(scope)
    def save(name):
        before=ctx.call('ui.history',{'action':'inspect'}).get('savedPath')
        path=scope.root+'/out/'+name
        ctx.view('ui.show',{'view':'history'})
        ctx.call('ui.history',{'action':'select','ids':[row.id]})
        ctx.call('ui.fileDialog',{'dialog':'historySaveAs','action':'open','id':row.id})
        chooser=ctx.wait(lambda:(s if (s:=ctx.call('ui.fileDialog',{'dialog':'historySaveAs','action':'inspect'})).get('open') else None),
                         'fixture Save a copy chooser',timeout=15)
        # Type into the modal chooser itself. Bound to History, the X11 input guard
        # cannot activate the main window behind the modal dialog and refuses input.
        import re
        ctx.profile.setdefault('windows',{}).setdefault('historySaveDialog',{'title':'^'+re.escape(chooser['title'])+'$'})
        ctx.wait(lambda:_mapped(ctx,'historySaveDialog'),'fixture chooser window maps',timeout=15)
        from ..api import DriverFailed
        def in_front():
            try: return ctx.focus('historySaveDialog',raise_window=False)
            except DriverFailed: return None
        # KWin puts it in front of History a moment after it appears.
        ctx.wait(in_front,'fixture chooser comes to the front',timeout=10)
        from ..recipes.settings_input import enter_text
        # In one go where the desktop allows it: typed letter by letter, Qt lists each folder over the field.
        ctx.keys('Ctrl+L');enter_text(ctx,path);since=time.monotonic();ctx.keys('Return')
        state=ctx.wait(lambda:(s if (s:=ctx.call('ui.history',{'action':'inspect'})).get('copyJob',{}).get('status')=='saved' and s.get('savedPath')!=before else None),
                       'production Save a copy completes',timeout=30)
        if state.get('savedPath')!=path:
            from ..api import RecipeFailed
            raise RecipeFailed('Save a copy completed at an unexpected fixture path')
        return path,since
    def same(path):
        scope.python('import hashlib\nfrom pathlib import Path\nassert hashlib.sha256(Path('+repr(row.path)+').read_bytes()).digest()==hashlib.sha256(Path('+repr(path)+').read_bytes()).digest()')
    return Fixture(row,save=save,same=same)
