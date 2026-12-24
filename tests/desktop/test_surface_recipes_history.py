#!/usr/bin/env python3
"""History recipe contract tests. This fake is not desktop acceptance evidence."""
from __future__ import annotations

import contextlib
import copy
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.lab.surface_driver.api import REGISTRY, Context, Frame, RecipeBlocked, RecipeFailed
from tools.lab.surface_driver.recipes import history


class FakeContext(Context):
    red = False
    desktop = 'mint-cinnamon-x11'
    host = 'boat'
    placement = 'boat'
    package = 'deb'
    destination = 's3'
    profile = {}

    def __init__(self, needs=(), fault=None):
        self.needs = needs
        self.fault = fault
        self.events = []
        self.frames = []
        self.reviews = []
        self.focused_control = ''
        self.typed = ''
        self.clipboard = ''
        self.category_index = -1
        self.window = dict(x=100, y=80, width=1400, height=950, scale=1, pid=123)
        self.minimized = False
        self.closed = False
        self.saved_window = None
        self.preview = False
        self.receipt = False
        # The expanded receipt starts below the details pane's visible end.
        self.receipt_top = 900
        self.chooser = False
        self.question = None
        self.menu = None
        self.help = False
        self.total = 60 if 'history_paging' in needs else 2 if 'history_pair' in needs else 5
        self.operations = {i: {'id': i, 'state': 'running'} for i in ('op-1', 'op-2')}
        self.local = {'status': 'saved', 'path': '/tmp/private/copy.png'}
        self.remote = 'present'
        self.upload = 'failed'
        self.query = dict(limit=50, offset=0, search='', category='', uploadStatus='')
        self.selected = []
        self.grid = False
        self.details = False
        # #1396: in the wide list the pane follows the selection only while
        # details are wanted; closeDetails remembers "closed" there.
        self.details_wanted = True
        self.active = 2 if 'history_active_uploads' in needs else 0
        self.confirmation = {'open': False, 'operationIds': []}
        self.saved = 'history_saved_copy' in needs
        self.folder = {}
        self.fixture_row = {'id': 'image-1', 'name': 'surface-history-image.png', 'operation_id': 'op-1'}
        self.build = {'version': '26.1029.42-nightly', 'commit': '0123456789'}

    def fixture(self, name):
        self.events.append(('fixture', name))
        if name not in self.needs:
            raise AssertionError('undeclared fixture ' + name)
        row = dict(self.fixture_row)
        if name == 'launcher':
            return SimpleNamespace(executable='putgd')
        if name == 'history-row':
            return SimpleNamespace(id='image-1', history_id='image-1', row=row, operation_id='op-1')
        if name == 'history_window':
            return {'header_drag_point': [450, 104]}
        if name == 'history_rows':
            return {'image': row, 'category_counts': {'': 5, 'images': 2, 'videos': 1, 'links': 0, 'text+other': 2, 'failed': 1}}
        if name == 'history_pair':
            return {'ids': ['image-1', 'image-2'], 'bytes': 3 * 1024 * 1024}
        if name == 'history_paging':
            return {'total': 60}
        if name == 'history_active_uploads':
            return {'operation_ids': ['op-1', 'op-2']}
        if name == 'history_retry_upload':
            self.operations['op-1']['state'] = 'partial'
        if name == 'history_retry_local':
            self.operations['op-1']['state'] = 'failed'
            self.local = {'status': 'failed', 'path': ''}
        if name == 'history_saved_copy':
            row.update(save=lambda name: ('/tmp/private/copy.png', 0), same=lambda path: None)
        return row

    def state(self):
        counts = {'': 5, 'images': 2, 'videos': 1, 'links': 0, 'text+other': 2}
        total = (counts.get(self.query['category'], 5) if self.query['category'] else self.total)
        if self.query['uploadStatus'] == 'failed':
            total = 1
        rows = min(total, 50)
        if self.query['search']:
            total = rows = len(self.matching(self.query['search']))
        return dict(busy=False, query=copy.deepcopy(self.query), rows=rows, total=total,
                    selectedIds=list(self.selected), selectedRows=len(self.selected), gridMode=self.grid,
                    activeFilters=['Upload state: Uploaded'] if self.query['uploadStatus'] and self.query['uploadStatus'] != 'failed' else [],
                    detailsWanted=self.details_wanted, detailsOpen=self.details, inspectorVisible=self.pane(),
                    canExpandPreview=self.pane(),
                    previewExpanded=self.preview, selectionSummary={'bytes': 3 * 1024 * 1024},
                    activeOperationCount=self.active, cancelAllConfirmation=copy.deepcopy(self.confirmation),
                    savedCopyVisible=self.saved, savedPath='/tmp/private/copy.png', savedCopyFolder=self.folder)

    def pane(self):
        return bool(self.selected) and (self.details if self.grid else self.details_wanted)

    def matching(self, text):
        # The resident's search is a case-insensitive substring of the name;
        # a second, similarly named record shares every short prefix.
        names = {'image-1': self.fixture_row['name'], 'image-2': 'surface-history-image-2.png'}
        return [{'id': i, 'name': n} for i, n in names.items() if text.lower() in n.lower()]

    def detail(self):
        return dict(id='image-1', name=self.fixture_row['name'], bytes=1024 * 1024,
                    records=[{'id': 'image-1'}], local=copy.deepcopy(self.local),
                    remoteStatus=self.remote, uploadStatus=self.upload)

    def view(self, method, params=None):
        self.events.append(('view', method, params))
        if method == 'ui.show':
            if params != {'view': 'history'}:
                raise AssertionError('invalid ui.show params')
            self.minimized = self.closed = False
            return {'shown': 'history'}
        if method != 'ui.history':
            raise AssertionError('unexpected setup mutation: ' + method)
        action = params['action']
        if action == 'clearFilters':
            self.query.update(search='', category='', uploadStatus='', offset=0)
        elif action == 'closePreview':
            self.preview = False
        elif action == 'closeDetails':
            if self.grid:
                self.details = False
            else:
                self.details_wanted = False
        elif action == 'toggleDetails':
            if self.selected and self.grid:
                self.details = not self.details
            else:
                self.details_wanted = not self.details_wanted
        elif action == 'clearSelection':
            self.selected = []
        else:
            raise AssertionError('unexpected setup action: ' + action)
        return self.state()

    def call(self, method, params=None):
        self.events.append(('call', method, params))
        if method == 'ui.history':
            if params != {'action': 'inspect'}:
                raise AssertionError('interaction used resident mutation instead of input')
            return self.state()
        if method == 'ui.viewState':
            return {'state': 'ready'}
        if method == 'history.detail':
            return self.detail()
        if method == 'history.list':
            if set(params) != {'search', 'limit'}:
                raise AssertionError('unexpected history.list query')
            return {'records': self.matching(params['search'])[:params['limit']]}
        if method == 'delete.prepare':
            return {'targets': [{'historyId': 'image-1'}]}
        if method == 'ui.fileDialog':
            if params['action'] != 'inspect':
                raise AssertionError('file chooser mutation')
            return {'open': self.chooser, 'mode': 'save' if self.chooser else None}
        if method == 'operation.cancel':
            return {'cancelled': True}
        if method == 'operation.inspect':
            return copy.deepcopy(self.operations[params['id']])
        if method == 'ui.snapshot':
            return {'build': self.build, 'residentEpoch': 'resident-1'}
        raise AssertionError('unknown production method ' + method)

    def click(self, control, window, button='left', offset=None):
        aliases = {
            'text:More selection actions': 'historySelectionMore', 'text:Advanced original receipt details': 'historyDetails',
            'text:Retry upload': 'retryOperation', 'text:Retry local save': 'retryOperation',
            'text:Next': 'historyNext', 'text:Previous': 'historyPrevious',
            'text:Maximize': 'windowMaximize', 'text:Restore': 'windowMaximize',
            'text:Minimize': 'windowMinimize', 'text:Close window': 'windowClose',
            'text:Clear selection': 'historyClearSelection', 'text:Clear filters': 'historyClearFilters',
            'text:Keep uploading': 'historyKeepUploading', 'text:Cancel 2 uploads': 'historyConfirmCancelAll',
            'text-glob:* more active': 'historyMoreActive', 'text-glob:Cancel this upload:*': 'cancelBannerOperation',
            'text-glob:Cancel all (*)…': 'cancelAllBannerOperations', 'text:Upload state': 'historyAddFilteruploadStatus',
            'text:Save a copy…': 'saveHistoryAsAction', 'text:Close preview': 'closeHistoryPreview',
            'text:Delete from destination…': 'deleteHistoryRemote',
            'text:Show the full deletion preparation': 'deleteConfirmationDetailsExpanded',
            'text:Copy technical details': 'copyDeletionTechnicalDetails',
            'text-glob:Delete * file*': 'confirmActionButton',
            'text:Clear temporary files': 'confirmDiscard', 'text:Clear history records': 'confirmDiscard',
        }
        control = aliases.get(control, control)
        self.events.append(('click', control, window, button))
        self.focused_control = 'historySearch' if control == 'historyList' and self.fault == 'list-cannot-focus' else control
        if control == 'historyCategoryMenu':
            self.category_index = -1
        if control == 'applicationMenu':
            self.menu = 'app'
        elif control == 'text:How capture actions work':
            self.menu = None
            self.help = True
        elif control == 'text:Close':
            self.help = False
        elif control == 'historyGridMode':
            self.grid = True
        elif control == 'historyListMode':
            self.grid = False
            self.details = False
        elif control == 'historyList':
            self.selected = [] if self.fault == 'row-click-no-effect' else ['image-1']
            self.details = self.grid and button == 'left'
        elif control == 'historyClearFilters':
            self.query['uploadStatus'] = ''
            if self.fault == 'clear-drops-search':
                self.query['search'] = ''
        elif control == 'historyPreview' or control == 'expandHistoryPreview':
            self.preview = self.fault != 'preview-no-effect'
        elif control == 'closeHistoryPreview':
            self.preview = False
            self.focused_control = 'historyPreview'
        elif control == 'historyReceiptExpanded':
            self.receipt = not self.receipt
        elif control == 'historyClearSelection':
            self.selected = []
        elif control == 'historyNext':
            self.query['offset'] = 50
        elif control == 'historyPrevious':
            self.query['offset'] = 0
        elif control == 'text:Copy details':
            self.menu = None
            self.clipboard = json.dumps({'records': [{'id': 'wrong' if self.fault == 'wrong-details' else 'image-1'}]})
        elif control == 'saveHistoryAsAction':
            self.chooser = True
        elif control == 'copyHistorySavedPath':
            self.clipboard = '/tmp/private/copy.png'
        elif control == 'showHistorySavedCopy':
            self.folder = {'opened': True}
        elif control == 'dismissHistorySavedCopy':
            self.saved = False
        elif control == 'retryOperation':
            self.operations['op-1']['state'] = 'failed' if self.local['status'] == 'failed' else 'partial' if self.fault == 'upload-partial-result' else 'completed'
            if self.fault == 'retry-new-identity':
                self.operations['op-1']['id'] = 'replacement-operation'
            self.upload = 'uploaded'
            self.local = {'status': 'saved', 'path': '/tmp/private/copy.png'}
        elif control == 'historyMoreActive':
            self.query['uploadStatus'] = 'uploading'
        elif control == 'cancelBannerOperation':
            self.operations['op-1']['state'] = 'cancelled'
            self.active -= 1
        elif control == 'cancelAllBannerOperations':
            self.confirmation = {'open': True, 'operationIds': ['wrong'] if self.fault == 'wrong-cancel-ids' else ['op-1', 'op-2']}
        elif control == 'historyKeepUploading':
            self.confirmation['open'] = False
        elif control == 'historyConfirmCancelAll':
            self.confirmation['open'] = False
            for item in self.operations.values():
                item['state'] = 'cancelled'
            self.active = 0
        elif control == 'deleteHistoryRemote':
            self.question = 'delete'
        elif control == 'copyDeletionTechnicalDetails':
            self.clipboard = json.dumps({'targets': [{'historyId': 'wrong' if self.fault == 'wrong-delete-id' else 'image-1'}]})
        elif control == 'confirmCancel' or control == 'text:Cancel':
            self.question = None
        elif control == 'confirmActionButton':
            self.remote = 'removed'
        elif control == 'text:Clear temporary files…':
            self.question = 'cache'
        elif control == 'text:Clear history records…':
            self.question = 'clear'
        elif control == 'confirmDiscard':
            if self.question == 'clear':
                self.total = 0
        elif control == 'windowMinimize':
            self.minimized = self.fault != 'minimize-no-effect'
        elif control == 'windowClose':
            self.closed = self.fault != 'close-no-effect'
        elif control == 'windowMaximize':
            if self.saved_window:
                self.window, self.saved_window = self.saved_window, None
            else:
                self.saved_window = copy.deepcopy(self.window)
                self.window.update(x=0, y=0, width=1920, height=1080)
        elif control == 'historyAddFilteruploadStatus':
            self.focused_control = 'historyChoiceuploadStatus'
        elif control not in {
            'historySearch', 'historyCategoryMenu', 'historyFiltersExpanded',
            'historyAddFilteruploadStatus', 'historyChoiceuploadStatus', 'historyDetails',
            'historySelectionMore', 'historyInspectorMore', 'historyManagementExpanded',
            'deleteConfirmationDetailsExpanded',
        }:
            raise AssertionError('unexpected control: ' + control)

    def keys(self, *sequence):
        self.events.append(('keys', sequence))
        for key in sequence:
            if key == 'Home':
                # A Qt menu ignores Home, so nothing is chosen there until the first Down.
                if self.focused_control == 'historyList':
                    self.selected = ['image-1']
            elif key == 'Down' and self.focused_control == 'historyCategoryMenu':
                self.category_index += 1
            elif key == 'Return' and self.focused_control == 'historyCategoryMenu' and self.category_index >= 0:
                category = ['', 'images', 'videos', 'links', 'text+other', ''][self.category_index]
                self.query.update(category=category, uploadStatus='failed' if self.category_index == 5 else '')
            elif key == 'Down' and self.focused_control == 'historyChoiceuploadStatus':
                self.query['uploadStatus'] = 'uploaded'
            elif key == 'Backspace' and self.focused_control == 'historySearch':
                self.typed = ''
            elif key == 'Return' and self.focused_control == 'historySearch':
                self.query['search'] = self.typed
            elif key == 'Return' and self.focused_control == 'historyList':
                self.details = self.grid
            elif key == 'Shift+Down':
                self.selected = ['image-1', 'image-2']
            elif key == 'Tab' and self.fault != 'list-cannot-focus':
                self.focused_control = 'historyList'
            elif key == 'Esc':
                self.menu = None
                if self.preview:
                    self.preview = False
                    self.focused_control = 'historyPreview'
                elif self.chooser:
                    self.chooser = False
                else:
                    self.details = False
            elif key == 'Space' and self.focused_control == 'historyPreview':
                self.preview = True
            elif key in ('Menu', 'Shift+F10'):
                self.menu = 'row'
            elif key == 'Ctrl+C' and self.focused_control == 'historyDetails':
                self.clipboard = json.dumps(self.detail())

    def type_text(self, text):
        self.events.append(('type_text', text))
        if text:
            self.typed = text

    def focus(self, window, raise_window=True):
        self.events.append(('focus', window, raise_window))
        if window == 'historySaveDialog' and not self.chooser:
            raise AssertionError('chooser must be visible before binding input')

    def click_accessible(self, query, button='left'):
        raise AssertionError('app children must use the normal guarded window input path')

    def click_at(self, x, y, button='left', head=None):
        if (x, y) == (650, 620):
            name = self.pending_button
            return self.click(('text-glob:' if '*' in name else 'text:') + name, self.pending_button_window, button)
        if (x, y) == (720, 220):
            self.events.append(('delegate', copy.deepcopy(self.last_delegate_query)))
            return self.click('historyList', 'history', button)
        if (x, y) == (1250, 270):
            return self.click('historyClearFilters', 'history', button)
        if (x, y) == (1220, 220):
            return self.click('historyChoiceuploadStatus', 'history', button)
        if (x, y) in ((1220, 420), (1320, 420)):
            return self.click('historyPreview' if x == 1220 else 'expandHistoryPreview', 'history', button)
        self.events.append(('click', 'header', 'history', button))
        self.menu = 'header'

    def accessible(self, query):
        if query.get('role') == 'push button' and query.get('name') in ('Cancel', 'Keep uploading', 'Cancel 2 uploads', 'Delete * file*', 'Clear temporary files', 'Clear history records', 'Maximize', 'Restore', 'Minimize', 'Close window'):
            if query.get('pid') != 123 or not query.get('owned') or not query.get('within'):
                raise AssertionError('confirmation input must constrain native owner and dialog bounds')
            self.pending_button = query['name']
            self.pending_button_window = 'history' if query['name'] in ('Maximize', 'Restore', 'Minimize', 'Close window') else 'historyCancelAllConfirmation' if query['name'] in ('Keep uploading', 'Cancel 2 uploads') else 'historyConfirmAction'
            return [{'rect': [600, 600, 100, 40]}]
        if query.get('name') == 'Failed uploads':
            return [{'name': 'Failed uploads'}] if self.focused_control == 'historyCategoryMenu' else []
        if query.get('name') == 'Clear filters' and query.get('role') == 'push button':
            return [{'name': 'Clear filters', 'rect': [1200, 250, 100, 40]}]
        if query.get('name') == 'History items and upload activity':
            if query.get('states', {}).get('focused') and self.focused_control != 'historyList':
                return []
            return [{'name': query['name'], 'rect': [320, 200, 800, 650], 'pid': 123, 'states': {'focused': self.focused_control == 'historyList'}}]
        if query.get('role') == 'list item':
            if not query.get('owned') or query.get('pid') != 123 or query.get('within') != [320, 200, 800, 650]:
                raise AssertionError('row input requires the owned live list bounds')
            self.last_delegate_query = query
            return [{'rect': [320, 200, 800, 40], 'states': {'focused': self.focused_control == 'historyList'}}]
        if query.get('name') == 'Upload state' and query.get('role') == 'combo box':
            return [{'rect': [1200, 200, 40, 40]}]
        if query.get('name') in ('Advanced original receipt details', 'Delete from destination…',
                                 'Show advanced receipt details') and 'within' in query:
            # As the probe does: a node matches 'within' only by its centre.
            x, y, w, h = query['within']
            return [n for n in self.accessible({k: v for k, v in query.items() if k != 'within'})
                    if n.get('rect') and x <= n['rect'][0] + n['rect'][2] / 2 < x + w
                    and y <= n['rect'][1] + n['rect'][3] / 2 < y + h]
        if query.get('name') == 'Advanced original receipt details' and self.receipt:
            return [{'name': query['name'], 'rect': [1250, self.receipt_top, 340, 180]}]
        if query.get('name') == 'Delete from destination…' and query.get('role') == 'push button':
            # The pane's last control; scrolling to the end leaves it in place.
            return [{'name': query['name'], 'rect': [1250, max(self.receipt_top, 640) + 200, 200, 36]}]
        if query.get('name') == 'Show advanced receipt details':
            return [{'name': query['name'], 'rect': [1250, self.receipt_top - 40, 160, 30]}]
        if query.get('name') == 'Expand preview':
            if query.get('states') not in ({'focusable': True}, {'focusable': False}):
                raise AssertionError('image and glyph share their button role')
            return [{'rect': [1200 if query['states']['focusable'] else 1300, 400, 40, 40]}] if self.pane() else []
        if query.get('role') == 'menu item':
            return [{'name': n} for n in ({'How capture actions work', 'Check for updates', 'About put.gd', 'Quit put.gd'} if self.menu == 'app' else {'Minimize', 'Maximize', 'Close'} if self.menu == 'header' else {'Copy details'} if self.menu == 'row' else set())]
        if query.get('name') == 'How capture actions work':
            return [{'name': 'How capture actions work'}] if self.help else []
        if query.get('role') == 'page tab':
            return [{'name': query['name'], 'states': {'selected': query['name'] == 'History'}}]
        if query.get('name') == 'Help':
            return [{'name': 'Help'}] if self.help else []
        if 'within' in query:
            return [{'name': 'Application menu', 'role': 'push button',
                     'rect': [self.window['x'] + 5, self.window['y'] + 5, 24, 28]},
                    {'name': 'Navigation', 'role': 'page tab list',
                     'rect': [self.window['x'] + 450, self.window['y'] + 5, 300, 28]}]
        if query['name'].startswith('Total'):
            # The multi-selection summary lives in the details pane.
            return [{'name': 'Total size: 3 MB'}] if self.pane() and len(self.selected) > 1 else []
        return [{'name': 'Size: 1 MB · 640×320'}]

    def scroll(self, x, y, clicks, head=None, search=False):
        self.events.append(('scroll', x, y, clicks))
        # The pane's scroll range ends with the receipt inside it.
        self.receipt_top += 120 * clicks
        if self.fault != 'receipt-keeps-moving':
            self.receipt_top = max(self.receipt_top, 640)

    def clipboard_text(self, *, expected_json=None):
        return self.clipboard

    def windows(self, query=None):
        if self.closed or (self.minimized and not (query or {}).get('include_hidden')):
            return []
        return [{'title': 'put.gd', 'states': {'minimized': self.minimized}}]

    def geometry(self, window):
        return copy.deepcopy(self.window)

    def drag(self, start, end, button='left', steps=12):
        self.events.append(('drag', start, end))
        dx, dy = end[0] - start[0], end[1] - start[1]
        if start[1] < self.window['y'] + 48:
            self.window['x'] += dx
            self.window['y'] += dy
        else:
            self.window['width'] = max(1060, self.window['width'] + dx)
            self.window['height'] = max(680, self.window['height'] + dy)

    def shell(self, script, timeout=60, cleanup=False):
        import shlex
        args = shlex.split(script)
        self.assert_launcher_args(args)
        self.events.append(('shell', script))
        if args[1] in ('--history', '--activity'):
            self.closed = self.minimized = False
        value = json.dumps(self.build) if args[1] == '--version-json' else 'putgd 26.1029.42-nightly\n' if args[1] == '--version' else ''
        return {'returncode': 0, 'stdout': value, 'stderr': ''}

    def assert_launcher_args(self, args):
        if len(args) != 2 or args[0] != 'putgd' or args[1] not in ('--version', '--version-json', '--history', '--activity'):
            raise AssertionError('nonliteral launcher command')

    def cli(self, *args, timeout=60):
        self.events.append(('cli', args))
        value = self.build if args[0] == '--version-json' else {}
        return {'returncode': 0, 'stdout': ('putgd-cli 26.1029.42-nightly\n' if self.fault == 'launcher-routed-to-client' else 'putgd 26.1029.42-nightly\n') if args[0] == '--version' else json.dumps(value), 'stderr': ''}

    def mcp(self, tool, arguments=None):
        self.events.append(('mcp', tool, arguments))
        return {'ok': True, 'result': {'capabilities': {}, 'diagnostics': {}, 'configuration': {}} if tool == 'inspect' else {'state': 'ready'}}

    def wait(self, predicate, what, timeout=10, interval=.2):
        for _ in range(3):
            result = predicate()
            if result:
                return result
        raise RecipeFailed(what)

    def frame(self, label, window=None, reference=None):
        self.frames.append((label, window, reference))
        return Frame(label, label + '.png', window, reference)

    def review(self, reason):
        self.reviews.append(reason)

    def note(self, text):
        self.events.append(('note', text))


class HistoryRecipeTests(unittest.TestCase):
    def test_refused_window_inventory_never_counts_as_absence(self):
        ctx = FakeContext()
        def windows(query):
            raise RecipeBlocked('accessibility walk incomplete: Message recipient disconnected from message bus without replying')
        ctx.windows = windows
        with self.assertRaises(RecipeBlocked):
            history._main_windows(ctx)


    def test_wrong_row_menu_receipt_fails(self):
        with self.assertRaisesRegex(RecipeFailed, 'selected receipt'):
            history.key_menu(FakeContext(('history-row',), fault='wrong-details'))

    def test_retry_replacing_operation_identity_fails(self):
        ctx = FakeContext(('history_retry_upload', 'history_retry_local'), fault='retry-new-identity')
        with self.assertRaisesRegex(RecipeFailed, 'preserves operation identity'):
            history.retry_upload(ctx)

    def test_wrong_cancel_identity_never_confirms(self):
        ctx = FakeContext(('history_active_uploads',), fault='wrong-cancel-ids')
        with self.assertRaisesRegex(RecipeFailed, 'exact active identities'):
            history.cancel_all(ctx)
        self.assertNotIn('historyConfirmCancelAll', [e[1] for e in ctx.events if e[0] == 'click'])
        self.assertTrue(all(op['state'] == 'running' for op in ctx.operations.values()))

    def test_the_deletion_check_has_time_for_its_two_questions(self):
        """Budgie, 2026-12-23: the first question alone took the 120 seconds. NixOS needed 107 for both."""
        found = [r for r in REGISTRY if r.function is history.delete_remote]
        self.assertEqual([r.timeout >= 300 for r in found], [True])

    def test_wrong_deletion_identity_never_confirms(self):
        ctx = FakeContext(('history_delete',), fault='wrong-delete-id')
        with self.assertRaisesRegex(RecipeFailed, 'exact fixture identity'):
            history.delete_remote(ctx)
        self.assertNotIn('confirmActionButton', [e[1] for e in ctx.events if e[0] == 'click'])
        self.assertEqual(ctx.remote, 'present')


    def test_failed_envelope_is_never_treated_as_result(self):
        with self.assertRaisesRegex(AssertionError, 'fixture_missing'):
            history._result({'ok': False, 'error': {'code': 'fixture_missing'}, 'result': {}})


class RetryPreview(unittest.TestCase):
    """Budgie, 2026-12-23: put.gd had loaded the picture by itself before the driver had found the button, and again while it looked at what was under the pointer."""
    def steps(self, red=False, states=()):
        states, did = iter([*states, {'canRetryPreview': True, 'previewExpanded': False}, {'canRetryPreview': False, 'previewExpanded': False}]), []

        def blocked(words):
            raise RecipeBlocked(words)
        ctx = SimpleNamespace(red=red, blocked=blocked, expect=lambda right, words: self.assertTrue(right, words), focus=lambda *_, **__: did.append('focus'),
                              shell=lambda script: did.append(script.split()[0]) or {'returncode': 0}, hover=lambda x, y, head: did.append('aims'),
                              _pointer_click=lambda x, y, button, head, guarded: did.append((x, y, head) if guarded else 'looks again'))
        with patch.object(history, '_window_node', lambda *_: did.append('found') or ({'head': 0}, {}, (7, 9))), \
                patch.object(history, '_state', lambda ctx: next(states)), patch.object(history.time, 'sleep'), \
                patch.object(history.in_turn, 'act', lambda ctx, do, seen, **_: (did.append('looks') if red else None, do(), seen())):
            try:
                history._retried(ctx, '/tmp/a.png', lambda: did.append('shown'), [])
            except RecipeBlocked as error:
                did.append(str(error))
        return did

    def test_the_button_is_found_before_the_picture_can_be_read_again(self):
        self.assertEqual(self.steps(), ['found', 'focus', 'aims', 'mv', (7, 9, 0), 'shown'])
        self.assertEqual(self.steps(red=True), ['found', 'focus', 'aims', 'mv', 'looks', (7, 9, 0), 'shown'])

    def test_a_picture_that_came_by_itself_does_not_count(self):
        itself = 'put.gd showed the picture by itself before Retry preview was pressed'
        self.assertEqual(self.steps(states=[{'canRetryPreview': False}]), ['found', 'focus', 'aims', 'mv', itself])
        came = [{'canRetryPreview': True}, {'previewExpanded': True}]
        self.assertEqual(self.steps(states=came), ['found', 'focus', 'aims', 'mv', (7, 9, 0), itself])


class SavedCopyStrip(unittest.TestCase):
    """put.gd takes the strip away after 10 seconds. The button on it never gets a place here, so the pointer can't hold it."""
    def outcome(self, closes_after):
        now, saves = [0.0], []

        def save(name):
            saves.append(now[0])
            return '/tmp/a.png', now[0]

        def accessible(query):
            now[0] += .3
            return []

        def wait(ready, words, timeout=10.0):
            end = now[0] + timeout
            while not (value := ready()):
                if now[0] >= end:
                    raise RecipeFailed(words)
                now[0] += .2
            return value

        def expect(right, words):
            if not right:
                raise RecipeFailed(words)

        def blocked(words, issue=None):
            raise RecipeBlocked(words, issue)
        ctx = SimpleNamespace(red=False, profile={}, accessible=accessible, wait=wait, expect=expect, blocked=blocked)
        with patch.object(history, '_row', lambda *_: {'save': save, 'same': Mock()}), patch.object(history, '_hover_history_node'), \
                patch.object(history, '_wait_window', lambda *_: dict(x=0, y=0, width=900, height=600, pid=1)), \
                patch.object(history, '_state', lambda ctx: {'savedCopyVisible': now[0] - saves[-1] < closes_after, 'savedPath': '/tmp/a.png'}), \
                patch.object(history, 'time', SimpleNamespace(monotonic=lambda: now[0], sleep=lambda seconds: None)):
            try:
                history.saved_copy_strip(ctx)
            except (RecipeFailed, RecipeBlocked) as error:
                return type(error), str(error), len(saves)

    def test_a_strip_that_goes_too_early_fails(self):
        self.assertEqual(self.outcome(4), (RecipeFailed, 'known completed saved copy', 1))

    def test_a_strip_that_goes_on_time_before_the_pointer_is_there_is_no_fault(self):
        self.assertEqual(self.outcome(10), (RecipeBlocked, 'the strip was gone three times before the pointer got there', 3))


class MaximizeOnHyprland(unittest.TestCase):
    """A lone tile can't get larger, and Omarchy ignores Maximize from every app (2026-12-23)."""
    OMARCHY = '-- See the wiki\n\no.window(".*", { suppress_event = "maximize" })\n'

    def ctx(self, config, desktop='omarchy-hyprland-wayland', kind='hyprctl'):
        self.size, self.did, self.notes = [1900, 1030], [], []

        def blocked(words):
            raise RecipeBlocked(words)

        def wait(ready, words, timeout=10):
            if not (value := ready()):
                raise RecipeFailed(words)
            return value

        def shell(command):
            if 'suppress' in command or '/hypr/' in command:
                return {'stdout': config}
            self.did.append('floats' if 'float' in command else 'resized')
            self.size[:] = [1440, 880]
            return {'returncode': 0, 'stdout': 'ok'}
        return SimpleNamespace(profile={'desktop': desktop, 'compositor': {'kind': kind}}, shell=shell, blocked=blocked, wait=wait, note=self.notes.append,
                               break_here=lambda: None, call=lambda *_: None, expect=lambda ok, words: self.assertTrue(ok, words),
                               geometry=lambda _: {'window_id': '0x1', 'width': self.size[0], 'height': self.size[1]})

    def maximize(self, ctx):
        def click(_ctx, query):
            self.did.append(query['name'])
            self.size[:] = [1440, 880] if self.size[0] > 1440 else [1900, 1030]
        with patch.multiple(history, _row=lambda _: None, _all_window_buttons=lambda _: contextlib.nullcontext(), _window_buttons_ready=lambda _: None,
                            _frame=lambda *_: None, _click_history_node=click):
            history.maximize(ctx)

    def test_the_window_floats_before_it_is_maximized(self):
        self.maximize(self.ctx('', desktop='nixos-hyprland-wayland'))
        self.assertEqual(self.did, ['floats', 'resized', 'Maximize', 'Maximize'])

    def test_a_desktop_that_ignores_maximize_is_no_fault_of_put_gd(self):
        with self.assertRaisesRegex(RecipeBlocked, 'for any app'):
            self.maximize(self.ctx(self.OMARCHY))
        self.assertNotIn('Maximize', self.did)
        self.assertEqual(self.notes, ['Hyprland is told here to ignore Maximize from every app'])

    def menu(self, config, desktop, red=False):
        ctx, there = self.ctx(config, desktop=desktop), [True]
        ctx.frame = lambda label: None

        def view(*_):
            there[0] = True
            self.did.append('opened again')

        def entry(_ctx, name):
            self.did.append(name)
            if name == 'Close':
                there[0] = False
            else:
                self.size[:] = [1440, 880] if self.size[0] > 1440 else [1900, 1030]
        ctx.view, ctx.break_here = view, lambda: red and history._menu_undone(ctx)
        with patch.multiple(history, _row=lambda _: None, _window_buttons_ready=lambda _: None, _frame=lambda *_: None, _header_menu=entry,
                            _wait_window=lambda *_: None, _main_windows=lambda _: there[0]), patch.object(history.time, 'sleep'):
            history.header_context_menu(ctx)
        return self.did

    def test_the_header_menu_is_tested_without_maximize_where_the_desktop_ignores_it(self):
        self.assertEqual(self.menu('', 'nixos-hyprland-wayland'), ['floats', 'resized', 'Maximize', 'Maximize', 'Close', 'opened again'])
        self.assertEqual(self.menu(self.OMARCHY, 'omarchy-hyprland-wayland'), ['floats', 'resized', 'Close', 'opened again'])
        self.assertIn('Maximize and Restore were not tried', self.notes)
        with self.assertRaisesRegex(RecipeFailed, 'Maximize enlarges the window'):
            self.menu('', 'nixos-hyprland-wayland', red=True)
        with self.assertRaisesRegex(RecipeFailed, 'Close closes the window'):
            self.menu(self.OMARCHY, 'omarchy-hyprland-wayland', red=True)

    def drag(self, config, desktop):
        ctx = self.ctx(config, desktop=desktop)
        shell, box = ctx.shell, {'window_id': '0x1', 'x': 100, 'y': 50, 'width': 1900, 'height': 1030}

        def command(words):
            reply = shell(words)
            box.update(width=self.size[0], height=self.size[1])
            return reply

        def drag(begin, end):
            self.did.append('drag')
            box.update(x=box['x'] + end[0] - begin[0], y=box['y'] + end[1] - begin[1])

        def double_click(x, y):
            self.did.append('double click')
            large = box['width'] > 1440
            box.update(width=1440 if large else 1900, height=880 if large else 1030)
        ctx.shell, ctx.drag, ctx.double_click_at, ctx.geometry = command, drag, double_click, lambda _: dict(box)
        with patch.multiple(history, _row=lambda _: None, _frame=lambda *_: None, _header_point=lambda _, box: (box['x'] + 9, box['y'] + 9)), \
                patch.object(history.time, 'sleep'):
            history.header_drag(ctx)
        return self.did

    def test_the_header_is_dragged_off_its_tile_and_double_clicked_only_where_that_maximizes(self):
        self.assertEqual(self.drag('', 'nixos-hyprland-wayland'), ['floats', 'resized', 'drag', 'drag', 'double click', 'double click'])
        self.assertEqual(self.drag(self.OMARCHY, 'omarchy-hyprland-wayland'), ['floats', 'resized', 'drag', 'drag'])

    def dragged_home(self, places, kind='hyprctl'):
        """The window stood at 240,82 and the first drag took it to 303,129. PLACES: where each further drag leaves it."""
        now, places = {'x': 303, 'y': 129, 'width': 1440, 'height': 880}, iter(places)
        ctx = self.ctx('', kind=kind)
        ctx.geometry, ctx.review = lambda _: dict(now), self.notes.append
        with patch.object(history.time, 'sleep'):
            return history._dragged_home(ctx, dict(now, x=240, y=82), dict(now), lambda: now.update(zip(('x', 'y'), next(places))))

    def test_the_second_drag_does_not_begin_where_the_pointer_is(self):
        """Hyprland gives the pointer back to a window that was dragged with its next movement only (#3628)."""
        ways, box = [], {'pid': 1, 'x': 100, 'y': 50, 'width': 1440, 'height': 880}

        def drag(begin, end):
            stood = not ways or ways[-1][1] != begin        # without a movement the press reaches no window
            ways.append((begin, end))
            if stood:
                box.update(x=box['x'] + end[0] - begin[0], y=box['y'] + end[1] - begin[1])
        ctx = self.ctx(self.OMARCHY)
        ctx.drag, ctx.geometry = drag, lambda _: dict(box)
        with patch.multiple(history, _row=lambda _: None, _off_its_tile=lambda _: None, _frame=lambda *_: None, _header_point=lambda _, box: (box['x'] + 9, box['y'] + 9)):
            history.header_drag(ctx)
            self.assertEqual((len(ways), box['x'], box['y']), (2, 100, 50))
            # The red run takes it back too, and must not miss for that reason.
            ways.clear()
            ctx.break_here = lambda: history._dragged_back(ctx)
            with self.assertRaisesRegex(RecipeFailed, 'real header drag moves window'):
                history.header_drag(ctx)
            self.assertEqual((len(ways), box['x'], box['y']), (2, 100, 50))

    def test_only_budgie_may_lose_the_pixels_that_its_compositor_cuts_off(self):
        self.assertEqual(self.dragged_home([(240, 82)])['x'], 240)
        found = self.dragged_home([(239, 81)], 'toplevel-pixels')
        self.assertEqual((found['x'], found['y']), (239, 81))       # what the double clicks after it are compared with
        self.dragged_home([(238, 80)], 'toplevel-pixels')
        for kind, place in (('hyprctl', (239, 82)), ('toplevel-pixels', (237, 82)), ('toplevel-pixels', (241, 82)), ('toplevel-pixels', (240, 83))):
            with self.subTest(kind=kind, place=place), self.assertRaisesRegex(RecipeFailed, 'restores original rectangle'):
                self.dragged_home([place], kind)

    def test_a_window_that_a_second_drag_does_not_move_fails_and_says_what_a_third_one_does(self):
        # Omarchy, 2026-12-23
        with self.assertRaisesRegex(RecipeFailed, 'restores original rectangle'):
            self.dragged_home([(303, 129), (240, 82)])
        self.assertEqual(self.notes, ['the window was at 240,82 1440x880, the first drag took it to 303,129 1440x880, the second to 303,129 1440x880',
                                      'a third drag took it to 240,82 1440x880'])

    def test_only_a_rule_that_is_in_force_counts(self):
        example = 'hl.window_rule({\n    match = { class = ".*" },\n    suppress_event = "%s",\n})\n'
        for config, kind, ignored in ((self.OMARCHY, 'hyprctl', True), (example % 'maximize', 'hyprctl', True), (example % 'fullscreen maximize', 'hyprctl', True),
                                      (example % 'fullscreen', 'hyprctl', False), ('  -- ' + self.OMARCHY.splitlines()[2], 'hyprctl', False), (self.OMARCHY, 'kwin', False),
                                      # for one app only, or for some windows of every app
                                      (self.OMARCHY.replace('.*', 'steam'), 'hyprctl', False), ((example % 'maximize').replace('.*', 'steam'), 'hyprctl', False),
                                      ((example % 'maximize').replace('".*"', '".*", floating = true'), 'hyprctl', False),
                                      # the rule for every app says something else, and the next one is for one app
                                      ('o.window(".*", { opacity = 1 })\n' + self.OMARCHY.replace('.*', 'steam'), 'hyprctl', False),
                                      # only a comment says so
                                      ('o.window(".*", { opacity = 1 }) -- not suppress_event = "maximize"\n', 'hyprctl', False),
                                      ('--[[\n' + self.OMARCHY + ']]\n', 'hyprctl', False), ('o.bind("Print", "x --y")\n' + self.OMARCHY, 'hyprctl', True)):
            self.assertEqual(history._ignores_maximize(self.ctx(config, kind=kind)), ignored, (config, kind))


class CloseAfterMoving(unittest.TestCase):
    """Omarchy, 2026-12-23: a click on Close did nothing where the window had opened under a pointer that stood still (#3443)."""
    def note(self, open_after, click=None):
        did, notes = [], []
        ctx = SimpleNamespace(profile={}, frame=did.append, note=notes.append, hover=lambda x, y, head: did.append((x, y)),
                              click_at=click or (lambda x, y, head: did.append('click')))
        with patch.object(history, '_window_node', lambda *_: ({'head': 0}, {}, (900, 40))), patch.object(history.time, 'sleep'), \
                patch.object(history, '_main_windows', lambda ctx: open_after):
            history._close_after_moving(ctx)
        return did, notes

    def test_it_says_whether_a_click_works_once_the_pointer_has_moved(self):
        did, notes = self.note([])
        self.assertEqual(did, [(740, 160), 'pointer-away', (900, 40), 'pointer-back', 'click'])
        self.assertIn('closed the window', notes[0])
        self.assertIn('did nothing', self.note(['a window'])[1][0])

    def without_animations(self, had={'bool': True}, takes='ok', click=None, open_after=()):
        did, notes = [], []

        def shell(command, cleanup=False):
            if 'getoption' in command:
                return {'stdout': json.dumps(had)}
            did.append(('on' if 'enabled = true' in command else 'off') + (' at any time' if cleanup else ''))
            return {'stdout': takes + '\n'}
        ctx = SimpleNamespace(profile={'compositor': {'kind': 'hyprctl'}}, frame=did.append, note=notes.append, hover=lambda x, y, head: None, shell=shell,
                              click_at=lambda x, y, head: click() if click and 'opened' in did else did.append((x, y)))
        with patch.object(history, '_window_node', lambda *_: ({'head': 0}, {}, (900, 40))), patch.object(history.time, 'sleep'), \
                patch.object(history, '_main_windows', lambda ctx: open_after if 'opened' in did else []), \
                patch.object(history, '_wait_window', lambda *_: did.append('opened')), patch.object(history, '_launcher', lambda ctx, flag: did.append(flag)):
            history._close_after_moving(ctx)
        return did[3:], notes[1:]

    def test_on_hyprland_it_asks_whether_the_moving_window_is_the_cause(self):
        did, notes = self.without_animations()
        self.assertEqual(did, ['off', '--history', 'opened', 'open-without-animations', (900, 40), 'on at any time'])
        self.assertIn('closed the window', notes[0])
        self.assertIn('did nothing', self.without_animations(open_after=['a window'])[1][0])

    def test_the_second_question_has_its_own_time(self):
        """Each question has 20 s, and a slow guest needs most of the first ones."""
        asked = []

        @contextlib.contextmanager
        def question(ctx, what, seconds):
            asked.append('asks')
            yield
            asked.append('done')
        with patch.object(history, 'beside_the_failure', question):
            self.without_animations()
        self.assertEqual(asked, ['asks', 'done'] * 2)

    def test_animations_come_back_whatever_happens_and_are_left_alone_where_there_are_none(self):
        did, notes = self.without_animations(click=Mock(side_effect=RecipeBlocked('covered')))
        self.assertEqual((did[-1], notes), ('on at any time', ['whether a click on Close works without animations is not known: RecipeBlocked']))
        self.assertEqual(self.without_animations(had={'int': 0}), ([], ['Hyprland had no animations']))
        self.assertEqual(self.without_animations(takes='error')[0], ['off', 'on at any time'])

    def test_a_click_that_is_refused_does_not_hide_the_failure(self):
        def refused(x, y, head):
            raise RecipeBlocked('covered')
        self.assertEqual(self.note([], refused)[1], ['whether a click on Close works after the pointer has moved is not known: RecipeBlocked'])


if __name__ == '__main__':
    unittest.main()
