"""Fault-injection checks for Tier 1's independent result oracles."""
from contextlib import contextmanager, nullcontext
import io
import re
from pathlib import Path
import sys
import tomllib
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, call, patch
from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from tools.lab.lab import FIXTURE_RGB
from tools.lab.surface_driver.recipes.outcomes import edited_pixels, pattern_visible, pixels_equal
from tools.lab.surface_driver.recipes import outcomes
from tools.lab.surface_driver.api import RecipeBlocked, RecipeFailed


def original():
    image = Image.new('RGB', (640, 320))
    for i, color in enumerate(FIXTURE_RGB):
        x, y = i % 2 * 320, i // 2 * 160
        image.paste(color, (x, y, x + 320, y + 160))
    return image


def annotated():
    image = original()
    draw = ImageDraw.Draw(image)
    draw.line((30, 30, 250, 90), fill='white', width=4)
    draw.rectangle((350, 30, 590, 110), outline='white', width=4)
    draw.text((40, 220), 'Tier 1', fill='white')
    draw.rectangle((360, 190, 550, 280), fill='black')
    return image


class Outcomes(unittest.TestCase):
    def test_file_manager_notice_is_the_catalog_sentences(self):
        # The resident says the English catalog's sentences, joined by a space; the recipe waits for exactly that.
        catalog = tomllib.loads((Path(__file__).resolve().parents[2]/'src/strings/en/tray.toml').read_text())['tray']['copy']
        said = catalog['links']['text'].replace('%{count}', str(outcomes.FILE_MANAGER_FILES)) + ' ' + catalog['holds_last']['text']
        self.assertEqual(outcomes.FILE_MANAGER_NOTICE, said)

    def test_window_and_desktop_capture_work_without_clipboard_tools(self):
        expected = original()
        stream = io.BytesIO()
        expected.save(stream, format='PNG')
        for kind in ('window', 'desktop'):
            with self.subTest(kind=kind):
                ctx = Mock()
                ctx.expect = ClipboardContext().expect
                ctx.call.side_effect = [dict(operations=[]),
                    dict(document=dict(actions={kind:dict(shortcut='synthetic-hotkey')}))]
                ctx.wait.side_effect = [True, [dict(id='operation')]]
                detail = dict(id='row')
                with patch.object(outcomes, '_clipboard_reader', side_effect=RecipeBlocked('missing reader')) as reader, \
                        patch.object(outcomes, '_pattern', return_value=(SimpleNamespace(rect=(0, 0, 640, 320)), expected)), \
                        patch.object(outcomes.selectors, '_portal_scope', return_value=nullcontext()), \
                        patch.object(outcomes, '_complete', return_value=(detail, stream.getvalue())):
                    self.assertIs(outcomes._capture(ctx, object(), object(), kind), detail)
                reader.assert_not_called()

    def test_region_capture_checks_clipboard_tools_before_input(self):
        ctx = Mock()
        with patch.object(outcomes, '_clipboard_reader', side_effect=RecipeBlocked('missing reader')), \
                patch.object(outcomes, '_pattern') as pattern:
            with self.assertRaisesRegex(RecipeBlocked, 'missing reader'):
                outcomes._capture(ctx, object(), object(), 'region')
        pattern.assert_not_called()
        ctx.drag.assert_not_called()

    def test_pattern_oracle_rejects_foreign_ui_and_absent_video(self):
        cover = Image.new('RGB', (1280, 800), (255, 0, 255))
        rect = (320, 240, 640, 320)
        self.assertFalse(pattern_visible(cover, rect))
        video = annotated()
        cover.paste(video, rect[:2])
        self.assertTrue(pattern_visible(cover, rect))
        cover.putpixel((1100, 600), (0, 0, 0))
        self.assertFalse(pattern_visible(cover, rect))

    def test_capture_rejects_shift_dimensions_black_and_overlay(self):
        expected = original()
        self.assertTrue(pixels_equal(expected.copy(), expected))
        shifted = expected.copy()
        shifted.paste(expected.crop((1, 0, 640, 320)), (0, 0))
        overlay = expected.copy()
        overlay.putpixel((100, 100), (0, 0, 0))
        transparent = expected.convert('RGBA')
        transparent.putalpha(0)
        for defect in (shifted, overlay, transparent, Image.new('RGB', expected.size), expected.resize((320, 160))):
            self.assertFalse(pixels_equal(defect, expected))

    def test_editor_rejects_missing_marks_non_solid_redaction_and_wrong_location(self):
        self.assertTrue(edited_pixels(annotated(), original()))
        self.assertFalse(edited_pixels(original(), original()))
        transparent = annotated().convert('RGBA')
        transparent.putalpha(0)
        self.assertFalse(edited_pixels(transparent, original()))
        for box in ((20, 20, 265, 105), (340, 20, 605, 125), (30, 195, 290, 265)):
            missing = annotated()
            missing.paste(original().crop(box), box)
            self.assertFalse(edited_pixels(missing, original()))
        for location in ((400, 230), (610, 300)):
            defect = annotated()
            defect.putpixel(location, (1, 2, 3))
            self.assertFalse(edited_pixels(defect, original()))

    def test_editor_rejects_shifted_annotations_inside_their_broad_regions(self):
        for box, shift in (((20, 20, 265, 105), 10), ((340, 20, 605, 125), 10),
                           ((30, 195, 290, 265), 10), ((350, 180, 560, 290), 5)):
            image = annotated()
            mark = image.crop(box)
            image.paste(original().crop(box), box)
            image.paste(mark, (box[0] + shift, box[1]))
            self.assertFalse(edited_pixels(image, original()))


class FileManagerUpload(unittest.TestCase):
    TSV = ('level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n'
           '5\t1\t1\t1\t{line}\t1\t40\t200\t100\t20\t96\tUpload\n'
           '5\t1\t1\t1\t2\t2\t150\t200\t60\t20\t96\twith\n'
           '5\t1\t1\t1\t2\t3\t220\t200\t90\t20\t96\t{last}\n'
           '5\t1\t1\t1\t3\t1\t40\t260\t100\t20\t96\tProperties\n')

    def context(self, session='x11'):
        ctx = ClipboardContext(session)
        ctx.geometry = Mock(return_value=dict(x=0, y=0, width=1280, height=800, head=0, pid=7))
        ctx.focus = Mock()
        ctx.click_at = Mock()
        ctx.frame = Mock()
        return ctx

    def test_right_click_lands_on_the_name_not_the_empty_end_of_its_row(self):
        ctx = self.context()
        # Nemo's row: [448,193,256,20]. Its centre is empty space, which opens the background menu.
        ctx.accessible = Mock(return_value=[dict(rect=[448, 193, 256, 20], role='table cell')])
        outcomes._right_click_file(ctx, 'role', 'fm.txt', {'process': 'nemo'})
        ctx.click_at.assert_called_once_with(488, 203, button='right', head=0)
        self.assertEqual(ctx.accessible.call_args.args[0]['name'], 'fm.txt*')

    def test_the_smallest_node_naming_the_file_gets_the_click(self):
        ctx = self.context()
        ctx.accessible = Mock(return_value=[dict(rect=[0, 0, 500, 100], role='list item'), dict(rect=[10, 10, 100, 20], role='label')])
        outcomes._right_click_file(ctx, 'role', 'fm.txt', {'process': 'dolphin'})
        ctx.click_at.assert_called_once_with(50, 20, button='right', head=0)

    def test_a_file_the_view_does_not_place_fails(self):
        ctx = self.context()
        # Nemo's icon view: the file has a name but no bounds.
        ctx.accessible = Mock(return_value=[dict(rect=None, role='icon')])
        with self.assertRaisesRegex(RecipeFailed, 'the file is visible'):
            outcomes._right_click_file(ctx, 'role', 'fm.txt', {'process': 'nemo'})
        ctx.click_at.assert_not_called()

    def test_named_menu_needs_exactly_one_entry_and_clicks_it_as_a_popup(self):
        ctx = self.context()
        popups = []
        ctx.click_at = Mock(side_effect=lambda *a, **k: popups.append(ctx._popup))
        entry = dict(rect=[489, 270, 185, 26], popup=dict(role='menu'))
        ctx.accessible = Mock(return_value=[])
        with self.assertRaisesRegex(RecipeFailed, 'is in the right-click menu'):
            outcomes._click_menu_entry(ctx, Mock(), 'role', {})
        ctx.accessible = Mock(return_value=[entry, entry])
        with self.assertRaisesRegex(RecipeFailed, 'one Upload with put.gd entry'):
            outcomes._click_menu_entry(ctx, Mock(), 'role', {})
        ctx.click_at.assert_not_called()
        ctx.accessible = Mock(return_value=[entry])
        outcomes._click_menu_entry(ctx, Mock(), 'role', {})
        ctx.click_at.assert_called_once_with(541, 283, head=0)
        self.assertEqual(popups, [entry['popup']])
        self.assertIsNone(ctx._popup)

    def test_drawn_menu_is_read_only_for_the_whole_entry_on_one_line(self):
        self.assertEqual(outcomes._menu_line(self.TSV.format(line=2, last='put.gd')), (90, 210))
        self.assertEqual(outcomes._menu_line(self.TSV.format(line=2, last='put.gd,')), (90, 210))
        self.assertIsNone(outcomes._menu_line(self.TSV.format(line=2, last='nothing')))
        self.assertIsNone(outcomes._menu_line(self.TSV.format(line=1, last='put.gd')))
        self.assertIsNone(outcomes._menu_line('level\ttext\n'))

    def test_drawn_menu_clicks_the_read_line_in_head_pixels(self):
        ctx = self.context('wayland')
        ctx.profile['compositor'] = dict(kind='gnome-lab-witness')
        ctx._probe = Mock(return_value=dict(windows=[dict(pid=7, type=0, frame=[0, 0, 900, 500]),
                                                     dict(pid=7, type=9, frame=[474, 240, 243, 450])]))
        ctx.target = SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1280, 800)))
        ctx.shell = Mock(return_value=dict(returncode=0, stdout=self.TSV.format(line=2, last='put.gd')))
        scope = SimpleNamespace(root='/synthetic', write=Mock())
        outcomes._click_menu_entry(ctx, scope, 'role', {'menu': 'drawn'})
        # The crop is read at twice its size.
        ctx.click_at.assert_called_once_with(474 + 45, 240 + 105, head=0)
        ctx.shell = Mock(return_value=dict(returncode=0, stdout='level\ttext\n'))
        with self.assertRaisesRegex(RecipeFailed, 'is in the right-click menu'):
            outcomes._click_menu_entry(ctx, scope, 'role', {'menu': 'drawn'})

    def test_a_drawn_popover_reaches_the_guard_in_desktop_coordinates(self):
        # Hyprland and labwc list no popups: the popover is read in head pixels around the
        # right-click, here on a second head at scale 2. The guard's point is in desktop
        # coordinates, so the popup rectangle it gets must be too.
        ctx = self.context('wayland')
        ctx.profile['compositor'] = dict(kind='hyprctl')
        ctx.geometry = Mock(return_value=dict(x=1380, y=100, width=800, height=600, head=1, pid=7,
                                              screen_x=1280, screen_y=0, scale=2))
        popups = []
        ctx.click_at = Mock(side_effect=lambda *a, **k: popups.append(ctx._popup))
        crops = []
        ctx.target = SimpleNamespace(capture_image=lambda head: SimpleNamespace(
            convert=lambda mode: SimpleNamespace(crop=lambda box: crops.append(box) or Image.new('RGB', (box[2] - box[0], box[3] - box[1])))))
        ctx.shell = Mock(return_value=dict(returncode=0, stdout=self.TSV.format(line=2, last='put.gd')))
        scope = SimpleNamespace(root='/synthetic', write=Mock())
        outcomes._click_menu_entry(ctx, scope, 'role', {'menu': 'drawn'}, clicked=(None, (400, 400)))
        self.assertEqual(crops, [(200, 200, 760, 800)])
        ctx.click_at.assert_called_once_with(245, 305, head=1)
        self.assertEqual(popups, [dict(pid=7, rect=[1380, 100, 280, 300])])
        x, y = 245 / 2 + 1280, 305 / 2
        rect = popups[0]['rect']
        self.assertTrue(rect[0] <= x < rect[0] + rect[2] and rect[1] <= y < rect[1] + rect[3])

    def upload_case(self, *, notices=1):
        ctx = self.context()
        ctx.profile.update(file_manager={'process': 'nemo'}, guest='cinnamon-x11')
        ctx.call = Mock(return_value=dict(operations=[]))
        ctx.notifications = Mock(return_value=[dict(summary='Upload complete')] * notices)
        details = [dict(id='row-' + str(i), name='fm-' + str(i) + '.txt') for i in range(3)]
        scope = Mock()
        @contextmanager
        def lane(ctx):
            yield scope, object()
        with patch.object(outcomes, '_lane', lane), patch.object(outcomes, '_clipboard_reader'), \
             patch.object(outcomes, '_file_manager_window', return_value=('role', 'fm-1.txt', {}, 'window')), \
             patch.object(outcomes, '_right_click_file') as right_click, patch.object(outcomes, '_click_menu_entry'), \
             patch.object(outcomes.history, '_new_operation', return_value=dict(id='operation')), \
             patch.object(outcomes.tray, '_notice', return_value=dict(summary='Upload complete')), \
             patch.object(outcomes.tray, '_drawn_notice'), \
             patch.object(outcomes, '_complete_files', return_value=details), \
             patch.object(outcomes, '_auto_copy_batch'), patch.object(outcomes, '_history_rows') as history, \
             patch.object(outcomes, '_frame'):
            order = Mock()
            order.attach_mock(scope.stop, 'stop')
            order.attach_mock(history, 'history')
            outcomes.file_manager_upload(ctx)
        # Every file is selected before the right-click that opens the menu.
        self.assertEqual(right_click.call_args_list[0].kwargs, dict(select_all=True, scope=scope))
        # Closed first, so the History frame shows the rows.
        self.assertEqual(order.mock_calls, [call.stop('window'), call.history(ctx, details)])

    def test_upload_oracles(self):
        self.upload_case()
        with self.assertRaisesRegex(RecipeFailed, 'one upload banner'):
            self.upload_case(notices=2)

    def files_case(self, *, items=3, records=3, digests=None):
        ctx = self.context()
        ctx.wait = lambda predicate, what, **kwargs: predicate() or (_ for _ in ()).throw(RecipeFailed(what))
        rows = [dict(id='row-' + str(i), operationId='op', name='fm-' + str(i) + '.txt') for i in range(records)]
        def call_(method, params=None):
            if method == 'operation.inspect':
                return dict(state='completed', items=[{}] * items)
            if method == 'history.list':
                return dict(records=rows)
            row = next(r for r in rows if r['id'] == params['id'])
            return dict(row, uploadStatus='uploaded', local=dict(status='saved'))
        ctx.call = call_
        wanted = {'fm-' + str(i) + '.txt': 'sha-' + str(i) for i in range(3)}
        with patch.object(outcomes, '_frame'), \
             patch.object(outcomes, '_object', side_effect=lambda scope, service, d: (digests or wanted)[d['name']]):
            return outcomes._complete_files(SimpleNamespace(ctx=ctx), object(), 'op', wanted)

    def test_every_selected_file_uploads_once_with_its_own_bytes(self):
        self.assertEqual(len(self.files_case()), 3)
        with self.assertRaisesRegex(RecipeFailed, 'make 3 uploads'):
            self.files_case(items=1)
        with self.assertRaisesRegex(RecipeFailed, '3 durable result records'):
            self.files_case(records=1)
        swapped = {'fm-0.txt': 'sha-1', 'fm-1.txt': 'sha-0', 'fm-2.txt': 'sha-2'}
        with self.assertRaisesRegex(RecipeFailed, 'by name'):
            self.files_case(digests=swapped)

    def test_each_uploaded_file_is_its_own_history_row(self):
        ctx = self.context()
        details = [dict(id='b'), dict(id='a'), dict(id='c')]
        ctx.view = Mock(side_effect=[{}, dict(selectedIds=['a', 'b', 'c'], selectionSummary=dict(items=3, files=3))])
        outcomes._history_rows(ctx, details)
        self.assertEqual(ctx.view.call_args.args[1], dict(action='select', ids=['a', 'b', 'c']))
        # One grouped row selected for all three files (#2287) has no selection summary.
        ctx.view = Mock(side_effect=[{}, dict(selectedIds=['a', 'b', 'c'], selectionSummary={})])
        with self.assertRaisesRegex(RecipeFailed, '3 History rows, not 1'):
            outcomes._history_rows(ctx, details)

    def test_each_link_leaves_one_link_of_the_upload_on_the_clipboard(self):
        ctx = self.context()
        ctx.wait = lambda predicate, what, **kwargs: predicate() or (_ for _ in ()).throw(RecipeFailed(what))
        details = [dict(receipt=dict(directUrl='http://127.0.0.1:1/' + n)) for n in 'abc']
        for text, ok in ((b'http://127.0.0.1:1/b\n', True), (b'http://127.0.0.1:1/a\nhttp://127.0.0.1:1/b\nhttp://127.0.0.1:1/c', False),
                         (b'http://127.0.0.1:1/x', False)):
            with patch.object(outcomes, '_clipboard_bytes', return_value=text):
                if ok:
                    outcomes._auto_copy_batch(ctx, object(), details)
                else:
                    with self.assertRaisesRegex(RecipeFailed, 'exactly one'):
                        outcomes._auto_copy_batch(ctx, object(), details)

    def test_select_all_selects_before_the_right_click(self):
        ctx = self.context()
        ctx.accessible = Mock(return_value=[dict(rect=[448, 193, 256, 20], role='table cell')])
        ctx.keys = Mock()
        outcomes._right_click_file(ctx, 'role', 'fm.txt', {'process': 'nemo'}, select_all=True)
        ctx.keys.assert_called_once_with('Ctrl+A')
        ctx.click_at.assert_not_called()

    def test_drawn_file_matches_exact_filename_and_ignores_folder_breadcrumb(self):
        ctx = self.context('wayland')
        ctx.geometry = Mock(return_value=dict(x=12, y=38, width=1256, height=750, head=0, pid=7,
                                              screen_x=0, screen_y=0, scale=1))
        ctx.target = SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1280, 800), (26, 27, 38)))
        tsv = (
            'level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n'
            '5\t1\t1\t1\t1\t1\t100\t20\t120\t20\t95\tfm-aaaaaaaa\n'
            '5\t1\t1\t1\t2\t1\t540\t174\t198\t18\t90\tfm-aaaaaaaa-1.txt\n'
        )
        ctx.shell = Mock(return_value=dict(returncode=0, stdout=tsv))
        written = set()
        def exclusive_write(path, data):
            self.assertNotIn(path, written, 'Scope.write uses O_EXCL and rejects duplicate paths')
            written.add(path)
        scope = SimpleNamespace(root='/synthetic', write=Mock(side_effect=exclusive_write))
        ctx.keys = Mock()
        outcomes._right_click_file(ctx, 'role', 'fm-aaaaaaaa-1.txt', {'process': 'folio', 'files': 'drawn'},
                                   select_all=True, scope=scope)
        ctx.keys.assert_called_once_with('Ctrl+A')
        ctx.click_at.assert_not_called()
        outcomes._right_click_file(ctx, 'role', 'fm-aaaaaaaa-1.txt', {'process': 'folio', 'files': 'drawn'},
                                   scope=scope)
        self.assertEqual(len(written), 2)
        self.assertIn('tessedit_char_whitelist=', ctx.shell.call_args.args[0])
        # 3x scaled word box (540, 174, 198, 18) -> centre (639, 183) -> 1x (213, 61) + window origin (12, 38)
        ctx.click_at.assert_called_once_with(12 + 213, 38 + 61, button='right', head=0)

    def test_file_manager_window_uses_ocr_unambiguous_tag_alphabet(self):
        mapped = '0123456789abcdef'.translate(outcomes._FILE_TAG_ALPHABET)
        self.assertEqual(len(mapped), 16)
        self.assertEqual(len(set(mapped)), 16)
        self.assertFalse(set(mapped) & set('015689bcegijlnoqsuvz'))
        ctx = self.context()
        ctx.keys = Mock()
        scope = SimpleNamespace(root='/synthetic', token='d0a540fc' + '0' * 24, write=Mock(), launch=Mock(), defer=Mock())
        with patch.object(outcomes.history, '_wait_window'):
            _, name, digests, _ = outcomes._file_manager_window(ctx, scope, dict(process='folio', command=['folio']), 3)
        self.assertEqual(name, 'fm-dham4hfx-1.txt')
        self.assertEqual(sorted(digests), ['fm-dham4hfx-1.txt', 'fm-dham4hfx-2.txt', 'fm-dham4hfx-3.txt'])
        scope.launch.assert_called_once_with(['folio', '/synthetic/fm-dham4hfx'], name='file-manager')

    def test_prepare_drawn_file_gives_dark_selected_and_unselected_rows_full_contrast(self):
        dark = Image.new('RGB', (120, 60), (26, 27, 38))
        draw = ImageDraw.Draw(dark)
        draw.rectangle((10, 8, 110, 26), fill=(43, 51, 75))
        draw.rectangle((20, 14, 40, 20), fill=(122, 161, 245))
        draw.rectangle((20, 38, 40, 44), fill=(168, 176, 211))
        prepared, is_dark = outcomes._prepare_drawn_file(dark)
        self.assertTrue(is_dark)
        self.assertEqual(prepared.size, (360, 180))
        self.assertEqual(prepared.getpixel((6, 6)), 255)
        self.assertEqual(prepared.getpixel((45, 36)), 255)
        self.assertLessEqual(prepared.getpixel((90, 51)), 10)
        self.assertEqual(prepared.getpixel((90, 123)), 0)

        light = Image.new('RGB', (120, 60), (248, 248, 248))
        ImageDraw.Draw(light).rectangle((20, 14, 40, 20), fill=(20, 20, 20))
        prepared_light, is_dark_light = outcomes._prepare_drawn_file(light)
        self.assertFalse(is_dark_light)
        self.assertGreaterEqual(prepared_light.getpixel((6, 6)), 240)
        self.assertLessEqual(prepared_light.getpixel((90, 51)), 30)

    def test_drawn_file_prefers_secondary_dark_exact_match_over_primary_lookalike(self):
        header = 'level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n'
        ctx = self.context('wayland')
        ctx.geometry = Mock(return_value=dict(x=12, y=38, width=1256, height=750, head=0, pid=7,
                                              screen_x=0, screen_y=0, scale=1))
        ctx.target = SimpleNamespace(capture_image=lambda head: Image.new('RGB', (1280, 800), (26, 27, 38)))
        # First curve yields a lookalike misread; second dark curve yields an exact match at a different box.
        tsv_fuzzy = header + '5\t1\t1\t1\t2\t1\t300\t120\t180\t18\t0\tfm-doa540fc-1.txt\n'
        tsv_exact = header + '5\t1\t1\t1\t2\t1\t540\t174\t198\t18\t0\tfm-d0a540fc-1.txt\n'
        ctx.shell = Mock(side_effect=[dict(returncode=0, stdout=tsv_fuzzy), dict(returncode=0, stdout=tsv_exact)])
        written = set()
        def exclusive_write(path, data):
            self.assertNotIn(path, written)
            written.add(path)
        scope = SimpleNamespace(root='/synthetic', write=Mock(side_effect=exclusive_write))
        _, point = outcomes._drawn_file(ctx, scope, 'role', 'fm-d0a540fc-1.txt', {'process': 'folio', 'files': 'drawn'})
        self.assertEqual(len(written), 2)
        self.assertEqual(point, (12 + 213, 38 + 61))

        # When neither curve yields an exact match, the unique lookalike fallback still locates the row.
        tsv_miss = header + '5\t1\t1\t1\t2\t1\t300\t120\t180\t18\t0\tfm-d0a540fc-2.txt\n'
        ctx.shell = Mock(side_effect=[dict(returncode=0, stdout=tsv_fuzzy), dict(returncode=0, stdout=tsv_miss)])
        _, point = outcomes._drawn_file(ctx, scope, 'role', 'fm-d0a540fc-1.txt', {'process': 'folio', 'files': 'drawn'})
        self.assertEqual(point, (12 + 130, 38 + 43))

        # Two curves agreeing on the same drawn row (overlapping boxes) merge cleanly to one row.
        tsv_fuzzy_same_row = header + '5\t1\t1\t1\t2\t1\t301\t121\t179\t18\t0\tfm-dda540fc-1.txt\n'
        ctx.shell = Mock(side_effect=[dict(returncode=0, stdout=tsv_fuzzy), dict(returncode=0, stdout=tsv_fuzzy_same_row)])
        _, point = outcomes._drawn_file(ctx, scope, 'role', 'fm-d0a540fc-1.txt', {'process': 'folio', 'files': 'drawn'})
        self.assertEqual(point, (12 + 130, 38 + 43))

        # Conflicting fuzzy hits on different rows across the two curves must be rejected.
        tsv_row_a = header + '5\t1\t1\t1\t2\t1\t726\t255\t476\t42\t0\tfm-hhr4rfuw-1.txt\n'
        tsv_row_b = header + '5\t1\t1\t1\t3\t1\t726\t351\t476\t42\t0\tfm-hhr4rfwu-1.txt\n'
        ctx.shell = Mock(side_effect=[dict(returncode=0, stdout=tsv_row_a), dict(returncode=0, stdout=tsv_row_b)])
        with self.assertRaisesRegex(RecipeFailed, 'the file is visible in folio'):
            outcomes._drawn_file(ctx, scope, 'role', 'fm-hhr4rfww-1.txt', {'process': 'folio', 'files': 'drawn'})

        # An ambiguous first curve (two fuzzy rows) must still be rejected even if the second curve sees only one.
        tsv_ambiguous = tsv_row_a + '5\t1\t1\t1\t3\t1\t726\t351\t476\t42\t0\tfm-hhr4rfwu-1.txt\n'
        ctx.shell = Mock(side_effect=[dict(returncode=0, stdout=tsv_ambiguous), dict(returncode=0, stdout=tsv_row_a)])
        with self.assertRaisesRegex(RecipeFailed, 'the file is visible in folio'):
            outcomes._drawn_file(ctx, scope, 'role', 'fm-hhr4rfww-1.txt', {'process': 'folio', 'files': 'drawn'})

    def test_drawn_file_word_matches_slashed_zero_lookalikes_without_weakening_rejection(self):
        header = 'level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n'

        def row(text, left=726, top=255, width=476, height=42, line=2):
            return f'5\t1\t1\t1\t{line}\t1\t{left}\t{top}\t{width}\t{height}\t0\t{text}\n'

        target = 'fm-d0a540fc-1.txt'
        # Exact match wins even when a lookalike token appears earlier.
        tsv = header + row('fm-doa540fc-1.txt', top=100, line=1) + row(target, top=255, line=2)
        self.assertEqual(outcomes._exact_word(tsv, target), (964, 276))

        # Single and bounded multi-glyph monospace confusions (e.g. slashed 0 -> o/d/e/6/8/9, 5 -> s, 1 -> l, w -> u).
        for wanted, ocr_word in (
                (target, 'fm-doa540fc-1.txt'),
                (target, 'fm-dda540fc-1.txt'),
                (target, 'fm-d8a540fc-1.txt'),
                (target, 'fm-d6a540fc-1.txt'),
                (target, 'fm-d9a540fc-1.txt'),
                (target, 'fm-dea540fc-1.txt'),
                (target, 'fm-deas4dfc-1.txt'),
                (target, 'fm-ddas4dfc-1.txt'),
                (target, 'fm-d0a540fc-l.txt'),
                ('fm-hhr4rfww-1.txt', 'fm-hhr4rfuw-1.txt')):
            with self.subTest(accept=ocr_word):
                tsv = header + row('fm-d0a540fc', top=72, line=1) + row(ocr_word, top=255, line=2) + row('fm-d0a540fc-2.txt', top=351, line=3)
                self.assertEqual(outcomes._exact_word(tsv, wanted), (964, 276))

        # Missing file, breadcrumb only, wrong sibling index, wrong extension, non-lookalike diff,
        # reversed direction, too many diffs, short stem, malformed boxes, and ambiguous fuzzy hits fail.
        for label, tsv_rows, wanted in (
                ('empty', '', target),
                ('breadcrumb_only', row('fm-d0a540fc'), target),
                ('wrong_sibling_2', row('fm-d0a540fc-2.txt'), target),
                ('wrong_sibling_3', row('fm-d0a540fc-3.txt'), target),
                ('wrong_extension', row('fm-d0a540fc-1.png'), target),
                ('non_lookalike_diff', row('fm-d0a540fd-1.txt'), target),
                ('different_tag', row('fm-deadbeef-1.txt'), target),
                ('reverse_direction_d_to_0', row('fm-d0a540fc-1.txt'), 'fm-dda540fc-1.txt'),
                ('reverse_direction_o_to_0', row('fm-d0a540fc-1.txt'), 'fm-doa540fc-1.txt'),
                ('reverse_direction_u_to_w', row('fm-hhr4rfww-1.txt'), 'fm-hhr4rfuw-1.txt'),
                ('too_many_lookalikes', row('fm-dddddddd-1.txt'), 'fm-00000000-1.txt'),
                ('short_stem_rejects_fuzzy', row('d.txt'), '0.txt'),
                ('zero_width_box', row(target, width=0), target),
                ('ambiguous_fuzzy_hits', row('fm-doa540fc-1.txt', top=255, line=1) + row('fm-dda540fc-1.txt', top=351, line=2), target)):
            with self.subTest(reject=label):
                self.assertIsNone(outcomes._exact_word(header + tsv_rows, wanted))

    def test_a_desktop_without_a_file_manager_is_blocked_not_green(self):
        ctx = self.context()
        with self.assertRaises(RecipeBlocked):
            outcomes.file_manager_upload(ctx)

    def test_a_running_file_manager_goes_first_and_only_the_owned_window_is_used(self):
        ctx = self.context()
        ctx.shell = Mock(side_effect=[dict(returncode=1), dict(returncode=0), dict(returncode=1)])
        ctx.wait = lambda predicate, what, **kwargs: next(v for v in iter(predicate, None) if v)
        ctx.keys = Mock()
        scope = SimpleNamespace(root='/synthetic', token='a'*32, write=Mock(), launch=Mock(), defer=Mock())
        with patch.object(outcomes.history, '_wait_window'):
            role, name, _, _ = outcomes._file_manager_window(ctx, scope, dict(process='nemo', command=['nemo'], quit=['nemo', '--quit'], view_keys=['Ctrl+2']))
        self.assertEqual(ctx.shell.call_args_list[0].args[0], 'nemo --quit')
        self.assertEqual(ctx.shell.call_count, 3)
        scope.launch.assert_called_once_with(['nemo', '/synthetic/fm-aaaaaaaa'], name='file-manager')
        self.assertEqual(name, 'fm-aaaaaaaa.txt')
        with patch.object(outcomes.history, '_wait_window'):
            role, name, digests, _ = outcomes._file_manager_window(ctx, scope, dict(process='nemo', command=['nemo']), 3)
        self.assertEqual(name, 'fm-aaaaaaaa-1.txt')
        self.assertEqual(sorted(digests), ['fm-aaaaaaaa-1.txt', 'fm-aaaaaaaa-2.txt', 'fm-aaaaaaaa-3.txt'])
        self.assertEqual(len(set(digests.values())), 3)
        self.assertEqual(ctx.profile['windows'][role]['title'], 'fm\\-aaaaaaaa')
        ctx.keys.assert_called_once_with('Ctrl+2')

    def test_gnome_banners_turn_on_for_the_flow_and_back_off(self):
        ctx = self.context('wayland')
        ctx.shell = Mock(side_effect=[dict(returncode=0, stdout='false\n'), dict(returncode=0, stdout='')])
        scope = SimpleNamespace(defer=Mock())
        outcomes._show_banners(ctx, scope)
        self.assertTrue(ctx.shell.call_args_list[1].args[0].endswith('set org.gnome.desktop.notifications show-banners true'))
        ctx.shell = Mock(return_value=dict(returncode=0, stdout=''))
        scope.defer.call_args.args[1]()
        self.assertEqual(ctx.shell.call_args.kwargs, dict(cleanup=True))
        self.assertTrue(ctx.shell.call_args.args[0].endswith('show-banners false'))
        scope = SimpleNamespace(defer=Mock())
        ctx.shell = Mock(return_value=dict(returncode=0, stdout='true\n'))
        outcomes._show_banners(ctx, scope)
        scope.defer.assert_not_called()


class RecordingExports(unittest.TestCase):
    def clip(self, terminal, export_path=None):
        ctx = Mock()
        ctx.expect = ClipboardContext().expect
        scene = SimpleNamespace(rect=[320, 240, 640, 320], output_dir='/synthetic',
                                record_helper='/synthetic/helper', command=Mock())
        requested = []
        statuses = iter(('exporting', 'exporting', terminal, terminal))
        observed = []

        def call(method, params):
            self.assertEqual(method, 'recording.saveCopy')
            requested.append(params)

        def inspect(context, rid):
            if not requested:
                return {'target': {'rect': scene.rect}}
            status = next(statuses)
            observed.append(status)
            path = requested[-1]['path'] if export_path is None else export_path
            return {'lastExport': {'path': path, 'status': status}}

        def wait(predicate, what, **kwargs):
            if what == 'four seconds of actual capture':
                return True
            for _ in range(4):
                value = predicate()
                if value:
                    return value
            raise RecipeBlocked('synthetic export did not complete')

        ctx.call.side_effect = call
        ctx.wait.side_effect = wait
        with patch.object(outcomes.selectors, '_open_record', return_value='recording'), \
             patch.object(outcomes.selectors, '_inspect', side_effect=inspect), \
             patch.object(outcomes.selectors, '_start'), \
             patch.object(outcomes.selectors, '_bar_click'), \
             patch.object(outcomes.selectors, '_state', return_value={'durationUs': 5_000_000}), \
             patch.object(outcomes.selectors, '_cancel_record') as cancel, \
             patch.object(outcomes.selectors, '_retain'), \
             patch.object(outcomes, '_measure', return_value=(2.0, 5000)) as measure:
            if export_path is not None:
                with self.assertRaisesRegex(RecipeBlocked, 'synthetic export did not complete'):
                    outcomes._clip(ctx, scene, False)
                measure.assert_not_called()
                cancel.assert_called_once_with(ctx, 'recording')
            elif terminal == 'saved':
                self.assertEqual(outcomes._clip(ctx, scene, False), ('recording', 2.0))
                measure.assert_called_once()
                cancel.assert_not_called()
            else:
                with self.assertRaisesRegex(RecipeFailed, 'clip export succeeded'):
                    outcomes._clip(ctx, scene, False)
                measure.assert_not_called()
                cancel.assert_called_once_with(ctx, 'recording')
        self.assertEqual(observed, ['exporting', 'exporting', terminal] +
                         ([terminal] if export_path is not None else []))

    def test_waits_for_async_export_before_decoding_saved_copy(self):
        self.clip('saved')

    def test_saved_export_for_a_different_path_stays_blocked(self):
        self.clip('saved', '/synthetic/stale.mp4')

    def test_failed_async_export_still_fails_and_cancels_recording(self):
        self.clip('failed')


class IdleMemory(unittest.TestCase):
    ROLLUP = """5570e0a00000-7ffc00000000 ---p 00000000 00:00 0                          [rollup]
Rss:               %d kB
Pss:               %d kB
Pss_Anon:           2132 kB
Shared_Clean:      20000 kB
Private_Clean:      5000 kB
Private_Dirty:      3000 kB
Swap:                  0 kB
SwapPss:               0 kB
"""

    def summary(self, rss=32000, pss=12000, names=(), guest=(0.2, 4), builder=(0.5, 16)):
        reading = dict(rollup=self.ROLLUP % (rss, pss), names=list(names), load=guest[0], cpus=guest[1])
        return outcomes.idle_summary(reading, *builder)

    def test_budget_is_exclusive_at_40_mib_for_rss_and_pss(self):
        outcomes.judge_idle(self.summary(rss=40959, pss=40959))
        for values in (dict(rss=40960), dict(pss=40960)):
            with self.subTest(values), self.assertRaises(RecipeFailed):
                outcomes.judge_idle(self.summary(**values))

    def test_a_forbidden_mapping_is_red_even_on_a_busy_host(self):
        with self.assertRaisesRegex(RecipeFailed, 'libssl.so.3'):
            outcomes.judge_idle(self.summary(names=['libssl.so.3'], guest=(9.0, 4)))

    def recipe_context(self, shell_results):
        ctx = Mock(destination='local', placement='guest', profile=dict(guest=True))
        ctx.target = SimpleNamespace(physical=False, root='/tmp/sd', socket='/tmp/sd/runtime/putgd/session.sock', app_executable='putgd')
        ctx.expect = ClipboardContext().expect
        ctx.wait.side_effect = lambda predicate, *a, **k: True
        ctx.call.return_value = dict(memory=dict(imagePageReleaseCount=1, lastImagePageReleaseBytes=25*2**20))
        ctx.shell.side_effect = shell_results
        return ctx

    def test_cleanup_failure_cannot_hide_a_red_reading(self):
        ctx = self.recipe_context(lambda *_a, **_k: dict(returncode=0, stdout='', stderr=''))
        ctx.blocked.side_effect = RecipeBlocked('idle memory cleanup failed')
        scope = Mock(root='/tmp/sd/fx-1', close=Mock(return_value=['resident: LabError']))
        scope.json.return_value = dict(rollup=self.ROLLUP % (32000, 12000), names=['libssl.so.3'], load=.1, cpus=2)
        with patch.object(outcomes, 'Scope', return_value=scope), \
                patch('tools.lab.surface_driver.fixtures.resident.identity', return_value=dict(pid=4, start='9')), \
                self.assertRaisesRegex(RecipeFailed, 'libssl.so.3'):
            outcomes.idle_memory(ctx)
        ctx.blocked.assert_not_called()
        ctx.note.assert_any_call('idle_memory_cleanup_failed=1')

    def test_cleanup_failure_is_grey_not_a_memory_result(self):
        ctx = self.recipe_context(lambda *_a, **_k: dict(returncode=0, stdout='', stderr=''))
        ctx.blocked.side_effect = RecipeBlocked('idle memory cleanup failed')
        scope = Mock(root='/tmp/sd/fx-1', close=Mock(return_value=['resident: LabError']))
        scope.json.return_value = dict(rollup=self.ROLLUP % (32000, 12000), names=[], load=.1, cpus=2)
        with patch.object(outcomes, 'Scope', return_value=scope), \
                patch('tools.lab.surface_driver.fixtures.resident.identity', return_value=dict(pid=4, start='9')), \
                self.assertRaisesRegex(RecipeBlocked, 'cleanup failed'):
            outcomes.idle_memory(ctx)


class ClipboardContext:
    def __init__(self, session='wayland'):
        self.profile = {'session': session}
        self._fixture_manager = SimpleNamespace(scope=object())
        self.notes = []

    def expect(self, value, message):
        if not value:
            raise RecipeFailed(message)

    def wait(self, predicate, what, **kwargs):
        if what in ('two seconds after Quit', 'two seconds after restart'):
            return True
        value = predicate()
        self.expect(value, 'timeout: '+what)
        return value

    def note(self, value):
        self.notes.append(value)

    def blocked(self, message):
        raise RecipeBlocked(message)


class ClipboardOracles(unittest.TestCase):
    detail = {'receipt': {'directUrl': 'http://127.0.0.1:1234/exact-object'}}

    def test_text_completion_uses_independent_object_hash_without_media_export(self):
        ctx = SimpleNamespace(note=Mock(), expect=ClipboardContext().expect,
            call=Mock(return_value={'id':'row','uploadStatus':'uploaded','local':{'status':'saved'}}))
        records = [{'id':'row','operationId':'operation'}]
        ctx.wait = Mock(side_effect=[{'state':'completed'}, records])
        with patch.object(outcomes, '_frame'), patch.object(outcomes, '_object', return_value='source-sha') as obj, \
             patch.object(outcomes, '_payload') as payload:
            detail, digest = outcomes._complete(SimpleNamespace(ctx=ctx), object(), 'operation', None)
        self.assertEqual(digest, 'source-sha')
        obj.assert_called_once()
        payload.assert_not_called()

    def test_wayland_text_reader_accepts_gnome_utf8_qualified_offer(self):
        for session, mime, selected in (('wayland', 'text/plain', 'text'),
                                        ('x11', 'text/plain', 'UTF8_STRING'),
                                        ('wayland', 'image/png', 'image/png')):
            scope = SimpleNamespace(ctx=ClipboardContext(session), json=Mock(return_value={'available':False,'data':''}))
            with patch.object(outcomes, '_clipboard_reader', return_value=['reader', '--type']):
                self.assertIsNone(outcomes._clipboard_bytes(scope, mime))
            self.assertIn(repr(['reader', '--type', selected]), scope.json.call_args.args[0])

    def test_auto_copy_requires_exact_independent_text_without_copy_action(self):
        ctx = ClipboardContext()
        for data in (None, b'', b'old clipboard', b'http://127.0.0.1:1234/wrong-object'):
            with patch.object(outcomes, '_clipboard_bytes', return_value=data):
                with self.assertRaises(RecipeFailed):
                    outcomes._auto_copy(ctx, object(), self.detail)
        with patch.object(outcomes, '_clipboard_bytes', return_value=self.detail['receipt']['directUrl'].encode()):
            outcomes._auto_copy(ctx, object(), self.detail)
        self.assertIn('no copy click', ctx.notes[-1])

    def exit_case(self, session, manager, after, restarted, processes=()):
        ctx = ClipboardContext(session)
        resident = SimpleNamespace(quit=Mock(), stopped=lambda: True, launch=Mock())
        @contextmanager
        def lane(ctx):
            yield object(), object()
        with patch.object(outcomes, '_lane', lane), patch.object(outcomes, '_capture', return_value=self.detail), \
             patch.object(outcomes, '_frame'), patch.object(outcomes, '_clipboard_handlers', return_value={
                 'x11ManagerWindow': manager, 'processes': list(processes), 'klipperBusOwner': None}), \
             patch.object(outcomes, '_clipboard_bytes', side_effect=[after, restarted]), \
             patch('tools.lab.surface_driver.fixtures.resident.lifecycle', return_value=resident):
            outcomes.survives_exit(ctx)
        resident.quit.assert_called_once()
        resident.launch.assert_called_once()
        return ctx

    def test_survival_and_restart_accept_exact_link_on_both_protocols(self):
        url = self.detail['receipt']['directUrl'].encode()
        for session, manager in (('wayland', None), ('x11', 123)):
            ctx = self.exit_case(session, manager, url, url)
            self.assertIn('survives_exit_exact_link_count=1', ctx.notes[-1])

    def test_no_manager_x11_loss_is_explicit_expected_result_with_documentation(self):
        with self.assertRaisesRegex(RecipeBlocked, 'Expected X11.*docs/desktops/cinnamon.md'):
            self.exit_case('x11', 0, None, None)

    def test_manager_loss_and_wayland_loss_are_real_oracle_failures(self):
        for session, manager in (('wayland', None), ('x11', 123)):
            with self.assertRaisesRegex(RecipeFailed, 'two seconds after Quit'):
                self.exit_case(session, manager, None, None)

    def test_x11_watcher_without_icccm_registration_still_blocks_expected_loss(self):
        with self.assertRaises(RecipeFailed):
            self.exit_case('x11', 0, None, None, [{'name': 'copyq', 'pid': 123}])

    def test_foreign_replacement_is_never_expected_x11_loss(self):
        with self.assertRaises(RecipeFailed):
            self.exit_case('x11', 0, b'foreign link', b'foreign link')

    def test_restart_clobbering_is_red_including_no_manager_x11(self):
        url = self.detail['receipt']['directUrl'].encode()
        for session, manager, after in (('wayland', None, url), ('x11', 123, url), ('x11', 0, None)):
            with self.assertRaisesRegex(RecipeFailed, 'restart does not clobber'):
                self.exit_case(session, manager, after, b'clobbered')


class BarHandlePlacement(unittest.TestCase):
    def run_recipe(self, caps, placement, widths, pause=True):
        @contextmanager
        def local(_ctx):
            yield
        ctx = SimpleNamespace(expect=lambda ok, note: self.assertTrue(ok, note), geometry=Mock(side_effect=[dict(width=w) for w in widths]),
                              frame=Mock(), review=Mock(), blocked=Mock(), note=Mock())
        selectors = outcomes.selectors
        with patch.object(selectors, '_env', return_value=dict(screens=[(0, 0, 1280, 800)])), \
                patch.object(selectors, '_local', local), patch.object(selectors, '_ready', return_value='rec'), \
                patch.object(selectors, '_inspect', return_value=dict(overlayPlacement=placement)), \
                patch.object(selectors, '_call', return_value=caps), \
                patch.object(selectors, '_start') as start, patch.object(selectors, '_stop') as stop, \
                patch.object(selectors, '_visible', return_value=pause), patch.object(selectors, '_cancel_record'):
            selectors.bar_handle(ctx)
        start.assert_called_once(), stop.assert_called_once()
        return ctx

    def test_kde_screencast_that_hides_the_requester_still_refuses_a_collapsed_bar(self):
        caps = dict(acquisition='kde-screencast', kdeScreencast=dict(hidesRequester=True))
        with self.assertRaises(AssertionError):
            self.run_recipe(caps, 'hidden', [788, 120])
        with self.assertRaises(AssertionError):
            self.run_recipe(caps, 'hidden', [788, 560], pause=False)


class TrayLayout(unittest.TestCase):
    """A new tray row must reach Tier 1's oracle in the same PR, not fail the next nightly (#2185, #2190, #2342)."""

    def native_idle_rows(self):
        # The idle top-level rows test_native_tray.cpp reads back from NativeTray's dbusmenu, separators left out.
        source = (Path(__file__).resolve().parents[1] / 'integration' / 'test_native_tray.cpp').read_text()
        anchor = source.index('// The agreed idle rows (#1532')
        start = source.index('QStringList{', anchor) + len('QStringList{')
        return re.findall(r'"((?:[^"\\]|\\.)*)"', source[start:source.index('}', start)])

    def test_oracle_lists_every_idle_tray_row_in_order(self):
        native = self.native_idle_rows()
        self.assertEqual(len(native), 13, 'the consolidated idle top-level row list in test_native_tray.cpp must have 13 items')
        # The two rows that show a value ("Capture delay: none"; "Output" with no destination,
        # "Output: mixed" on a lab guest) are wildcards in the oracle; every other row is exact.
        values = {'Capture delay: none': 'Capture delay: *', 'Output': 'Output: *'}
        self.assertEqual(list(outcomes.TRAY_LAYOUT), [values.get(row, row) for row in native],
                         'outcomes.TRAY_LAYOUT must list the tray rows NativeTray shows, in order')

    def native_order(self):
        # Every top-level row NativeTray serves, separators left out.
        source = (Path(__file__).resolve().parents[1] / 'integration' / 'test_native_tray.cpp').read_text()
        start = source.index('const QStringList order{') + len('const QStringList order{')
        return [row for row in re.findall(r'"((?:[^"\\]|\\.)*)"', source[start:source.index('}', start)]) if row != '-']

    def test_conditional_rows_sit_in_their_submenus_and_top_level_stays_13_items(self):
        values = {'Capture delay: none': 'Capture delay: *', 'Output': 'Output: *'}
        native = [values.get(row, row) for row in self.native_order()
                  if row not in ('Update available', 'Show recording')]
        self.assertEqual(list(outcomes.tray_layout(encrypted_region=True, encrypted_upload=True)), native)
        self.assertEqual(outcomes.tray_layout(), outcomes.TRAY_LAYOUT)
        self.assertEqual(outcomes.tray_submenu_layout('Other captures', encrypted_region=False),
                         outcomes.TRAY_SUBMENUS['Other captures'])
        self.assertEqual(outcomes.tray_submenu_layout('Other captures', encrypted_region=True),
                         outcomes.TRAY_SUBMENUS['Other captures'] + ('Capture region (encrypted)',))
        self.assertEqual(outcomes.tray_submenu_layout('Files & albums', encrypted_upload=True),
                         ('Upload files…', 'Upload encrypted files…', 'Make an album', 'Album from images…'))


class LaneTrayMenu(unittest.TestCase):
    """Aurora, v26.1203.8038-nightly / #2342: the lane's S3 destination can encrypt, so the tray
    shows Upload encrypted files… inside Files & albums and keeps Capture region (encrypted) hidden
    inside Other captures, while top-level rows remain consolidated at 13 non-separator items."""

    LANE = dict(uploadFiles=dict(encrypt=True, encryptedEntry=dict(shown=True, provider='s3', profileId='lane')),
                encryptedRegion=dict(shown=False, checkRequired=True, profileId='lane'))

    def served_rows(self, *, encrypted_upload=True, encrypted_region=False):
        subs = {name: outcomes.tray_submenu_layout(name, encrypted_region=encrypted_region,
                                                   encrypted_upload=encrypted_upload)
                for name in outcomes.TRAY_SUBMENUS}
        rows = []
        for item in outcomes.TRAY_LAYOUT:
            label = {'Capture delay: *': 'Capture delay: none', 'Output: *': 'Output: mixed'}.get(item, item)
            row = dict(label=label, visible=True, submenu=label in subs)
            if label in subs:
                row['children'] = [dict(label=c, visible=True) for c in subs[label]]
            rows.append(row)
        return rows

    def context(self, capabilities, served=None):
        ctx = ClipboardContext()
        snapshot = dict(diagnostics=dict(trayMenu=dict(rows=served if served is not None else self.served_rows())))
        ctx.call = Mock(side_effect=lambda method, *args, **kwargs: {'capabilities': capabilities,
                                                                     'ui.snapshot': snapshot}[method])
        return ctx

    def menu_rows(self, layout):
        return [dict(name=name, role='menu item', rect=dict(x=0, y=20 * i, width=200, height=18),
                     ancestors=[dict(role='menu', name='', rect=[0, 0, 200, 600])]) for i, name in enumerate(layout)]

    def run_accessible(self, capabilities, shown, *, served=None):
        ctx = self.context(capabilities, served=served)
        rows = self.menu_rows(shown)
        ctx.accessible = Mock(return_value=rows)
        profile = dict(menu=dict(role='menu item'), icon=dict(application='putgd'))
        with patch.object(outcomes.tray, '_menu'), patch.object(outcomes.tray, '_menu_frame'), \
                patch.object(outcomes.tray, '_press'), patch.object(outcomes.tray, '_profile', return_value=profile), \
                patch.object(outcomes.tray, '_nodes', side_effect=lambda c, name, role: [r for r in rows if outcomes._agreed(r['name'], name)]):
            outcomes._tray_menu_by_accessibility(ctx)
        return ctx

    def test_the_encrypted_upload_row_is_agreed_inside_files_and_albums_submenu(self):
        shown = [{'Capture delay: *': 'Capture delay: none', 'Output: *': 'Output: mixed'}.get(r, r)
                 for r in outcomes.TRAY_LAYOUT]
        self.run_accessible(self.LANE, shown, served=self.served_rows(encrypted_upload=True))

    def test_a_tray_without_the_encrypted_upload_row_fails(self):
        shown = [{'Capture delay: *': 'Capture delay: none', 'Output: *': 'Output: mixed'}.get(r, r)
                 for r in outcomes.TRAY_LAYOUT]
        with self.assertRaisesRegex(RecipeFailed, 'Upload encrypted files'):
            self.run_accessible(self.LANE, shown, served=self.served_rows(encrypted_upload=False))

    def test_the_lane_state_must_match_the_design(self):
        for change, words in ((dict(uploadFiles=dict(encryptedEntry=dict(shown=False))), 'encrypted entry shows'),
                              (dict(encryptedRegion=dict(shown=True)), 'Capture region \\(encrypted\\) is hidden')):
            with self.subTest(words=words):
                with self.assertRaisesRegex(RecipeFailed, words):
                    outcomes._lane_tray_layout(self.context(dict(self.LANE, **change)))

    def test_pixels_read_the_consolidated_layout_and_submenus_as_agreed(self):
        layout = outcomes.tray_layout(encrypted_upload=True)
        served = self.served_rows(encrypted_upload=True)
        ctx = self.context(self.LANE, served=served)
        opened = dict(rows=served, read={label: True for label in layout})
        pixel_menu = Mock(return_value=opened)
        clicked = iter([dict(clicked=[]), dict(clicked=[dict(name='region')])])
        with patch.object(outcomes.tray, '_published_glyphs', return_value=({}, object())), \
                patch.object(outcomes.tray, '_tray_shown', return_value=nullcontext()), \
                patch.object(outcomes.tray, '_pixel_menu', pixel_menu), patch.object(outcomes.tray, '_press_drawn_row'), \
                patch.object(outcomes.tray, '_menu_activity', side_effect=lambda c: next(clicked)):
            outcomes._tray_menu_by_pixels(ctx)
        self.assertEqual(pixel_menu.call_args.args[1], layout)


if __name__ == '__main__':
    unittest.main()
