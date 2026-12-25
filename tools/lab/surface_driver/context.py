"""Production Context: real desktop input, resident assertions and saved evidence."""
import contextlib
import dataclasses
import json
from pathlib import Path
import re
import shlex
import sys
import time
from tools.lab import lab
from .api import Context, DriverFailed, Frame, RecipeBlocked, RecipeFailed, Stopped, beside_the_failure
from .catalog import Catalog, compare, image_modules
from .critical import armed, critical, entry
from .profiles import merge
from .target import input_release, probe_limits, qcodes
from .receipts import Evidence
from .redact import Sensitive, SECRET_FIELD, URL, patterns, rect

# Seconds; a cleanup call's own budget may not grow past this.
CLEANUP_TIMEOUT_CAP = 600
# Every desktop's own limit is 400 ms. Two clicks further apart are two clicks, whatever the app does with them.
DOUBLE_CLICK_SECONDS = .4
# How long a check of the map suite asks again while put.gd is still starting, and what is worth a remark.
STARTING_SECONDS, STARTING_LONG = 60, 20
DISPLAY_READ_FAILED = 'the display could not be read'
RECORDING_CLEANUP_METHODS = frozenset(('recording.capabilities', 'recording.cancel'))


from .fixtures import Fixture, FixtureManager

# SQLite's own code behind a history_io, read before cleanup removes the private log: put.gd's answer only says that
# the database failed (albums.one_private_item, Linux Mint, 2026-12-23). Codes and times leave the target, no text.
DATABASE_CODES = r'''import glob,json,os,re
rows=[]
for path in glob.glob(os.environ['XDG_STATE_HOME']+'/putgd/logs/*.jsonl'):
 for line in open(path,errors='replace'):
  try:
   r=json.loads(line);code=str(r['fields']['sqliteCode'])
   if r['message']=='The History database reported an error' and re.fullmatch('[0-9]{1,5}',code):rows.append([str(r['time'])[:24],int(code)])
  except (ValueError,KeyError,TypeError):continue
print(json.dumps(sorted(rows)[-4:]))
'''


class DriverContext(Context):
    def __init__(self, target, environment, profile, catalog, out):
        self.target, self.environment, self.profile = target, environment, profile
        for key in ('desktop','host','placement','package','destination'):
            setattr(self,key,environment[key])
        # Live destinations are admitted here, before any evidence can exist,
        # whatever drives the context (run.main, a lane script, a test).
        self._live_admitted = False
        if self.destination != 'local':
            from .gate import LiveEvidenceRefused
            blockers = self.live_gate(environment.get('placement'), catalog, environment.get('build'),
                                      bool(getattr(target, 'physical', None)), target=target,
                                      details=environment.get('placement_details'))
            if blockers:
                raise LiveEvidenceRefused('live destination '+str(self.destination)+' blocked by secret-safe evidence: '
                                          +', '.join(blockers))
            self._live_admitted = True
        self.catalog, self.out = Catalog(catalog,profile), Path(out)
        self.profile = dict(profile, guest=environment.get('guest'))
        # Tier 1's recipes (outcomes*) read the profile as it is, every other one with its map_checks over it.
        own = self.profile.pop('map_checks', {})
        self._tier1_policy = {key: self.profile.get(key, {}) for key in own}
        self._map_policy = {key: merge(self._tier1_policy[key], value) for key, value in own.items()}
        self._fixtures = {}
        self._captures = {}
        self._current_window = None
        self._ids = {}
        self._screen_dimensions = {}
        self._input_head = 0
        self._held_codes = []
        self._input_poisoned = False
        # A press dispatched (or possibly dispatched) without a confirmed
        # release. Set before the press goes out, cleared after the release, so
        # no interruption between them can leave input usable.
        self._press_open = False
        self._popup = None
        self._click_count = 1

        self.evidence = Evidence(self.out)
        self._shell = None
        self.red = self.broken = False
        self.begin(None)

    def begin(self, recipe):
        if self._press_open or self._held_codes:
            self._input_poisoned = True  # An earlier recipe's release never completed.
        self.recipe, self.broken, self.proved = recipe, False, []
        self._missed = self._told = None   # what selectors._in_turn left out, in the check before this one
        for kept in ('_left_out', '_slip', '_tray_other_colours', '_tray_by_pixels', '_tray_drawn', '_tray_rows_drawn', '_tray_pattern', '_file_limit'):
            self.__dict__.pop(kept, None)   # and what else it noted about its own run
        self.profile.update(self._tier1_policy if recipe is None or recipe.name.startswith('outcomes') else self._map_policy)
        self._current_window, self._popup, self._input_head = None, None, 0
        self._recording_bar_before = None
        self._history_display_pid = None
        self.frames, self.notes, self.reviews = [], [], []
        self._noted_ids=set()
        self._notifications_since = time.time()
        self._deadline = time.monotonic() + (recipe.timeout if recipe else 120)
        self._recipe_ends = self._deadline if recipe else None

    def _check_time(self):
        if time.monotonic() > self._deadline:
            raise self._time_is_over('recipe deadline exceeded')

    def _time_is_over(self, words):
        """Stopped when the recipe's own time is over: that ends it, and nothing in it may make another answer of that. A shorter limit
        inside it (beside_the_failure, fixtures/media.py) and the time that a clean-up gets for itself set another _deadline."""
        return (Stopped if self._deadline == self._recipe_ends else DriverFailed)(words)

    def _stop_if_over(self, during, error=None):
        """After a question: the recipe's own time may have run out meanwhile, and then no answer, and no missing one, counts."""
        if self._deadline == self._recipe_ends and time.monotonic() >= self._deadline:
            raise self._time_is_over('recipe deadline exceeded during '+during+(': '+error.reason if error else '')) from error

    def before_recording(self):
        """Note which windows there are. A check that sends recording.prepare by another way than call asks for this first."""
        if self.profile.get('compositor', {}).get('kind') == 'kwin-script':
            # Layer-shell has no caption. Its bar may only be associated with
            # an owned helper surface absent immediately before this prepare.
            self._recording_bar_before = None
            self._recording_bar_before = [w['id'] for w in self._probe(
                'compositor_windows', {'compositor': self.profile['compositor']})['windows']]

    def call(self, method, params=None, *, cleanup=False):
        if cleanup:
            if method not in RECORDING_CLEANUP_METHODS:
                raise RecipeBlocked('resident cleanup is limited to recording inspection/cancellation')
        else:
            self._check_time()
        if method == 'recording.prepare':
            self.before_recording()
        asked=time.monotonic()
        deadline=asked+15
        if not cleanup:
            deadline=min(self._deadline,deadline)
        # Tier 1's own recipes (outcomes*) keep their short answer.
        patient=not cleanup and self.recipe is not None and not self.recipe.name.startswith('outcomes')
        starting=False
        while True:
            options = {'cleanup': True, 'timeout': 15} if cleanup else {}
            response=self.cli(method,json.dumps(params or {}),**options)
            try:
                envelope=json.loads(response['stdout'])
            except ValueError as error:
                raise RecipeBlocked('production CLI returned no JSON envelope') from error
            if envelope.get('ok'):
                result=envelope['result']
                if starting:
                    took=time.monotonic()-asked
                    self.note('put.gd was still starting: it took %s %.1f s after it was first asked%s' % (
                        method, took, ', which is unusually long' if took > STARTING_LONG else ''))
                self.evidence.redactor.remember(result)
                for field in ('operationId','recordingId','shareOperationId'):
                    identity=result.get(field)
                    if isinstance(identity,str) and re.fullmatch('[A-Za-z0-9_-]{1,128}',identity) and identity not in self._noted_ids:
                        reference = {field: identity}
                        identities = self.environment.setdefault('operation_ids', [])
                        if reference not in identities:
                            identities.append(reference)
                        self.note(field+'='+identity)
                        self._noted_ids.add(identity)
                return result
            code=envelope.get('error',{}).get('code','unknown')
            # "initializing" is put.gd's refusal before anything has begun, whatever was asked: it still reads its
            # saved credentials. So asking again is safe for a request that changes something, too.
            if patient and code=='initializing':
                starting=True
                if time.monotonic()<min(self._deadline,asked+STARTING_SECONDS):
                    time.sleep(.5)
                    continue
                self._stop_if_over(method)
                raise DriverFailed('resident %s: initializing; put.gd had not finished starting %.0f s after it was first asked'
                                   % (method, time.monotonic()-asked))
            # Startup acknowledgement precedes helper construction. Retry only
            # observational commands, never a mutation whose effect is uncertain.
            observational=method.endswith('.inspect') or method in ('ui.viewState','history.list')
            if observational and code in ('editor_starting','initializing') and time.monotonic()<deadline:
                time.sleep(.2)
                continue
            if code in ('editor_starting','initializing') and not cleanup:
                self._stop_if_over(method)
            if code=='history_io' and not cleanup:
                self.note('SQLite reported (time, code): '+self._database_codes())
            raise DriverFailed('resident '+method+': '+code)

    def _database_codes(self):
        """For a note only: the failure being reported stays the failure, whatever happens here."""
        try:
            result=self.shell("python3 - <<'SD_CODES'\n"+DATABASE_CODES+'SD_CODES\n',timeout=10)
            rows=json.loads(result['stdout']) if not result['returncode'] else None
        except Stopped:
            self.note('put.gd answered history_io; the check was over before SQLite\'s code was read')
            raise
        except Exception as error:
            return 'not read, '+type(error).__name__
        if rows is None:
            return 'not read, exit '+str(result['returncode'])
        return ', '.join('%s %d' % (at,code) for at,code in rows) or 'nothing in the log'

    def view(self, method, params=None):
        params = dict(params or {})
        role = {'ui.history':'history','ui.diagnostics':'diagnostics','ui.fileDialog':'fileDialog',
                'editor.view':'editor','recording.review':'review'}.get(method)
        if method == 'ui.history':
            self.call('ui.show',{'view':'history'})
            if 'select' in params:
                params = {'action':'select','ids':[params['select']]}
            params.setdefault('action','inspect')
        elif method in ('editor.view','recording.review','ui.diagnostics'):
            params.setdefault('action','inspect')
        elif method == 'ui.show':
            role = params.get('view','main')
        if role:
            self._current_window = role
            if role != 'history':
                self._history_display_pid = None
        result = self.call(method, params)
        if params.get('id'):
            self._ids[role] = params['id']
        return result

    def _prove(self, what):
        text = self.evidence.redactor.text(what)
        if text not in self.proved:
            self.proved.append(text)

    def wait(self, predicate, what, timeout=10.0, interval=.2, known=None):
        """KNOWN, asked only when the time is up, returns the issue if the failure shows a known fault of put.gd, or None."""
        if timeout < 0 or interval <= 0:
            raise ValueError('wait needs a nonnegative timeout and positive interval')
        deadline = min(self._deadline, time.monotonic()+timeout)
        while True:
            self._check_time()
            value = predicate()
            if value:
                self._prove(what)
                return value
            self._stop_if_over('the wait for '+what)
            if time.monotonic() >= deadline:
                error = RecipeFailed('timeout: '+what)
                error.expected = True
                error.issue = known() if known else None
                raise error
            time.sleep(min(interval,max(0,deadline-time.monotonic())))

    def _single_guest_display(self):
        # lab.py records the resolved launch override in heads. Only a single
        # head without a layout omits that field from the VM state.
        info = getattr(self.target, 'info', None)
        if self.target.physical or not isinstance(info, dict) or not isinstance(info.get('vnc_display'), int):
            return False
        if 'heads' not in info:
            return True
        heads = info['heads']
        return (isinstance(heads, list) and len(heads) == 1
                and isinstance(heads[0], dict) and heads[0].get('head') == 0)

    def _history_on_display(self):
        """Whether History is placed by what the guest's display shows. grim's output can hold older pixels than the window
        (see _with_display): while History's details move, most of what it shows then fits a few pixels beside the window
        (77 was found and 82 was right, Budgie, 2026-12-23)."""
        return (self.profile.get('compositor', {}).get('kind') == 'toplevel-pixels' and self._single_guest_display()
                and len(self.profile.get('screens', [])) <= 1)

    HISTORY_SETTLE = 2.5    # as long as the probe waits for a window that was just shown (MAP_SETTLE)

    def _history_probe(self, name, query):
        """NAME with History placed on the display, never on grim's picture; refused when the display can't be used.

        Each retry needs a new host display AND a new native accessibility walk.
        """
        attempt, settled = 1, time.monotonic()+self.HISTORY_SETTLE
        while True:
            try:
                return self._probe(name, query, history_display=True)
            except RecipeBlocked as error:
                if not error.reason.startswith((name + ': HistoryDisplayMiss: ', DISPLAY_READ_FAILED)):
                    raise
                if attempt >= 3 and time.monotonic() >= settled:
                    if getattr(error, 'pictures', None):
                        with beside_the_failure(self, 'what the window and the display showed when History was not found'):
                            self._keep_history_miss(*error.pictures)
                    raise
                attempt += 1
                time.sleep(.2)

    def _keep_history_miss(self, window, display):
        """Both pictures of the newest miss, as frames of the check. A later miss of the same check takes their place."""
        import base64, lzma, zlib
        from PIL import Image
        if getattr(self, '_frames_withheld', None):
            return
        recipe = self.recipe.name if self.recipe else 'setup'
        for label, size, pixels in (('history-missed-window', window['size'], zlib.decompress(base64.b64decode(window['zlib']))),
                                    ('history-missed-display', display['rect'][2:], lzma.decompress(base64.b64decode(display['xz'])))):
            kept = next((f for f in self.frames if f.label == label), None)
            path = self.out/(kept.path if kept else 'frames/%s/%02d-%s.png' % (recipe, len(self.frames), label))
            self.evidence.frame(Image.frombytes('RGB', tuple(size), pixels), path)
            if not kept:
                self.frames.append(Frame(label, str(path.relative_to(self.out)), None, None))

    def _probe(self, name, query, *, history_display=False, history_unplaced=None):
        self._check_time()
        compositor = self.profile.get('compositor')
        if compositor and self.profile.get('session') == 'wayland' and name in ('accessible','geometry','control','foreground','windows','resize','raise_toplevel'):
            # Wayland AT-SPI extents are window-relative: the compositor witness
            # places them on the desktop and answers focus/hit-tests.
            before = getattr(self, '_recording_bar_before', None)
            if compositor.get('kind') == 'kwin-script' and before is not None:
                compositor = dict(compositor, recording_bar_before=before)
            query = dict(query, compositor=compositor)
        witness = query.get('compositor') or {}
        if witness.get('kind') in ('wayland-toplevels', 'toplevel-pixels') and 'witness_source' not in witness:
            # The probe runs from shipped source with no file of its own; send the witness it imports (review #1275).
            query = dict(query, compositor=dict(witness, witness_source=(Path(__file__).resolve().parents[1]/'wayland_toplevels.py').read_text()))
        if query.get('display') and len(json.dumps({'probe': name, 'query': query}))+1 > self.PROBE_REQUEST_BYTES:
            # The whole request is capped, not only the display crop: send it without the crop (grim).
            self.note('display crop dropped: the '+name+' request would exceed 1 MiB')
            query = {k: v for k, v in query.items() if k != 'display'}
        if history_unplaced:
            query = dict(query, compositor=dict(query['compositor'], history_unplaced=history_unplaced))
        if history_display:
            # One fresh, uncropped display per walk. Never carry pixels into the next probe, and never let grim stand in for them.
            display = self._display_snapshot()
            if isinstance(display, str):
                raise RecipeBlocked(display)
            query = dict(query, compositor=dict(query['compositor'], history_display=display))
            size = len(json.dumps({'probe': name, 'query': query}))+1
            if size > self.PROBE_REQUEST_BYTES:
                raise RecipeBlocked('History cannot be placed: the %s request with the display is %d bytes, over 1 MiB' % (name, size))
        source = Path(__file__).with_name('probe.py').read_text()
        persistent = getattr(self.target, 'probe', None)
        if persistent:
            remaining = self._deadline-time.monotonic()
            if remaining <= 0:
                raise self._time_is_over('recipe deadline exceeded before '+name+' probe; no request sent')
            try:
                result = persistent(name, query, source, timeout=min(probe_limits()['reply'],remaining))
            except RecipeBlocked as error:
                self._stop_if_over(name+' probe', error)
                if time.monotonic() >= self._deadline:
                    raise RecipeBlocked('recipe deadline exhausted during '+name+' probe; '+error.reason) from error
                raise
            except RecipeFailed:
                # SIGALRM can beat the transport's own deadline. Keep the
                # original verdict, with the outstanding request's state.
                if detail := getattr(self.target,'_probe_failure',None):
                    self.note('probe interruption: '+detail)
                raise
        else:
            # Source and query travel over the session's stdin, never argv.
            source = source.replace('request = json.loads(sys.argv[1])', 'request = '+repr({'probe':name,'query':query}))
            script = "python3 - <<'SD_PROBE'\n"+source+'\nSD_PROBE\n'
            result = self.shell(script)
            if result['returncode']:
                raise RecipeBlocked(name+' probe failed (missing desktop probe dependencies)')
            result = json.loads(result['stdout'])
        if not isinstance(result,dict) or 'ok' not in result:
            raise RecipeBlocked(name+' probe returned an invalid response')
        if not result['ok']:
            error = RecipeBlocked(name+': '+result['error'])
            if history_display and result.get('window_picture'):
                error.pictures = result['window_picture'], display
            raise error
        self._observed(result['result'])
        return result['result']

    def _observed(self, value):
        """Desktop observations (AT-SPI text, window titles) are data too.

        Links and secret-field text read from the desktop are registered before
        a recipe sees them, and a link anywhere makes later frames sensitive.
        """
        redactor = self.evidence.redactor
        redactor.remember(value)
        # Rows can be nested in a layout or an MCP content envelope. Only a
        # secret control's value is opaque; its name/description stay text.
        def rows(item):
            if isinstance(item, dict):
                yield item
                for child in item.values():
                    yield from rows(child)
            elif isinstance(item, (list, tuple)):
                for child in item:
                    yield from rows(child)
            elif isinstance(item, str):
                try:
                    decoded = json.loads(item)
                except ValueError:
                    return
                if isinstance(decoded, (dict, list)):
                    yield from rows(decoded)
        names = None
        for row in rows(value):
            if names is None:
                names = self._secret_names()
            if (row.get('protected') or row.get('role') == 'password text' or row.get('objectName') in names
                    or SECRET_FIELD.search(str(row.get('objectName') or ''))):
                # The field's value, never its label: labels are public UI text.
                if isinstance(row.get('text'), str) and row['text']:
                    redactor.remember(Sensitive(row['text']))

    def _tier1(self):
        """Tier 1's own checks see and press exactly what they did before."""
        return self.recipe is None or self.recipe.name.startswith('outcomes')

    def _window_query(self, window):
        spec = self.profile.get('windows', {}).get(window, {})
        return {'title': spec.get('title', self.profile.get('window_titles', {}).get(window, window)),
                'scale': self.profile.get('scale', 1), **spec}

    def _map_geometry(self, result):
        result = dict(result)
        for screen in self.profile.get('screens', []):
            if screen['x'] <= result['x'] < screen['x']+screen['width'] and screen['y'] <= result['y'] < screen['y']+screen['height']:
                result.update(screen_x=screen['x'], screen_y=screen['y'], head=screen.get('head', 0))
                if result.get('coordinate_space') != 'framebuffer':
                    result['scale'] = screen.get('scale', 1)
                break
        result.setdefault('head', 0)
        self._input_head = result['head']
        return result

    def geometry(self, window):
        """Live geometry; absent/ambiguous roles raise RecipeBlocked, never {}.

        editor.canvas is a live accessible child, not a scaled catalog estimate.
        windows() is the read-only presence/lifecycle query (an empty list proves
        no matching visible window at the observation time).
        """
        # Related reads follow the latest placement, even if focus is still on a dialog.
        self._history_display_pid = None
        if window == 'editor.canvas':
            parent = self.geometry('editor')
            row = self._live_control('text:Image being edited', 'editor', parent, [])
            return self._map_geometry(dict(zip(('x','y','width','height'), row['rect'])) |
                                      {k:parent[k] for k in ('scale','pid','coordinate_space') if k in parent})
        if self.profile.get('session')=='wayland' and not self.profile.get('at_spi',{}).get('available'):
            raise RecipeBlocked('window geometry: '+self.profile.get('at_spi',{}).get('reason','AT-SPI unavailable'))
        query = self._window_query(window)
        if window in ('region', 'recsel'):
            query['selector'] = True
            if not self._tier1():
                query['no_buttons'] = True      # put.gd's own window has a button of the selector's name
            screens = self.profile.get('screens', [])
            query['selector_screens'] = [[s[k] for k in ('x','y','width','height')] for s in screens]
            if len(screens) > 1:
                screen = next((s for s in screens if s.get('head', 0) == self._input_head), None)
                if screen:
                    query['point'] = [screen['x']+screen['width']/2, screen['y']+screen['height']/2]
        if window in ('region', 'recsel'):
            # Acquisition is acknowledged before the helper maps/populates its
            # cover. Every selector geometry read (including a drag's fresh
            # read) must wait for that same owned cover, not only focus().
            def mapped():
                try:
                    return self._probe('geometry', query)
                except RecipeBlocked as error:
                    # The cover may be known to screen readers a moment before the compositor has any window of that process.
                    if (str(error) != 'geometry: RuntimeError: live window match is missing or ambiguous (0 matches)'
                            and not re.search(r'compositor window for .* \(0 matches\); compositor has for pid \d+: no windows$', str(error))):
                        raise
                    return None
            result = self.wait(mapped, window + ' owned selector geometry', timeout=30)
        else:
            for attempt in range(3):
                try:
                    if window == 'history' and self._history_on_display():
                        result = self._history_probe('geometry', query)
                        self._history_display_pid = result['pid']   # its controls are read from the display too
                    else:
                        result = self._probe('geometry', query)
                    break
                except RecipeBlocked as error:
                    # For a moment after a question over it closes, the window is there and has no place yet.
                    if attempt < 2 and '(0 matches)' in str(error) and "frame 'put.gd'" in str(error) and re.search(query.get('title') or '$^', 'put.gd') \
                            and query['title'] not in ('', '.*'):
                        self.note(window + ' had no place for a moment; asked again')
                        time.sleep(1)
                        continue
                    # An application that answers too slowly for one walk (Firefox while it closes or
                    # loads a page) is asked again shortly; one that stays slow still blocks the read.
                    if attempt == 2 or not any(m in str(error) for m in ('accessibility walk exceeded', 'accessibility walk incomplete')):
                        raise
                    self.note('geometry walk retried: ' + str(error)[:160])
                    time.sleep(2)
        if window in ('region', 'recsel'):
            self._current_window = window
        return self._map_geometry(result)

    def windows(self, query=None):
        """Read-only shell window inventory, scoped to the private family by default."""
        for attempt in range(3):
            try:
                return self._probe('windows', {'owned': True, **(query or {})})
            except RecipeBlocked as error:
                # An application that closes during the walk leaves it incomplete: asked again, as for a
                # window's geometry. One that stays silent still blocks the read.
                if attempt == 2 or 'accessibility walk incomplete' not in str(error):
                    raise
                self.note('window walk retried: ' + str(error)[:160])
                time.sleep(1)

    def focus(self, window, raise_window=False, looks_only=False):
        """Select an input target and verify/optionally raise it before input. LOOKS_ONLY: a check asks what the desktop did, so
        nothing is raised, activated, closed or selected here. A profile may ask for a raise before each input (raise_before_input):
        the check then brought the review window to the front itself and found it there (Fedora, 2026-12-23)."""
        if raise_window and looks_only:
            raise ValueError('a look raises no window')
        owner = self.profile.get('windows',{}).get(window,{}).get('owner',window)
        if not looks_only:
            self._current_window, self._popup = owner, None
        try:
            geometry = self.geometry(owner)
        except RecipeBlocked as error:
            if not raise_window or not self._raise_covered(owner, error):
                raise
            geometry = self.geometry(owner)
        if geometry.get('override_redirect') or owner in ('region', 'recsel'):
            # Unmanaged bars/covers never become the active window: select them
            # by a server hit-test at their centre. Keyboard input to them is
            # still refused unless the X input focus is really inside them.
            centre = (geometry['x']+geometry['width']/2, geometry['y']+geometry['height']/2)
            return self._guard(window=owner, point=centre, geometry=geometry, looks_only=looks_only)
        return self._guard(window=owner, geometry=geometry, raise_window=raise_window, looks_only=looks_only)

    def covered(self, error):
        """Whether ERROR says that labwc's window shows nowhere: other windows lie over all of it."""
        return (self.profile.get('compositor', {}).get('kind') == 'toplevel-pixels'
                and any(words in str(error) for words in ('no distinctive pixels', 'pixels are not found')))

    def _raise_covered(self, owner, error):
        """True when WINDOW lay whole under other windows on labwc, where its own pixels are all there is to place it by, and
        came to the front. Only for a check that asks for that: on the other desktops the guard raises it."""
        if self._tier1() or not self.covered(error):
            return False
        raised = self._probe('raise_toplevel', self._window_query(owner))
        self.note(owner + (' lay under other windows and was raised' if raised else ' could not be raised'))
        return raised

    def shell_baseline(self):
        """Record the desktop shell process this run starts on (profile shell_health)."""
        policy = self.profile.get('shell_health')
        if not policy:
            return None
        since = time.time()
        state = self._probe('shell_state', {'process': policy['process'], 'full': True,
                                            'crash_windows': policy.get('crash_windows', []), 'since': since - 1})
        if len(state['instances']) != 1:
            raise RecipeBlocked('desktop shell '+policy['process']+' is not running exactly once at run start')
        if state.get('crash_windows'):
            raise RecipeBlocked('desktop shell already shows a crash notice at run start: '+state['crash_windows'][0]['name'])
        instance = state['instances'][0]
        if instance.get('dumping'):
            raise RecipeBlocked('desktop shell '+policy['process']+' is dumping core at run start')
        identity = {'pid': instance['pid'], 'start': instance['start']}
        self._shell = {'policy': policy, 'instance': identity, 'since': since - 1, 'failure': None}
        return {'process': policy['process'], **identity, 'cores_readable': state.get('cores') is not None}

    def shell_failure(self, full=True):
        """None while the run's shell is intact, else why the desktop can no longer be trusted (#814).

        A crash is final for the run: Cinnamon leaves the session in fallback
        mode (metacity, "Cinnamon just crashed") or comes back under a new
        PID, so later input and frames are not evidence.
        """
        shell = self._shell
        if not shell:
            return None
        if shell['failure']:
            return shell['failure']
        policy, baseline = shell['policy'], shell['instance']
        state = self._probe('shell_state', {'process': policy['process'], 'full': full,
                                            'crash_windows': policy.get('crash_windows', []), 'since': shell['since']})
        reasons = []
        same = [i for i in state['instances'] if (i['pid'], i['start']) == (baseline['pid'], baseline['start'])]
        if not same:
            now = ', '.join(str(i['pid']) for i in state['instances']) or 'none'
            reasons.append(policy['process']+' pid '+str(baseline['pid'])+' ended (now: '+now+')')
        elif same[0].get('dumping'):
            reasons.append(policy['process']+' pid '+str(baseline['pid'])+' is dumping core')
        for window in state.get('crash_windows') or []:
            reasons.append('crash notice '+repr(window['name'])+' (window '+str(window['window_id'])+')')
        for core in state.get('cores') or []:
            reasons.append(policy['process']+' pid '+str(core['pid'])+' dumped core (signal '+str(core['signal'])+')')
        if reasons:
            shell['failure'] = 'desktop shell crashed during the run: '+'; '.join(reasons)+'; remaining rows are not evidence'
            self.review(shell['failure'])
        return shell['failure']

    def _guard(self, window=None, point=None, geometry=None, popup=None, raise_window=False, holding=False, looks_only=False):
        self._check_time()
        if self._input_poisoned or (self._press_open and not holding):
            raise RecipeBlocked('input release was not confirmed; further input is withheld for this run')
        failure = self.shell_failure(full=False)
        if failure:
            raise RecipeBlocked(failure, issue=814)
        role = window or self._current_window
        if not role:
            raise RecipeBlocked('real input has no target window; use view(), focus(), or click(window=...)')
        geometry = geometry or self.geometry(role)
        query = {'geometry': geometry, 'point': point, 'popup': popup or (None if looks_only else self._popup),
                 'raise': not looks_only and (raise_window or self.profile.get('focus',{}).get('raise_before_input',False)),
                 'compositor_script': self.profile.get('focus', {}).get('compositor_script')}
        if self.profile.get('session') == 'x11':
            # A just-mapped target may not be active yet (#750): the probe may
            # activate it once if the foreground is 0 or the same private process.
            query['settle'] = not looks_only
            # NativeRegionAccessible's focused bit is the capture helper's
            # successful keyboard-grab reply, rather than X input focus.
            query['keyboard_grab'] = role == 'region'
            query['recorder_grab'] = role in ('recsel', 'region') and not self._tier1()
        if self.profile.get('focus',{}).get('desktop_hit_test') in ('shell-at-spi','gnome-shell-at-spi'):
            # X11 shells draw banners/panels in their stage, invisible to the X hit-test.
            query['shell_cover'] = self.profile.get('notifications',{}).get('accessible',{}).get('application') or None
        def look():
            found = self._probe('foreground', self._with_display(query))
            if found.get('raised'):
                query['raised'] = found['raised']
            return found
        witness = look()
        for _ in range(3):
            if witness.get('ok') or looks_only:
                break
            if not self._try_clear_screen(obscuring=witness.get('obscuring_window_id')):
                break
            time.sleep(.5)
            witness = look()
        for _ in range(2):
            if witness.get('ok') or not witness.get('unverified') or 'display' not in self._with_display(query, probe=False):
                break
            # A capture of labwc's can still hold pixels the window has since replaced; look again.
            time.sleep(.5)
            witness = look()
        if role.startswith('bar') and self.profile.get('compositor', {}).get('kind') == 'kwin-script':
            self.note('KWin recording bar input=' + json.dumps({
                'pid': geometry.get('pid'), 'window_id': geometry.get('window_id'),
                'rect': [geometry.get(k) for k in ('x', 'y', 'width', 'height')], 'point': point,
                'before_prepare': getattr(self, '_recording_bar_before', None), 'foreground': witness}))
        if not witness.get('ok') and witness.get('unverified'):
            raise RecipeBlocked('input target '+repr(role)+' could not be verified on screen: '+str(witness.get('obscuring_window')))
        if not witness.get('ok'):
            raise DriverFailed('input target '+repr(role)+' is obscured by '+repr(witness.get('obscuring_window', 'unknown window'))+
                               ' (window '+str(witness.get('obscuring_window_id') or witness.get('active'))+')')
        return witness

    # The display crop travels base64-encoded in the probe request, which is capped at 1 MiB.
    DISPLAY_BYTES = 720 * 1024
    PROBE_REQUEST_BYTES = 1024 * 1024  # target.py's limit on one serialized probe request

    def _with_display(self, query, probe=True):
        """A pointer hit-test on labwc, with what the display shows over the target window now.

        labwc's own output capture (grim) can hold a region's earlier pixels while the display
        already shows the window's new ones (Fedora 45 Budgie, labwc 0.20: History's inspector
        after it lays out its link row). The guest's VNC display is what the user sees, so the
        hit-test compares the window's own capture with it instead. One head only; anything
        else, and a request that would be too large, keeps grim.
        """
        geometry, point = query.get('geometry') or {}, query.get('point')
        query = {k: v for k, v in query.items() if k != 'display'}
        if (point is None or query.get('popup') or self.target.physical
                or self.profile.get('compositor', {}).get('kind') != 'toplevel-pixels'
                or str(geometry.get('window_id', '')).startswith('layer:') or len(self.profile.get('screens', [])) > 1):
            return query
        if not probe:
            return dict(query, display=None)  # only says that a display would be read
        rect = [int(geometry[k]) for k in ('x', 'y', 'width', 'height')]
        display = self._display_snapshot(rect)
        if isinstance(display, str):
            self.note(display + '; keeping grim')
            return query
        return dict(query, display=display)

    def _display_snapshot(self, rect=None):
        """What the display shows in RECT (or everywhere) for the probe, or a string that says why it can't be sent."""
        import base64, lzma
        # Endpoint and lease failures still stop the run.
        image = self.target.display_image(0)
        if image is None:
            return DISPLAY_READ_FAILED
        image = image.convert('RGB')
        if rect is None:
            rect = [0, 0, image.width, image.height]
        if rect[0] < 0 or rect[1] < 0 or rect[0]+rect[2] > image.width or rect[1]+rect[3] > image.height:
            return 'the window lies partly outside the display'
        pixels = image.crop((rect[0], rect[1], rect[0]+rect[2], rect[1]+rect[3])).tobytes()
        # Budgie's whole 1920x1080 screen with History on it is 677 and 745 KB with zlib, 526 and 541 KB with preset 3 and
        # 445 and 458 KB with preset 6, which takes a second. Line filters and PNG make more of the same screens, not less.
        for preset in (3, 6):
            data = lzma.compress(pixels, preset=preset)
            if len(data) <= self.DISPLAY_BYTES:
                return {'size': [image.width, image.height], 'rect': rect, 'xz': base64.b64encode(data).decode('ascii')}
        return 'the display\'s picture is too large: %d bytes compressed, %d at most' % (len(data), self.DISPLAY_BYTES)

    def use_catalog(self, window, reference):
        self.catalog.reference(reference)
        self._captures[window] = reference

    def _live_control(self, selector, window, geometry, candidates):
        if not self.profile.get('at_spi', {}).get('available'):
            raise RecipeBlocked('live AT-SPI control geometry: '+self.profile.get('at_spi', {}).get('reason', 'unavailable'))
        query = {'selector': selector, 'candidates': candidates,
                 'title': self._window_query(window)['title'],
                 'pid': geometry.get('pid'),
                 'popup': self.profile.get('windows', {}).get(window, {}).get('popup', False)}
        live = self.profile.get('live_controls', {}).get(selector)
        if live is not None:
            # A control no catalog exports (a view's row): exact live name and role.
            if not (isinstance(live, dict) and isinstance(live.get('name'), str) and live['name']
                    and isinstance(live.get('role'), str) and live['role']):
                raise RecipeBlocked('profile live_controls entry for '+repr(selector)+' needs a name and a role')
            query.update(selector='text:'+live['name'], role=live['role'], candidates=[])
        owner = self.profile.get('windows', {}).get(window, {}).get('owner', window)
        if owner == 'history' and self._history_display_pid and query['pid'] == self._history_display_pid:
            return self._history_probe('control', query)
        return self._probe('control', query)

    def _scrolled_control(self, control, window, geometry, candidates):
        """The live control; one below or above the visible part of its panel is wheeled into view first, as a user would."""
        for _ in range(12):
            try:
                return self._live_control(control, window, geometry, candidates)
            except RecipeBlocked as error:
                clipped = re.search(r'clipped by ancestor .* at \[([-\d., ]+)\], itself at \[([-\d., ]+)\]', error.reason)
                if not clipped:
                    raise
                panel, rect = ([float(n) for n in found.split(',')] for found in clipped.groups())
                above, below = panel[1]-rect[1], rect[1]+rect[3]-panel[1]-panel[3]
                if max(above, below) <= 0 or rect[3] > panel[3]:
                    raise   # it is cut off sideways, or never fits
                # Beside the control, not on it: a wheel over a number field could change the number.
                point = (min(rect[0]+rect[2]+12, panel[0]+panel[2]-4), panel[1]+panel[3]/2)
                mapped = self._map_geometry(dict(geometry, x=point[0], y=point[1]))
                self.scroll(*(round((point[i]-mapped.get(('screen_x','screen_y')[i],0))*mapped.get('scale',1)) for i in (0,1)),
                            1 if above > 0 else -1, head=mapped['head'])
                time.sleep(.3)
        return self._live_control(control, window, geometry, candidates)

    def _soon(self, find, control, window, geometry, candidates):
        """A window can be on the screen a moment before the desktop's tree has its controls (Omarchy, 2026-12-23), so one that is
        missing is looked for once more. Settings and Destinations look for it themselves, all over the page."""
        for last in (False, True):
            try:
                return find(control, window, geometry, candidates)
            except RecipeBlocked as error:
                if '(0 matches)' not in error.reason or window in ('settings', 'destinations'):
                    raise
                if last:
                    with contextlib.suppress(RecipeBlocked):    # the missing control stays the answer, also when this look fails
                        told = self.accessible({'owned': True, 'pid': geometry.get('pid'), 'visible': True, 'showing': True})
                        self.note('no %s among the %d controls the desktop tells of; buttons: %s' % (
                            control, len(told), ', '.join(sorted({n['name'] for n in told if 'button' in n['role'] and n['name']}))[:300]))
                    raise
            time.sleep(1)

    def click(self, control, window, button='left', offset=None):
        owner, geometry, point, (px, py, head), popup = self._place_of(control, window, offset)
        self._popup = popup
        try:
            self._guard(window=owner, point=point, geometry=geometry, popup=self._popup)
            self._pointer_click(px,py,button,head, guarded=True)
        finally:
            self._popup = None

    def _place_of(self, control, window, offset=None):
        """(window that has it, its geometry, the point in it, the same as pixels (x, y, head), popup) of a control that is on the screen."""
        # Resolve semantics from every state, then resolve geometry from the
        # current tree. Dynamic menus need no catalog dump or stale rectangle.
        candidates = self.catalog.candidates(control, window, self._captures.get(window))
        owner = self.profile.get('windows', {}).get(window, {}).get('owner', window)
        geometry = self.geometry(owner)
        self._current_window = owner
        if not self.profile.get('at_spi', {}).get('available'):
            raise RecipeBlocked('live AT-SPI control geometry: '+self.profile.get('at_spi',{}).get('reason','unavailable'))
        find = self._scrolled_control if self.profile.get('scroll_into_view') else self._live_control
        row = self._soon(find, control, window, geometry, candidates)
        x,y,w,h = row['rect']
        if offset is None:
            dx,dy = w/2,h/2
        else:
            sizes = {tuple(c['rect'][2:]) for c in candidates if not c.get('elsewhere')}
            if len(sizes) != 1:
                raise RecipeBlocked('offset requires an unambiguous catalog control size')
            cw,ch = next(iter(sizes))
            dx,dy = offset[0]*w/cw,offset[1]*h/ch
        point = (x+dx,y+dy)
        mapped = self._map_geometry(dict(geometry, x=point[0], y=point[1]))
        scale = mapped.get('scale', 1)
        px,py = (round((point[i]-mapped.get(('screen_x','screen_y')[i],0))*scale) for i in (0,1))
        return owner, geometry, point, (px, py, mapped['head']), row.get('popup')

    def place_of(self, control, window):
        """The middle of a control as pixels (x, y, head), for a click that comes later: click_drawn() makes sure that it is still drawn there."""
        return self._place_of(control, window)[3]

    def _global_point(self, x, y, head):
        for screen in self.profile.get('screens', []):
            if screen.get('head', 0) == head:
                scale = screen.get('scale', 1) if self.profile.get('session') != 'x11' else 1
                return (x/scale+screen['x'], y/scale+screen['y'])
        return (x,y)

    def _dimensions(self, head=0):
        screens = self.profile.get('screens',[])
        for screen in screens:
            if screen.get('head',0) == head:
                return round(screen['width']*screen.get('scale',1)),round(screen['height']*screen.get('scale',1))
        if head in self._screen_dimensions:
            return self._screen_dimensions[head]
        # Read the actual framebuffer without creating an unredacted witness.
        image = self.target.capture_image(head)
        self._screen_dimensions[head] = image.size
        return image.size

    def _pointer_click(self,x,y,button,head=0,guarded=False):
        self._check_time()
        w,h = self._dimensions(head)
        if not 0 <= x < w or not 0 <= y < h:
            raise RecipeBlocked('input point outside selected head')
        if not guarded:
            self._guard(point=self._global_point(x,y,head))
        if 'hyprland' in str(self.environment.get('desktop')):
            # A press where the pointer already rested when the window opened under it did nothing: Settings stayed on General
            # and the entry below the pointer wasn't lit (NixOS, 2026-12-23). A hand moves before it presses.
            for beside in (3 if x >= 3 else -3, 0):
                self.target.pointer(x-beside,y,w,h,head=head)
                time.sleep(.05)
        elif getattr(self, 'host', None) == 'container':
            # As rfb.RFB.click does: krfb behind x11vnc loses a press that arrives together with a move.
            self.target.pointer(x,y,w,h,head=head)
            time.sleep(.05)
        if self._click_count > 1 and self.target.physical:
            with self.target.one_gesture():
                began = time.monotonic()
                self._clicks(x,y,w,h,button,head)
                took = time.monotonic()-began
            if took > DOUBLE_CLICK_SECONDS:
                raise RecipeBlocked('the lab clicked too slowly for a double-click')
        else:
            self._clicks(x,y,w,h,button,head)

    def _clicks(self,x,y,w,h,button,head):
        for index in range(self._click_count):
            with armed(self.review):
                try:
                    self._press(x,y,w,h,button,head)
                    time.sleep(.04)
                finally:
                    # A refused physical press must never cause a release packet.
                    if self._press_open or not self.target.physical:
                        self._release_pointer((x,y),w,h,button,head)
            if index+1 < self._click_count:
                time.sleep(.06)

    def _press(self,x,y,w,h,button,head):
        """Dispatch a button press; ``_press_open`` records it before it is sent.

        Deferring signals over the dispatch means an alarm just after a
        successful send cannot hide the matching press. A physical press that
        raised counts as never sent (#736): it gets no release.
        """
        with input_release(self.review, label='a pointer press'):
            self._press_open = True
            sent = time.monotonic()
            try:
                self.target.pointer(x,y,w,h,True,button,head)
                self.pressed = (sent, time.monotonic())     # the button went down between these two
            except BaseException:
                if self.target.physical:
                    self._press_open = False
                raise

    def click_at(self,x,y,button='left',head=None):
        self._pointer_click(x,y,button,self._input_head if head is None else head)

    def double_click(self, control, window, button='left'):
        # One physical gesture: resolving/probing again between clicks can take
        # longer than the desktop's double-click interval over guest SSH.
        self._click_count = 2
        try:
            self.click(control,window,button)
        finally:
            self._click_count = 1

    def double_click_at(self,x,y,head=None):
        self._click_count = 2
        try:
            self.click_at(x,y,head=head)
        finally:
            self._click_count = 1

    def hover(self,x,y,head=None):
        head = self._input_head if head is None else head
        w,h = self._dimensions(head)
        if not 0 <= x < w or not 0 <= y < h:
            raise RecipeBlocked('hover point outside selected head')
        self._guard(point=self._global_point(x,y,head))
        self.target.pointer(x,y,w,h,head=head)

    def drag(self,start,end,button='left',steps=12,head=None,*,require_resize=False,cancel=None,through=(),leaves=False,held=None):
        """LEAVES: the drag carries a file out of this window onto another one. The desktop may raise that one meanwhile.
        HELD is called at the end of the way, with the button still down."""
        if steps < 1:
            raise ValueError('drag steps must be positive')
        source = self.geometry(self._current_window) if leaves else None
        head = self._input_head if head is None else head
        w,h = self._dimensions(head)
        if any(not 0 <= x < w or not 0 <= y < h for x,y in (start,*through,end)):
            raise RecipeBlocked('drag point outside selected head')
        resize_before = resize_target = None
        if require_resize:
            if self.profile.get('compositor',{}).get('kind') != 'gnome-lab-witness':
                raise RecipeBlocked('resize-start witness unavailable for this compositor')
            resize_target = self.geometry(self._current_window)
        witness = self._guard(point=self._global_point(*start,head))
        if require_resize:
            resize_before = self._probe('resize', {})
        unmanaged = (bool(witness and witness.get('backend') == 'x11-unmanaged-hit-test') or
                     self._current_window in ('region', 'recsel'))
        last = [start]
        with armed(self.review):
            try:
                if getattr(self, 'host', None) == 'container':
                    self.target.pointer(*start,w,h,head=head)
                    time.sleep(.05)
                self._press(*start,w,h,button,head)
                self._drag_motion(start,end,w,h,button,head,steps,unmanaged,require_resize,
                                  resize_before,resize_target,last,through,source)
                if held:
                    held()
                if cancel:
                    self._cancel_drag(end,w,h,head,cancel)
            finally:
                if self._press_open or not self.target.physical:
                    self._release_pointer(last[0],w,h,button,head)

    def _cancel_drag(self,point,w,h,head,how):
        """While the button is still down: the key HOW, or the right button."""
        time.sleep(.2)
        self._guard(holding=True)
        with input_release(self.review, label='what cancels a drag'):
            if how == 'right':
                self.target.pointer(*point,w,h,True,'right',head)
                time.sleep(.05)
                self.target.pointer(*point,w,h,False,'right',head)
            else:
                self.target.key(qcodes(how))
        time.sleep(.2)

    def _drag_motion(self,start,end,w,h,button,head,steps,unmanaged,require_resize,resize_before,resize_target,last,through=(),source=None):
        """The motion while the button is down, in a frame of its own.

        CPython 3.13 leaves some loop back-edges outside the exception table
        (the one where an ``if`` ends the loop body). A deadline alarm handled
        there raises in the frame with no handler, so a ``finally`` in the same
        function never runs and the press stays down. Called from the try body,
        any exception raised in this frame reaches ``drag``'s release at a
        covered call, on every Python. Keep loops that run while input is held
        out of the frame that owns the release. ``last`` holds the latest point.
        """
        # QMP acknowledges queued input before Qt/X11 consumes it.
        # On Cinnamon/Qt 6.4 an immediate motion can become the press
        # position. Let the editor receive the press at the start point.
        if self.profile.get('session') == 'x11' and self._current_window == 'editor':
            time.sleep(.1)
        # Managed header/resize grabs can leave the client. Unmanaged
        # selector covers/bars need pointer witnesses, not keyboard focus:
        # WA_ShowWithoutActivating deliberately leaves that elsewhere.
        ways = zip((start,*through),(*through,end))
        moves = [[round(a+(b-a)*step/steps) for a,b in zip(*way)] for way in ways for step in range(1,steps+1)]
        for step,(x,y) in enumerate(moves,1):
            self._check_time()
            # GNOME's file manager names no window of its own while a file is dragged out of it. The press was checked.
            nameless = source and self.profile.get('compositor',{}).get('kind') == 'gnome-lab-witness'
            gx,gy = self._global_point(x,y,head)     # SOURCE is where the desktop says it is, X and Y are pixels of this monitor
            if source and (nameless or not (source['x'] <= gx < source['x']+source['width'] and source['y'] <= gy < source['y']+source['height'])):
                failure = self.shell_failure(full=False)
                if failure:
                    raise RecipeBlocked(failure, issue=814)
            else:
                self._guard(holding=True, **({'point':(gx,gy)} if unmanaged else {}))
            self.target.pointer(x,y,w,h,head=head)
            last[0] = (x,y)
            time.sleep(.025)
            if require_resize and step == 1:
                from .probe import resize_started
                deadline = min(self._deadline, time.monotonic()+2)
                while True:
                    after = self._probe('resize', {})
                    try:
                        proof = resize_started(resize_before, after, resize_target)
                    except (RuntimeError, KeyError, TypeError) as error:
                        raise RecipeBlocked('resize-start witness invalid: '+str(error)) from error
                    if proof:
                        self.note('resize-start '+json.dumps(dict(proof,epoch=after['epoch']),sort_keys=True))
                        break
                    self._stop_if_over('the start of the resize')
                    if time.monotonic() >= deadline:
                        raise RecipeBlocked('resize-start not witnessed: Mutter emitted no new interactive resize begin '
                                            'for window '+str(resize_target['window_id'])+' after guarded press and first motion')
                    time.sleep(.05)

    @entry
    def _release_pointer(self, point, width, height, button, head):
        # Registered: a signal due as this starts waits for the release.
        with input_release(self.review):
            try:
                release = getattr(self.target, 'release_pointer', None)
                if release:
                    release(*point,width,height,button,head)
                else:
                    self.target.pointer(*point,width,height,False,button,head)
            except BaseException:
                self._input_poisoned = True
                raise
            self._press_open = False

    def keys(self,*sequence):
        codes = [qcodes(chord) for chord in sequence]
        if any(set(chord) & set(self._held_codes) for chord in codes):
            raise RecipeBlocked('key chord would release a key held by held_keys()')
        for chord in codes:
            self._guard()
            with input_release(self.review, label='a key chord'):
                self.target.key(chord)
        self._popup = None

    def held_keys(self,*keys):
        codes = [code for key in keys for code in qcodes(key)]
        if len(set(codes)) != len(codes) or set(codes) & set(self._held_codes):
            raise ValueError('held keys must be distinct and not already held')
        if self.target.physical:
            raise RecipeBlocked('physical held keys require input-agent scoped cleanup across lock loss; guest QMP only')
        return _HeldKeys(self, codes)

    def type_text(self,text):
        self.evidence.redactor.remember(text, opaque=True)
        text = text.reveal() if isinstance(text, Sensitive) else text
        # Validate the whole string before sending any input.
        chords = [(['shift'] if c.isascii() and c.isupper() else []) + qcodes({' ':'Space','\n':'Return','\t':'Tab'}.get(c,c)) for c in text]
        if any(set(chord) & set(self._held_codes) for chord in chords):
            raise RecipeBlocked('typed text would release a key held by held_keys()')
        for chord in chords:
            self._guard()
            with input_release(self.review, label='a key chord'):
                self.target.key(chord)

    SEARCH_NOTCHES = 10

    def scroll(self,x,y,clicks,head=None,search=False):
        """Turn the wheel over a point. In a guest every notch asks first whether the target is still there. SEARCH is for a way to
        a control: that question, which takes a second on some desktops, then comes only before the first notch, with every tenth
        and after the last. So up to nine notches can reach a window that comes in front meanwhile. That is accepted because a guest
        is thrown away, and because every caller looks for its control anew before it clicks. A physical desktop knows no SEARCH."""
        head = self._input_head if head is None else head
        w,h = self._dimensions(head)
        if not 0 <= x < w or not 0 <= y < h:
            raise RecipeBlocked('scroll point outside selected head')
        self._guard(point=self._global_point(x,y,head))
        if self.target.physical:
            if head:
                raise RecipeBlocked('physical VNC scroll supports only the configured head')
            self.target.scroll_vnc(x,y,clicks)
        else:
            self.target.pointer(x,y,w,h,head=head)
            for notch in range(abs(clicks)):
                if not search:
                    self._guard(point=self._global_point(x,y,head))
                elif notch:
                    time.sleep(.02)
                    if notch % self.SEARCH_NOTCHES == 0:
                        self._guard(point=self._global_point(x,y,head))
                button = 'wheel-up' if clicks>0 else 'wheel-down'
                with armed(self.review):
                    try:
                        with input_release(self.review, label='a wheel press'):
                            self._press_open = True
                            self.target.events([{'type':'btn','data':{'button':button,'down':True}}],head)
                    finally:
                        self._release_events([{'type':'btn','data':{'button':button,'down':False}}],head)
            if search:
                time.sleep(.2)      # the page draws its new place
                self._guard(point=self._global_point(x,y,head))

    @entry
    def _release_events(self, events, head=None):
        with input_release(self.review):
            try:
                release = getattr(self.target, 'release_events', None)
                if release:
                    release(events, head)
                else:
                    self.target.events(events, head)
            except BaseException:
                self._input_poisoned = True
                raise
            self._press_open = False

    def cli(self,*args,timeout=60,cleanup=False):
        if cleanup and (not args or args[0] not in RECORDING_CLEANUP_METHODS):
            raise RecipeBlocked('resident cleanup is limited to recording inspection/cancellation')
        if not cleanup:
            self._check_time()
        self.evidence.redactor.remember(list(args))
        if cleanup:
            with input_release(self.review, label='a resident cleanup command'):
                if not self.target.physical:
                    try:
                        lab.verify_owned_guest(self.target.run)
                    except lab.LabError as error:
                        raise RecipeBlocked('cleanup refused: '+str(error)) from error
                result = self.target.cli(*args,timeout=min(timeout,30,CLEANUP_TIMEOUT_CAP))
        else:
            try:
                result = self.target.cli(*args,timeout=min(timeout,max(.1,self._deadline-time.monotonic())))
            except RecipeBlocked as error:
                self._stop_if_over('a put.gd command', error)
                raise
        self.evidence.command('cli', result)
        try:
            self.evidence.redactor.remember(json.loads(result['stdout']))
        except (ValueError, KeyError):
            self.evidence.redactor.remember(result.get('stdout', ''), opaque=True)
        return result

    def shell(self,script,timeout=None,cleanup=False):
        # Scripts can carry links (typed fixtures, notify-send bodies): they are
        # registered, and a link makes later frames sensitive, on every path.
        self.evidence.redactor.remember(script)
        if cleanup:
            # Deadline-exempt restoration (api.Context.shell). Physical targets
            # force the lock heartbeat inside execute; guests prove ownership here.
            timeout=min(30.0 if timeout is None else timeout,CLEANUP_TIMEOUT_CAP)
            # Defer, never cancel, run.py's recipe alarm and termination signals
            # for the whole bounded call: one that falls due fails the recipe
            # once the restore has reached the target, instead of killing the
            # transport first. One already due when this is called is raised
            # before any work, unless the caller is armed and inside a section
            # (critical.py), as default_browser's restore is.
            with input_release(self.review, label='a cleanup command'):
                if not self.target.physical:
                    try:
                        lab.verify_owned_guest(self.target.run)
                    except lab.LabError as error:
                        raise RecipeBlocked('cleanup refused: '+str(error)) from error
                result = self.target.execute(script,timeout=timeout)
        else:
            self._check_time()
            timeout=60 if timeout is None else timeout
            try:
                result = self.target.execute(script,timeout=min(timeout,max(.1,self._deadline-time.monotonic())))
            except RecipeBlocked as error:
                self._stop_if_over('a command', error)
                raise
        self.evidence.command('shell', result)
        try:
            self.evidence.redactor.remember(json.loads(result['stdout']))
        except (ValueError, KeyError):
            self.evidence.redactor.remember(result.get('stdout', ''), opaque=True)
        return result

    def mcp(self,tool,arguments=None):
        # Official client and installed helper, as in mcp_editor_e2e.py. The
        # executable is configurable for a locked tools/mcp/.venv installation.
        python = self.profile.get('mcp_python','python3')
        helper = self.profile.get('mcp_helper','putgd-mcp')
        import inspect
        from tools.lab.mcp_client import helper_session
        code='import asyncio,json\nfrom contextlib import asynccontextmanager\n'+inspect.getsource(helper_session)+'''
async def main():
    async with helper_session(HELPER,['--cli','putgd-cli','--socket',SOCKET,'--timeout','60']) as session:
        reply=await session.call_tool(TOOL,ARGS)
        reply=reply.model_dump(mode='json',by_alias=True)   # version 2 of the library renamed the attributes, not the wire names
        print(json.dumps(reply['structuredContent'] if reply.get('structuredContent') is not None else {'content':reply['content'],'isError':reply['isError']}))
asyncio.run(main())
'''
        code = 'HELPER='+repr(helper)+'\nSOCKET='+repr(self.target.socket)+'\nTOOL='+repr(tool)+'\nARGS='+repr(arguments or {})+'\n'+code
        result = self.shell(shlex.quote(python)+" - <<'SD_MCP'\n"+code+'SD_MCP\n')
        if result['returncode']:
            raise RecipeBlocked('official MCP client/helper unavailable or failed; configure mcp_python and mcp_helper in profile')
        value = json.loads(result['stdout'])
        self._observed(value)
        return value

    def accessible(self,query):
        if not self.profile.get('at_spi',{}).get('available',False):
            raise RecipeBlocked('AT-SPI: '+self.profile.get('at_spi',{}).get('reason','unavailable in this desktop profile'))
        control = query.get('objectName')
        live = self.profile.get('live_controls', {}).get(control) if control else None
        if live and self.profile.get('at_spi', {}).get('object_names') is False and not {'name', 'role'} & set(query):
            # Qt 6.4 doesn't pass on the names of put.gd's controls. The profile says what a screen reader calls this one.
            query = {**{k: v for k, v in query.items() if k != 'objectName'}, 'name': live['name'], 'role': live['role']}
            return [{**row, 'objectName': control} for row in self.accessible(query)]
        if self._history_display_pid and query.get('owned') and query.get('pid') == self._history_display_pid:
            try:
                return self._history_probe('accessible', query)
            except RecipeBlocked as error:
                # A question can lie over History: its own rows are wanted all the same. History's then say why they have no place.
                if query.get('within') or not error.reason.startswith(('accessible: HistoryDisplayMiss: ', 'accessible: HistoryDisplayError: ')):
                    raise
                return self._probe('accessible', query, history_unplaced=error.reason.split(': ', 2)[2])
        return self._probe('accessible',query)

    def start_notifications(self):
        """Start this run's desktop observer: notification memory and popup watcher.

        Raw dbus-monitor output never reaches disk: probe.notification_monitor
        keeps only put.gd Notify calls whose sender belongs to the private
        family, the server's replies to them and signals for those IDs. Its
        popup_watch child records the private family's showing QMenu popups,
        which runtime menu resolution (click(..., 'historyContextMenu')) needs.
        """
        # Resolve the unique server owner so method-return filtering works on
        # dbus-monitor implementations which do not resolve well-known senders.
        result = self.shell("gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus --method org.freedesktop.DBus.GetNameOwner org.freedesktop.Notifications")
        owner = re.search(r"':[0-9]+\.[0-9]+'", result['stdout']) if result['returncode'] == 0 else None
        # Without a server there is nothing to keep, but the same observer still
        # runs the runtime-menu popup watcher (probe.popup_watch).
        self._notification_server = owner[0].strip("'") if owner else None
        from .target import checked_socket
        root = self.target.root
        program, path = root+'/notification-monitor.py', checked_socket(root+'/notify.sock')
        request = json.dumps({'probe':'notification_monitor','query':{'server':self._notification_server,'socket':path,
                                                                       'compositor':self.profile.get('compositor'),
                                                                       'parent':self._channel_identity()}})
        source = Path(__file__).with_name('probe.py').read_text()
        # The program file is the probe source only; filtered notification
        # blocks stay in the monitor's memory and leave it over its 0600 socket.
        script = ('cat > '+shlex.quote(program)+" <<'SD_PROBE'\n"+source+'\nSD_PROBE\n'
                  'nohup python3 '+shlex.quote(program)+' '+shlex.quote(request)+' > /dev/null 2>&1 < /dev/null & echo $!')
        result = self.shell(script)
        if result['returncode'] == 0:
            self.target.monitor_pid = int(result['stdout'].strip())
            ready = 'kill -0 '+str(self.target.monitor_pid)+' && test -S '+shlex.quote(path)
            self.wait(lambda: self.shell(ready)['returncode'] == 0, 'memory notification monitor ready', 5)

    def _channel_identity(self):
        """The persistent probe server's PID + start time: run monitors exit with
        it when the guest SSH channel drops. None for one-shot probe targets."""
        if not getattr(self.target, 'probe', None):
            return None
        try:
            return self._probe('server_pid', {})
        except RecipeBlocked:
            return None

    def notifications(self):
        if not self.target.monitor_pid:
            raise RecipeBlocked('session-bus notification monitor not started')
        asked = time.time()
        reply = self._probe('notification_read', {'socket':self.target.root+'/notify.sock',
                                                  'pid':self.target.monitor_pid})
        if not reply.get('alive'):
            raise RecipeBlocked('session bus refused notification monitoring or dbus-monitor is unavailable')
        # The notices carry the guest's time, and a guest's clock can be minutes behind.
        behind = asked - reply.get('now', asked)
        rows = parse_notifications(reply['text'],self._notifications_since - (behind if abs(behind) > 5 else 0))
        # Scan every field for links/credentials without registering public
        # summaries, action labels or whole bodies as opaque secrets.
        self._observed(rows)
        return rows

    def clear_screen(self, *, obscuring=None, above=None, notifications=True):
        """Close banners and foreign windows in the way, and record what went."""
        reply = self._probe('clear_screen', {'compositor': self.profile.get('compositor'), 'obscuring': obscuring, 'above': above,
                                             'notifications': notifications,
                                             'shell': self.profile.get('evidence', {}).get('shell_processes', [])})
        stopped = ['%s (%s)' % (row['title'], row['process']) for row in reply.get('stopped', [])]
        banners = 'kept' if not notifications else 'close requested' if reply.get('newest_notification') is not None else 'close failed'
        self.note('cleared screen: banners '+banners+'; windows closed: '+(', '.join(stopped) or 'none')
                  + ('; surfaces with no known process left alone: %d' % reply['unknown_process'] if reply.get('unknown_process') else ''))
        return reply

    def _try_clear_screen(self, **options):
        """False if clearing failed: the caller keeps its own, more useful verdict."""
        try:
            self.clear_screen(**options)
            return True
        except RecipeBlocked as error:
            self.note('screen clearing unavailable: '+str(error))
            return False

    def app_error_banners(self):
        """put.gd's own failure banners this run, as text: never expected in an outcome flow."""
        return [row['summary']+': '+row['body'] for row in self.notifications() 
                if row['hints'].get('x-putgd-warning') or row['hints'].get('urgency') == 2]  # builds before #3384 sent them as critical

    def click_accessible(self, query, button='left'):
        return self._accessible_pointer(query,button)

    def double_click_accessible(self, query, button='left'):
        self._click_count = 2
        try:
            return self._accessible_pointer(query,button)
        finally:
            self._click_count = 1

    def scroll_accessible(self, query, clicks):
        if type(clicks) is not int:
            raise ValueError('desktop wheel clicks must be an integer')
        return self._accessible_pointer(query,None,wheel=clicks)

    def hover_accessible(self, query):
        if query.get('owned') and query.get('pid'):
            return self._hover_own(query)
        return self._accessible_pointer(query,None)

    def _hover_own(self, query):
        """An entry of a menu that put.gd's own current window has open: the window's guard answers for the point, as it
        does for a click there. The desktop shell's hit-test knows nothing of it."""
        nodes = [n for n in self.accessible(dict(query, visible=True, showing=True)) if n.get('rect') and min(n['rect'][2:]) > 0]
        if len(nodes) != 1:
            raise RecipeBlocked('desktop input control is missing or ambiguous')
        node, owner = nodes[0], self._current_window
        geometry = self.geometry(owner) if owner else {}
        if node.get('coordinate_space') == 'window-relative' or node.get('pid') != geometry.get('pid'):
            raise RecipeBlocked('the entry to hover has no verified point in a menu of the current window')
        x, y, w, h = node['rect']
        point = (x+w/2, y+h/2)
        mapped = self._map_geometry(dict(geometry, x=point[0], y=point[1]))
        px, py = (round((point[i]-mapped.get(('screen_x','screen_y')[i],0))*mapped.get('scale',1)) for i in (0,1))
        self._guard(window=owner, point=point, geometry=geometry, popup=node.get('popup'))
        # A menu of Qt's takes no notice of the first move after the pointer came in. On Plasma coming in is not a move itself, so the second
        # one was lost too, and the entry wasn't lit (Aurora, Debian and Kubuntu, 2026-12-23). A hand makes many moves; this makes three.
        for beside in (6, 3, 0):
            self.target.pointer(px - beside, py, *self._dimensions(mapped['head']), head=mapped['head'])
            time.sleep(.1)
        return node

    def _desktop_guard(self, node, point, *, keep_banners=False):
        failure = self.shell_failure(full=False)
        if failure:
            raise RecipeBlocked(failure, issue=814)
        def probe():
            return self._probe('foreground', {'desktop_node':node,'point':point,
                               'compositor_script':self.profile.get('focus',{}).get('compositor_script'),
                               'desktop_hit_test':self.profile.get('focus',{}).get('desktop_hit_test'),
                               'shell_application':self.profile.get('notifications',{}).get('accessible',{}).get('application','')})
        witness = probe()
        for _ in range(3):
            if witness.get('ok') or (keep_banners and not witness.get('obscuring_window_id')):
                break
            if not self._try_clear_screen(obscuring=witness.get('obscuring_window_id'), notifications=not keep_banners):
                break
            time.sleep(.5)
            witness = probe()
        if not witness.get('ok'):
            raise DriverFailed('desktop input is obscured by '+repr(witness.get('obscuring_window','unknown window')))

    def _accessible_pointer(self, query, button, node=None, *, wheel=None):
        """Real pointer input to one visible desktop node, with a fresh hit-test.

        This is for desktop-drawn content (notifications/tray/browser), not a
        D-Bus Activate/AT-SPI doAction shortcut. Query must include ownership
        (pid/application/owned); arbitrary first-match selection is forbidden.
        A node already resolved by an owned query skips the second tree walk:
        the compositor pick below proves that exact node is drawn at the point.
        """
        if self._input_poisoned or self._press_open:
            raise RecipeBlocked('input release was not confirmed; further input is withheld for this run')
        # Only notification_action passes a resolved node, and its target is a banner.
        keep_banners = node is not None
        if node is None:
            if not any(k in query for k in ('pid','application','owned')):
                raise RecipeBlocked('desktop input query requires pid, application, or owned')
            nodes = self.accessible(dict(query, visible=True, showing=True))
            nodes = [n for n in nodes if n.get('rect') and min(n['rect'][2:]) > 0 and
                     (n.get('enabled') or n.get('role') in ('label','text','notification'))]
            # Plasma can list a submenu's row twice: one program's rows in the same place are one row.
            if len({(n.get('pid'), n.get('role'), *n['rect']) for n in nodes}) != 1:
                raise RecipeBlocked('desktop input control is missing or ambiguous')
            node = nodes[0]
        x,y,w,h = node['rect']
        point = (x+w/2,y+h/2)
        self._desktop_guard(node,point,keep_banners=keep_banners)
        mapped = self._map_geometry({'x':point[0],'y':point[1], 'coordinate_space':
                                      'framebuffer' if self.profile['session']=='x11' else 'logical'})
        scale = mapped.get('scale',1)
        px,py = (round((point[i]-mapped.get(('screen_x','screen_y')[i],0))*scale) for i in (0,1))
        if wheel is not None:
            for index in range(abs(wheel)):
                if index:
                    self._desktop_guard(node,point,keep_banners=keep_banners)
                self._pointer_click(px,py,'wheel-up' if wheel>0 else 'wheel-down',mapped['head'],guarded=True)
        elif button is None:
            w,h = self._dimensions(mapped['head'])
            if not 0 <= px < w or not 0 <= py < h:
                raise RecipeBlocked('desktop hover point outside selected head')
            self.target.pointer(px,py,w,h,head=mapped['head'])
        else:
            self._pointer_click(px,py,button,mapped['head'],guarded=True)
        return node

    def notification_action(self, identity, action='default'):
        """Click a currently drawn notification; correlate ActionInvoked by ID.

        Profiles select shell accessibility ownership. A Notify call alone is
        never treated as proof that the desktop drew the notification.
        """
        if self.profile.get('notifications',{}).get('actions_available') is False:
            raise RecipeBlocked(self.profile['notifications'].get('reason','notification input unavailable'),issue=670)
        rows = [n for n in self.notifications() if n['id'] == identity and not n.get('closed')]
        if len(rows) != 1:
            raise RecipeBlocked('notification identity is missing, replaced, closed or ambiguous')
        notice = rows[0]
        actions = dict(zip(notice['actions'][::2],notice['actions'][1::2]))
        if action not in actions:
            raise RecipeBlocked('notification does not offer the requested action')
        policy = self.profile.get('notifications', {}).get('accessible')
        if not policy:
            raise RecipeBlocked('profile has no notification accessibility ownership selector')
        # Restrict the summary/body witness to this notification server's tree.
        import glob
        name = self.profile.get('notifications',{}).get('title_name_glob','{summary}').replace('{summary}',glob.escape(notice['summary']))
        def drawn():
            titles = self.accessible({**policy, 'name':name, 'visible':True, 'showing':True})
            titles = [n for n in titles if n.get('rect') and min(n['rect'][2:])>0]
            exact = [n for n in titles if n['name']==notice['summary']]
            return exact or titles
        # The server draws the banner shortly after its Notify reply. Wait for
        # it briefly; Cinnamon's default banner lasts 4 s and only fades on hover.
        titles = []
        deadline = time.monotonic()+float(self.profile.get('notifications',{}).get('draw_seconds',3))
        while True:
            titles = drawn()
            if len(titles) == 1 or time.monotonic() > deadline:
                break
            time.sleep(.1)
        if len(titles) != 1:
            raise RecipeBlocked('notification is not uniquely drawn in the desktop accessibility tree')
        title = titles[0]
        # Enter the banner promptly so it stays drawn and can expand.
        self._accessible_pointer(None, None, node=title)
        time.sleep(.25)
        def stable_target(resolve):
            # Hover can expand/move a banner and its buttons. A matching name
            # at the old point is insufficient: require fresh, stable bounds
            # before the independent compositor hit-test and native click.
            previous, until = None, time.monotonic() + 2
            while time.monotonic() < until:
                node = resolve()
                signature = tuple(node.get(k) for k in ('pid', 'application', 'name', 'role')) + tuple(node['rect']) if node else None
                if signature is not None and signature == previous:
                    return node
                previous = signature
                time.sleep(.1)
            raise RecipeBlocked('notification control did not acquire stable live bounds; input withheld', issue=918)
        initial = title
        def live_title():
            nodes = drawn()
            if (len(nodes) == 1 and nodes[0]['pid'] == initial['pid']
                    and nodes[0].get('application') == initial.get('application')):
                return nodes[0]
            return None
        title = stable_target(live_title)
        if action == 'default':
            target = title
        else:
            containers = [n for n in title.get('ancestors',[]) if n['role'] in ('notification','panel','alert') and n.get('rect')]
            def button():
                buttons = self.accessible({**policy,'pid':title['pid'],'name':glob.escape(actions[action]),
                                           'visible':True,'showing':True,'enabled':True})
                # A title's nearest panel can contain just its text/icon. Select
                # the smallest common ancestor which also contains one action.
                for ancestor in reversed(containers):
                    container = ancestor['rect']
                    inside = [n for n in buttons if n.get('rect') and min(n['rect'][2:])>0 and
                              container[0] <= n['rect'][0]+n['rect'][2]/2 < container[0]+container[2] and
                              container[1] <= n['rect'][1]+n['rect'][3]/2 < container[1]+container[3]]
                    if len(inside)==1:
                        return inside[0]
                return None
            # GNOME Shell reveals a banner's buttons only once it expands on hover.
            target = stable_target(button)
            # Cinnamon's St.Button emits clicked only while its own hover
            # state is set. Moving from the title in the press packet can
            # deliver press/release before it processes the enter event.
            self._accessible_pointer(None, None, node=target)
            time.sleep(.25)
            target = stable_target(button)
        # Do not click a replacement/closed generation, or count an action
        # another client already invoked before our native input.
        current = [n for n in self.notifications() if n['id'] == identity and not n.get('closed')
                   and all(n.get(k) == notice.get(k) for k in ('at', 'sender', 'server'))]
        if len(current) != 1:
            raise RecipeBlocked('notification generation changed before input; click withheld', issue=918)
        previous = len(current[0].get('action_events',[]))
        self._accessible_pointer(None, 'left', node=target)
        def invoked():
            return any(e['action']==action for n in self.notifications()
                       if n['id']==identity and all(n.get(k)==notice.get(k) for k in ('at','sender','server'))
                       for e in n.get('action_events',[])[previous:])
        self.wait(invoked, 'real notification action '+action, timeout=5)

    def tray(self, pixels=False):
        """The private resident's StatusNotifier items; with PIXELS, each IconPixmap frame's ARGB bytes too."""
        return self._probe('tray', {'pixels': True} if pixels else {})

    def click_drawn(self, x, y, head, still_drawn, button='left', *, wheel=0):
        """Real input to a point known only by its pixels: a tray icon or menu row no API exports.

        STILL_DRAWN gets a capture taken just before the input and must confirm the target is
        still drawn there, uncovered; otherwise nothing is sent and the run is blocked. BUTTON
        None only moves the pointer there; WHEEL turns the wheel that many clicks (up when positive).
        """
        if self._input_poisoned or self._press_open:
            raise RecipeBlocked('input release was not confirmed; further input is withheld for this run')
        failure = self.shell_failure(full=False)
        if failure:
            raise RecipeBlocked(failure, issue=814)
        x, y = round(x), round(y)
        w, h = self._dimensions(head)
        if not 0 <= x < w or not 0 <= y < h:
            raise RecipeBlocked('input point outside selected head')
        if not still_drawn(self.target.capture_image(head)):
            raise RecipeBlocked('the drawn target moved or was covered before the input')
        if wheel:
            if self.target.physical:
                if getattr(self, 'host', None) != 'container':
                    raise RecipeBlocked('wheel input on a drawn target is for guests and containers only')
                if head:
                    raise RecipeBlocked('physical VNC scroll supports only the configured head')
                return self.target.scroll_vnc(x, y, wheel)
            self.target.pointer(x, y, w, h, head=head)
            button = 'wheel-up' if wheel > 0 else 'wheel-down'
            for _ in range(abs(wheel)):
                with armed(self.review):
                    try:
                        with input_release(self.review, label='a wheel press'):
                            self._press_open = True
                            self.target.events([{'type': 'btn', 'data': {'button': button, 'down': True}}], head)
                    finally:
                        self._release_events([{'type': 'btn', 'data': {'button': button, 'down': False}}], head)
        elif button is None:
            self.target.pointer(x, y, w, h, head=head)
        else:
            self._pointer_click(x, y, button, head, guarded=True)

    def drag_drawn(self, start, end, head, still_drawn, steps=12, *, after_key=None):
        """One real left drag over content known only by its pixels, such as a region selector.

        START and END are pixels of HEAD. END may lie past its edge, on a neighbouring monitor.
        AFTER_KEY is a chord pressed with the pointer already at START, about 0.1 s before the button.
        """
        if self._input_poisoned or self._press_open:
            raise RecipeBlocked('input release was not confirmed; further input is withheld for this run')
        failure = self.shell_failure(full=False)
        if failure:
            raise RecipeBlocked(failure, issue=814)
        w, h = self._dimensions(head)
        if not 0 <= start[0] < w or not 0 <= start[1] < h:
            raise RecipeBlocked('drag starts outside selected head')
        if not still_drawn(self.target.capture_image(head)):
            raise RecipeBlocked('the drawn target moved or was covered before the drag')
        last = [start]
        with armed(self.review):
            try:
                self.target.pointer(*start, w, h, head=head)
                time.sleep(.1)
                if after_key:
                    with input_release(self.review, label='a key chord'):
                        self.target.key(qcodes(after_key))
                    time.sleep(.1)
                self._press(*start, w, h, 'left', head)
                self._drawn_motion(start, end, w, h, head, steps, last)
            finally:
                if self._press_open or not self.target.physical:
                    self._release_pointer(last[0], w, h, 'left', head)

    def _drawn_motion(self, start, end, w, h, head, steps, last):
        # A frame of its own, for the reason _drag_motion gives.
        time.sleep(.1)
        for step in range(1, steps + 1):
            self._check_time()
            last[0] = tuple(round(a + (b - a) * step / steps) for a, b in zip(start, end))
            self.target.pointer(*last[0], w, h, head=head)
            time.sleep(.03)
        time.sleep(.1)

    def key_drawn(self, chord, head, still_drawn):
        """A key chord for a popup known only by its pixels (a tray menu holding the keyboard grab).

        STILL_DRAWN must confirm, on a capture taken just before, that the popup is still showing.
        """
        codes = qcodes(chord)
        if self._input_poisoned or self._press_open or set(codes) & set(self._held_codes):
            raise RecipeBlocked('input release was not confirmed; further input is withheld for this run')
        failure = self.shell_failure(full=False)
        if failure:
            raise RecipeBlocked(failure, issue=814)
        if not still_drawn(self.target.capture_image(head)):
            raise RecipeBlocked('the drawn popup closed or changed before the key')
        with input_release(self.review, label='a key chord'):
            self.target.key(codes)

    def _clipboard_reader(self):
        if self.profile['session'] == 'wayland':
            return ['wl-paste', '--no-newline', '--type', 'text'], b'Nothing is copied'
        return ['xclip', '-selection', 'clipboard', '-out'], b'Error: target STRING not available'

    def clipboard_matches(self, expected):
        command, absent = self._clipboard_reader()
        script = f"""LC_ALL=C python3 - <<'SD_CLIPBOARD'
import subprocess, sys
try:
    selection = subprocess.run({command!r}, stdin=subprocess.DEVNULL, capture_output=True, timeout=5)
except (OSError, subprocess.TimeoutExpired) as error:
    raise SystemExit(type(error).__name__)
sys.stderr.write(selection.stderr.decode('ascii', 'replace'))
if selection.returncode == 0:
    print('true' if selection.stdout == {expected.encode('utf-8')!r} else 'false')
elif selection.returncode == 1 and not selection.stdout and (selection.stderr.strip() == {absent!r}
        or selection.stderr.startswith((b'Clipboard content is not available as requested type', b'No suitable type of content copied'))):
    print('false')    # nothing there, or a picture without any text
else:
    raise SystemExit(2)
SD_CLIPBOARD
"""
        result = self.shell(script, timeout=8)
        if result['returncode'] or result['stdout'] not in ('true\n', 'false\n'):
            # Only what the program said, never what is on the clipboard.
            said = result['stderr'].strip().splitlines()[:1]
            raise RecipeBlocked('clipboard text comparison unavailable on the target: ' + command[0] + ': ' + ''.join(said)[:160])
        return result['stdout'] == 'true\n'

    def clipboard_text(self, *, expected_json=None):
        command, _ = self._clipboard_reader()
        result = self.shell('LC_ALL=C ' + shlex.join(command))
        if result['returncode']:
            raise RecipeBlocked('clipboard text unavailable (requires wl-clipboard or xclip and a text owner)')
        value, verified = result['stdout'], False
        if expected_json is not None:
            def unique_object(pairs):
                item = dict(pairs)
                if len(item) != len(pairs):
                    raise ValueError('duplicate JSON field')
                return item
            try:
                decoded = json.loads(value, object_pairs_hook=unique_object)
                canonical = lambda v: json.dumps(v, sort_keys=True, allow_nan=False)
                verified = isinstance(expected_json, dict) and canonical(decoded) == canonical(expected_json)
            except (TypeError, ValueError):
                pass
        # Only an exact local production observation avoids propagating opaque
        # status to public names, hashes and UI copy (e.g. delete.cacheNotice).
        # remember still scans every field for links, credentials and markers.
        self.evidence.redactor.remember(value, opaque=self.destination != 'local' or not verified)
        if expected_json is not None and not verified:
            raise RecipeFailed('clipboard JSON differs from the production observation')
        return value

    def fixture(self, name, **options):
        if not hasattr(self, '_fixture_manager'):
            self._fixture_manager = FixtureManager(self)
        proved = list(self.proved)  # A fixture's own waits prove nothing about the app.
        try:
            return self._fixture_manager.get(name, **options)
        except RecipeFailed as error:
            error.in_setup = True  # The app was never asked to do what the recipe checks.
            raise
        finally:
            self.proved = proved

    def _cleanup_fixtures(self):
        from . import browser
        errors = browser.restore_abandoned(self)
        return errors + (self._fixture_manager.close() if hasattr(self, '_fixture_manager') else [])

    def _completed_operation(self,identity):
        state = self.call('operation.inspect',{'id':identity})
        if state.get('state') in ('failed','cancelled','partial'):
            raise RecipeFailed('fixture operation ended '+state['state'])
        return state if state.get('state')=='completed' else None

    def sensitive(self, value):
        wrapped = Sensitive(value)
        self.evidence.redactor.remember(wrapped)
        return wrapped

    def url_evidence(self, value):
        return self.evidence.redactor.url(value)

    def _secret_names(self):
        names = set()
        for inventory in self.catalog.inventories.values():
            for row in inventory.get('controls', []):
                if ((SECRET_FIELD.search(row.get('name', '')) or row.get('sensitive'))
                        and row.get('class') not in ('QPushButton', 'QToolButton', 'QCheckBox', 'QRadioButton')):
                    names.add(row['name'])
        return {name for name in names if not re.search(r'(url|link)$', name, re.I)} if self.destination == 'local' else names

    def _layout(self):
        query = {}
        if self.profile.get('compositor') and self.profile.get('session') == 'wayland':
            query['compositor'] = self.profile['compositor']
        return self._probe('layout', query)['windows']

    def frame(self, label, window=None, reference=None):
        """Save evidence: the window's pixels, or the whole desktop without one.

        A recipe sets ``_frames_withheld`` (a reason) while the screen can show something that
        must never reach evidence, such as a signed link; no pixels are captured then.
        """
        self._check_time()
        if getattr(self, '_frames_withheld', None):
            self.review('frame withheld: '+self._frames_withheld)
            return None
        label = self.evidence.redactor.text(label)
        safe = re.sub('[^a-zA-Z0-9_.-]','_',label)[:80] or 'frame'
        recipe = self.recipe.name if self.recipe else 'setup'
        directory = self.out/'frames'/recipe
        directory.mkdir(parents=True,exist_ok=True)
        path = directory/(str(len(self.frames)).zfill(2)+'-'+safe+'.png')
        role = window or (self._current_window if reference else None)
        geometry = self.geometry(role) if role else None
        head = geometry.get('head',0) if geometry else 0
        image = self.target.capture_image(head)
        crop = None
        if geometry:
            x,y,w,h = (geometry[k] for k in ('x','y','width','height'))
            scale = geometry.get('scale',1)
            x=(x-geometry.get('screen_x',0))*scale;y=(y-geometry.get('screen_y',0))*scale
            crop = [x,y,w*scale,h*scale]
        if not self.evidence.frame(image,path,crop=crop)['visible_pixels']:
            self.review('frame has no visible pixels; visual approval withheld')
        frame = Frame(label,str(path.relative_to(self.out)),role,reference)
        self.frames.append(frame)
        if reference and not (self.recipe and self.recipe.desktop_drawn):
            try:
                baseline = self.catalog.reference(reference)
                frame.tolerance = self.profile['catalog_tolerance']
                frame.distance = compare(path,baseline,frame.tolerance)
                if frame.distance > frame.tolerance:
                    self.review(f'catalog mismatch (distance={frame.distance:.6f}, tolerance={frame.tolerance}): actual={path.resolve()} reference={baseline.resolve()}')
            except RecipeBlocked as error:
                self.review(str(error)+'; actual='+str(path.resolve())+' reference='+str((self.catalog.directory/(reference+'.png')).resolve()))
        return frame

    def expect(self, condition, what, issue=None):
        super().expect(condition, what, issue=issue)
        self._prove(what)

    def break_here(self):
        if not self.red or self.broken:
            return
        try:
            self.recipe.red(self)
        except Exception as error:
            raise RecipeBlocked('the red run could not break the real thing: '
                                +self.evidence.redactor.exception(error)) from error
        self.broken = True
        self.note('red run: broke the real thing here')

    def note(self,text):
        self.notes.append(self.evidence.redactor.text(text))

    def review(self,reason):
        self.reviews.append(self.evidence.redactor.text(reason))


def subtract(box, holes):
    """Axis-aligned rectangle minus rectangles: the uncovered pieces of box."""
    pieces = [list(box)]
    for hx, hy, hw, hh in holes:
        remaining = []
        for x, y, w, h in pieces:
            if hx >= x+w or hx+hw <= x or hy >= y+h or hy+hh <= y:
                remaining.append([x, y, w, h])
                continue
            top, bottom = max(y, hy), min(y+h, hy+hh)
            if hy > y:
                remaining.append([x, y, w, hy-y])
            if hy+hh < y+h:
                remaining.append([x, hy+hh, w, y+h-hy-hh])
            if hx > x:
                remaining.append([x, top, hx-x, bottom-top])
            if hx+hw < x+w:
                remaining.append([hx+hw, top, x+w-hx-hw, bottom-top])
        pieces = remaining
    return [piece for piece in pieces if piece[2] > 0 and piece[3] > 0]


from .gate import secret_safe_evidence_blockers as _gate  # noqa: E402
DriverContext.live_gate = staticmethod(_gate)


def parse_notifications(text,since=0):
    """Correlate Notify replies and action/close signals by unique bus owner + ID.

    A notice that put.gd itself closed or replaced has 'by': 'put.gd' in its 'closed'. The desktop's reason alone
    doesn't say so: it is 3 also when a tool of the lab closed it.
    """
    import ast
    def strings(block):
        values = re.findall(r'^\s*string ("(?:[^"\\]|\\.)*")\s*$',block,re.M)
        return [ast.literal_eval(v) for v in values]
    blocks = re.split(r'(?m)(?=^(?:method call|method return|signal) )',text)
    rows, pending, active, tokens = [], {}, {}, set()      # tokens: rows whose next click has one
    for block in blocks:
        timestamp = re.search(r'time=([0-9.]+)',block)
        if not timestamp:
            continue
        at = float(timestamp[1])
        sender = re.search(r'\bsender=(\S+)',block)
        if 'member=Notify' in block:
            values = strings(block)
            integers = re.findall(r'^\s*uint32 (\d+)',block,re.M)
            serial = re.search(r'\bserial=(\d+)',block)
            if len(values)>=4 and values[0] in ('put.gd','putgd') and serial and sender:
                actions = re.search(r'array \[\s*(.*?)\s*\]',block,re.S)
                action_strings = strings(actions[1]) if actions else []
                timeout = re.findall(r'^\s*int32 (-?\d+)',block,re.M)
                hints = {}
                for entry in re.findall(r'dict entry\s*\((.*?)\)',block,re.S):
                    key = strings(entry)
                    value = re.search(r'variant\s+(boolean|int32|uint32|byte|double) (true|false|[-0-9.]+)',entry)
                    if key and value:
                        hints[key[0]] = (value[2]=='true' if value[1]=='boolean' else float(value[2]) if value[1]=='double' else int(value[2]))
                row = {'summary':values[2],'body':values[3],'actions':action_strings,'id':None,
                       'sender':sender[1],'server':None,'timeout':int(timeout[-1]) if timeout else None,
                       'hints':hints, 'resident':hints.get('resident',False),
                       'replaces_id':int(integers[0]) if integers else 0,'at':at,
                       'action_events':[], 'closed':None, 'close_calls':[]}
                rows.append(row);pending[(sender[1],serial[1])]=row
        elif block.startswith('method return'):
            serial = re.search(r'\breply_serial=(\d+)',block)
            identity = re.search(r'uint32 (\d+)',block)
            destination = re.search(r'\bdestination=(\S+)',block)
            key = (destination[1],serial[1]) if serial and destination else None
            if identity and sender and key in pending:
                row = pending.pop(key)
                row.update(id=int(identity[1]),server=sender[1])
                previous = active.get((sender[1],row['id']))
                if previous:
                    previous['closed'] = {'at':at,'reason':'replaced',**({'by':'put.gd'} if row['replaces_id']==row['id'] else {})}
                active[(sender[1],row['id'])] = row
        elif sender and 'member=CloseNotification' in block:
            # Also one that comes after the notification has gone: who asked, and when, is for the reader to judge.
            identity = re.search(r'^\s*uint32 (\d+)',block,re.M)
            row = next((row for row in reversed(rows) if identity and row['id'] == int(identity[1])),None)
            if row is not None:
                row['close_calls'].append({'sender':sender[1],'at':at})
        elif sender and any('member='+member in block for member in ('ActivationToken','ActionInvoked','NotificationClosed')):
            integers = re.findall(r'^\s*uint32 (\d+)',block,re.M)
            row = active.get((sender[1],int(integers[0]))) if integers else None
            if row is not None:
                if 'member=ActivationToken' in block:
                    if any(strings(block)):     # only that it came: with the token itself any program could take the focus
                        tokens.add(id(row))
                elif 'member=ActionInvoked' in block:
                    values = strings(block)
                    if values:
                        row['action_events'].append({'action':values[0],'at':at,'activation_token':id(row) in tokens})
                        tokens.discard(id(row))
                elif len(integers)>1:
                    row['closed'] = {'reason':int(integers[1]),'at':at,
                                     **({'by':'put.gd'} if integers[1]=='3' and any(call['sender']==row['sender'] for call in row['close_calls']) else {})}
    return [row for row in rows if row['at']>=since]


class _HeldKeys:
    """``DriverContext.held_keys``: keys down for the with body, then released.

    Armed from before the press until after the release; the release runs in
    a registered ``__exit__``, so no deadline or termination can skip it.
    """

    def __init__(self, ctx, codes):
        self.ctx, self.codes = ctx, codes

    def __enter__(self):
        ctx = self.ctx
        ctx._guard()
        self.guard = armed(ctx.review, label='a held-key release')
        self.guard.__enter__()
        try:
            ctx._held_codes.extend(self.codes)
            # Dispatch can succeed before a reply/deadline failure. Acquisition
            # belongs inside the cleanup scope too.
            with input_release(ctx.review, label='a held-key press'):
                ctx.target.key_state(self.codes, True)
        except BaseException:
            self._abort()
            raise
        return self

    @entry
    def _abort(self):
        self.__exit__(*sys.exc_info())

    @entry
    def __exit__(self, kind, value, traceback):
        ctx = self.ctx
        with critical(ctx.review, failed=kind is not None, label='a held-key release', release=self.guard):
            try:
                release = getattr(ctx.target, 'release_keys', None)
                if release:
                    release(list(reversed(self.codes)))
                else:
                    ctx.target.key_state(list(reversed(self.codes)),False)
            except BaseException:
                ctx._input_poisoned = True
                if kind is None:
                    raise
                ctx.note('held-key release unavailable after interrupted input')
            finally:
                ctx._held_codes = [c for c in ctx._held_codes if c not in self.codes]
        return False

