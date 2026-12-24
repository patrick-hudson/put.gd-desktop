"""shortcuts-page.refresh on Budgie: there put.gd watches the desktop's hotkeys, and gets one back by itself as soon as it is free.

On the other desktops a person clicks Check again for that, which settings.shortcut_refresh does. On Budgie nothing is left for that click."""
from __future__ import annotations

import time

from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.fixtures import hotkeys
from . import in_turn
from .settings import call, get, opened

SHOWS = 'put.gd gets the hotkey back by itself once the other program is gone, without a click'


@recipe('shortcuts-page.refresh', timeout=240, red=in_turn.red)
@in_turn.check
def by_itself(ctx):
    """Another program had the hotkey, so put.gd was refused it. Once that program is gone put.gd has it again, and nobody touched anything."""
    opened(ctx, 2)
    if not hotkeys.on_budgie(ctx):
        ctx.blocked('this check is about Budgie; elsewhere settings.shortcut_refresh clicks Check again')
    fixture = ctx.fixture('settings-binding-conflict')
    # Setting that up may restart put.gd.
    opened(ctx, 2)
    before, released = get(ctx)['document']['actions'], []
    region = lambda: fixture.observe().get('bindings', {}).get('region', {})

    def has_it():
        """put.gd says so, and it is in the file that Budgie's compositor takes its hotkeys from."""
        return region().get('bound') is True and 'region' in hotkeys.on_labwc(ctx)

    def says(when):
        now = region()
        in_turn.found(ctx, when=when, put_gd_has_the_hotkey=now.get('bound'), what_put_gd_says=now.get('state') or now.get('error'),
                      the_desktop_has_it_for_put_gd='region' in hotkeys.on_labwc(ctx),
                      seconds_since_the_other_program_let_go=round(time.monotonic() - released[0], 1) if released else None)
    ctx.wait(lambda: region().get('bound') is False, 'external contender prevents native region binding')
    # put.gd also checks when its window comes to the front. That has to be over: from here on nothing is clicked, typed or brought forward.
    time.sleep(3)
    ctx.wait(lambda: not (call(ctx, 'ui.hotkeys', {'action': 'inspect'})['status'] or {}).get('checking'),
             'put.gd has ended a check of its own', timeout=30)
    ctx.expect(not has_it(), 'put.gd is still refused the hotkey while the other program has it')
    says('the other program has the hotkey')
    ctx.frame('refused', window='settings')

    def go():
        released.append(time.monotonic())
        fixture.release()

    def back():
        try:
            ctx.wait(has_it, SHOWS, timeout=20)
        finally:
            says('after the other program let go' if released else 'before the other program let go')
    # Red: the same look while the other program still has the hotkey.
    in_turn.act(ctx, go, back, shows=SHOWS)
    ctx.frame('back', window='settings')
    ctx.expect(get(ctx)['document']['actions'] == before, 'the saved hotkeys are unchanged')
    pressed(ctx)
    in_turn.end(ctx)


def pressed(ctx):
    """What a person notices: the hotkey starts a capture again. The capture is cancelled, so nothing is saved."""
    regions = lambda: {o['id']: o['state'] for o in ctx.call('operation.recent')['operations'] if o['action'] == 'region'}
    known, new, running = set(regions()), {}, ('accepted', 'acquiring')

    def started():
        new.update({name: state for name, state in regions().items() if name not in known})
        return any(state == 'acquiring' for state in new.values())
    ctx.key_drawn(hotkeys.TAKEN, 0, lambda image: True)
    try:
        ctx.wait(started, 'the hotkey starts a capture', timeout=15)
        time.sleep(1)       # the selector is drawn a moment after the capture began
        ctx.frame('the-capture-the-hotkey-started')
    finally:
        for name, state in regions().items():
            if name not in known and state in running:
                ctx.call('operation.cancel', {'id': name})
    ctx.wait(lambda: not any(state in running for name, state in regions().items() if name not in known), 'the capture is over once it is cancelled', timeout=15)
