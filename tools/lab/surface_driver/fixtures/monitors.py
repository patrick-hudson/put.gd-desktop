"""Two monitors, each showing its own numbered picture that the host can compute exactly."""
import json
import time
from pathlib import Path

from tools.lab import lab, multi_output_fixture as pattern

from ..api import RecipeBlocked
from ..catalog import image_modules
from .base import Fixture

SOURCE = Path(pattern.__file__)


def second_monitor(scope):
    """two_monitors() with the picture on monitor 2 alone: monitor 1 keeps its panel and windows."""
    return two_monitors(scope, (1,))


def every_monitor(scope):
    """two_monitors() on however many monitors a guest or a Hyprland desktop has, each with its own picture."""
    return two_monitors(scope, None)


# Plasma holds its banners back while this runs. One of its own, "Notifications", lay in a corner of a captured selection for a
# moment, and the picture was right about that (Kubuntu, 2026-12-22).
NO_BANNERS = '''from gi.repository import Gio, GLib
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
name = 'org.freedesktop.Notifications'
bus.call_sync(name, '/org/freedesktop/Notifications', name, 'Inhibit', GLib.Variant('(ssa{sv})', ('putgd-lab', 'a check compares pictures', {})), None, 0, 5000)
GLib.MainLoop().run()
'''


def plasma_panel(ctx, hiding):
    """Set when Plasma's panel hides. Fedora and Aurora call Plasma's command qdbus-qt6. On Aurora nobody saw that it wasn't found, and
    the panel lay over the picture that put.gd was compared with (2026-12-23), so without it nothing is compared."""
    done = ctx.shell('for q in qdbus6 qdbus-qt6; do command -v $q >/dev/null && exec $q org.kde.plasmashell /PlasmaShell org.kde.PlasmaShell.evaluateScript '
                     '"panels().forEach(p => p.hiding = \'%s\')"; done; echo "no qdbus6 and no qdbus-qt6" >&2; exit 127' % hiding)
    if done['returncode']:
        raise RecipeBlocked("Plasma's panel did not take its setting: " + done['stderr'].strip()[-200:])


def reach(desktop):
    """How far the pointer that Hyprland draws reaches to the right of its point and below it: Omarchy's arrow, and the larger drop of a
    Hyprland without a pointer theme (#3398)."""
    return (17, 26) if 'omarchy' in desktop else (23, 30)


def pointer_box(desktop, rect, at, on_screen=False):
    """Where in a picture of RECT this guest's own compositor may have drawn the pointer, which is at the point AT of the desktop, or None.

    Hyprland draws the pointer into the screen where there is no hardware one, as in a VM, and then
    gives it to every capture tool (grim too). Only there, only this box may differ from the screen.

    ON_SCREEN: the picture is the guest's screen itself, not one of put.gd's. A recording makes Budgie's compositor draw the pointer
    into the screen, and it goes on until the pointer changes its shape (wlroots' types/output/cursor.c; seen 2026-12-23).
    """
    budgie = on_screen and 'budgie' in desktop
    if 'hyprland' not in desktop and not budgie:
        return None
    x, y = at[0] - rect[0], at[1] - rect[1]
    right, below = (15, 24) if budgie else reach(desktop)
    return (x - 3, y - 3, x + right, y + below)


def two_monitors(scope, covered=(0, 1)):
    """monitors, settle(), set(**scene), drawn(image, head), solid(image, head, size), pill(image, head), expected(rect, **scene),
    move(head, x, y), point_at_square(head), place(spec).

    place() needs a guest, whose monitors belong to the VM.
    """
    ctx = scope.ctx
    target = ctx.target
    heads = target.info.get('heads', [])
    if covered is not None and (target.physical or len(heads) != 2):
        raise RecipeBlocked('needs a guest started with two monitors (lab.py launch --heads 2 --layout ...)')
    hyprland = 'hyprland' in ctx.environment['desktop']
    if target.physical and not hyprland:
        raise RecipeBlocked('only a Hyprland desktop tells its monitors here')
    wall = Fixture(scene={**pattern.SCENE}, hover=())
    screens = ctx.profile.get('screens')

    def read_layout():
        if hyprland:
            found = lab.parse_hyprctl(json.loads(ctx.shell('hyprctl -i 0 -j monitors all')['stdout']))
        else:
            found = lab.guest_outputs(target.run, lab.layout_backend(lab.load_profile(target.info['profile'])))
        outputs = [o for o in found['outputs'] if o.get('enabled')]
        if (covered is not None and len(outputs) != 2) or not outputs or any(o.get('scale', 1) != 1 for o in outputs):
            raise RecipeBlocked('needs ' + ('exactly two' if covered is not None else 'its') + ' enabled monitors at scale 1')
        wall['monitors'] = [{k: o[k] for k in ('x', 'y', 'width', 'height')} for o in outputs]
        ctx.profile['screens'] = [dict(m, head=head, scale=1) for head, m in enumerate(wall.monitors)]
        # Input is scaled to the whole desktop, whose size this layout sets.
        target._outputs = None

    def place(spec):
        result = lab.layout(target.run, spec)
        if not result['ok']:
            raise RecipeBlocked('the guest did not take the monitor layout ' + spec)
        read_layout()

    if target.info.get('head_layout'):
        original = lab.format_layout(lab.parse_layout(target.info['head_layout']))
        scope.defer('monitor layout', lambda: place(original) if wall.get('moved') else None, priority=-100)
    scope.defer('screens', lambda: ctx.profile.__setitem__('screens', screens) if screens else ctx.profile.pop('screens', None),
                priority=-200)
    read_layout()
    only = [] if covered is None or len(covered) == 2 else ['--monitor', str(covered[0] + 1)]
    covered = tuple(range(len(wall.monitors))) if covered is None else covered
    # An idle guest may have put its displays to sleep; a key press wakes them.
    target.key(['shift'])
    if 'gnome' in ctx.environment['desktop']:
        # After a login Fedora's GNOME opens its overview, which a user leaves first.
        ctx.shell('gdbus call --session --dest org.gnome.Shell --object-path /org/putgd/LabWitness --method org.putgd.LabWitness.HideOverview')

    if 'kde' in ctx.environment['desktop'] and 0 in covered:
        # Plasma draws its panel over a full-screen window that isn't the active one, unless the panel makes room.
        plasma_panel(ctx, 'dodgewindows')
        scope.defer('panel', lambda: plasma_panel(ctx, 'none'))

    scope.initialize()
    if 'kde' in ctx.environment['desktop']:
        scope.launch(['python3', '-c', NO_BANNERS], name='no-banners')
    script, output = scope.root + '/pattern.py', scope.root + '/pattern'
    scope.write(script, SOURCE.read_bytes())
    scope.launch(['python3', script, '--output', output, '--named', *only],
                 name='pattern',
                 environment={'GDK_BACKEND': 'x11' if ctx.profile['session'] == 'x11' else 'wayland'})

    def read(name):
        reply = ctx.shell('cat ' + output + '/' + name)
        return json.loads(reply['stdout']) if reply['returncode'] == 0 else None
    ready = ctx.wait(lambda: read('ready.json'), 'the monitors show their picture', timeout=20, interval=.5)
    shown = [{k: m[k] for k in ('x', 'y', 'width', 'height')} for m in ready['monitors']]
    if shown != [wall.monitors[head] for head in covered]:
        raise RecipeBlocked('the picture covers ' + json.dumps(shown) + ', the monitors are ' + json.dumps(wall.monitors))

    def picture(head):
        m = wall.monitors[head]
        return pattern.expected_picture(wall.monitors, [m[k] for k in ('x', 'y', 'width', 'height')], wall.hover, wall['scene'])

    def difference(image, head):
        """Box and share of IMAGE that is not what this monitor should be showing now."""
        _, ImageChops, _ = image_modules()
        expected = picture(head).convert('RGB')
        if image.size != expected.size:
            return (0, 0, *image.size), 1.0
        changed = ImageChops.difference(image.convert('RGB'), expected).convert('L').point(lambda v: 255 if v > 8 else 0)
        return changed.getbbox(), changed.histogram()[255] / (image.width * image.height)

    def solid(image, head, size, level=8, expected=None):
        """Box of what covers this monitor's picture and is at least SIZE (odd) pixels wide and high, or None.

        Smaller changes are the pointer, an outline, or a video codec's softened edges.
        """
        from PIL import ImageFilter
        _, ImageChops, _ = image_modules()
        changed = ImageChops.difference(image.convert('RGB'), (expected or picture(head)).convert('RGB')).convert('L').point(
            lambda v: 255 if v > level else 0)
        return changed.filter(ImageFilter.MinFilter(size)).filter(ImageFilter.MaxFilter(size)).getbbox()

    def drawn(image, head=0):
        # The display also shows the pointer, and may show a small notice; neither hides the picture.
        return difference(image, head)[1] < .02

    def pill(image, head):
        """Box of what is drawn over the top centre of this monitor, where put.gd shows its pill, or None."""
        _, ImageChops, _ = image_modules()
        x = image.width // 4
        strip = (x, 0, image.width - x, 96)
        shown, expected = image.convert('RGB').crop(strip), picture(head).convert('RGB').crop(strip)
        box = ImageChops.difference(shown, expected).convert('L').point(lambda v: 255 if v > 8 else 0).getbbox()
        return box and (box[0] + x, box[1], box[2] + x, box[3])

    def scene(settled=True, **changes):
        """Change the pictures, both monitors at once. SETTLED=False returns once the change is asked for."""
        wall['scene'] = {**wall['scene'], **changes}
        scope.python('from pathlib import Path\nimport os\np=Path(%r)\nt=p.with_suffix(".new")\nt.write_text(%r)\nos.replace(t,p)\n'
                     % (output + '/scene.json', json.dumps(wall['scene'])))
        if not settled:
            return
        ctx.wait(lambda: read('scene-drawn.json') == wall['scene'], 'the monitors changed their picture', interval=.2)
        settle()

    def changed_at():
        """When the pictures last changed, by the guest's clock."""
        return float(ctx.shell('stat -c %.3Y ' + output + '/scene-drawn.json')['stdout'])

    def settle():
        ctx.wait(lambda: all(drawn(target.capture_image(head), head) for head in covered),
                 'each covered monitor shows its own picture and nothing else', timeout=15, interval=.4)

    def move(head, x, y):
        """Real pointer movement to a point on one monitor; HOVER follows it.

        Two steps, so the pointer moves even when it is there already: Plasma, Budgie and Hyprland call the
        monitor active where the pointer last moved or a window was last picked (#2934).
        """
        m = wall.monitors[head]
        for step in (8, 0):
            target.pointer(x + step, y, m['width'], m['height'], head=head)
            time.sleep(.05)
        wall['pointer'] = (m['x'] + x, m['y'] + y)
        hx, hy, hw, hh = pattern.HOVER
        wall['hover'] = (head,) if hx <= x < hx + hw and hy <= y < hy + hh else ()

    def drawn_pointer(rect, at=None, on_screen=False):
        """pointer_box() for a picture of RECT. AT: the pointer's point on the desktop, else where move() left it."""
        at = at or wall.get('pointer')
        return pointer_box(ctx.environment['desktop'], rect, at, on_screen) if at else None

    def point_at_square(head):
        """Point at the square that lights up while it is pointed at, and see it light up."""
        hx, hy, hw, hh = pattern.HOVER
        x, y = hx + hw // 2, hy + hh // 2
        # From outside, so the app sees the pointer come in.
        for step in (2 * hw, 0, 3):   # each on its own: moves in one go may only tell the app that the pointer came in
            move(head, x + step, y)
            time.sleep(.2)
        def lit():
            box = difference(target.capture_image(head), head)[0]
            return box is None or not (box[0] < hx + hw and box[1] < hy + hh and box[2] > hx and box[3] > hy) or (
                hyprland and all(size <= most + 3 for size, most in zip((box[2] - box[0], box[3] - box[1]), reach(ctx.environment['desktop']))))
        ctx.wait(lit, 'the square under the pointer lights up', timeout=8, interval=.4)

    def moved(spec):
        wall['moved'] = True
        place(spec)

    def expected(rect, **changes):
        """The picture of RECT, a rectangle of the whole desktop, with this scene instead of the usual one."""
        return pattern.expected_picture(wall.monitors, rect, wall.hover, {**pattern.SCENE, **changes})

    wall.update(settle=settle, changed_at=changed_at, set=scene, drawn=drawn, solid=solid, pill=pill, difference=difference, expected=expected, move=move, point_at_square=point_at_square, drawn_pointer=drawn_pointer, place=moved)
    settle()
    return wall
