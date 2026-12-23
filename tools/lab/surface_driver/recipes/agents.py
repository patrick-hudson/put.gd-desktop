"""What putgd-cli and the MCP helper do, checked from outside put.gd: the file, the link, the clipboard, the window.

Every command goes through the installed putgd-cli or a real MCP client session. The answer alone never
passes a recipe: each one ends on something another program can see. Uploads go to the loopback S3 server.
"""
from __future__ import annotations

import json
import shlex
import time

from tools.lab.surface_driver.api import RecipeFailed, recipe
from . import in_turn
from .history import _selected_page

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


PARTED = 65 * 1024 * 1024    # put.gd sends a file in parts from 64 MiB on
HELD = 20 * 1024 * 1024      # more than one part of 16 MiB
PARTS = '''import re,urllib.request,urllib.error
def get(path):
    try:
        with urllib.request.urlopen(V[0]+path,timeout=10) as reply: return reply.status,reply.read().decode(errors="replace")
    except urllib.error.HTTPError as error: return error.code,""
begun=[e["object"] for e in json.loads(get("/__events")[1]) if e["method"]=="POST" and e["multipart"]]
print(json.dumps(dict(received=int(get("/__received")[1]),
                      open=len(re.findall("<Upload>",get("/"+begun[-1].split("/")[0]+"?uploads")[1])) if begun else 0,
                      stored=get("/"+begun[-1])[0] if begun else None)))'''


def _parted(ctx, server):
    """The upload in parts as the server has it: bytes received, uploads still open, and the answer to asking for the file."""
    return _python(ctx, PARTS, server.endpoint)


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


def _not_chosen(ctx):
    """Red run: the edit goes to the destination of the settings, as if choosing another one had done nothing."""
    _mcp(ctx, 'choose_editor_destination', {'id': ctx._agents['editor'], 'profile_id': ctx._agents['first']})


def _object_back(ctx):
    _fetch(ctx, ctx._agents['link'], 'PUT', 'somebody put it back')


def _file_gone(ctx):
    _python(ctx, 'import os\nos.unlink(V[0])\nprint("true")', ctx._agents['path'])


def _config_back(ctx):
    _python(ctx, 'from pathlib import Path\nPath(V[0]).write_text(V[1])\nprint("true")', *ctx._agents['config'])


def _other_view(ctx):
    ctx.call('ui.show', {'view': 'history'})


def _copies(ctx, copy, link, shows, names=None):
    """COPY puts exactly the link on the clipboard. Before it there is another program's text, which a red run still finds."""
    other, writer = 'copied by another program', 'wl-copy --type text/plain' if ctx.profile['session'] == 'wayland' else 'xclip -selection clipboard'
    ctx.shell('printf %s ' + shlex.quote(other) + ' | ' + writer + ' >/dev/null 2>&1')
    ctx.wait(lambda: ctx.clipboard_text() == other, "another program's text is on the clipboard", timeout=5)

    def seen():
        has = lambda: (ctx.clipboard_text() or '').strip() == link
        try:
            ctx.wait(has, shows, timeout=5)
        finally:
            in_turn.found(ctx, the_link_is_on_the_clipboard=has(), text_of_another_program_is_there=ctx.clipboard_text() == other)
    in_turn.act(ctx, copy, seen, shows=shows, names=names)


def _dead(ctx, link):
    ctx.expect(_fetch(ctx, link)['status'] == 404, 'the link no longer serves the file')


def _delete(ctx, call, prepare, confirm, row):
    """Delete the upload in two steps, as the command asks for them; _dead then looks at the link."""
    link = row.link
    ctx._agents = {'link': link}
    before = _fetch(ctx, link)
    ctx.expect(before['status'] == 200 and before['bytes'] > 0, 'the link serves the upload before the delete')
    asked = call(ctx, prepare, {'ids': [row.id]})
    ctx.expect(_fetch(ctx, link)['status'] == 200, 'asking what would be deleted deletes nothing')
    begun = call(ctx, confirm, {'ids': [row.id], 'acknowledgement': asked['acknowledgement']})
    state = _finished(ctx, begun.get('deleteOperationId') or begun.get('operationId') or begun['id'], 'delete')
    ctx.expect(state['state'] == 'completed', 'the delete completes')


@recipe('cli.history', needs=UPLOAD, destinations=('local',), timeout=300, red=in_turn.red)
@in_turn.check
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
    _copies(ctx, lambda: _cli(ctx, 'history.copyLink', {'id': row.id}), row.link, 'history.copyLink puts the link on the clipboard')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('before')
    _delete(ctx, _cli, 'delete.prepare', 'delete.confirm', row)

    def dead():
        in_turn.found(ctx, after_the_delete_the_link_answers=_fetch(ctx, row.link)['status'])
        _dead(ctx, row.link)
    in_turn.look(ctx, lambda: _object_back(ctx), dead, shows='the link no longer serves the file')
    ctx.frame('after')
    in_turn.end(ctx)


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
    ctx.break_here()
    _dead(ctx, row.link)
    ctx.frame('after')


ENDED = ('completed', 'failed', 'partial', 'cancelled', 'interrupted')


@recipe('mcp.operations', needs=('upload-failed', 'mcp'), destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def mcp_operations(ctx):
    """A failed upload is read, retried, copied; one still running is cancelled and leaves nothing on the server.
    A red run looks before each command is sent."""
    failed = ctx.fixture('upload-failed')
    state = lambda identity: _mcp(ctx, 'get_operation', {'id': identity})['state']
    ctx.expect(state(failed.operation_id) in ('failed', 'partial'), 'get_operation reads the failure')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('failed')

    def retry():
        def accepted():
            # "This operation is still finishing" is the documented answer while it settles.
            if _mcp(ctx, 'get_operation', {'id': failed.operation_id}).get('settling'):
                return None
            return _mcp(ctx, 'retry_operation', {'id': failed.operation_id}) or True
        ctx.wait(accepted, 'retry_operation is accepted', timeout=30)
        sent.append(True)
    sent, completed, serves = [], 'after retry_operation get_operation says completed', 'after the retry the link serves the picture'

    def read():
        try:
            ctx.wait(lambda: state(failed.operation_id) == 'completed', completed, timeout=60 if sent else 2)
        finally:
            in_turn.found(ctx, get_operation_says=state(failed.operation_id))
    in_turn.act(ctx, retry, read, shows=completed)
    link = _mcp(ctx, 'get_history_entry', {'id': failed.id})['link']
    ctx._agents = {'link': link}
    picture = _mcp(ctx, 'get_operation', {'id': failed.operation_id})['items'][0]['artifact']['sha256']

    def served():
        got = _fetch(ctx, link)
        in_turn.found(ctx, the_link_answers=got['status'], it_is_the_picture=got['sha256'] == picture)
        ctx.expect(got['status'] == 200 and got['sha256'] == picture, serves)
    in_turn.look(ctx, lambda: _object_gone(ctx), served, shows=serves)
    _copies(ctx, lambda: _mcp(ctx, 'copy_result', {'id': failed.operation_id}), link, 'copy_result copies the link')

    server = ctx.fixture('loopback-s3')
    limits = {'maxFileBytes': 2 * PARTED, 'maxBatchBytes': 2 * PARTED, 'pendingArtifactBytes': 4 * PARTED}
    ctx.call('settings.patch', {'patch': {'limits': limits}, 'expectedRevision': ctx.call('settings.get')['metadata']['acceptedRevision']})
    path = ctx.target.root + '/files/parted.bin'
    _python(ctx, 'import os\nos.makedirs(os.path.dirname(V[0]),exist_ok=True)\nwith open(V[0],"wb") as f: f.truncate(V[1])\nprint("true")', path, PARTED)
    server.control(holdBytes=HELD)
    cancelled, nothing = 'cancel_operation cancels it', 'the server has no part of the cancelled upload and no file'
    try:
        running = _mcp(ctx, 'upload_files', {'paths': [path], 'profile_id': server.profile_id})['operationId']
        ctx.wait(lambda: (h := _parted(ctx, server))['open'] and h['received'] >= HELD, 'the server has the first parts of the upload', timeout=60)

        def cancel():
            _mcp(ctx, 'cancel_operation', {'id': running})
            ctx.wait(lambda: state(running) in ENDED, 'the cancelled upload ends', timeout=90)
            server.control()    # the server goes on taking bytes, so that anything still being sent would arrive
            ctx.shell('sleep 4')

        def ended():
            said = state(running)
            in_turn.found(ctx, the_big_upload_is=said)
            ctx.expect(said == 'cancelled', cancelled)

        def empty():
            left = _parted(ctx, server)
            in_turn.found(ctx, uploads_still_open_on_the_server=left['open'], asked_for_the_file_the_server_says=left['stored'])
            ctx.expect(not left['open'] and left['stored'] == 404, nothing)
        # One cancel for both tests: a red run has both look before it is sent.
        in_turn.act(ctx, lambda: in_turn.act(ctx, cancel, empty, shows=nothing), ended, shows=cancelled)
    finally:
        server.control()
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('after')
    ctx.note('History has ' + json.dumps([[r.get('id'), r.get('status') or r.get('uploadStatus')] for r in _cli(ctx, 'history.list', {'limit': 10})['records']]))
    in_turn.end(ctx)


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
    # Not by its list: that isn't there while History is empty.
    ctx.wait(lambda: _selected_page(ctx, 'History'), 'ui.show history puts History on the screen')
    ctx.expect('selectedIds' in _cli(ctx, 'ui.history', {'action': 'inspect'}), 'ui.history answers for that window')
    ctx.frame('history')
    _cli(ctx, 'ui.show', {'view': 'settings'})
    ctx.wait(lambda: _shown(ctx, 'Settings categories', 'list'), 'ui.show settings puts Settings on the screen')
    ctx.break_here()
    ctx.wait(lambda: _shown(ctx, 'Settings categories', 'list')
             and _selected_page(ctx, 'Settings'), 'Settings is what the window shows', timeout=5)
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
    ctx.wait(lambda: _selected_page(ctx, 'History'), 'put.gd starts again')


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


OPERATIONS = 'import zipfile\nprint(json.dumps([o["id"] for o in json.loads(zipfile.ZipFile(V[0]).read("operations.json"))]))'


@recipe('cli.diagnostics', needs=('upload-failed',), destinations=('local',), timeout=420, red=in_turn.red)
@in_turn.check
def cli_diagnostics(ctx):
    """diagnostics.bundle with each of its options, read by another program, from the server and from the clipboard; and logs.clear.
    Not shown here: diagnostics.reveal (Show in folder), which the check of the saved package in Settings shows."""
    from .settings import clipboard_text
    row = ctx.fixture('upload-failed')
    began = time.monotonic()
    server, folder, turn, spoil = ctx.fixture('loopback-s3'), ctx.target.root + '/files', iter(range(1, 40)), []
    ctx.shell('mkdir -p -- ' + shlex.quote(folder))
    ctx.expect(bool(_cli(ctx, 'diagnostics.bundle', {'preview': True})), 'a preview answers')
    held = _python(ctx, 'import os\nprint(json.dumps(sorted(os.listdir(V[0]))))', folder)
    ctx.expect(not [name for name in held if name.endswith('.zip')], 'a preview writes nothing')

    def bundle(*flags):
        path = '%s/package%d.zip' % (folder, next(turn))
        # The options as a person types them; ctx.cli() sends the same request without them.
        command = ['putgd-cli', '--socket', ctx.target.socket, 'diagnostics.bundle', *flags, '--output', path]
        return path, _answer(ctx, ctx.shell(shlex.join(command), timeout=90))

    def option(right, instead, told, holds, shows):
        """The package made with the RIGHT flags; in a red run put.gd gets others INSTEAD, as if it paid no attention to the one that counts."""
        flags = [right]

        def seen():
            path, saved = bundle(*flags[0])
            has = holds(path, saved)
            in_turn.found(ctx, asked_for=told, right=has)
            ctx.expect(has, shows)
        in_turn.look(ctx, lambda: flags.__setitem__(0, instead), seen, lambda: flags.__setitem__(0, right), shows=shows)
    one = ('--operation', row.operation_id)

    def on_the_disk():
        path, saved = bundle(*one)
        if spoil:
            _python(ctx, 'import os\nos.unlink(V[0])\nprint("true")', path)
        read = _python(ctx, PACKAGE, path, [])
        right = read is not None and read['bad'] is None and read['sha256'] == saved['sha256']
        in_turn.found(ctx, asked_for='a package', the_file_on_the_disk='opens, and is the one of the answer' if right else 'missing or another')
        ctx.expect(right, 'the package on disk opens and is the one the answer names')
    in_turn.look(ctx, lambda: spoil.append(1), on_the_disk, spoil.clear, shows='the package on disk opens and is the one the answer names')
    words = lambda path, *text: _python(ctx, PACKAGE, path, list(text))['holds']
    option(one, one + ('--include-names',), 'one upload', lambda path, _: words(path, row.name, row.operation_id) == [False, True],
           'the package has this upload and hides its file name')
    option(one + ('--include-names',), one, 'one upload, with file names', lambda path, _: words(path, row.name) == [True],
           'asked for file names, the package has them')
    listed = lambda path: row.operation_id in _python(ctx, OPERATIONS, path)
    time.sleep(max(0, 65 - (time.monotonic() - began)))     # until the upload is more than a minute old
    option(('--since', '1d'), ('--since', '1m'), 'the last day', lambda path, _: listed(path), 'a package of the last day lists the upload')
    option(('--since', '1m'), ('--since', '1d'), 'the last minute', lambda path, _: not listed(path), 'a package of the last minute leaves the older upload out')

    # The last upload to this destination was refused, so put.gd sends no package there until one gets through.
    _cli(ctx, 'operation.retry', {'id': row.operation_id})
    ctx.wait(lambda: _cli(ctx, 'operation.inspect', {'id': row.operation_id})['state'] == 'completed', 'the refused upload goes through', timeout=60)
    current = ctx.call('settings.get')
    first = next(profile for profile in current['document']['profiles'] if profile['id'] == server.profile_id)
    second = json.loads(json.dumps(first))
    second.update(id=first['id'] + '-second', label='The second place')
    second['settings']['objectPrefix'] = first['settings']['objectPrefix'] + 'second/'
    ctx.call('settings.patch', {'patch': {'profiles': [first, second]}, 'expectedRevision': current['metadata']['acceptedRevision']})
    job = ctx.call('setup.unlockCredentials', {'profileId': second['id'], 'expectedRevision': ctx.call('settings.get')['metadata']['observedRevision']})['setupId']
    ctx.wait(lambda: ctx.call('setup.inspect', {'id': job})['state'] == 'completed', 'the second destination has its credentials', timeout=30)

    def served(saved):
        if not saved.get('link'):
            return False
        if spoil:
            ctx._agents = {'link': saved['link']}
            _object_gone(ctx)
        return _fetch(ctx, saved['link'])['sha256'] == saved['sha256']

    def uploaded():
        right = served(bundle(*one, '--upload')[1])
        in_turn.found(ctx, asked_for='a package that is uploaded', its_link_gives_back_the_same_file=right)
        ctx.expect(right, 'the link serves the package')
    in_turn.look(ctx, lambda: spoil.append(1), uploaded, spoil.clear, shows='the link serves the package')
    there = one + ('--upload', '--profile', second['id'])
    option(there, one + ('--upload',), 'the second destination', lambda _, saved: '/second/' in (saved.get('link') or '') and served(saved),
           'the package goes to the destination that is named')

    def on_the_clipboard(_, saved):
        try:
            ctx.wait(lambda: clipboard_text(ctx) == saved['link'], 'a moment for the clipboard', timeout=5)
        except RecipeFailed:
            return False
        return True
    option(there + ('--copy-link',), there, 'a copied link', on_the_clipboard, 'its link is on the clipboard')

    logs, size = ctx.target.root + '/state/putgd/logs', 'from pathlib import Path\nprint(sum(len(p.read_text()) for p in Path(V[0]).rglob("*.jsonl")))'
    before = _python(ctx, size, logs)
    ctx.expect(before > 0, 'put.gd has written logs')

    def cleared():
        now = _python(ctx, size, logs)
        in_turn.found(ctx, asked_for='logs.clear', characters_in_the_logs_before=before, now=now)
        ctx.expect(now < before, 'logs.clear empties the log files')
    in_turn.act(ctx, lambda: _cli(ctx, 'logs.clear'), cleared, shows='logs.clear empties the log files')
    ctx.view('ui.show', {'view': 'settings'})
    ctx.frame('after')
    in_turn.end(ctx)


@recipe('mcp.diagnostics', needs=('upload-failed', 'mcp'), destinations=('local',), timeout=300, red=_file_gone)
def mcp_diagnostics(ctx):
    failed = _packages(ctx, _mcp, 'create_diagnostics_bundle',
                       lambda name: {'operation': 'operation_id', 'includeNames': 'include_names'}[name])
    # The last upload to this destination was refused: put.gd doesn't send the package there.
    kept = _mcp(ctx, 'create_diagnostics_bundle', {'upload': True})
    ctx.expect(kept.get('uploadError', {}).get('code') == 'diagnostics_destination_failing',
               'the package is not sent to a destination that just refused an upload')
    _mcp(ctx, 'retry_operation', {'id': failed.operation_id})
    ctx.wait(lambda: _mcp(ctx, 'get_operation', {'id': failed.operation_id})['state'] == 'completed', 'the refused upload goes through', timeout=60)
    target = _mcp(ctx, 'get_diagnostics_upload_target')
    ctx.expect(bool(target), 'get_diagnostics_upload_target answers')
    sent = _mcp(ctx, 'create_diagnostics_bundle', {'upload': True, 'copy_link': True})
    ctx.expect(not sent.get('uploadError') and bool(sent.get('link')),
               'the package uploads ' + str((sent.get('uploadError') or {}).get('code', '')))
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


@recipe('mcp.editor-destination', needs=SERVER + ('image', 'mcp'), destinations=('local',), timeout=240, red=_not_chosen)
def mcp_editor_destination(ctx):
    """An edit meant for one destination uploads to the other one, where the agent sends it."""
    server = ctx.fixture('loopback-s3')
    current = ctx.call('settings.get')
    first = next(p for p in current['document']['profiles'] if p['id'] == server.profile_id)
    second = json.loads(json.dumps(first))
    second.update(id=first['id'] + '-second', label='The second place')
    second['settings']['objectPrefix'] = first['settings']['objectPrefix'] + 'second/'
    ctx.call('settings.patch', {'patch': {'profiles': [first, second],
                                          'actions': {'edit': {'destination': 'upload', 'profileId': first['id']}}},
                                'expectedRevision': current['metadata']['acceptedRevision']})
    now = ctx.call('settings.get')
    job = ctx.call('setup.unlockCredentials', {'profileId': second['id'], 'expectedRevision': now['metadata']['observedRevision']})['setupId']
    ctx.wait(lambda: ctx.call('setup.inspect', {'id': job})['state'] == 'completed', 'the second destination has its credentials', timeout=30)
    opened = _mcp(ctx, 'open_editor', {'source': 'file', 'path': ctx.fixture('image').path})['operationId']
    ctx.wait(lambda: _mcp(ctx, 'get_editor', {'id': opened})['phase'] == 'editing', 'the editor opens')
    try:
        _mcp(ctx, 'choose_editor_destination', {'id': opened, 'profile_id': 'no-such-place'}, refused='destination_unavailable')
        _mcp(ctx, 'choose_editor_destination', {'id': opened, 'profile_id': second['id']})
        ctx.wait(lambda: _shown(ctx, '*The second place*'), 'the editor names the destination')
        ctx.frame('editor')
        ctx._agents = {'editor': opened, 'first': first['id']}
        ctx.break_here()
        _mcp(ctx, 'submit_editor', {'id': opened})
    except BaseException:
        ctx.call('editor.cancel', {'id': opened})
        raise
    done = _finished(ctx, opened)
    ctx.expect(done['state'] == 'completed', 'the edit uploads')
    entry = next(r for r in _cli(ctx, 'history.list', {'limit': 10})['records'] if r.get('operationId') == opened)
    detail = _cli(ctx, 'history.detail', {'id': entry['id']})
    ctx.expect('/second/' in detail['link'], 'the link is on the chosen destination')
    served = _fetch(ctx, detail['link'])
    ctx.expect(served['status'] == 200 and served['sha256'] == (detail.get('artifact') or detail)['sha256'],
               'the chosen destination serves the edited picture')
    ctx.view('ui.show', {'view': 'history'})
    ctx.frame('after')
