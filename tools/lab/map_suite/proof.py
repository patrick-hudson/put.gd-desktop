"""How a check of the map suite proves each name it promises, and what that proof depends on.

    from tools.lab.map_suite.proof import proves

    with proves(ctx, 'region.live-mode', 'the saved picture shows what the screen showed', 'saved'):
        ctx.expect(picture == screen, ...)

For every action or check the recipe promises there is one such block around the test that shows it. 'saved' is the
label of a frame, or the name of a file in the check's own folder: what a person would look at. If the test in the
block says no, the run has missed exactly that name; the deliberate failure of the check needs this for each name.
The words must be the same in both runs, so what was measured goes into the test's own message.

It is written beside the run's folder as RUN-proof.json. results.py puts it into the results, and
surface_map/proven.py lets a pass out only with it. A check without such blocks runs as before, but its pass stays here.
"""
import ast
from contextlib import contextmanager
import functools
import hashlib
import json
import os
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[3]
MARKER = 'marker'       # stands for a name: the picture is new (surface_driver/marker.py)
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
    frame = next((f.path for f in reversed(getattr(ctx, 'frames', ())) if f.label == picture), picture)
    more = {'file': str(frame)} if frame and (out / frame).is_file() else {}
    for name in names:
        part = dict(name=name, shown_by=shown_by, **more)
        if part not in found[kind]:     # the same test on another picture, such as the next monitor, keeps both
            found[kind].append(part)
    temporary = Path(str(_file(out)) + '.tmp')
    temporary.write_text(json.dumps(found, indent=1, ensure_ascii=False), encoding='utf-8')
    os.replace(temporary, _file(out))


@contextmanager
def proves(ctx, names, shown_by, picture=None):
    """The test in this block shows NAMES (one or several). PICTURE: the frame or file in which a person can see it."""
    names = [names] if isinstance(names, str) else list(names)
    recipe = getattr(ctx, 'recipe', None)
    promised = {*getattr(recipe, 'interactions', ()), *getattr(recipe, 'checks', ()), MARKER}
    if recipe and set(names) - promised:
        ctx.blocked('the check proves what it does not promise: ' + ', '.join(sorted(set(names) - promised)))
    try:
        yield
    except Exception as error:
        # The innermost block has the test that said no. Anything else that goes wrong is not an answer.
        if getattr(error, 'expected', False) and not getattr(error, 'noted', False):
            _note(ctx, 'missed', names, shown_by, picture)
            error.noted = True
        raise
    _note(ctx, 'shown', names, shown_by, picture)


def read(out):
    """What was proven and what was missed in the run whose folder is OUT."""
    try:
        return json.loads(_file(out).read_text(encoding='utf-8'))
    except FileNotFoundError:
        return {'shown': [], 'missed': []}


def for_row(out, red, kept):
    """A result's `proof`: what a pass showed, or what a failure missed. Its files are copied into the folder KEPT."""
    proof = []
    for part in read(out)['missed' if red else 'shown']:
        part = dict(part)
        if name := part.pop('file', None):
            path = Path(out) / name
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


# ------------------------------------------------------------------ what a check depends on

DRIVER = 'tools/lab/surface_driver/'
CHECKS = 'tools/lab/map_suite/checks/'
FIXTURES = DRIVER + 'fixtures/__init__.py'
# What decides a verdict is followed to its end. Of everything else, such as how a key press reaches a guest, only the
# functions that these files name themselves count: otherwise every change to the driver would end every proof.
FOLLOWED = DRIVER + 'recipes/', DRIVER + 'fixtures/', DRIVER + 'marker.py', DRIVER + 'clips.py', DRIVER + 'seen.py', CHECKS
# What checks get handed; found by the names of their methods.
OBJECTS = {'DriverContext': DRIVER + 'context.py', 'Context': DRIVER + 'api.py', 'Target': DRIVER + 'target.py'}
GUEST = {'Guest': 'tools/lab/map_suite/guest.py'}


class _Module:
    def __init__(self, path):
        self.path, text = path, (ROOT / path).read_text(encoding='utf-8')
        self.lines, self.named, self.imported, self.methods = text.splitlines(), {}, {}, {}
        for node in ast.parse(text).body:
            self._name(node)
        for node in ast.walk(ast.parse(text)):
            if isinstance(node, (ast.Import, ast.ImportFrom)):
                self._import(node)

    def _name(self, node):
        if isinstance(node, (ast.FunctionDef, ast.ClassDef)):
            self.named.setdefault(node.name, []).append(node)
            if isinstance(node, ast.ClassDef):
                self.methods[node.name] = {n.name: n for n in node.body if isinstance(n, ast.FunctionDef)}
        elif isinstance(node, (ast.If, ast.Try)):
            for part in node.body + node.orelse:
                self._name(part)
        elif isinstance(node, (ast.Assign, ast.AnnAssign)):
            for target in getattr(node, 'targets', None) or [node.target]:
                for part in ast.walk(target):
                    if isinstance(part, ast.Name):
                        self.named.setdefault(part.id, []).append(node)

    def _import(self, node):
        if isinstance(node, ast.Import):
            for alias in node.names:
                if alias.asname and (path := _path(alias.name.split('.'))):
                    self.imported[alias.asname] = path, None
            return
        package = self.path.split('/')[:-node.level] if node.level else []
        base = package + (node.module.split('.') if node.module else [])
        for alias in node.names:
            path = _path(base + [alias.name])
            if path or _path(base):
                self.imported[alias.asname or alias.name] = (path, None) if path else (_path(base), alias.name)

    def text(self, node):
        first = min([node.lineno, *(d.lineno for d in getattr(node, 'decorator_list', ()))])
        kept = (line.rstrip() for line in self.lines[first - 1:node.end_lineno])
        return '\n'.join(line for line in kept if line.strip() and not line.lstrip().startswith('#'))


def _path(parts):
    for path in ('/'.join(parts) + '.py', '/'.join([*parts, '__init__.py'])):
        if parts and (ROOT / path).is_file():
            return path
    return None


@functools.cache
def _module(path):
    return _Module(path)


def _uses(module, node):
    """The parts of this repository that NODE names: (file, name in it), or (file, None) for a whole file."""
    called = []
    for part in ast.walk(node):
        if isinstance(part, ast.Name):
            if part.id in module.named:
                yield module.path, part.id
            elif part.id in module.imported:
                yield module.imported[part.id]
        elif isinstance(part, ast.Attribute):
            owner = module.imported.get(part.value.id) if isinstance(part.value, ast.Name) else None
            if owner and owner[1] is None:
                yield owner[0], None if part.attr == '__file__' else part.attr
            for name, path in (GUEST if module.path.startswith(CHECKS) else OBJECTS).items():
                if part.attr in _module(path).methods.get(name, ()):
                    yield path, name + '.' + part.attr
        elif isinstance(part, ast.Constant) and isinstance(part.value, str) and part.value.endswith('.py') and '\n' not in part.value:
            beside = str(Path(module.path).parent / part.value.lstrip('/'))
            if '..' not in beside and (ROOT / beside).is_file():
                yield beside, None
        if isinstance(part, ast.Call):
            if isinstance(part.func, ast.Attribute) and part.func.attr == 'fixture':
                called += part.args[:1]
            called += [k.value for k in part.keywords if k.arg == 'needs']
    if called:
        table = _module(FIXTURES).named['FACTORIES'][0].value
        wanted = {p.value for c in called for p in ast.walk(c) if isinstance(p, ast.Constant)}
        for key, value in zip(table.keys, table.values):
            if key.value in wanted:
                yield FIXTURES, value


@functools.cache
def _parts(path, name):
    """The parts that the function or class NAME in the file PATH uses: {part: its text}. See FOLLOWED."""
    found, open_ = {}, [(path, name)]
    while open_:
        place = open_.pop()
        path, name = place
        key = path, name if isinstance(name, str) or name is None else 'fixture ' + ast.unparse(name)
        if path is None or key in found:
            continue
        module = _module(path)
        if name is None:        # as a module nobody uses anything of it: only a file that is sent somewhere counts
            continue
        if not isinstance(name, str):
            nodes = [name]
        elif '.' in name:
            nodes = [module.methods[name.split('.')[0]][name.split('.')[1]]]
        else:
            nodes = module.named.get(name, [])
        found[key] = '\n'.join(map(module.text, nodes))
        for node in nodes if path.startswith(FOLLOWED) else ():
            for used in _uses(module, node):
                if used[1] is None and used[0] is not None and used[0].endswith('.py') and used not in found:
                    found[used] = '\n'.join(_module(used[0]).lines) if _sent(module, node, used[0]) else ''
                else:
                    open_.append(used)
    return found


def _sent(module, node, path):
    """Whether NODE takes the file PATH itself, to run it elsewhere, and not only a name from it."""
    return any(isinstance(p, ast.Constant) and isinstance(p.value, str) and p.value.endswith(Path(path).name)
               or isinstance(p, ast.Attribute) and p.attr == '__file__' for p in ast.walk(node))


def parts(code, name):
    """_parts of a check: CODE is its file, NAME its name after the dot, or the whole one of a guest check."""
    path = code.partition('@')[0]
    module = _module(path)
    if name in module.named:
        return _parts(path, name)
    for own, nodes in module.named.items():     # a check whose registered name isn't its function's
        for node in nodes:
            if any(isinstance(p, ast.Constant) and p.value == name for d in getattr(node, 'decorator_list', ()) for p in ast.walk(d)):
                return _parts(path, own)
    everything = {}         # a check that a loop registers: whatever its file has
    for own in module.named:
        everything.update(_parts(path, own))
    return everything


def depends(code, name):
    """One value that changes when the check changes, or anything of ours that it uses, down to single functions.
    It follows names in the code. What a name can't show, such as getattr with a computed name, it doesn't see."""
    said = json.dumps(sorted(('%s %s' % key, text) for key, text in parts(code, name).items()))
    return hashlib.sha256(said.encode()).hexdigest()[:40]


def version(code, name):
    """`depends` for a result. Without it, when the code can't be read, the result can't be published as a pass."""
    try:
        return {'depends': depends(code, name)}
    except (OSError, SyntaxError, KeyError):
        return {}


def gives_proof(code, name):
    return ('tools/lab/map_suite/proof.py', 'proves') in parts(code, name)


def has_marker(code, name):
    return any((DRIVER + 'marker.py', way) in parts(code, name) for way in ('fresh', 'recording'))
