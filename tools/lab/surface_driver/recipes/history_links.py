"""Two things that History does with an uploaded file's link: make a new one with the saved keys, and forget an encrypted one's key."""
from __future__ import annotations

from ..api import recipe
from ..fixtures.destinations import saved_by_putgd
from . import albums, destinations_effects, history, in_turn, settings, settings_effects, text
from .breaks import write_clipboard
from .settings import call, patch

QUESTION = 'Forget key — put.gd'
# put.gd's own records say that these links ended an hour ago. The folder must be the check's own.
ENDED = '''import json, sqlite3, sys
from datetime import datetime, timedelta, timezone
from pathlib import Path
base = Path(sys.argv[1], 'putgd', 'history.sqlite').resolve()
assert not base.is_relative_to(Path.home() / '.local')
ago = (datetime.now(timezone.utc) - timedelta(hours=1)).strftime('%Y-%m-%dT%H:%M:%S.000Z')
def ended(value):
    if isinstance(value, dict):
        return {key: ago if key == 'linkExpiresAt' and part else ended(part) for key, part in value.items()}
    return [ended(part) for part in value] if isinstance(value, list) else value
db, changed = sqlite3.connect(base, timeout=10), 0
for table in ('operations', 'history', 'item_state'):
    for key, data in db.execute('SELECT id, data FROM ' + table).fetchall():
        old = json.loads(data)
        if ended(old) != old:
            db.execute('UPDATE %s SET data=? WHERE id=?' % table, (json.dumps(ended(old), separators=(',', ':'), ensure_ascii=False).encode(), key))
            changed += 1
db.commit()
print(changed)
'''


def _select(ctx, name):
    """Click the one row of this file. Its details are open beside the list."""
    history._open(ctx)
    history._search(ctx, name)
    ctx.wait(lambda: history._state(ctx)['rows'] == 1, 'the file is the only row')
    history._searched_row(ctx)
    ctx.wait(lambda: len(history._state(ctx)['selectedIds']) == 1, 'the row is selected')


def _shown(ctx, *words):
    """Which of these words can be read in History."""
    nodes = ctx.accessible({'owned': True, 'visible': True, 'showing': True, 'pid': ctx.geometry('history')['pid']})
    said = {node.get(part) for node in nodes for part in ('name', 'text')}
    return [word for word in words if word in said]


@recipe('history.unlock-link-credentials', needs=('destinations',), timeout=360, red=in_turn.red)
@in_turn.check
def unlock_for_a_link(ctx):
    """A link ran out while the saved keys aren't loaded. Unlock saved credentials loads them, and then Refresh and copy link
    copies a new link to the same file."""
    profiles = destinations_effects._open(ctx)
    identity = profiles[0]['id']
    profiles[0]['settings'].update(linkMode='presigned', linkValidityDays=1)
    patch(ctx, {'profiles': profiles})
    item, _, path = destinations_effects._upload(ctx, identity)
    row, old = item['artifact']['id'], item['link']
    detail = lambda: call(ctx, 'history.detail', {'id': row})
    ctx.expect('X-Amz-Expires=' in old and detail()['linkAvailable'], 'the first link works for a day')
    unlocked = lambda: call(ctx, 'setup.credentialHint', {'profileId': identity,
                            'expectedRevision': settings.get(ctx)['metadata']['observedRevision']})['available']

    def end_the_link():
        ctx.expect(int(settings_effects._script(ctx, ENDED, settings_effects._data(ctx))) >= 1, 'the link has ended in put.gd\'s records')
        saved_by_putgd(ctx._fixture_manager.scope)
    ctx._fixture_manager.scope.restart({}, before=end_the_link)
    ctx.wait(lambda: call(ctx, 'ui.snapshot').get('operationsReady'), 'put.gd has started')
    ctx.expect(not detail()['linkAvailable'] and detail()['linkRefreshable'], 'History says that the link has ended')
    ctx.expect(not unlocked(), 'the saved keys are not loaded')

    _select(ctx, item['artifact']['name'])
    write_clipboard(ctx, 'text from before')
    refresh = 'Refresh and copy link'      # what Copy link is called now
    ctx.wait(lambda: _shown(ctx, refresh), 'History offers a new link')
    ctx.click('text:' + refresh, window='history')
    button, says = 'Unlock saved credentials', 'Credentials unlocked. Select Refresh and copy link.'
    ctx.wait(lambda: _shown(ctx, button), 'History offers to unlock the saved keys')
    ctx.expect(settings.clipboard_text(ctx) == 'text from before', 'nothing was copied without the keys')
    ctx.frame('locked', window='history')

    loads = 'the button that unlocks loads the saved login, and History says what is next'

    def loaded():
        there = lambda: (unlocked(), _shown(ctx, says) == [says], not _shown(ctx, button))
        try:
            ctx.wait(lambda: all(there()), loads, timeout=20)
        finally:
            in_turn.found(ctx, **dict(zip(('keys_loaded', 'history_says_what_is_next', 'the_button_is_gone'), there())))
    in_turn.act(ctx, lambda: ctx.click('text:' + button, window='history'), loaded, shows=loads)
    ctx.frame('unlocked', window='history')

    renews = 'Refresh and copy link copies a new link to the same file'

    def renewed():
        """Yes or no: a link that is good for a day isn't kept."""
        def there():
            link = settings.clipboard_text(ctx)
            new = link.startswith(ctx.server.endpoint) and 'X-Amz-Expires=' in link and link != old
            files, links = settings_effects._digests(ctx, [path], [link] if new else [])
            return new, new and links[link] == files[path], detail()['linkAvailable']
        try:
            ctx.wait(lambda: all(there()), renews, timeout=20)
        finally:
            in_turn.found(ctx, **dict(zip(('a_new_link_is_copied', 'it_gives_back_the_file', 'history_has_a_link_again'), there())))
    in_turn.act(ctx, lambda: ctx.click('text:' + refresh, window='history'), renewed, shows=renews)
    ctx.frame('new-link', window='history')
    in_turn.end(ctx)


@recipe('confirm.forget-key', timeout=420, red=in_turn.red)
@in_turn.check
def forget_key(ctx):
    """Forget key… asks first. Cancel and Escape keep the key and the link; Forget key throws them away, and the file stays on the server."""
    with text.lane(ctx) as scope:
        service = albums.server(ctx, scope)
        albums.tested(ctx, service)
        ctx.profile['windows']['forgetKey'] = {'title': '^' + QUESTION.replace('.', '\\.') + '$', 'accessible': {'owned': True, 'name': QUESTION}}
        items = albums.in_history(ctx, albums.files(ctx, scope, 2), service, encrypt=True)
        detail = lambda item: call(ctx, 'history.detail', {'id': item['id']})
        left, wrong, address = list(items), [], albums.link_of(detail(items[1]))

        def ask(answer):
            item = left[0]
            _select(ctx, item['name'])
            history._focus_items(ctx)
            ctx.keys('Shift+F10')
            history._wait_menu(ctx, 'Forget key…')
            ctx.click('text:Forget key…', window='historyRowMenu')
            history._wait_window(ctx, 'forgetKey')
            ctx.frame('question', window='forgetKey')
            if answer == 'Esc':
                ctx.focus('forgetKey', raise_window=False)
                ctx.keys('Esc')
            else:
                history._confirm_button(ctx, 'forgetKey', answer)
            ctx.wait(lambda: not settings.visible(ctx, '^' + QUESTION + '$'), 'the question closes')

        def key(item):
            """The link put.gd would copy has the key behind the #; without one it can't be opened."""
            row = detail(item)
            return {'key_kept': not row['encrypt'].get('keyForgotten', False), 'link_with_the_key': '#' in (row.get('link') or '')}

        keeps = 'Cancel and Escape keep the key and the link'

        def kept():
            for answer in ('Cancel', 'Esc'):
                ask(answer)
                for item in wrong:
                    call(ctx, 'history.forgetKey', {'id': item['id']})
                right = lambda: all(key(left[0]).values())
                try:
                    in_turn.stays(ctx, right, keeps)
                finally:
                    in_turn.found(ctx, answer=answer, **key(left[0]))

        def other_file():
            wrong.clear()
            left.remove(items[0])
        # Red: the key goes although the answer was Cancel. It doesn't come back, so the run goes on with the other file.
        in_turn.look(ctx, lambda: wrong.append(items[0]), kept, other_file, shows=keeps)

        forgets = 'Forget key throws the key and the link away, and History says so'

        def forgotten():
            item = left[0]
            there = lambda: dict(key(item), history_says_so=bool(_shown(ctx, 'Key forgotten.', 'Encryption key forgotten', 'Encrypted, key forgotten')))
            wanted = {'key_kept': False, 'link_with_the_key': False, 'history_says_so': True}
            try:
                ctx.wait(lambda: there() == wanted, forgets)
            finally:
                in_turn.found(ctx, answer='Forget key', **there())
        in_turn.act(ctx, lambda: ask('Forget key'), forgotten, shows=forgets)
        ctx.frame('forgotten', window='history')
        ctx.expect(albums.download(ctx, scope, address), 'the file is still on the server')
    # Not inside the lane: a failure run that ends there counts as stopped too early.
    in_turn.end(ctx)
