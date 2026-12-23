"""How a check of the map suite proves each name it promises.

    from tools.lab.map_suite.proof import proves

    with proves(ctx, 'region.live-mode', 'the saved picture shows what the screen showed', 'saved'):
        ctx.expect(picture == screen, ...)

For every action or check the recipe promises there is one such block around the test that shows it, and none for two
actions: one failure would then stand for both. An action and the check it belongs to may share one. 'saved' is the
label of a frame, or the name of a file in the check's own folder: what a person would look at. If the test in the
block says no after the thing was broken, the run has missed exactly that name; the deliberate failure of the check
needs this for each name. A test that says no before that, or of another name while the picture is an older one, has
failed for some other reason, and that proves nothing.
The words must be the same in both runs, so what was measured goes into the test's own message.

It is written beside the run's folder as RUN-proof.json. results.py puts it into the results, and
surface_map/proven.py lets a pass out only with it. A check without such blocks runs as before, but its pass stays here.
"""
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import shutil

MARKER = 'marker'       # stands for a name: the picture is new (surface_driver/marker.py)
BROKE = 'red run: broke the real thing here'     # a failure run's note, from surface_driver/context.py, break_here()
# The other scrolling checks break one thing after the other, and their note comes before the first (recipes/scroll.py, in_turn).
SCROLLS_WITH_ONE_BREAK = {'scroll.' + name for name in ('sticky', 'button_on_and_off', 'scrollbar_jump', 'full_screen', 'esc', 'from_the_command_line',
                                                        'from_an_agent', 'real_pages', 'memory')}
IN_TURN = re.compile(r'Expected: [1-9]\d* broken in turn, each one missed: ')
OLDER = 'PUTGD_MAP_OLDER'       # in the environment of a run whose check gets a picture from before the page changed


def _out(ctx):
    return Path(getattr(ctx, 'check_out', None) or ctx.out)     # a guest's check has its own folder


def _file(out):
    return Path(str(out) + '-proof.json')


def forget(out):
    """Before a run: nothing an interrupted one left behind may count for it."""
    _file(out).unlink(missing_ok=True)


def _note(ctx, kind, names, shown_by, picture):
    out = _out(ctx)
    found = read(out)
    picture = picture() if callable(picture) else picture
    frame = next((f.path for f in reversed(getattr(ctx, 'frames', ())) if f.label == picture), picture)
    more = {'file': str(frame)} if frame and (out / frame).is_file() else {}
    for name in names:
        part = dict(name=name, shown_by=shown_by, **more)
        if part not in found[kind]:     # the same test on another picture, such as the next monitor, keeps both
            found[kind].append(part)
    temporary = Path(str(_file(out)) + '.tmp')
    temporary.write_text(json.dumps(found, indent=1, ensure_ascii=False), encoding='utf-8')
    os.replace(temporary, _file(out))


def older_wanted(ctx):
    """Whether this check gets a picture from before the page's last change: the marker's own deliberate failure."""
    turn = getattr(ctx, 'red', None) and getattr(ctx, 'older_pictures', None)
    return bool(os.environ.get(OLDER) or turn and turn is ctx.recipe)


def _on_purpose(ctx, names):
    """Whether a miss of NAMES comes from what was broken. In an ordinary run nothing was, and its misses count as such."""
    if older_wanted(ctx):
        return names == [MARKER]
    return not getattr(ctx, 'red', None) or bool(ctx.broken) and names != [MARKER]


@contextmanager
def proves(ctx, names, shown_by, picture=None):
    """The test in this block shows NAMES: an action, a check, or one of each. PICTURE: the frame or file in which a
    person can see it, or a function that names it once the test has ended."""
    names = [names] if isinstance(names, str) else list(names)
    actions, checks = (set(getattr(ctx.recipe, kind, ())) for kind in ('interactions', 'checks'))
    if unknown := set(names) - actions - checks - {MARKER}:
        ctx.blocked('the check proves what it does not promise: ' + ', '.join(sorted(unknown)))
    if any(len(kind & set(names)) > 1 for kind in (actions, checks)) or MARKER in names and len(names) > 1:
        ctx.blocked('one test cannot prove several things: ' + ', '.join(names))
    try:
        yield
    except Exception as error:
        # The innermost block has the test that said no. Anything else that goes wrong is not an answer.
        if getattr(error, 'expected', False) and not getattr(error, 'noted', False):
            error.noted = True
            if _on_purpose(ctx, names):
                _note(ctx, 'missed', names, shown_by, picture)
        raise
    _note(ctx, 'shown', names, shown_by, picture)


def read(out):
    """What was proven and what was missed in the run whose folder is OUT."""
    try:
        return json.loads(_file(out).read_text(encoding='utf-8'))
    except FileNotFoundError:
        return {'shown': [], 'missed': []}


def used(out):
    """Whether the run whose folder is OUT has got to a proves() block."""
    return any(read(out).values())


def signed_file(out, frames, named):
    """(path in OUT, None), or (None, why not) of the file that a second agent named: the path of one, or the label of a frame. The
    driver ends with a picture of its own, labelled `after`, when the check has put things back. So a label with several different
    pictures says nothing. A path that begins with compared/ may lead to the pictures the editor's checks save beside their folder; older
    entries call them ../CHECK-compared/, which from a failure's folder would lead to the pass."""
    out = Path(out)
    older = re.fullmatch(r'\.\./([\w.]+)-(compared/[^/]+)', named)
    if older and (out.name + '-').startswith(older[1] + '-'):
        named = older[2]
    labelled = [f['path'] for f in frames if f['label'] == named]
    for path in labelled or [named]:
        if Path(path).is_absolute() or '..' in Path(path).parts or not (out / path).resolve().is_relative_to(out.resolve()):
            return None, 'the path %r leads out of the folder of this check' % path
    if len({(out / path).read_bytes() for path in labelled if (out / path).is_file()}) > 1:
        return None, 'the label %r has several different pictures, so name the path of the right one: %s' % (named, ', '.join(labelled))
    path = labelled[-1] if labelled else named
    beside = '../%s-%s' % (out.name, path)
    if not path.startswith('compared/') or (out / path).is_file() or not (out / beside).is_file():
        return path, None
    if not (out / beside).resolve().is_relative_to(out.resolve().parent / (out.name + '-compared')):
        return None, 'the path %r leads out of the folder of this check' % path
    return beside, None


def frames_of(out):
    try:
        return json.loads((Path(out) / 'receipt.json').read_text(encoding='utf-8'))['interactions'][0].get('frames', ())
    except (OSError, ValueError, LookupError):
        return ()


def named_in(entries):
    """(name, words) -> the file that the newest of these ENTRIES names for this test. It holds for every pass and every failure of this
    version of the check, whatever file the check has noted, so that the two are always compared by the same one."""
    return {(name, words): entry['files'][words] for entry in reversed(entries) for name in entry['tests'] if name != MARKER
            for words in entry['tests'][name] if words in entry['files']}


def by_hand(out, red, entries, recipe):
    """(entry, parts): the same as proves() notes, for a check without it. ENTRIES: what second agents signed for this version of it,
    newest first. The driver's receipt in OUT has the words of every test that a pass went through, or of those that said no, and a
    proves() block notes its own beside it. What failed before anything was broken missed nothing."""
    try:
        row = json.loads((Path(out) / 'receipt.json').read_text(encoding='utf-8'))['interactions'][0]
    except (OSError, ValueError, LookupError):
        return None, []
    if red and BROKE not in (row.get('note') or ''):
        return None, []
    if red and recipe.startswith('scroll.') and recipe not in SCROLLS_WITH_ONE_BREAK and not IN_TURN.match(row.get('reason') or ''):
        return None, []
    said, missed = row.get('reason' if red else 'proved') or '', []
    # What a proves() block has noted has its words in its own file, and not always in the driver's receipt.
    noted = {(p['name'], p['shown_by']) for p in read(out)['missed' if red else 'shown']}
    # "Expected: A", "Expected: 2 left out or broken in turn, each one missed: A; B", or "Expected: A; and: timeout: B" (Proofs.end)
    said = re.sub(r'^Expected: (\d+ [a-z ]+, each one missed: )?', '', said)
    joint = r'(^|; (?:and: (?:timeout: |(?!timeout: ))|(?!and: )))' if red else r'(^|; )'     # it belongs to no test, whatever the words
    for entry in entries:
        signed = [(name, words) for name in entry['tests'] for words in entry['tests'][name] if words in entry['files'] or name == MARKER]
        # The words begin a sentence and end with a word. Short ones are a whole one, up to what was measured, or they would fit nearly
        # every test.
        parts = [dict(name=name, shown_by=words) for name, words in signed if (name, words) in noted
                 or re.search(joint + re.escape(words) + (r'(?!\w)' if len(words) >= 15 else r'($|: |; | \()'), said)]
        if not red and len(parts) == len(signed):
            return entry, parts
        missed += [p for p in parts if p not in missed] if red else []
    return None, missed


def for_row(out, red, kept, signed=(), named=None):
    """A result's `proof`: what a pass showed, or what a failure missed, also what somebody SIGNED. Its files are copied into the folder
    KEPT. NAMED: named_in() the entries. Where a second agent named a file, only that one counts, and never the one the check noted; if
    it is missing or refused, the part has none."""
    test, noted, proof = lambda p: (p['name'], p['shown_by']), read(out)['missed' if red else 'shown'], []
    found = {t: signed_file(out, frames_of(out), file)[0] for t, file in (named or {}).items()}
    tests = dict.fromkeys(test(p) for p in [*noted, *signed])
    for part in [p for p in noted if test(p) not in found] + [dict(name=t[0], shown_by=t[1], file=found.get(t)) for t in tests
                                                             if t in found or t not in {test(n) for n in noted}]:
        part = dict(part)
        if name := part.pop('file', None):
            path = Path(out) / name
            if not path.is_file():      # somebody has deleted it since: then the pass has no file, and stays here
                proof.append(part)
                continue
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
            Path(kept).mkdir(parents=True, exist_ok=True)
            place = Path(kept) / (digest + path.suffix)
            if place.exists():
                os.utime(place)         # round.py deletes old ones
            else:
                shutil.copyfile(path, str(place) + '.part')
                os.replace(str(place) + '.part', place)
            part['sha256'] = digest
        proof.append(part)
    return proof
