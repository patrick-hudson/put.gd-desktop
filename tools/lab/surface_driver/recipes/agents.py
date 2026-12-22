"""What putgd-cli and the MCP helper do, checked from outside put.gd: the file, the link, the clipboard, the window.

Every command goes through the installed putgd-cli or a real MCP client session. The answer alone never
passes a recipe: each one ends on something another program can see. Uploads go to the loopback S3 server.
"""
from __future__ import annotations

import json
import shlex

from tools.lab.surface_driver.api import recipe

UPLOAD = ('upload',)
SERVER = ('loopback-s3',)


def _answer(ctx, reply, refused=None):
    """The result of a CLI or MCP answer; with REFUSED, the refusal's code must be that one."""
    if 'returncode' in reply:
        lines = (reply.get('stdout') or '').strip().splitlines()
        ctx.expect(bool(lines), 'the command prints an answer')
        reply = json.loads(lines[-1])
    if 'structuredContent' in reply:
        reply = reply['structuredContent']
    error = reply.get('error') or {}
    if refused:
        ctx.expect(reply.get('ok') is not True and error.get('code') == refused, 'the command is refused as ' + refused)
        return error
    ctx.expect(reply.get('ok', not reply.get('isError')) is True, 'the command is accepted: ' + str(error.get('code', '')))
    return reply.get('result', reply)


def _cli(ctx, method, params=None, **options):
    args = [method] if params is None else [method, json.dumps(params)]
    return _answer(ctx, ctx.cli(*args), **options)


def _mcp(ctx, tool, arguments=None, **options):
    return _answer(ctx, ctx.mcp(tool, arguments or {}), **options)


def _python(ctx, code, *values):
    """Run CODE on the desktop with VALUES as V; its last print is JSON."""
    ran = ctx.shell("python3 - <<'SD_AGENTS'\nimport json\nV=json.loads(" + repr(json.dumps(values)) + ')\n' + code + '\nSD_AGENTS\n')
    ctx.expect(ran['returncode'] == 0, 'the outside check ran')
    return json.loads(ran['stdout'].strip().splitlines()[-1])


FETCH = '''import hashlib,urllib.request,urllib.error
request=urllib.request.Request(V[0],method=V[1],data=V[2].encode() if V[2] is not None else None)
try:
    with urllib.request.urlopen(request,timeout=10) as reply: status,body=reply.status,reply.read()
except urllib.error.HTTPError as error: status,body=error.code,b''
print(json.dumps(dict(status=status,bytes=len(body),sha256=hashlib.sha256(body).hexdigest(),
                      html=b'<html' in body[:4096].lower(),holds=[w.encode() in body for w in V[3]])))'''


def _fetch(ctx, link, method='GET', data=None, holds=()):
    """What a program with only the link gets from the server."""
    return _python(ctx, FETCH, link.split('#')[0], method, data, list(holds))


def _file(ctx, path):
    return _python(ctx, '''import hashlib,os
from pathlib import Path
p=Path(V[0])
print(json.dumps(dict(sha256=hashlib.sha256(p.read_bytes()).hexdigest(),bytes=p.stat().st_size) if p.is_file() else None))''', path)


def _finished(ctx, identity, kind='operation'):
    def done():
        state = _cli(ctx, kind + '.inspect', {'id': identity})
        return state if state['state'] in ('completed', 'failed', 'partial', 'cancelled', 'interrupted') else None
    return ctx.wait(done, 'the ' + kind + ' finishes', timeout=60)


# Red runs: each undoes the real thing from outside, after the command and before the check.

def _object_gone(ctx):
    _fetch(ctx, ctx._agents['link'], 'DELETE')


def _object_back(ctx):
    _fetch(ctx, ctx._agents['link'], 'PUT', 'somebody put it back')


def _other_clipboard(ctx):
    tool = 'wl-copy' if ctx.profile['session'] == 'wayland' else 'xclip -selection clipboard'
    ctx.expect(ctx.shell('printf other | ' + tool + ' >/dev/null 2>&1')['returncode'] == 0, 'another program took the clipboard')


def _file_gone(ctx):
    _python(ctx, 'import os\nos.unlink(V[0])\nprint("true")', ctx._agents['path'])


def _config_back(ctx):
    _python(ctx, 'from pathlib import Path\nPath(V[0]).write_text(V[1])\nprint("true")', *ctx._agents['config'])


def _other_view(ctx):
    ctx.call('ui.show', {'view': 'history'})


def _clipboard_is(ctx, wanted, what):
    ctx.break_here()
    ctx.wait(lambda: ctx.clipboard_text() == wanted, what, timeout=5)


def _delete(ctx, call, prepare, confirm, row):
    """Delete the upload in two steps, as the command asks for them; the link must then be dead."""
    link = row.link
    ctx._agents = {'link': link}
    before = _fetch(ctx, link)
    ctx.expect(before['status'] == 200 and before['bytes'] > 0, 'the link serves the upload before the delete')
    asked = call(ctx, prepare, {'ids': [row.id]})
    ctx.expect(_fetch(ctx, link)['status'] == 200, 'asking what would be deleted deletes nothing')
    begun = call(ctx, confirm, {'ids': [row.id], 'acknowledgement': asked['acknowledgement']})
    state = _finished(ctx, begun.get('deleteOperationId') or begun.get('operationId') or begun['id'], 'delete')
    ctx.expect(state['state'] == 'completed', 'the delete completes')
    ctx.break_here()
    ctx.expect(_fetch(ctx, link)['status'] == 404, 'the link no longer serves the file')


@recipe('cli.history', needs=UPLOAD, destinations=('local',), timeout=240, red=_object_back)
def cli_history(ctx):
    row = ctx.fixture('upload')
    listed = _cli(ctx, 'history.list', {'limit': 10})['records']
    ctx.expect(row.id in [r['id'] for r in listed], 'history.list has the upload')
    detail = _cli(ctx, 'history.detail', {'id': row.id})
    ctx.expect(_fetch(ctx, row.link)['sha256'] == (detail.get('artifact') or detail)['sha256'],
               'history.detail names the picture the server has')
    ctx.expect(_cli(ctx, 'history.counts', {})['total'] >= 1, 'history.counts counts it')
    ctx.expect(_cli(ctx, 'operation.inspect', {'id': row.operation_id})['state'] == 'completed', 'operation.inspect knows its upload')
    ctx.expect(row.operation_id in [o['id'] for o in _cli(ctx, 'operation.recent')['operations']], 'operation.recent lists it')
    _cli(ctx, 'history.copyLink', {'id': row.id})
    ctx.wait(lambda: ctx.clipboard_text() == row.link, 'history.copyLink puts the link on the clipboard', timeout=5)
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('before')
    _delete(ctx, _cli, 'delete.prepare', 'delete.confirm', row)
    ctx.frame('after')


@recipe('mcp.history', needs=UPLOAD + ('mcp',), destinations=('local',), timeout=300, red=_object_back)
def mcp_history(ctx):
    row = ctx.fixture('upload')
    ctx.expect(row.id in [r['id'] for r in _mcp(ctx, 'list_history', {'limit': 10})['records']], 'list_history has the upload')
    detail = _mcp(ctx, 'get_history_entry', {'id': row.id})
    ctx.expect(_fetch(ctx, row.link)['sha256'] == (detail.get('artifact') or detail)['sha256'],
               'get_history_entry names the picture the server has')
    preview = _mcp(ctx, 'make_history_preview', {'id': row.id})
    ctx.expect((_file(ctx, preview['previewPath']) or {}).get('bytes', 0) > 0, 'make_history_preview made a picture file')
    _mcp(ctx, 'copy_history_link', {'id': row.id, 'format': 'markdown'})
    ctx.wait(lambda: '](' + row.link + ')' in (ctx.clipboard_text() or ''), 'copy_history_link copies Markdown', timeout=5)
    _mcp(ctx, 'copy_history_links', {'ids': [row.id]})
    ctx.wait(lambda: (ctx.clipboard_text() or '').strip() == row.link, 'copy_history_links copies the link', timeout=5)
    ctx.view('ui.show', {'view': 'history'})
    _mcp(ctx, 'drive_history', {'action': 'select', 'ids': [row.id]})
    ctx.wait(lambda: _mcp(ctx, 'drive_history', {'action': 'inspect'}).get('selectedIds') == [row.id],
             'drive_history selects the row in the window')
    ctx.frame('before')
    _delete(ctx, _mcp, 'delete_history_uploads', 'delete_history_uploads', row)
    ctx.frame('after')


@recipe('mcp.operations', needs=('upload-failed', 'mcp'), destinations=('local',), timeout=300, red=_object_gone)
def mcp_operations(ctx):
    """A failed upload is read, retried, copied; one still running is cancelled and leaves nothing on the server."""
    failed = ctx.fixture('upload-failed')
    ctx.expect(_mcp(ctx, 'get_operation', {'id': failed.operation_id})['state'] == 'failed', 'get_operation reads the failure')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('failed')
    def retried():
        # "This operation is still finishing" is the documented answer while it settles.
        if _mcp(ctx, 'get_operation', {'id': failed.operation_id}).get('settling'):
            return None
        return _mcp(ctx, 'retry_operation', {'id': failed.operation_id}) or True
    ctx.wait(retried, 'retry_operation is accepted', timeout=30)
    done = ctx.wait(lambda: (s if (s := _mcp(ctx, 'get_operation', {'id': failed.operation_id}))['state'] == 'completed' else None),
                    'the retry completes', timeout=60)
    link = _mcp(ctx, 'get_history_entry', {'id': failed.id})['link']
    ctx._agents = {'link': link}
    ctx.break_here()
    served = _fetch(ctx, link)
    ctx.expect(served['status'] == 200 and served['sha256'] == done['items'][0]['artifact']['sha256'],
               'after the retry the link serves the picture')
    _mcp(ctx, 'copy_result', {'id': failed.operation_id})
    ctx.wait(lambda: (ctx.clipboard_text() or '').strip() == link, 'copy_result copies the link', timeout=5)
    running = ctx.fixture('upload-in-flight')
    _mcp(ctx, 'cancel_operation', {'id': running.operation_id})
    ended = ctx.wait(lambda: (s if (s := _mcp(ctx, 'get_operation', {'id': running.operation_id}))['state'] in
                              ('cancelled', 'completed', 'failed', 'partial', 'interrupted') else None),
                     'the cancelled upload ends', timeout=90)
    ctx.expect(ended['state'] == 'cancelled', 'cancel_operation cancels it')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('after')


def _config_text(ctx):
    path = ctx.call('settings.get')['metadata']['path']
    ctx.expect(path.startswith(ctx.target.root + '/'), 'the configuration is the private one')
    return path, _python(ctx, 'from pathlib import Path\nprint(json.dumps(Path(V[0]).read_text()))', path)


@recipe('cli.settings', needs=('settings-multi-profile',), timeout=180, red=_config_back)
def cli_settings(ctx):
    """get, validate, patch, save, reorderProfiles and reload, each read back from the file on disk."""
    ctx.fixture('settings-multi-profile')
    ctx.view('ui.show', {'view': 'settings'})
    ctx.frame('before')
    path, original = _config_text(ctx)
    on_disk = lambda: json.loads(_config_text(ctx)[1])
    current = _cli(ctx, 'settings.get')
    ctx.expect([p['id'] for p in current['document']['profiles']] == [p['id'] for p in on_disk()['profiles']],
               'settings.get answers what the file holds')
    _cli(ctx, 'settings.validate', {'document': current['document']})
    bad = json.loads(json.dumps(current['document']))
    bad['preferences']['notifications'] = 'perhaps'
    refused = json.loads(ctx.cli('settings.validate', json.dumps({'document': bad}))['stdout'])
    ctx.expect(refused.get('ok') is False or (refused.get('result') or {}).get('valid') is False,
               'settings.validate refuses a document with a wrong value')
    wanted = not current['document']['preferences']['notifications']
    revision = lambda: _cli(ctx, 'settings.get')['metadata']['observedRevision']
    _cli(ctx, 'settings.patch', {'patch': {'preferences': {'notifications': wanted}}, 'expectedRevision': revision()})
    ctx._agents = {'config': [path, original]}
    ctx.break_here()
    ctx.expect(on_disk()['preferences']['notifications'] is wanted, 'settings.patch is in the file')
    order = [p['id'] for p in on_disk()['profiles']][::-1]
    _cli(ctx, 'settings.reorderProfiles', {'order': order, 'expectedRevision': revision()})
    ctx.expect([p['id'] for p in on_disk()['profiles']] == order, 'settings.reorderProfiles is in the file')
    document = _cli(ctx, 'settings.get')['document']
    document['preferences']['notifications'] = not wanted
    _cli(ctx, 'settings.save', {'document': document, 'expectedRevision': revision()})
    ctx.expect(on_disk()['preferences']['notifications'] is not wanted, 'settings.save is in the file')
    edited = on_disk()
    edited['preferences']['notifications'] = wanted
    _python(ctx, 'from pathlib import Path\nPath(V[0]).write_text(V[1])\nprint("true")', path, json.dumps(edited, indent=2))
    _cli(ctx, 'settings.reload')
    ctx.expect(_cli(ctx, 'settings.get')['document']['preferences']['notifications'] is wanted,
               'settings.reload takes a change another program made in the file')
    ctx.frame('after')


def _shown(ctx, name, role=None):
    query = {'owned': True, 'visible': True, 'showing': True, 'name': name}
    if role:
        query['role'] = role
    return bool(ctx.accessible(query))


@recipe('cli.ui', needs=('resident-lifecycle', 'file-dialog-fallback'), timeout=240, red=_other_view)
def cli_ui(ctx):
    """ui.show, ui.viewState, ui.history, ui.fileDialog and ui.quit, seen in the window and the process list."""
    lifecycle = ctx.fixture('resident-lifecycle')
    _cli(ctx, 'ui.show', {'view': 'history'})
    ctx.wait(lambda: _shown(ctx, 'History items and upload activity'), 'ui.show history puts History on the screen')
    ctx.expect('selectedIds' in _cli(ctx, 'ui.history', {'action': 'inspect'}), 'ui.history answers for that window')
    ctx.frame('history')
    _cli(ctx, 'ui.show', {'view': 'settings'})
    ctx.wait(lambda: _shown(ctx, 'Settings categories', 'list'), 'ui.show settings puts Settings on the screen')
    ctx.break_here()
    ctx.wait(lambda: _shown(ctx, 'Settings categories', 'list')
             and not _shown(ctx, 'History items and upload activity'), 'Settings is what the window shows', timeout=5)
    ctx.expect(_cli(ctx, 'ui.viewState')['state'] == 'ready', 'ui.viewState reads the window')
    ctx.frame('settings')
    _cli(ctx, 'ui.fileDialog', {'dialog': 'editImage', 'action': 'open'})
    ctx.wait(lambda: _cli(ctx, 'ui.fileDialog', {'dialog': 'editImage', 'action': 'inspect'})['open'], 'ui.fileDialog opens the chooser')
    ctx.frame('chooser')
    _cli(ctx, 'ui.fileDialog', {'dialog': 'editImage', 'action': 'cancel'})
    ctx.wait(lambda: not _cli(ctx, 'ui.fileDialog', {'dialog': 'editImage', 'action': 'inspect'})['open'], 'ui.fileDialog closes it')
    ctx.cli('ui.quit')
    ctx.wait(lifecycle.stopped, 'ui.quit ends put.gd')
    ctx.expect(not ctx.windows(), 'no put.gd window is left')
    ctx.frame('quit')
    lifecycle.launch()
    _cli(ctx, 'ui.show', {'view': 'history'})
    ctx.wait(lambda: _shown(ctx, 'History items and upload activity'), 'put.gd starts again')


PACKAGE = '''import hashlib,zipfile
from pathlib import Path
p=Path(V[0])
if not p.is_file(): print("null"); raise SystemExit
z=zipfile.ZipFile(p)
bad=z.testzip()
names=z.namelist()
text=b''.join(z.read(n) for n in names)
print(json.dumps(dict(sha256=hashlib.sha256(p.read_bytes()).hexdigest(),bad=bad,names=names,holds=[w.encode() in text for w in V[1]])))'''


def _packages(ctx, call, method, spell):
    """Save a package without and with file names, and read both with another program."""
    row = ctx.fixture('upload-failed')
    folder = ctx.target.root + '/files'
    ctx.shell('mkdir -p -- ' + shlex.quote(folder))
    preview = call(ctx, method, {'preview': True})
    ctx.expect(bool(preview), 'a preview answers')
    listed = lambda: _python(ctx, 'import os\nprint(json.dumps(sorted(os.listdir(V[0]))))', folder)
    held = listed()
    ctx.expect(not [n for n in held if n.endswith('.zip')], 'a preview writes nothing')
    plain, named = folder + '/plain.zip', folder + '/named.zip'
    saved = call(ctx, method, {'output': plain, spell('operation'): row.operation_id})
    ctx._agents = {'path': plain}
    ctx.break_here()
    read = _python(ctx, PACKAGE, plain, [row.name, row.operation_id])
    ctx.expect(read is not None and read['bad'] is None and read['sha256'] == saved['sha256'],
               'the package on disk opens and is the one the answer names')
    ctx.expect(read['holds'] == [False, True], 'the package has this upload and hides its file name')
    call(ctx, method, {'output': named, spell('operation'): row.operation_id, spell('includeNames'): True})
    ctx.expect(_python(ctx, PACKAGE, named, [row.name])['holds'] == [True], 'asked for file names, the package has them')
    return row


@recipe('cli.diagnostics', needs=('upload-failed',), destinations=('local',), timeout=240, red=_file_gone)
def cli_diagnostics(ctx):
    _packages(ctx, _cli, 'diagnostics.bundle', lambda name: name)
    logs = 'from pathlib import Path\nprint(sum(len(p.read_text()) for p in Path(V[0]).rglob("*.jsonl")))'
    before = _python(ctx, logs, ctx.target.root + '/state/putgd/logs')
    ctx.expect(before > 0, 'put.gd has written logs')
    _cli(ctx, 'logs.clear')
    ctx.expect(_python(ctx, logs, ctx.target.root + '/state/putgd/logs') < before, 'logs.clear empties the log files')
    ctx.view('ui.show', {'view': 'settings'})
    ctx.frame('after')


@recipe('mcp.diagnostics', needs=('upload-failed', 'mcp'), destinations=('local',), timeout=300, red=_file_gone)
def mcp_diagnostics(ctx):
    _packages(ctx, _mcp, 'create_diagnostics_bundle',
              lambda name: {'operation': 'operation_id', 'includeNames': 'include_names'}[name])
    target = _mcp(ctx, 'get_diagnostics_upload_target')
    ctx.expect(bool(target), 'get_diagnostics_upload_target answers')
    sent = _mcp(ctx, 'create_diagnostics_bundle', {'upload': True, 'copy_link': True})
    ctx.expect(not sent.get('uploadError') and bool(sent.get('link')), 'the package uploads')
    ctx.expect(_fetch(ctx, sent['link'])['sha256'] == sent['sha256'], 'the link serves the package')
    ctx.wait(lambda: ctx.clipboard_text() == sent['link'], 'its link is on the clipboard', timeout=5)
    ctx.view('ui.show', {'view': 'settings'})
    _mcp(ctx, 'settings_diagnostics', {'action': 'openPackage'})
    ctx.wait(lambda: _shown(ctx, 'Include file names*'), 'settings_diagnostics opens the package dialog')
    ctx.frame('package')
    _mcp(ctx, 'settings_diagnostics', {'action': 'closePackage'})
    logs = 'from pathlib import Path\nprint(sum(len(p.read_text()) for p in Path(V[0]).rglob("*.jsonl")))'
    before = _python(ctx, logs, ctx.target.root + '/state/putgd/logs')
    _mcp(ctx, 'clear_logs')
    ctx.expect(_python(ctx, logs, ctx.target.root + '/state/putgd/logs') < before, 'clear_logs empties the log files')


# Albums. A destination needs its page check before it can show one.

def _album_ready(ctx, count=2):
    server = ctx.fixture('loopback-s3')
    from tools.lab.surface_driver.fixtures.uploads import submit
    rows = [submit(ctx._fixture_manager.scope, remote=True) for _ in range(count)]
    ctx.view('ui.show', {'view': 'destinations'})
    _cli(ctx, 'ui.encryptedLinks', {'action': 'test', 'profileId': server.profile_id})
    ctx.wait(lambda: _cli(ctx, 'ui.encryptedLinks', {'action': 'inspect', 'profileId': server.profile_id})['check'] == 'passed',
             'the destination passes its page check', timeout=60)
    ctx.frame('check')
    return server, rows


def _album_open(ctx, operation, title, captions):
    """The album another program gets from its link: a page that has the title and the captions."""
    done = _finished(ctx, operation)
    ctx.expect(done['state'] == 'completed', 'the album uploads')
    entry = next(r for r in _cli(ctx, 'history.list', {'limit': 20})['records'] if r.get('operationId') == operation)
    link = _cli(ctx, 'history.detail', {'id': entry['id']})['link']
    ctx._agents = {'link': link}
    ctx.break_here()
    page = _fetch(ctx, link, holds=[title, *captions])
    ctx.expect(page['status'] == 200 and page['html'], 'the album link opens a page')
    ctx.expect(all(page['holds']), 'the page has the title and every caption')
    return entry['id'], link


@recipe('cli.page', needs=SERVER, destinations=('local',), timeout=300, red=_object_gone)
def cli_page(ctx):
    server, rows = _album_ready(ctx)
    title = 'Album from the command line'
    shared = _answer(ctx, ctx.cli('page', 'share', rows[0].id + ':First step', rows[1].id + ':Second step',
                                  '--title', title, '--profile', server.profile_id))
    identity, _ = _album_open(ctx, shared['operationId'], title, ['First step', 'Second step'])
    read = _answer(ctx, ctx.cli('page', 'inspect', identity))
    ctx.expect(read['title'] == title and [i['caption'] for i in read['items']] == ['First step', 'Second step'],
               'page inspect reads the album back')
    ctx.expect([i['historyId'] for i in read['items']] == [r.id for r in rows], 'in the order given')
    draft = _cli(ctx, 'page.addToDraft', {'historyIds': [rows[0].id]})
    ctx.expect(len(draft['rows']) == 1, 'page.addToDraft adds to the unfinished album')
    _cli(ctx, 'page.draft', {'action': 'discard'})
    ctx.expect(not _cli(ctx, 'page.draft', {'action': 'get'})['rows'], 'page.draft discard empties it')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('after')


@recipe('mcp.share-page', 'mcp.inspect-page', needs=SERVER + ('mcp',), destinations=('local',), timeout=300, red=_object_gone)
def mcp_share_page(ctx):
    server, rows = _album_ready(ctx)
    title, captions = 'Album from an agent', ['Before the change', 'After the change']
    shared = _mcp(ctx, 'share_page', {'items': [{'history_id': r.id, 'caption': c} for r, c in zip(rows, captions)],
                                      'title': title, 'profile_id': server.profile_id})
    identity, _ = _album_open(ctx, shared['operationId'], title, captions)
    read = _mcp(ctx, 'inspect_page', {'id': identity})
    ctx.expect(read['title'] == title and [i['caption'] for i in read['items']] == captions and not read['encrypted'],
               'inspect_page reads the album back')
    kept = [(d.get('artifact') or d)['sha256'] for d in (_cli(ctx, 'history.detail', {'id': r.id}) for r in rows)]
    ctx.expect([i['sha256'] for i in read['items']] == kept, 'with the pictures in the order given')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('after')


def _draft_emptied(ctx):
    _cli(ctx, 'page.draft', {'action': 'discard'})


@recipe('mcp.page-draft', 'mcp.page-add-to-draft', needs=('history_pair', 'image', 'mcp'), timeout=240, red=_draft_emptied)
def mcp_page_draft(ctx):
    """The unfinished album an agent builds is the one the album window shows."""
    ids = ctx.fixture('history_pair').ids
    added = _mcp(ctx, 'page_draft', {'action': 'add', 'history_ids': ids})
    ctx.expect(sorted(r['historyId'] for r in added['rows']) == sorted(ids), 'add takes History items')
    added = _mcp(ctx, 'page_draft', {'action': 'add', 'paths': [ctx.fixture('image').path]})
    ctx.expect(len(added['rows']) == 3 and bool(added['draft']['rows'][2].get('copyId')), 'add takes an image file')
    draft = added['draft']
    draft['title'] = 'Built by an agent'
    draft['rows'] = draft['rows'][::-1]
    draft['rows'][0]['caption'] = 'The image file, now first'
    _mcp(ctx, 'page_draft', {'action': 'set', 'draft': draft, 'revision': added['revision']})
    ctx.expect(_mcp(ctx, 'page_draft', {'action': 'set', 'draft': draft, 'revision': added['revision']},
                    refused='page_draft_conflict')['code'] == 'page_draft_conflict', 'a set from an old read changes nothing')
    ctx.break_here()
    window = _mcp(ctx, 'drive_page_composer', {'action': 'open'})
    ctx.wait(lambda: _shown(ctx, 'Built by an agent') or any(
        'Built by an agent' == (n.get('text') or '') for n in ctx.accessible({'owned': True, 'visible': True, 'showing': True,
                                                                              'role': 'text'})),
             'the album window shows the title on the screen')
    ctx.expect(len(window['rows']) == 3 and window['rows'][0]['caption'] == 'The image file, now first',
               'the album window lists the three pictures in the new order')
    ctx.frame('window')
    _mcp(ctx, 'drive_page_composer', {'action': 'close'})
    _mcp(ctx, 'page_draft', {'action': 'discard'})
    ctx.expect(not _mcp(ctx, 'page_draft', {'action': 'get'})['rows'], 'discard empties the album')


@recipe('mcp.page-composer', needs=SERVER + ('mcp',), destinations=('local',), timeout=360, red=_object_gone)
def mcp_page_composer(ctx):
    server, rows = _album_ready(ctx)
    drive = lambda action, **fields: _mcp(ctx, 'drive_page_composer', {'action': action, **fields})
    drive('open')
    drive('add', history_ids=[r.id for r in rows])
    state = ctx.wait(lambda: (s if len((s := drive('inspect'))['rows']) == 2 else None), 'the window lists both pictures')
    first, second = [r['historyId'] for r in state['rows']]
    drive('move', from_index=0, to_index=1)
    drive('title', text='Made in the window')
    drive('caption', index=0, text='Now on top')
    drive('destination', profile_id=server.profile_id)
    state = drive('inspect')
    ctx.expect([r['historyId'] for r in state['rows']] == [second, first], 'move changes the order')
    ctx.expect(state['shareEnabled'] is True, 'Share is on: ' + str(state.get('shareReason', '')))
    ctx.frame('window')
    asked = drive('remove', index=0)
    ctx.expect(bool(asked.get('confirm')) and len(drive('inspect')['rows']) == 2, 'removing a captioned picture asks first')
    operation = drive('share')['operationId']
    identity, _ = _album_open(ctx, operation, 'Made in the window', ['Now on top'])
    ctx.expect(_mcp(ctx, 'inspect_page', {'id': identity})['items'][0]['historyId'] == second, 'the shared album keeps the order')
    ctx.wait(lambda: not _mcp(ctx, 'page_draft', {'action': 'get'})['rows'], 'sharing empties the unfinished album')
    drive('close')


def _marks_gone(ctx):
    _cli(ctx, 'editor.apply', {'id': ctx._agents['editor'], 'commands': [{'op': 'undo'}]})


@recipe('mcp.editor-destination', needs=SERVER + ('image', 'mcp'), destinations=('local',), timeout=240, red=_object_gone)
def mcp_editor_destination(ctx):
    """An edit that would only be saved here uploads where the agent sends it."""
    server = ctx.fixture('loopback-s3')
    current = ctx.call('settings.get')
    ctx.call('settings.patch', {'patch': {'actions': {'edit': {'destination': 'local', 'profileId': None}}},
                                'expectedRevision': current['metadata']['acceptedRevision']})
    opened = _mcp(ctx, 'open_editor', {'source': 'file', 'path': ctx.fixture('image').path})['operationId']
    ctx.wait(lambda: _mcp(ctx, 'get_editor', {'id': opened})['phase'] == 'editing', 'the editor opens')
    try:
        _mcp(ctx, 'choose_editor_destination', {'id': opened, 'profile_id': 'no-such-place'}, refused='profile_not_found')
        _mcp(ctx, 'choose_editor_destination', {'id': opened, 'profile_id': server.profile_id})
        ctx.wait(lambda: _shown(ctx, '*Synthetic loopback S3*'), 'the editor names the destination')
        ctx.frame('editor')
        _mcp(ctx, 'submit_editor', {'id': opened})
    except BaseException:
        ctx.call('editor.cancel', {'id': opened})
        raise
    done = _finished(ctx, opened)
    ctx.expect(done['state'] == 'completed', 'the edit uploads')
    entry = next(r for r in _cli(ctx, 'history.list', {'limit': 10})['records'] if r.get('operationId') == opened)
    detail = _cli(ctx, 'history.detail', {'id': entry['id']})
    ctx._agents = {'link': detail['link']}
    ctx.break_here()
    served = _fetch(ctx, detail['link'])
    ctx.expect(served['status'] == 200 and served['sha256'] == (detail.get('artifact') or detail)['sha256'],
               'the chosen destination serves the edited picture')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('after')
