import { askRoot, errorText, heardText, icons, initLive, language, locale, openTrouble, renderMap, t, texts, translate, withoutClass } from './live.js';
const mode = new URLSearchParams(location.search).get('mode') === 'service' ? 'service' : 'browser';
const $ = id => document.getElementById(id);
let observedRoot = null, checkedAt = '', asking = false, rootMark = 0, playing = null, trouble = '';
let readAt = 0, seenAs = '', picked = false, agreed = '', listedFor = '';
let uploadedSetup = null, selectedPackage = null, pendingAssociation = null, rootGames = null, failed = null, working = null;
let state = { revision: 0, setups: [], sessions: [] }, store, busy = false, dirty = false;
const setupForm = $('setup-form');
const kept = { get: key => { try { return localStorage.getItem(key); } catch { return null; } }, set: (key, value) => { try { if (value) localStorage.setItem(key, value); else localStorage.removeItem(key); } catch { /* not kept */ } } };

for (const item of document.querySelectorAll('[data-icon]')) {
  item.insertAdjacentHTML('afterbegin', icons[item.dataset.icon]);
}
translate();

let noticeTimer = 0, said = '';
/// Says something in a word: an error until something else is said, anything else for as long as it takes to read. Of an error the first
/// sentence shows, the rest on request; but at once where it keeps from doing harm.
/// `undo`: a button beside it, of that `name`, which does `act` and then is gone.
function notice(message, error = false, detail = '', undo = null) {
  clearTimeout(noticeTimer);
  said = message;
  if (message && !error) noticeTimer = setTimeout(() => notice(''), undo ? 30000 : 3000 + 50 * message.length);
  $('notice-undo').hidden = !undo; $('notice-undo').textContent = undo?.name ?? ''; $('notice-undo').onclick = () => { notice(''); undo.act(); };
  const first = error ? /^.*?[.!?](?=\s|$)/s.exec(message)?.[0] ?? message : message, rest = message.slice(first.length).trim();
  if (detail === message) detail = '';
  delete $('notice').dataset.t; $('notice').textContent = first; $('notice').className = error ? 'error' : '';
  $('notice-detail').textContent = [rest, detail].filter(Boolean).join('\n');
  $('notice-details').hidden = !rest && !detail; $('notice-details').open = ['perhaps', 'runNotSavedDo', 'installPerhaps'].some(key => rest.includes(t(key)));
  $('notice-close').hidden = !error;
}
$('notice-close').onclick = () => notice('');

/// Asks by the button it is about, in a word: whether to `act`. What is lost by it, if anything, is said under it. Only one thing is
/// asked at a time, and no more once the game on the root is not what it was when it was asked.
let asked = null;
const gameKey = () => observedRoot && ['mac', 'session', 'run', 'running', 'error'].map(key => observedRoot[key]).join();
function ask(anchor, question, act, loss = '', no = t('cancel')) {
  asked?.end(false);
  notice('');
  return new Promise(resolve => {
    const box = make('div', '', { className: 'ask' }), yes = button(act, () => end(true), '');
    const outside = e => { if (!box.contains(e.target)) end(false); };
    const keys = e => {
      if (e.key === 'Escape') { e.stopPropagation(); end(false); }
      if (e.key === 'Enter' && e.repeat) e.preventDefault();  // Holding Enter does not agree.
    };
    function end(answer) {
      if (asked?.end !== end) return;
      asked = null; box.remove(); removeEventListener('pointerdown', outside, true); anchor.focus?.(); resolve(answer);
    }
    asked = { end, key: gameKey() };
    box.setAttribute('role', 'alertdialog'); box.setAttribute('aria-label', question); box.onkeydown = keys;
    const buttons = make('div', '', { className: 'buttons' });
    buttons.append(yes, button(no, () => end(false)));
    box.append(make('strong', question), ...(loss ? [make('p', loss, { className: 'hint' })] : []), buttons);
    document.body.append(box);
    const at = anchor.getBoundingClientRect(), w = box.offsetWidth, h = box.offsetHeight;
    box.style.left = Math.max(8, Math.min(innerWidth - w - 8, at.left + at.width / 2 - w / 2)) + 'px';
    box.style.top = (at.bottom + h + 16 < innerHeight ? at.bottom + 8 : Math.max(8, at.top - h - 8)) + 'px';
    addEventListener('pointerdown', outside, true);
    yes.focus();
  });
}
let focused = null;
/// `devices`: not the list and the map, whose further commands wait.
function lock(value, devices = false) {
  // Disabling the focused control drops the keyboard's place; it returns there afterwards.
  if (value && !busy) focused = document.activeElement;
  busy = value;
  document.querySelectorAll('button,input,textarea,select').forEach(e => { if (devices && e.closest('#devices,#board')) return; e.disabled = value || 'locked' in e.dataset; });
  rootButtons();
  const active = document.activeElement;
  if (value || (active !== document.body && active?.offsetParent)) return;
  // The control may be gone: Start turns into Pause.
  if (focused?.offsetParent) focused.focus();
  else if (focused && focused !== document.body) [...document.querySelectorAll('#tools button')].find(b => b.offsetParent)?.focus();
}

/// The page has one layout and two states: running a game, and setting one up (docs/organizer-menu.md).
const preparing = () => location.hash === '#prepare';
function view() {
  const was = document.body.classList.contains('setting'), name = t(preparing() ? 'setUp' : 'details');
  document.body.classList.toggle('setting', preparing());
  $('panel').querySelector('h2').textContent = $('toggle-panel').title = name; $('toggle-panel').setAttribute('aria-label', name); $('panel').setAttribute('aria-label', name);
  if (preparing() && !was) {
    sideShown('devices', !narrow.matches); sideShown('panel', true);
  } else if (!preparing() && was) layout();
  scrollTo(0, 0);
  showBar(); renderMap(); refresh();
}
window.addEventListener('hashchange', view);

const narrow = matchMedia('(max-width:850px)');
/// Opens or closes a sidebar. Where the screen is too narrow for both beside the map, they cover it, one at a time.
function side(name, open) {
  if (narrow.matches && open) for (const other of ['devices', 'panel']) sideShown(other, false);
  sideShown(name, open); renderMap();
  if (!narrow.matches && !(preparing() && name === 'panel')) kept.set('bricks-side-' + name, open ? 'open' : 'closed');
}
function sideShown(name, open) { $(name).hidden = !open; $('toggle-' + name).setAttribute('aria-expanded', open); }
for (const name of ['devices', 'panel']) $('toggle-' + name).onclick = () => side(name, $(name).hidden);
for (const item of document.querySelectorAll('[data-close]')) item.onclick = () => { side(item.dataset.close, false); $('toggle-' + item.dataset.close).focus(); };
/// The sidebars as they were left on this browser: first, the devices and not the details. Where the screen is narrow, none.
function layout() { sideShown('devices', !narrow.matches && kept.get('bricks-side-devices') !== 'closed'); sideShown('panel', !narrow.matches && kept.get('bricks-side-panel') === 'open'); }
narrow.addEventListener('change', layout);

/// The revision of the setup being edited, as it was when its editing began.
let base = 0;
function edit(setup, copy = false) {
  if (dirty && !confirm(t('discardQ'))) return;
  for (const key of ['id','name','game','info','assignments','cards']) setupForm.elements[key].value = setup?.[key] ?? '';
  if (copy) { setupForm.elements.id.value = ''; setupForm.elements.name.value = t('copyOf', { name: setupForm.elements.name.value }); }
  base = copy ? 0 : setup?.revision ?? 0; $('ready-saved').hidden = true;
  rowCounts(); changed(copy); setupForm.hidden = false;
  $('device-rows').open = !!setupForm.elements.assignments.value.trim(); $('card-rows').open = !!setupForm.elements.cards.value.trim();
  setupForm.elements.name.focus(); setupForm.scrollIntoView({ block: 'nearest' });
}
function useGame(name) {
  location.hash = 'prepare'; setupForm.hidden = false; setupForm.elements.game.value = name; changed(true);
  setupForm.elements.game.focus();
  notice(t('nameFilledIn'));
}
/// Makes a saved setup ready to play: takes it as it is now and, with a root there to put it on, puts it on. What was
/// taken before and neither changed nor played since is taken again rather than twice. `anchor` is the button that was pressed. A `game` with no
/// setup yet gets one, without any values of its own: if it needs some, the root says which.
async function makeReady(anchor, id, name = '', seed = 1, game = '') {
  if (busy || (!game && dirty && !confirm(t('readyUnsavedQ')))) return;
  const before = !name && state.sessions.findLast(s => s.setup.id === id && !lacksChange(s) && !s.associations?.length);
  if (!await consent(anchor)) return;
  if (game) {
    if (!await execute({ op: 'save-setup', revision: state.revision, id: '', name: game, game, info: '', assignments: '', cards: '' }, true)) { agreed = ''; return; }
    id = state.setups.at(-1).id;
  }
  if (!before && !await execute({ op: 'create-session', revision: state.revision, name: name || suggestName(id), seed, setup: id }, true)) { agreed = ''; return; }
  sessionName.value = ''; keepName(); nameSession();
  if (!dirty) setupForm.hidden = true;
  await goReady(before || state.sessions.at(-1));
}
/// Makes what was prepared ready.
async function readySession(anchor, session) { if (!busy && await consent(anchor, session)) await goReady(session); }
/// Whether what is on the root may be lost for `session`, or else for another: nothing is made, chosen or sent before that is agreed to.
async function consent(anchor, session) {
  agreed = '';
  if (going() || !hasRun()) return true;
  const again = !!session && isLoaded(session);
  if (!await ask(anchor, t(again ? 'newRunQ' : 'replaceQ', { name: runName() }), t(again ? 'newRun' : 'replace'), t(again ? 'progressLost' : 'itsProgressLost'))) return false;
  agreed = gameKey();
  return true;
}
/// Puts it on the root, unless a game is running: that one is left alone, and so is what the page shows of it.
async function goReady(session) {
  if (going()) { notice(t('preparedGoesOn', { name: runName() })); return; }
  picked = true; $('root-draft').value = session.id; chooseSession();
  if (observedRoot) return runSteps();
  notice(t('preparedConnect'));
}
$('close-setup').onclick = () => {
  if (dirty && !confirm(t('discardQ'))) return;
  changed(false); $('setup-form').hidden = true;
};
function rowCounts() {
  for (const [field, at] of [['cards', 'card-row'], ['assignments', 'device-row']]) {
    const rows = setupForm.elements[field].value.split('\n').filter(line => line.trim()).length;
    $(at + '-count').textContent = rows ? '(' + rows + ')' : '';
  }
}

function make(tag, text, props = {}) { return Object.assign(document.createElement(tag), { textContent: text, ...props }); }
/// `pick` is what pressing its name does, if anything.
function row(name, detail, pick = null) {
  const item = make('div', '', { className: 'row' }), text = pick ? make('button', '', { type: 'button', className: 'plain', title: t('makeReady'), onclick: pick }) : make('div', '');
  text.append(make('strong', name), make('small', detail)); item.append(text); return item;
}
/// A button that shows an icon, and its name when pointed at.
function iconButton(icon, title, onclick) {
  const item = make('button', '', { type: 'button', className: 'icon', innerHTML: icons[icon], title, onclick });
  item.setAttribute('aria-label', title); return item;
}
function button(text, onclick, className = 'secondary') { return make('button', text, { type: 'button', onclick, className }); }
function render() {
  $('revision').textContent = t('dataRevision', { n: state.revision });
  const draft = $('root-draft').value, setup = setupForm.elements.id.value || $('session-setup').value;
  $('setup-list').replaceChildren(...state.setups.map(setup => {
    const item = row(setup.name, (game => game ? t('nameRevision', { name: game.name, n: game.revision }) : setup.game)(rootGames?.games.find(game => game.selected && game.name === setup.game)), e => makeReady(e.currentTarget, setup.id));
    item.append(iconButton('ready', t('makeReady'), e => makeReady(e.currentTarget, setup.id)), iconButton('pen', t('editSetup'), () => edit(setup)), iconButton('copy', t('copy'), () => edit(setup, true)), iconButton('save', t('export'), () => exportSetup('export-setup', setup.id)));
    return item;
  }));
  $('session-setup').replaceChildren(...state.setups.map(s => make('option', s.name, { value: s.id })));
  $('session-list').replaceChildren(...state.sessions.map(sessionRow).reverse());
  $('root-draft').replaceChildren(...state.sessions.map(s => make('option', s.name, { value: s.id })));
  if (state.setups.some(s => s.id === setup)) $('session-setup').value = setup;
  // The session chosen before, else the newest.
  if (state.sessions.length) $('root-draft').value = state.sessions.some(s => s.id === draft) ? draft : state.sessions.at(-1).id;
  showCatalog();
  if (!state.sessions.length) $('session-list').append(make('p', t('noneYet'), { className: 'empty' }));
  nameSession(); rootButtons(); renderMap();
}
/// Whether the setup a session was made from has been changed since.
function lacksChange(session) { const now = state.setups.find(s => s.id === session.setup.id); return !!now && now.revision !== session.setup.revision; }
function sessionRow(session) {
  const runs = session.associations || [], made = session.setup;
  const item = row(session.name, `${made.name} · ${made.game}` + (runs.length ? ' · ' + t('runs', { n: runs.length }) : ''));
  if (lacksChange(session)) item.firstElementChild.append(make('small', t('lacksChange'), { title: t('lacksChangeTitle') }));
  const details = make('details');
  details.append(make('summary', t('details')), make('pre', `${t('planning')} ${session.seed}\n${made.game}${made.info ? ' ' + made.info : ''}\n${made.assignments}${made.cards ? `\n${t('cards')}\n${made.cards}` : ''}`));
  for (const a of runs) details.append(make('pre', t('runIs', a)));
  item.firstElementChild.append(details);
  item.append(iconButton('ready', t('makeReady'), e => readySession(e.currentTarget, session)), iconButton('save', t('export'), () => exportSetup('export-session-setup', session.id)));
  if (!runs.length) item.append(iconButton('bin', t('deletePrepared'), async e => { if (await ask(e.currentTarget, t('deletePreparedQ', { name: session.name }), t('delete'))) await execute({ op: 'delete-session', revision: state.revision, id: session.id }); }));
  return item;
}
/// Reads from the workspace without a word, and without keeping anything else from happening meanwhile.
async function read(fields) {
  try { const result = await store.execute(new URLSearchParams(fields).toString()); return result.status === 200 ? result : null; } catch { return null; }
}
/// One workspace command. `fields` may be a function that makes them from the state as it is. `aside` leaves the controls free while it runs, above all Pause: for the map's picture and pins.
let saving = null;
async function execute(fields, quiet = false, aside = false) {
  if (busy) return null;
  // The service may be slow to save while it reads the root.
  while (saving) await saving;
  if (busy) return null;
  const work = send(typeof fields === 'function' ? fields : () => ('revision' in fields ? { ...fields, revision: state.revision } : fields), quiet, aside);
  if (aside) saving = work.finally(() => { saving = null; });
  return work;
}
async function send(make, quiet, aside) {
  let fields = {};
  if (!aside) lock(true);
  try {
    const once = () => store.execute(new URLSearchParams(fields = make()).toString());
    let result = await once();
    if (result.status === 409) {
      // Another page saved something meanwhile: what this one does goes on top of that.
      const now = await read({ op: 'list' });
      if (now) { state = now.state; render(); }
      if (fields.op === 'save-setup') {
        lock(false); // A locked form has no values to keep.
        if (outdated()) { notice(t('outdated'), true); return null; }
        lock(true);
      }
      result = await once();
    }
    if (result.status !== 200) throw new Error((fields.op === 'save-setup' && rowProblem(fields)) || (result.status === 409 && t('otherPage')) || heardText(result.error) || t('failed'), { cause: result });
    state = result.state; render(); if (!quiet) notice(fields.op === 'list' ? '' : fields.op.startsWith('export-') ? t('exported') : t('saved')); return result;
  } catch (error) { notice(error.name === 'TypeError' ? t('serviceSilent') : heardText(error.message).replace(/([^.!?])$/, '$1.') + (!['save-setup','create-session'].includes(fields.op) ? '' : ' ' + t('stillHere')), true, error.cause?.error); return null; }
  finally { if (!aside) lock(false); }
}
async function exportSetup(op, id) {
  if (dirty && !confirm(t('exportUnsavedQ'))) return;
  const result = await execute({ op, id, revision: state.revision });
  if (!result) return;
  const bytes = Uint8Array.from(result.artifact.match(/../g), hex => parseInt(hex, 16));
  if (window.BricksDownloads) {
    window.BricksDownloads.save(id + '.tet-setup', btoa(Array.from(bytes, b => String.fromCharCode(b)).join('')));
    notice(t('chooseWhere')); return;
  }
  const url = URL.createObjectURL(new Blob([bytes], {type:'application/octet-stream'}));
  const link = document.createElement('a'); link.href = url; link.download = id + '.tet-setup';
  document.body.append(link); link.click(); link.remove(); setTimeout(() => URL.revokeObjectURL(url), 1000);
}
/// Where a setup the core refused is wrong, for its owner to find the line; '' leaves it to the core's own words.
function rowProblem(fields) {
  const seen = new Map();
  for (const [field, title, valid] of [['assignments', 'lineDevices', /^([0-9a-f]{12}|name=[\w-]{1,12})$/i], ['cards', 'lineCards', /^(uid=[0-9a-f]{12}|colour=\d+|marking=\d+)$/i]]) {
    for (const [i, line] of (fields[field] || '').split('\n').entries()) {
      const [first, ...rest] = line.trim().split(/\s+/), where = t(title, { n: i + 1 }), key = first.toLowerCase();
      if (!first) continue;
      // Where the class stands, if there is one: a card always needs it, after what it is told by.
      const card = field === 'cards', words = [first, ...rest], at = card ? words.findIndex((word, n) => n && !/^(colour|marking)=/i.test(word)) : 1;
      const bad = words.find((word, n) => n && (word.includes('=') ? !/^[^=]+=\d+$/.test(word) : n !== at));
      const say = !valid.test(first) ? t(card ? 'notCard' : 'notDevice', { word: first })
        : card && (at < 0 || words[at].includes('=')) ? t('needsClass', { word: first })
        : bad ? t('notValue', { word: bad })
        : !/^(colour|marking)/.test(key) && seen.has(key) ? t('already', { word: first, n: seen.get(key) }) : '';
      if (say) {
        const box = setupForm.elements[field], start = fields[field].split('\n').slice(0, i).join('\n').length + (i ? 1 : 0);
        box.closest('details')?.setAttribute('open', '');
        setTimeout(() => { box.focus(); box.setSelectionRange(start, start + line.length); }, 0);
        return where + say;
      }
      seen.set(key, i + 1);
    }
  }
  return '';
}
/// Marks the form as holding unsaved edits or not. Unsaved ones are kept in the browser, as a phone may drop the page.
const unsavedKey = 'bricks-unsaved-setup-' + mode;
function changed(value) {
  const was = dirty;
  dirty = value;
  if (dirty) $('ready-saved').hidden = true;
  // Another tab's unsaved edits are not this one's to drop.
  try { if (dirty) localStorage.setItem(unsavedKey, JSON.stringify({ ...Object.fromEntries(new FormData(setupForm)), base })); else if (was) localStorage.removeItem(unsavedKey); } catch { /* not kept */ }
}
/// Whether the setup being edited was changed or removed elsewhere meanwhile: saving would undo that, so the edits become a copy.
function outdated() {
  const id = setupForm.elements.id.value;
  if (!id || state.setups.find(s => s.id === id)?.revision === base) return false;
  setupForm.elements.id.value = ''; setupForm.elements.name.value = t('copyOf', { name: setupForm.elements.name.value }); base = 0; changed(true);
  return true;
}
function restoreUnsaved() {
  let kept;
  try { kept = JSON.parse(localStorage.getItem(unsavedKey)); } catch { /* none */ }
  if (!kept) return false;
  for (const [key, value] of Object.entries(kept)) if (setupForm.elements[key]) setupForm.elements[key].value = value;
  base = kept.base ?? 0; dirty = true; setupForm.hidden = false; rowCounts();
  notice(t(outdated() ? 'unsavedBackCopy' : 'unsavedBack'));
  return true;
}
setupForm.addEventListener('input', () => { changed(true); rowCounts(); });
window.addEventListener('beforeunload', e => { if (dirty) { e.preventDefault(); e.returnValue = ''; } });
setupForm.onsubmit = async e => {
  e.preventDefault();
  if (outdated()) { notice(t('outdated'), true); return; }
  const data = Object.fromEntries(new FormData(setupForm));
  if (!await execute({ op: 'save-setup', revision: state.revision, ...data })) return;
  changed(false);
  const saved = data.id ? state.setups.find(s => s.id === data.id) : state.setups.at(-1);
  setupForm.elements.id.value = saved.id; base = saved.revision;
  render();
  $('ready-saved').hidden = false;
  notice(t('saved'));
};
$('ready-saved').onclick = e => makeReady(e.currentTarget, setupForm.elements.id.value);
$('session-form').onsubmit = e => { e.preventDefault(); const { setup, name, seed } = e.target.elements; makeReady(e.submitter, setup.value, name.value, seed.value); };
/// A session name not saved yet survives a reload.
const sessionName = $('session-form').elements.name;
function keepName() { try { sessionStorage.setItem('bricks-session-name', sessionName.value); } catch { /* not kept */ } }
sessionName.addEventListener('input', keepName);
/// A name for what is made ready: the setup's, and the day.
function suggestName(id) {
  const name = `${state.setups.find(s => s.id === id).name.slice(0, 70)}, ${new Date().toLocaleDateString(locale(), { weekday: 'short', day: 'numeric', month: 'short' })}`;
  let free = name;
  for (let n = 2; state.sessions.some(s => s.name === free); ++n) free = `${name} (${n})`;
  return free;
}
/// Suggests it in the form, until another is typed.
let suggested = '';
function nameSession() {
  const id = $('session-setup').value;
  if (id && (!sessionName.value || sessionName.value === suggested)) sessionName.value = suggested = suggestName(id);
}
$('session-setup').onchange = nameSession;
try { sessionName.value = sessionStorage.getItem('bricks-session-name') ?? ''; } catch { /* none */ }
$('new-setup').onclick = () => edit(null);
/// Live view answers are status too: the bar shows them, unless a command was sent since `mark`.
const pollLive = initLive({
  execute, read, state: () => state, busy: () => busy, notice, said: () => said, mark: () => rootMark,
  // `devices` is what is wrong with the run's devices, if anything.
  observe(observed, mark, game, devices = '') { if (mark === rootMark) { if (!observed) missing ||= 'read'; if (game) playing = { session: observed.session, game }; observe(observed); trouble = devices; showBar(); } },
  observed: () => observedRoot, command: rootCommand, link: linkDevices, free, cards, saveCards, planned, preparing, showMap: () => { if (!preparing()) location.hash = 'map'; if (narrow.matches) for (const name of ['devices', 'panel']) sideShown(name, false); },
});
/// The devices of the loaded session's setup, or before a run of the chosen one's: those of its rows that give an address, which the map
/// can place in advance. While placing, those of the setup that is being edited, else of the chosen session's as it is now.
function planned() {
  if (preparing()) {
    const id = setupForm.elements.id.value || chosenSession()?.setup.id || $('session-setup').value;
    return rowsOf(state.setups.find(s => s.id === id) ?? chosenSession()?.setup);
  }
  return rowsOf((hasRun() ? loadedSession() : chosenSession())?.setup); }
function rowsOf(setup) {
  return (setup?.assignments || '').split('\n').map(line => line.trim().split(/\s+/)).filter(words => words[0]).map(words => ({
    id: /^[0-9a-f]{12}$/i.test(words[0]) ? words[0].toLowerCase() : '', name: words[0].startsWith('name=') ? words[0].slice(5) : '',
    class: words[1] && !words[1].includes('=') ? words[1] : '', values: words.slice(1).filter(word => word.includes('=')).join('  '),
  }));
}
const inBrowser = mode === 'browser';
for (const [id, key] of [['mode-label', inBrowser ? 'browserData' : 'serviceData'], ['storage-detail', inBrowser ? 'inBrowser' : 'inService'], ['switch-mode', inBrowser ? 'toService' : 'toBrowser']]) $(id).dataset.t = key;
$('switch-mode').href = '?mode=' + (mode === 'browser' ? 'service' : 'browser');

/// The session of this workspace whose recorded run is the one on the root, if any.
function loadedSession() {
  return observedRoot && state.sessions.find(s => (s.associations || []).some(a => a.session === observedRoot.session && a.root === observedRoot.mac));
}
function chosenSession() { return state.sessions.find(s => s.id === $('root-draft').value); }
/// Whether the chosen session is the one on the root.
function loadedHere() { return isLoaded(chosenSession()); }
function isLoaded(session) { return !!observedRoot && (session?.associations || []).some(a => a.session === observedRoot.session && a.root === observedRoot.mac); }
/// Whether a hard error stopped the run. The root goes on calling it running, and only a new run ends it.
const stopped = () => !!observedRoot && !!observedRoot.error && observedRoot.error !== 'none';
const going = () => observedRoot?.running === '1' && !stopped();
const loadedWell = () => loadedHere() && !stopped();
const hasRun = () => !!observedRoot && observedRoot.session !== '0000000000000000';
const installed = () => rootGames?.games.find(game => game.selected && game.name === chosenSession()?.setup.game);
const sent = () => !!observedRoot && uploadedSetup?.mac === observedRoot.mac && uploadedSetup.draft === chosenSession()?.id;

/// The steps that get a game ready (docs/organizer-menu.md#getting-ready), in order. `act` returns whether it worked, having said so in the notice.
const steps = [
  { id: 'connect', title: 'stepConnect', act: async () => !!await rootCommand('status'), done: () => !!observedRoot },
  { id: 'game', title: 'stepGame', act: checkGame, done: () => loadedHere() || (!!observedRoot && rootGames?.mac === observedRoot.mac && !!installed()) },
  { id: 'upload', title: 'stepUpload', act: sendSetup, done: () => loadedWell() || sent() },
  { id: 'create', title: 'stepCreate', act: createRun, done: loadedWell },
];
/// Marks the step the organizer cannot get past, with what was said of it; not one they cancelled themselves.
function stop(step) { failed = $('notice').classList.contains('error') ? { step, why: said } : null; }
async function doStep(step) {
  failed = null; working = step; rootButtons();
  const worked = await step.act();
  working = null;
  if (!worked) stop(step);
  rootButtons();
  return worked;
}
/// Everything up to the paused run, stopping at the first step that fails.
async function runSteps() {
  const again = loadedHere();
  if (busy || (again && !canReplaceRun())) return;
  for (const step of steps) {
    if (step.done() && !(again && ['upload', 'create'].includes(step.id))) continue;
    if (step.id === 'upload' && !canReplaceRun()) { stop(step); agreed = ''; rootButtons(); return; }
    // Asked already where it was chosen, unless the game has changed since.
    if (step.id === 'upload' && (!agreed || agreed !== gameKey()) && !await consent($(again ? 'tool-new' : 'tool-ready'), chosenSession())) return;
    if (!await doStep(step)) { agreed = ''; return; }
  }
  if (!going() && !played()) notice(installed() ? t('readyGame', { name: installed().name, n: installed().revision }) : t('ready'));
}
function canReplaceRun() {
  if (going()) { notice(t('pauseFirst'), true); return false; }
  if ((chosenSession().associations || []).length >= 16) { notice(t('tooManyRuns'), true); return false; }
  return true;
}

function rootButtons() {
  const chosen = chosenSession(), o = observedRoot;
  $('save-association').disabled = busy || !pendingAssociation || !chosen;
  $('install-package').disabled = busy || !selectedPackage || o?.running !== '0';
  const missing = failed?.step.id === 'game' && !failed.step.done() && !!o;
  $('install-here').hidden = !missing; $('install-here').disabled = busy || o?.running !== '0';
  showBar();
}
/// Sets a text only when it differs: a live region would read an unchanged one aloud again.
function say(id, text) { if ($(id).textContent !== text) $(id).textContent = text; }
/// Shows one tool of the bar: its icon, what it does, and if it cannot now, `why`.
function tool(id, icon, label, why = '', look = '') {
  const item = $(id), key = keys[id];
  if (item.dataset.icon !== icon) { item.dataset.icon = icon; item.innerHTML = icons[icon]; }
  item.title = label + (key ? ` (${key.toUpperCase()})` : '') + (why ? `: ${why}` : '');
  item.setAttribute('aria-label', label + (why ? `: ${why}` : '')); item.setAttribute('aria-disabled', !!why);
  item.className = 'icon ' + look;
}
const keys = { 'tool-connect': 'c', 'tool-ready': 'u', 'tool-play': 'p', 'tool-new': 'n', switch: 's' };
function showBar() {
  const o = observedRoot, session = loadedSession(), chosen = chosenSession(), error = stopped(), age = Math.round((Date.now() - readAt) / 1000), bad = failed && !failed.step.done();
  const back = preparing() ? t('whyBack') : '', next = !o ? 'connect' : !chosen ? 'switch' : error ? 'new' : !hasRun() || !loadedHere() ? 'ready' : going() ? '' : 'play';
  const hint = name => (!preparing() || name === 'connect') && name === next ? ' next' : '';
  $('bar').className = preparing() ? 'setting' : error ? 'error' : !o ? '' : !hasRun() ? 'idle' : going() ? 'running' : 'paused';
  say('bar-run', t(preparing() ? 'settingUp' : !o ? (asking ? 'connectingNow' : 'notConnected') : !hasRun() ? 'noGameYet' : error ? 'stopped' : going() ? 'running' : played() ? 'paused' : 'isReady'));
  // What is on the root, where that is not the game shown as chosen.
  const lost = preparing() && !o ? t(asking ? 'connectingNow' : 'notConnected') : '';
  const others = hasRun() && (preparing() || session?.id !== chosen?.id) ? preparing() ? t(error ? 'oneStopped' : going() ? 'oneRunning' : played() ? 'onePaused' : 'oneReady', { name: runName() }) : going() ? runName() : t('oneThere', { name: runName() }) : '';
  say('bar-game', [lost, others, o && age > 10 ? t('old', { n: age }) : ''].filter(Boolean).join(' · '));
  $('root-draft').hidden = preparing() || !chosen || (going() && session?.id !== chosen.id);
  $('root-draft').disabled = busy || going();
  $('root-draft').title = t(going() ? 'pauseToChoose' : chosen && lacksChange(chosen) ? 'playsWithout' : 'gameToPlay');
  tool('tool-connect', 'plug', t(o ? 'connected' : asking ? 'connecting' : 'connect'), '', (o ? 'on' : asking ? 'wait' : 'off') + hint('connect'));
  tool('tool-ready', 'ready', t(working ? working.title : 'makeReady'), working ? '' : back || (!chosen ? t('whySetUp') : going() ? t('whyRunning') : loadedHere() ? t('whyReady') : bad ? failed.why : ''), (working ? 'wait' : bad ? 'bad' : '') + hint('ready'));
  if (bad && !working && !back) $('tool-ready').setAttribute('aria-disabled', false);
  $('tool-ready').dataset.step = working ? `${steps.indexOf(working) + 1}/${steps.length}` : '';
  tool('tool-play', going() ? 'pause' : 'play', t(going() ? 'pause' : played() && !error ? 'resume' : 'start'), back || (!o ? t('whyNotConnected') : !hasRun() ? t('whyNoGame') : error ? t('whyStopped') : ''), hint('play'));
  tool('tool-new', 'restart', t('newRun'), back || (!o ? t('whyNotConnected') : !hasRun() || !loadedHere() ? t('whyNothing') : going() ? t('whyPause') : !error && !played() ? t('whyNotStarted') : ''), hint('new'));
  tool('switch', preparing() ? 'eye' : 'wrench', t(preparing() ? hasRun() ? 'backToGame' : 'doneSettingUp' : hasRun() ? 'setUpNext' : 'setUpGame'), '', hint('switch') || (preparing() && loadedWell() && !played() ? ' next' : ''));
  $('switch').href = preparing() ? '#map' : '#prepare';
  $('bar-trouble').hidden = !o || !(trouble || error); say('bar-trouble', error ? errorText(o.error) : trouble);
  $('bar-trouble').title = t(error ? 'stoppedItself' : 'needsLook');
  say('root-status', o ? t('rootIs', { ...o, error: errorText(o.error), state: t(o.running === '1' ? 'running' : 'idle'), time: checkedAt }) : t('rootUnknown'));
}
/// The name of what is on the root.
const runName = () => loadedSession()?.name ?? t('notPreparedHere');
const runKey = () => observedRoot && [observedRoot.mac, observedRoot.session, observedRoot.run].join();
/// Whether the run on the root was ever started, as far as can be told: not if nothing was sent to it since it was created, nor if it
/// was created here and not seen running since.
const played = () => hasRun() && observedRoot.seq !== String(BigInt('0x' + observedRoot.run)) && kept.get('bricks-unplayed') !== runKey();
function observe(observed) {
  const was = observedRoot, changedRun = !observed || observed.session !== was?.session || observed.run !== was?.run;
  observedRoot = observed;
  if (changedRun) trouble = '';
  if (observed) {
    readAt = Date.now();
    checkedAt = new Date().toLocaleTimeString(locale(), { hour: '2-digit', minute: '2-digit', second: '2-digit' });
    if (going() && kept.get('bricks-unplayed') === runKey()) kept.set('bricks-unplayed', '');
    // What the last message said of the game no longer holds.
    const now = [runKey(), observed.running, observed.error].join();
    if (seenAs && now !== seenAs && !$('notice').classList.contains('error')) notice('');
    // Nor what stopped the steps, perhaps.
    if (!working && (!was || now !== seenAs)) failed = null;
    seenAs = now;
    if (asked && asked.key !== gameKey()) { asked.end(false); notice(t('changedMeanwhile'), true); }
    // The game on the root, unless another was picked: else getting the newest ready would replace a game at lunch.
    if ((!picked || going()) && loadedSession()) $('root-draft').value = loadedSession().id;
  }
  if (!observed) asked?.end(false);
  rootButtons();
  if (changedRun) renderMap();
  if (!was !== !observed || was?.running !== observed?.running) showCatalog();
}

const worked = { session: 'runRead' };
/// Sends one root request. A command carries what the page last saw of the root, which the service compares with a fresh
/// read before sending anything; afterwards the page knows only what the answer says.
/// One about devices shows what the page knew meanwhile. Devices that join change the root's status: if it refuses for that and the game is the same on a
/// fresh look, nothing was sent yet and it is sent once more.
const aboutDevices = ['link', 'unlink', 'blink', 'place', 'nickname'];
/// What is done about one device while another's is on its way waits for that.
async function free() { while (busy) await new Promise(done => setTimeout(done, 100)); }
async function rootCommand(op, extra = {}, again = false) {
  if (aboutDevices.includes(op)) await free();
  if (busy) return;
  const inspection = op === 'inspect-package';
  const expected = observedRoot ? Object.fromEntries(['mac','session','run','seq','running'].map(key => [key, observedRoot[key]])) : {};
  const devices = aboutDevices.includes(op), game = gameKey();
  asking = !inspection && !devices;
  let refused = false, changed = false;
  lock(true, devices);
  if (!inspection) { ++rootMark; if (!devices) observe(null); }
  try {
    const result = await askRoot({op,...(['status','catalog','session'].includes(op) || inspection ? {} : expected),...extra});
    if (!inspection) observe(result.observed);
    notice(worked[op] ? t(worked[op]) : '');
    return result;
  } catch (error) { if (error.uncertain && devices) observe(null); if (error.uncertain && !inspection) missing = ['status', 'catalog', 'session'].includes(op) ? missing || 'read' : 'command'; notice(error.message, true, error.detail); changed = /changed since/.test(error.detail); refused = !error.uncertain && !inspection && op !== 'status'; }
  finally { asking = false; lock(false); if (refused) await look(); }
  if (devices && changed && !again && game && game === gameKey()) return rootCommand(op, extra, true);
}
/// Links classes or unlinks them. A run that the root made anew for that takes the place of the one before, which was not played.
async function linkDevices(op, extra) {
  const draft = loadedSession()?.id, before = observedRoot?.session;
  if (draft) kept.set(lostKey, JSON.stringify({ draft, instead: before, root: observedRoot.mac, before }));
  const result = await rootCommand(op, extra);
  if (result || observedRoot) kept.set(lostKey, '');
  if (!result?.runtime) return result;
  kept.set('bricks-unplayed', runKey());
  pendingAssociation = result.runtime; showAssociation();
  if (draft) await saveAssociation(draft, before);
  return result;
}
/// The card rows of the setup being prepared: of the game on the root, else of the one chosen.
function cardSetup() { const id = (hasRun() ? loadedSession() : chosenSession())?.setup.id; return state.setups.find(s => s.id === id); }
function cards() { return cardSetup()?.cards.split('\n').filter(line => line.trim()); }
/// Saves other card rows in that setup and, where it is the game on the root, loads it anew on everyone, as rows are read when a session
/// begins. The page has just seen that it was never started (`started`), and the root refuses if anything has happened since.
async function saveCards(lines, started) {
  const setup = cardSetup(), session = loadedSession();
  if (busy || !setup || going() || (hasRun() && started !== false)) return false;
  if (!await execute({ op: 'save-setup', revision: state.revision, ...Object.fromEntries(['id', 'name', 'game', 'info', 'assignments'].map(key => [key, setup[key]])), cards: lines.join('\n') })) return false;
  if (!session || !observedRoot) return true;
  notice(t('reloading'));
  const exported = await execute({ op: 'export-setup', id: setup.id, revision: state.revision }, true);
  const sent = exported && await rootCommand('upload', { artifact: exported.artifact });
  if (!sent) return false;
  const before = observedRoot.session;
  kept.set(lostKey, JSON.stringify({ draft: session.id, root: observedRoot.mac, before, instead: before, update: true }));
  const made = await rootCommand('create', { setup: sent.object });
  if (!made) { if (observedRoot) kept.set(lostKey, ''); return false; }
  kept.set('bricks-unplayed', runKey());
  pendingAssociation = made.runtime; showAssociation();
  if (!await execute({ op: 'update-session', revision: state.revision, id: session.id }, true) || !await saveAssociation(session.id, before)) return false;
  notice(t('reloaded'));
  return true;
}
/// Reads the root's status without a word: as the page opens, after the root refused something, and now and then while it is not connected.
let retryAt = 0, retryIn = 0, missing = '';
async function look(quietly = false) {
  const mark = rootMark;
  if (!quietly) { asking = true; showBar(); }
  let result;
  try { result = await askRoot({ op: 'status' }); } catch { /* the bar says it is not connected */ }
  if (mark !== rootMark) return;
  asking = false; rootButtons();
  // A workspace command may be running, such as reading the map's picture; only a root command, which changes the mark, makes this old.
  if (result) { observe(result.observed); await back(); refresh(); }
}
/// The root answers again: what it has is said plainly, whatever the last command came to; that is not repeated.
async function back() {
  retryIn = 0;
  if (busy) return;
  if (hasRun() && !loadedSession()) { listedFor = observedRoot.session; await execute({ op: 'list' }, true); }
  await takeUp();
  if (!missing || !observedRoot) return;
  const lost = missing === 'command';
  missing = '';
  const now = !hasRun() ? t('noGameYet') + '.' : t(stopped() ? 'oneStopped' : going() ? 'oneRunning' : played() ? 'onePaused' : 'oneReady', { name: runName() }) + '.';
  notice(t('again') + ' ' + now + (lost ? ' ' + t('notRepeated') : ''));
}
/// The bar's tools, by a click or a letter. One that cannot be used now says why.
const acts = {
  'tool-connect': async () => { if (await rootCommand('status')) { await back(); refresh(); } }, 'tool-ready': runSteps, 'tool-new': runSteps,
  'tool-play': () => (going() ? pauseRun() : startRun()), switch: () => { location.hash = preparing() ? 'map' : 'prepare'; },
};
for (const [id, act] of Object.entries(acts)) $(id).onclick = e => {
  e.preventDefault();
  if (busy && id !== 'switch') return;
  if ($(id).getAttribute('aria-disabled') === 'true') notice($(id).getAttribute('aria-label') + '.'); else act();
};
document.addEventListener('keydown', e => {
  if (asked || e.repeat || e.ctrlKey || e.metaKey || e.altKey || e.target.closest?.('input,textarea,select')) return;
  const id = Object.keys(keys).find(id => keys[id] === e.key.toLowerCase());
  if (id) { e.preventDefault(); $(id).click(); }
});
/// Keeps the bar, and the map while it shows, true to a root once connected. Reads only; a failed read disconnects.
let refreshing = false;
async function refresh() {
  if (observedRoot && !busy) showBar();
  if (busy || working || refreshing || document.hidden) return;
  if (!observedRoot) {
    if (asking || Date.now() < retryAt) return;
    // Less and less often, down to every 30 s: the service answers nobody else while it waits for a root that is silent.
    refreshing = true;
    try { await look(true); } finally { refreshing = false; }
    if (!observedRoot) { retryIn = Math.min(30000, retryIn * 2 || 5000); retryAt = Date.now() + retryIn - 500; } else refresh();
    return;
  }
  refreshing = true;
  const mark = rootMark;
  try {
    // Perhaps another browser linked the run meanwhile.
    if (hasRun() && !loadedSession() && !working && listedFor !== observedRoot.session) {
      listedFor = observedRoot.session;
      await execute({ op: 'list' }, true);
    }
    if (preparing() && !going() && rootGames?.mac !== observedRoot.mac && Date.now() > gamesAt) { await readGames(); if (!observedRoot || mark !== rootMark) return; }
    if (hasRun() && $('live-auto').checked && await pollLive()) return;
    if (!observedRoot || mark !== rootMark) return;
    const result = await askRoot({ op: 'status' });
    if (mark === rootMark) { trouble = ''; observe(result.observed); }
  } catch (error) {
    if (mark === rootMark) { observe(null); missing ||= 'read'; notice(error.message, true, error.detail); }
  } finally { refreshing = false; }
}
setInterval(refresh, 5000);
document.addEventListener('visibilitychange', refresh);
function chooseSession() { uploadedSetup = null; failed = null; rootButtons(); }
$('root-draft').onchange = () => { picked = true; chooseSession(); renderMap(); };
$('install-here').onclick = () => $('package-file').click();
$('bar-trouble').onclick = () => { if (stopped()) notice($('bar-trouble').title, true, t('errorIs', { error: observedRoot.error })); else { location.hash = 'map'; openTrouble(); } };

async function checkGame() {
  if (!await readCatalog()) return false;
  const game = chosenSession().setup.game;
  if (installed()) return true;
  notice(t('noSuchGame', { name: game }), true);
  return false;
}
async function sendSetup() {
  const draft = chosenSession().id;
  const exported = await execute({op:'export-session-setup', id:draft, revision:state.revision}, true);
  if (!exported) return false;
  uploadedSetup = null;
  const result = await rootCommand('upload', {artifact:exported.artifact});
  if (!result) return false;
  uploadedSetup = {id:result.object, mac:result.observed.mac, draft};
  delete $('root-upload').dataset.t; $('root-upload').textContent = t('storedSetup', { id: result.object }); rootButtons();
  return true;
}
async function createRun() {
  if (!canReplaceRun()) return false;
  const draft = chosenSession().id, yes = agreed && agreed === gameKey();
  agreed = '';
  if (hasRun() && !yes && !await ask($('tool-ready'), t('replaceQ', { name: runName() }), t('replace'), t('itsProgressLost'))) return false;
  kept.set(lostKey, JSON.stringify({ draft, root: observedRoot.mac, before: observedRoot.session }));
  const result = await rootCommand('create', {setup:uploadedSetup.id});
  if (!result) {
    if (observedRoot) kept.set(lostKey, '');  // Refused: it was not created.
    return false;
  }
  kept.set('bricks-unplayed', runKey());
  pendingAssociation = result.runtime; showAssociation();
  return saveAssociation(draft);
}
/// What was being created here as its answer was lost, if the root has something new since.
function lostRun() {
  let lost;
  try { lost = JSON.parse(kept.get(lostKey)); } catch { /* none */ }
  return lost && hasRun() && !loadedSession() && lost.root === observedRoot.mac && lost.before !== observedRoot.session ? lost : null;
}
/// Takes up what the root made here though its answer was lost, rather than call it another's: reads only, and the workspace keeps it only
/// if it was made from that very setup.
let taking = false;
async function takeUp() {
  const lost = lostRun();
  if (observedRoot && !lost) kept.set(lostKey, '');
  if (!lost || taking || busy || working || !state.sessions.some(s => s.id === lost.draft)) return;
  taking = true;
  const read = await rootCommand('session');
  taking = false;
  if (!read) return;
  kept.set(lostKey, '');
  pendingAssociation = read.runtime; showAssociation();
  if (lost.update) await execute({ op: 'update-session', revision: state.revision, id: lost.draft }, true);
  await saveAssociation(lost.draft, lost.instead);
}
const lostKey = 'bricks-lost-create-' + mode;
const gameName = () => loadedSession()?.name ?? t('gameOnRoot');
/// The game is asked about by its name; that it plays without the setup's last change, and how many devices have no class, too: they may get one later.
async function startRun() {
  const again = played(), old = !played() && loadedSession() && lacksChange(loadedSession());
  const without = again ? 0 : withoutClass();
  if (await ask($('tool-play'), t(again ? 'resumeQ' : 'startQ', { name: gameName() }), t(again ? 'resume' : 'start'), [old && t('withoutChange'), without && t('startWithout', { n: without })].filter(Boolean).join(' '))) await rootCommand('start');
}
async function pauseRun() { if (await ask($('tool-play'), t('pauseQ', { name: gameName() }), t('pause'))) await rootCommand('pause'); }

$('package-file').onchange = async () => {
  const file = $('package-file').files[0];
  selectedPackage = null; $('package').hidden = true;
  rootButtons();
  if (!file) return;
  if (!file.size || file.size > 65536) { notice(t('packageSize'), true); return; }
  let artifact;
  lock(true);
  try { artifact = Array.from(new Uint8Array(await file.arrayBuffer()), b => b.toString(16).padStart(2,'0')).join(''); }
  catch (error) { notice(t('packageUnread', { error: error.message }), true); return; }
  finally { lock(false); }
  const result = await rootCommand('inspect-package', {artifact});
  if (!result) return;
  const onStart = !preparing();
  selectedPackage = {artifact, ...result.package};
  showPackage();
  rootButtons();
  if (onStart) await installPackage();
};
function showPackage() {
  const p = selectedPackage;
  $('package').hidden = !p;
  if (!p) return;
  $('package-name').textContent = t('nameRevision', { name: p.name, n: p.revision });
  $('package-detail').textContent = [t('packageIs', { ...p, pausable: t(p.pausable ? 'pausable' : 'notPausable') }), ...p.classes.map(c => `${c.guest ? t('cardClass', c) : c.name}: ${c.adapters.join(', ') || t('noAdapters')}`)].join('\n');
}
$('package-file').onclick = () => { $('package-file').value = ''; };
$('install-package').onclick = installPackage;
async function installPackage() {
  if (!selectedPackage || observedRoot?.running !== '0' || !await ask($('install-package').offsetParent ? $('install-package') : $('tool-ready'), t('installQ', { name: selectedPackage.name, n: selectedPackage.revision }), t('install'), t('installNote'))) return;
  rootGames = null;
  const result = await rootCommand('install-package', {artifact:selectedPackage.artifact});
  if (!result && observedRoot === null) notice(said + ' ' + t('installPerhaps'), true);
  if (result && await readCatalog()) notice(t('gameInstalled'));
  if (failed?.step.id === 'game') failed = null;
  rootButtons();
}
function showAssociation() {
  const r = pendingAssociation;
  $('runtime-session').textContent = r ? t('runIs', { ...r, session: r.id }) : t('noRunRead');
  rootButtons();
}
async function saveAssociation(draft, instead = '') {
  if (!pendingAssociation) return false;
  const r = pendingAssociation;
  const saved = await execute({op:'record-session', revision:state.revision, id:draft, artifact:r.artifact, content:r.content, root:r.root, run:r.run, ...(instead && {instead})});
  if (saved) { kept.set(lostKey, ''); notice(''); }
  else { $('recover').open = true; notice(t('runNotSaved') + ' ' + t('runNotSavedDo'), true); }
  return !!saved;
}
$('save-association').onclick = async () => { if (await saveAssociation($('root-draft').value)) { $('recover').open = false; notice(t('linked')); } };
$('read-session').onclick = async () => {
  pendingAssociation = null; showAssociation();
  const result = await rootCommand('session');
  if (result) { pendingAssociation = result.runtime; showAssociation(); }
};
async function readCatalog() {
  rootGames = null; $('game-catalog').replaceChildren();
  const result = await rootCommand('catalog');
  if (!result) return false;
  rootGames = { mac: result.observed.mac, games: result.games };
  render();
  return true;
}
/// The games on the root that no setup is for; each can be made ready as it is.
function showCatalog() {
  const games = (rootGames?.games ?? []).filter(game => game.selected && !state.setups.some(s => s.game === game.name));
  $('game-catalog').replaceChildren(...games.map(game => {
    const item = row(game.name, t('revision', { n: game.revision }), e => makeReady(e.currentTarget, '', '', 1, game.name));
    item.title = t('object', { id: game.id });
    item.append(iconButton('ready', t('makeReady'), e => makeReady(e.currentTarget, '', '', 1, game.name)), iconButton('pen', t('editSetup'), () => useGame(game.name)));
    return item;
  }));
  if (!games.length && !state.setups.length) $('game-catalog').append(make('p', t(!observedRoot ? 'connectForGames' : rootGames ? 'noGames' : going() ? 'gamesLater' : 'reading'), { className: 'empty' }));
}
/// Reads the games on the root without a word, as setting up begins.
let gamesAt = 0;
async function readGames() {
  const mark = rootMark;
  gamesAt = Date.now() + 30000;
  try {
    const result = await askRoot({ op: 'catalog' });
    if (mark !== rootMark) return;
    rootGames = { mac: result.observed.mac, games: result.games };
    observe(result.observed); render();
  } catch (error) { if (error.uncertain && mark === rootMark) { observe(null); missing ||= 'read'; notice(error.message, true, error.detail); } }
}
$('refresh-catalog').onclick = readCatalog;

/// Shows everything in the language chosen. What was last said, in another, goes.
$('language').onclick = () => {
  asked?.end(false);
  translate(Object.keys(texts).find(other => other !== language));
  notice(''); showTheme(); showAssociation(); if (uploadedSetup) $('root-upload').textContent = t('storedSetup', { id: uploadedSetup.id }); showPackage(); showCatalog(); render(); view();
};
/// The colours: as the device has them, until light or dark is chosen. The page's head sets them before anything shows.
const dark = matchMedia('(prefers-color-scheme:dark)'), themes = { '': ['half', 'themeAuto'], light: ['sun', 'themeLight'], dark: ['moon', 'themeDark'] };
function showTheme() {
  const chosen = kept.get('bricks-theme') ?? '', [icon, title] = themes[chosen];
  document.documentElement.dataset.theme = chosen || (dark.matches ? 'dark' : 'light');
  $('theme').innerHTML = icons[icon]; $('theme').title = t(title); $('theme').setAttribute('aria-label', t(title));
  $('language').textContent = t('otherCode');
}
$('theme').onclick = () => { const all = Object.keys(themes); kept.set('bricks-theme', all[(all.indexOf(kept.get('bricks-theme') ?? '') + 1) % all.length]); showTheme(); };
dark.addEventListener('change', showTheme);
showTheme(); translate(); showAssociation();
// Last: everything above must exist before the page opens its workspace and shows it.
lock(true);
try {
  store = mode === 'browser' ? await (await import('./browser-store.js')).openBrowserStore() : {
    async execute(command) { const response = await fetch('/api/workspace', { method:'POST', headers:{ 'Content-Type':'application/x-www-form-urlencoded', 'X-Bricks-Admin':'1' }, body:command }); return response.json(); },
  };
  lock(false); await execute({ op:'list' }); layout();
  const unsaved = restoreUnsaved();
  if (unsaved) location.hash = 'prepare';
  view();
  if (unsaved) setupForm.scrollIntoView();
  look();
  document.body.dataset.ready = '';
} catch (error) { notice(t('cannotOpen', { error: heardText(error.message) }), true); }
