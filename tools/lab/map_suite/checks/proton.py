"""Proton Drive in Settings, with the lab's own Proton account, on loan to the guest.

Only map_suite/proton.py runs these, each check and all its deliberate failures in one loan. put.gd is installed already.

put.gd can delete nothing at Proton. So the pictures are few and tiny, the folders of earlier runs are used again, and a deliberate
failure runs only the part that it belongs to. Every link is taken back before the session goes home. No picture of Settings is
looked at, because it shows the name of the account; what is kept says yes, no and numbers, and no name of a picture or a folder.
"""
import contextlib
import datetime as dt
import functools
import time

from tools.lab import lab
from tools.lab.map_suite.api import CouldntRun
from tools.lab.map_suite.app import start
from tools.lab.map_suite.guest import guest_check
from tools.lab.map_suite.proof import proves
from tools.lab.map_suite.proton import RATE, SENT, clean, offline, slowed, tell, time_for_links

PACKAGES = ('deb', 'rpm', 'appimage')
SETTINGS, NEW_FOLDER = 'put.gd', 'New Proton folder — put.gd'      # the first has History too
QUESTION = 'Revoke share link — put.gd'
LABEL, RADIO, SPIN = ['label'], ['radio button'], ['spin button', 'spin box']     # Qt says the second
BUTTON, FIELD = ['push button', 'button', 'toggle button'], ['password text', 'text', 'entry']
KEYS = {'-': ['minus']}
PASSWORD = 'open-sesame-7'      # nothing but a made-up word for links that are gone a minute later


def only(g, *reds):
    """Whether this part belongs to the run: to every ordinary one, and to the deliberate failures that break it."""
    return g.red is None or g.red in reds


def type_in(g, text):
    for letter in text:
        g.key(*KEYS.get(letter) or (['shift', letter.lower()] if letter.isupper() else [letter]))


def wheel(g, way, turns=2, down_to=50):
    """Over the right edge of the window, where nothing takes the wheel for itself; DOWN_TO per cent of the screen's height.

    Plasma shows its notifications there, such as the one of a finished upload, and none of them goes while the mouse is on it."""
    width, height = g.screen().size
    place = width * 9 // 10, height * down_to // 100
    look = functools.partial(g.ask, 'reached', title=SETTINGS, x=place[0], y=place[1], width=width, height=height)
    if not look()['reached']:
        lab.pointer(g.run, width * 3 // 10, height // 2, width, height)
        found = look(seconds=30)
        g.expect_lab(found['reached'], 'something stays over the place where the wheel turns the page: ' + (found.get('program') or 'no window of a known program'))
    lab.pointer(g.run, *place, width, height)
    for down in (True, False) * turns:
        lab.pointer(g.run, *place, width, height, down=down, button='wheel-' + way)
    time.sleep(.4)


def in_view(g, name, roles, **where):
    """Bring this control of Settings, or of the details in History, to the middle of the window, or as near to it as the page goes.

    At the lower edge the page is cut off. A control above the page still has a place, but there the bar at the top gets the click."""
    before = None
    for turn in range(40):
        try:
            place = g.ask('spot', title=SETTINGS, name=name, roles=roles, seconds=1)
        except CouldntRun:
            if turn == 39:
                raise
            wheel(g, 'down' if turn < 15 else 'up', **where)     # first further down, and then all the way back
            before = None
            continue
        high = place['y'] < place['height'] * .2
        if not high and place['y'] <= place['height'] * .55 or place['y'] == before:
            break
        before = place['y']
        wheel(g, 'up' if high else 'down', **where)
    g.expect_lab(place['y'] >= place['height'] * .14, 'a control of Settings stays behind the bar at the top')


def press(g, name, roles, window=SETTINGS, **where):
    if window == SETTINGS:
        in_view(g, name, roles, **where)
    g.click(window, name, roles=roles)


def fill(g, name, roles, text):
    press(g, name, roles)
    g.key('ctrl', 'a')
    type_in(g, text)
    time.sleep(.3)


def open_destination(g):
    """Settings on the Proton destination, once it has asked Proton for the folders, or given up."""
    g.ask('call', method='ui.show', params={'view': 'destinations'})
    time.sleep(3)
    return settled(g)


def settled(g, seconds=100):
    end = time.monotonic() + seconds
    while (found := tell(g, 'shown'))['busy']:
        g.expect_lab(time.monotonic() < end, 'Proton did not answer in %d seconds' % seconds)
        time.sleep(1)
    return found


def kept(g, seconds=15, **wanted):
    """What put.gd has saved for the destination, once it is what was just chosen."""
    end = time.monotonic() + seconds
    while any((found := tell(g, 'saved'))[key] != value for key, value in wanted.items()) and time.monotonic() < end:
        time.sleep(1)
    return found


def choose(g, name):
    """Open the list Upload folder with the mouse, type the name of a folder and take it.

    The list is called like the folder that it shows, so it is found by the words beside it."""
    in_view(g, 'Upload folder', LABEL)
    place = g.ask('spot', title=SETTINGS, name='Upload folder', roles=LABEL)
    g.click_at(place['width'] * 55 // 100, place['y'], place['width'], place['height'])
    time.sleep(.8)
    type_in(g, name)
    time.sleep(.3)
    g.key('ret')
    time.sleep(1)


def tidied(steps):
    """A check that takes its links back, however it ends, also if it should have made none. What it says of an error has no name or link."""
    @functools.wraps(steps)
    def check(g):
        try:
            return steps(g)
        except Exception as error:
            error.args = tuple(clean(word) for word in error.args)
            raise
        finally:
            left = []

            def links():
                if (g.check_out / SENT).exists():
                    if not g.ask('processes'):
                        start(g)        # it ended by itself, and its History still knows the links
                    left.append(tell(g, 'tidy', **time_for_links(g)))
                    g.keep('links-left', left[0])
            wrong = g.tidying(links)
            if (g.check_out / SENT).exists() and not (left and left[0]['left'] == 0):
                raise CouldntRun('a share link of this check may still be open')
            if wrong:
                raise wrong     # the next check would have no network
    return check


# --- the folder

def still_offline(g):
    """Proton stays out of reach while Refresh folders is pressed."""
    g.stays_offline = True


def never_made(g):
    """The new folder never gets to Proton: the network goes away just before Create folder."""
    g.stays_offline = True


def another_folder(g):
    """Uploads go to another folder than the one that was chosen."""
    tell(g, 'select', name=g.other_folder)


@guest_check('proton.folder', packages=PACKAGES, timeout=900, lent=True, red=(still_offline, never_made, another_folder),
             interactions=('destinations.proton-folder',), checks=())
@tidied
def folder(g):
    start(g)
    names = tell(g, 'connect', deadline=20000, folder=not only(g, still_offline))['folders']
    wanted, g.other_folder, g.stays_offline = names[1], names[0], False
    if only(g, still_offline):
        # Settings asks for the folders by itself when it opens. Without a network it gets none.
        with offline(g):
            open_destination(g)
            g.break_here(still_offline)
            if g.stays_offline:
                press(g, 'Refresh folders', BUTTON)
                settled(g)
        if not g.stays_offline:
            choose(g, wanted)
            g.expect_lab(tell(g, 'shown')['folder'] != wanted, 'the folders were there before Refresh folders was pressed')
            press(g, 'Refresh folders', BUTTON)
            settled(g)
        choose(g, wanted)
        listed = dict(shown=tell(g, 'shown')['folder'] == wanted, saved=kept(g, folder=wanted)['folder'] == wanted)
        g.keep('refreshed', listed)
        with proves(g, 'destinations.proton-folder', 'Refresh folders brings the folders of the account, and one of them can be chosen', 'refreshed.json'):
            g.expect(all(listed.values()), 'after Refresh folders the folder could not be chosen')
    else:
        open_destination(g)
    if only(g, never_made):
        new = dt.datetime.now(dt.timezone.utc).strftime('putgd-lab-map-%Y%m%dT%H%M%SZ')
        press(g, 'New folder…', BUTTON)
        g.ask('spot', title=NEW_FOLDER, name='Create folder')
        g.key('ctrl', 'a')
        type_in(g, new)
        g.break_here(never_made)
        if g.stays_offline:
            with offline(g):
                press(g, 'Create folder', BUTTON, NEW_FOLDER)
                time.sleep(2)
                settled(g)
        else:
            press(g, 'Create folder', BUTTON, NEW_FOLDER)
            time.sleep(2)
            settled(g)
        made = dict(shown=tell(g, 'shown')['folder'] == new, saved=kept(g, folder=new)['folder'] == new, **tell(g, 'at_proton', name=new))
        g.keep('new-folder', made)
        with proves(g, 'destinations.proton-folder', 'New folder… makes the folder at Proton and selects it', 'new-folder.json'):
            g.expect(all(made.values()), 'the new folder is not at Proton, or not the one that uploads go to')
    if only(g, another_folder):
        choose(g, wanted)
        g.expect(kept(g, folder=wanted)['folder'] == wanted, 'Upload folder did not keep the folder that was chosen')
        g.break_here(another_folder)
        sent = tell(g, 'upload', label='folder')
        found = tell(g, 'landed', id=sent['id'], name=wanted)
        g.keep('landed', dict(found, share=sent['share']))
        with proves(g, 'destinations.proton-folder', 'an upload goes to the folder chosen in Upload folder', 'landed.json'):
            g.expect(found['there'], 'Proton does not have the upload in the chosen folder')
    return ('Refresh folders brought the folders after the network was back; New folder… made one at Proton and selected it; an upload went to the '
            'folder chosen in the list.')


# --- the link

def shares_all_the_same(g):
    """Every upload gets a link again."""
    tell(g, 'change', shareByDefault=True)


def no_password(g):
    """The stored link password is not used."""
    tell(g, 'change', sharePasswordReference=None)


def no_end(g):
    """The link never expires."""
    tell(g, 'change', linkExpirationDays=0)


def password_stays(g):
    """The link password that was stored before is still used."""
    tell(g, 'old_password')


def waits_longer(g):
    """put.gd waits for Proton longer than it was told."""
    tell(g, 'change', requestTimeoutMs=25000)


def advanced(g):
    """Open Advanced link settings, which is folded."""
    try:
        g.ask('spot', title=SETTINGS, name='Link expiration', roles=SPIN, seconds=2)
    except CouldntRun:
        press(g, 'Advanced link settings', BUTTON)
        time.sleep(1)


@guest_check('proton.sharing', packages=PACKAGES, timeout=900, lent=True, red=(shares_all_the_same, no_password, no_end, password_stays, waits_longer),
             interactions=('destinations.proton-sharing',), checks=())
@tidied
def sharing(g):
    start(g)
    tell(g, 'connect', folder=True, share=only(g, shares_all_the_same))
    open_destination(g)
    if only(g, shares_all_the_same):
        press(g, 'Keep private', RADIO)
        g.expect(kept(g, share=False)['share'] is False, 'Keep private was not kept')
        g.break_here(shares_all_the_same)
        g.expect_lab(tell(g, 'clipboard', put='nothing yet')['same'], 'the clipboard did not take a text')
        sent = tell(g, 'upload', label='private')
        found = dict(share=sent['share'], link=sent['link'], clipboard=tell(g, 'clipboard')['same'])
        g.keep('private', found)
        with proves(g, 'destinations.proton-sharing', 'Keep private uploads without a link and leaves the clipboard alone', 'private.json'):
            g.expect(found == dict(share='private', link=False, clipboard=True), 'with Keep private the upload got a link')
    if only(g, no_password, no_end, password_stays):
        press(g, 'Create a share link', RADIO)
        g.expect(kept(g, share=True)['share'] is True, 'Create a share link was not kept')
        advanced(g)
        fill(g, 'New link password', FIELD, PASSWORD)
        press(g, 'Store link password', BUTTON)
        g.expect(kept(g, 40, password=True)['password'], 'Store link password did not store one')
        settled(g)
    if only(g, no_password, no_end):
        fill(g, 'Link expiration', SPIN, '2')
        g.key('tab')
        g.expect(kept(g, days=2)['days'] == 2, 'Link expiration was not kept')
        g.break_here(no_password, no_end)
        sent = tell(g, 'upload', label='password')
        found = dict(share=sent['share'], days=sent['days'], **tell(g, 'stranger', id=sent['id']))
        g.keep('with-password', found)
        g.expect(found['share'] == 'shared' and found['opens'], 'with Create a share link the upload has no link that is there')
        with proves(g, 'destinations.proton-sharing', 'Proton asks whoever has the link for the stored password', 'with-password.json'):
            g.expect(found['password'], 'Proton asks nobody for the password of the link')
        with proves(g, 'destinations.proton-sharing', 'the link ends after the days set in Link expiration', 'with-password.json'):
            g.expect(found['days'] is not None and 1.9 < found['days'] < 2.1, 'the link does not end after two days: %s' % found['days'])
    if only(g, password_stays):
        tell(g, 'keep_password')
        press(g, 'Use no link password', BUTTON)
        g.expect(kept(g, password=False)['password'] is False, 'Use no link password was not kept')
        fill(g, 'Link expiration', SPIN, '0')
        g.key('tab')
        g.expect(kept(g, days=0)['days'] == 0, 'no expiration was not kept')
        g.break_here(password_stays)
        sent = tell(g, 'upload', label='open')
        found = dict(share=sent['share'], days=sent['days'], **tell(g, 'stranger', id=sent['id']))
        g.keep('without-password', found)
        g.expect(found['share'] == 'shared' and found['opens'] and found['days'] is None, 'the second upload has no link that is there for good')
        with proves(g, 'destinations.proton-sharing', 'after Use no link password a new link opens without one', 'without-password.json'):
            g.expect(not found['password'], 'Proton still asks for a password')
    if only(g, waits_longer):
        advanced(g)
        fill(g, 'Request deadline', SPIN, '9')
        g.key('tab')
        g.expect(kept(g, deadline=9)['deadline'] == 9, 'Request deadline was not kept')
        g.break_here(waits_longer)
        with offline(g):
            press(g, 'Check account and folder', BUTTON)
            began = time.monotonic()
            time.sleep(1)
            said = settled(g)['status']
            took = round(time.monotonic() - began, 1)
        g.keep('deadline', dict(says=said, seconds=took))
        with proves(g, 'destinations.proton-sharing', 'put.gd waits for Proton as long as Request deadline says', 'deadline.json'):
            g.expect("didn't answer within 9 seconds" in said and 7 < took < 20, 'after %s seconds Settings says: %s' % (took, said))
    return ('Keep private made no link; a link got the stored password and ended after two days; the next one had no password; '
            'without a network put.gd gave up after the 9 seconds of Request deadline.')


# --- the link in History

def never_shared(g):
    """The link is never made: the network goes away just before Create share link."""
    g.stays_offline = True


def never_asked(g):
    """Inspect link does not get to Proton."""
    g.stays_offline = True


def gone_anyway(g):
    """The link is taken back although the question was answered with Cancel."""
    tell(g, 'revoke', id=g.sent)


def link_stays(g):
    """Revoke link does not get to Proton: the network goes away just before the answer."""
    g.stays_offline = True


def under_history(g, name):
    """Click a button in the details beside History's list. The wheel turns them only below the preview."""
    press(g, name, BUTTON, down_to=80)


def after(g, button, away=False):
    """Click BUTTON, without a network if AWAY; what became of the link then."""
    with offline(g) if away else contextlib.nullcontext():
        button()
        return tell(g, 'outcome', id=g.sent)


@guest_check('proton.history-link', packages=PACKAGES, timeout=900, lent=True, red=(never_shared, never_asked, gone_anyway, link_stays),
             interactions=('history.proton-sharing', 'confirm.revoke-link'), checks=())
@tidied
def history_link(g):
    start(g)
    tell(g, 'connect', deadline=20000, folder=True)
    g.stays_offline = False
    sent = tell(g, 'upload', label='history')
    g.sent = sent['id']
    g.expect_lab(sent['share'] == 'private' and not sent['link'], 'the upload had a link before Create share link was pressed')
    tell(g, 'in_history', id=g.sent)
    g.break_here(never_shared)
    made = after(g, lambda: under_history(g, 'Create share link'), away=g.stays_offline)
    made = dict(made, opens=tell(g, 'stranger', id=g.sent)['opens'])
    g.keep('created', made)
    with proves(g, 'history.proton-sharing', 'Create share link makes a link that somebody without an account can open', 'created.json'):
        g.expect(made == dict(new=True, share='shared', opens=True), 'Create share link made no link that opens')
    if only(g, never_asked):
        lost = after(g, lambda: under_history(g, 'Inspect link'), away=True)
        g.expect_lab(lost['new'] and lost['share'] != 'shared', 'without a network Inspect link still found the link')
        g.break_here(never_asked)
        found = after(g, lambda: under_history(g, 'Inspect link'), away=g.stays_offline)
        g.keep('inspected', dict(without_a_network=lost, with_one=found))
        with proves(g, 'history.proton-sharing', 'Inspect link asks Proton, and History knows the link again', 'inspected.json'):
            g.expect(found == dict(new=True, share='shared'), 'after Inspect link History does not say that the link is there')
    if only(g, gone_anyway):
        under_history(g, 'Revoke link…')
        g.click(QUESTION, 'Cancel')
        g.break_here(gone_anyway)
        time.sleep(5)
        left = tell(g, 'stranger', id=g.sent)['opens']
        g.keep('cancelled', dict(opens=left))
        with proves(g, 'confirm.revoke-link', 'Cancel leaves the link as it is', 'cancelled.json'):
            g.expect(left, 'the link is gone after Cancel')
    if only(g, link_stays):
        tell(g, 'keep_link', id=g.sent)
        under_history(g, 'Revoke link…')
        g.ask('spot', title=QUESTION, name='Revoke link')
        g.break_here(link_stays)
        gone = dict(after(g, lambda: g.click(QUESTION, 'Revoke link'), away=g.stays_offline), opens=tell(g, 'kept_link')['opens'])
        g.keep('revoked', gone)
        with proves(g, 'history.proton-sharing', 'Revoke link… asks first, and after Revoke link Proton has the link no more', 'revoked.json'):
            g.expect(gone == dict(new=True, share='revoked', opens=False), 'after Revoke link the link is still there')
    return ('Create share link made a link that opens; Inspect link found it again after the network was back; Cancel left it alone; '
            'Revoke link took it back.')


# --- an upload that takes longer than Request deadline

BIG_FILE, LONGEST = 60, 9 * 60      # MiB, which take four minutes and more at RATE; and the seconds after which nobody waits any more


@guest_check('proton.slow-upload', packages=('deb',), timeout=1200, lent=True, checks=())
@tidied
def slow_upload(g):
    """One big file, and one only, whatever happens: put.gd sends none again by itself, nothing here presses Retry, and Lent.ask sends no second one."""
    start(g)
    folder = tell(g, 'connect', deadline=120000, folder=True)['folders'][0]
    small = tell(g, 'upload', label='small')
    g.expect(small['share'] == 'private' and not small['link'], 'the small upload is not a private one')
    seen = []
    with slowed(g):
        sent = tell(g, 'send', mebibytes=BIG_FILE)
        while not (seen and seen[-1]['over']) and (not seen or seen[-1]['seconds'] < LONGEST):
            time.sleep(10)
            seen.append(tell(g, 'moving', operation=sent['operation']))
            g.keep('slow-upload', dict(bytes=sent['bytes'], bits_per_second=RATE, seen=seen))
    last, late = seen[-1], [now['sent'] for now in seen if not now['over'] and now['seconds'] > 120]
    g.expect(last['state'] == 'completed', 'after %d seconds the slow upload is %s: %s' % (last['seconds'], last['state'], last['error']))
    g.expect_lab(last['seconds'] >= .9 * sent['bytes'] * 8 / RATE, 'the connection was not as slow as it had to be: the file took only %d seconds' % last['seconds'])
    g.expect(len(late) > 1 and late[-1] > late[0], 'after 120 seconds the upload did not go on')
    g.expect(last.get('share') == 'private' and not last['link'], 'the slow upload is not a private one')
    found = tell(g, 'landed', id=last['id'], name=folder)
    g.keep('landed', found)
    g.expect(found['there'], 'Proton does not have the file of the slow upload')
    return ('a file of %d MiB took %d seconds at %d Mbit/s with a Request deadline of 120 seconds, was still being sent after those, and is at Proton.' % (
        BIG_FILE, last['seconds'], RATE // 10**6))
