"""Fault-injection checks for Tier 1's independent result oracles."""
from contextlib import contextmanager, nullcontext
import io
import re
from pathlib import Path
import sys
import subprocess
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import ANY, Mock, call, patch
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


    def test_notice_is_the_tested_builds_catalog(self):
        # #2685 reworded tray.copy.holds_last and a copied literal timed out on every desktop. The
        # driver checkout runs ahead of the tag it tests, so the tag's wording counts, not HEAD's.
        def catalog(holds_last):
            return ('[tray.copy.links]\ntext = "%{count} links went."\n'
                    '[tray.copy.holds_last]\ntext = "' + holds_last + '"\n')
        with tempfile.TemporaryDirectory() as folder:
            git = ['git', '-C', folder, '-c', 'user.name=t', '-c', 'user.email=t@t', '-c', 'commit.gpgsign=false']
            subprocess.run([*git, 'init', '-q'], check=True)
            path = Path(folder, outcomes.TRAY_CATALOG)
            path.parent.mkdir(parents=True)
            path.write_text(catalog('The tag says this.'))
            subprocess.run([*git, 'add', '-A'], check=True)
            subprocess.run([*git, 'commit', '-qm', 'tag'], check=True)
            tag = subprocess.run([*git, 'rev-parse', 'HEAD'], check=True, capture_output=True, text=True).stdout.strip()
            path.write_text(catalog('Nightly reworded it.'))
            subprocess.run([*git, 'commit', '-qam', 'later'], check=True)
            ctx = SimpleNamespace(call=Mock(return_value=dict(build=dict(gitCommit=tag))))
            with patch.object(outcomes, 'CHECKOUT', Path(folder)):
                self.assertEqual(outcomes.file_manager_notice(ctx), '3 links went. The tag says this.')
                ctx.call.return_value = dict(build=dict(gitCommit='0' * 40))
                with self.assertRaisesRegex(RecipeBlocked, 'has no string catalog'):
                    outcomes.file_manager_notice(ctx)
                ctx.call.return_value = dict(build={})
                with self.assertRaisesRegex(RecipeBlocked, 'no exact commit'):
                    outcomes.file_manager_notice(ctx)

    def test_upload_waits_for_the_tested_builds_notice(self):
        with patch.object(outcomes, 'file_manager_notice', return_value='3 links went. The tag says this.'):
            notice = self.upload_case()
        notice.assert_called_once_with(ANY, 'Upload complete', '3 links went. The tag says this.')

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
             patch.object(outcomes.tray, '_notice', return_value=dict(summary='Upload complete')) as notice, \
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
        return notice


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


class TrayOracle(unittest.TestCase):
    """v26.1220.8981-nightly: #2793 added Shorten clipboard link to Files & albums and the lane oracle
    kept the old list, so the tray cell went red on every row. tray_menu_contract renders ui/TrayMenu's
    lane menu into tests/fixtures/tray/lane-menu.txt; this keeps the oracle on that same file."""

    VALUES = {'Capture delay: none': 'Capture delay: *', 'Output': 'Output: *'}

    def fixture(self):
        """Top-level rows and each submenu's rows as NativeTray serves them: separators left out,
        Info and Choice rows kept (they only sit in the two settings submenus today)."""
        path = Path(__file__).resolve().parents[1]/'fixtures'/'tray'/'lane-menu.txt'
        top, submenus, current = [], {}, None
        for line in path.read_text(encoding='utf-8').splitlines():
            row = re.fullmatch(r'(?P<indent>(?:    )*)(?P<body>\S.*?)    #\d+', line)
            self.assertIsNotNone(row, 'unexpected fixture line: '+line)
            depth, label = len(row['indent'])//4, row['body']
            self.assertTrue(depth == 0 or (depth == 1 and current is not None), 'unexpected nesting: '+line)
            if label == '────':
                current = None if depth == 0 else current
                continue
            submenu = label.endswith('▸')
            label = label.removesuffix('▸').strip()
            if depth == 0:
                top.append(self.VALUES.get(label, label))
                current = label if submenu else None
                if submenu:
                    submenus[label] = []
            else:
                submenus[current].append(label)
        return top, submenus

    def test_top_level_rows_match_the_app(self):
        top, _ = self.fixture()
        self.assertEqual(list(outcomes.tray_layout(encrypted_upload=True)), top)

    def test_every_action_submenu_matches_the_app(self):
        _, submenus = self.fixture()
        lane = outcomes._lane_tray_submenus()
        for name, rows in lane.items():
            self.assertEqual(list(rows), submenus.get(name), name)
        # A new action submenu in the app needs its rows in the oracle too.
        settings = {'Capture delay: none', 'Output'}
        self.assertLessEqual(settings, set(submenus))
        self.assertEqual(sorted(set(submenus)-settings), sorted(lane))


def elf(needed, wide=True):
    """A minimal little-endian ELF: a null section, .dynstr and .dynamic naming NEEDED."""
    import struct
    strings = b'\0'+b''.join(n.encode()+b'\0' for n in needed)
    offsets = [1+sum(len(n)+1 for n in needed[:i]) for i in range(len(needed))]
    entry = '<qQ' if wide else '<iI'
    dynamic = b''.join(struct.pack(entry, 1, o) for o in offsets)+struct.pack(entry, 5, 0)+struct.pack(entry, 0, 0)
    header = 64 if wide else 52
    shentsize = 64 if wide else 40
    strings_at, dynamic_at = header, header+len(strings)
    shoff = dynamic_at+len(dynamic)
    section = '<IIQQQQIIQQ' if wide else '<IIIIIIIIII'
    sections = (struct.pack(section, *[0]*10)
                + struct.pack(section, 0, 3, 0, 0, strings_at, len(strings), 0, 0, 1, 0)
                + struct.pack(section, 0, 6, 0, 0, dynamic_at, len(dynamic), 1, 0, 8, struct.calcsize(entry)))
    ident = b'\x7fELF'+bytes([2 if wide else 1, 1, 1])+b'\0'*9
    if wide:
        head = ident+struct.pack('<HHIQQQIHHHHHH', 3, 62, 1, 0, 0, shoff, 0, header, 0, 0, shentsize, 3, 1)
    else:
        head = ident+struct.pack('<HHIIIIIHHHHHH', 3, 3, 1, 0, 0, shoff, 0, header, 0, 0, shentsize, 3, 1)
    return head+strings+dynamic+sections


class IdleLibssl(unittest.TestCase):
    """v26.1220.8981-nightly, NixOS flake: nixpkgs' libQt6Core.so.6 names libssl.so.3 in DT_NEEDED,
    so libssl is mapped before main() in every Qt process there. Only that excuses it."""

    ROLLUP = 'Rss: 12348 kB\nPss: 7713 kB\nPrivate_Clean: 100 kB\nPrivate_Dirty: 6580 kB\nSwap: 0 kB\n'

    def reading(self, names, qtcore_needed=None):
        value = dict(rollup=self.ROLLUP, names=names, load=0.1, cpus=2)
        if qtcore_needed is not None:
            value['qtcoreNeeded'] = qtcore_needed
        return value

    def test_elf_needed_reads_dt_needed(self):
        for wide in (True, False):
            self.assertEqual(outcomes.elf_needed(elf(['libz.so.1', 'libssl.so.3', 'libcrypto.so.3'], wide)),
                             ['libz.so.1', 'libssl.so.3', 'libcrypto.so.3'])
        self.assertEqual(outcomes.elf_needed(b'not an elf'), [])

    def test_libssl_named_by_the_mapped_qtcore_is_recorded_not_red(self):
        names = ['libQt6Core.so.6', 'libcrypto.so.3', 'libssl.so.3']
        summary = outcomes.idle_summary(self.reading(names, outcomes.elf_needed(elf(['libssl.so.3', 'libcrypto.so.3']))), 0.1, 20)
        self.assertEqual(summary['forbidden'], [])
        self.assertEqual(summary['libssl'], 'qtcore-dt-needed')
        self.assertEqual(summary['libcrypto'], ['libcrypto.so.3'])
        outcomes.judge_idle(summary)

    def test_libssl_without_qtcore_needing_it_is_red(self):
        names = ['libQt6Core.so.6', 'libcrypto.so.3', 'libssl.so.3']
        for needed in (None, outcomes.elf_needed(elf(['libcrypto.so.3']))):
            summary = outcomes.idle_summary(self.reading(names, needed), 0.1, 20)
            self.assertEqual(summary['forbidden'], ['libssl.so.3'])
            self.assertNotIn('libssl', summary)
            with self.assertRaisesRegex(RecipeFailed, 'libssl.so.3'):
                outcomes.judge_idle(summary)

    def test_network_and_tls_plugins_stay_red_when_qtcore_needs_libssl(self):
        for extra in ('libQt6Network.so.6', 'libqopensslbackend.so', 'libqcertonlybackend.so', 'libqgnutlsbackend.so'):
            names = ['libQt6Core.so.6', 'libssl.so.3', extra]
            summary = outcomes.idle_summary(self.reading(names, ['libssl.so.3']), 0.1, 20)
            self.assertEqual(summary['forbidden'], [extra])


if __name__ == '__main__':
    unittest.main()
