#!/usr/bin/env python3
"""Which results may be published, and the second looks of agreed.json.

  proven.py check FILE...          what each result in these results files still lacks
  proven.py agree FILE... --recipe NAME [--desktop DESKTOP] --by WHO --tried "nothing found: WHAT WAS TRIED"
                                   [--package PACKAGE] [--placement guest] [--scale 125] [--no-pictures]
                                   note in agreed.json that a second agent tried to make this pass wrong
  proven.py agree RUNFOLDER... --recipe NAME --test ACTION "WORDS" PICTURE [--test ...] [--shows "LINE"] [--new "WHY" "WORDS"] --by ... --tried ...
                                   the same for a check without proves() blocks: sign each action by hand

A pass goes out when it names its check, ran from a clean copy of a commit of ours that its `source` names, and its check wasn't wrong
then (voided.json). It needs no signature. Until 2026-12-23 it did, and `agree` still signs only when, for every action and check:
- a test of its own showed it (map_suite/proof.py), with a file that is kept in the folder KEPT under its SHA-256;
- that same test missed in a failure made on purpose: same recipe, commit of ours, build, desktop, package, scale and placement;
- one of those failures left another file for that test, or the kept file couldn't tell the two apart;
- both ran from a clean copy of that commit, as each result's `source` says;
- no other action of the pass has a test with the same words, because one failure would then stand for both;
- a second agent looked at these tests of the check, word for word, on this desktop, package, scale and placement, and wrote
  what it tried. Another action or other words need another look; a change elsewhere in the code needs none.
A check that looks at a captured picture also needs the marker (surface_driver/marker.py), passed and refused.

A check without proves() blocks can be signed by hand, from the run folders of its pass and of its failures on purpose. For each action the
second agent, who read the check and opened the files, names its test, in WORDS that stand in the failure's `reason` and in the pass, and
the PICTURE that shows it: a file in the check's folder, compared/NAME for one that the editor's checks save beside it, the label of a
frame if only one picture has it, or - for a test that looks at none, whose words are kept then. In the run that was signed, this file
counts also where the check itself noted another one. results.py finds these words in the receipts of every run of that version of the
check, and everything above holds for them too.
The pass goes out for the actions that are signed, and for no other. --shows is a line for the page, for a check that shows less than its
title says. --new says why the picture is new where the check has no marker, and in which words the failure on purpose refused an older one.
Where another check's failure did that, by the same function, --refused-by names it. It counts for passes of the same commit only.

A failure goes out when agreed.json has it as put.gd's fault: {"recipe", "fault": ISSUE, "by"}. Once it is repaired, the entry
also has `fixed`, the pull request, and `builds`, the builds it was confirmed on: a failure in any other build needs a new look.
Where the fault went away and nobody knows the repair, `builds` stands alone and `by` says so.
Where the issue is about only some of the actions of the check, `names` lists them. Failures made on
purpose go out with the pass they prove, if they missed one of its tests. The page asks the same of everything it reads
(evidence_results.set_apart), except for the kept files, which it doesn't have, and shows the others apart. Everything else goes
on a list, held.json beside the kept files, and the publishing step says how many.

The newest result counts. A failure outweighs every earlier pass of that check in the same place on its build, and held.json remembers
it for the next batches. While nobody has explained it, it is held back too, and only the fact goes out: which check, where, on which
build, when. That takes the earlier passes on its build and those on older ones out of the page's numbers, until the check passes there
again. If the failure was ours and not put.gd's, this entry in agreed.json brings them back: {"recipe", "desktop", "build", "at", "ours": WHY, "by"}. It
explains the one failure of that time, and no other. A pass also says when its check failed in the same run folder (`failedAt`), and a
batch that leaves a later failure out is refused.

Where a desktop or package doesn't have what a check is about, agreed.json says so: {"recipe", "desktop", "notHere": WHY, "by"}, and `package`
if it is only so with that one. The page then says "doesn't apply" with the reason, in place of "couldn't run". A real result of that
check in that place outweighs the entry. Only for what put.gd or the desktop doesn't have, never for what is hard to test.

Where every pass of a check on one desktop leaves the same thing out, because that desktop doesn't have it, agreed.json has the sentence
for the page: {"recipe", "desktop", "shows": SENTENCE, "by"}, and `package` if it is only so with that one. Each pass there gets it, unless
it already has one of its own. It changes no result and no number.

voided.json has the checks that turned out to be wrong: {"check", "before", "commit", "reason"}, with the commit that repaired it.
No pass from before that time counts any more, and no second look either.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
if __name__ == '__main__':
    sys.path.insert(0, str(HERE.parents[2]))
from tools.lab.map_suite.api import utc  # noqa: E402
from tools.lab.map_suite.proof import MARKER  # noqa: E402
from tools.lab.surface_map import automated  # noqa: E402

AGREED, VOIDED = HERE / 'agreed.json', HERE / 'voided.json'
SUBJECT = 'recipe', 'desktop', 'package', 'scale', 'placement'
SAME = *SUBJECT, 'build'      # of a pass and its failures; and one commit
RECORDING = re.compile(r'the (mp4|webm|gif|webp)( \w+)? file\b')     # recipes/recording.py, judge()
ELSEWHERE = object()        # instead of the folder with the kept files: the page asks for a file's hash, not for the file
PUBLISHED = 'it has been published'     # and so the page weighs it against the passes
PRIVATE_FIELDS = 'run', 'failedAt'      # for the list and the publishing step; never published


def kept_folder():
    base = Path(os.environ.get('PUTGD_MAP_SUITE_BASE', Path.home() / 'work/map-suite'))
    return Path(os.environ.get('PUTGD_MAP_KEPT', base / 'kept'))


def agreed():
    return json.loads(AGREED.read_text(encoding='utf-8'))


def not_here(rows, failures=()):
    """(the entries that say where a check doesn't apply, the rows without its tries there). An entry that a real result contradicts is left
    out, also one of the FAILURES that nobody has confirmed yet."""
    entries = []
    for entry in (a for a in agreed() if 'notHere' in a):
        there, failed = ([r for r in some if _same(r, entry, ('recipe', 'desktop')) and entry.get('package') in (None, r.get('package'))] for some in (rows, failures))
        if not failed and all(r['result'] == 'couldnt-run' for r in there):
            entries.append(entry)
            rows = [r for r in rows if r not in there]
    return entries, rows


def with_limits(rows):
    """The rows, and each pass with the sentence on what its check leaves out on that desktop, where agreed.json has one."""
    limits = [a for a in agreed() if 'shows' in a and 'tests' not in a]
    said = lambda row: next((a['shows'] for a in limits if _same(row, a, ('recipe', 'desktop')) and a.get('package') in (None, row.get('package'))), None)
    return [{**row, 'shows': line} if row['result'] == 'passed' and 'shows' not in row and (line := said(row)) else row for row in rows]


def void(entry):
    """Why this pass or second look counts no longer: its check was wrong at that time. Or None."""
    return next((v['reason'] for v in json.loads(VOIDED.read_text(encoding='utf-8'))
                 if v['check'] == entry.get('recipe') and entry['at'] < v['before']), None)


def is_kept(digest, kept):
    return kept is ELSEWHERE or any(hashlib.sha256(path.read_bytes()).hexdigest() == digest for path in Path(kept).glob(digest + '*'))


def required():
    """check -> the actions it uses every time."""
    return {r['key']: r['on'] for r in automated.read('release/checks.json')['checks'] if r.get('on')}


def names_of(row, required):
    """Everything this row turns green, also what the page adds by itself where `interactions` is missing."""
    return [n for n in [row.get('key'), *row.get('interactions', required.get(row.get('key'), []))] if n]


def fault(row, agreements):
    """The entry that confirms this failure as a fault of put.gd, or None. Its `names` may leave some of the row's out."""
    return next((a for a in agreements if row.get('issue') and a.get('fault') == row['issue'] and a['recipe'] == row.get('recipe')
                 and row['build'] in a.get('builds', [row['build']])), None)


def failed(row):
    """Whether this check failed by itself, and not on purpose."""
    return row['result'] == 'failed' and not row.get('red')


def unexplained(row, agreements):
    """Whether nobody has said that this failure was ours. ROW: a result, or what fact() leaves of it."""
    return not any('ours' in a and all(a.get(f) == row.get(f) for f in ('recipe', 'desktop', 'build', 'at')) for a in agreements)


def fact(row):
    """All that the public record says about a failure that nobody has explained."""
    return {f: row[f] for f in (*SUBJECT, 'build', 'at') if f in row}


def _made_by(row):
    return row.get('source', {}).get('commit'), row.get('code')


def undated(row):
    """Why nobody can tell which code of ours gave this row, or None."""
    if not all(_made_by(row)):
        return 'it does not say which commit of ours it ran from, so it has to run again'
    if row['source']['changed']:
        return 'it did not run from a clean copy of its commit, so it has to run again'


def tests_of(row, names):
    """name -> the words of every test that showed it in this row."""
    return {name: sorted({p['shown_by'] for p in row.get('proof', ()) if p['name'] == name}) for name in names}


def signed(row):
    """What second agents have signed by hand for this version of this check in this place, newest first."""
    return [a for a in reversed(agreed()) if 'files' in a and _same(a, row, (*SUBJECT, 'code')) and not void(a) and _of_this_commit(a, row)]


def _of_this_commit(look, row):
    """An entry that stands on another check's failure counts for the commit of that failure, and while that check was right."""
    refused = look.get('refusedBy')
    return not refused or refused['commit'] == row.get('source', {}).get('commit') and not void(refused)


def _same(one, two, fields):
    return all(one.get(f) == two.get(f) for f in fields)


UNLIMITED = ('it was signed with a sentence on what it leaves out, and this result does not have that sentence: write this file again, or '
             'sign it again with that sentence')


def looks_at(row, agreements, required):
    """The signatures that this pass may go out with."""
    names = names_of(row, required)
    return [a for a in agreements if a['recipe'] == row.get('recipe') and 'tests' in a and _same(a, row, (*SUBJECT, 'code') if 'files' in a else SUBJECT)
            and tests_of(row, names + [MARKER] * (MARKER in a['tests'])).items() <= a['tests'].items()
            and a['tried'].startswith('nothing found:') and not void(a) and _of_this_commit(a, row)]


def claims_too_much(row, looks):
    """Whether one of these signatures says that the check shows less than its title, and this row doesn't say it."""
    limits = {a['shows'] for a in looks if 'shows' in a}
    return bool(limits) and row.get('shows') not in limits


def lacks(row, rows, kept, agreements, required):
    """Why this result can't go out, or None. ROWS: everything of the same run of the same check that would go out with it."""
    if row['result'] == 'couldnt-run':
        return None
    if row.get('red'):
        missed = {(p['name'], p['shown_by']) for p in row.get('proof', ())}
        return undated(row) if any(_made_by(row) == _made_by(other) and other['result'] == 'passed' and not lacks(other, rows, kept, agreements, required)
                           and missed & {(p['name'], p['shown_by']) for p in other.get('proof', ()) if p['name'] in [*names_of(other, required), MARKER]}
                           for other in rows if not other.get('red')) else 'it missed no test of a proven pass'
    if row['result'] == 'failed':
        confirmed = fault(row, agreements)
        if not confirmed:
            return 'nobody has confirmed that this failure is a fault of put.gd'
        others = set(names_of(row, required)) - set(confirmed.get('names', names_of(row, required)))
        return 'its issue is not about ' + ', '.join(sorted(others)) if others else None
    if not row.get('recipe'):
        return 'it does not name its check'
    if not names_of(row, required):
        return 'it names no check and no action'
    if why := undated(row):
        return why
    if wrong := void(row):
        return 'its check was wrong then: ' + wrong
    return None


def unsigned(row, rows, kept, agreements, required):
    """Why this pass can't be signed, or None."""
    if not row.get('proof'):
        return 'it has no proof'
    if why := lacks(row, rows, kept, agreements, required):
        return why
    names = names_of(row, required)
    looks = looks_at(row, agreements, required)
    reds = [other for other in rows if other.get('red') and other['result'] == 'failed' and not undated(other)]
    failures = [(_made_by(other), p['name'], p['shown_by']) for other in reds for p in other.get('proof', ())]
    missed = {(name, words) for made_by, name, words in failures if made_by == _made_by(row)}
    files = lambda some, name, words: {p['sha256'] for r in some for p in r.get('proof', ()) if (p['name'], p['shown_by']) == (name, words) and 'sha256' in p}
    broken = [other for other in reds if _made_by(other) == _made_by(row)]
    owner, by_hand = {}, any('new' in a for a in looks)     # there the test that refuses an older picture may be that of an action
    # That a picture is new may be shown by another check's failure, in which the same function refused an older one; nothing else may.
    refused = {(MARKER, r['words']) for r in (a['refusedBy'] for a in looks if 'refusedBy' in a)}
    # What judges a recording says so in its words, whatever the second agent says.
    pictures = not any(a.get('pictures') is False for a in looks) or any(RECORDING.match(p['shown_by']) for p in row['proof'])
    key_words = {p['shown_by'] for p in row['proof'] if p['name'] == row.get('key')}
    for name in names + [MARKER] * pictures:
        tests = [p for p in row['proof'] if p['name'] == name]
        if name == MARKER and not tests:
            return 'nothing shows that its picture is new'
        if not tests:
            return 'no test of its own for ' + name
        for test in tests:
            words = test['shown_by']
            if name == MARKER and not by_hand and words in key_words:
                return 'one test for both %s and marker: %s' % (row['key'], words)
            if other := name != row.get('key') and not (name == MARKER and by_hand) and next((o for w, o in owner.items() if o != name and (w in words or words in w)), None):
                return 'one test for both %s and %s: %s' % (other, name, words)
            if name != row.get('key'):
                owner[words] = name
            if (name, test['shown_by']) not in missed | refused:
                if (name, test['shown_by']) in {failure[1:] for failure in failures}:
                    return 'its failure on purpose for %s ran from another commit or another check, so both have to run again from one' % name
                return 'no failure on purpose missed %s: %s' % (name, test['shown_by'])
            digest = test.get('sha256')
            if name != MARKER and not (digest and is_kept(digest, kept)):
                return 'the file that shows %s is not kept' % name
            theirs = files(broken, name, words)
            if name != MARKER and theirs and theirs <= files([row], name, words):
                return 'the file that shows %s is the same in its failure on purpose, so it cannot tell them apart: %s' % (name, words)
    if not looks:
        return 'no second agent has looked at these tests of the check on this desktop and package'
    if claims_too_much(row, looks):
        return UNLIMITED
    return None


def failures_before(kept):
    """The failures on the list of what was held back."""
    path = Path(kept) / 'held.json'
    return [row for row in json.loads(path.read_text(encoding='utf-8')) if failed(row)] if path.exists() else []


def sift(rows, kept=None, agreements=None, beside=()):
    """(may go out, [(row, why not)]) of the results ROWS, which would go out together. KEPT: a folder, or ELSEWHERE, where
    evidence_results.current weighs the failures against the passes. BESIDE: other results whose failures count here too."""
    kept, agreements = kept or kept_folder(), agreed() if agreements is None else agreements
    always, place = required(), lambda row: tuple(row.get(f) for f in SAME)
    failures = () if kept is ELSEWHERE else (*rows, *beside, *(row for row in failures_before(kept) if row.get('why') != PUBLISHED))
    later, out, held, together = {}, [], [], {}
    for row in failures:
        if failed(row) and unexplained(row, agreements):
            later[place(row)] = max(later.get(place(row), ''), row['at'])
    outweighed = lambda row: row['result'] == 'passed' and row['at'] <= later.get(place(row), '')
    for row in rows:
        if not outweighed(row):
            together.setdefault(place(row), []).append(row)
    for row in rows:
        if outweighed(row):
            why = 'its check failed on this build afterwards, and nobody has said that this was ours'
        else:
            why = lacks(row, together[place(row)], kept, agreements, always)
        out.append(row) if why is None else held.append((row, why))
    return out, held


def left_out(rows, kept=None, agreements=None):
    """The first pass whose check failed afterwards in its run folder, without that failure among ROWS or on the list; in words, or None."""
    agreements = agreed() if agreements is None else agreements
    known = [fact(row) for row in (*rows, *failures_before(kept or kept_folder())) if failed(row)]
    for row in rows:
        if row['result'] == 'passed' and row.get('recipe'):
            if 'failedAt' not in row:
                return '%s: this file does not say whether the check also failed in that run. Write it again with results.py' % row.get('recipe')
            for at in row['failedAt']:
                if at >= row['at'] and unexplained(dict(row, at=at), agreements) and fact(dict(row, at=at)) not in known:
                    return '%s failed in the same run at %s, and the batch does not have that failure' % (row.get('recipe'), at)


def public(row):
    return {k: v for k, v in row.items() if k not in PRIVATE_FIELDS}


def _write(listed, path):
    temporary = path.with_name(path.name + '.tmp')
    temporary.write_text(json.dumps(listed, indent=1, ensure_ascii=False) + '\n', encoding='utf-8')
    os.replace(temporary, path)


def published(rows, kept=None):
    """The failures among ROWS are in the public record now. They stay on the private list, but hold back nothing more."""
    path, out = Path(kept or kept_folder()) / 'held.json', [fact(row) for row in rows if failed(row)]
    if out and path.exists():
        _write([dict(row, why=PUBLISHED) if failed(row) and fact(row) in out else row for row in json.loads(path.read_text(encoding='utf-8'))], path)


def hold(held, kept=None, dry_run=False):
    """Write the private list: what is held back, from which run and with which kept files. An earlier failure stays on it until
    somebody has said that it was ours. A dry run writes a list of its own. Returns what to say."""
    folder, agreements = Path(kept or kept_folder()), agreed()
    folder.mkdir(parents=True, exist_ok=True)
    now = [fact(row) for row, _ in held if failed(row)]
    name = 'held-dry-run.json' if dry_run else 'held.json'
    _write([dict(why=why, **row) for row, why in held] + [
        row for row in failures_before(folder) if unexplained(row, agreements) and fact(row) not in now], folder / name)
    counts = [sum(r['result'] == result and bool(r.get('red')) == red for r, _ in held)
              for result, red in (('passed', False), ('failed', False), ('failed', True))]
    return '%d results are held back: %d passed, %d failed, %d failures made on purpose. See %s beside the kept files.' % (
        len(held), *counts, name) if held else ''


def read(files):
    return [row for path in files for row in automated.results_document(automated.public_bytes(Path(path)))['checks']]


def sign(args, refuse):
    """`agree` for a check without proves() blocks: ARGS.files are run folders. An entry that lets no pass out is refused."""
    from tools.lab.map_suite import proof, results     # results imports this module
    rows = lambda looks=signed: [row for folder in args.files for row in results.rows(folder, looks) if row['recipe'] == args.recipe]
    passes = [r for r in rows(lambda _: ()) if r['result'] == 'passed' and args.desktop in (None, r.get('desktop')) and args.package in (None, r.get('package'))
              and args.placement in (None, r['placement']) and args.scale == r.get('scale', 100)]
    if len({(r['run'], r['at']) for r in passes}) != 1:
        refuse('these folders have %d passes of this check, not one' % len({(r['run'], r['at']) for r in passes}))
    if not args.tried.startswith('nothing found:'):
        refuse('--tried begins with "nothing found:"; a check in which something was found gets no agreement')
    for folder in map(Path, args.files):
        # A private sibling with the same folder name cannot supply a picture.
        if folder.name != passes[0]['run'] or not any(results.rows(folder, None)):
            continue
        for done in results.read_summary(folder / 'results.json')['results']:
            if (done['recipe'], done['at']) == (args.recipe, passes[0]['at']) and (out := results.evidence(folder, done)):
                for _, _, picture in args.test:
                    if why := picture != '-' and proof.signed_file(out, proof.frames_of(out), picture)[1]:
                        refuse(why)
    if unknown := {name for name, *_ in args.test} - automated.claims().get(args.recipe, set()):
        refuse('the check does not say that it shows ' + ', '.join(sorted(unknown)))
    # What proves() blocks have noted stays in: one entry has to cover the whole pass.
    elsewhere = {}
    if args.refused_by:
        check, folder, same = args.refused_by
        if not args.new or not same.strip():
            refuse('--refused-by belongs to --new, and says which function both checks use')
        look = {'tests': {MARKER: [args.new[1]]}, 'files': {}}
        elsewhere = next((dict(recipe=check, run=r['run'], at=r['at'], commit=r['source']['commit'], words=args.new[1], same=same)
                          for r in results.rows(folder, lambda _: [look]) if r['recipe'] == check and r.get('red') and r['result'] == 'failed' and not undated(r)
                          and r['source']['commit'] == passes[0].get('source', {}).get('commit')
                          and (MARKER, args.new[1]) in {(p['name'], p['shown_by']) for p in r.get('proof', ())}), None)
        if not elsewhere:
            refuse('no failure on purpose of %s in that folder, from a clean copy of the commit of this pass, says: %s' % (check, args.new[1]))
    noted = [(p['name'], p['shown_by']) for r in passes for p in r.get('proof', ())]
    signed_now = [(name, words) for name, words, _ in args.test] + [(MARKER, words) for _, words in ([args.new] if args.new else [])]
    tests = {name: sorted({w for n, w in noted + signed_now if n == name}) for name, _ in noted + signed_now}
    entry = dict({f: passes[0][f] for f in (*SUBJECT, 'code') if f in passes[0]}, tests=tests,
                 files={words: 'receipt.json' if picture == '-' else picture for _, words, picture in args.test}, run=passes[0]['run'],
                 by=args.by, at=utc(), tried=args.tried, **({'shows': args.shows} if args.shows else {}), **({'new': args.new[0]} if args.new else {}),
                 **({'refusedBy': elsewhere} if elsewhere else {}),
                 **({'pictures': False} if args.no_pictures else {}))
    if private := automated.private_text(entry):
        refuse('this file is public, so leave out: ' + ', '.join(private))
    before = AGREED.read_text(encoding='utf-8')
    # One that stands on another check's failure counts for one commit, so that of another commit stays beside it.
    where = lambda a: a.get('refusedBy', {}).get('commit')
    write = lambda: AGREED.write_text(json.dumps([a for a in json.loads(before) if a.get('tests') != tests or where(a) != where(entry) or not _same(a, entry, (*SUBJECT, 'code'))]
                                                 + [entry], indent=1, ensure_ascii=False) + '\n', encoding='utf-8')
    write()
    try:
        made = rows()
        mine = [r for r in made if r['result'] == 'passed' and (r['run'], r['at']) == (entry['run'], passes[0]['at'])]
        beside = [r for r in made if _same(r, mine[0], SAME)]
        if why := next((w for r in mine if (w := unsigned(r, beside, kept_folder(), agreed(), required()))), None):
            raise ValueError(why)
        if lost := set(tests) - {MARKER} - {n for r in mine for n in names_of(r, required())}:
            raise ValueError('the result of this check does not name ' + ', '.join(sorted(lost)))
        shas = {p['shown_by']: p['sha256'] for r in mine for p in r['proof'] if 'sha256' in p}
        entry['sha256'] = {words: shas[words] for words in entry['files']}
        entry['missedBy'] = {words: next(([r['run'], r['at']] for r in beside if r.get('red') and _made_by(r) == _made_by(mine[0])
                                         and words in {p['shown_by'] for p in r.get('proof', ())}), [elsewhere.get('run'), elsewhere.get('at')]) for _, words in signed_now}
        if private := automated.private_text(entry):      # also in what was filled in just now
            raise ValueError('this file is public, so leave out: ' + ', '.join(private))
        write()
    except BaseException as error:
        AGREED.write_text(before, encoding='utf-8')
        if isinstance(error, ValueError):
            refuse(str(error))
        raise
    print('agreed: ' + ', '.join(sorted(tests)))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)
    commands.add_parser('check').add_argument('files', nargs='+')
    command = commands.add_parser('agree')
    command.add_argument('files', nargs='+')
    for name in ('--recipe', '--by', '--tried'):
        command.add_argument(name, required=True)
    command.add_argument('--desktop', help='leave it out for a check that has none')
    command.add_argument('--package')
    command.add_argument('--placement', choices=automated.PLACEMENTS)
    command.add_argument('--scale', type=int, default=100)
    command.add_argument('--no-pictures', action='store_true', help='this check looks at no captured or recorded picture')
    command.add_argument('--test', nargs=3, action='append', default=[], metavar=('ACTION', 'WORDS', 'PICTURE'), help='sign this action by hand')
    command.add_argument('--shows', help='what the check shows, where that is less than its title says')
    command.add_argument('--new', nargs=2, metavar=('WHY', 'WORDS'), help='why the picture is new, and the test that refused an older one')
    command.add_argument('--refused-by', nargs=3, metavar=('CHECK', 'RUNFOLDER', 'SAME'), help="another check's failure on purpose that refused the older picture, and the function both use")
    args = parser.parse_args(argv)
    if args.command == 'agree' and (args.test or args.new or args.refused_by):
        return sign(args, parser.error)
    if args.command == 'agree' and args.shows:
        parser.error('--shows is kept only with the actions signed by hand: name each with --test')
    rows = read(args.files)
    if args.command == 'check':
        from tools.lab.surface_map import evidence_results      # which imports this module
        out, held = sift([evidence_results.about_its_issue(row, agreed()) for row in rows])
        for row, why in held:
            print('%-11s %s, %s: %s' % ('on purpose' if row.get('red') else row['result'], row.get('recipe'), row.get('desktop'), why))
        print('%d of %d results may go out' % (len(out), len(rows)))
        return 0
    if not args.tried.startswith('nothing found:'):
        parser.error('--tried begins with "nothing found:"; a check in which something was found gets no agreement')
    always = required()
    mine = [r for r in rows if r['result'] == 'passed' and (r.get('recipe'), r.get('desktop')) == (args.recipe, args.desktop)
            and r.get('proof') and args.package in (None, r.get('package')) and args.placement in (None, r['placement'])
            and args.scale == r.get('scale', 100)]
    found = {json.dumps([{f: r[f] for f in SUBJECT if f in r}, tests_of(r, [n for one in mine for n in names_of(one, always)])], sort_keys=True) for r in mine}
    if len(found) != 1:
        parser.error('these files have %d kinds of such a pass, not one' % len(found))
    subject, tests = json.loads(found.pop())
    if bare := sorted(name for name, words in tests.items() if not words):
        parser.error('no test of its own for ' + ', '.join(bare))
    if marker := {n: w for r in mine for n, w in tests_of(r, [MARKER]).items() if w}:       # what refused an older picture was looked at too
        tests.update(marker)
    entry = dict(subject, tests=tests, by=args.by, at=utc(), tried=args.tried, **({'pictures': False} if args.no_pictures else {}))
    if private := automated.private_text(entry):
        parser.error('this file is public, so leave out: ' + ', '.join(private))
    # A look at other tests stays: passes that were published with it still stand on it.
    document = [a for a in agreed() if a.get('tests') != tests or not _same(a, entry, SUBJECT)] + [entry]
    AGREED.write_text(json.dumps(document, indent=1, ensure_ascii=False) + '\n', encoding='utf-8')
    print('agreed: ' + ', '.join(tests))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
