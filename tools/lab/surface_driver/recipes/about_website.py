"""About's button to put.gd's website: in a browser that works, and on a desktop where nothing can open a link."""
from __future__ import annotations

import shlex
import time

from ..api import recipe
from ..browser import default_browser, open_and_verify
from . import in_turn, settings
from .breaks import write_clipboard
from .settings_effects import _script

ADDRESS = 'https://put.gd'
ONLINE = '''import urllib.request
print(urllib.request.urlopen('https://put.gd', timeout=15).status)
'''
# A PATH with every program but the two that open links. Its programs come from every folder that the desktop looks in: NixOS has
# hardly any in /usr/bin, and there the program that starts put.gd found nothing that it needs (2026-12-23).
NO_OPENER = '''import os, sys
from pathlib import Path
folder, ours = Path(sys.argv[1]), Path(sys.argv[2])
folder.mkdir(mode=0o700)
programs = {}
for place in [*map(Path, os.environ.get('PATH', '').split(':')), Path('/usr/bin')]:
    if place.is_absolute() and place.is_dir():
        for program in place.iterdir():
            programs.setdefault(program.name, program)     # as a shell does it: the first folder counts
programs[ours.name] = ours
for name, program in programs.items():
    if name not in ('gio', 'xdg-open'):
        (folder / name).symlink_to(program)
'''
PORTAL = '''import gi
gi.require_version('Gio', '2.0')
from gi.repository import Gio, GLib
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
print(bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus', 'GetConnectionUnixProcessID',
                    GLib.Variant('(s)', ('org.freedesktop.portal.Desktop',)), GLib.VariantType('(u)'), Gio.DBusCallFlags.NONE, 5000, None).unpack()[0])
'''


def _nothing_opens_links(ctx):
    """put.gd starts without gio and xdg-open, and the desktop's portal doesn't answer until the check is over."""
    scope = ctx._fixture_manager.scope
    folder = scope.root + '/programs'
    # An AppImage is started by a program outside /usr/bin, in a folder that a guest and a real desktop don't share (Aurora, 2026-12-23).
    ours = ctx.shell('command -v -- ' + shlex.quote(ctx.target.app_executable))['stdout'].strip()
    if not ours.startswith('/'):
        ctx.blocked("the program that starts put.gd was not found")
    _script(ctx, NO_OPENER, folder, ours)
    scope.restart({'PATH': folder})
    ctx.wait(lambda: settings.call(ctx, 'ui.snapshot').get('operationsReady'), 'put.gd has started')
    settings.about_open(ctx)
    pid = int(_script(ctx, PORTAL))
    again = 'kill -CONT %d' % pid
    scope.defer('the desktop portal answers again', lambda: ctx.shell(again, cleanup=True), guest_only=True)
    ctx.expect(ctx.shell('kill -STOP %d' % pid)['returncode'] == 0, 'the desktop portal stops answering')
    return again


@recipe('about.website', needs=('app-profile',), timeout=420, red=in_turn.red)
@in_turn.check
def website(ctx):
    """The button opens put.gd's website in the person's browser. Where nothing can open it, About says so and offers the link to copy."""
    if ctx.placement != 'guest':
        ctx.blocked('this stops the desktop\'s own portal for a moment, so it needs a virtual machine')
    if ctx.shell('python3 -c ' + shlex.quote(ONLINE), timeout=30)['stdout'].strip() != '200':
        ctx.blocked('put.gd\'s website can\'t be reached from this machine')
    settings.about_open(ctx)
    clicking = [True]

    def click():
        if ctx.environment['desktop'].startswith(('ubuntu-gnome', 'fedora-gnome', 'debian-kde', 'fedora-budgie', 'nixos-hyprland')):
            ctx.focus('settings', raise_window=True)    # Ubuntu, Budgie, NixOS and Debian's Plasma leave it behind the check's Firefox, so a person goes back to it first
        settings.about_open(ctx)
        ctx.click('putgdWebsite', window='about')
    with default_browser(ctx, 'firefox'):
        # Red: nobody presses the button.
        in_turn.look(ctx, clicking.clear, lambda: open_and_verify(ctx, lambda: clicking and click(), {
            'kind': 'local', 'name': 'put.gd', 'preview': False, 'url_host': 'put.gd'}), lambda: clicking.append(True),
            shows='default Firefox loaded the expected page content', kept='browser-content')

        again = _nothing_opens_links(ctx)
        write_clipboard(ctx, 'text from before')
        says, button = "Couldn't open the browser", 'Copy link'
        tells = 'About says that the browser could not be opened, and offers the link'
        shown = lambda: [word for word in (says, button) if ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'name': word})]

        def told():
            try:
                ctx.wait(lambda: shown() == [says, button], tells, timeout=25)     # put.gd gives the portal ten seconds
            finally:
                in_turn.found(ctx, about_shows=shown())
        try:
            in_turn.act(ctx, lambda: ctx.click('putgdWebsite', window='about'), told, shows=tells)
        finally:
            # The portal now opens the page that it was asked for while it stood still. It goes to the Firefox of this
            # check, which ends with it, also after the time limit.
            answers = ctx.shell(again, cleanup=True)
            time.sleep(5)
        ctx.expect(answers['returncode'] == 0, 'the desktop portal answers again')
    ctx.focus('about', raise_window=True)
    ctx.frame('not-opened', window='about')
    copies = 'Copy link copies the address of the website'

    def copied():
        try:
            ctx.wait(lambda: settings.clipboard_text(ctx) == ADDRESS, copies)
        finally:
            in_turn.found(ctx, the_clipboard_has=settings.clipboard_text(ctx))
    in_turn.act(ctx, lambda: (ctx.focus('about', raise_window=True), ctx.click('text:' + button, window='about')), copied, shows=copies)
    time.sleep(1)
    ctx.frame('copied', window='about')
    in_turn.end(ctx)
