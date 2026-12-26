'use strict';
// Draws the page from `report`, which build.py wrote above. The list of app actions
// (`window.catalog`) is loaded once somebody opens one.
const $ = (selector, root = document) => root.querySelector(selector);
const main = $('main'), modal = $('dialog'), sheet = $('#sheet');
const {desktops, places, tag, titles, fixed} = report;
const REPOSITORY = 'https://github.com/putgd/put.gd-desktop/';
const HARNESS = 'https://github.com/putgd/test-harness/';
const MACHINES = {physical: 'A physical computer', guest: 'A virtual machine', container: 'A container'};

const released = report.checks.map(c => ({...c, title: titles[c.key], link: `#check/${tag}/${c.id}`}));
// A pass whose test was shown to catch the fault on another desktop only is a result of its own, and in no number with the others.
const automatic = report.runs.map(c => ({...c, auto: true, link: '#run/' + c.id,
  on_desktop: (desktops.find(d => d.id === c.desktop)?.label || 'No single desktop') + (c.scale ? ` at ${c.scale}%` : ''),
  result: c.shownOn && c.shownOn !== c.desktop && c.result === 'passed' ? 'elsewhere' : c.result}));
let checks = released, autoView = false;

// ------------------------------------------------------------- words and marks

const RESULTS = ['passed', 'elsewhere', 'failed', 'couldnt-run', 'not-run'];
const LABELS = {passed: 'Passed', elsewhere: 'Passed, test shown elsewhere', failed: 'Failed', 'not-run': 'Not run', 'couldnt-run': 'Couldn’t run', untested: 'Not tested yet', 'not-here': 'Doesn’t apply', both: 'Passed and failed'};
const PACKAGES = {appimage: 'AppImage', deb: 'DEB', rpm: 'RPM', arch: 'Arch', nix: 'Nix'};
const SHAPES = {passed: 'M3.5 8l3 3 6-6', elsewhere: 'M3.5 8l3 3 6-6', failed: 'M4.5 4.5l7 7m0-7-7 7'};

const esc = text => String(text ?? '').replace(/[&<>"]/g, c => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;'})[c]);
const day = at => new Date(at).toLocaleDateString('en-GB', {day: 'numeric', month: 'short', year: 'numeric', timeZone: 'UTC'});
const time = at => day(at) + ', ' + new Date(at).toLocaleTimeString('en-GB', {hour: '2-digit', minute: '2-digit', timeZone: 'UTC'}) + ' UTC';
const packageName = id => PACKAGES[id] || id || '';
const plural = (n, one, many = one + 's') => `${n} ${n === 1 ? one : many}`;
const unique = list => [...new Set(list)];
const issueLink = (n, text = 'Issue #' + n + ' ↗', style = '') => `<a class="link ${style}" href="${REPOSITORY}issues/${Number(n)}" target="_blank" rel="noopener">${text}</a>`;

const count = (rows, result) => rows.filter(c => c.result === result).length;
const mark = state => `<span class="tile ${state}" aria-hidden="true"><svg viewBox="0 0 16 16"><path d="${SHAPES[state] || 'M5 8h6'}"/></svg></span>`;
const status = (state, text = LABELS[state]) => `<span class="status ${state}">${mark(state)}${esc(text)}</span>`;
const byRank = ranks => (a, b) => ranks.indexOf(a.result) - ranks.indexOf(b.result);
const isFixed = c => c.result === 'failed' && (c.auto ? c.fixed : fixed[c.issue]);   // the pull request

// Keep the session name when both X11 and Wayland have results.
const desktopName = label => {
  const name = label.split('/')[0];
  return desktops.some(d => d.label !== label && d.label.startsWith(name + '/')) ? label : name;
};
const shownElsewhere = ids => `This test was shown to catch the fault on ${ids.split(' ').map(id => desktopName(column(id)?.label || id)).join(' and ')}.`;
const passes = rows => count(rows, 'passed') + (count(rows, 'elsewhere') ? '+' + count(rows, 'elsewhere') : '');
const summary = rows => RESULTS.filter(r => count(rows, r)).map(r => count(rows, r) + ' ' + LABELS[r].toLowerCase()).join(', ');

// ------------------------------------------------------------------- desktops

const columns = [
  ...desktops.map(d => {
    const [first, ...rest] = d.label.split('/')[0].split(' ');
    return {...d, live: true, first, rest: rest.join(' ')};
  }),
  {id: 'other', label: 'No single desktop', first: 'No single', rest: 'desktop'},
  {id: 'retired', label: 'Desktops outside the current release matrix', first: 'Outside', rest: 'matrix'}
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

// Runs are newest first. The row ID breaks ties, but cannot tell us which build ran last.
const completed = automatic.filter(c => ['passed', 'elsewhere', 'failed'].includes(c.result));
const latestAt = completed[0]?.at;
const latest = completed.filter(c => c.at === latestAt);
const latestBuilds = unique(latest.map(c => c.build));
const latestBuild = latestBuilds.length === 1 ? latestBuilds[0] : '';
const resultWord = latest.length > 1 ? 'results' : 'result';
const latestResult = latestAt
  ? esc(['Latest completed automated ' + resultWord, time(latestAt), latestBuild].filter(Boolean).join(' · '))
  : 'No completed automated results yet';
const testNote = completed.length ? 'Each test ran by itself on a published build.' : '';

function intro() {
  return `<div class="intro"><p>put.gd is a Linux app for screenshots, screen recording, editing and sharing.</p><small>${
    autoView || current === 'actions' ? latestResult : `<code>${esc(tag)}</code> · Released ${day(report.at)}`}</small></div>`;
}

function footer() {
  const lines = [
    current === 'release' && 'A dot in the table means that no such check is recorded. “Not run” includes checks that weren’t finished.',
    current === 'release' && report.waiting && `${report.waiting} more release checks could only start once the release was public. They aren’t counted.`,
    report.pictures && `The pictures show put.gd ${esc(report.pictures)} with example content. They show what is checked, not a test run.`
  ];
  return `<footer><h2>About this page</h2><ul>${lines.filter(Boolean).map(l => `<li>${l}</li>`).join('')}</ul><a class="link" href="${esc(report.detailed)}">Open the detailed map ↗</a></footer>`;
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
  const rows = checks.filter(c => columnOf(c) === d.id).sort(byRank(RESULTS)), failed = count(rows, 'failed');
  const tip = [`<b>${esc(d.label)}</b>`, d.required === false && 'Optional for a release',
    ...RESULTS.filter(r => count(rows, r)).map(r => count(rows, r) + ' ' + LABELS[r].toLowerCase())];
  return `<a class="tower ${d.live ? '' : 'extra'}" href="${listLink('', d.id)}" aria-label="${esc(d.label + ': ' + (summary(rows) || 'nothing yet'))}">
    <strong>${rows.length}</strong><span class="stack" style="--wide:${Math.min(5, rows.length || 1)}">${rows.map(c => mark(c.result)).join('')}</span>
    <span class="phoneName">${esc(d.first + ' ' + d.rest)}</span>
    <span class="phoneCount">${rows.length ? `${passes(rows)} of ${rows.length} passed` : 'No results yet'}${failed ? ` · <span class="bad">${failed} failed</span>` : ''}</span>
    ${bar(rows)}<span class="tip">${tip.filter(Boolean).map(t => `<span>${t}</span>`).join('')}</span></a>`;
}

const stat = (state, n, link, words, more = '') => n ? `<a class="stat" href="${link}">${mark(state)}<b>${n}</b> ${words}${more && `<small>${more}</small>`}</a>` : '';
const repaired = rows => rows.some(isFixed) ? rows.filter(isFixed).length + ' fixed since' : '';

// The number of the page: the actions that passed their test. What is left stands beside it.
function proven() {
  const passed = count(automatic, 'passed'), again = report.rerunning;
  const more = [report.both && `<a href="#actions/both"><b>${report.both}</b> of them</a> failed on another desktop.`,
    report.elsewhere && `<a href="#actions/elsewhere"><b>${report.elsewhere}</b> more</a> passed with a test that was shown to catch the fault on another desktop.`].filter(Boolean).join(' ');
  const builds = [
    testNote,
    unique(completed.map(c => c.build).filter(Boolean)).length > 1 && 'Automated results span multiple builds.',
    latestBuild && `The most recent completed ${resultWord} shown here used <code>${esc(latestBuild)}</code>.`,
    report.pictures && `The example pictures show <code>${esc(report.pictures)}</code>.`
  ].filter(Boolean).join(' ');
  return `<div class="lead proven"><div><h1><a href="#actions/passed">${report.passed}</a> of ${report.actionCount} actions tested and passed</h1>${more ? `<p class="second">${more}</p>` : ''}<p class="why">An action counts once it has passed on at least one desktop, and its own page says where.${builds && ' ' + builds}${
    again ? ` ${plural(again, 'earlier result is', 'earlier results are')} being run again after a change to ${again === 1 ? 'its check' : 'their checks'}.` : ''}</p></div><div class="stats">${
    stat('passed', passed, '#runs///passed', passed === 1 ? 'result passed' : 'results passed')}${
    stat('elsewhere', count(automatic, 'elsewhere'), '#runs///elsewhere', 'passed, test shown on another desktop')}${
    stat('failed', count(automatic, 'failed'), '#runs///failed', count(automatic, 'failed') === 1 ? 'result failed' : 'results failed', repaired(automatic))}${
    stat('couldnt-run', count(automatic, 'couldnt-run'), '#runs///couldnt-run', 'couldn’t run')}${
    stat('untested', report.untested, '#actions/untested', report.untested === 1 ? 'action not tested yet' : 'actions not tested yet')}</div></div>`;
}

function lead() {
  const kinds = unique(checks.map(c => c.key)).length;
  return `<div class="lead"><h3><span>${checks.length}</span> release checks</h3><p class="why">${kinds} different checks. Most are repeated on several desktops and packages. Each square is one of them.</p>${
    ['passed', 'failed', 'not-run'].map(r => stat(r, count(checks, r), listLink('', '', r), LABELS[r].toLowerCase(), r === 'failed' ? repaired(checks) : '')).join('')}</div>`;
}

function feature(area, example, shown) {
  const rows = areaRows(area), failed = count(rows, 'failed');
  const cells = shown.map(d => {
    const set = rows.filter(c => columnOf(c) === d.id), style = 'cell' + (d.live ? '' : ' extra');
    if (!set.length) return `<span class="${style} empty">·</span>`;
    const text = esc(`${area}, ${d.label}: ${summary(set)}`);
    return `<a class="${style}" href="${listLink(area, d.id)}" title="${text}" aria-label="${text}"><span><b>${passes(set)}</b>/${set.length}</span>${bar(set)}</a>`;
  });
  return `<div class="feature"><a class="area" href="${listLink(area)}">${thumb(area)}<span><strong>${esc(area)}</strong>${
    example ? `<span class="example">${esc(example)}</span>` : ''}<small>${plural(rows.length, 'check')}${
    failed ? ` · <span class="bad">${failed} failed</span>` : ''}</small><small class="phoneOnly">${
    RESULTS.filter(r => r !== 'failed' && count(rows, r)).map(r => count(rows, r) + ' ' + LABELS[r].toLowerCase()).join(' · ')}</small></span></a>${cells.join('')}</div>`;
}

function release() {
  const shown = columns.filter(d => !d.containerOnly && (d.live || checks.some(c => columnOf(c) === d.id))), example = examples();
  const optional = desktops.filter(d => !d.required && !d.containerOnly).map(d => d.label.split('/')[0]);
  main.style.setProperty('--columns', shown.length);
  main.style.setProperty('--most', Math.max(40, ...shown.map(d => checks.filter(c => columnOf(c) === d.id).length)));
  main.innerHTML = `${intro()}<section class="headline">${proven()}</section><div class="recordhead"><h2>Checks of the stable release ${esc(tag.replace(/^v/, ''))}</h2><p>These come from the release’s own record. They aren’t in the number above.</p></div><div class="sky">${lead()}${shown.map(tower).join('')}</div>
    <div class="axis">${finder('Find a check…')}${shown.map(d => `<a class="${d.live ? '' : 'extra'}" href="${listLink('', d.id)}" aria-label="${esc(d.label)}">${esc(d.first)}<small>${esc(d.rest)}</small></a>`).join('')}</div>
    <div class="matrixkey"><span>Passed / total by feature${count(checks, 'elsewhere') ? '. After a +: the test was shown to catch the fault on another desktop' : ''}</span>${optional.length ? `<span>${esc(optional.join(', ').replace(/, ([^,]*)$/, ' and $1'))} ${optional.length === 1 ? 'is' : 'are'} optional for a release.</span>` : ''}
    <a href="${listLink()}">All ${checks.length} checks →</a></div><div id="rows"></div>${footer()}`;
  findChecks(() => areas().map(a => feature(a, example[a], shown)).join(''));
}

function findChecks(defaultRows) {
  const input = $('.finder input');
  function draw() {
    const term = input.value.trim().toLowerCase();
    $('#rows').innerHTML = term ? grouped(checks.filter(c => matches(c, term)), false) : defaultRows();
  }
  input.value = history.state?.term || '';
  input.oninput = () => { keepTerm(input.value); draw(); };
  draw();
}
// Each bar compares counts within its column. A pass shown elsewhere has its own link.
function runTable(groups, title) {
  const states = ['passed', 'failed', 'couldnt-run'];
  const number = n => n.toLocaleString('en-US');
  const max = Object.fromEntries(states.map(s => [s, Math.max(...groups.map(g => count(g.rows, s)))]));
  function row({name, rows, area, desktop}) {
    const link = (s, text) => `<a href="${listLink(area, desktop, s)}" aria-label="${esc(name)}, ${s ? count(rows, s) + ' ' + LABELS[s].toLowerCase() : summary(rows)}">${text}</a>`;
    const cells = states.map(s => {
      const n = count(rows, s);
      const bar = s === 'passed' || !n ? '' : `<span><i style="width:${100 * n / max[s]}%"></i></span>`;
      return `<td class="${s}">${n ? link(s, `<b>${number(n)}</b>${bar}`) : '<span>0</span>'}</td>`;
    });
    const label = desktop ? esc(name).replace(/\/(.+)$/, '<small> / $1</small>') : esc(name);
    const extra = ['elsewhere', 'not-run'].filter(s => count(rows, s)).map(s => link(s, count(rows, s) + ' ' + LABELS[s].toLowerCase()));
    return `<tr><th scope="row">${rows.length ? link('', label) : label}${extra.join('')}</th>
      <td>${number(rows.length)}</td>${cells.join('')}</tr>`;
  }
  return `<table class="runs"><thead><tr><th scope="col">${title}</th><th scope="col">Total</th>${
    states.map(s => `<th scope="col">${LABELS[s]}</th>`).join('')}</tr></thead><tbody>${groups.map(row).join('')}</tbody></table>`;
}

function automation() {
  if (!automatic.length) {
    main.innerHTML = `${intro()}<section class="page"><h1>No automated results yet</h1><a class="link" href="#release">See the ${released.length} release checks →</a></section>${footer()}`;
    return;
  }
  const {passed, actionCount, both, untested, elsewhere, rerunning} = report;
  const passedHere = count(automatic, 'passed'), passedElsewhere = count(automatic, 'elsewhere');
  const byDesktop = columns.map(d => ({name: d.label, desktop: d.id, rows: automatic.filter(c => columnOf(c) === d.id)}))
    .filter(g => g.rows.length || column(g.desktop).live);
  const byFeature = areas().map(area => ({name: area, area, rows: areaRows(area)}))
    .sort((a, b) => count(b.rows, 'failed') - count(a.rows, 'failed') ||
      count(b.rows, 'couldnt-run') - count(a.rows, 'couldnt-run') || a.name.localeCompare(b.name));
  const metric = (href, state, value, label, detail = '') => {
    const unit = state === 'untested' ? `<small>${value === 1 ? 'action' : 'actions'}</small>` : '';
    const content = `<b>${value} ${unit}</b><span>${label} ${value ? '›' : ''}</span><small>${detail}</small>`;
    return value ? `<a href="${href}" class="${state}">${content}</a>` : `<div>${content}</div>`;
  };
  main.innerHTML = `<section class="coverage">
    <div><h1><a href="#actions/passed">${passed}</a> of ${actionCount} <span>actions tested and passed</span></h1>
      <p>On at least one desktop.${both ? ` <a class="link bad" href="#actions/both">${both} also failed elsewhere.</a>` : ''}</p>
      ${elsewhere ? `<a class="link" href="#actions/elsewhere">${elsewhere} more passed with a test shown to catch the fault on another desktop.</a>` : ''}</div>
    <div class="openCounts">${metric('#runs///failed', 'failed', count(automatic, 'failed'), 'Failed', repaired(automatic))}
      ${metric('#runs///couldnt-run', 'couldnt-run', count(automatic, 'couldnt-run'), 'Couldn’t run')}
      ${metric('#actions/untested', 'untested', untested, 'Not tested yet')}</div>
    </section>
    <div class="runHeading"><h2>By desktop</h2><small>${latestResult}</small>
    ${passedHere ? `<a href="#runs///passed">${passedHere.toLocaleString('en-US')} passed</a>` : ''}
    ${passedElsewhere ? `<a href="#runs///elsewhere">${passedElsewhere} passed, test shown elsewhere</a>` : ''}
    <a href="#runs///">All ${automatic.length.toLocaleString('en-US')} results →</a></div>
    ${runTable(byDesktop, 'Desktop')}
    <div class="runHeading"><h2>By feature</h2>${finder('Find a check…')}</div>
    <div id="rows"></div>
    <footer>${testNote}${rerunning ? ` ${plural(rerunning, 'earlier result is', 'earlier results are')} being run again after a change to ${rerunning === 1 ? 'its check' : 'their checks'}.` : ''}</footer>`;
  findChecks(() => runTable(byFeature, 'Feature'));
}


// ------------------------------------------------------------ lists of checks

function matches(c, term) {
  return [c.title, c.area, c.on_desktop, MACHINES[c.placement], column(columnOf(c)).label, c.build || tag, packageName(c.package), c.issue && '#' + c.issue,
    LABELS[c.result], isFixed(c) && 'fixed since'].join(' ').toLowerCase().includes(term);
}

// These are warnings about automated runs, separate from both sets of results.
function checkWarnings(c, desktop) {
  if (c.auto && !c.isCheck) return [];
  return (report.checksUnexplained[c.key] || []).filter(w => !desktop || columnOf(w) === desktop).map(w => {
    const place = [column(columnOf(w)).label, packageName(w.package), w.scale && w.scale + '%', MACHINES[w.placement]];
    return ['Unconfirmed automated failure', ...place, w.build, time(w.at), w.issue && 'Issue #' + w.issue].filter(Boolean).join(' · ');
  });
}

function checkRow(c, warnings = '') {
  const facts = [c.shows, c.on_desktop, packageName(c.package), MACHINES[c.placement], c.auto && `${c.build}, ${day(c.at)}`, c.issue && 'Issue #' + c.issue, isFixed(c) && 'Fixed since'];
  return `<a class="item" href="${c.link}"><span><strong>${esc(c.title)}</strong><small>${esc(facts.filter(Boolean).join(' · '))}</small>${warnings}</span>${status(c.result)}<span aria-hidden="true">›</span></a>`;
}

// One line for each different check, with a mark for every place it was done. Failures first.
function grouped(rows, openSingle, desktop) {
  if (!rows.length) return '<p class="amount" role="status">Nothing matches.</p>';
  const sets = new Map(), issues = unique(rows.filter(c => c.issue).map(c => c.issue));
  for (const c of rows) sets.set(c.key, [...(sets.get(c.key) || []), c]);
  const order = [...sets.values()].map(set => set.sort(byRank(['failed', 'passed', 'elsewhere', 'couldnt-run', 'not-run'])))
    .sort((a, b) => count(b, 'failed') - count(a, 'failed'));
  return `<p class="amount" role="status">${plural(rows.length, autoView ? 'result' : 'check')}, ${order.length} different${issues.length ? ', ' + plural(issues.length, 'GitHub issue') : ''}</p>` + order.map(set => {
    const warnings = checkWarnings(set.find(c => !c.auto || c.isCheck) || set[0], desktop).map(line => `<small>${esc(line)}</small>`).join('');
    if (set.length === 1) return checkRow(set[0], warnings);
    const names = unique(set.filter(c => c.issue).map(c => `#${c.issue}${isFixed(c) ? ', fixed since' : ''}`));
    return `<details class="sentence" ${openSingle && order.length === 1 ? 'open' : ''}><summary><span><strong>${esc(set[0].title)}</strong><small>${esc([summary(set), ...names].join(' · '))}</small>${warnings}</span><span class="marks" aria-hidden="true">${set.map(c => mark(c.result)).join('')}</span></summary>${set.map(row => checkRow(row)).join('')}</details>`;
  }).join('');
}

const options = (pairs, selected) => pairs.map(([value, name]) => `<option value="${esc(value)}" ${value === selected ? 'selected' : ''}>${esc(name)}</option>`).join('');

function checkList(area, desktop, result) {
  area = areas().includes(area) ? area : '';
  const results = [['', 'All results'], ...RESULTS.filter(r => count(checks, r)).map(r => [r, LABELS[r]])];
  if (!results.some(([value]) => value === result)) result = '';  // an old link to failures, when none are left
  const title = (desktop, result) => area || column(desktop)?.label || LABELS[result] || (autoView ? 'All automated results' : 'All release checks');
  show(title(desktop, result),
    `<div class="tools">${finder('Find a check…')}<select id="onDesktop" aria-label="Desktop">${options([['', 'All desktops'], ...columns.filter(d => autoView || !d.containerOnly).map(d => [d.id, d.label])], desktop)}</select>
     <select id="withResult" aria-label="Result">${options(results, result)}</select></div><div id="matches"></div>`,
    autoView ? 'Automated runs' : 'Release checks · ' + tag);
  const input = $('input', sheet), where = $('#onDesktop'), what = $('#withResult');
  function draw() {
    const term = input.value.trim().toLowerCase();
    const note = autoView && what.value === 'couldnt-run' ? '<p class="quiet">The test couldn’t start or finish, so we don’t know whether put.gd passed.</p>' : '';
    $('#matches').innerHTML = note + grouped(checks.filter(c => (!area || c.area === area) && (!where.value || columnOf(c) === where.value) &&
      (!what.value || c.result === what.value) && matches(c, term)), true, where.value);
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

const figure = i => picturesOf(i).length ? `<figure><div class="gallery"></div><figcaption>Example${report.pictures ? ' from ' + esc(report.pictures) : ''}. The picture shows sample content.</figcaption></figure>` : '';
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
  const without = report.notHere[c.key] || [];
  const session = desktops.find(d => d.id === c.desktop)?.label.split('/')[1];
  const where = esc(c.on_desktop) + (c.auto ? '' : c.dropped ? ' · Outside the current release matrix' : c.desktop ? session ? ' · ' + esc(session) : '' : ' · No single desktop');
  const commit = (repo, sha) => `<a class="link" href="${repo}commit/${encodeURIComponent(sha)}" target="_blank" rel="noopener"><code>${esc(sha.slice(0, 9))}</code></a>`;
  const facts = [['Where', where], ['Package', esc(packageName(c.package))], ['Build', `<code>${esc(c.build || tag)}</code>`],
    c.buildCommit && ['App commit', commit(REPOSITORY, c.buildCommit)],
    c.harnessCommit && ['Test commit', commit(HARNESS, c.harnessCommit)],
    c.auto ? ['Ran', time(c.at)] : ['For release', `<code>${esc(tag)}</code> · ${day(report.at)}`],
    c.auto && ['Machine', MACHINES[c.placement]],
    c.lastTry && ['Later try', `Couldn’t run on ${time(c.lastTry.at)}, <code>${esc(c.lastTry.build)}</code>`],
    c.newerFailure && ['A newer run', `Failed on ${time(c.newerFailure.at)}, not explained yet, <code>${esc(c.newerFailure.build)}</code>`]];
  const more = [
    c.shows && `<p>${esc(c.shows)}</p>`,
    isFixed(c) && `<p class="fixed"><b>Fixed since, ${c.auto ? 'in a later build' : 'in the next release'}.</b> <a class="link" href="${REPOSITORY}pull/${Number(isFixed(c))}" target="_blank" rel="noopener">See the fix, #${Number(isFixed(c))} ↗</a></p>`,
    c.olderCheck && `<p class="quiet">${c.result === 'failed' ? 'Found with an older version of this check. No newer run has proven that it works.' : 'This check was changed after this run. The result is for the build named above.'}</p>`,
    c.unrecorded && '<p class="quiet">The version of the check that found this wasn’t recorded. No newer run has proven that it works.</p>',
    c.saw?.length && `<h3>What the test reported</h3><ul class="saw">${c.saw.map(s => `<li>${esc(s)}</li>`).join('')}</ul>`,
    c.shownOn && `<p class="quiet">Passed. ${esc(shownElsewhere(c.shownOn))}</p>`,
    c.result === 'not-run' && '<p class="quiet">This check wasn’t run for the release, or wasn’t finished.</p>'];
  show(c.title, `<div class="checkbody"><div class="record"><div class="outcome">${status(c.result)}${c.issue ? issueLink(c.issue, undefined, 'bad') : ''}</div>${factList(facts)}${more.filter(Boolean).join('')}</div>${
    pictured ? figure(pictured) : ''}</div>${
    checkWarnings(c).map(line => `<p class="quiet">${esc(line)}</p>`).join('')}${
    used.length ? `<h3>Actions in put.gd</h3>${used.map(i => `<a class="item sublink" href="#action/${encodeURIComponent(i.id)}"><span>${esc(i.name)}</span><span aria-hidden="true">›</span></a>`).join('')}` : ''}${
    elsewhere.length ? `<h3>Same ${c.auto ? 'test' : 'check'} elsewhere</h3>${elsewhere.map(row => checkRow(row)).join('')}` : ''}${
    without.length ? `<h3>Where it doesn’t apply</h3>${desktops.map(d => [d.label, without.filter(n => n[0] === d.label)]).filter(([, n]) => n.length).map(([label, n]) => desktopRow(label, null, n)).join('')}` : ''}`,
  c.area + (c.auto ? ' · Automated result' : ' · Check ' + c.id));
  drawFigure(pictured);
}

// ---------------------------------------------------------------- app actions

// A choice in the list: an action can have passed on one desktop and failed on another. It is in both lists then, and in “Passed and failed”.
const CHOICES = ['passed', 'elsewhere', 'failed', 'couldnt-run', 'untested'], FILTERS = ['passed', 'elsewhere', 'failed', 'both', 'couldnt-run', 'untested'];
const ran = (cell, result) => cell[1].filter(r => r[2] === result);
// The desktops with this result. A desktop where something of it failed is no desktop where it passed.
const where = (i, result) => i.cells.flatMap((c, k) => !c || !(c[0] === result || result === 'couldnt-run' && ran(c, result).length) ? [] :
  [desktopName(desktops[k].label).trim() + (c[0] === result ? '' : ` (${unique(ran(c, result).map(r => packageName(r[3]))).join(', ')})`)]);
const chosen = (i, choice) => !choice || (choice === 'both' ? i.passed === 'passed' && i.result === 'failed' : choice === 'couldnt-run' ? where(i, choice).length > 0 : i.passed === choice || i.result === choice && !['passed', 'elsewhere'].includes(choice));
const chosenOf = (items, choice) => items.filter(i => chosen(i, choice));
const outcome = i => CHOICES.filter(c => chosen(i, c)).map(c => status(c)).join('');
const unexplained = i => (i.open || []).map(([label, issue]) => `A run failed on ${desktopName(label)} and ${issue ? `isn’t confirmed yet, issue #${issue}` : 'nobody has explained it yet'}.`);
// Where the desktop, or put.gd with this package, doesn't have what the action is about.
const notHere = i => i.notHere ? [`Doesn’t apply on ${i.notHere.map(([label, format]) => desktopName(label) + (format ? ` (${packageName(format)})` : '')).join(', ')}.`] : [];
let choice = '';

// The numbers of a part of the app. Each action counts once, so that they add up, and a number says what else is true of its actions.
function breakdown(items, choice) {
  const words = {passed: 'passed elsewhere', elsewhere: 'passed with a test shown elsewhere', failed: 'failed elsewhere', 'couldnt-run': 'couldn’t run elsewhere'};
  return CHOICES.map(c => {
    const mine = items.filter(i => (CHOICES.includes(choice) ? choice : CHOICES.find(k => chosen(i, k))) === c);
    const too = Object.keys(words).filter(k => k !== c).map(k => [k, mine.filter(i => chosen(i, k)).length]).filter(([, n]) => n);
    return mine.length ? `<span class="${c}">${mine.length} ${LABELS[c].toLowerCase()}${too.length ? ` (${too.map(([k, n]) => `${n < mine.length ? n + ' of them ' : ''}${words[k]}`).join(', ')})` : ''}</span>` : '';
  }).join('');
}

function actions() {
  const items = catalog.items, twice = items.filter(i => CHOICES.filter(c => chosen(i, c)).length > 1).length;
  main.innerHTML = `${intro()}<section class="actionhead"><div><h1>${items.length} app actions</h1><p>Buttons, gestures, shortcuts and commands in ${Object.keys(places).length} parts of put.gd. One test can cover several of them.</p></div>
    <div class="fabric" aria-hidden="true">${items.slice().sort(byRank(CHOICES)).map(i => `<i class="${i.result}"></i>`).join('')}<small>One square per action. Red failed somewhere, even if it passed elsewhere.</small></div></section>
    <div class="choices">${['', ...FILTERS].filter(c => chosenOf(items, c).length).map(c => `<button data-choice="${c}" class="${c}">${LABELS[c] || 'All'} <b>${chosenOf(items, c).length}</b></button>`).join('')}</div>${
    twice ? `<p class="overlap">${plural(twice, 'action')} had different results in different places, and ${twice === 1 ? 'is' : 'are'} in more than one of these lists.</p>` : ''}
    <div class="tools filters">${finder('Find an action…')}</div><div id="rows"></div>${footer()}`;
  const order = Object.keys(places).sort((a, b) => !!places[b][1].length - !!places[a][1].length || items.filter(i => i.place === b).length - items.filter(i => i.place === a).length);
  function draw() {
    const term = $('input', main).value.trim().toLowerCase();
    const shown = chosenOf(items, choice).filter(i => (i.name + ' ' + places[i.place][0]).toLowerCase().includes(term));
    main.querySelectorAll('[data-choice]').forEach(b => b.setAttribute('aria-pressed', b.dataset.choice === choice));
    $('#rows').innerHTML = order.map(id => {
      const mine = shown.filter(i => i.place === id);
      if (!mine.length) return '';
      return `<details class="place" data-place="${esc(id)}" ${term || choice ? 'open' : ''}><summary><span class="area">${thumb(places[id][0])}<span><strong>${esc(places[id][0])}</strong><small>${plural(mine.length, 'action')}</small></span></span><span class="breakdown">${breakdown(mine, choice)}</span></summary><div class="placepic"></div>${
        mine.map(i => {
          const lines = [...CHOICES.filter(c => where(i, c).length).map(c => LABELS[c] + ' on ' + where(i, c).join(', ') + '.'), ...unexplained(i), ...notHere(i)];
          return `<a class="item" href="#action/${encodeURIComponent(i.id)}"><span>${esc(i.name)}${lines.length ? `<small>${esc(lines.join(' '))}</small>` : ''}</span><span class="right">${outcome(i)}</span><span aria-hidden="true">›</span></a>`;
        }).join('')}</details>`;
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
  main.querySelectorAll('[data-choice]').forEach(button => button.onclick = () => {
    choice = button.dataset.choice;
    history.replaceState(history.state, '', address());
    draw();
  });
  draw();
}

function desktopRow(label, cell, not) {
  const name = `<strong>${esc(label)}</strong>`;
  if (!cell && not.length) return `<div class="item"><span>${name}<small>${esc(not.map(([, format, why]) => (format ? packageName(format) + ': ' : '') + why).join(' '))}</small></span><span class="right">${status('not-here')}</span></div>`;
  if (!cell) return `<div class="item"><span>${name}</span><small>${LABELS.untested}</small></div>`;
  const runLabel = ([, build, , format, , , placement]) => [build, packageName(format), MACHINES[placement]].filter(Boolean).join(' · ');
  const [state, runs, issues] = cell, facts = [...unique(runs.map(runLabel)), ...unique(runs.map(r => r[5]).filter(Boolean)).map(d => 'Passed. ' + shownElsewhere(d)), ...issues.map(n => 'Issue #' + n), ...not.map(([, format, why]) => LABELS['not-here'] + (format ? ` (${packageName(format)})` : '') + ': ' + why)];
  const states = ['failed', 'couldnt-run'].filter(s => ran(cell, s).length);
  const line = `<span>${name}<small>${facts.map(esc).join(' · ')}</small></span><span class="right">${unique([...states, ...(state === 'failed' ? [] : [state])]).map(s => status(s)).join('')}</span>`;
  const link = (id, text) => automatic.some(c => c.id === id) ? `<a class="item" href="#run/${id}">${text}<span aria-hidden="true">›</span></a>` : `<div class="item">${text}</div>`;
  if (runs.length === 1) return link(runs[0][4], line);
  return `<details class="desktop"><summary>${line}</summary><div class="results">${runs.map(r =>
    link(r[4], `<span>${esc(runLabel(r))}<small>${time(r[0])}${r[5] ? ' · ' + esc(shownElsewhere(r[5])) : ''}</small></span>${status(r[2])}`)).join('')}</div></details>`;
}

function actionDetail(i) {
  const issues = unique(i.cells.flatMap(c => c?.[2] || [])), required = i.cells.filter((c, k) => desktops[k].required), other = required.filter(c => c?.[0] === 'elsewhere').length;
  show(i.name, `<div class="outcome">${outcome(i)}${required.every(c => ['passed', 'elsewhere'].includes(c?.[0])) ? `<span>Passed on every required desktop${other ? `. For ${other} of them the test was shown to catch the fault on another desktop` : ''}</span>` : ''}</div>${
    unexplained(i).map(line => `<p class="quiet">${esc(line)}</p>`).join('')}${
    issues.length ? `<p class="quiet">GitHub issues: ${issues.map(n => issueLink(n, '#' + n) + (automatic.some(c => c.issue === n && c.fixed) ? ' (fixed since)' : '')).join(', ')}</p>` : ''}${figure(i)}${
    i.result === 'untested' && !i.notHere ? '' : `<h3>Results by desktop</h3>${i.cells.map((cell, k) => desktopRow(desktops[k].label, cell, (i.notHere || []).filter(n => n[0] === desktops[k].label))).join('')}`}`, places[i.place][0]);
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

// The page behind the sheet, with what is chosen on it.
const address = () => '#' + current + (current === 'actions' && choice ? '/' + choice : '');

function closeSheet() {
  history.replaceState(null, '', address());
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
  const wanted = name === 'actions' ? FILTERS.find(c => c === rest[0]) || '' : base === current ? choice : '';
  if (base !== current || wanted !== choice) {
    current = base;
    choice = wanted;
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
