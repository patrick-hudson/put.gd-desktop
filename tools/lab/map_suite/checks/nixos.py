"""NixOS: put.gd from its flake, and the AppImage on a system with nix-ld or with appimage-run."""
import time

from tools.lab import lab
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import about, install_file, program, ready_to_use, start
from tools.lab.map_suite.checks.lifecycle import hidden_entry
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.nixos import other_system, system_now

NIXOS = ('nixos-hyprland-wayland',)
BAR = 31        # the top panel, with its clock and tray


def version(g):
    """What put.gd calls itself: a Nix build is named by its commit alone (docs/release/release.md)."""
    return '0.0.0-dev+Nix.' + g.commit()[:12] if g.package == 'nix' else g.version


def picture_from(g, path, name):
    from PIL import Image
    lab.get(g.run, path, g.check_out / name, timeout=120)
    with Image.open(g.check_out / name) as image:
        return image.convert('RGB')


def screen(g, name, still=True):
    """What the desktop shows; STILL waits until two looks in a row are the same below the panel."""
    from PIL import Image, ImageChops
    before = None
    for _ in range(20):
        g.frame(name)
        with Image.open(g.check_out / (name + '.png')) as image:
            now = image.convert('RGB').crop((0, BAR, *image.size))
        if not still or before is not None and ImageChops.difference(before, now).getbbox() is None:
            return now
        before = now
        time.sleep(1)
    raise CouldntRun('the desktop does not stand still')


def apart(one, other, more_than=0):
    """The box in which two pictures differ, and the share of their pixels that do."""
    from PIL import ImageChops
    changed = ImageChops.difference(one, other).convert('L').point(lambda v: 255 if v > more_than else 0)
    return changed.getbbox(), changed.histogram()[255] / (one.width * one.height)


def captures(g):
    """A picture of the desktop is what the screen showed, but for the pointer; the file it was saved to."""
    shown = screen(g, 'screen')
    g.expect_lab(len(shown.getcolors(1 << 24)) > 500, 'the desktop shows too little to compare')
    g.ask('capture')
    saved = g.ask('newest')
    image = picture_from(g, saved['path'], 'captured.png')
    g.expect(image.size == (shown.width, shown.height + BAR), 'the capture is %dx%d, the screen %dx%d' % (*image.size, shown.width, shown.height + BAR))
    box, share = apart(shown, image.crop((0, BAR, *image.size)))
    g.keep('capture', dict(saved, size=image.size, differs=box, share=share))
    g.expect(box is None or box[2] - box[0] <= 48 and box[3] - box[1] <= 48, 'the capture is not what the screen showed; it differs in %s' % (box,))
    return saved


def records(g):
    """A clip of the desktop shows the test pattern that was playing, and it moves."""
    g.ask('open', line='ffplay -loglevel quiet -f lavfi -i testsrc2=size=640x480:rate=30')
    time.sleep(4)
    shown = screen(g, 'playing', still=False)
    said = g.ask('record', seconds=4, save='map-check/clip.mp4')
    g.keep('record', said)
    g.expect(said['state'] == 'reviewing', 'the recording ended %s: %s' % (said['state'], said['error']))
    g.ssh('cd "$HOME/map-check" && for t in 1 3; do ffmpeg -loglevel error -y -ss $t -i clip.mp4 -frames:v 1 clip-$t.png; done')
    one, two = (picture_from(g, 'map-check/clip-%d.png' % t, 'clip-%d.png' % t) for t in (1, 3))
    g.expect(one.size == (shown.width, shown.height + BAR), 'the clip is %dx%d' % one.size)
    one, two = (image.crop((0, BAR, *image.size)) for image in (one, two))
    moved, wrong = apart(one, two, 40)[1], apart(one, shown, 40)[1]
    g.keep('clip', dict(moved=moved, notLikeTheScreen=wrong))
    g.expect(moved > .002, 'nothing moves in the clip')
    g.expect(wrong < .25, 'the clip does not show what the screen did')


def uploads(g, saved):
    """The capture arrives on the test server byte for byte."""
    g.ask('seed', capture=False, timeout=180)
    link = g.ask('upload', path=saved['path'])
    got = g.keep('upload', dict(link=link, **g.ask('link', url=link)))
    g.expect(got['status'] == 200 and got['sha256'] == saved['sha256'], 'the uploaded file is not the capture')


def after_login(g, broken):
    """Launch at login on, a real restart, and the put.gd that is running then."""
    startup = g.ask('launch_at_login')
    broken()
    g.reboot()
    running = g.ask('processes', wait=30)
    g.keep('login', dict(startup=startup, system=system_now(g), processes=running))
    g.expect(running, 'put.gd did not start at login')
    said = g.ask('ready')
    g.expect('--background' in running[0]['arguments'], 'put.gd did not start in the background')
    g.expect(said['build']['version'] == version(g), 'put.gd says it is ' + said['build']['version'])
    g.frame('after-login')
    return said


def no_support(g):
    """The system starts again without any way to run an AppImage."""
    other_system(g, 'none')


def appimage(g):
    g.ask('patch', change=dict(archive=dict(keepUploads=True, root=g.home + '/map-check/archive'),
                               actions=dict(desktop=dict(destination='local', profileId=None)), preferences=dict(uploadClipboardBehavior='list')))
    after_login(g, g.break_here)
    saved = captures(g)
    records(g)
    uploads(g, saved)


@guest_check('nixos.appimage', packages=('appimage',), desktops=NIXOS, red=no_support, timeout=1500)
def with_nix_ld(g):
    ready_to_use(g)
    g.expect_lab(g.ssh('[ -e /run/current-system/sw/share/nix-ld ] && echo yes; true').strip() == 'yes', 'the guest has no nix-ld')
    start(g)
    appimage(g)
    return 'With nix-ld, the AppImage started at login, and a capture, a recording and an upload were right.'


@guest_check('nixos.appimage-run', packages=('appimage',), desktops=NIXOS, red=no_support, timeout=1800)
def with_appimage_run(g):
    ready_to_use(g)
    system = other_system(g, 'appimage-run')
    g.reboot()
    g.expect_lab(system_now(g) == system and g.ssh('[ -e /run/current-system/sw/share/nix-ld ] || echo gone').strip() == 'gone',
                 'the guest did not start the system with appimage-run')
    start(g)
    appimage(g)
    return 'With appimage-run alone, the AppImage started at login, and a capture, a recording and an upload were right.'


@guest_check('nixos.flake', packages=('nix',), desktops=NIXOS, red=hidden_entry, timeout=1500)
def flake(g):
    commit = g.commit()
    package = g.keep('package', install_file(g)[1])
    own = g.json(program(g) + ' --version-json')
    g.expect(own['version'] == version(g) and own['gitCommit'] == commit, 'the command line says %s, %s' % (own['version'], own['gitCommit'][:12]))
    start(g)
    g.keep('about', about(g))
    refused = g.ask('refusal')
    g.ask('close_window', title='About put.gd')
    g.ask('call', method='ui.show', params={'view': 'updates'})
    g.ask('window', title='put.gd')
    g.frame('updates')
    # A screen reader only gets the name of this line (#2862), so its words are read off the picture.
    words = ' '.join(g.ssh('tesseract "%s" - 2>/dev/null' % g.put(g.check_out / 'updates.png')).split())
    g.keep('update', dict(refused=refused, shown=words))
    g.expect(refused, 'put.gd updated a Nix build by itself')
    g.expect('put.gd through your Nix profile' in words, 'Settings do not say that Nix updates put.gd')
    said = after_login(g, g.break_here)
    running = said['processes'][0]['program']
    g.expect(running.startswith(package['installedPath'] + '/'), 'the put.gd that started at login is not the one from the flake')
    return 'The flake build of this release names its commit in About and on the command line, leaves updates to Nix, and started at login.'
