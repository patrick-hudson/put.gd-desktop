'use strict';
// Draws the page from `report`, which build.py wrote above. The list of app actions
// (`window.catalog`) is loaded once somebody opens one.
const $ = (selector, root = document) => root.querySelector(selector);
const main = $('main'), modal = $('dialog'), sheet = $('#sheet');
const {desktops, places, tag, titles, fixed} = report;
const REPOSITORY = 'https://github.com/putgd/put.gd-desktop/';

// The release record holds no proof of a pass.
const released = report.checks.map(c => ({...c, result: c.result === 'passed' ? 'no-proof' : c.result, early: !!c.build, title: titles[c.key], link: `#check/${tag}/${c.id}`}));
const automatic = report.runs.map(c => ({...c, auto: true, link: '#run/' + c.id}));
let checks = released, autoView = false;

// ------------------------------------------------------------- words and marks

const RESULTS = ['passed', 'no-proof', 'failed', 'couldnt-run', 'not-run'];
const LABELS = {
  passed: 'Passed', failed: 'Failed', 'not-run': 'Not run or not finished', 'couldnt-run': 'Couldn’t run', earlier: 'Passed on an earlier build',
  partial: 'Partly tested', blocked: 'Blocked', untested: 'Nothing recorded', 'no-proof': 'No proof kept'
};
const PACKAGES = {appimage: 'AppImage', deb: 'DEB', rpm: 'RPM', arch: 'Arch', nix: 'Nix'};
const SHAPES = {'no-proof': 'M8 8h.01', passed: 'M3.5 8l3 3 6-6', failed: 'M4.5 4.5l7 7m0-7-7 7'};

const esc = text => String(text ?? '').replace(/[&<>"]/g, c => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;'})[c]);
const day = at => new Date(at).toLocaleDateString('en-GB', {day: 'numeric', month: 'short', year: 'numeric', timeZone: 'UTC'});
const time = at => day(at) + ', ' + new Date(at).toLocaleTimeString('en-GB', {hour: '2-digit', minute: '2-digit', timeZone: 'UTC'}) + ' UTC';
const packageName = id => PACKAGES[id] || id || '';
const plural = (n, one, many = one + 's') => `${n} ${n === 1 ? one : many}`;
const unique = list => [...new Set(list)];
const issueLink = (n, text = 'Issue #' + n + ' ↗', style = '') => `<a class="link ${style}" href="${REPOSITORY}issues/${Number(n)}" target="_blank" rel="noopener">${text}</a>`;

const count = (rows, result) => rows.filter(c => c.result === result).length;
const mark = state => `<span class="tile ${state}" aria-hidden="true"><svg viewBox="0 0 16 16"><path d="${SHAPES[state] || 'M5 8h6'}"/></svg></span>`;
const status = (state, text = LABELS[state] || state) => `<span class="status ${state}">${mark(state)}${esc(text)}</span>`;
const PASSED_BARE = 'Passed, no proof kept';
// A proven pass that isn't counted: a newer run failed and nobody has explained it yet, or the check was wrong.
const waiting = c => c.result === 'no-proof' && c.was === 'passed' && !!c.newerFailure && !c.voided;
const labelOf = c => c.result === 'no-proof' && !c.auto ? PASSED_BARE : waiting(c) ? 'Not explained yet' : c.voided ? 'Check was wrong' : LABELS[c.result];
const nameOf = result => result === 'no-proof' && !autoView ? PASSED_BARE : LABELS[result];   // in the view that is open
const newerRun = c => c.newerFailure.at > c.at ? 'A newer run' : 'Another run';
const month = at => new Date(at).toLocaleDateString('en-GB', {month: 'long', timeZone: 'UTC'});
// Automated results without a kept proof stand beside the others and are in none of their numbers.
const aside = c => !!c.auto && c.result === 'no-proof';
const counted = rows => rows.filter(c => !aside(c)), apart = rows => rows.filter(aside);
const passes = rows => count(rows, 'passed') + rows.filter(c => c.result === 'no-proof' && !c.auto).length;
const early = c => c.early && c.result === 'no-proof';
const byRank = ranks => (a, b) => ranks.indexOf(a.result) - ranks.indexOf(b.result);
const isFixed = c => c.result === 'failed' && (c.auto ? c.fixed : fixed[c.issue]);   // the pull request

function summary(rows) {
  const old = rows.filter(c => c.early).length;
  return RESULTS.filter(r => count(rows, r)).map(r => count(rows, r) + ' ' + nameOf(r).toLowerCase()).join(', ') +
    (old ? `, including ${old} from an earlier build` : '');
}

// ------------------------------------------------------------------- desktops

const columns = [
  ...desktops.map(d => {
    const [first, ...rest] = d.label.split('/')[0].split(' ');
    return {...d, live: true, first, rest: rest.join(' ')};
  }),
  {id: 'other', label: 'No single desktop', first: 'No single', rest: 'desktop'},
  {id: 'retired', label: 'Desktops no longer tested', first: 'Retired', rest: 'desktops'}
];
const columnOf = c => c.dropped ? 'retired' : desktops.some(d => d.id === c.desktop) ? c.desktop : 'other';
const column = id => columns.find(d => d.id === id);
const areaRows = area => checks.filter(c => c.area === area);
const areas = () => unique(checks.map(c => c.area)).sort((a, b) => areaRows(b).length - areaRows(a).length);
const listLink = (area = '', desktop = '', result = '') => `#${autoView ? 'runs' : 'checks'}/${encodeURIComponent(area)}/${desktop}/${result}`;

// ------------------------------------------------------------------- pictures

// Which picture stands for a feature, and the part of it to show: width, left and top in percent.
const THUMBS = {
  'Scrolling capture': ['scroll-bar-autoScrolling', 207, -95, 35], 'Screen recording': ['30-review', 120, -5, -5],
  'Native packages': ['01-history-list', 125, -2, -2], AppImage: ['07-settings-general', 157, -19, -31],
  'Text recognition and QR codes': ['00-tray-copy-submenu', 100, 0, 22], Updates: ['confirm-switch-older', 100, 0, 16],
  'Two monitors': ['84-capture-region-menu', 146, 0, -14], 'Hyprland on Omarchy': ['33-record-ready-bar', 300, 0, 18],
  NixOS: ['about', 116, -8, -3], 'Upgrade from the last stable': ['07-settings-general', 195, -30, -98],
  'Checks for this release only': ['about', 110, -5, -2], 'Copy text on X11': ['84c-copy-text-menu', 100, 0, 30]
};
function thumb(name) {
  const [file, width = 100, left = 0, top = 0] = THUMBS[name] || [];
  const path = file ? Object.values(places).flatMap(p => p[1]).find(p => p.startsWith(`captures/${file}.`))
    : Object.values(places).find(p => p[0] === name)?.[1][0];
  return path ? `<span class="thumb" aria-hidden="true"><img loading="lazy" alt="" src="${esc(path)}" style="width:${width}%;left:${left}%;top:${top}%"></span>` : '';
}

// ------------------------------------------------------- shared parts of a page

const finder = text => `<label class="finder"><svg aria-hidden="true" viewBox="0 0 20 20"><circle cx="8.5" cy="8.5" r="6"/><path d="m13 13 5 5"/></svg><input type="search" placeholder="${text}" aria-label="${text}"></label>`;
const keepTerm = term => history.replaceState({...history.state, term}, '');

function intro() {
  const latest = automatic[0]?.at;
  return `<div class="intro"><p>put.gd is a Linux app for screenshots, screen recording, editing and sharing.</p><small>${
    autoView && latest ? 'Latest automated run · ' + time(latest) : `<code>${esc(tag)}</code> · Released ${day(report.at)}`}</small></div>`;
}

function footer() {
  const old = released.filter(c => c.early), none = released.filter(c => columnOf(c) === 'other'), gone = released.filter(c => c.dropped);
  const builds = unique(old.map(c => c.build)).map(b => `<code>${esc(b)}</code>`).join(', ');
  const lines = [
    '“No proof kept” means that a run or a record said it went well, but the file that shows it wasn’t kept, or nobody saw the same test fail when we made it go wrong on purpose. These are never counted as passed.',
    old.length && `${old.length} of the ${released.length} release checks ran on ${builds} instead of <code>${esc(tag)}</code>.`,
    none.length && `${none.length} release checks belong to no single desktop, such as one on the update servers or one that covers several packages.`,
    gone.length && `${gone.length} release checks belong to desktops we no longer test. They stay in the release total.`,
    report.waiting && `${report.waiting} more checks could only start once the release was public. They aren’t counted.`,
    '“Not run or not finished” is not a pass. A dot in the table means that no such check is recorded.',
    `${report.automated} of ${report.planned} release checks${report.planned < released.length ? ` (the ${released.length} without the desktops we no longer test, and with a desktop tested on two machines counted once)` : ''} and ${report.actionsAuto} of ${report.actionCount} app actions count as automated. One counts once it has run by itself and has also been seen to fail when we made it go wrong on purpose.`,
    `The pictures show put.gd ${esc(report.pictures)} with example content. They show what is checked. They don’t show a test run.`
  ];
  return `<footer><h2>What the numbers leave out</h2><ul>${lines.filter(Boolean).map(l => `<li>${l}</li>`).join('')}</ul><a class="link" href="${esc(report.detailed)}">Open the detailed map ↗</a></footer>`;
}

const bar = rows => `<span class="track" aria-hidden="true">${RESULTS.map(k => {
  const n = count(rows, k);
  return n ? `<i class="${k}" style="--n:${n}"></i>` : '';
}).join('')}</span>`;

// -------------------------------------------------------- the towers and table

// The example is the check of a feature that ran in the most places, and never the same one twice.
function examples() {
  const used = new Set(), found = {};
  for (const area of areas()) {
    const times = {};
    for (const c of areaRows(area)) times[c.title] = (times[c.title] || 0) + 1;
    const title = Object.keys(times).filter(t => !used.has(t)).sort((a, b) => times[b] - times[a])[0];
    if (title) used.add(found[area] = title);
  }
  return found;
}

function tower(d) {
  const all = checks.filter(c => columnOf(c) === d.id).sort(byRank(['passed', 'no-proof', 'failed', 'couldnt-run', 'not-run']));
  const rows = counted(all), bare = apart(all), failed = count(rows, 'failed'), old = rows.filter(c => c.early).length;
  const stack = (set, style = '') => `<span class="stack ${style}" style="--wide:${Math.min(5, set.length || 1)}">${set.map(c => mark(c.result)).join('')}</span>`;
  const tip = [`<b>${esc(d.label)}</b>`, d.required === false && 'Optional for a release',
    ...RESULTS.filter(r => count(all, r)).map(r => count(all, r) + ' ' + nameOf(r).toLowerCase()), old && old + ' from an earlier build'];
  return `<a class="tower ${d.live ? '' : 'extra'}" href="${listLink('', d.id)}" aria-label="${esc(d.label + ': ' + (summary(all) || 'nothing yet'))}">
    <strong>${rows.length}${bare.length ? `<em>+${bare.length}</em>` : ''}</strong>${bare.length ? stack(bare, 'bare') : ''}${stack(rows)}
    <span class="phoneName">${esc(d.first + ' ' + d.rest)}</span>
    <span class="phoneCount">${rows.length ? `${passes(rows)} of ${rows.length} passed${count(rows, 'no-proof') ? ', no proof kept' : ''}` : bare.length ? '' : 'No results yet'}${failed ? ` · <span class="bad">${failed} failed</span>` : ''}${bare.length ? `${rows.length ? ' · ' : ''}${bare.length} no proof kept` : ''}</span>
    ${bar(rows)}${bare.length ? bar(bare) : ''}<span class="tip">${tip.filter(Boolean).map(t => `<span>${t}</span>`).join('')}</span></a>`;
}

const stat = (rows, r, list, more = '') => `<a class="stat" href="#${list}///${r}">${mark(r)}<b>${count(rows, r)}</b> ${(list === 'checks' && r === 'no-proof' ? PASSED_BARE : LABELS[r]).toLowerCase()}${more && `<small>${more}</small>`}</a>`;

// The number of the page: proven passes only, whatever else is shown. The rest has its own numbers under it.
function proven() {
  const passed = automatic.filter(c => c.result === 'passed'), n = passed.length, covered = unique(passed.flatMap(c => c.interactions)).length;
  const bare = apart(automatic).length, actions = report.actionsNoProof, repaired = automatic.filter(isFixed).length;
  const again = report.rerunning ? ` ${report.rerunning} earlier ${report.rerunning === 1 ? 'result is' : 'results are'} being run again after a change to ${report.rerunning === 1 ? 'its check' : 'their checks'}.` : '';
  return `<div class="lead proven"><h1><span>${n}</span> proven ${n === 1 ? 'pass' : 'passes'}</h1><p class="why">${n ? `<b>${n === 1 ? 'It covers' : 'They cover'} ${covered} of ${report.actionCount} app actions.</b>` : ''}Each comes from a test that ran by itself. We kept the file that shows it, the same test failed when we made it go wrong on purpose, and a second agent checked it.${again}</p>${
    ['failed', 'couldnt-run'].filter(r => count(automatic, r)).map(r => stat(automatic, r, 'runs', r === 'failed' && repaired ? repaired + ' fixed since' : '')).join('')}${
    bare || actions ? `<div class="apart"><b>Not counted</b>${bare ? `<a href="#runs///no-proof">${mark('no-proof')}${plural(bare, 'automated result')}</a>` : ''}${
      actions ? `<a href="#actions">${mark('no-proof')}${plural(actions, 'app action')}, most of them checked in October or for the release</a>` : ''}</div>` : ''}</div>`;
}

function lead() {
  if (autoView) return proven();
  const kinds = unique(checks.map(c => c.key)).length, old = checks.filter(early).length, repaired = checks.filter(isFixed).length;
  return `<div class="lead"><h3><span>${checks.length}</span> release checks</h3><p class="why">${kinds} different checks. Most are repeated on several desktops and packages. Each square is one result or one still to do.</p>${
    ['no-proof', 'failed', 'not-run'].filter(r => count(checks, r)).map(r => stat(checks, r, 'checks', r === 'failed' && repaired ? repaired + ' fixed since' : '')).join('')}${
    old ? `<a class="earlierLink" href="${listLink('', '', 'earlier')}">${mark('no-proof')}${old} passes are from an earlier build</a>` : ''}</div>`;
}

function feature(area, example, shown) {
  const rows = areaRows(area), failed = count(rows, 'failed'), old = rows.filter(c => c.early).length;
  const cells = shown.map(d => {
    const set = rows.filter(c => columnOf(c) === d.id), style = 'cell' + (d.live ? '' : ' extra');
    if (!set.length) return `<span class="${style} empty">·</span>`;
    const text = esc(`${area}, ${d.label}: ${summary(set)}`);
    return `<a class="${style}" href="${listLink(area, d.id)}" title="${text}" aria-label="${text}">${counted(set).length ? `<span><b>${passes(set)}</b>/${counted(set).length}</span>${bar(counted(set))}` : ''}${apart(set).length ? `<em>+${apart(set).length}</em>` : ''}</a>`;
  });
  return `<div class="feature"><a class="area" href="${listLink(area)}">${thumb(area)}<span><strong>${esc(area)}</strong>${
    example ? `<span class="example">${esc(example)}</span>` : ''}<small>${[counted(rows).length && plural(counted(rows).length, autoView ? 'result' : 'check'), apart(rows).length && apart(rows).length + ' no proof kept'].filter(Boolean).join(' · ')}${
    failed ? ` · <span class="bad">${failed} failed</span>` : ''}${old ? ` · ${old} earlier` : ''}</small><small class="phoneOnly">${
    RESULTS.filter(r => r !== 'failed' && count(counted(rows), r)).map(r => count(rows, r) + ' ' + nameOf(r).toLowerCase()).join(' · ')}</small></span></a>${cells.join('')}</div>`;
}

function skyline() {
  const shown = columns.filter(d => d.live || checks.some(c => columnOf(c) === d.id)), example = examples();
  const optional = desktops.filter(d => !d.required).map(d => d.label.split('/')[0]);
  main.style.setProperty('--columns', shown.length);
  main.style.setProperty('--most', Math.max(40, ...shown.map(d => counted(checks).filter(c => columnOf(c) === d.id).length)));
  main.innerHTML = `${intro()}${autoView ? '' : `<section class="headline">${proven()}</section><div class="recordhead"><h2>Acceptance checks for the stable release ${esc(tag.replace(/^v/, ''))}</h2><p>These come from the release’s own record: what was checked, where, and how it went. The record holds no proof of a pass, so none of them is in the number above.</p></div>`}<div class="sky">${lead()}${shown.map(tower).join('')}</div>
    <div class="axis">${finder('Find a check…')}${shown.map(d => `<a class="${d.live ? '' : 'extra'}" href="${listLink('', d.id)}" aria-label="${esc(d.label)}">${esc(d.first)}<small>${esc(d.rest)}</small></a>`).join('')}</div>
    <div class="matrixkey"><span>Passed / total by feature${apart(checks).length ? '. +1 is a result with no proof kept' : ''}</span>${optional.length ? `<span>${esc(optional.join(', ').replace(/, ([^,]*)$/, ' and $1'))} ${optional.length === 1 ? 'is' : 'are'} optional for a release.</span>` : ''}
    <a href="${listLink()}">${autoView ? 'All results' : `All ${checks.length} checks`} →</a></div><div id="rows"></div>${footer()}`;
  const input = $('.finder input');
  function draw() {
    const term = input.value.trim().toLowerCase();
    $('#rows').innerHTML = term ? grouped(checks.filter(c => matches(c, term)), false) : areas().map(a => feature(a, example[a], shown)).join('');
  }
  input.value = history.state?.term || '';
  input.oninput = () => { keepTerm(input.value); draw(); };
  draw();
}

function release() {
  skyline();
}

function automation() {
  if (automatic.length) return skyline();
  main.innerHTML = `${intro()}<section class="page"><h1>No automated results yet</h1><p>Tests that run by themselves will appear here, one square for each result.</p><a class="link" href="#release">See the ${released.length} release checks →</a></section>${footer()}`;
}

// ------------------------------------------------------------ lists of checks

function matches(c, term) {
  return [c.title, c.area, c.on_desktop, column(columnOf(c)).label, c.build || tag, packageName(c.package), c.issue && '#' + c.issue,
    labelOf(c), LABELS[c.result], isFixed(c) && 'fixed since'].join(' ').toLowerCase().includes(term);
}

function checkRow(c) {
  const facts = [c.shows, c.on_desktop, packageName(c.package), c.auto && `${c.build}, ${day(c.at)}`, c.issue && 'Issue #' + c.issue, isFixed(c) && 'Fixed since',
    c.newerFailure && `${newerRun(c)} failed, not explained yet: ${c.newerFailure.build}, ${day(c.newerFailure.at)}`];
  return `<a class="item" href="${c.link}"><span><strong>${esc(c.title)}</strong><small>${esc(facts.filter(Boolean).join(' · '))}</small></span>${status(c.result, labelOf(c))}<span aria-hidden="true">›</span></a>`;
}

// One line for each different check, with a mark for every place it was done. Failures first.
function grouped(rows, openSingle) {
  if (!rows.length) return '<p class="amount" role="status">Nothing matches.</p>';
  const sets = new Map(), issues = unique(rows.filter(c => c.issue).map(c => c.issue));
  for (const c of rows) sets.set(c.key, [...(sets.get(c.key) || []), c]);
  const order = [...sets.values()].map(set => set.sort(byRank(['failed', 'passed', 'couldnt-run', 'not-run', 'no-proof'])))
    .sort((a, b) => count(b, 'failed') - count(a, 'failed'));
  const n = counted(rows).length, bare = rows.length - n;
  const amount = [(n || !bare) && plural(n, autoView ? 'result' : 'check'), bare && plural(bare, 'result') + ' with no proof kept', order.length + ' different'].filter(Boolean).join(', ');
  return `<p class="amount" role="status">${amount}${issues.length ? ', ' + plural(issues.length, 'GitHub issue') : ''}</p>` + order.map(set => {
    if (set.length === 1) return checkRow(set[0]);
    const names = unique(set.filter(c => c.issue).map(c => `#${c.issue}${isFixed(c) ? ', fixed since' : ''}`));
    return `<details class="sentence" ${openSingle && order.length === 1 ? 'open' : ''}><summary><span><strong>${esc(set[0].title)}</strong><small>${esc([summary(set), ...names].join(' · '))}</small></span><span class="marks" aria-hidden="true">${set.map(c => mark(c.result)).join('')}</span></summary>${set.map(checkRow).join('')}</details>`;
  }).join('');
}

const options = (pairs, selected) => pairs.map(([value, name]) => `<option value="${esc(value)}" ${value === selected ? 'selected' : ''}>${esc(name)}</option>`).join('');

function checkList(area, desktop, result) {
  area = areas().includes(area) ? area : '';
  const results = [['', 'All results'], ...RESULTS.filter(r => count(checks, r)).map(r => [r, nameOf(r)]), ...(checks.some(early) ? [['earlier', LABELS.earlier]] : [])];
  if (!results.some(([value]) => value === result)) result = '';  // an old link to failures, when none are left
  const title = (desktop, result) => area || column(desktop)?.label || (LABELS[result] && nameOf(result)) || (autoView ? 'All automated results' : 'All release checks');
  show(title(desktop, result),
    `<div class="tools">${finder('Find a check…')}<select id="onDesktop" aria-label="Desktop">${options([['', 'All desktops'], ...columns.map(d => [d.id, d.label])], desktop)}</select>
     <select id="withResult" aria-label="Result">${options(results, result)}</select></div><div id="matches"></div>`,
    autoView ? 'Automated runs' : 'Release checks · ' + tag);
  const input = $('input', sheet), where = $('#onDesktop'), what = $('#withResult');
  function draw() {
    const term = input.value.trim().toLowerCase();
    $('#matches').innerHTML = grouped(checks.filter(c => (!area || c.area === area) && (!where.value || columnOf(c) === where.value) &&
      (!what.value || (what.value === 'earlier' ? early(c) : c.result === what.value)) && matches(c, term)), true);
  }
  input.value = history.state?.term || '';
  input.oninput = () => { keepTerm(input.value); draw(); };
  where.onchange = what.onchange = () => {
    history.replaceState(history.state, '', listLink(area, where.value, what.value));
    $('#sheetTitle').textContent = title(where.value, what.value);
    draw();
  };
  draw();
}

// ------------------------------------------------------------------ one check

const action = id => catalog.items.find(i => i.id === id);
const outlined = (i, file) => !!catalog.photos[file][2][i.id];
const picturesOf = i => places[i.place][1].slice().sort((a, b) => outlined(i, b) - outlined(i, a));
const outline = ([x, y, w, h], [width, height]) => `left:${100 * x / width}%;top:${100 * y / height}%;width:${100 * w / width}%;height:${100 * h / height}%`;

// Pictures to step through. `paint` returns the title and the frame of one of them.
function gallery(box, files, paint) {
  let n = 0;
  function draw(step) {
    n = (n + step + files.length) % files.length;
    const [title, frame] = paint(files[n]);
    box.innerHTML = `<div class="picnav"><b>${esc(title)}</b>${files.length > 1 ? `<button aria-label="Previous picture">‹</button><span>${n + 1} / ${files.length}</span><button aria-label="Next picture">›</button>` : ''}</div><div class="frame">${frame}</div>`;
    box.querySelectorAll('button').forEach((b, k) => b.onclick = () => {
      draw(k ? 1 : -1);
      box.querySelectorAll('button')[k].focus();
    });
  }
  draw(0);
}

const figure = i => picturesOf(i).length ? `<figure><div class="gallery"></div><figcaption>Example from ${esc(report.pictures)}. The picture illustrates the app. It comes from a separate build.</figcaption></figure>` : '';
function drawFigure(i) {
  const box = i && $('.gallery', sheet);
  if (box) gallery(box, picturesOf(i), file => {
    const [width, height, marks] = catalog.photos[file];
    return [places[i.place][0], `<a href="${esc(file)}" target="_blank" rel="noopener" aria-label="Open the full-size picture in a new tab" style="width:${width}px"><img alt="${esc(places[i.place][0])} in put.gd" src="${esc(file)}">${
      (marks[i.id] || []).map(r => `<i style="${outline(r, [width, height])}"></i>`).join('')}</a>`];
  });
}

const factList = facts => `<dl>${facts.filter(f => f && f[1]).map(([name, value]) => `<dt>${name}</dt><dd>${value}</dd>`).join('')}</dl>`;

function check(c) {
  const used = (c.interactions || []).map(action).filter(Boolean);
  const pictured = used.find(i => picturesOf(i).some(file => outlined(i, file))) || used.find(i => picturesOf(i).length);
  const elsewhere = (c.auto ? automatic : released).filter(o => o.key === c.key && o.id !== c.id);
  const session = desktops.find(d => d.id === c.desktop)?.label.split('/')[1];
  const where = esc(c.on_desktop) + (c.auto ? '' : c.dropped ? ' · Desktop no longer tested' : c.desktop ? session ? ' · ' + esc(session) : '' : ' · No single desktop');
  const facts = [['Where', where], ['Package', esc(packageName(c.package))], ['Build', `<code>${esc(c.build || tag)}</code>${c.early ? ' · Earlier build' : ''}`],
    c.auto ? ['Ran', time(c.at)] : ['For release', `<code>${esc(tag)}</code> · ${day(report.at)}`],
    c.auto && ['Machine', c.placement === 'physical' ? 'A physical computer' : 'A virtual machine'],
    c.lastTry && ['Later try', `Couldn’t run on ${time(c.lastTry.at)}, <code>${esc(c.lastTry.build)}</code>`],
    c.newerFailure && [newerRun(c), `Failed on ${time(c.newerFailure.at)}, not explained yet, <code>${esc(c.newerFailure.build)}</code>`]];
  const more = [
    c.shows && `<p>${esc(c.shows)}</p>`,
    isFixed(c) && `<p class="fixed"><b>Fixed since, ${c.auto ? 'in a later build' : 'in the next release'}.</b> <a class="link" href="${REPOSITORY}pull/${Number(isFixed(c))}" target="_blank" rel="noopener">See the fix, #${Number(isFixed(c))} ↗</a></p>`,
    c.olderCheck && `<p class="quiet">${c.result === 'failed' ? 'Found with an older version of this check. No newer run has proven that it works.' : 'This check was changed after this run. The result is for the build named above.'}</p>`,
    c.unrecorded && '<p class="quiet">The version of the check that found this wasn’t recorded. No newer run has proven that it works.</p>',
    waiting(c) && '<p class="quiet">This pass was proven. It isn’t counted while a failure of the same check is not explained.</p>',
    c.voided && `<p class="quiet">This pass isn’t counted, because the check was wrong at that time: ${esc(c.voided)}</p>`,
    aside(c) && !waiting(c) && !c.voided && `<p class="quiet">The run reported a ${c.was === 'failed' ? 'failure' : 'pass'} on ${day(c.at)}, but no proof of it was kept. It isn’t counted with the proven results.</p>`,
    c.saw?.length && `<h3>What the test reported</h3><ul class="saw">${c.saw.map(s => `<li>${esc(s)}</li>`).join('')}</ul>`,
    c.broke && `<p class="quiet">The same test failed when we made it go wrong on purpose. ${esc(c.broke.join(' '))}</p>`,
    !c.auto && `<p class="quiet">${c.result === 'not-run' ? 'This check has no result for the release.' : c.result === 'no-proof' ? 'The release record says it passed. It holds no proof of it, and gives no separate time.' : 'The release record gives no separate time for this check.'}</p>`];
  show(c.title, `<div class="checkbody"><div class="record"><div class="outcome">${status(c.result, labelOf(c))}${c.issue ? issueLink(c.issue, undefined, 'bad') : ''}</div>${factList(facts)}${more.filter(Boolean).join('')}</div>${
    pictured ? figure(pictured) : ''}</div>${
    used.length ? `<h3>Actions in put.gd</h3>${used.map(i => `<a class="item sublink" href="#action/${encodeURIComponent(i.id)}"><span>${esc(i.name)}</span><span aria-hidden="true">›</span></a>`).join('')}` : ''}${
    elsewhere.length ? `<h3>Same ${c.auto ? 'test' : 'check'} elsewhere</h3>${elsewhere.map(checkRow).join('')}` : ''}`,
  c.area + (c.auto ? ' · Automated result' : ' · Check ' + c.id));
  drawFigure(pictured);
}

// ---------------------------------------------------------------- app actions

const STATES = ['passed', 'failed', 'partial', 'blocked', 'untested', 'not-run', 'couldnt-run', 'no-proof'];
const amounts = (items, states = STATES) => states.filter(s => count(items, s)).map(s => `<span class="${s}">${count(items, s)} ${LABELS[s].toLowerCase()}</span>`).join('');

function actions() {
  const items = catalog.items, recorded = STATES.filter(s => s !== 'untested');
  // A choice is a group ("now", "earlier", "bare" or "none") and perhaps one result in it.
  const bare = i => i.result === 'no-proof', groupOf = i => i.result === 'untested' ? 'none' : bare(i) ? 'bare' : i.old ? 'earlier' : 'now';
  const cohort = (group, name) => {
    const set = items.filter(i => groupOf(i) === group);
    return `<div class="cohort"><button aria-pressed="false" data-group="${group}" data-result="">${name} <b>${set.length}</b></button><div>${group === 'none' || group === 'bare' ? '' : recorded.filter(s => count(set, s)).map(s =>
      `<button aria-pressed="false" class="${s}" data-group="${group}" data-result="${s}">${count(set, s)} ${LABELS[s].toLowerCase()}</button>`).join('')}</div></div>`;
  };
  const without = items.filter(bare).length, squares = items.filter(i => !bare(i)).sort((a, b) => a.old - b.old || STATES.indexOf(a.result) - STATES.indexOf(b.result));
  main.innerHTML = `${intro()}<section class="actionhead"><div><h1>${items.length} app actions</h1><p>Buttons, gestures, shortcuts and commands in ${Object.keys(places).length} parts of put.gd. One check can use several of these, or none, so this is a separate count. A pass needs all ${desktops.filter(d => d.required).length} required desktops.</p><p class="quiet">A blocked test couldn’t reach the action. Partial results cover only some checks or desktops.</p></div>
    <div class="fabric" aria-hidden="true">${squares.map(i => `<i class="${i.result} ${i.old ? 'older' : ''}"></i>`).join('')}<small>One square per action. An outline means the result is from an earlier build.</small>${without ? `<span class="gap"></span>${'<i class="no-proof"></i>'.repeat(without)}<small>${without} more have no proof kept, most of them checked in October or for the stable release. They don’t count as passed.</small>` : ''}</div></section>
    <div class="choices">${cohort('now', 'This release or later')}${cohort('earlier', 'Earlier builds only')}${without ? cohort('bare', 'No proof kept') : ''}${cohort('none', 'Nothing recorded')}</div>
    <div class="tools filters">${finder('Find an action…')}<button data-group="" data-result="" aria-pressed="true">All actions</button></div><div id="rows"></div>${footer()}`;
  let group = '', result = '';
  const order = Object.keys(places).sort((a, b) => !!places[b][1].length - !!places[a][1].length || items.filter(i => i.place === b).length - items.filter(i => i.place === a).length);
  function draw() {
    const term = $('input', main).value.trim().toLowerCase();
    const shown = items.filter(i => (!group || groupOf(i) === group) && (!result || i.result === result) && (i.name + ' ' + places[i.place][0]).toLowerCase().includes(term));
    $('#rows').innerHTML = order.map(id => {
      const mine = shown.filter(i => i.place === id), old = mine.filter(i => i.old && !bare(i));
      if (!mine.length) return '';
      const trouble = ['failed', 'blocked'].filter(s => count(old, s)).map(s => `, ${count(old, s)} ${s}`).join('');
      return `<details class="place" data-place="${esc(id)}" ${term || group ? 'open' : ''}><summary><span class="area">${thumb(places[id][0])}<span><strong>${esc(places[id][0])}</strong><small>${plural(mine.length, 'action')}${
        old.length && !group ? ` · ${old.length} from earlier builds only${trouble}` : ''}</small></span></span><span class="breakdown">${amounts(group === 'earlier' ? mine : mine.filter(i => !old.includes(i)))}</span></summary><div class="placepic"></div>${
        mine.map(i => `<a class="item" href="#action/${encodeURIComponent(i.id)}"><span>${esc(i.name)}</span><span class="right">${status(i.result)}${i.old && !bare(i) ? '<small>Earlier build only</small>' : ''}</span><span aria-hidden="true">›</span></a>`).join('')}</details>`;
    }).join('') || '<p class="amount" role="status">Nothing matches.</p>';
  }
  // The picture of a part of the app, with its actions to choose from. Drawn once it is opened.
  $('#rows').addEventListener('toggle', event => {
    const box = $('.placepic', event.target), [name, files] = places[event.target.dataset.place] || [];
    if (!files?.length || !event.target.open || box.innerHTML) return;
    gallery(box, files, file => {
      const [width, height, marks] = catalog.photos[file];
      const spots = Object.entries(marks).flatMap(([id, rects]) => rects.map((r, k) =>
        `<a href="#action/${encodeURIComponent(id)}" title="${esc(action(id).name)}" aria-label="${esc(action(id).name)}" ${k ? 'tabindex="-1"' : ''} style="${outline(r, [width, height])}"></a>`));
      return [spots.length ? 'Select anything outlined' : 'Nothing is outlined in this picture',
        `<div class="spots" style="width:${width}px"><img alt="${esc(name)} in put.gd" src="${esc(file)}">${spots.join('')}</div>`];
    });
  }, true);
  $('input', main).oninput = draw;
  main.querySelectorAll('[data-group]').forEach(button => button.onclick = () => {
    ({group, result} = button.dataset);
    main.querySelectorAll('[data-group]').forEach(b => b.setAttribute('aria-pressed', b === button));
    draw();
  });
  draw();
}

function desktopRow(label, cell) {
  const name = esc(label);
  if (!cell) return `<div class="item"><span><strong>${name}</strong></span><small>Nothing recorded</small></div>`;
  const [recorded, wasOld, built, ids, packages, runs, issues, before] = cell, builds = catalog.builds[built];
  // Without a build behind it there is no earlier result, only something that has not finished.
  const state = recorded || (runs.length ? runs[runs.length - 1][2] : ids.length ? 'not-run' : '');
  const october = before && `Checked in ${month(before.at)}, no proof kept`;
  const facts = [wasOld && builds.length && 'Earlier build', ...builds.map(b => b.join(', ')), packages.map(packageName).join(', '), ...issues.map(n => 'Issue #' + n)];
  const line = `<span><strong>${name}</strong><small>${esc(facts.filter(Boolean).join(' · '))}</small></span>${state ? status(state, state === 'no-proof' && wasOld ? october : undefined) : '<small>No result</small>'}`;
  const rows = runs.map(([at, build, result, format, id, newer]) => {
    const text = `<span>${esc(build)} · ${esc(packageName(format))}<small>Automated run · ${time(at)}</small>${newer ? `<small>A run failed, not explained yet: ${esc(newer)}</small>` : ''}</span>${status(result)}`;
    return automatic.some(c => c.id === id) ? `<a class="item" href="#run/${id}">${text}<span aria-hidden="true">›</span></a>` : `<div class="item">${text}</div>`;
  }).concat(ids.map(id => released.find(c => c.id === id)).filter(Boolean).map(checkRow));
  if (before) rows.push(`<div class="item"><span>${esc(packageName(before.package))}<small>${day(before.at)}</small></span>${status('no-proof', october)}</div>`);
  return rows.length ? `<details class="desktop"><summary>${line}</summary><div class="results">${rows.join('')}</div></details>` : `<div class="item">${line}</div>`;
}

function actionDetail(i) {
  const issues = unique(i.cells.flatMap(c => c?.[6] || []));
  show(i.name, `<div class="outcome">${status(i.result)}${i.old && i.result !== 'no-proof' ? 'Earlier build only' : ''}</div>${
    issues.length ? `<p class="quiet">GitHub issues: ${issues.map(n => issueLink(n, '#' + n) + (fixed[n] || automatic.some(c => c.issue === n && c.fixed) ? ' (fixed since)' : '')).join(', ')}</p>` : ''}${figure(i)}<h3>Results by desktop</h3>${
    i.cells.map((cell, k) => desktopRow(desktops[k].label, cell)).join('')}`, places[i.place][0]);
  drawFigure(i);
}

// ---------------------------------------------------- the sheet and addresses

let current = '', loading, turn = 0;

function show(title, html, label) {
  sheet.innerHTML = `<div class="navline">${history.state?.parent ? '<button id="back">← Back</button>' : ''}<small>${esc(label)}</small><button id="copy">Copy link</button><button id="close" aria-label="Close">×</button></div><div class="paper"><h2 id="sheetTitle">${esc(title)}</h2>${html}</div>`;
  if (!modal.open) modal.showModal();
  modal.scrollTop = 0;
  if ($('#back')) $('#back').onclick = () => history.back();
  $('#close').onclick = closeSheet;
  $('#copy').onclick = async event => {
    try {
      await navigator.clipboard.writeText(location.href);
      event.target.textContent = 'Link copied';
    } catch {
      event.target.textContent = 'Copy the address above';
    }
  };
  $('#close').focus({preventScroll: true});
}

function closeSheet() {
  history.replaceState(null, '', '#' + current);
  modal.close();
  turn++;
  pageChecks();
}

// The checks that the page itself is about. A list on top of it may be of the other kind.
function pageChecks() {
  autoView = current === 'automation';
  checks = autoView ? automatic : released;
}

function loadCatalog() {
  return loading ??= new Promise((resolve, reject) => {
    const script = document.createElement('script');
    script.src = report.catalog;
    script.onload = resolve;
    script.onerror = () => { loading = null; reject(); };
    document.head.append(script);
  });
}

const missing = (text = 'It isn’t on this map.') => show('Result not found', `<p>${esc(text)}</p>`, 'Test map');
const PAGES = {__proto__: null, release, actions, automation}, DETAILS = ['checks', 'runs', 'check', 'run', 'action'];

async function route() {
  const mine = ++turn;
  const [name, ...rest] = (location.hash.slice(1) || 'release').split('/').map(part => { try { return decodeURIComponent(part); } catch { return ''; } });
  if (!PAGES[name] && !DETAILS.includes(name)) return location.replace(report.detailed + location.hash);  // a link from before this page
  const base = PAGES[name] ? name : history.state?.base || current || ({action: 'actions', runs: 'automation', run: 'automation'})[name] || 'release';
  if (base === 'actions' || ['check', 'run', 'action'].includes(name)) {
    try {
      await loadCatalog();
    } catch {
      if (mine === turn) missing('The list of app actions couldn’t be loaded. Reload the page to try again.');
      return;
    }
    if (mine !== turn) return;
  }
  if (PAGES[name]) modal.close();
  if (base !== current) {
    current = base;
    pageChecks();
    PAGES[base]();
    document.querySelectorAll('nav a').forEach(a => a.hash === '#' + base ? a.setAttribute('aria-current', 'page') : a.removeAttribute('aria-current'));
    window.scrollTo(0, 0);
  }
  if (PAGES[name]) pageChecks();
  if (name === 'checks' || name === 'runs') {
    autoView = name === 'runs';
    checks = autoView ? automatic : released;
    checkList(...rest);
  } else if (name === 'check') {
    const found = released.find(c => String(c.id) === rest[1]);
    if (rest[0] !== tag) missing(`This link is for release ${rest[0]}. The map now shows ${tag}.`);
    else found ? check(found) : missing();
  } else if (name === 'run') {
    const found = automatic.find(c => c.id === rest[0]);
    found ? check(found) : missing();
  } else if (name === 'action') {
    const found = action(rest[0]);
    found ? actionDetail(found) : missing();
  }
}

modal.oncancel = event => { event.preventDefault(); closeSheet(); };
modal.onclick = event => { if (event.target === modal) closeSheet(); };
$('.skip').onclick = event => { event.preventDefault(); main.focus(); };
document.addEventListener('click', event => {
  const link = event.target.closest('a[href^="#"]:not(.skip)');
  if (!link || event.button || event.altKey || event.metaKey || event.ctrlKey || event.shiftKey) return;
  event.preventDefault();
  history.pushState(modal.open ? {parent: location.hash, base: current} : null, '', link.getAttribute('href'));
  route();
});
if (!automatic.length) $('nav a[href="#automation"]').remove();
window.addEventListener('popstate', route);
route();
