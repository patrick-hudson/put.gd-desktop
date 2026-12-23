"""Capture style: set a look by hand, take a screenshot of the desktop and look at the pixels around it.

Every screenshot is taken of a page that shows a new number, and the picture must have that number.
A red run puts the old style back behind the Settings page, so the setting has no effect: each kind of setting in turn.
Last, it holds a picture that is older than the page.
"""
from __future__ import annotations

import base64
import io
import json
import time

from tools.lab.surface_driver import marker
from tools.lab.surface_driver.api import recipe
from tools.lab.surface_driver.catalog import image_modules
from . import in_turn
from .settings import choose, frame, opened, patch, persisted, saved, value_is, visible
from .settings_effects import _files, _invoke, _script
from .settings_input import click as live_click, controls, enter_text

NEEDS = ('diagnostics-upload',)
OFF = {'preferences': {'captureStyle': {'enabled': False}}}
SAVED = 'the-saved-picture'
LARGER, COLOURS = ': the picture is larger by the same border on every side', ': the border has its colours'
GRAPHITE, AMBER, PAPER = ('#383633', '#1c1c1b'), ('#f2c98a', '#c9733a'), ('#efeee9', '#efeee9')
# The size, two opposite corners, and with the plain size of the screen also: the corner of the screenshot
# itself, and the middle of the backdrop just under it. The middle of the picture shows the marker. A small copy of
# all of it is kept for a person to look at, with pink where it is transparent.
LOOK = '''import base64, io, json, sys
from PIL import Image
Image.MAX_IMAGE_PIXELS = None
im = Image.open(sys.argv[1]).convert('RGBA')
w, h = im.size
pad = (w - int(sys.argv[2])) // 2
part = io.BytesIO()
im.crop((w // 2 - 200, h // 2 - 200, w // 2 + 200, h // 2 + 200)).convert('L').save(part, 'PNG')
small, whole = im.copy(), io.BytesIO()
small.thumbnail((960, 960))
Image.alpha_composite(Image.new('RGBA', small.size, '#ff00ff'), small).convert('RGB').save(whole, 'PNG')
at = lambda x, y: im.getpixel((min(max(x, 0), w - 1), min(max(y, 0), h - 1)))
print(json.dumps({'size': im.size, 'corners': [at(0, 0), at(w - 1, h - 1)], 'all_around': [at(x, y) for x in (0, w // 2, w - 1) for y in (0, h // 2, h - 1) if (x, y) != (w // 2, h // 2)],
                  'left_and_top_edge': [[at(pad - 3, h // 2), at(pad, h // 2)], [at(w // 2, pad - 3), at(w // 2, pad)]], 'inner': at(pad, pad), 'under': at(w // 2, h - pad + 1),
                  'middle': base64.b64encode(part.getvalue()).decode(), 'whole': base64.b64encode(whole.getvalue()).decode()}))
'''


def _shot(ctx, test, width=0):
    """Take a screenshot of the desktop, as its hotkey does. TEST looks at the saved picture, and the picture is a new one."""
    try:
        with marker.window(ctx, full=True) as page, marker.fresh(ctx, page) as mark:
            path = _invoke(ctx, 'desktop')['items'][0]['local']['path']
            seen = json.loads(_script(ctx, LOOK, path, str(width)))
            middle, whole = (image_modules()[0].open(io.BytesIO(base64.b64decode(seen.pop(part)))) for part in ('middle', 'whole'))
            in_turn.picture(ctx, SAVED, whole)
            in_turn.found(ctx, size=seen['size'], two_far_corners=seen['corners'], corner_of_the_screenshot=seen['inner'], just_under_it=seen['under'],
                          corners_and_sides_of_the_border=seen['all_around'], just_outside_and_inside_the_left_and_the_top_edge=seen['left_and_top_edge'],
                          markers_in_it=sorted(marker.read(middle)), marker_on_the_page=mark.value)
            test(seen)
            mark.check(middle)
    finally:
        ctx.view('ui.show', {'view': 'settings'})
    return seen


def _old_picture(ctx, seen):
    """The last deliberate failure: the picture is older than the page."""
    in_turn.look(ctx, lambda: marker.older(ctx), seen, lambda: marker.older(ctx, False), shows=marker.MARKER)


def _rgb(colour):
    return tuple(int(colour[i:i + 2], 16) for i in (1, 3, 5))


def _near(seen, colour, by=6):
    return all(abs(a - b) <= by for a, b in zip(seen, _rgb(colour))) and seen[3] == 255


def _around(ctx, plain, colours, what, also=lambda seen: None):
    """The screenshot has a border on all sides, in these colours at its two far corners. ALSO tests more of it."""
    def test(seen):
        wide, high = (seen['size'][i] - plain['size'][i] for i in (0, 1))
        ctx.note(what + ': ' + json.dumps(seen))
        ctx.expect(wide == high > 0, what + LARGER)
        ctx.expect(all(_near(c, wanted) for c, wanted in zip(seen['corners'], colours)) if colours else
                   all(c[3] == 0 for c in seen['corners']), what + COLOURS)
        ctx.expect(all(c[3] == (255 if colours else 0) for c in seen['all_around']), what + ': the border goes all around')
        # The page has a white edge, so the screenshot itself begins at the first white pixel.
        ctx.expect(all(inside == [255] * 4 and (outside[3] == 0 or min(outside[:3]) < 248) for outside, inside in seen['left_and_top_edge']),
                   what + ': the screenshot begins where the border ends')
        also(seen)
    return _shot(ctx, test, plain['size'][0])


def _page(ctx, on=True):
    """The Capture page, and what a screenshot looks like without a style."""
    opened(ctx, 1, fixture=NEEDS[0])
    ctx._fixture_manager.scope.initialize()
    screen = ctx.target.capture_image(0).size
    plain = _shot(ctx, lambda seen: ctx.expect(seen['size'][0] >= screen[0] and seen['size'][1] >= screen[1], 'without a style the picture is the screen'))
    if on:
        live_click(ctx, 'captureStyleEnabled')
        saved(ctx, 'preferences.captureStyle.enabled', True, 1)
    frame(ctx, 'before', 1)
    return plain


def _shows(ctx, change, seen, shows):
    """CHANGE the style by hand, then SEEN looks at a screenshot, with the test SHOWS. In a red run the style of before is back first."""
    old = {'preferences': {'captureStyle': persisted(ctx)['preferences']['captureStyle']}}
    change()
    return in_turn.setting(ctx, old, seen, shows=shows, kept=SAVED)


def _custom(ctx, index, kind):
    choose(ctx, 'captureStyleBackdrop', index)
    saved(ctx, 'preferences.captureStyle.backdrop.kind', kind, 1)


def _pick(ctx, control, colour, button='Use color'):
    """Type a colour into the picker that this button opens. The one for a gradient's second colour has a title of its own."""
    title = 'Gradient end color' if control == 'captureStyleColorEnd' else 'Backdrop color'
    windows = ctx.profile.setdefault('windows', {})
    before = windows.get('colorPicker')
    windows['colorPicker'] = {**(before or {}), 'title': '^' + title}
    try:
        _type_colour(ctx, control, title, colour, button)
    finally:
        if before is None:
            windows.pop('colorPicker', None)
        else:
            windows['colorPicker'] = before


def _type_colour(ctx, control, title, colour, button):
    live_click(ctx, control)
    ctx.wait(lambda: visible(ctx, '^' + title + ' — put.gd$'), 'the color picker opens')
    ctx.click('class:QLineEdit', window='colorPicker')
    ctx.keys('Ctrl+A')
    ctx.type_text(colour)
    ctx.frame('picker-' + button)
    ctx.click('text:' + button, window='colorPicker')
    ctx.wait(lambda: not visible(ctx, '^' + title + ' — put.gd$'), button + ' closes the picker')


@recipe('capture.capture-style', needs=NEEDS, timeout=420, red=in_turn.red)
@in_turn.check
def capture_style(ctx):
    """Off at first: a screenshot is just the screen. On: it gets a border. Off again: just the screen."""
    plain = _page(ctx, on=False)
    screen, switched_on = 'Style screenshots off: just the screen again', 'Style screenshots on'
    just = lambda: _shot(ctx, lambda seen: ctx.expect(seen['size'] == plain['size'], screen))
    bordered = lambda: _around(ctx, plain, GRAPHITE, switched_on)

    def at_first():
        # The page on the screen has a white edge: any border would show around it.
        _shot(ctx, lambda seen: ctx.expect(all(c == [255] * 4 for c in seen['all_around']), 'at first a screenshot has no border'))
        # A new profile's file says nothing about it: then the known default counts.
        ctx.expect(value_is(persisted(ctx), 'preferences.captureStyle.enabled', False), 'Style screenshots is off at first')
    in_turn.look(ctx, lambda: patch(ctx, {'preferences': {'captureStyle': {'enabled': True}}}), at_first, lambda: patch(ctx, OFF),
                 shows='at first a screenshot has no border', kept=SAVED)
    for on in (True, False):
        live_click(ctx, 'captureStyleEnabled')
        saved(ctx, 'preferences.captureStyle.enabled', on, 1)
        in_turn.setting(ctx, {'preferences': {'captureStyle': {'enabled': not on}}},
                        bordered if on else just, shows=switched_on + LARGER if on else screen, kept=SAVED)
        ctx.frame('style-' + ('on' if on else 'off'), window='settings')
        if on:
            # Red: a border of the same size, in the colours of another look.
            in_turn.setting(ctx, {'preferences': {'captureStyle': {'backdrop': {'kind': 'gradient', 'color': AMBER[0], 'colorEnd': AMBER[1]}}}},
                            bordered, shows=switched_on + COLOURS, kept=SAVED)
    _old_picture(ctx, just)
    in_turn.end(ctx)


@recipe('capture.capture-style-look', needs=NEEDS, timeout=900, red=in_turn.red)
@in_turn.check
def look(ctx):
    """Each look draws its own border; padding, corners and shadow change the picture as they say; Custom lets a person choose the backdrop."""
    plain = _page(ctx)
    in_turn.look(ctx, lambda: patch(ctx, OFF), lambda: _around(ctx, plain, GRAPHITE, 'Graphite'),
                 lambda: patch(ctx, {'preferences': {'captureStyle': {'enabled': True}}}), shows='Graphite' + LARGER, kept=SAVED)
    for index, name, colours in ((1, 'Amber', AMBER), (3, 'Clear', None), (2, 'Paper', PAPER)):
        def picked():
            choose(ctx, 'captureStyleLook', index)
            time.sleep(1)
        paper = _shows(ctx, picked, lambda: _around(ctx, plain, colours, name), name + COLOURS)
        ctx.frame('look-' + name.lower(), window='settings')
    ctx.expect(not _near(paper['under'], PAPER[0], 2), 'a soft shadow darkens the border under the screenshot')
    # Now, while the look is still Paper: whoever changes the corners or the shadow of a look has Custom already.
    # What is chosen there is seen in the pictures of the check of the custom backdrop.
    query = {'owned': True, 'visible': True, 'showing': True, 'objectName': 'captureStyleBackdrop'}
    beside = ctx.profile.get('settings', {}).get('live_controls', {}).get('captureStyleBackdrop')   # Mint: by the words beside it
    offered = lambda: ctx.wait(lambda: controls(ctx, beside, ctx.geometry('settings')['pid']) if beside else ctx.accessible(query),
                               'Custom lets a person choose the backdrop')
    in_turn.act(ctx, lambda: choose(ctx, 'captureStyleLook', 4), offered, shows='Custom lets a person choose the backdrop', kept=in_turn.SCREEN)
    choose(ctx, 'captureStyleLook', 2)
    widths = {'medium': paper['size'][0]}

    def padding(index, size, compared):
        def picked():
            choose(ctx, 'captureStylePadding', index)
            saved(ctx, 'preferences.captureStyle.padding', size, 1)

        shows = size + ' padding makes the border ' + ('wider' if size == 'large' else 'narrower') + ' than medium'
        widths[size] = _shows(ctx, picked, lambda: _around(ctx, plain, PAPER, size + ' padding', lambda seen: ctx.expect(compared(seen['size'][0]), shows)), shows)['size'][0]
    padding(2, 'large', lambda wide: wide > widths['medium'])
    padding(0, 'small', lambda wide: wide < widths['medium'])
    ctx.note('width with each padding: ' + json.dumps(widths))
    choose(ctx, 'captureStylePadding', 1)
    saved(ctx, 'preferences.captureStyle.padding', 'medium', 1)

    def off(control, key):
        live_click(ctx, control)
        saved(ctx, 'preferences.captureStyle.' + key, False, 1)

    there, no_shadow = 'the corner of the screenshot was cut off before and is there now', 'no shadow is left under the screenshot'

    def square():
        # The page is white up to its edge, so the picture's own corner is white as soon as it is there.
        return _around(ctx, plain, PAPER, 'square corners', lambda seen: ctx.expect(
            _near(seen['inner'], '#ffffff', 2) and not _near(paper['inner'], '#ffffff', 2), there))

    def flat():
        return _around(ctx, plain, PAPER, 'no shadow', lambda seen: ctx.expect(
            _near(seen['under'], PAPER[0], 2), no_shadow))

    def shaded():
        # Far from the corners it is the same shadow; put.gd up to 26.1222.9658 drew almost none here (#3030).
        return _around(ctx, plain, PAPER, 'square corners', lambda seen: ctx.expect(
            all(abs(a - b) <= 4 for a, b in zip(seen['under'], paper['under'])), stays))
    stays = 'the shadow is as dark under square corners as under round ones'
    shadow = lambda on: patch(ctx, {'preferences': {'captureStyle': {'shadow': on}}})
    _shows(ctx, lambda: off('captureStyleCorners', 'corners'), square, there)
    in_turn.look(ctx, lambda: shadow(False), shaded, lambda: shadow(True), shows=stays, kept=SAVED)
    _shows(ctx, lambda: off('captureStyleShadow', 'shadow'), flat, no_shadow)
    ctx.frame('after', window='settings')
    _old_picture(ctx, flat)
    in_turn.end(ctx)


@recipe('confirm.custom-color', needs=NEEDS, timeout=600, red=in_turn.red)
@in_turn.check
def custom_color(ctx):
    """Cancel leaves the colour as it was; Use color draws the border in the colour that was typed."""
    plain = _page(ctx)
    choose(ctx, 'captureStyleLook', 4)
    _custom(ctx, 0, 'color')
    before = persisted(ctx)['preferences']['captureStyle']['backdrop']
    backdrop = lambda value: patch(ctx, {'preferences': {'captureStyle': {'backdrop': value}}})
    _pick(ctx, 'captureStyleColor', '#aa1122', 'Cancel')

    def everywhere(colour, what):
        """All four corners, and the middle of each side."""
        return lambda seen: ctx.expect(all(_near(c, colour) for c in seen['all_around']), what + ': the border has its colour at every corner and side')

    def same():
        _around(ctx, plain, (before['color'],) * 2, 'after Cancel', everywhere(before['color'], 'after Cancel'))
        ctx.expect(persisted(ctx)['preferences']['captureStyle']['backdrop'] == before, 'Cancel changes nothing')
    # Red: Cancel takes the typed colour all the same.
    in_turn.look(ctx, lambda: backdrop({**before, 'color': '#aa1122'}), same, lambda: backdrop(before), shows='after Cancel' + COLOURS, kept=SAVED)
    ctx.frame('cancelled', window='settings')

    def used():
        _pick(ctx, 'captureStyleColor', '#22aa55')
        saved(ctx, 'preferences.captureStyle.backdrop.color', '#22aa55', 1)
    after = lambda: _around(ctx, plain, ('#22aa55',) * 2, 'after Use color', everywhere('#22aa55', 'after Use color'))
    _shows(ctx, used, after, 'after Use color' + COLOURS)
    ctx.frame('picked', window='settings')
    _old_picture(ctx, after)
    in_turn.end(ctx)


@recipe('capture.capture-style-custom', needs=('file-dialog-fallback', *NEEDS), timeout=900, red=in_turn.red)
@in_turn.check
def custom(ctx):
    """A border of one colour, a gradient of two, a picture, or nothing: each shows in the next screenshot."""
    from . import dialogs
    dialogs._backend(ctx, 'fallback')
    plain = _page(ctx)
    choose(ctx, 'captureStyleLook', 4)
    _custom(ctx, 0, 'color')

    def colour():
        _pick(ctx, 'captureStyleColor', '#22aa55')
        saved(ctx, 'preferences.captureStyle.backdrop.color', '#22aa55', 1)
    _shows(ctx, colour, lambda: _around(ctx, plain, ('#22aa55',) * 2, 'one colour'), 'one colour' + COLOURS)

    def gradient():
        _custom(ctx, 1, 'gradient')
        _pick(ctx, 'captureStyleColorEnd', '#2244cc')
        saved(ctx, 'preferences.captureStyle.backdrop.colorEnd', '#2244cc', 1)
    _shows(ctx, gradient, lambda: _around(ctx, plain, ('#22aa55', '#2244cc'), 'a gradient of two colours'), 'a gradient of two colours' + COLOURS)
    ctx.frame('gradient', window='settings')
    picture = _files(ctx, 'backdrop', behind__png=2)[0]
    # The picture is stretched over the whole border, so its own corners are the corners.
    wanted = json.loads(_script(ctx, LOOK, picture, '0'))['corners']

    def chosen():
        # Without a picture yet, picking the entry opens the chooser at once.
        live_click(ctx, 'captureStyleBackdrop')
        ctx.keys('Esc', 'Alt+Down', 'Home', 'Down', 'Down', 'Return')
        ctx.profile.setdefault('windows', {}).setdefault('putgdFileDialog', {})['title'] = '^Choose a backdrop picture — put.gd$'
        ctx.wait(lambda: visible(ctx, '^Choose a backdrop picture — put.gd$'), 'the picture can be chosen')
        ctx.click('class:QLineEdit', window='putgdFileDialog')
        ctx.keys('Ctrl+A')
        # Pasted: while a path is typed, Qt's list of what fits lies over the dialog (Debian, 2026-12-23).
        enter_text(ctx, picture)
        ctx.keys('Return')
        saved(ctx, 'preferences.captureStyle.backdrop.kind', 'picture', 1)

    def behind():
        def test(seen):
            ctx.note('picture: ' + json.dumps([seen, wanted]))
            ctx.expect(seen['size'][0] > plain['size'][0] and all(max(abs(a - b) for a, b in zip(x[:3], y[:3])) < 25 for x, y in zip(seen['corners'], wanted)),
                       'the chosen picture lies behind the screenshot')
        return _shot(ctx, test, plain['size'][0])
    _shows(ctx, chosen, behind, 'the chosen picture lies behind the screenshot')
    ctx.frame('picture', window='settings')
    nothing = lambda: _around(ctx, plain, None, 'nothing behind it')
    _shows(ctx, lambda: _custom(ctx, 3, 'none'), nothing, 'nothing behind it' + COLOURS)
    ctx.frame('none', window='settings')
    _old_picture(ctx, nothing)
    in_turn.end(ctx)
