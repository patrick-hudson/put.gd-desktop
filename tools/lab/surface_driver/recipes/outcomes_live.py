"""Tier 1 Phase B: real region input, cloud bytes, copied link and UI cleanup.

Only builder guests admitted by #726 can resolve this lane's provider fixture.
No preuploaded result, fake endpoint, direct provider delete or account sign-in.
"""
import contextlib
import io
import json
import sys
import time
from urllib.parse import urlsplit

from ..api import RecipeBlocked, RecipeFailed, recipe
from ..browser import default_browser, open_and_verify, live_download_digest, live_link_unavailable
from ..catalog import image_modules
from ..fixtures.live_outcomes import (IMGUR_BROWSER, IMGUR_CHALLENGE, IMGUR_PAGE_CHANGED, R2_CUSTOM_DOMAIN,
                                     capture_name, imgur_check, imgur_failure, provider, verify_imgur,
                                     verify_presigned, verify_r2, verify_s3, reconcile_refused_s3)
from ..probe import normalize_role
from . import history, outcomes, selectors


def _owned(ctx, service, detail, oid):
    """Do not let a failed byte oracle's finalizer delete a foreign receipt."""
    receipt = detail['receipt']
    destination = receipt['destination']
    ctx.expect(detail['operationId'] == oid and destination['profileId'] == service.profile_id
               and (destination.get('credentials') or {}).get('reference') == service.credential_reference,
               'cleanup receipt belongs to this exact operation and bridged destination')
    if ctx.destination == 's3':
        # Only a key inside this campaign's prefix may replace the marker's key; a rejected receipt leaves the
        # planned key in place. Then require it to be the one recorded before publishing (a unique prefix and
        # name leave nothing to rename).
        kind = 'cloudflare-r2' if service.get('r2') else 's3'
        if (destination['providerId'] == kind and destination['settings']['objectPrefix'] == service.prefix
                and receipt['objectReference']['key'].startswith(service.prefix)):
            service.pending.record_key(receipt['objectReference']['key'])
        ctx.expect(destination['providerId'] == kind and destination['settings']['objectPrefix'] == service.prefix
                   and receipt['objectReference']['key'].startswith(service.prefix),
                   'cleanup cannot leave the new S3 campaign prefix')
        ctx.expect(receipt['objectReference']['key'] == service.object_key,
                   'stored object key equals the exact key recorded before publication')
    elif ctx.destination == 'imgur':
        ctx.expect(destination['providerId'] == 'imgur' and destination['settings'].get('account') == 'anonymous',
                   'cleanup cannot leave the anonymous Imgur destination')
    else:
        ctx.expect(destination['providerId'] == 'proton-drive'
                   and destination['settings']['folderUid'] == service.folder_uid,
                   'cleanup cannot leave the newly created Proton folder')


DELETION_SETTLED = ('removed', 'already_missing', 'failed', 'unknown', 'changed', 'version_retained',
                    'hidden_version_retained', 'unsupported_safe_removal')


@contextlib.contextmanager
def _step(ctx, where):
    """A failed expectation inside names WHERE (pass and step) in one note, failed_step=… (#2051).

    The nightly row's reason is that note when there is one, not the whole note string, whose
    earlier passes' counters (cloudfront_after_delete_status=200, say) read like the cause.
    """
    try:
        yield
    except RecipeFailed as error:
        if not getattr(error, 'step_noted', False):
            error.step_noted = True
            # One "; "-separated note: the failure's own text keeps commas only.
            # The runner's exception redactor, as for every failure it reports.
            ctx.note('failed_step='+where+': '+ctx.evidence.redactor.exception(error).replace(';', ','))
        raise


def _deletion_outcome(detail):
    """The settled History deletion as status and error codes only: no message, link or key ID."""
    error = detail.get('remoteError') or {}
    details = error.get('details') or {}
    parts = ['status='+str(detail.get('remoteStatus'))]
    if error.get('code'):
        parts.append('error='+str(error['code']))
    for name, key in (('stage', 'requestStage'), ('curl', 'curlCode'), ('http', 'httpStatus')):
        if key in details:
            parts.append(name+'='+str(details[key]))
    return ', '.join(parts)


def _retry_deletion(ctx, current):
    """An unresolved delete leaves Retry deletion, not the first-delete button."""
    ctx.call('delete.retry', {'id': current['deleteOperationId']})
    ctx.note('deletion_retried=1')
    # The retry is answered before it runs, so the status it started from can still be read back.
    settled = [status for status in DELETION_SETTLED if status != current['remoteStatus']]
    return ctx.wait(lambda: (d if (d := ctx.call('history.detail', {'id': current['id']})).get('remoteStatus')
                             in settled else None), 'retried deletion settled', timeout=90)


def _delete_from_row_menu(ctx, detail):
    """Delete from destination… in the exact row's own menu, as history_delete does.

    On labwc every capture of History (the driver places it by its own pixels) puts its details
    pane back at the top, so the pane's button, below the window's end, cannot be scrolled to.
    """
    history._search(ctx, history._distinct_text(ctx, detail))
    ctx.wait(lambda: history._state(ctx)['rows'] == 1, 'the live row is the one row shown')
    node = history._searched_row_node(ctx)
    history._click_history_node(ctx, {'role': 'list item', 'name': node['name']})
    ctx.wait(lambda: history._state(ctx)['selectedIds'] == [detail['id']], 'the live row is selected with real input')
    history._focus_items(ctx)
    ctx.keys('Shift+F10')
    history._wait_menu(ctx, 'Delete from destination…')
    ctx.click('text:Delete from destination…', window='historyRowMenu')


# History's captions the Proton cleanup presses (src/strings/en/history.toml: history.window.revoke_link and
# history.model.finish_share_link; the test holds them equal). Qt 6.4 publishes no objectName for either button.
REVOKE_LINK = 'Revoke link…'
FINISH_SHARE_LINK = 'Finish share link'
OPERATION_SETTLED = ('completed', 'partial', 'failed', 'cancelled', 'interrupted')


def _finish_share_link(ctx, current):
    """Press History's Finish share link for a row whose link ended unknown, so cleanup can revoke it (#2493).

    Revoke link… stays disabled while no link is known. Waits for the retry to start (a new share
    operation, or the capture operation running again), then for it to settle; any failure leaves the
    row as it was, and the caller retains the guest as before.
    """
    oid, before = current.get('operationId'), current.get('shareOperationId')
    ctx.expect(bool(oid), 'unfinished share link row names its operation')
    ctx.click('text:'+FINISH_SHARE_LINK, window='history')
    ctx.note('finish_share_link_count=1')
    def started():
        d = ctx.call('history.detail', {'id': current['id']})
        if d.get('linkAvailable') or (d.get('shareOperationId') or before) != before:
            return True
        return ctx.call('operation.inspect', {'id': oid}).get('state') not in OPERATION_SETTLED
    ctx.wait(started, 'Finish share link started', timeout=30)
    ctx.wait(lambda: ctx.call('operation.inspect', {'id': oid}).get('state') in OPERATION_SETTLED,
             'Finish share link settled', timeout=180)
    final = ctx.wait(lambda: (d if (d := ctx.call('history.detail', {'id': current['id']})).get('shareStatus')
                             != 'pending' else None), 'finished share link status settled', timeout=30)
    ctx.note('finished_share_status='+str(final.get('shareStatus')))
    ctx.expect(bool(final.get('linkAvailable')), 'Finish share link made the link cleanup revokes')
    ctx.frame('history-after-finish-share-link', window='history')
    return final


def _reveal_history_action(ctx, button):
    """Stop as soon as the whole action fits, even in a short tiled inspector."""
    for step in range(17):
        box = ctx.geometry('history')
        nodes = ctx.accessible(dict(button, owned=True, visible=True, pid=box.get('pid')))
        if len(nodes) != 1:
            if ctx.destination != 'proton':
                return False  # The exact row's menu can still offer Delete.
            raise RecipeBlocked(f"Expected one owned {button['name']} control, found {len(nodes)}")
        node = nodes[0]
        # Wayland supplies an unclipped desktop rectangle for a control beyond
        # the window edge. Its ancestors are still window-relative in that case.
        rect = node.get('rect') or node.get('unclipped_rect')
        left, top = box['x'], box['y']
        right, bottom = left + box['width'], top + box['height']
        if node.get('rect'):
            for ancestor in node.get('ancestors', ()):
                bounds = ancestor.get('rect')
                role = normalize_role(ancestor.get('role', ''))
                if role in ('application', 'desktop frame') or not bounds or min(bounds[2:]) <= 0:
                    continue
                x, y, w, h = bounds
                left, top = max(left, x), max(top, y)
                right, bottom = min(right, x+w), min(bottom, y+h)
        viewport = [left, top, right-left, bottom-top]
        if not rect or min(rect[2:]) <= 0:
            break
        x, y, w, h = rect
        if node.get('rect') and left <= x and x+w <= right and top <= y and y+h <= bottom:
            return True  # ctx.click still rechecks visibility, ownership and clipping.
        if step == 16 or (top <= y and y+h <= bottom):
            break
        # Wheel over the inspector, below the preview. Reread after each notch.
        ctx.scroll(round(box['x']+.9*box['width']), round(box['y']+.85*box['height']),
                   1 if y < top else -1, head=box.get('head', 0))
    if ctx.destination != 'proton':
        return False  # Delete can still use the exact row's menu.
    raise RecipeBlocked(f"{button['name']} still clipped: control={rect}, viewport={viewport}")


def _cleanup(ctx, detail):
    """Reuse #687's exact-row UI deletion; Proton uses its supported revoke UI."""
    outcomes._history(ctx, detail)
    ctx.focus('history', raise_window=ctx.profile.get('session') == 'x11')
    current = ctx.call('history.detail', {'id': detail['id']})
    if ctx.destination == 'proton':
        if current.get('linkFinishable') and not current.get('linkAvailable'):
            _reveal_history_action(ctx, {'name': FINISH_SHARE_LINK, 'role': 'push button'})
            _finish_share_link(ctx, current)
        _reveal_history_action(ctx, {'name': REVOKE_LINK, 'role': 'push button'})
        ctx.frame('history-before-remote-cleanup', window='history')
        ctx.click('text:'+REVOKE_LINK, window='history')
        previous = ctx.profile.get('windows', {})
        # Ui::confirm is a QMessageBox (native role "alert"), whereas the
        # S3 deletion preparation is a QDialog. Require this owned alert's
        # exact native title and alert role instead of the generic dialog role.
        ctx.profile['windows'] = {**previous, 'confirmAction': {'title': '^Revoke share link — put.gd$',
            'accessible': {'role': 'alert'}}}
        try:
            history._wait_window(ctx, 'confirmAction')
            ctx.frame('revoke-exact-owned-link', window='confirmAction')
            history._confirm_button(ctx, 'confirmAction', 'Revoke link')
        finally:
            ctx.profile['windows'] = previous
        final = ctx.wait(lambda: (d if (d := ctx.call('history.detail', {'id': detail['id']})).get('shareStatus')
                                 in ('revoked', 'failed', 'unknown', 'changed') else None), 'UI revocation settled', timeout=180)
        ctx.expect(final['shareStatus'] == 'revoked' and not final['linkAvailable'], 'History confirms link revoked')
        ctx.note('revocation_count=1')
    else:
        if current.get('deleteOperationId') and current.get('remoteStatus') in ('failed', 'unknown'):
            final = _retry_deletion(ctx, current)
        else:
            # On labwc placing History by its pixels resets the scroll position.
            labwc = ctx.profile.get('compositor', {}).get('kind') == 'toplevel-pixels'
            in_view = not labwc and _reveal_history_action(ctx, history.DELETE_BUTTON)
            ctx.frame('history-before-remote-cleanup', window='history')
            if in_view:
                # Qt 6.4 does not expose this button's objectName. The exact caption
                # still binds the unique visible owned inspector action.
                ctx.click('text:Delete from destination…', window='history')
            else:
                _delete_from_row_menu(ctx, detail)
            history._wait_window(ctx, 'confirmAction')
            ctx.call('ui.history', {'action': 'copyDeletionDetails'})
            prepared = json.loads(ctx.clipboard_text())
            ctx.expect([t['historyId'] for t in prepared['targets']] == [detail['id']]
                       and bool(prepared['acknowledgement']), 'deletion confirms exact owned history ID and effects')
            ctx.frame('delete-exact-owned-object', window='confirmAction')
            history._confirm_button(ctx, 'confirmAction', 'Delete 1 file')
            final = ctx.wait(lambda: (d if (d := ctx.call('history.detail', {'id': detail['id']})).get('remoteStatus')
                                     in DELETION_SETTLED else None), 'UI deletion settled', timeout=180)
            if not in_view:
                # The search that picked the row would hide the next pass's row from History.
                history._search(ctx, '')
        removed = final['remoteStatus'] in ('removed', 'already_missing')
        if not removed:
            ctx.note('deletion_settled='+_deletion_outcome(final))
        ctx.expect(removed and not final['linkAvailable'],
                   'History confirms object removal ('+_deletion_outcome(final)
                   + ('' if removed else ', removal not confirmed')+')')
        ctx.note('deletion_count=1')
    ctx.frame('history-after-remote-cleanup', window='history')


def _published(ctx, oid, pending):
    op = ctx.wait(lambda: (v if (v := ctx.call('operation.inspect', {'id': oid}))['state']
                         in ('completed', 'partial', 'failed', 'cancelled') else None), 'live publication settled', timeout=180)
    if op['state'] != 'completed' and not op.get('items') and op.get('error', {}).get('code') == 'disk_space_insufficient':
        pending['remote'] = False
        ctx.expect(False, 'capture failed before publication: disk_space_insufficient (zero items)')
    records = ctx.wait(lambda: [r for r in ctx.call('history.list', {'limit': 100})['records']
                               if r.get('operationId') == oid], 'live publication has durable history')
    ctx.expect(len(records) == 1, 'one live capture has exactly one durable row')
    detail = ctx.call('history.detail', {'id': records[0]['id']})
    if 'X-Amz-' in urlsplit(detail.get('receipt', {}).get('directUrl') or '').query:
        # History shows a signed link in full (key ID and signature): no frame for the rest of the recipe.
        ctx._frames_withheld = 'a signed link may be on screen'
    ctx.note('operationId='+oid)
    ctx.note('historyId='+detail['id'])
    # Register cleanup even for partial publication, before checking its outcome.
    # Never clear a row whose remote publication remains unresolved.
    return op, detail


def _saved_digest(scope, path):
    # Constrain the read before hashing: a bad local receipt must never cause
    # a credential/user file outside this fresh profile to be fingerprinted.
    return scope.json('''import hashlib,json,os,stat
from pathlib import Path
p=Path(PATH);root=Path(ROOT)
assert p.resolve(strict=True).is_relative_to(root.resolve(strict=True)) and not p.is_symlink()
with os.fdopen(os.open(p,os.O_RDONLY|os.O_NOFOLLOW|os.O_NONBLOCK),'rb') as stream:
 info=os.fstat(stream.fileno());assert stat.S_ISREG(info.st_mode) and info.st_uid==os.getuid()
 assert 0<info.st_size<=32*1024*1024
 data=stream.read(32*1024*1024+1)
assert data.startswith(b'\\x89PNG\\r\\n\\x1a\\n') and len(data)<=32*1024*1024
print(json.dumps(hashlib.sha256(data).hexdigest()))
'''.replace('PATH', repr(path)).replace('ROOT', repr(scope.ctx.target.root)))


def _preview_only_eligible(downloaded):
    # A completed file with the wrong hash is a failure, never an unproven hash.
    observations = downloaded.get('downloadObservations', [])
    return (not downloaded.get('matches') and 'sha256' not in downloaded
            and downloaded.get('preview', {}).get('matches') is True
            and bool(observations) and all(o.get('available') is True for o in observations))


def _copy_history_link(ctx, scope, detail):
    """Require the History action to replace a known text-only clipboard value."""
    from ..fixtures.clipboard import owner
    sentinel = scope.root + '/copy-link-sentinel'
    scope.write(sentinel, b'putgd synthetic copy-link sentinel')
    owner(scope, sentinel, 'text/plain', name='copy-link-sentinel')
    outcomes._history(ctx, detail)
    ctx.click('copyHistoryLink', window='history')
    ctx.wait(lambda: ctx.clipboard_text() == detail['receipt']['directUrl'],
             'UI copied exact uploaded share link')


def _region_upload(ctx):
    ctx.fixture('app-profile')
    scope = ctx._fixture_manager.scope
    service = ctx._live_service = provider(scope)
    outcomes._clipboard_reader(scope)
    scene, oracle = outcomes._pattern(ctx)
    where = ('public-link' if ctx.destination == 's3' else 'share-link')+' pass, '
    if ctx.destination == 's3':
        resolved = next(p for p in ctx.call('settings.get')['document']['profiles'] if p['id'] == service.profile_id)
        with _step(ctx, where+'destination setup'):
            ctx.expect(resolved['settings'].get('publicUrlBase') == 'https://put.gd'
                       and resolved['settings'].get('aclMode') == 'public-read'
                       and resolved['settings'].get('objectPrefix') == service.prefix,
                       'resolved S3 profile uses public-read, CloudFront and this exact acceptance prefix')
        ctx.note('s3_resolved_cloudfront_base_count=1')
    detail, cleaned, owned = None, False, False
    try:
        # Any failure of the primary path is named before the cleanup below can fail too.
        with _step(ctx, where+'link check'):
            with _step(ctx, where+'capture and upload'), selectors._portal_scope(ctx):
                x, y, w, h = scene.rect
                rect = (x+20, y+20, x+w-20, y+h-20)
                service.pending['remote'] = True
                oid = selectors._open_region(ctx, accessible=False)
                ctx.drag(rect[:2], rect[2:])
                op, detail = _published(ctx, oid, service.pending)
                if detail.get('uploadStatus') == 'uploaded':
                    _owned(ctx, service, detail, oid)
                    owned = True
                elif ctx.destination == 's3':
                    reconcile_refused_s3(ctx, service, op, detail)
                    code = detail.get('error', {}).get('code', '')
                    if code == 's3_permission_denied':
                        ctx.note('upload_failure_code=s3_permission_denied')
            ctx.expect(op['state'] == 'completed' and detail['uploadStatus'] == 'uploaded'
                       and detail['local']['status'] == 'saved', 'real capture saved and uploaded')
            outcomes._auto_copy(ctx, scope, detail)
            ctx.note('upload_count=1')
            digest = _saved_digest(scope, detail['local']['path'])
            data = outcomes._payload(ctx, detail['local']['path'], 'png', digest)
            Image, _, _ = image_modules()
            ctx.expect(outcomes.pixels_equal(Image.open(io.BytesIO(data)), oracle.crop(rect)),
                       'live region pixels equal independently captured pattern crop (tolerance=0)')
            if ctx.destination == 's3':
                verify_s3(ctx, service, detail, data)
                ctx.note('remote_hash_match_count=1')
            with default_browser(ctx, 'firefox'):
                previous = ctx.profile.get('windows', {})
                ctx.profile['windows'] = {**previous, 'outcome-browser': {'title': '.*Firefox.*'}}
                try:
                    _copy_history_link(ctx, scope, detail)
                    ctx.click('windowClose', window='history')
                    def paste():
                        ctx.focus('outcome-browser', raise_window=ctx.profile.get('session') == 'x11')
                        ctx.keys('Ctrl+L', 'Ctrl+V', 'Return')
                    browser_error, preview_only = None, False
                    try:
                        opened = open_and_verify(ctx, paste, {'kind': ctx.destination, 'name': detail['name'], 'preview': True})
                        ctx.expect(opened['matched'] and opened['frames'], 'guarded Firefox displays the copied link')
                        try:
                            downloaded = live_download_digest(ctx, ctx.destination, detail['local']['path'], filename=detail['name'])
                        except RuntimeError as error:
                            # The helper emits only our static, allowlisted errors.
                            ctx.note(str(error))
                            raise
                        if ctx.destination == 'proton':
                            ctx.note('firefox_download_list='+json.dumps(downloaded['downloadObservations'], sort_keys=True))
                            ctx.note('recipient_preview_pixels='+json.dumps(downloaded['preview'], sort_keys=True))
                            if _preview_only_eligible(downloaded):
                                ctx.expect(bool(downloaded['downloadObservations']) and
                                           all(o.get('available') for o in downloaded['downloadObservations']),
                                           'P-preview requires Firefox own Download-list state')
                                ctx.note('preview_match_count=1; recipient_proof=P-preview; original_byte_hash=unproven')
                                preview_only = True
                        if not preview_only:
                            ctx.expect(downloaded['matches'] and downloaded['sha256'] == digest and downloaded['bytes'] == len(data),
                                       'recipient original bytes SHA-256 equals saved file in guest')
                            if ctx.destination == 'proton':
                                ctx.note('browser_hash_match_count=1')
                            if ctx.destination == 's3':
                                ctx.note('cloudfront_positive_status='+str(downloaded['status']))
                                public = downloaded['guestGet']
                                ctx.expect(public['status'] == 200 and public['matches'] and public['sha256'] == digest
                                           and public['bytes'] == len(data), 'guest CloudFront GET 200 SHA-256 equals saved file')
                                ctx.note('guest_public_hash_match_count=1; guest_cloudfront_positive_status=200')
                            if ctx.destination == 'proton':
                                ctx.note('remote_hash_match_count=1')
                    except Exception as error:
                        ctx.note('recipient_positive_failure='+ctx.evidence.redactor.exception(error))
                        browser_error = error
                    # Cleanup is inside the browser guard: its URL stays only in
                    # the private Firefox memory for the fresh negative check.
                    with _step(ctx, where+'History delete'):
                        _cleanup(ctx, detail)
                    if ctx.destination == 's3':
                        with _step(ctx, where+'origin absence'):
                            verify_s3(ctx, service, detail, absent=True)
                    cleaned = True
                    service.pending['remote'] = False
                    ctx.click('windowClose', window='history')
                    if ctx.destination == 's3':
                        # Origin GET 404 above is decisive. CloudFront can retain
                        # the previously public image until its cache expires.
                        try:
                            negative = live_link_unavailable(ctx, 's3')
                            ctx.note('cloudfront_after_delete_status='+str(negative['status']))
                            if negative['status'] in (403,404,410):
                                ctx.note('unavailable_link_count=1')
                        except RuntimeError as error:
                            ctx.note('cloudfront_after_delete_informational='+ctx.evidence.redactor.exception(error))
                    else:
                        negative = live_link_unavailable(ctx, 'proton')
                        ctx.expect(negative['unavailable'], 'fresh link navigation no longer resolves after UI cleanup')
                        ctx.note('unavailable_link_count=1')
                    if browser_error is not None:
                        raise browser_error
                    if preview_only:
                        ctx.blocked('P-preview: decrypted pixels match and Firefox Download list recorded; original-byte hash unproven; coordinator acceptance pending', issue=978)
                finally:
                    ctx.profile['windows'] = previous
    finally:
        if detail and owned and not cleaned and detail.get('uploadStatus') == 'uploaded':
            failed = sys.exc_info()[0] is not None
            try:
                with _step(ctx, where+'History delete after a failure'):
                    _cleanup(ctx, detail)
                if ctx.destination == 's3':
                    with _step(ctx, where+'origin absence after a failure'):
                        verify_s3(ctx, service, detail, absent=True)
                service.pending['remote'] = False
            except Exception as error:
                ctx.review('live UI cleanup failed: '+ctx.evidence.redactor.exception(error))
                if not failed:
                    raise


def _capture_once(ctx, service, scene, owned):
    """One real region capture of the pattern to the live destination; its History row and rectangle.

    OWNED receives the row as soon as it is proven to be this operation's, before anything else is
    asserted, so a later failure still deletes the object it published.
    """
    x, y, w, h = scene.rect
    rect = (x+20, y+20, x+w-20, y+h-20)
    with selectors._portal_scope(ctx):
        service.pending['remote'] = True
        oid = selectors._open_region(ctx, accessible=False)
        ctx.drag(rect[:2], rect[2:])
        op, detail = _published(ctx, oid, service.pending)
    if detail.get('uploadStatus') == 'uploaded':
        _owned(ctx, service, detail, oid)
        owned.append(detail)
    ctx.expect(op['state'] == 'completed' and detail['uploadStatus'] == 'uploaded'
               and detail['local']['status'] == 'saved', 'real capture saved and uploaded')
    return detail, rect


def _settle_extra(ctx, service, detail, gone, where):
    """Delete an extra live object through History and prove it gone (GONE); never hide a failed delete."""
    with _step(ctx, where+', History delete'):
        _cleanup(ctx, detail)
    with _step(ctx, where+', origin absence'):
        gone(detail)
    service.pending['remote'] = False
    ctx.click('windowClose', window='history')


def _link_pass(ctx, name, settings, check, gone, *, oracle=None, signed=False):
    """Switch the live destination's link settings, publish one capture, CHECK it, delete it, GONE proves it.

    NAME ("expiring-link pass") leads the failed_step note of a failed step.

    Each pass has its own object key, recorded in the cleanup marker before anything is published.
    With ORACLE (the frozen pattern frame) the saved pixels must also equal its crop. A SIGNED link
    carries the access key ID and a working signature, and History shows it in full: no frame is saved
    from the start of the pass to the end of the driver process, the runner's after-frame included.
    """
    scope = ctx._fixture_manager.scope
    service = ctx._live_service
    scene = ctx.fixture('selector-desktop')
    current = next(p for p in ctx.call('settings.get')['document']['profiles'] if p['id'] == service.profile_id)
    template, key = capture_name(service.prefix)
    service['object_key'] = key
    service.pending.details['objectKey'] = key
    scope.patch({'profiles': [dict(current, settings=dict(current['settings'], **settings))],
                 'naming': {'captureTemplate': template}})
    scene.command('freeze')
    scene.command('raise')
    if signed:
        ctx._frames_withheld = 'a signed link may be on screen'
    owned = []
    try:
        with _step(ctx, name+', capture and upload'):
            detail, rect = _capture_once(ctx, service, scene, owned)
            data = outcomes._payload(ctx, detail['local']['path'], 'png', _saved_digest(scope, detail['local']['path']))
            if oracle is not None:
                Image, _, _ = image_modules()
                ctx.expect(outcomes.pixels_equal(Image.open(io.BytesIO(data)), oracle.crop(rect)),
                           'live region pixels equal independently captured pattern crop (tolerance=0)')
        with _step(ctx, name+', link check'):
            check(detail, data)
    finally:
        if owned:
            failed = sys.exc_info()[0] is not None
            try:
                # The frame guard stays set to the end of the recipe, after-frame included: closing
                # History is a click, and the window can still be on screen when the runner's frame comes.
                _settle_extra(ctx, service, owned[0], gone, name)
            except Exception as error:
                ctx.review('live UI cleanup failed: '+ctx.evidence.redactor.exception(error))
                if not failed:
                    raise
    return detail


def _presigned_upload(ctx):
    """#1366: the same S3 destination switched to expiring links publishes a signed link; unsigned is refused."""
    service = ctx._live_service
    _link_pass(ctx, 'expiring-link pass', dict(linkMode='presigned', linkValidityDays=1),
               lambda detail, data: verify_presigned(ctx, service, detail, data, host='s3.'+service.region+'.amazonaws.com'),
               lambda detail: verify_s3(ctx, service, detail, absent=True), signed=True)
    ctx.note('presigned_link_count=1')


def _live_flow(ctx, extra=None):
    try:
        _region_upload(ctx)
        if extra:
            extra(ctx)
    except BaseException:
        outcomes.note_app_error_banners(ctx)
        raise
    outcomes.no_app_error_banner(ctx)


def _r2_flow(ctx):
    """#1699: Cloudflare R2 public links on the custom domain and on r2.dev, then an expiring link.

    Each pass uploads a region capture, checks the copied link with an unauthenticated GET (and the
    object with the bucket-scoped key), deletes it from History and proves the origin no longer has it.
    """
    ctx.fixture('app-profile')
    scope = ctx._fixture_manager.scope
    service = ctx._live_service = provider(scope, r2=True)
    outcomes._clipboard_reader(scope)
    _, oracle = outcomes._pattern(ctx)
    for name, base in (('custom domain', R2_CUSTOM_DOMAIN), ('r2.dev', service.public_base)):
        def check(detail, data, base=base):
            outcomes._auto_copy(ctx, scope, detail)
            verify_r2(ctx, service, detail, data, base=base)
        _link_pass(ctx, 'R2 '+name+' pass', dict(linkMode='public', publicUrlBase=base), check,
                   lambda detail, base=base: verify_r2(ctx, service, detail, absent=True, base=base),
                   oracle=oracle if name == 'custom domain' else None)
        ctx.note('r2_public_link_count=1; host='+base.split('//', 1)[1])
    def signed(detail, data):
        verify_r2(ctx, service, detail, data)
        # R2 refuses an unsigned S3 API request; the status it uses is not AWS's.
        verify_presigned(ctx, service, detail, data, host=service.account+'.r2.cloudflarestorage.com',
                         refused=(400, 401, 403))
    _link_pass(ctx, 'R2 expiring-link pass', dict(linkMode='presigned', linkValidityDays=1), signed,
               lambda detail: verify_r2(ctx, service, detail, absent=True), signed=True)
    ctx.note('r2_presigned_link_count=1')


# The worker's browsers for an Imgur request, by their profile (a run folder, or a signed-in profile):
# how many, and how many of them are visible. A visible one is put.gd's window for a person check.
IMGUR_BROWSERS = r"""python3 - <<'IMGUR_BROWSERS'
import json,os
from pathlib import Path
found=[]
for p in Path('/proc').iterdir():
 try:
  if not p.name.isdigit() or p.stat().st_uid!=os.getuid():continue
  words=[w.decode('utf-8','replace') for w in (p/'cmdline').read_bytes().split(b'\0') if w]
 except OSError:continue
 profile=next((words[i+1] for i,w in enumerate(words[:-1]) if w=='--profile'),'')
 profile=profile or next((w.split('=',1)[1] for w in words if w.startswith('--user-data-dir=')),'')
 if '/imgur-run-' in profile or '/putgd/imgur/' in profile:
  found.append(not any(w in('--headless','--headless=new') for w in words))
print(json.dumps(dict(browsers=len(found),visible=sum(found))))
IMGUR_BROWSERS
"""


def _imgur_visible(ctx):
    result = ctx.shell(IMGUR_BROWSERS, timeout=20)
    try:
        return int(json.loads(result['stdout']).get('visible', 0))
    except (KeyError, ValueError, TypeError, AttributeError):
        return 0


def _imgur_check_browser(ctx, service):
    """Check browser (setup inspectAccount): Imgur's page offers its file input, no check is asked,
    and the guest's own Firefox (native, Snap or Flatpak, per IMGUR_BROWSER) is the one driven."""
    current = ctx.call('settings.get')
    job = ctx.call('setup.inspectAccount', dict(profileId=service.profile_id,
                                                 expectedRevision=current['metadata']['observedRevision']))
    result = ctx.wait(lambda: (v if (v := ctx.call('setup.inspect', {'id': job['setupId']}))['state'] != 'running'
                               else None), 'Imgur Check browser settled', timeout=180)
    if result['state'] != 'completed':
        error = result.get('error') or {}
        imgur_failure(ctx, error.get('code'), 'Check browser', error.get('details'))
    found = result.get('result') or {}
    browser = found.get('browser') or {}
    path = 'flatpak' if browser.get('flatpak') else 'snap' if browser.get('snap') else 'native'
    ctx.note('imgur_browser='+str(browser.get('kind'))+'/'+path)
    expected = IMGUR_BROWSER.get(ctx.desktop)
    ctx.expect(browser.get('kind') == 'firefox' and (expected is None or path == expected),
               'Imgur drives the guest\'s own Firefox ('+(expected or path)+')')
    if found.get('checkAsked'):
        ctx.blocked(IMGUR_CHALLENGE+' (Check browser saw it before anything was uploaded)')
    ctx.expect(found.get('pageReady') is True, IMGUR_PAGE_CHANGED+' (Check browser found no file input)')


def _imgur_upload(ctx, service, scene):
    """One real region capture to Imgur; the settled operation, its History row (or None) and the rectangle.

    While the upload runs the guest's processes are watched: a visible browser on the request's profile is
    put.gd's window for a person check. Automation never answers it: the operation is cancelled at once.
    """
    x, y, w, h = scene.rect
    rect = (x+20, y+20, x+w-20, y+h-20)
    challenge, last = [], [0.0]
    with selectors._portal_scope(ctx):
        service.pending['remote'] = True
        oid = selectors._open_region(ctx, accessible=False)
        ctx.drag(rect[:2], rect[2:])
        def settled():
            if not challenge and time.monotonic()-last[0] >= 3:
                last[0] = time.monotonic()
                if _imgur_visible(ctx):
                    challenge.append(oid)
                    ctx.note('imgur_check_window_opened=1')
                    ctx.call('operation.cancel', {'id': oid})
            value = ctx.call('operation.inspect', {'id': oid})
            return value if value['state'] in ('completed', 'partial', 'failed', 'cancelled') else None
        # The worker's own limit is 180 s a step; a window for a person would wait 15 minutes.
        op = ctx.wait(settled, 'live Imgur publication settled', timeout=420)
    items = op.get('items') or []
    status = items[0].get('uploadStatus') if len(items) == 1 else None
    if op['state'] != 'completed' or status != 'uploaded':
        # Nothing reached Imgur unless the outcome is unknown: then the marker stays and the guest is kept.
        if status != 'unknown' and not any(i.get('uploadStatus') in ('uploaded', 'uploading') for i in items):
            service.pending['remote'] = False
        error = (items[0].get('error') if len(items) == 1 else None) or op.get('error') or {}
        if challenge:
            ctx.blocked(IMGUR_CHALLENGE+' (put.gd opened its window for a person; the upload was cancelled)')
        if status == 'unknown':
            ctx.note('imgur_upload_unknown=1')
        imgur_failure(ctx, error.get('code'), 'upload', error.get('details'))
    records = ctx.wait(lambda: [r for r in ctx.call('history.list', {'limit': 100})['records']
                               if r.get('operationId') == oid], 'live publication has durable history')
    ctx.expect(len(records) == 1, 'one live capture has exactly one durable row')
    detail = ctx.call('history.detail', {'id': records[0]['id']})
    ctx.note('operationId='+oid)
    ctx.note('historyId='+detail['id'])
    return oid, op, detail, rect


def _imgur_flow(ctx):
    """A real region capture uploaded anonymously to Imgur through the guest's Firefox.

    Check browser first, then the capture; the copied link is fetched from the builder (200, an image,
    the saved pixels), the image is deleted from History, and the link is asked until it is gone.
    """
    ctx.fixture('app-profile')
    scope = ctx._fixture_manager.scope
    service = ctx._live_service = provider(scope)
    outcomes._clipboard_reader(scope)
    scene, oracle = outcomes._pattern(ctx)
    where = 'imgur pass, '
    with _step(ctx, where+'Check browser'):
        _imgur_check_browser(ctx, service)
    detail, link, cleaned = None, None, False
    try:
        with _step(ctx, where+'link check'):
            with _step(ctx, where+'capture and upload'):
                oid, op, detail, rect = _imgur_upload(ctx, service, scene)
                _owned(ctx, service, detail, oid)
                link, key = imgur_check(ctx, detail)
                service.pending.details['objectKey'] = key
                service.pending.write()
            ctx.expect(detail['uploadStatus'] == 'uploaded' and detail['local']['status'] == 'saved',
                       'real capture saved and uploaded')
            outcomes._auto_copy(ctx, scope, detail)
            ctx.note('upload_count=1')
            digest = _saved_digest(scope, detail['local']['path'])
            data = outcomes._payload(ctx, detail['local']['path'], 'png', digest)
            Image, _, _ = image_modules()
            ctx.expect(outcomes.pixels_equal(Image.open(io.BytesIO(data)), oracle.crop(rect)),
                       'live region pixels equal independently captured pattern crop (tolerance=0)')
            verify_imgur(ctx, link, data)
        with _step(ctx, where+'History delete'):
            _cleanup(ctx, detail)
        with _step(ctx, where+'link gone'):
            verify_imgur(ctx, link, absent=True)
        cleaned = True
        service.pending['remote'] = False
        ctx.click('windowClose', window='history')
    finally:
        if link and not cleaned:
            failed = sys.exc_info()[0] is not None
            try:
                with _step(ctx, where+'History delete after a failure'):
                    _cleanup(ctx, detail)
                with _step(ctx, where+'link gone after a failure'):
                    verify_imgur(ctx, link, absent=True)
                service.pending['remote'] = False
            except Exception as error:
                ctx.review('live UI cleanup failed: '+ctx.evidence.redactor.exception(error))
                if not failed:
                    raise


@recipe('region.to-upload', 'region.drag', 'history.copy-link', 'history.open-link',
        'history.delete-remote', 'confirm.history-delete', destinations=('s3',), desktop_drawn=True, timeout=840)
def s3_region_upload(ctx):
    _live_flow(ctx, _presigned_upload)


@recipe('region.to-upload', 'region.drag', 'history.delete-remote', 'confirm.history-delete',
        destinations=('s3',), desktop_drawn=True, timeout=600)
def s3_r2_region_upload(ctx):
    try:
        _r2_flow(ctx)
    except BaseException:
        outcomes.note_app_error_banners(ctx)
        raise
    outcomes.no_app_error_banner(ctx)


@recipe('region.to-upload', 'region.drag', 'history.copy-link', 'history.open-link',
        'history.proton-sharing', 'confirm.revoke-link', destinations=('proton',), desktop_drawn=True, timeout=720)
def proton_region_upload(ctx):
    _live_flow(ctx)


@recipe('region.to-upload', 'region.drag', 'history.delete-remote', 'confirm.history-delete',
        destinations=('imgur',), desktop_drawn=True, timeout=720)
def imgur_region_upload(ctx):
    try:
        _imgur_flow(ctx)
    except BaseException:
        outcomes.note_app_error_banners(ctx)
        raise
    outcomes.no_app_error_banner(ctx)
