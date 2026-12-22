#!/usr/bin/env python3
"""The comparisons behind the album and sensitive text checks must notice what is wrong. No desktop, no put.gd."""
import ast
import base64
import hashlib
import importlib
import importlib.util
import inspect
import json
from pathlib import Path
import struct
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tests.desktop.offline import setUpModule, tearDownModule  # noqa: E402,F401
from tools.lab.map_suite import proof
from tools.lab.surface_driver.api import REGISTRY, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.fixtures import album_truth
from tools.lab.surface_driver.recipes import albums, text
from tools.lab.surface_driver.redact import detected, Redactor


def album(title, items):
    """An album file in the published plain format."""
    counted = lambda value: (lambda raw: struct.pack('>I', len(raw)) + raw)(json.dumps(value).encode())
    bundle = counted(dict(title=title, items=[dict(name=i['name'], type='image/png', caption=i['caption'], size=len(i['data'])) for i in items]))
    bundle += b''.join(i['data'] for i in items)
    whole = counted(dict(type='application/vnd.putgd.page', size=len(bundle))) + bundle
    return (b'<html><script id="putgd-sealed" type="application/octet-stream" data-form="plain">' + base64.b64encode(whole)
            + b'</script></html>')


def item(name, data, caption=''):
    return dict(name=name, data=data, caption=caption, sha256=hashlib.sha256(data).hexdigest())


class Recipes(unittest.TestCase):
    RECIPES = [r for r in REGISTRY if r.name.startswith(('albums.', 'text.'))]

    def test_every_check_can_be_broken(self):
        self.assertTrue(self.RECIPES)
        self.assertEqual([r.name for r in self.RECIPES if not r.red], [])

    def test_every_function_borrowed_from_another_module_is_still_there(self):
        """albums.too_large called one that scroll.py had renamed; that only showed after a minute on a desktop."""
        packages = {'tools.lab.surface_driver' + name for name in ('', '.recipes', '.fixtures')}
        gone, looked = [], 0
        for path in sorted((ROOT / 'tools/lab/surface_driver/recipes').glob('*.py')):
            tree = ast.parse(path.read_text())
            borrowed = {a.asname or a.name: n.module + '.' + a.name for n in ast.walk(tree) if isinstance(n, ast.ImportFrom) and n.module in packages for a in n.names}
            modules = {name: importlib.import_module(where) for name, where in borrowed.items() if importlib.util.find_spec(where)}
            for part in tree.body:
                nodes = list(ast.walk(part))
                own = {n.id for n in nodes if isinstance(n, ast.Name) and isinstance(n.ctx, ast.Store)} | {n.arg for n in nodes if isinstance(n, ast.arg)}
                for node in nodes:
                    if isinstance(node, ast.Attribute) and isinstance(node.value, ast.Name) and node.value.id in modules and node.value.id not in own:
                        looked += 1
                        if not hasattr(modules[node.value.id], node.attr):
                            gone.append('%s:%d %s.%s' % (path.name, node.lineno, node.value.id, node.attr))
        self.assertGreater(looked, 500)
        self.assertEqual(gone, [])

    def test_every_promised_name_has_a_proof_of_its_own(self):
        """A name without one would only show after the check ran for minutes on a desktop."""
        for recipe in self.RECIPES:
            source = inspect.getsource(recipe.function).split('\ndef ', 1)[1]
            for name in (*recipe.interactions, *recipe.checks):
                self.assertIn("'" + name + "'", source, recipe.name)


class Answers(unittest.TestCase):
    """What the agent tools and the drop check compare, with an earlier album in place of the new one."""
    ITEMS = [item('pic1.png', b'one', 'first'), item('pic2.png', b'two!')]
    EARLIER = [item('pic1.png', b'older', 'first'), item('pic2.png', b'two!')]

    def seen(self, items, title='New', **changed):
        return {'title': title, 'encrypted': False, 'items': [dict(name=i['name'], sha256=i['sha256'], caption=i['caption'], size=len(i['data']), historyId=i['name']) for i in items],
                'contentBytes': album_truth.read(album(title, items))['bytes'], 'pageBytes': len(album(title, items)), **changed}

    def test_inspect_page_must_say_what_the_server_has(self):
        html = album('New', self.ITEMS)
        unlike = lambda seen: albums.unlike(seen, album_truth.read(html), len(html), ['pic1.png', 'pic2.png'])
        self.assertEqual(unlike(self.seen(self.ITEMS)), [])
        self.assertEqual(unlike(self.seen(self.EARLIER, 'Earlier')), ['title', 'items', 'sizes'])
        for changed, part in (({'encrypted': True}, 'encryption'), ({'pageBytes': 1}, 'sizes'), ({'contentBytes': 1}, 'sizes')):
            self.assertEqual(unlike(self.seen(self.ITEMS, **changed)), [part])
        self.assertIn('captions', unlike(self.seen([dict(i, caption='') for i in self.ITEMS])))
        self.assertIn('History IDs', unlike(self.seen(self.ITEMS[::-1])))

    def test_an_earlier_album_does_not_hold_the_dropped_files(self):
        wanted = [i['sha256'] for i in self.ITEMS]
        missing = lambda items: albums.missing(album_truth.read(album('New', items)), wanted)
        self.assertEqual([missing(self.ITEMS), missing(self.ITEMS[::-1])], [[], []])
        self.assertEqual(missing(self.ITEMS[:1]), ['1 of the files are not in it'])
        self.assertEqual(missing(self.EARLIER), ['1 of the files are not in it', '1 others are in it'])
        self.assertEqual(missing(self.ITEMS * 2), ['2 others are in it'])

    def test_the_names_of_the_pictures_are_no_secrets_although_links_hold_them(self):
        redactor = Redactor()
        made = albums.files(None, SimpleNamespace(root='/r', write=lambda *_: None), 12)
        for item in made:
            redactor.remember({'directUrl': 'http://127.0.0.1:9000/bucket/2026/' + item['name']})
        kept = albums.described({'title': 'New', 'encrypted': True, 'items': made}).decode()
        self.assertEqual(detected(kept, redactor.audit_literals), [])
        self.assertIn('registered-secret', detected('1. picture1.png', {'picture1.png'}))

    def test_an_encrypted_album_is_opened_with_the_link_putgd_copies(self):
        row = {'id': 'x', 'link': 'http://127.0.0.1:9000/bucket/a.html#v1.AAAA'}
        for copied, right in ((row['link'].encode(), True), (b'http://127.0.0.1:9000/bucket/a.html', False)):
            board, asked = [b'before'], []
            ctx = SimpleNamespace(wait=lambda ready, _: ready(), call=lambda *a: (asked.append(a), board.append(copied), row)[2], expect=self.assertTrue)
            with mock.patch.object(albums.text, 'sentinel', lambda _: b'before'), mock.patch.object(albums.text, 'clipboard', lambda _: board[-1]):
                if right:
                    self.assertEqual(albums.copied_link(ctx, None, row), copied.decode())
                else:
                    self.assertRaises(AssertionError, albums.copied_link, ctx, None, row)
            self.assertEqual(asked, [('history.copyLink', {'id': 'x'}), ('history.detail', {'id': 'x'})])

    def test_files_are_dropped_where_the_file_manager_does_not_lie(self):
        box = lambda x, y, width, height: dict(x=x, y=y, width=width, height=height)
        album_at = box(600, 0, 600, 800)
        self.assertEqual(albums.beside(album_at, box(0, 0, 600, 800)), (900, 400))
        self.assertEqual(albums.beside(album_at, box(0, 0, 1000, 800)), (1160, 400))
        self.assertIsNone(albums.beside(album_at, box(0, 0, 1280, 800)))


def blocked(reason, issue=None):
    raise RecipeBlocked(reason, issue)


class Proofs(unittest.TestCase):
    PROMISED = 'page.title', 'page.caption', 'page.reorder'

    def run_with(self, wrong, red):
        """(the names shown, the names missed, the error) of a check with one block for each name, of which WRONG are missed."""
        def expect(condition, what, issue=None):
            if not condition:
                error = RecipeFailed(what)
                error.expected, error.issue = True, issue
                raise error
        with tempfile.TemporaryDirectory() as folder:
            ctx = SimpleNamespace(out=Path(folder) / 'run', red=red, broken=red, frames=[], expect=expect, blocked=blocked, recipe=SimpleNamespace(interactions=self.PROMISED, checks=()))
            proofs, failure = text.Proofs(ctx), None
            for name in self.PROMISED:
                proofs.nothing(['it is not there'] if name in wrong else [], name, 'the album has its ' + name, None, issue=7)
            try:
                proofs.end()
            except RecipeFailed as error:
                failure = error
            found = proof.read(ctx.out)
        return [p['name'] for p in found['shown']], [p['name'] for p in found['missed']], failure

    def test_a_break_that_a_test_does_not_notice_ends_the_failure_run(self):
        with self.assertRaisesRegex(RecipeBlocked, 'says yes to something broken: the album has its page.reorder'):
            self.run_with(self.PROMISED[:2], red=True)

    def test_a_miss_before_anything_is_broken_does_not_count(self):
        with tempfile.TemporaryDirectory() as folder:
            ctx = SimpleNamespace(out=Path(folder) / 'run', red=True, broken=False, frames=[], blocked=blocked)
            with self.assertRaisesRegex(RecipeBlocked, 'nothing was broken yet'):
                text.Proofs(ctx).nothing(['it is not there'], 'page.title', 'the album has its title', None)
            self.assertEqual(proof.read(ctx.out)['missed'], [])

    def test_a_failure_run_that_stops_on_its_way_is_no_failure(self):
        red, other, told = SimpleNamespace(red=True), RecipeFailed('the album window'), RecipeFailed('the title')
        told.noted = True
        with self.assertRaisesRegex(RecipeBlocked, 'stopped before everything'):
            text.stopped_early(red, other)
        text.stopped_early(red, told)
        text.stopped_early(SimpleNamespace(red=False), other)

    def test_a_step_that_fails_unbroken_is_no_miss(self):
        """put.gd ignores the step by itself: a normal run says so, a failure run stops."""
        for undo in (False, True):
            wrong, ctx = [], SimpleNamespace(red=undo, text=SimpleNamespace(undo=undo), blocked=blocked)
            def wait(predicate, what, timeout=0):
                raise RecipeFailed(what)
            ctx.wait = wait
            step = lambda: albums.step(ctx, wrong, 'the title', lambda: None, lambda d: False, read=lambda ctx: {'rows': []})
            if undo:
                with self.assertRaisesRegex(RecipeBlocked, 'nothing was broken at this moment'):
                    step()
            else:
                step()
            self.assertEqual(wrong, [] if undo else ['the title'])

    def test_every_block_gets_its_turn_and_the_failure_names_each_miss(self):
        shown, missed, failure = self.run_with(self.PROMISED, red=True)
        self.assertEqual((shown, missed), ([], list(self.PROMISED)))
        self.assertIn('page.title', str(failure))
        self.assertIn('page.caption', str(failure))
        self.assertEqual((failure.expected, failure.issue), (True, 7))

    def test_an_older_picture_must_be_refused_and_is_no_miss(self):
        """As a miss it would stand in for one that the test didn't see after something was broken."""
        for red in (True, False):
            notes = []
            proofs = text.Proofs(SimpleNamespace(red=red, note=notes.append, blocked=blocked))
            proofs.refuses('older', lambda picture: ['it is older'] if picture == 'older' else [], 'page.title')
            self.assertEqual((proofs.missed, len(notes)), ([], int(red)))
        proofs = text.Proofs(SimpleNamespace(red=True, note=notes.append, blocked=blocked))
        with self.assertRaises(RecipeBlocked):
            proofs.refuses('older', lambda picture: [], 'page.title')

    def test_a_check_without_a_miss_ends_quietly(self):
        self.assertEqual(self.run_with((), red=False), (list(self.PROMISED), [], None))


class Albums(unittest.TestCase):
    ITEMS = [item('one.png', b'first', 'a caption'), item('two.png', b'second')]

    def test_what_was_shared_is_read_back(self):
        page = album_truth.read(album('Trip', self.ITEMS))
        self.assertEqual(album_truth.differences(page, 'Trip', self.ITEMS), [])
        self.assertFalse(page['encrypted'])

    def test_a_title_a_caption_the_order_and_one_byte_are_noticed(self):
        page = album_truth.read(album('Trip', self.ITEMS))
        self.assertTrue(album_truth.differences(page, 'Trap', self.ITEMS))
        self.assertTrue(album_truth.differences(page, 'Trip', self.ITEMS[::-1]))
        self.assertTrue(album_truth.differences(page, 'Trip', self.ITEMS[:1]))
        self.assertTrue(album_truth.differences(page, 'Trip', [self.ITEMS[0] | {'caption': 'other'}, self.ITEMS[1]]))
        changed = album_truth.read(album_truth.flip(album('Trip', self.ITEMS)))
        self.assertEqual(album_truth.differences(changed, 'Trip', self.ITEMS), ['item 2: its content'])

    def test_a_page_that_is_no_album_is_refused(self):
        for html in (b'<html></html>', album('Trip', self.ITEMS).replace(b'data-form="plain"', b'data-form="inline"')):
            with self.assertRaises(album_truth.NotAnAlbum):
                album_truth.read(html)


class Rows(unittest.TestCase):
    """The sign on an album's small picture and the lock before its name, on a light and on a dark list."""
    COLOUR = (180, 120, 95)

    def listed(self, ground, ink):
        screen = Image.new('RGB', (900, 240), ground)
        draw = ImageDraw.Draw(screen)

        def row(y, sign=False, lock=False, digit=0):
            draw.rectangle((18, y + 8, 113, y + 67), fill=self.COLOUR)
            draw.rectangle((24, y + 24, 35, y + 52), fill=(20, 20, 30))
            if sign:
                draw.rectangle((90, y + 44, 109, y + 63), fill=(20, 20, 20))
            x = 126
            if lock:
                draw.rectangle((x, y + 15, x + 12, y + 26), outline=ink, width=2)
                x += 20
            for letter, width in enumerate((8, 2, 7, 5, 6)):       # the same word in every row, and a line below it
                draw.rectangle((x + 10 * letter, y + 14, x + 10 * letter + width, y + 25), outline=ink)
            draw.rectangle((x + 60, y + 14, x + 62 + digit, y + 25), fill=ink)
            draw.rectangle((126, y + 38, 200, y + 44), fill=(140, 140, 140))
            return {'rect': [10, y, 860, 76]}
        return screen, row(0, sign=True), row(80, sign=True, lock=True, digit=3), row(160)

    def test_the_sign_and_the_lock_are_noticed_and_their_absence_too(self):
        for ground, ink in (((28, 28, 27), (230, 230, 225)), ((250, 250, 248), (20, 20, 20))):
            screen, plain, encrypted, ordinary = self.listed(ground, ink)
            self.assertEqual([albums.has_sign(screen, r, self.COLOUR) for r in (plain, encrypted, ordinary)], [True, True, False])
            self.assertEqual([albums.has_lock(screen, r, plain, self.COLOUR) for r in (encrypted, plain, ordinary)], [True, False, False])

    def test_a_row_without_the_picture_shows_neither(self):
        screen, plain, encrypted, _ = self.listed((28, 28, 27), (230, 230, 225))
        self.assertFalse(albums.has_sign(screen, encrypted, (0, 0, 255)))
        self.assertFalse(albums.has_lock(screen, encrypted, plain, (0, 0, 255)))


class Kept(unittest.TestCase):
    """What a check types or uploads counts as a secret once it is long enough. A file that is kept with the run must not have it."""
    def test_the_captions_typed_for_the_kept_album_are_too_short_for_that(self):
        caption, = [node.value.value for node in ast.walk(ast.parse(inspect.getsource(albums.arranged)))
                    if isinstance(node, ast.Assign) and isinstance(node.value, ast.Constant) and '\n' in str(node.value.value)]
        for line in caption.split('\n'):       # typed one after the other
            redactor = Redactor()
            redactor.remember(line, opaque=True)
            self.assertFalse(redactor.audit_literals, line)

    def test_no_letter_of_the_line_above_reaches_into_the_covered_line(self):
        for _ in range(200):
            self.assertNotIn('Q', albums.private_lines()[0])


class Panel(unittest.TestCase):
    """Three lines on screen; the middle one is private."""

    def setUp(self):
        self.shown = Image.new('RGB', (300, 3 * 40 + 2 * text.EDGE), 'white')
        draw = ImageDraw.Draw(self.shown)
        for number in range(3):
            draw.rectangle((30, text.EDGE + 40 * number + 12, 200, text.EDGE + 40 * number + 26), fill='black')
            draw.rectangle((40, text.EDGE + 40 * number + 14, 60, text.EDGE + 40 * number + 20), fill='white')
        self.saved = self.shown.copy()
        ImageDraw.Draw(self.saved).rectangle((28, text.EDGE + 40, 204, text.EDGE + 79), fill='black')

    def test_a_covered_line_passes(self):
        self.assertEqual(albums.judged(self.shown, self.saved), [])

    def test_one_pixel_left_and_a_changed_line_are_noticed(self):
        self.saved.putpixel((50, text.EDGE + 56), (255, 255, 255))
        self.assertEqual(albums.judged(self.shown, self.saved), ['the address is not fully covered'])
        self.saved.putpixel((50, text.EDGE + 100), (0, 0, 0))
        self.assertEqual(len(albums.judged(self.shown, self.saved)), 2)
        self.assertIn('the address is not fully covered', albums.judged(self.shown, self.shown))


class TallPage(unittest.TestCase):
    """The page as put.gd follows it: LOSES are the places where it loses it, until the page is 600 px further up again."""

    def run_to_the_end(self, loses, finds=True):
        test = self

        class Page:
            y, lost, moves = 0, None, []

            def hand(self, step, limit=90, lost_is_fine=False):
                goal = 5000 if step[1] == 'end' else step[1]
                ahead = [p for p in loses if self.y < p <= goal]
                if goal > self.y and ahead and not lost_is_fine:
                    self.y = self.lost = ahead[0]
                    loses.remove(ahead[0])
                else:
                    self.y = goal
                    if self.lost and finds and goal <= self.lost - 600:
                        self.lost = None
                self.moves.append(self.y)
                return {'y': self.y, 'max': 5000}

            def look(self):
                return {'state': 'capturing', 'activity': 'lost' if self.lost else 'following'}
        notes, page = [], Page()
        page.moves = []

        def expect(right, what):
            if not right:
                raise RecipeFailed('Expected: ' + what)
        albums.to_the_end(SimpleNamespace(expect=expect, note=notes.append), page, patience=0)
        test.assertEqual(page.y, 5000)
        return page.moves, notes

    def test_a_page_that_is_followed_is_scrolled_once(self):
        self.assertEqual(self.run_to_the_end([]), ([5000], []))

    def test_a_lost_page_is_scrolled_back_and_the_note_says_how_often(self):
        moves, notes = self.run_to_the_end([2000, 5000])
        self.assertEqual(moves, [2000, 1400, 5000, 4400, 5000])
        self.assertIn('2 times', notes[0])

    def test_a_page_that_is_never_found_again_is_a_failure(self):
        with self.assertRaisesRegex(RecipeFailed, 'finds the page again'):
            self.run_to_the_end([2000], finds=False)


class Style(unittest.TestCase):
    PAPER = (0xef, 0xee, 0xe9, 255)

    def test_the_padding_the_backdrop_the_corners_the_shadow_and_the_capture_are_checked(self):
        shown = Image.new('RGB', (400, 400), (10, 120, 60))
        framed = Image.new('RGBA', (456, 456), self.PAPER)
        framed.paste(shown, (28, 28))
        wrong = lambda corners=(self.PAPER,) * 2, **more: albums.framed(shown, framed, albums.MEDIUM, corners, **more)
        square = dict(rounded=False, shadow=False)
        self.assertEqual(wrong(**square), [])
        self.assertEqual(len(wrong()), 2)
        self.assertTrue(albums.framed(shown, framed.resize((450, 450)), albums.MEDIUM, (self.PAPER,) * 2, **square))
        self.assertTrue(wrong((self.PAPER, (0, 0, 0, 255)), **square))
        self.assertTrue(wrong(albums.CLEAR, **square))
        framed.putpixel((28, 28), self.PAPER)
        framed.putpixel((228, 429), (200, 200, 195, 255))
        self.assertEqual(wrong(), [])
        framed.putpixel((200, 200), (0, 0, 0, 255))
        self.assertTrue(wrong())


if __name__ == '__main__':
    unittest.main()
