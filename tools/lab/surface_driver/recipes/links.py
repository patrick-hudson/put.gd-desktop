"""Links lane. Synthetic uploads in disposable guests only.

The upload fixture supplies history_id, name, link (memory only) and optionally
expect={kind,name,preview,url_host,text}. ``notification_upload`` must be a fresh
upload fixture, so the desktop notification is still actionable. ``release``
supplies an expectation for the running build's actual GitHub release page.
All desktop-specific selectors belong in profile fragments.
"""
from __future__ import annotations

import time

from ..api import recipe
from ..browser import default_browser, open_and_verify, private_window
from ..probe import hyprland_pick
from ..target import input_release, qcodes
from . import history, in_turn
from .breaks import write_clipboard

_DESTINATIONS = ('local', 's3', 'proton')
PAGE = 'default Firefox loaded the expected page content'      # open_and_verify's own test of what a link opened


def _value(fixture, key, default=None):
    return fixture.get(key, default) if isinstance(fixture, dict) else getattr(fixture, key, default)


def _guest(ctx):
    if ctx.placement not in ('guest', 'boat'):
        ctx.blocked('Links recipes require a disposable guest; physical desktops are excluded')
    # boat placement alone is not proof of a nested guest. The driver must
    # explicitly attest the guest identity in its profile.
    if ctx.placement == 'boat' and not ctx.profile.get('guest'):
        ctx.blocked('Boat links tests require a nested guest identity')


def _upload_fixture(ctx, name):
    upload = ctx.fixture(name)
    link = _value(upload, 'link')
    if not isinstance(link, str) or not link.startswith(('http://', 'https://')) or not _value(upload, 'name'):
        ctx.blocked('Links need an HTTP upload fixture with a filename; a local-save row has no browser page', issue=691)
    return upload


def _expect(ctx, upload):
    return _value(upload, 'expect') or {
        'kind': 'proton' if ctx.destination == 'proton' else 's3' if ctx.destination == 's3' else 'local',
        'name': _value(upload, 'name'), 'preview': True}


def _history(ctx, upload, details=True):
    ctx.view('ui.show', {'view': 'history'})
    ctx.view('ui.history', {'action': 'select', 'ids': [_value(upload, 'history_id')]})
    if details:
        ctx.view('ui.history', {'action': 'openDetails'})
    else:
        ctx.view('ui.history', {'action': 'closeDetails'})


def _firefox_forward(ctx):
    """The browser is in front again, the way a person does it on this desktop."""
    if not ctx.desktop.startswith('nixos-hyprland'):
        with input_release(ctx.review, label='a key chord'):
            ctx.target.key(qcodes('Alt+Tab'))
        time.sleep(1.5)
        return
    # NixOS's Hyprland has no key for the next window, so the paste went to put.gd's window and Firefox stayed blank (2026-12-23).
    # open_and_verify has just asked Firefox to fill the screen again, but the keyboard is still put.gd's: a person clicks into Firefox.
    from .outcomes import _head_scale
    shown = lambda: ctx._probe('compositor_windows', {'compositor': ctx.profile['compositor']})['windows']
    windows = lambda rows: [w for w in rows if private_window(ctx, w) and not w.get('minimized')]
    if len(there := windows(rows := shown())) != 1:
        ctx.blocked('the desktop shows %d windows of the private Firefox to click into' % len(there))
    left, top, width, height = there[0]['frame']
    point = left + width // 2, top + height // 2

    def on_top(rows):
        """Whatever lies over Firefox there would get the click: a floating window, a notification, the launcher."""
        window = hyprland_pick(point, {'windows': rows})['window']
        if not window or window['id'] != there[0]['id']:
            ctx.blocked('Firefox is not on top in its own middle: %s would get the click' % (
                'the empty desktop' if not window else 'a panel or notification' if window.get('layer') else 'another window'))
        return True
    on_top(rows)
    # The desktop counts in its own units from its first monitor on, a click in the pixels of one monitor.
    box = ctx.geometry('history')
    x, y = (round((value - box.get(origin, 0)) * _head_scale(ctx, box)) for value, origin in zip(point, ('screen_x', 'screen_y')))
    ctx.click_drawn(x, y, box.get('head', 0), lambda image: on_top(shown()))
    ctx.wait(lambda: any(w.get('focus') for w in windows(shown())), 'a click into Firefox gives it the keyboard')


def _paste(ctx, behind=False):
    """Paste into Firefox's address line. BEHIND: put.gd's window has the keyboard or lies over Firefox, so Firefox comes to the front first."""
    # From the desktop clipboard: no URL appears in type_text/logs. The keys go to the desktop itself, because Firefox is no
    # window of put.gd that ctx.keys could ask for. Sent through History they stayed in History, and Firefox's page stayed blank.
    if behind:
        _firefox_forward(ctx)
    for chord in ('Ctrl+L', 'Ctrl+V', 'Return'):
        with input_release(ctx.review, label='a key chord'):
            ctx.target.key(qcodes(chord))
        time.sleep(.3)


@recipe('notification.open-in-browser', needs=('notification_upload',), timeout=480,
        destinations=_DESTINATIONS, desktop_drawn=True, checks=('notification.open-browser',), red=in_turn.red)
@in_turn.check
def notification_open(ctx):
    """A click on the banner of an upload shows the uploaded picture in the desktop's own browser."""
    from . import outcomes, tray
    from ..fixtures.uploads import submit
    scope = ctx._fixture_manager.scope
    names = ['notification.open-in-browser', 'notification.open-browser']
    outcomes._show_banners(ctx, scope)
    if (ctx.profile.get('compositor') or {}).get('kind') == 'hyprctl':
        _upload_fixture(ctx, 'notification_upload')
        tray.banner_opens_browser(ctx, names)
        in_turn.end(ctx)
        return
    _guest(ctx)
    with default_browser(ctx, 'firefox', comes_forward=True):
        clicking, known = [True], set()

        def opens():
            # An error banner of an earlier check stays, and the new one comes up in another place (Aurora, 2026-12-23).
            tray._earlier_banners_away(ctx)
            known.update(n['id'] for n in ctx.notifications())
            upload = submit(scope, remote=True)
            expected = dict(_expect(ctx, upload))

            def click():
                if clicking:
                    # Firefox fills the screen, and GNOME holds an ordinary banner back until nothing does.
                    # The key goes to the desktop itself: no put.gd window is in front that ctx.keys could ask for.
                    with input_release(ctx.review, label='a key chord'):
                        # Fedora's GNOME has no key for the desktop itself; this one puts the window in front away.
                        ctx.target.key(qcodes('Meta+H' if ctx.desktop.startswith('fedora-gnome') else 'Meta+D'))
                    if 'gnome' not in ctx.desktop:
                        # The others show a banner for a few seconds only, and Firefox needed them for its new tab: the file goes up again.
                        known.update(n['id'] for n in ctx.notifications())
                        sent = ctx.call('upload.files', {'paths': [ctx.fixture('image').path], 'profileId': ctx.fixture('loopback-s3').profile_id})
                        notice, identity = tray._notice(ctx, 'Upload complete', exclude=known), sent.get('operationId') or sent['id']
                        rows = ctx.call('history.list', {'limit': 100})['records']
                        expected['name'] = next(row['name'] for row in rows if row.get('operationId') == identity)
                    else:
                        notice = tray._notice(ctx, 'Upload complete', exclude=known)
                    tray._action(ctx, notice, 'default')
            open_and_verify(ctx, click, expected)
        # Red: nobody clicks the banner.
        in_turn.look(ctx, clicking.clear, opens, lambda: clicking.append(True), shows=PAGE,
                     names=names, kept='browser-content')
    in_turn.end(ctx)


@recipe('notification.link-copy-result', needs=('notification_upload',),
        destinations=_DESTINATIONS, desktop_drawn=True)
def notification_copy_result(ctx):
    _guest(ctx)
    with default_browser(ctx, 'firefox'):
        upload = _upload_fixture(ctx, 'notification_upload')
        notices = ctx.wait(lambda: [n for n in ctx.notifications()
                                   if 'Link copied to clipboard.' in n.get('body', '')],
                           'upload notification reports the link copied')
        ctx.expect(bool(notices), 'desktop notification reports successful copy')
        ctx.expect(ctx.clipboard_text() == _value(upload, 'link'), 'desktop clipboard contains this upload link')
        open_and_verify(ctx, lambda: _paste(ctx), _expect(ctx, upload))


@recipe('history.link-field', needs=('upload',), destinations=_DESTINATIONS, desktop_drawn=True, timeout=480, red=in_turn.red)
@in_turn.check
def history_link_field(ctx):
    """The link in an upload's details can be selected and copied by hand, and it opens the uploaded file."""
    _guest(ctx)
    upload, copying = _upload_fixture(ctx, 'upload'), [True]
    link = _value(upload, 'link')
    with default_browser(ctx, 'firefox'):
        def copy():
            write_clipboard(ctx, 'about:blank')
            _history(ctx, upload)
            # The read-only field itself is selectable with actual keyboard input.
            ctx.click('historyLink', window='history')
            if copying:
                ctx.keys('Ctrl+A', 'Ctrl+C')

        def same():
            try:
                ctx.wait(lambda: ctx.clipboard_text() == link, 'the clipboard has exactly the link of this upload')
            finally:
                in_turn.found(ctx, the_clipboard_has='the link' if ctx.clipboard_text() == link else 'the text from before')

        def opens():
            copy()
            if copying:
                same()
            open_and_verify(ctx, lambda: _paste(ctx, behind=True), _expect(ctx, upload))
        # Red, both times: the field is clicked, but nobody copies what is in it.
        again = lambda: copying.append(True)
        in_turn.look(ctx, copying.clear, lambda: (copy(), same()), again, shows='the clipboard has exactly the link of this upload')
        in_turn.look(ctx, copying.clear, opens, again, shows=PAGE, kept='browser-content')
    in_turn.end(ctx)


@recipe('history.copy-link', needs=('upload',), destinations=_DESTINATIONS, desktop_drawn=True)
def history_copy_link(ctx):
    _guest(ctx)
    upload = _upload_fixture(ctx, 'upload')
    with default_browser(ctx, 'firefox'):
        _history(ctx, upload)
        ctx.click('copyHistoryLink', window='history')
        ctx.wait(lambda: ctx.clipboard_text() == _value(upload, 'link'), 'History Copy reaches desktop clipboard')
        open_and_verify(ctx, lambda: _paste(ctx, behind=True), _expect(ctx, upload))


@recipe('history.open-link', needs=('upload',), destinations=_DESTINATIONS,
        desktop_drawn=True, timeout=600, red=in_turn.red)
@in_turn.check
def history_open_link(ctx):
    """Open in the details of an upload, Open in browser in its row's menu, and an agent's request each show the uploaded file."""
    _guest(ctx)
    upload, opening = _upload_fixture(ctx, 'upload'), [True]
    with default_browser(ctx, 'firefox'):
        def details():
            _history(ctx, upload)
            if opening:
                ctx.click('openHistoryLink', window='history')

        def row_menu():
            _history(ctx, upload, details=False)
            if ctx.environment['desktop'].startswith('nixos-hyprland'):
                ctx.focus('history', raise_window=True)     # NixOS leaves it behind the page of the first way, so a person goes back to it first
            history._click_history_node(ctx, {'name': 'History items and upload activity'})     # waits until the details are closed
            ctx.view('ui.history', {'action': 'select', 'ids': [_value(upload, 'history_id')]})
            if opening:
                ctx.keys('Shift+F10')
                history._wait_menu(ctx, 'Open in browser')
                ctx.click('text:Open in browser', window='historyRowMenu')

        def agent():
            if opening:
                ctx.mcp('open_history_link', {'id': _value(upload, 'history_id')})
        # Red, each time: everything but the last step, the one that opens the link.
        for way, opens in (('Open in the details', details), ('Open in browser in the menu of the row', row_menu), ('open_history_link', agent)):
            in_turn.look(ctx, opening.clear, lambda: open_and_verify(ctx, opens, _expect(ctx, upload)), lambda: opening.append(True),
                         shows=PAGE, kept='browser-content')
            ctx.note(way + ' shows the page of this upload')
    in_turn.end(ctx)


@recipe('shell.version-link', needs=('release',), destinations=('local',), desktop_drawn=True, timeout=300, red=in_turn.red)
@in_turn.check
def shell_version_link(ctx):
    """The version in put.gd's menu opens the page of that release."""
    _guest(ctx)
    release, opening = ctx.fixture('release'), [True]
    with default_browser(ctx, 'firefox'):
        def trigger():
            ctx.view('ui.show', {'view': 'history'})
            ctx.click('applicationMenu', window='history')
            version = {'owned': True, 'pid': ctx.geometry('history')['pid'], 'name': 'put.gd version *', 'role': 'menu item'}
            ctx.wait(lambda: ctx.accessible(version), 'the menu shows the version')
            if opening:
                ctx.click('text-glob:put.gd version *', window='applicationMenuPopup')
            else:
                ctx.keys('Escape')
        # Red: the menu is opened, and closed again without a click on the version.
        in_turn.look(ctx, opening.clear, lambda: open_and_verify(ctx, trigger, _value(release, 'expect')), lambda: opening.append(True),
                     shows=PAGE, kept='browser-content')
    in_turn.end(ctx)
