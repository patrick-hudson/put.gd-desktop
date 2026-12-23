"""One deliberate failure for a check that shows several things: each is broken in turn, and the check's own test must miss it.

A normal run only runs the tests. A red run first breaks one thing and runs its test, which must say no; then it is made
whole again and the check goes on to the next. At the end the red run fails with everything that was missed.

Each of them is noted as a proof (map_suite/proof.py): the pass says which test showed it, and the red run that this very test
missed it. If another test says no, or nothing was kept that shows it, the run stops there. A red run that stops
anywhere before its end proves nothing: see check().
"""
from __future__ import annotations

import contextlib
import functools
import os
import time

from tools.lab.map_suite.proof import MARKER, OLDER, proves
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.receipts import write_json

FOUND = 'found.json'
SCREEN = 'shown'


def red(ctx):
    """The recipe's red function: from here on LOOK and ACT break things."""
    ctx.missed, ctx.turns_of = [], ctx.recipe


def check(function):
    """Around every such check. In a red run only end() may say no: a failure anywhere else, also of a test with nothing broken,
    comes before the last break, so the run couldn't do its work and none of its misses count."""
    @functools.wraps(function)
    def whole(ctx):
        try:
            return function(ctx)
        except RecipeFailed as error:
            # The run with an older picture has another deliberate failure: the marker's.
            if not ctx.red or getattr(error, 'every_break', False) or os.environ.get(OLDER):
                raise
            raise RecipeBlocked('the red run stopped before its end: ' + str(error)) from error
    return whole


def _begin(ctx):
    """The first break is noted by the driver. `broken` stays true only while _no looks at a broken thing: no other miss counts."""
    if ctx.red and getattr(ctx, 'turns_of', None) is not ctx.recipe:
        ctx.break_here()
        ctx.broken = False


def look(ctx, breaks, seen, repair=None, *, shows, names=None, kept=FOUND):
    """SEEN holds. In a red run BREAKS undoes that first, and SEEN must say no; after REPAIR it must say yes again.

    SHOWS is the test in SEEN that must miss it, in its own words: that is the proof of NAMES, which a check that promises more
    than one name must write down here each time. KEPT is where a person can see it: FOUND, for which SEEN calls found(), the label of a frame, or SCREEN for a
    picture of the desktop, which is taken here. With SHOWS=MARKER the page is newer than the picture, and marker.py has the proof.
    """
    _begin(ctx)
    if not ctx.red:
        return _yes(ctx, seen, shows, names, kept)
    breaks()
    try:
        _no(ctx, seen, shows, names, kept)
    except Exception:
        # The run stops here, but what was broken may lie outside its own profile.
        if repair:
            with contextlib.suppress(Exception):
                repair()
        raise
    if repair:
        repair()
        return seen()


def act(ctx, do, seen, *, shows, names=None, kept=FOUND):
    """DO something, and then SEEN holds. A red run looks before it is done: as if nothing had happened. The rest is as in look()."""
    _begin(ctx)
    if ctx.red:
        _no(ctx, seen, shows, names, kept)
        do()
        return seen()
    do()
    return _yes(ctx, seen, shows, names, kept)


def setting(ctx, old, seen, *, shows, names=None, kept=FOUND):
    """SEEN is what the setting that was just saved does. In a red run put.gd goes on with the OLD one behind the page."""
    from . import settings
    new = _same_keys(settings.get(ctx)['document'], old)
    return look(ctx, lambda: settings.patch(ctx, old), seen, lambda: settings.patch(ctx, new), shows=shows, names=names, kept=kept)


def stays(ctx, right, what):
    """RIGHT comes true and is still true two seconds later: put.gd does not take it back."""
    ctx.wait(right, what)
    time.sleep(2)
    ctx.expect(right(), what + ', and that stays')


def keep(ctx, seen):
    """What the check found, in words, in a file of the run that a person can open later."""
    ctx.found_times = _written(ctx) + 1
    write_json(ctx.evidence.out / FOUND, seen, redactor=ctx.evidence.redactor)


def found(ctx, **what):
    """The same, one line at a time: each look adds what it saw, also the ones in a red run that must say no."""
    if getattr(ctx, 'found_by', None) is not ctx.recipe:
        ctx.found_by, ctx.found = ctx.recipe, []
    ctx.found.append({name.replace('_', ' '): value for name, value in what.items()})
    keep(ctx, ctx.found)


def picture(ctx, label, image):
    """Keep IMAGE, a picture that put.gd made, among the frames of the run, so that a person can look at it."""
    from tools.lab.surface_driver.api import Frame
    folder = ctx.out / 'frames' / ctx.recipe.name
    folder.mkdir(parents=True, exist_ok=True)
    path = folder / ('%02d-%s.png' % (len(ctx.frames), label))
    ctx.evidence.frame(image, path)
    ctx.frames.append(Frame(label, str(path.relative_to(ctx.out)), None, None))


def end(ctx):
    """The last line of such a check: every promised name had its test here. A red run fails with what it missed."""
    if left := set(_promised(ctx)) - _answered(ctx):
        ctx.blocked('nothing here ' + ('broke' if ctx.red else 'showed') + ' what the check promises: ' + ', '.join(sorted(left)))
    if ctx.red:
        try:
            ctx.expect(False, '%d broken in turn, each one missed: %s' % (len(ctx.missed), '; '.join(ctx.missed)))
        except RecipeFailed as error:
            error.every_break = True
            raise


def _promised(ctx):
    return [*ctx.recipe.interactions, *ctx.recipe.checks]


def _names(ctx, names):
    if not names and len(_promised(ctx)) != 1:
        ctx.blocked('the check promises several things and does not say which one this shows')
    return names or _promised(ctx)


def _answered(ctx):
    """The names that this check has shown, or missed in a red run, up to now."""
    if getattr(ctx, 'answered_by', None) is not ctx.recipe:
        ctx.answered_by, ctx.answered = ctx.recipe, set()
    return ctx.answered


def _yes(ctx, seen, shows, names, kept):
    if shows is MARKER:
        return seen()
    names, label = _names(ctx, names), _label(ctx, kept)
    before, ctx.proved = ctx.proved, []
    try:
        with proves(ctx, names, shows, label):
            written, frames = _written(ctx), len(ctx.frames)
            result = seen()
            if ctx.evidence.redactor.text(shows) not in ctx.proved:
                ctx.blocked('this test did not run: ' + shows)
            if kept == SCREEN:
                ctx.frame(label)
            elif _written(ctx) == written if kept == FOUND else all(frame.label != label for frame in ctx.frames[frames:]):
                ctx.blocked('nothing was kept that shows: ' + shows)
    finally:
        ctx.proved = before + [text for text in ctx.proved if text not in before]
    _answered(ctx).update(names)
    return result


def _no(ctx, seen, shows, names, kept):
    ctx.broken = True
    try:
        if shows is MARKER:
            seen()
        else:
            names = _names(ctx, names)
            with proves(ctx, names, shows, _label(ctx, kept)):
                try:
                    seen()
                except RecipeFailed as error:
                    if getattr(error, 'expected', False) and not _says(error, shows):
                        raise RecipeBlocked('another test missed it than the one that shows it: ' + str(error)) from error
                    raise
    except RecipeFailed as error:
        if not getattr(error, 'expected', False):
            raise
        if not getattr(error, 'noted', False):
            raise RecipeBlocked('the picture was too old, and another test missed that: ' + str(error)) from error
        if shows is not MARKER:
            _answered(ctx).update(names)
        ctx.missed.append(str(error).removeprefix('timeout: '))
        ctx.note('missed: ' + ctx.missed[-1])
        ctx.frame('missed-%d' % len(ctx.missed))    # the desktop as it is now, with the thing still broken
    else:
        raise RecipeBlocked('the check says yes to something broken, after %d that it missed' % len(ctx.missed))
    finally:
        ctx.broken = False


def _label(ctx, kept):
    """Every picture of the desktop that is taken here has a label of its own."""
    return SCREEN + '-%d' % len(ctx.frames) if kept == SCREEN else kept


def _written(ctx):
    return getattr(ctx, 'found_times', 0)


def _says(error, shows):
    """The error has the words of this test; what the test saw may follow them."""
    said = str(error).removeprefix('timeout: ')
    return said == shows or said.startswith((shows + ', and that stays', shows + '; '))


def _same_keys(document, old):
    return {key: _same_keys(document[key], value) if isinstance(value, dict) and isinstance(document.get(key), dict) else document.get(key)
            for key, value in old.items()}
