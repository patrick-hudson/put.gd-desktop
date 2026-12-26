"""The front page of map.put.gd: release checks, app actions and automated runs.

`page` turns the finished data of the surface map (what `map.json` holds) into index.html. It only
reads that data. Its fonts, its preview picture and the list of app actions go into captures/ under
names with a content hash, which the publishing jobs already upload ahead of the page. The preview
is a picture of the towers without their numbers, so it doesn't go out of date.

It raises when the data can't be drawn or a total doesn't match, and surface_map.py then publishes
the detailed map as the front page instead.
"""
import base64
from collections import Counter
import hashlib
import html
import json
from pathlib import Path
import re
from struct import unpack

from tools.lab.surface_map import automated, link_keys, proven
from tools.lab.surface_map.release_checks import PRIVATE

HERE = Path(__file__).resolve().parent
# What a check notes for its own sake: how it got ready and cleaned up, and lists with nothing in them. A line that a second agent
# signed as a test of that check says what put.gd did, and is always shown.
INTERNAL = re.compile(r"""\bcleanup\ (?:cancelled|succeeded|registered|unavailable)\b | :\ *(?:\[\]|\{\})$
    | ^(?:no\ put\.gd\ window\ is\ left\ open | no\ scrolling\ capture\ is\ still\ open | the\ check\ put\ back\ what\ it\ changed
        | the\ desktop\ took\ the\ window\ command | retained\ functional\ artifact\ hash\ matches | fixture\ row\ is\ selected\ with\ real\ input
        | real\ delegate\ click\ establishes\ the\ exact\ selected\ current\ keyboard\ row | one\ enabled\ History\ child\ acquires\ live\ bounds
        | (?:recovery\ )?chooser\ (?:accepted|cancelled|prepared) | private\ fixture\ resident\ ready | (?:History|editor)\ helper\ (?:is\ )?ready
        | owned\ .*\ has\ live\ geometry | \w+\ owned\ selector\ geometry | live\ .*\ window\ settles | History\ settles\ after\ .*)$""", re.I | re.X)
ICON = HERE.parents[3] / 'packaging/linux/putgd.svg'
DESCRIPTION = 'What we test in put.gd, a Linux app for screenshots, screen recording and sharing: every check, on which desktop, and how it went.'
# Words that a control's name may hold. An address, a home folder or a lab machine never is one.
HARMLESS = ('credential', '~/')
# With the name of its check, recipe or app action, what tells one line of the list from another.
SAME_RUN = 'desktop', 'package', 'scale', 'placement', 'at', 'result', 'issue', 'shownOn'


class PageError(ValueError):
    pass


def encode(value):
    # No "<" at all, so no text can end the script it stands in.
    return json.dumps(value, ensure_ascii=False, separators=(',', ':')).replace('<', '\\u003c')


def stored(name, data):
    """Where store() puts `data`: captures/ and a name with its content hash."""
    stem, _, suffix = name.rpartition('.')
    return 'captures/%s.%s.%s' % (stem, hashlib.sha256(data).hexdigest()[:12], suffix)


def store(output, name, data):
    """Write `data` into captures/ under a name with its content hash, and return that path."""
    path = stored(name, data)
    (output / 'captures').mkdir(parents=True, exist_ok=True)
    (output / path).write_bytes(data)
    return path


def png_size(path):
    head = path.read_bytes()[:24]
    if head[:8] != b'\x89PNG\r\n\x1a\n':
        raise PageError('%s is not a PNG picture' % path.name)
    return list(unpack('>II', head[16:]))


def notes(tag):
    """What release/TAG.json says about a stable release, for one that has such a file."""
    path = HERE.parent / 'release' / (tag + '.json')
    return json.loads(path.read_text(encoding='utf-8')) if path.exists() else {}


def pictures(data, output):
    """Each part of the app with its pictures, and each picture's size and controls."""
    places, photos = {}, {}
    for surface in data['surfaces']:
        files = [c for c in surface['captures'] if c['image']]
        places[surface['id']] = [surface['label'], [c['image'] for c in files]]
        for capture in files:
            if capture['image'] not in photos:
                photos[capture['image']] = [*png_size(output / capture['image']), {}]
            for spot in capture['hotspots']:
                rects = photos[capture['image']][2].setdefault(spot['interaction'], [])
                if spot['rect'] not in rects:
                    rects.append(spot['rect'])
    return places, photos


def automated_runs(data, places):
    """Every automated result once, newest first in each test, with a title and a part of the app.

    A result with a key belongs to a check of the release. One without a key names only the app
    actions it used. It stays out when it is one part of a check that is already in the list.
    """
    known = automated.read('release/checks.json')
    titles = {r['key']: r['title'] for r in known['checks']}
    # Some checks are done with a native package and with the AppImage, and are listed once for each.
    areas = {(r['key'], r['profile'] == 'AppImage'): known['areas'].get(r['profile'], [r['profile']])[0] for r in known['checks']}
    parts = {recipe: key for key, entry in automated.read('automation.json')['checks'].items() for recipe in entry.get('recipes', ())}
    # A plain result says only the title of its check or action, which the page shows anyway. plain.py cuts it as here.
    named = {title.replace(';', ',')[:300].strip() for title in (*titles.values(), *(i['label'] for i in data['interactions']))}
    signed = {(a['recipe'], words) for a in proven.agreed() for tests in a.get('tests', {}).values() for words in tests}
    actions = {i['id']: i for i in data['interactions']}

    def subject(row, action=None):
        return (row.get('key') or row.get('recipe') or action, row.get('desktop'), row.get('package'), row.get('scale'), row.get('placement'), 'key' in row,
                *([row['result'], row.get('issue')] if row['result'] == 'failed' and 'key' not in row else []),    # each for other actions
                *([automated.state(row)] if 'shownOn' in row and 'key' not in row else []))

    def says_of_it(row):
        return automated.state(row), row.get('issue')

    def says(row, line):
        """Whether this line of a result tells a reader something, and may be told."""
        if not line or line in named or PRIVATE.search(line) or link_keys.find(line):
            return False
        own = [row['recipe']] if 'recipe' in row else [recipe for recipe, key in parts.items() if key == row.get('key')]
        return row['result'] != 'passed' or not INTERNAL.search(line) or any((recipe, line) in signed for recipe in own)

    def area(row):
        appimage = row.get('package') == 'appimage'
        return areas.get((row['key'], appimage)) or areas[row['key'], not appimage]
    found = {subject(r): (r, []) for r in data['automation']['results']}
    for action in data['interactions']:
        for cell in action['desktops'].values():
            for row in cell.get('automated', ()):
                name = subject(row, action['id'])
                if name in found and 'key' in row and says_of_it(row) != says_of_it(found[name][0]):
                    # What the check says today is about something else, and this action is still red, or its pass was shown in another
                    # place: it gets a line of its own, unless that part of the check has one already.
                    if any('key' not in r and parts.get(r.get('recipe')) == row['key'] and says_of_it(r) == says_of_it(row)
                           and subject(r)[1:5] == name[1:5] for r in cell['automated']):
                        continue
                    row = {k: v for k, v in row.items() if k != 'key'}
                    name = subject(row, action['id'])
                whole = found.get((parts.get(row.get('recipe')), *name[1:5], True))
                if 'key' not in row and whole and says_of_it(row) == says_of_it(whole[0]):
                    continue
                if name not in found or 'key' not in row and automated.rank(row) > automated.rank(found[name][0]):
                    found[name] = (row, [])
                if automated.rank(row) == automated.rank(found[name][0]):
                    first, used = found[name]
                    later = {k: max((r[k] for r in (first, row) if k in r), key=lambda n: n['at'])
                             for k in ('lastTry', 'newerFailure') if k in first or k in row}
                    found[name] = {**first, **later}, used + [action['id']]
    out = []
    for name, (row, used) in found.items():
        key, labels = row.get('key'), [re.sub(r'\s*\([^()]*\)', '', actions[i]['label']) for i in used]
        run = {k: row[k] for k in ('desktop', 'package', 'scale', 'result', 'fixed', 'olderCheck', 'unrecorded', 'build', 'at',
                                  'placement', 'issue', 'shows', 'shownOn', 'buildCommit', 'harnessCommit') if k in row}
        run.update(id=hashlib.sha256(json.dumps(name).encode()).hexdigest()[:10], key=name[0], isCheck=bool(key), interactions=used,
                   title=titles[key] if key else ' · '.join(labels[:2]) + (' and %d more' % (len(labels) - 2) if labels[2:] else ''),
                   area=area(row) if key else places[actions[used[0]]['surface']][0],
                   saw=[s for s in map(str.strip, row.get('sentence', '').split(';')) if says(row, s)])
        if 'lastTry' in row:
            run['lastTry'] = {k: row['lastTry'][k] for k in ('at', 'build')}
        if 'newerFailure' in row:
            run['newerFailure'] = row['newerFailure']
        out.append(run)
    return sorted(out, key=lambda r: (r['at'], r['id']), reverse=True)


def compile_page(data, output):
    """(what the page needs at once, what it loads when someone opens an app action)"""
    release = data['release']
    if not release:
        raise PageError('there is no stable release to show')
    places, photos = pictures(data, output)
    runs = automated_runs(data, places)
    run_ids = {(r['key'], *map(r.get, SAME_RUN)): r['id'] for r in runs}
    fields = ('id', 'desktop', 'area', 'package', 'result', 'build', 'issue', 'on_desktop', 'dropped', 'interactions')
    checks = [{**{k: c[k] for k in fields if k in c}, 'key': c.get('key') or c['check']} for c in release['checks']]
    titles = {c.get('key') or c['check']: c['check'] for c in release['checks']}
    issues = {str(c.get('issue')) for c in checks}
    label = {d['id']: d['label'] for d in data['desktops']}

    def not_here(places):
        return [[label[d], n.get('package'), n['why']] for d, notes in places.items() for n in notes]
    report = {
        'desktops': data['desktops'], 'tag': release['tag'], 'at': release['at'], 'waiting': release.get('pendingReleaseDay', 0),
        'pictures': data['label'], 'titles': titles, 'checks': checks, 'runs': runs, 'places': places,
        'notHere': {key: not_here(places) for key, places in data['checksNotHere'].items()},
        'checksUnexplained': data['checksUnexplained'],
        'fixed': {k: v for k, v in notes(release['tag']).get('fixedSince', {}).items() if k in issues},
        'rerunning': (data['automation']['source'] or {}).get('rerunning', 0),
        'actionCount': len(data['interactions']), 'untested': data['counts']['untested'],
        **{k: sum(i['passed'] == k for i in data['interactions']) for k in ('passed', 'elsewhere')},
        'both': sum((i['passed'], i['functional']) == ('passed', 'failed') for i in data['interactions'])}

    def cell(action, desktop):
        found = action['desktops'].get(desktop)
        if found is None:
            return None
        ran = [[r['at'], r['build'], automated.state(r), r.get('package'), next(filter(None, (
            run_ids.get((name, *map(r.get, SAME_RUN))) for name in (r.get('key'), r.get('recipe'), action['id']) if name)), None), r.get('shownOn'), r['placement']]
            for r in found['automated']]
        return [found['functional'], ran, sorted({r['issue'] for r in found['automated'] if 'issue' in r})]
    items = [{'id': i['id'], 'name': i['label'], 'place': i['surface'], 'result': i['functional'], 'passed': i['passed'],
              **({'open': [[label[d], n] for d, n in i['unexplained'].items()]} if 'unexplained' in i else {}),
              **({'notHere': not_here(i['notHere'])} if 'notHere' in i else {}),
              'cells': [cell(i, d['id']) for d in data['desktops']]} for i in data['interactions']]
    return report, {'items': items, 'photos': photos}


def verify(data, output, text, catalog):
    """Compare what a reader will get, read back from the finished page, with the map's own totals."""
    report = json.JSONDecoder().raw_decode(text, text.index('const report = ') + len('const report = '))[0]
    checks, wrong = report['checks'], []

    def same(what, shown, expected):
        if +Counter(shown) != +Counter(expected):
            wrong.append('%s: the page has %s, the data %s' % (what, dict(shown), dict(expected)))
    same('release checks', Counter(c['result'] for c in checks), data['release']['counts'])
    for desktop in data['desktops']:
        same('checks on ' + desktop['label'], Counter(c['result'] for c in checks if c.get('desktop') == desktop['id'] and not c.get('dropped')),
             Counter(c['result'] for c in data['release']['checks'] if c.get('desktop') == desktop['id'] and not c.get('dropped')))
    same('app actions', Counter(i['result'] for i in catalog['items']),
         {k: v for k, v in data['counts'].items() if k != 'total'})
    # The numbers at the top, and the lists that open behind them.
    same('action coverage', {k: report[k] for k in ('actionCount', 'untested')},
         {'actionCount': len(data['interactions']), 'untested': data['counts']['untested']})
    said = [{next(s for s in ('failed', 'passed', 'elsewhere', 'couldnt-run') if s in {run[2] for run in c[1]}) for c in i['cells'] if c} for i in catalog['items']]
    same('actions that passed', {'passed': sum('passed' in s for s in said), 'elsewhere': sum('elsewhere' in s and 'passed' not in s for s in said),
                                  'both': sum({'passed', 'failed'} <= s for s in said)},
         {k: report[k] for k in ('passed', 'elsewhere', 'both')})
    same('automated results of checks', Counter(r['result'] for r in report['runs'] if r['isCheck']),
         Counter(r['result'] for r in data['automation']['results']))
    # Include runs recorded only against actions, and keep passes shown elsewhere separate.
    def by_group(rows):
        return Counter((r.get('desktop'), r['placement'], r['area'], automated.state(r), bool(r.get('fixed'))) for r in rows)
    places = {s['id']: [s['label']] for s in data['surfaces']}
    same('runs by desktop and feature', by_group(report['runs']), by_group(automated_runs(data, places)))
    where = 'desktop', 'package', 'scale', 'placement', 'issue'
    failed = {tuple(map(r.get, where)) for r in report['runs'] if r['result'] == 'failed'}
    wrong += ['the failure of issue %s on %s is not shown' % (r.get('issue'), r['desktop']) for i in data['interactions'] for c in i['desktops'].values()
              for r in c.get('automated', ()) if r['result'] == 'failed' and tuple(map(r.get, where)) not in failed]
    known = {i['id'] for i in catalog['items']}
    wrong += ['unknown app action %s' % i for row in checks + report['runs'] for i in row.get('interactions', ()) if i not in known]
    files = (set(re.findall(r'captures/[\w.-]+', text)) | set(catalog['photos'])) - {report['catalog']}     # page() writes that one last
    wrong += ['%s is missing' % f for f in sorted(files) if not (output / f).is_file()]
    private = {m.group(0) for m in PRIVATE.finditer(text + encode(catalog))}
    wrong += ['private text %r' % p for p in sorted(private) if p.lower() not in HARMLESS] + link_keys.find(text + encode(catalog))
    if wrong:
        raise PageError('; '.join(wrong[:5]))


def page(data, output, detailed='details.html'):
    """The text of index.html, after writing the files it loads into `output`."""
    output = Path(output)

    def asset(name):
        return store(output, 'towers-' + name.rpartition('/')[2], (HERE / name).read_bytes())
    report, catalog = compile_page(data, output)
    script = 'towers-actions.js', ('window.catalog=%s;\n' % encode(catalog)).encode('utf-8')
    report.update(detailed=detailed, catalog=stored(*script))
    style = re.sub(r'url\((fonts/[\w.-]+)\)', lambda m: 'url(%s)' % asset(m.group(1)), (HERE / 'page.css').read_text(encoding='utf-8'))
    icon = 'data:image/svg+xml;base64,' + base64.b64encode(ICON.read_bytes()).decode('ascii')
    text = (HERE / 'page.html').read_text(encoding='utf-8')
    for mark, value in (('__DESCRIPTION__', html.escape(DESCRIPTION)), ('__PREVIEW__', asset('preview.png')), ('__ICON__', icon),
                        ('__DETAILED__', html.escape(detailed)), ('/*__STYLE__*/', style), ('/*__SCRIPT__*/', (HERE / 'page.js').read_text(encoding='utf-8')),
                        ('/*__REPORT__*/null', encode(report))):  # the data last, so nothing in it is taken for a mark
        if mark not in text:
            raise PageError('page.html has no ' + mark)
        text = text.replace(mark, value)
    verify(data, output, text, catalog)
    store(output, *script)
    return text
