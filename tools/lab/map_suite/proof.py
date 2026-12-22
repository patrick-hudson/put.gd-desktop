"""How a check of the map suite proves each name it promises, and what that proof depends on.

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
import ast
from contextlib import contextmanager
import functools
import hashlib
import json
import os
from pathlib import Path
import re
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
    person can see it."""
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


def for_row(out, red, kept):
    """A result's `proof`: what a pass showed, or what a failure missed. Its files are copied into the folder KEPT."""
    proof = []
    for part in read(out)['missed' if red else 'shown']:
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


# ------------------------------------------------------------------ what a check depends on

DRIVER = 'tools/lab/surface_driver/'
SUITE = 'tools/lab/map_suite/'
CHECKS, IN_GUEST = SUITE + 'checks/', SUITE + 'in_guest.py'
FIXTURES = DRIVER + 'fixtures/__init__.py'
# Everything of ours that a check uses is followed to its end, except in these files: they bring a key press to a desktop,
# start a guest or keep files, and only the functions that a check or its helpers name themselves count there. Otherwise
# every change to the driver would end every proof. A new file is followed unless it is added here.
PLUMBING = (*(DRIVER + name + '.py' for name in ('api', 'appimage', 'context', 'critical', 'probe', 'profiles', 'receipts', 'redact', 'run', 'target')),
            *(SUITE + name + '.py' for name in ('api', 'guard', 'guest', 'machine', 'proof', 'suite')), 'tools/lab/surface_map/',
            *('tools/lab/' + name + '.py' for name in ('desktop_lock', 'lab', 'nightly_nix', 'overlay_cleanup', 'proton_lab', 'provision_live_credentials')))
# What checks get handed; found by the names of their methods.
OBJECTS = {'DriverContext': DRIVER + 'context.py', 'Context': DRIVER + 'api.py', 'Target': DRIVER + 'target.py'}
GUEST = {'Guest': SUITE + 'guest.py'}
WHOLE = None        # instead of a name: the file itself, which is sent somewhere or loaded there


class _Module:
    def __init__(self, path):
        self.path, self.source = path, (ROOT / path).read_text(encoding='utf-8')
        text = self.source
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
                if path := _path(alias.name.split('.')):
                    self.imported[alias.asname or alias.name] = path, WHOLE
            return
        package = self.path.split('/')[:-node.level] if node.level else []
        base = package + (node.module.split('.') if node.module else [])
        for alias in node.names:
            path = _path(base + [alias.name])
            if path or _path(base):
                self.imported[alias.asname or alias.name] = (path, WHOLE) if path else (_path(base), alias.name)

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


def _dotted(node):
    """a.b.c as text, or None for anything else."""
    if isinstance(node, ast.Attribute):
        return (left := _dotted(node.value)) and left + '.' + node.attr
    return node.id if isinstance(node, ast.Name) else None


def _file_of(module, node, deep=0, local=()):
    """The path that the expression NODE gives, from the top of this repository, such as HERE.parents[1] / 'clips.py'.
    LOCAL: the values of the names of the function around it."""
    if deep > 9:
        return None
    of = lambda part: _file_of(module, part, deep + 1, local)
    if isinstance(node, ast.Name):
        if node.id == '__file__':
            return Path(module.path)
        if node.id in local:
            return of(local[node.id])
        if owner := module.imported.get(node.id):
            return _file_of(_module(owner[0]), ast.Name(owner[1]), deep + 1) if owner[1] is not WHOLE else None
        nodes = module.named.get(node.id, [])
        return of(nodes[0].value) if len(nodes) == 1 and isinstance(nodes[0], ast.Assign) else None
    if isinstance(node, ast.Attribute):
        owner = module.imported.get(_dotted(node.value))
        if owner and owner[1] is WHOLE:
            return Path(owner[0]) if node.attr == '__file__' else _file_of(_module(owner[0]), ast.Name(node.attr), deep + 1)
        return path.parent if node.attr == 'parent' and (path := of(node.value)) else None
    if isinstance(node, ast.Subscript) and isinstance(node.value, ast.Attribute) and node.value.attr == 'parents':
        path, number = of(node.value.value), getattr(node.slice, 'value', None)
        return path.parents[number] if path and type(number) is int and 0 <= number < len(path.parents) else None
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Div) and isinstance(node.right, ast.Constant) and type(node.right.value) is str:
        return path / node.right.value if (path := of(node.left)) else None
    if isinstance(node, ast.Call):
        if isinstance(node.func, ast.Attribute):
            path = of(node.func.value)
            if path and node.func.attr == 'with_name' and node.args and type(getattr(node.args[0], 'value', None)) is str:
                return path.with_name(node.args[0].value)
            return path if node.func.attr in ('resolve', 'absolute') else None
        return of(node.args[0]) if _dotted(node.func) in ('Path', 'str') and len(node.args) == 1 else None
    return None


def _command(module, node):
    """What the call NODE runs inside a guest: (in_guest.py, the function), or the whole file if that can't be read."""
    said = node.args[0].value if node.args and isinstance(node.args[0], ast.Constant) else None
    table = _module(IN_GUEST).named['COMMANDS'][0].value
    return IN_GUEST, next((k.value.id if isinstance(k.value, ast.Name) else k.value for k in table.keywords if k.arg == said), WHOLE)


def _uses(module, node):
    """The parts of this repository that NODE names: (file, name in it), or (file, WHOLE)."""
    called, inside, owners = [], set(), {id(p.value) for p in ast.walk(node) if isinstance(p, ast.Attribute)}
    local = {p.targets[0].id: p.value for p in ast.walk(node) if isinstance(p, ast.Assign) and isinstance(p.targets[0], ast.Name)
             } if isinstance(node, ast.FunctionDef) else {}
    for part in ast.walk(node):
        if isinstance(part, ast.Name):
            if part.id in module.named:
                yield module.path, part.id
            elif part.id in module.imported and (module.imported[part.id][1] is not WHOLE or id(part) not in owners):
                yield module.imported[part.id]
        elif isinstance(part, ast.Attribute):
            owner = module.imported.get(_dotted(part.value))
            if owner and owner[1] is WHOLE and part.attr != '__file__':
                yield owner[0], part.attr
            for name, path in (GUEST if module.path.startswith(SUITE) else OBJECTS).items():
                if part.attr in _module(path).methods.get(name, ()):
                    yield path, name + '.' + part.attr
        elif isinstance(part, ast.Constant) and isinstance(part.value, str):
            beside = str(Path(module.path).parent / part.value.lstrip('/'))
            if part.value.endswith('.py') and '\n' not in part.value and '..' not in beside and (ROOT / beside).is_file():
                yield beside, WHOLE
            elif module.path == IN_GUEST and part.value.endswith('.py'):    # guest.clean() has put it there
                yield from (sent for sent in _uses(_module(GUEST['Guest']), _module(GUEST['Guest']).named['clean'][0])
                            if sent[1] is WHOLE and sent[0].endswith('/' + part.value))
            if module.path.startswith(SUITE) and 'in_guest.py ' in part.value:
                yield IN_GUEST, WHOLE
        if id(part) not in inside and (path := _file_of(module, part, local=local)) and not isinstance(part, ast.Name):
            inside.update(map(id, ast.walk(part)))      # it is one expression: its beginning, often __file__, is not meant
            if '..' not in path.parts and not path.is_absolute() and (ROOT / path).is_file():
                yield str(path), WHOLE
        if isinstance(part, ast.Call):
            if isinstance(part.func, ast.Attribute) and part.func.attr == 'fixture':
                called += part.args[:1]
            elif isinstance(part.func, ast.Attribute) and part.func.attr == 'ask' and module.path.startswith(SUITE):
                yield _command(module, part)
            called += [k.value for k in part.keywords if k.arg == 'needs']
    if called and not module.path.startswith(SUITE):
        table = _module(FIXTURES).named['FACTORIES'][0].value
        wanted = {p.value for c in called for p in ast.walk(c) if isinstance(p, ast.Constant)}
        for key, value in zip(table.keys, table.values):
            if key.value in wanted:
                yield FIXTURES, value


@functools.cache
def _parts(path, name):
    """The parts that the function or class NAME in the file PATH uses: {part: its text}. See PLUMBING."""
    found, open_ = {}, [(path, name)]
    while open_:
        path, name = open_.pop()
        if name is WHOLE:
            data = (ROOT / path).read_bytes()
            if (path, '') not in found and path.endswith('.nix'):       # it takes in others by their relative path
                beside = (os.path.normpath(Path(path).parent / name) for name in re.findall(r'\.\.?/[\w./-]+\.nix\b', data.decode('utf-8')))
                open_ += [(p, WHOLE) for p in beside if not p.startswith('..') and (ROOT / p).is_file()]
            found[path, ''] = hashlib.sha256(data).hexdigest()
            continue
        module = _module(path)
        key = path, name if isinstance(name, str) else 'part ' + ast.get_source_segment(module.source, name)
        if key in found:
            continue
        if not isinstance(name, str):
            nodes = [name]
        elif '.' in name:
            nodes = [module.methods[name.split('.')[0]][name.split('.')[1]]]
        else:
            nodes = module.named.get(name, [])
            if not nodes and name in module.imported:       # another file's, passed on by this one
                open_.append(module.imported[name])
        found[key] = '\n'.join(map(module.text, nodes)) if isinstance(name, str) else key[1]
        for node in () if path.startswith(PLUMBING) else nodes:
            open_ += _uses(module, node)
    return found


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


def name_in(code, recipe):
    """The name of the check RECIPE in its file: a guest check's is the whole one, a driver recipe's comes after the dot."""
    return recipe if code.startswith(CHECKS) else recipe.partition('.')[2]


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
