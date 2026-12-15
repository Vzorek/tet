import { ago, askRoot, countWarnings, cut, errorText, eventName, heardText, icons, initLive, language, locale, noRootText, openTrouble, renderMap, renewing, saveNames, sharedName, shortName, t, texts, translate, warnings, withoutClass } from './live.js';
import { base64, bundleLimit, bytesOf as fromBase64, followAll, fromBuilt, fromBundled, isBundle, namesGame, readBundle, revisionFor, same, toBundled, writeBundle } from './setups.js';
/// In a page built to work without a service, the root is at this computer's USB (docs/admin-internals.md).
const usb = 'offline' in document.documentElement.dataset ? await import('./usb.js') : null;
const mode = usb || new URLSearchParams(location.search).get('mode') === 'browser' ? 'browser' : 'service';
const $ = id => document.getElementById(id);
let observedRoot = null, checkedAt = '', asking = false, rootMark = 0, playing = null, trouble = '';
let readAt = 0, seenAs = '', picked = false, agreed = '', listedFor = '';
let uploadedSetup = null, selectedPackage = null, pendingAssociation = null, rootGames = null, failed = null, working = null;
/// The values the game on the root shares between devices, and the events whose condition did not hold after all, as last read; and which of those
/// are to be kept as they are, by their keys, in a while.
let shared = null, sharedFor = '', sharedAt = 0;
const keeping = new Map();
let state = { revision: 0, setups: [], sessions: [] }, store, busy = false, dirty = false;
const setupForm = $('setup-form');
const kept = { get: key => { try { return localStorage.getItem(key); } catch { return null; } }, set: (key, value) => { try { if (value) localStorage.setItem(key, value); else localStorage.removeItem(key); } catch { /* not kept */ } } };
/// On a site with the flasher, where it is (docs/flasher.md): the bar links to it, and asks first while a root is connected, which leaving lets go of.
/// Inside the app (docs/app.md), which has the switch between its modes: the page's own switch is not shown, and a link leaves the app.
const inApp = new URLSearchParams(location.search).has('app');
if (inApp) document.documentElement.dataset.app = '';
const flasher = document.documentElement.dataset.flasher;
if (flasher) {
  $('language').insertAdjacentHTML('beforebegin', '<a id="flasher" class="icon" data-icon="flasher" data-title="toFlasher"></a>');
  $('flasher').href = flasher;
  if (inApp) $('flasher').target = '_top';
  $('flasher').onclick = async event => {
    if (!observedRoot || event.ctrlKey || event.metaKey || event.shiftKey) return;
    event.preventDefault();
    if (await ask($('flasher'), t('flasherQ'), t('openFlasher'), t('flasherLoses'))) (inApp ? top : window).location.href = $('flasher').href;
  };
}

for (const item of document.querySelectorAll('[data-icon]')) {
  item.insertAdjacentHTML('afterbegin', icons[item.dataset.icon]);
}
translate();

let noticeTimer = 0, said = '', undoing = null;
/// Says something in a word: an error until something else is said, anything else for as long as it takes to read. Of an error the first
/// sentence shows, the rest on request; but at once where it keeps from doing harm.
/// `undo`: a button beside it, of that `name`, which does `act` and then is gone; sooner once it is not `still` so.
function notice(message, error = false, detail = '', undo = null) {
  clearTimeout(noticeTimer);
  said = message; undoing = undo;
  if (message && !error) noticeTimer = setTimeout(() => notice(''), undo ? 30000 : 3000 + 50 * message.length);
  $('notice-undo').hidden = !undo; $('notice-undo').textContent = undo?.name ?? ''; $('notice-undo').onclick = () => { notice(''); undo.act(); };
  const first = error ? /^.*?[.!?](?=\s|$)/s.exec(message)?.[0] ?? message : message, rest = message.slice(first.length).trim();
  if (detail === message) detail = '';
  delete $('notice').dataset.t; $('notice').textContent = first; $('notice').className = error ? 'error' : '';
  $('notice-detail').textContent = [rest, detail].filter(Boolean).join('\n');
  $('notice-details').hidden = !rest && !detail; $('notice-details').open = ['perhaps', 'sessionNotSavedDo', 'installPerhaps'].some(key => rest.includes(t(key)));
  $('notice-close').hidden = !error;
}
function checkUndo() { if (undoing?.still && !undoing.still()) { undoing = null; $('notice-undo').hidden = true; } }
$('notice-close').onclick = () => notice('');

/// Asks by the button it is about, in a word: whether to `act`. What is lost by it, if anything, is said under it. Only one thing is
/// asked at a time, and no more once the game on the root is not what it was when it was asked.
let asked = null;
const gameKey = () => observedRoot && ['mac', 'session', 'running', 'error'].map(key => observedRoot[key]).join();
/// `tick`: the words of a box to tick under it, such as not to be asked again; `ticked` gets whether it was, once agreed.
function ask(anchor, question, act, loss = '', no = t('cancel'), tick = '', ticked = () => {}) {
  asked?.end(false);
  notice('');
  return new Promise(resolve => {
    const box = make('div', '', { className: 'ask' }), yes = button(act, () => { if (tick) ticked(box.querySelector('input').checked); end(true); }, '');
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
    const tickBox = make('label', '', { className: 'inline' });
    tickBox.append(make('input', '', { type: 'checkbox' }), make('span', tick));
    box.append(make('strong', question), ...(loss ? [make('p', loss, { className: 'hint' })] : []), ...(tick ? [tickBox] : []), buttons);
    document.body.append(box);
    standBy(box, anchor);
    addEventListener('pointerdown', outside, true);
    yes.focus();
  });
}
function standBy(box, anchor) {
  box.style.left = box.style.top = 0;
  const at = anchor.getBoundingClientRect(), w = box.offsetWidth, h = box.offsetHeight;
  box.style.left = Math.max(8, Math.min(innerWidth - w - 8, at.left + at.width / 2 - w / 2)) + 'px';
  box.style.top = (at.bottom + h + 16 < innerHeight ? at.bottom + 8 : Math.max(8, at.top - h - 8)) + 'px';
}
/// Opens the rest of what can be done with something, by its button: each of `items` is an icon, its words and what it does, or only words as a
/// heading; `last` goes under them.
let menuOf = null;
function menu(anchor, items, last = null) {
  const open = menuOf?.anchor === anchor;
  menuOf?.close();
  if (open) return;
  const box = make('div', '', { className: 'ask menu' });
  const close = () => { menuOf = null; box.remove(); removeEventListener('pointerdown', outside, true); anchor.setAttribute('aria-expanded', false); };
  const outside = e => { if (!box.contains(e.target) && !anchor.contains(e.target)) close(); };
  menuOf = { anchor, close };
  for (const [icon, label, act] of items) {
    if (!act) { box.append(make('strong', icon)); continue; }
    const item = button('', () => { close(); anchor.focus(); act(anchor); }, 'plain');
    item.innerHTML = icons[icon]; item.append(make('span', label)); box.append(item);
  }
  if (last) box.append(last);
  box.setAttribute('role', 'group'); box.setAttribute('aria-label', anchor.getAttribute('aria-label')); anchor.setAttribute('aria-expanded', true);
  box.onkeydown = e => {
    const all = [...box.querySelectorAll('button,summary')], step = { ArrowDown: 1, ArrowUp: -1 }[e.key];
    if (e.key === 'Escape') { e.stopPropagation(); close(); anchor.focus(); }
    if (step) { e.preventDefault(); all.at((all.indexOf(document.activeElement) + step) % all.length).focus(); }
  };
  box.addEventListener('focusout', e => { if (e.relatedTarget && !box.contains(e.relatedTarget)) close(); });
  box.addEventListener('toggle', () => standBy(box, anchor), true);
  document.body.append(box); standBy(box, anchor);
  addEventListener('pointerdown', outside, true);
  box.querySelector('button').focus();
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

/// The page has one layout and two states: running a game, and setting one up (docs/admin-internals.md).
const preparing = () => location.hash === '#prepare';
function view() {
  const was = document.body.classList.contains('setting'), name = t(preparing() ? 'setUp' : 'details');
  document.body.classList.toggle('setting', preparing());
  $('panel').querySelector('h2').textContent = $('toggle-panel').title = name; $('toggle-panel').setAttribute('aria-label', name); $('panel').setAttribute('aria-label', name);
  if (preparing() && !was) {
    sideShown('devices', !narrow.matches); sideShown('panel', true);
    hostAt = 0; listRoots();
  } else if (!preparing() && was) layout();
  scrollTo(0, 0);
  showBar(); renderMap(); refresh();
  if (inApp) parent.postMessage({ type: 'tet-page-mode', mode: preparing() ? 'prepare' : 'play' }, location.origin);
}
window.addEventListener('hashchange', () => { opening = false; view(); });
/// Where the page opens (docs/admin.md#open-it): in Prepare, unless the root's first answer shows a game that has begun, running or paused;
/// then in Play. An address that says where, as after a reload, is kept.
let opening = !['#prepare', '#map'].includes(location.hash);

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
function layout() { sideShown('devices', !narrow.matches && kept.get('bricks-side-devices') !== 'closed'); sideShown('panel', preparing() || !narrow.matches && kept.get('bricks-side-panel') === 'open'); }
narrow.addEventListener('change', layout);
/// A sidebar's edge can be dragged, or moved with the arrow keys; double-clicked, it goes back. Its width is kept on this browser.
for (const [name, way] of [['devices', 1], ['panel', -1]]) {
  const grip = $('grip-' + name), key = 'bricks-width-' + name, property = `--${name}-width`;
  const set = width => { document.documentElement.style.setProperty(property, width + 'px'); };
  const fit = width => Math.round(Math.max(220, Math.min(innerWidth * 0.45, width)));
  const width = () => $(name).getBoundingClientRect().width;
  const keep = () => kept.set(key, Math.round(width()));
  if (Number(kept.get(key)) > 0) set(Number(kept.get(key)));
  let from = null;
  grip.onpointerdown = e => { if (e.button) return; e.preventDefault(); from = { x: e.clientX, width: width() }; grip.setPointerCapture(e.pointerId); };
  grip.onpointermove = e => { if (from) set(fit(from.width + way * (e.clientX - from.x))); };
  grip.onpointerup = grip.onpointercancel = e => { if (from && e.clientX !== from.x) keep(); from = null; };
  grip.ondblclick = () => { document.documentElement.style.removeProperty(property); kept.set(key, ''); };
  grip.onkeydown = e => {
    const step = { ArrowLeft: -20, ArrowRight: 20 }[e.key];
    if (step) { e.preventDefault(); set(fit(width() + way * step)); keep(); }
  };
}

/// The revision of the setup being edited, as it was when its editing began.
let base = 0;
function edit(setup, copy = false) {
  if (dirty && !confirm(t('discardQ'))) return;
  for (const key of ['id','name','number','game','info','assignments','cards']) setupForm.elements[key].value = setup?.[key] ?? '';
  if (copy) { setupForm.elements.id.value = setupForm.elements.number.value = ''; setupForm.elements.name.value = t('copyOf', { name: setupForm.elements.name.value }); }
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
  sessionName.value = ''; keepName(); nameSession(); $('session-form').hidden = true;
  if (!dirty) setupForm.hidden = true;
  await goReady(before || state.sessions.at(-1));
}
/// Makes what was prepared ready.
async function readySession(anchor, session) { if (!busy && await consent(anchor, session)) await goReady(session); }
/// Whether what is on the root may be lost for `session`, or else for another: nothing is made, chosen or sent before that is agreed to.
async function consent(anchor, session) {
  agreed = '';
  if (going() || !hasSession()) return true;
  const again = !!session && isLoaded(session);
  if (!await ask(anchor, t(again ? 'newSessionQ' : 'replaceQ', { name: onRootName() }), t(again ? 'newSession' : 'replace'), t(again ? 'progressLost' : 'itsProgressLost'))) return false;
  agreed = gameKey();
  return true;
}
/// Puts it on the root, unless a game is running: that one is left alone, and so is what the page shows of it.
async function goReady(session) {
  if (going()) { notice(t('preparedGoesOn', { name: onRootName() })); return; }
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
  $('setup-list').replaceChildren(...state.setups.flatMap(setup => setupRow(setup)), ...lostSetups().flatMap(setup => setupRow(setup, true)));
  $('session-setup').replaceChildren(...state.setups.map(s => make('option', s.name, { value: s.id })));
  $('root-draft').replaceChildren(...state.sessions.map(s => make('option', s.name, { value: s.id })));
  if (state.setups.some(s => s.id === setup)) $('session-setup').value = setup;
  // The session chosen before, else the newest.
  if (state.sessions.length) $('root-draft').value = state.sessions.some(s => s.id === draft) ? draft : state.sessions.at(-1).id;
  showCatalog();
  nameSession(); rootButtons(); renderMap();
}
/// Whether the setup a session was made from has been changed since.
function lacksChange(session) { const now = state.setups.find(s => s.id === session.setup.id); return !!now && now.revision !== session.setup.revision; }
/// Setups that are gone, but games made from them are not.
function lostSetups() { return [...new Map(state.sessions.filter(s => !state.setups.some(setup => setup.id === s.setup.id)).map(s => [s.setup.id, s.setup])).values()]; }
/// A setup's row, and the games made ready from it: folded under it, or where there is just one, in it.
const unfolded = new Set();
function setupRow(setup, gone = false) {
  const games = state.sessions.filter(s => s.setup.id === setup.id).reverse(), only = games.length === 1 && !gone ? games[0] : null;
  const at = rootGames?.games.find(game => game.selected && game.name === setup.game), ready = e => makeReady(e.currentTarget, setup.id);
  const item = row(setup.number ? setup.number + ' · ' + setup.name : setup.name, at ? t('nameRevision', { name: at.name, n: at.revision }) : setup.game, gone ? null : ready);
  if (only) item.firstElementChild.append(...sessionNotes(only, only.name));
  const own = ownSetup(setup);
  if (own && !gone && !same(setup, own)) {
    item.firstElementChild.append(make('small', t('changedHere'), { className: 'changed', title: t('changedHereTitle') }));
    item.append(iconButton('again', t('resetSetup'), e => resetSetup(e.currentTarget, setup, own)));
  }
  if (!gone) item.append(iconButton('ready', t('makeReady'), ready), moreButton(setup.name, () => [
    ['pen', t('editSetup'), () => edit(setup)], ['copy', t('copy'), () => edit(setup, true)], ['save', t('export'), () => exportSetup('export-setup', setup.id)], ['bundle', t('exportBundle'), () => exportBundle(setup.game)],
    ['plus', t('underName'), () => { $('session-form').hidden = false; $('session-setup').value = setup.id; nameSession(); sessionName.focus(); }],
    ...(only ? [[only.name], ['ready', t('readyAgain'), anchor => readySession(anchor, only)], ...sessionItems(only)] : []),
  ], only ? () => sessionDetails(only) : undefined));
  if (games.length < 2 && !gone) return [item];
  const fold = make('details', '', { className: 'fold', open: unfolded.has(setup.id) });
  fold.ontoggle = () => { if (fold.open) unfolded.add(setup.id); else unfolded.delete(setup.id); };
  fold.append(make('summary', t('gamesOf', { n: games.length })), ...games.map(sessionRow));
  return [item, fold];
}
/// The game's own setups, as the app that holds the page last gave them (docs/app.md#setups-changed-in-prepare): a setup of the
/// workspace with the number of one is that one with what Prepare changed in it, a patch, until the game's own changes.
const ownKey = 'tet-game-setups-' + mode;
let ownSetups = [];
try { ownSetups = JSON.parse(kept.get(ownKey)) ?? []; } catch { /* none */ }
const ownSetup = setup => ownSetups.find(own => own.number === setup.number && own.game === setup.game);
async function resetSetup(anchor, setup, own) {
  if (await ask(anchor, t('resetSetupQ', { name: own.name }), t('reset'), t('resetLoses'))) await execute({ op: 'save-setup', revision: state.revision, ...own, id: setup.id });
}
/// Takes the game's setups, as `tet build` writes them: each comes into the workspace, or follows the game's change there, which drops
/// the patch. Returns the workspace's setups of them.
async function gameSetups(built) {
  const now = built.map(fromBuilt), { save, gone, reset } = followAll(state, ownSetups, now);
  ownSetups = now; kept.set(ownKey, JSON.stringify(now));
  for (const setup of save) if (!await execute({ op: 'save-setup', revision: state.revision, ...setup }, true)) return null;
  for (const id of gone) if (!await execute({ op: 'delete-setup', revision: state.revision, id }, true)) return null;
  render();
  if (reset.length) notice(t('setupReset', { name: reset.join(', ') }));
  return now.map(own => state.setups.find(s => s.number === own.number));
}
/// Takes a bundle's setups (docs/setups.md#bundles): each comes into the workspace as the game's own, over the setup of its number if
/// there is one, with what Prepare had made of it as a patch on it, and with its map icons. Returns the workspace's setups of them.
async function bundleSetups(setups) {
  const now = setups.map(setup => fromBundled(setup).own);
  ownSetups = [...ownSetups.filter(own => !now.some(one => one.number === own.number)), ...now]; kept.set(ownKey, JSON.stringify(ownSetups));
  for (const setup of setups) {
    const there = state.setups.find(s => s.number === setup.number);
    if (!await execute({ op: 'save-setup', revision: state.revision, ...fromBundled(setup).setup, id: there?.id ?? '' }, true)) return null;
    const saved = state.setups.find(s => s.number === setup.number);
    if (setup.icons && !await execute({ op: 'save-icons', revision: state.revision, id: saved.id, icons: setup.icons }, true)) return null;
  }
  render();
  return now.map(own => state.setups.find(s => s.number === own.number));
}
function moreButton(name, items, last = () => null) {
  const item = iconButton('more', t('more'), e => menu(e.currentTarget, items(), last()));
  item.setAttribute('aria-label', t('more') + ': ' + name); item.setAttribute('aria-expanded', false); return item;
}
function sessionNotes(session, name = '') {
  const runs = session.associations?.length;
  return [...[name, runs ? t('sessionCount', { n: runs }) : ''].filter(Boolean).length ? [make('small', [name, runs ? t('sessionCount', { n: runs }) : ''].filter(Boolean).join(' · '))] : [],
    ...lacksChange(session) ? [make('small', t('lacksChange'), { title: t('lacksChangeTitle') })] : []];
}
function sessionItems(session) {
  return [['save', t('exportReady'), () => exportSetup('export-session-setup', session.id)],
    ...(session.associations?.length ? [] : [['bin', t('deletePrepared'), async anchor => { if (await ask(anchor, t('deletePreparedQ', { name: session.name }), t('delete'))) await execute({ op: 'delete-session', revision: state.revision, id: session.id }); }]])];
}
function sessionDetails(session) {
  const made = session.setup, details = make('details');
  details.append(make('summary', t('details')), make('pre', `${t('planning')} ${session.seed}\n${made.game}${made.info ? ' ' + made.info : ''}\n${made.assignments}${made.cards ? `\n${t('cards')}\n${made.cards}` : ''}`));
  for (const a of session.associations ?? []) details.append(make('pre', t('sessionIs', a)));
  return details;
}
function sessionRow(session) {
  const item = row(session.name, '', e => readySession(e.currentTarget, session));
  item.firstElementChild.lastElementChild.remove(); item.firstElementChild.append(...sessionNotes(session));
  item.append(iconButton('ready', t('makeReady'), e => readySession(e.currentTarget, session)), moreButton(session.name, () => sessionItems(session), () => sessionDetails(session)));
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
  download(bytes, id + '.tet-setup');
}
/// A game with every setup of it as Prepare left it, as a bundle (docs/setups.md#bundles): each the game's own setup with what was changed
/// here as a patch on it, whether a game was made ready of it, its map icons, and where the root's notes of it place devices, with the
/// pictures of those maps; and the game's names, if the workspace has them. The game's package is read back from the root, which plays it.
async function exportBundle(game) {
  if (dirty && !confirm(t('exportUnsavedQ'))) return;
  await free();
  if (!observedRoot) await look(false, true);
  if (!observedRoot) { notice(t('bundleExportConnect'), true); return; }
  if ((!rootGames || rootGames.mac !== observedRoot.mac) && !await readCatalog()) return;
  const played = rootGames.games.find(one => one.selected && one.name === game);
  if (!played) { notice(t('bundleNoGame', { name: game }), true); return; }
  const packaged = await rootCommand('package', { id: played.id });
  if (!packaged) return;
  const setups = [];
  for (const setup of state.setups.filter(s => s.game === game)) {
    const entry = toBundled(setup, ownSetup(setup));
    if (state.sessions.some(s => s.setup.id === setup.id)) entry.ready = true;
    if (setup.icons) entry.icons = setup.icons;
    const noted = await rootCommand('places', { setup: setupHex(setup.number) });
    if (!noted) return;
    if (noted.places.length) {
      entry.maps = [];
      for (const name of new Set(noted.places.map(p => p.map))) {
        const map = await mapOf(name);
        if (!map) return;
        entry.maps.push(map);
      }
      entry.places = noted.places.map(({ id, map, x, y }) => ({ device: id, map, x, y }));
    }
    setups.push(entry);
  }
  const names = (state.names ?? []).includes(played.id) ? (await read({ op: 'names', game: played.id }))?.artifact : '';
  let text;
  try { text = writeBundle({ game: bytesOf(packaged.artifact), setups, names }); } catch (error) { notice(error.code === 'bundleTooLarge' ? t('bundleTooLarge') : t('bundleSetup') + ' ' + error.message, true); return; }
  download(new TextEncoder().encode(text), `${game}.tet-bundle`);
  notice(t('bundleExported', { name: `${game}.tet-bundle` }));
}
/// The workspace's map of the name that the root's notes give, with its picture if it has one; null if the picture cannot be read.
async function mapOf(name) {
  const map = (state.maps ?? []).find(m => cut(m.name) === name);
  if (!map?.image) return { name };
  const result = await read({ op: 'map-image', id: map.id });
  if (!result?.artifact) { notice(t('failed'), true); return null; }
  return { name, type: map.image.type, picture: base64(bytesOf(result.artifact)) };
}
const bytesOf = hex => Uint8Array.from(hex.match(/../g), byte => parseInt(byte, 16));
const hexOf = bytes => Array.from(bytes, b => b.toString(16).padStart(2, '0')).join('');
/// A setup's number as the root's commands take it: four hexadecimal digits.
const setupHex = number => number.toString(16).padStart(4, '0');
function download(bytes, name) {
  if (window.BricksDownloads) {
    window.BricksDownloads.save(name, btoa(Array.from(bytes, b => String.fromCharCode(b)).join('')));
    notice(t('chooseWhere')); return;
  }
  const url = URL.createObjectURL(new Blob([bytes], {type:'application/octet-stream'}));
  const link = document.createElement('a'); link.href = url; link.download = name;
  document.body.append(link); link.click(); link.remove(); setTimeout(() => URL.revokeObjectURL(url), 1000);
}
/// Where a setup the core refused is wrong, for its owner to find the line; '' leaves it to the core's own words.
function rowProblem(fields) {
  const seen = new Map();
  for (const [field, title, valid] of [['assignments', 'lineDevices', /^([0-9a-f]{12}|name=[\w-]{1,12}|colour=\d+|marking=\d+|manual(=\d+-\d*)?)$/i], ['cards', 'lineCards', /^(uid=[0-9a-f]{12}|colour=\d+|marking=\d+)$/i]]) {
    for (const [i, line] of (fields[field] || '').split('\n').entries()) {
      // A manual row, `manual[=MIN-MAX] <class>`, is told apart by its class.
      const [first, ...rest] = line.trim().split(/\s+/), where = t(title, { n: i + 1 }), key = (/^manual\b/i.test(first) ? 'manual ' + (rest[0] ?? '') : first).toLowerCase();
      if (!first) continue;
      // Where the class stands, if there is one: a card, and a device by its colour or marking, always need it, after what they are told by.
      const marked = /^(colour|marking)=/i.test(first), card = field === 'cards' || marked, words = [first, ...rest];
      const at = marked ? words.findIndex((word, n) => n && !/^(colour|marking)=/i.test(word)) : 1;
      const bad = words.find((word, n) => n && (word.includes('=') ? !/^[^=]+=\d+$/.test(word) : n !== at));
      const say = !valid.test(first) ? t(field === 'cards' ? 'notCard' : 'notDevice', { word: first })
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
  setupForm.elements.id.value = setupForm.elements.number.value = ''; setupForm.elements.name.value = t('copyOf', { name: setupForm.elements.name.value }); base = 0; changed(true);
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
  // Without a number, a new setup takes the lowest one free.
  if (!data.number) delete data.number;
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
$('close-session').onclick = () => { $('session-form').hidden = true; };
try { sessionName.value = sessionStorage.getItem('bricks-session-name') ?? ''; } catch { /* none */ }
$('new-setup').onclick = () => edit(null);
/// A setup file that `tet build` wrote (docs/setups.md): it opens in the form, over the setup of its number if there is one, to change and save.
$('setup-file').onchange = async () => {
  const file = $('setup-file').files[0];
  $('setup-file').value = '';
  if (!file) return;
  let made;
  try { made = JSON.parse(await file.text()); } catch { made = null; }
  const text = key => typeof made?.[key] === 'string' ? made[key] : '';
  if (!Number.isInteger(made?.number) || !text('name') || !text('game')) { notice(t('notSetupFile'), true); return; }
  location.hash = 'prepare';
  edit(state.setups.find(s => s.number === made.number) ?? null);
  const fields = { name: text('name'), number: made.number, game: text('game'), info: text('values'), assignments: text('devices'), cards: text('cards') };
  for (const [key, value] of Object.entries(fields)) setupForm.elements[key].value = value;
  $('device-rows').open = !!fields.assignments; $('card-rows').open = !!fields.cards;
  rowCounts(); changed(true);
};
/// Live view answers are status too: the bar shows them, unless a command was sent since `mark`.
const pollLive = initLive({
  usb, execute, read, state: () => state, busy: () => busy, notice, said: () => said, mark: () => rootMark,
  // `devices` is what is wrong with the session's devices, if anything.
  observe(observed, mark, game, devices = '') { if (mark === rootMark) { if (!observed) missing ||= 'read'; if (game) playing = { session: observed.session, game }; observe(observed); trouble = devices; showBar(); } },
  observed: () => observedRoot, command: rootCommand, link: linkDevices, ask, free, cards, saveCards, sentCards, putBackCards, planned, preparing, iconSetup, shownSetup, showMap: () => { if (!preparing()) location.hash = 'map'; if (narrow.matches) for (const name of ['devices', 'panel']) sideShown(name, false); },
});
/// The devices of the loaded session's setup, or before a session of the chosen one's: those of its rows that give an address, which the map
/// can place in advance. While placing, those of the setup that is being edited, else of the chosen session's as it is now.
function planned() { return rowsOf(shownSetup()); }
function shownSetup() {
  if (preparing()) {
    const id = setupForm.elements.id.value || chosenSession()?.setup.id || $('session-setup').value;
    return state.setups.find(s => s.id === id) ?? chosenSession()?.setup;
  }
  return (hasSession() ? ourSession() : chosenSession())?.setup;
}
/// The workspace's setup whose map icons the map shows: that of the devices shown, kept for it and its sessions (docs/admin.md#map-icons).
function iconSetup() { const shown = shownSetup(); return shown && state.setups.find(s => s.id === shown.id) || null; }
function rowsOf(setup) {
  // A manual row names no device, nor does one by colour or marking name one device.
  return (setup?.assignments || '').split('\n').map(line => line.trim().split(/\s+/)).filter(words => words[0] && !/^(manual|colour=|marking=)/.test(words[0])).map(words => ({
    id: /^[0-9a-f]{12}$/i.test(words[0]) ? words[0].toLowerCase() : '', name: words[0].startsWith('name=') ? words[0].slice(5) : '',
    class: words[1] && !words[1].includes('=') ? words[1] : '', values: words.slice(1).filter(word => word.includes('=')).join('  '),
  }));
}
const inBrowser = mode === 'browser';
for (const [id, key] of [['mode-label', inBrowser ? 'browserData' : 'serviceData'], ['storage-detail', inBrowser ? 'inBrowser' : 'inService'], ['switch-mode', inBrowser ? 'toService' : 'toBrowser']]) $(id).dataset.t = key;
$('switch-mode').href = '?mode=' + (mode === 'browser' ? 'service' : 'browser');
$('switch-mode').hidden = !!usb;

/// The session of this workspace whose recorded session is the one on the root, if any.
function loadedSession() {
  return observedRoot && state.sessions.find(s => (s.associations || []).some(a => a.session === observedRoot.session && a.root === observedRoot.mac));
}
/// The same, also while the root is making that game anew with other classes or cards.
let lastLoaded = '';
function ourSession() { return loadedSession() ?? (renewing() ? state.sessions.find(s => s.id === lastLoaded) : undefined); }
function chosenSession() { return state.sessions.find(s => s.id === $('root-draft').value); }
/// Whether the chosen session is the one on the root.
function loadedHere() { return isLoaded(chosenSession()); }
function isLoaded(session) { return !!observedRoot && (session?.associations || []).some(a => a.session === observedRoot.session && a.root === observedRoot.mac); }
/// Whether a hard error stopped the session. The root goes on calling it running, and only a new session ends it.
const stopped = () => !!observedRoot && !!observedRoot.error && observedRoot.error !== 'none';
const going = () => observedRoot?.running === '1' && !stopped();
/// Whether the organizer prepares the game on the root: a kind of pause, in which values are set freely (docs/admin.md).
const provisioning = () => observedRoot?.provisioning === '1' && !going();
const loadedWell = () => loadedHere() && !stopped();
/// What the root says of itself: `loaded` and `started` in its status, not the session's digits.
const hasSession = () => !!observedRoot?.loaded;
const installed = () => rootGames?.games.find(game => game.selected && game.name === chosenSession()?.setup.game);
const sent = () => !!observedRoot && uploadedSetup?.mac === observedRoot.mac && uploadedSetup.draft === chosenSession()?.id;

/// The steps that get a game ready (docs/admin-internals.md), in order. `act` returns whether it worked, having said so in the notice.
const steps = [
  { id: 'connect', title: 'stepConnect', act: async () => !!await rootCommand('status'), done: () => !!observedRoot },
  { id: 'game', title: 'stepGame', act: checkGame, done: () => loadedHere() || (!!observedRoot && rootGames?.mac === observedRoot.mac && !!installed()) },
  { id: 'upload', title: 'stepUpload', act: sendSetup, done: () => loadedWell() || sent() },
  { id: 'create', title: 'stepCreate', act: createSession, done: loadedWell },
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
/// Everything up to the paused session, stopping at the first step that fails.
async function runSteps() {
  const again = loadedHere();
  if (busy || (again && !canReplaceSession())) return;
  for (const step of steps) {
    if (step.done() && !(again && ['upload', 'create'].includes(step.id))) continue;
    if (step.id === 'upload' && !canReplaceSession()) { stop(step); agreed = ''; rootButtons(); return; }
    // Asked already where it was chosen, unless the game has changed since.
    if (step.id === 'upload' && (!agreed || agreed !== gameKey()) && !await consent($(again ? 'tool-new' : 'tool-ready'), chosenSession())) return;
    if (!await doStep(step)) { agreed = ''; return; }
  }
  if (!going() && !played()) notice(installed() ? t('readyGame', { name: installed().name, n: installed().revision }) : t('ready'));
}
function canReplaceSession() {
  if (going()) { notice(t('pauseFirst'), true); return false; }
  if ((chosenSession().associations || []).length >= 16) { notice(t('tooManySessions'), true); return false; }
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
/// Shows one side of the switch: the page is on it, or it says what going there is for.
function sideOf(item, here, label, next) {
  if (here) item.setAttribute('aria-current', 'page'); else item.removeAttribute('aria-current');
  item.title = here ? '' : `${label} (${keys.switch.toUpperCase()})`;
  item.className = next && !here ? 'next' : '';
}
const keys = { 'tool-connect': 'c', 'tool-ready': 'u', 'tool-play': 'p', 'tool-new': 'n', switch: 's' };
function showBar() {
  if (loadedSession()) lastLoaded = loadedSession().id;
  const o = observedRoot, session = ourSession(), chosen = chosenSession(), error = stopped(), age = Math.round((Date.now() - readAt) / 1000), bad = failed && !failed.step.done();
  const back = preparing() ? t('whyBack') : '', next = !o ? 'connect' : !chosen ? 'switch' : error ? 'new' : !hasSession() || !loadedHere() ? 'ready' : going() ? '' : 'play';
  const hint = name => (!preparing() || name === 'connect') && name === next ? ' next' : '';
  $('bar').className = preparing() ? 'setting' : error ? 'error' : !o ? '' : !hasSession() ? 'idle' : going() ? 'running' : provisioning() ? 'provisioning' : 'paused';
  say('bar-run', t(preparing() ? 'settingUp' : !o ? (asking ? 'connectingNow' : 'notConnected') : !hasSession() ? 'noGameYet' : error ? 'stopped' : going() ? 'running' : provisioning() ? 'provisioning' : played() ? 'paused' : 'isReady'));
  // What is on the root, where that is not the game shown as chosen.
  const lost = preparing() && !o && !renewing() ? t(asking ? 'connectingNow' : 'notConnected') : '';
  const others = hasSession() && (preparing() || session?.id !== chosen?.id) ? preparing() ? t(error ? 'oneStopped' : going() ? 'oneRunning' : played() ? 'onePaused' : 'oneReady', { name: onRootName() }) : going() ? onRootName() : t('oneThere', { name: onRootName() }) : '';
  say('bar-game', [lost, others, o && age > 10 ? t('old', { n: age }) : ''].filter(Boolean).join(' · '));
  $('root-draft').hidden = preparing() || !chosen || (going() && session?.id !== chosen.id);
  $('root-draft').disabled = busy || going();
  $('root-draft').title = t(going() ? 'pauseToChoose' : chosen && lacksChange(chosen) ? 'playsWithout' : 'gameToPlay');
  tool('tool-connect', 'plug', t(o ? 'connected' : asking ? 'connecting' : 'connect'), '', (o ? 'on' : asking ? 'wait' : 'off') + hint('connect'));
  tool('tool-ready', 'ready', t(working ? working.title : 'makeReady'), working ? '' : back || (!chosen ? t('whySetUp') : going() ? t('whyRunning') : loadedHere() ? t('whyReady') : bad ? failed.why : ''), (working ? 'wait' : bad ? 'bad' : '') + hint('ready'));
  if (bad && !working && !back) $('tool-ready').setAttribute('aria-disabled', false);
  $('tool-ready').dataset.step = working ? `${steps.indexOf(working) + 1}/${steps.length}` : '';
  tool('tool-play', going() ? 'pause' : 'play', t(going() ? 'pause' : played() && !error ? 'resume' : 'start'), going() ? '' : back || (!o ? t('whyNotConnected') : !hasSession() ? t('whyNoGame') : error ? t('whyStopped') : provisioning() ? t('whyProvisioning') : ''), hint('play'));
  tool('tool-provision', 'provision', t(provisioning() ? 'endProvisioning' : 'provision'), back || (!o ? t('whyNotConnected') : !hasSession() ? t('whyNoGame') : error ? t('whyStopped') : going() ? t('whyPause') : ''), provisioning() ? 'on' : '');
  tool('tool-new', 'restart', t('newSession'), back || (!o ? t('whyNotConnected') : !hasSession() || !loadedHere() ? t('whyNothing') : going() ? t('whyPause') : !error && !played() ? t('whyNotStarted') : ''), hint('new'));
  const [prepare, game] = $('switch').children;
  sideOf(prepare, preparing(), t(hasSession() ? 'setUpNext' : 'setUpGame'), hint('switch'));
  sideOf(game, !preparing(), t(hasSession() ? 'backToGame' : 'doneSettingUp'), preparing() && loadedWell() && !played());
  globalThis.tetSimulator?.bar();
  $('bar-trouble').hidden = !o || !(trouble || error); say('bar-trouble', error ? errorText(o.error) : trouble);
  showBell();
  $('bar-trouble').title = t(error ? 'stoppedItself' : 'needsLook');
  say('root-status', o ? t('rootIs', { ...o, error: errorText(o.error), state: t(o.running === '1' ? 'running' : 'idle'), time: checkedAt }) : t('rootUnknown'));
}
/// The name of what is on the root.
const onRootName = () => ourSession()?.name ?? t('notPreparedHere');
const sessionKey = () => observedRoot && [observedRoot.mac, observedRoot.session].join();
/// Whether the session on the root was ever started, as the root says.
const played = () => hasSession() && observedRoot.started;
function observe(observed) {
  // An ordinary device is no root: used as one, it becomes one once the organizer agrees (`useAs`).
  if (observed?.root === false) observed = null;
  if (opening && observed) { opening = false; if (observed.loaded && observed.started) location.hash = 'map'; }
  const was = observedRoot, changedSession = !observed || observed.session !== was?.session;
  observedRoot = observed;
  if (changedSession) trouble = '';
  if (observed) {
    if (rootMac && rootMac !== observed.mac) otherRoot = true;
    rootMac = observed.mac;
    readAt = Date.now();
    checkedAt = new Date().toLocaleTimeString(locale(), { hour: '2-digit', minute: '2-digit', second: '2-digit' });
    // What the last message said of the game no longer holds.
    const now = [sessionKey(), observed.running, observed.error].join();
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
  if (changedSession) { renderMap(); showParams(); showConflicts(); }
  showSchedule();
  if (!was !== !observed || was?.running !== observed?.running) showCatalog();
}

const worked = { session: 'sessionRead' };
/// Sends one root request. A command carries what the page last saw of the root, which the service compares with a fresh
/// read before sending anything; afterwards the page knows only what the answer says.
/// One about devices shows what the page knew meanwhile. Devices that join change the root's status: if it refuses for that and the game is the same on a
/// fresh look, nothing was sent yet and it is sent once more.
/// So does one that sets a value of the game.
const aboutDevices = ['link', 'unlink', 'blink', 'place', 'nickname', 'param', 'share', 'conflict', 'correct'];
/// Start and Pause are sent until the root's status shows them done, as `running` says: after a refusal because the root changed
/// meanwhile, or an answer lost on the way, the page reads the root again and sends once more while the session is the same.
const retried = { start: '1', pause: '0' }, retries = 10;
/// What only reads the root, and so is not bound to what the page saw of it.
const reads = ['status', 'catalog', 'session', 'package', 'places'];
/// What is done about one device while another's is on its way waits for that.
async function free() { while (busy) await new Promise(done => setTimeout(done, 100)); }
/// Commands about devices are sent one at a time, in the order they were given: a device dragged off the map and back on
/// must reach the root as off, then on. Waiting on `busy` alone let the next one go whichever's timer fired first.
let devicesTurn = Promise.resolve();
async function rootCommand(op, extra = {}, again = 0) {
  if (aboutDevices.includes(op) && !again) {
    const turn = devicesTurn.then(() => sendRootCommand(op, extra, again));
    devicesTurn = turn.catch(() => {});
    return turn;
  }
  return sendRootCommand(op, extra, again);
}
async function sendRootCommand(op, extra, again) {
  if (aboutDevices.includes(op)) await free();
  if (busy) return;
  const inspection = op === 'inspect-package';
  const expected = observedRoot ? Object.fromEntries(['mac','session','running'].map(key => [key, observedRoot[key]])) : {};
  const devices = aboutDevices.includes(op), game = gameKey(), session = sessionKey();
  asking = !inspection && !devices;
  let refused = false, changed = false, lost = false;
  lock(true, devices);
  if (!inspection) { ++rootMark; if (!devices) observe(null); }
  try {
    const result = await askRoot({op,...(reads.includes(op) || inspection ? {} : expected),...extra});
    if (!inspection) observe(result.observed);
    notice(worked[op] ? t(worked[op]) : '');
    return result;
  } catch (error) { if (error.uncertain && devices) observe(null); if (error.uncertain && !inspection) missing = reads.includes(op) ? missing || 'read' : 'command'; notice(error.message, true, error.detail); changed = /changed since/.test(error.detail); lost = !!error.uncertain; refused = !error.uncertain && !inspection && op !== 'status'; }
  finally { asking = false; lock(false); if (refused) await look(); }
  if (devices && changed && !again && game && game === gameKey()) return rootCommand(op, extra, 1);
  if (op in retried && !extra.in && (changed || lost) && session && again < retries) {
    if (lost) await look();
    if (session !== sessionKey()) return;
    if (observedRoot.running === retried[op]) { missing = ''; notice(''); return { observed: observedRoot }; }
    await new Promise(done => setTimeout(done, 500));
    return rootCommand(op, extra, again + 1);
  }
}
/// Links classes or unlinks them. The session goes on: a device whose class changes starts that class over.
async function linkDevices(op, extra) { return rootCommand(op, extra); }
/// The card rows of the setup being prepared: of the game on the root, else of the one chosen.
function cardSetup() { const id = (hasSession() ? ourSession() : chosenSession())?.setup.id; return state.setups.find(s => s.id === id); }
function cards() { return cardSetup()?.cards.split('\n').filter(line => line.trim()); }
/// Those that the game on the root was made with, if there is one.
function sentCards() { return hasSession() ? ourSession()?.setup.cards.split('\n').filter(line => line.trim()) : undefined; }
function saveCardRows(setup, lines) { return execute({ op: 'save-setup', revision: state.revision, ...Object.fromEntries(['id', 'name', 'game', 'info', 'assignments'].map(key => [key, setup[key]])), cards: lines.join('\n') }, true); }
/// Forgets what was tried of them and never reached the root.
async function putBackCards(lines) { const setup = cardSetup(); if (setup) await saveCardRows(setup, lines); }
/// Saves other card rows in that setup and, where it is the game on the root, loads it anew on everyone, as rows are read when a session
/// begins. The page has just seen that it was never started (`started`), and the root refuses if anything has happened since.
async function saveCards(lines, started) {
  const setup = cardSetup(), session = loadedSession();
  if (busy || !setup || going() || (hasSession() && started !== false)) return false;
  if (!await saveCardRows(setup, lines)) return false;
  if (!session || !observedRoot) return true;
  notice(t('reloading'));
  const exported = await execute({ op: 'export-setup', id: setup.id, revision: state.revision }, true);
  const sent = exported && await rootCommand('upload', { artifact: exported.artifact });
  if (!sent) return false;
  const before = observedRoot.session;
  kept.set(lostKey, JSON.stringify({ draft: session.id, root: observedRoot.mac, before, instead: before, update: true }));
  const made = await rootCommand('create', { setup: sent.object.slice(-4) });
  if (!made) { if (observedRoot) kept.set(lostKey, ''); return false; }
  pendingAssociation = made.runtime; showAssociation();
  if (!await execute({ op: 'update-session', revision: state.revision, id: session.id }, true) || !await saveAssociation(session.id, before)) return false;
  notice(t('reloaded'));
  return true;
}
/// The numbers that the game on the root lets be changed as it runs (docs/admin-internals.md), as last read.
let params = [], paramsFor = '', paramsAt = 0;
async function readParams() {
  const mark = rootMark;
  paramsAt = Date.now() + 30000;
  let found = null;
  try { const result = await askRoot({ op: 'params' }); if (mark === rootMark) { found = result.params; observe(result.observed); } }
  catch (error) { if (error.uncertain) throw error; /* a root or a service from before there were any */ }
  if (mark !== rootMark) return;
  if (found || paramsFor !== sessionKey()) params = found ?? [];
  paramsFor = sessionKey(); showParams(); checkUndo();
}
async function readShared() {
  const mark = rootMark;
  sharedAt = Date.now() + 30000;
  let found = null;
  try { const result = await askRoot({ op: 'shared' }); if (mark === rootMark) { found = result.shared; observe(result.observed); } }
  catch (error) { if (error.uncertain) throw error; /* a root or a service from before there were any */ }
  if (mark !== rootMark) return;
  if (found || sharedFor !== sessionKey()) shared = found;
  // The same event twice in a millisecond is one to decide.
  if (found) found.conflicts = [...new Map(found.conflicts.map(c => [conflictKey(c), c])).values()];
  sharedFor = sessionKey(); showParams(); showConflicts(); checkUndo();
}
/// Reads anew what is about to be changed, or says that it cannot.
async function lookFirst(read) {
  try { await read(); return true; } catch (error) { observe(null); missing ||= 'read'; notice(error.message, true, error.detail); }
}
/// Each value keeps its field, so what is being typed stays, also while the game is made anew or the root is gone; Escape drops it.
function showParams() {
  const list = [...params.map(p => ({ ...p, key: p.name })), ...(shared?.values ?? []).map((value, slot) => ({ name: sharedName(slot), key: 'shared ' + slot, slot, value, min: -2147483648, max: 2147483647 }))];
  const box = $('param-list'), rows = new Map([...box.children].map(row => [row.dataset.key, row]));
  $('params').hidden = !list.length || (!!observedRoot && !hasSession());
  list.forEach((p, i) => {
    const row = rows.get(p.key) ?? paramRow(p), { value } = row.elements, [name, of] = 'slot' in p ? [p.name] : p.name.split('.').reverse();
    rows.delete(p.key);
    const set = row.querySelector('button[type=submit]'); set.title = t('setValue'); set.setAttribute('aria-label', set.title);
    row.querySelector('strong').textContent = name; row.querySelector('small').textContent = [of, t(p.slot === undefined ? 'paramRange' : 'sharedValue', p)].filter(Boolean).join(' · ');
    value.min = p.min; value.max = p.max;
    if (value.value === value.dataset.was || value.dataset.was === undefined) value.value = value.dataset.was = p.value;
    if (box.children[i] !== row) box.insertBefore(row, box.children[i] ?? null);
  });
  for (const row of rows.values()) row.remove();
}
function paramRow(p) {
  const form = make('form', '', { className: 'row param' }), label = make('label', ''), input = make('input', '', { id: 'param-' + p.key, name: 'value', type: 'number', step: 1, required: true, disabled: busy });
  label.htmlFor = input.id; label.append(make('strong', ''), make('small', ''));
  const set = iconButton('tick', t('setValue'), null); set.type = 'submit'; set.disabled = busy;
  form.dataset.key = p.key; form.append(label, input, set);
  form.onsubmit = e => { e.preventDefault(); if ('slot' in p) share(p.slot, 'set', Number(input.value)); else setParam(p.name, Number(input.value)); };
  input.onkeydown = e => { if (e.key === 'Escape') input.value = input.dataset.was; };
  return form;
}
/// The root has the number that was typed: the field shows the root's again.
function arrived(key, value) { const input = document.getElementById('param-' + key); if (input && Number(input.value) === value) input.dataset.was = input.value; }
/// Changes one at once, as the old value is a press away for a while.
/// `over`: only if it still is that.
async function setParam(name, value, run = sessionKey(), over = undefined) {
  await free();
  if (run !== sessionKey()) return;
  if (!await lookFirst(readParams)) return;
  const now = () => params.find(p => p.name === name)?.value, was = now();
  if (over !== undefined && was !== over) { notice(t('setSince')); return; }
  if (run !== sessionKey() || was === undefined || !await rootCommand('param', { name, value })) return;
  for (const p of params) if (p.name === name) p.value = value;
  arrived(name, value); showParams();
  notice(t('valueSet', { name: name.split('.').at(-1), was, now: value }), false, '', { name: t('undo'), still: () => now() === value, act: () => setParam(name, was, run, value) });
}
/// Changes a shared value at once. Undo takes back as much as that changed, as play may have changed it since; but
/// no longer once anybody else set one: it is done only on top of the change numbered `after`.
async function share(slot, change, amount, run = sessionKey(), after = '') {
  await free();
  if (run !== sessionKey() || !await lookFirst(readShared)) return;
  if (after && shared?.change !== after) { notice(t('setSince')); return; }
  const was = shared?.values[slot], name = sharedName(slot);
  const result = run === sessionKey() && was !== undefined && await rootCommand('share', { change, value: slot, amount, after: shared.change });
  if (!result) return;
  // What it came to is read again, as the game may bound it.
  if (!await lookFirst(readShared) || run !== sessionKey()) return;
  const now = change === 'set' ? amount : shared?.values[slot], own = shared.change;
  arrived('shared ' + slot, amount); showParams();
  notice([t('valueSet', { name, was, now }), result.warnings && t('warned')].filter(Boolean).join(' '), false, result.warnings?.join('\n'), { name: t('undo'), still: () => run === sessionKey() && shared?.change === own, act: () => share(slot, 'add', was - now, run, own) });
}
/// What the root says is wrong with it, or warns of: each a title and a detail.
function warned() {
  const o = observedRoot;
  return o ? [...o.problem ? [{ title: stopped() ? errorText(o.error) : t('rootSays'), detail: o.problem }] : [], ...warnings(o.warning ?? '')] : [];
}
let warnedOf = '';
/// The bell in the bar, and what it tells of in the panel (docs/admin-internals.md).
const conflictKey = c => `${c.device} ${c.time} ${c.event}`;
function undecided() { return (shared?.conflicts ?? []).filter(c => c.state === 'open' && !keeping.has(conflictKey(c))); }
function showBell() {
  const ring = observedRoot && sharedFor === sessionKey() ? undecided().filter(c => c.severity !== 'auto') : [], bell = $('bar-bell'), told = warned();
  const label = [told.length && t('warningsN', { n: told.length }), ring.length && t('conflictsN', { n: ring.length })].filter(Boolean).join(' · '), n = ring.length + told.length;
  bell.hidden = !n; bell.className = 'icon ' + (told.length || ring.some(c => c.severity === 'high') ? 'high' : 'low');
  if (bell.title !== label) { bell.innerHTML = icons.bell; bell.append(make('span', n)); bell.title = label; bell.setAttribute('aria-label', label); }
  const now = JSON.stringify(told);
  $('warnings').hidden = !told.length;
  if (now !== warnedOf) { warnedOf = now; $('warning-list').replaceChildren(...told.map(w => { const item = row(w.title, w.detail); item.classList.add('conflict', 'high'); return item; })); }
}
/// A choice: an icon and a word. Not by the second click of two, which was meant for what stood there before.
let changedAt = 0;
function choice(icon, word, title, act) {
  const from = changedAt, item = iconButton(icon, title, e => { if (e.timeStamp > from) act(); });
  item.classList.add('choice'); item.append(make('span', word)); item.disabled = busy; return item;
}
/// What a fix would change now; where the root cannot tell, whose event it stands in for.
function fixTells(c, event) {
  if (!c.fix) return t('fixDoes', { event });
  return c.fix.length ? t('fixTo', { values: c.fix.map(([slot, value]) => `${sharedName(slot)} ${shared.values[slot] ?? '–'} → ${value}`).join(', ') }) : t('fixNothing');
}
/// Rows are kept by what they are about and, while the mouse is on them or they were just touched, keep their places: what is gone leaves a gap,
/// and what comes goes to the end.
let onConflicts = false, touchedAt = 0;
const conflictRows = new Map();
function showConflicts() {
  const rank = ['high', 'low', 'auto'], all = sharedFor === sessionKey() ? shared?.conflicts ?? [] : [], list = $('conflict-list'), fixed = all.filter(c => c.state !== 'open');
  const what = c => eventName(c.class, c.event), kind = c => `${c.class} ${c.event}`, left = undecided();
  const holding = onConflicts || Date.now() < touchedAt + 5000;
  const open = all.filter(c => c.state === 'open').sort((a, b) => rank.indexOf(a.severity) - rank.indexOf(b.severity) || kind(a).localeCompare(kind(b)));
  const about = c => [t('earlier', { ago: ago(c.ago) }), t(c.test === 'atLeast' ? 'atLeast' : 'atMost', { name: sharedName(c.value), bound: c.bound, now: shared.values[c.value] ?? '–' }),
    c.state === 'unneeded' && t('unneeded'), c.state === 'open' && c.severity === 'auto' && t('fixesItself'), c.state === 'open' && c.merge && fixTells(c, what(c))].filter(Boolean).join(' · ');
  const rowOf = (key, title, small, mode, choices) => {
    if (!conflictRows.has(key)) { const item = row('', ''); item.classList.add('conflict'); item.append(make('div', '', { className: 'choices' })); conflictRows.set(key, item); }
    const item = conflictRows.get(key);
    item.style.minHeight = holding && item.offsetHeight ? item.offsetHeight + 'px' : '';
    item.querySelector('strong').textContent = title; item.querySelector('small').textContent = small;
    if (item.dataset.mode !== mode + language) { changedAt = item.dataset.mode ? performance.now() + 800 : 0; item.dataset.mode = mode + language; item.className = 'row conflict ' + mode; const at = item.contains(document.activeElement); item.lastElementChild.replaceChildren(...choices()); if (at) item.querySelector('button')?.focus(); }
    return item;
  };
  const one = c => {
    const key = conflictKey(c), title = `${shortName(c.device)} · ${what(c)}`, held = keeping.has(key);
    if (held) return rowOf(key, title, t('willKeep'), 'kept', () => [choice('again', t('undo'), t('undo'), () => { keeping.delete(key); showConflicts(); })]);
    if (c.state !== 'open') return rowOf(key, title, about(c), 'fixed', () => [choice('again', t('undo'), t('conflictBack'), () => keep([c]))]);
    return rowOf(key, title, about(c), `${c.severity} ${c.merge}`, () => [...c.merge ? [choice('tick', t('fix'), t('conflictFix'), () => fix([c]))] : [], choice('close', t('keep'), t('conflictLeave'), () => keep([c]))]);
  };
  const rows = [], kinds = new Set(open.map(kind));
  for (const its of kinds) {
    const group = open.filter(c => kind(c) === its), still = left.filter(c => kind(c) === its);
    // All of a kind at once, where there are several.
    if (group.length > 1) rows.push(rowOf('all ' + its, t('allOf', { event: what(group[0]), n: still.length }), '', still.length ? `all ${still.some(c => c.merge)}` : 'gone', () => !still.length ? [] : [
      ...still.some(c => c.merge) ? [choice('tick', t('fix'), t('conflictFix'), () => fix(undecided().filter(c => kind(c) === its && c.merge)))] : [], choice('close', t('keep'), t('conflictLeave'), () => keep(undecided().filter(c => kind(c) === its)))]));
    rows.push(...group.map(one));
  }
  const down = fixed.map(one), shown = [...rows, ...down];
  for (const [key, item] of conflictRows) if (!shown.includes(item)) {
    if (holding && list.contains(item)) rowOf(key, item.querySelector('strong').textContent, '', 'gone', () => []); else { item.remove(); conflictRows.delete(key); }
  }
  // An element that is put where it stood loses the keyboard.
  const put = (box, items) => { if (items.length !== box.children.length || items.some((item, i) => item !== box.children[i])) box.replaceChildren(...items); };
  const stay = holding ? [...list.children].filter(item => list.contains(item)) : [];
  put(list, [...stay, ...rows.filter(item => !stay.includes(item))]);
  put($('conflict-fixed').lastElementChild, down.filter(item => !stay.includes(item)));
  $('conflict-fixed').hidden = !$('conflict-fixed').lastElementChild.children.length; $('conflict-fixed').firstElementChild.textContent = t('fixedN', { n: fixed.length });
  $('conflicts').hidden = !list.children.length && !fixed.length;
  showBell();
}
$('conflicts').onpointerenter = e => { if (e.pointerType === 'mouse') onConflicts = true; };
$('conflicts').onpointerleave = e => { if (e.pointerType === 'mouse') { onConflicts = false; touchedAt = 0; showConflicts(); } };
$('conflicts').onpointerdown = $('conflicts').onkeydown = () => { touchedAt = Date.now(); };
async function answer(run, c, answer) { await free(); return run === sessionKey() && !!await rootCommand('conflict', { answer, device: c.device, time: c.time }); }
/// Puts the game's fixes in place at once. Undo takes them back, which tet counts as keeping what happened.
async function fix(list) {
  const run = sharedFor, done = [];
  for (const c of list) { if (!await answer(run, c, 'apply')) break; done.push(c); }
  const failed = said;
  if (!done.length || !await lookFirst(readShared)) return;
  if (done.length < list.length) { notice(failed, true); return; }
  notice(t('fixedOf', { what: whatOf(list) }), false, '', { name: t('undo'), still: () => run === sessionKey(), act: async () => { for (const c of done) if (!await answer(run, c, 'dismiss')) return; await lookFirst(readShared); } });
}
/// Leaves what happened as it is, which tet never takes back: so it is sent only after the half minute in which Undo can.
const keepMs = 30000;
function keep(list) {
  const run = sharedFor, its = {};
  for (const c of list) keeping.set(conflictKey(c), its);
  const held = () => list.filter(c => keeping.get(conflictKey(c)) === its), drop = () => { for (const c of held()) keeping.delete(conflictKey(c)); showConflicts(); };
  setTimeout(async () => {
    for (const c of held()) if (!await answer(run, c, 'dismiss')) break;
    if (run === sessionKey()) await lookFirst(readShared);
    drop();
  }, keepMs);
  showConflicts();
  notice(t('keptOf', { what: whatOf(list) }), false, '', { name: t('undo'), still: () => held().length > 0, act: drop });
}
function whatOf([c, ...more]) { return more.length ? `${eventName(c.class, c.event)} · ${more.length + 1}` : `${shortName(c.device)} · ${eventName(c.class, c.event)}`; }
/// The game's schedule and what the organizer scheduled by hand (docs/admin.md#schedule), as last read: the steps with their state, the
/// timeline's starts, pauses, cancels and marks, and the session's clock then, with when by this computer's clock it was read, so that
/// times count down between reads. Null for a root from before the schedule.
let plan = null, planFor = '', planAt = 0, planRead = 0, planShown = '';
const planKey = () => observedRoot && [sessionKey(), observedRoot.running, observedRoot.provisioning].join();
async function readSchedule() {
  const mark = rootMark;
  planAt = Date.now() + ($('panel').hidden ? 15000 : 5000);
  let found = null;
  try { const result = await askRoot({ op: 'schedule' }); if (mark === rootMark) { found = result.schedule; observe(result.observed); } }
  catch (error) { if (error.uncertain) throw error; /* a root from before the schedule */ }
  if (mark !== rootMark) return;
  plan = found; planRead = Date.now(); planFor = planKey(); showSchedule();
}
/// The session's clock now, in ms, or null while the root does not know it.
const sessionNow = () => plan?.time == null || planFor !== planKey() ? null : plan.time + Date.now() - planRead;
/// Starts and pauses in effect, by when they take effect (`Timeline::in_effect`), and the game time played up to `time` (`Timeline::elapsed`).
function boundaries() { return (plan?.entries ?? []).filter(e => ['start', 'pause'].includes(e.kind) && !e.cancelled).map(e => ({ ...e, effective: e.at ?? e.time })).sort((a, b) => a.effective - b.effective); }
function elapsed(list, time) {
  let out = 0, started = null;
  for (const e of list) {
    if (e.effective >= time) break;
    if (e.kind === 'start' && started === null) started = e.effective;
    else if (e.kind === 'pause' && started !== null) { out += e.effective - started; started = null; }
  }
  return started === null ? out : out + time - started;
}
/// Game time left until a scheduled pause stops the game, as the devices count it down (`game.left`, `Timeline::next_stop`); null while none does.
function gameLeft() {
  const now = sessionNow(), list = boundaries();
  if (now === null) return null;
  let runs = false;
  for (const e of list) {
    if (e.at != null && e.kind === 'pause' && e.at > now && runs) { const stop = elapsed(list, e.at); return stop - Math.min(stop, elapsed(list, now)); }
    runs = e.kind === 'start';
  }
  return null;
}
/// A span of time as 4:05 or 1:04:05; a session time as this computer's time of day.
function span(ms) { const s = Math.max(0, Math.ceil(ms / 1000)), two = n => String(n).padStart(2, '0'); return s >= 3600 ? `${Math.floor(s / 3600)}:${two(Math.floor(s / 60) % 60)}:${two(s % 60)}` : `${Math.floor(s / 60)}:${two(s % 60)}`; }
function wall(at) { return new Date(Date.now() + at - (sessionNow() ?? at)).toLocaleTimeString(locale(), { hour: '2-digit', minute: '2-digit' }); }
const actions = { start: ['play', 'actStart'], pause: ['pause', 'actPause'], provision: ['provision', 'actProvision'], provisioned: ['provision', 'actProvisioned'], send: ['send', 'actSend'] };
const clocks = { game: 'clockGame', after: 'clockAfter', sinceStart: 'clockSince' };
const states = { done: ['tick', 'stateDone'], prepared: ['timer', 'statePrepared'], waiting: ['hourglass', 'stateWaiting'], skipped: ['skip', 'stateSkipped'] };
const stepName = step => t('stepNamed', { n: step.step + 1, action: t(actions[step.action][1]) });
/// A step's state. The root says done also of one skipped: it is skipped where its mark came without what it does, as `skip` and a cancel
/// of its entry leave it, or one on demand found the game so already. An event that a step sent is not listed, so such a step shows done.
function stepState(step) {
  if (step.state !== 'done' || step.action === 'send') return step.state;
  const entries = plan.entries, at = entries.findIndex(e => e.kind === 'done' && e.target === step.step), mark = entries[at], before = entries[at - 1];
  if (at < 0) return 'done';  // A prepared one, whose entry took effect.
  return before && before.entry === mark.entry - 1 && before.time === mark.time && actions[before.kind] && before.at == null ? 'done' : 'skipped';
}
/// What was scheduled by hand and has not taken effect: its entries, by when.
function byHand() { const now = sessionNow(); return (plan?.entries ?? []).filter(e => ['start', 'pause'].includes(e.kind) && e.at != null && e.step == null && !e.cancelled && (now === null || e.at > now)).sort((a, b) => a.at - b.at); }
/// The game time played now, in ms, or null while the root does not know it.
function gameNow() { const now = sessionNow(); return now === null ? null : elapsed(boundaries(), now); }
/// Lasting timeline events underway by the root's clock (docs/sessions.md#lasting-events): begun, and not yet at their end, in game time.
function underway() {
  const now = sessionNow(), game = gameNow();
  return now === null ? [] : (plan?.entries ?? []).filter(e => e.kind === 'event' && e.ends != null && !e.cancelled && (e.at ?? e.time) <= now && e.ends > game).sort((a, b) => a.ends - b.ends);
}
/// The step that comes next, by when its prepared entry takes effect.
function nextPrepared() { return (plan?.steps ?? []).filter(s => s.state === 'prepared').sort((a, b) => a.at - b.at)[0]; }
function showSchedule() {
  const shown = !!plan && hasSession() && !!observedRoot, list = $('schedule-list');
  $('schedule').hidden = !shown;
  const hand = shown ? byHand() : [], why = !observedRoot ? t('whyNotConnected') : stopped() ? t('whyStopped') : provisioning() ? t('whyProvisioning') : '';
  const next = nextPrepared(), nextWhy = why || (!next ? t('nextNone') : '');
  for (const [id, label, reason] of [['schedule-next', t('nextStep'), nextWhy], ['schedule-later', t('later'), why]]) {
    $(id).title = label + (reason ? `: ${reason}` : ''); $(id).setAttribute('aria-label', $(id).title); $(id).setAttribute('aria-disabled', !!reason); $(id).disabled = busy;
  }
  const lasting = shown ? underway() : [];
  const key = JSON.stringify([shown && plan.steps, shown && plan.entries, hand.map(e => e.entry), lasting.map(e => e.entry), language, busy, why]);
  if (key !== planShown) {
    planShown = key;
    const rows = !shown ? [] : [...plan.steps.map(step => {
      const state = stepState(step), [icon, title] = states[state];
      const item = row(stepName(step), ''), small = item.querySelector('small');
      item.classList.add('step', state); item.dataset.step = step.step;
      item.prepend(make('span', '', { className: 'icon', innerHTML: icons[actions[step.action][0]], title: t(actions[step.action][1]) }));
      small.append(make('span', t(clocks[step.clock], { time: span(step.seconds * 1000) })), make('span', '', { className: 'when' }));
      if (step.at != null) small.lastChild.dataset.at = step.at;
      small.lastChild.dataset.state = state;
      const mark = make('span', '', { className: 'icon state', innerHTML: icons[icon], title: t(title) });
      mark.setAttribute('role', 'img'); mark.setAttribute('aria-label', t(title));
      item.append(mark);
      if (state !== 'done' && state !== 'skipped') { const skip = iconButton('skip', t('skipStep'), e => skipStep(e.currentTarget, step)); skip.disabled = busy || !!why; item.append(skip); }
      return item;
    }), ...hand.map(e => {
      const item = row(t(actions[e.kind][1]), ''), small = item.querySelector('small');
      item.classList.add('step', 'hand'); item.dataset.entry = e.entry;
      item.prepend(make('span', '', { className: 'icon', innerHTML: icons[actions[e.kind][0]], title: t(actions[e.kind][1]) }));
      small.append(make('span', t('byHand')), make('span', '', { className: 'when' }));
      small.lastChild.dataset.at = e.at; small.lastChild.dataset.state = 'prepared';
      const off = iconButton('close', t('cancelEntry'), event => cancelEntry(event.currentTarget, e)); off.disabled = busy || !!why;
      item.append(off);
      return item;
    }), ...lasting.map(e => {
      const item = row(t('lastingNamed', { n: e.entry }), ''), small = item.querySelector('small');
      item.classList.add('step', 'lasting'); item.dataset.entry = e.entry;
      item.prepend(make('span', '', { className: 'icon', innerHTML: icons.hourglass, title: t('lastingTitle') }));
      small.append(make('span', '', { className: 'ends' })); small.lastChild.dataset.ends = e.ends;
      const longer = iconButton('plus', t('extendEvent'), event => extendEvent(event.currentTarget, e)); longer.disabled = busy || !!why;
      const off = iconButton('close', t('endEvent'), event => endEvent(event.currentTarget, e)); off.disabled = busy || !!why;
      item.append(longer, off);
      return item;
    })];
    list.replaceChildren(...rows);
    $('schedule-none').hidden = !shown || rows.length > 0;
  }
  tickSchedule();
}
/// Counts down, every second: when each comes, and the game's time left in the bar.
function tickSchedule() {
  const now = sessionNow(), soonest = Math.min(...[...document.querySelectorAll('#schedule-list .when[data-at]')].filter(item => item.dataset.state === 'prepared').map(item => Number(item.dataset.at)));
  for (const item of document.querySelectorAll('#schedule-list .when')) {
    const at = Number(item.dataset.at), state = item.dataset.state;
    const text = state === 'prepared' && now !== null ? t('inTime', { left: span(at - now), time: wall(at) }) : state === 'done' ? t('doneAt', { time: wall(at) }) : state === 'skipped' ? t('skippedAt', { time: wall(at) }) : '';
    if (item.textContent !== (text && ' · ' + text)) item.textContent = text && ' · ' + text;
    item.closest('.row').classList.toggle('next', state === 'prepared' && at === soonest);
  }
  const game = gameNow();
  for (const item of document.querySelectorAll('#schedule-list .ends')) {
    const text = game === null ? '' : t('endsIn', { left: span(Number(item.dataset.ends) - game) });
    if (item.textContent !== text) item.textContent = text;
  }
  const left = observedRoot && hasSession() && !preparing() ? gameLeft() : null;
  $('bar-left').hidden = left === null;
  if (left !== null && $('bar-left').lastChild.textContent !== span(left)) $('bar-left').lastChild.textContent = span(left);
}
setInterval(() => { if (plan) showSchedule(); }, 1000);
/// The root moves the steps after one that it did as it next passes through its schedule, so after an action the schedule is read at
/// once, and again soon, until what it says has settled.
async function scheduleCommand(op, extra, done) {
  const run = sessionKey();
  if (!await rootCommand(op, extra) || run !== sessionKey()) return;
  notice(done);
  await lookFirst(readSchedule);
  for (const ms of [500, 1500, 3000]) setTimeout(() => { if (!busy && run === sessionKey()) readSchedule().catch(() => {}); }, ms);
}
async function nextStep() {
  const step = nextPrepared();
  if (step && await ask($('schedule-next'), t('nextQ', { name: gameName(), step: stepName(step) }), t('nextNow'))) await scheduleCommand('next', {}, t('stepDoneNow', { step: stepName(step) }));
}
async function skipStep(anchor, step) {
  if (await ask(anchor, t('skipQ', { step: stepName(step) }), t('skip'))) await scheduleCommand('skip', { step: step.step }, t('skippedNow', { step: stepName(step) }));
}
async function cancelEntry(anchor, entry) {
  if (await ask(anchor, t(entry.kind === 'start' ? 'cancelStartQ' : 'cancelPauseQ', { time: wall(entry.at) }), t('cancelIt'), '', t('keepIt'))) await scheduleCommand('cancel', { entry: entry.entry }, t('calledOff'));
}
/// A lasting timeline event ends now, or a minute of game time later than it would (`end <n>`, `end <n> +60`).
async function endEvent(anchor, entry) {
  if (await ask(anchor, t('endEventQ', { n: entry.entry }), t('endIt'), '', t('keepIt'))) await scheduleCommand('end', { entry: entry.entry }, t('endedNow'));
}
async function extendEvent(anchor, entry) {
  if (await ask(anchor, t('extendEventQ', { n: entry.entry }), t('extendIt'))) await scheduleCommand('end', { entry: entry.entry, extend: 60 }, t('extendedNow'));
}
/// A start or a pause in some minutes from now, by the session's clock: the minutes in a small picker, then a question.
let laterMinutes = 5;
function later() {
  const anchor = $('schedule-later'), box = make('div', '', { className: 'later' }), input = make('input', '', { type: 'number', min: 1, max: 1440, step: 1, value: laterMinutes, id: 'later-minutes' });
  input.setAttribute('aria-label', t('laterMinutes')); input.title = t('laterMinutes');
  const by = n => () => { input.value = Math.min(1440, Math.max(1, (Number(input.value) || 0) + n)); };
  const choose = op => async () => {
    const n = Math.min(1440, Math.max(1, Math.round(Number(input.value) || 0)));
    laterMinutes = n; menuOf?.close();
    const time = t('minutes', { n });
    if (await ask(anchor, t(op === 'start' ? 'startInQ' : 'pauseInQ', { name: gameName(), time }), t(op === 'start' ? 'start' : 'pause'))) await scheduleCommand(op, { in: n * 60 }, t(op === 'start' ? 'startsIn' : 'pausesIn', { time }));
  };
  input.onkeydown = e => { if (e.key === 'Enter') { e.preventDefault(); choose('start')(); } };
  box.append(iconButton('minus', t('laterMinutes') + ' −1', by(-1)), input, iconButton('plus', t('laterMinutes') + ' +1', by(1)),
    Object.assign(iconButton('play', t('start'), choose('start')), { id: 'later-start' }), Object.assign(iconButton('pause', t('pause'), choose('pause')), { id: 'later-pause' }));
  menu(anchor, [], box);
}
for (const [id, act] of [['schedule-next', nextStep], ['schedule-later', later]]) $(id).onclick = () => { if (busy) return; if ($(id).getAttribute('aria-disabled') === 'true') notice($(id).getAttribute('aria-label') + '.'); else act(); };
/// Reads the root's status without a word: as the page opens, after the root refused something, and now and then while it is not connected.
let retryAt = 0, retryIn = 0, missing = '', rootMac = '', otherRoot = false;
/// What the device at the plug said last, also when it is not the root: the picker's only device where the host lists none.
let seen = null;
/// The root (docs/admin.md#the-root): the device at the USB, one at a time, used as the root or as the gateway of this computer, which is
/// then the root; a gateway may also play. The host says which device it is (`/api/host`, of `tet studio` and `tet root`); for one that does not, it is the device at
/// the plug, which the page can only make the root it already serves.
let host = usb ? null : undefined, hostAt = 0;
async function hostAsk(fields) {
  const response = await fetch('/api/host', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded', 'X-Bricks-Admin': '1' }, body: new URLSearchParams(fields) });
  if (response.status === 404 || response.status === 405) { host = null; return null; }
  const body = await response.json();
  if (!response.ok) throw new Error(body.error);
  return body;
}
/// Asked in Play too: the host takes up the root that was unplugged only once it is asked, at whatever port it comes back.
async function listRoots() {
  if (host === null || busy || Date.now() - hostAt < 3000) return;
  hostAt = Date.now();
  try { const slot = await hostAsk({ op: 'device' }); if (slot) host = slot; } catch (error) { notice(error.message, true); }
  showRoots();
}
setInterval(listRoots, 5000);
/// How the device at the USB can be used: as the root, as this computer's gateway, or as its gateway that also plays.
const uses = ['root', 'gateway', 'gateway-play'];
function showRoots() {
  const changeable = host ? host.changeable : !hasSession();
  const device = host ? host.device : seen && { ...seen, gateway: seen.computer && seen.root, plays: seen.computer && seen.root && seen.plays, root: !seen.computer && seen.root };
  const gatewayUse = d => d.plays ? 'gateway-play' : 'gateway';
  const use = host ? host.use : seen?.root ? (seen.computer ? gatewayUse(seen) : 'root') : null;
  // This computer is the root, but its board at the USB answers as an ordinary device again (`gateway 0`, or flashed
  // anew): no use is marked, and picking its use again asks, then makes it the radio again (`useAs`).
  const astray = !!host && !!device && !device.gateway && (use === 'gateway' || use === 'gateway-play');
  // Where the host does not say, the page serves one kind of root: the board's, or this computer's.
  const offered = host ? uses : seen ? [seen.computer ? gatewayUse(seen) : 'root'] : [];
  const detail = d => [t(d.gateway ? (d.plays ? 'isGatewayPlay' : 'isGateway') : d.root ? 'isRoot' : 'isOrdinary'), d.capability === 'full' ? t('fullRoot') : '', d.port ?? ''].filter(Boolean).join(' · ');
  // The root with a game made ready, unplugged: the host waits for it, and takes no other.
  const gone = host?.missing;
  $('root-device').replaceChildren(...(device ? [make('span', '', { innerHTML: icons.plug }), make('strong', device.mac ?? ''), make('small', detail(device))]
    : gone ? [make('span', '', { innerHTML: icons.plug }), make('strong', gone.mac ?? ''), make('small', [t('rootMissing'), gone.port].join(' · ')),
      Object.assign(iconButton('close', t('forgetRoot'), event => forgetRoot(event.currentTarget, gone)), { id: 'root-forget', disabled: busy })] : []));
  $('root-use').replaceChildren(...(device ? uses : []).map(as => {
    const item = make('button', '', { type: 'button', className: 'plain row', innerHTML: icons[{ root: 'plug', gateway: 'laptop', 'gateway-play': 'play' }[as]] });
    item.setAttribute('role', 'radio'); item.setAttribute('aria-checked', use === as && !astray);
    item.append(make('span', t({ root: 'useAsRoot', gateway: 'useAsGateway', 'gateway-play': 'useAsGatewayPlay' }[as])));
    item.disabled = busy || !offered.includes(as);
    item.onclick = () => (use === as && !astray ? look(false, true) : use === as || changeable ? useAs(item, as, device) : notice(t('rootFixed'), true));
    return item;
  }));
  $('root-why').hidden = !!device && changeable;
  say('root-why', t(gone ? 'rootAwaited' : device ? 'rootFixed' : 'noDevice'));
}
/// Stops waiting for the root that is unplugged, once the organizer agrees: its game stays where it was made ready, and the next
/// root or gateway at the USB is taken up as usual.
async function forgetRoot(anchor, gone) {
  if (!await ask(anchor, t('forgetRootQ', { mac: gone.mac ?? '' }), t('forgetRoot'), t(gone.kind === 'computer' ? 'forgetGatewayLoss' : 'forgetRootLoss'))) return;
  lock(true);
  try { await hostAsk({ op: 'forget' }); } catch (error) { notice(error.message, true); } finally { lock(false); }
  hostAt = 0; await listRoots();
}
/// Uses the device at the USB as the root or as the gateway, playing or not, once the organizer agrees to what it loses if its role changes.
async function useAs(anchor, as, device) {
  const changes = as === 'root' ? !device.root || device.gateway : !device.gateway || !!device.plays !== (as === 'gateway-play');
  const question = { root: ['makeRootQ', 'makeRoot', 'makeRootLoss'], gateway: ['makeGatewayQ', 'makeGateway', 'makeRadioLoss'], 'gateway-play': ['makeGatewayPlayQ', 'makeGatewayPlay', 'makePlayLoss'] }[as];
  if (changes && !await ask(anchor, ...question.map(key => t(key)))) return;
  // The root on this computer whose own board answers as an ordinary device: the same use again only makes it the radio again.
  const again = !!host && host.use === as && !device.gateway && as !== 'root';
  lock(true);
  try {
    if (host && !again) await hostAsk({ op: 'use', as });
    // The device, or this computer once its gateway answers, then becomes the root as agreed: it may take some seconds.
    for (let tries = 0; tries < 20; tries++) {
      const result = await askRoot({ op: 'status' }).catch(() => null), o = result?.observed;
      if (o) { if (!o.root || again) await askRoot({ op: 'make-root', mac: o.mac, session: o.session, running: o.running }); break; }
      await new Promise(resolve => setTimeout(resolve, 500));
    }
  } catch (error) { notice(error.message, true, error.detail); } finally { lock(false); }
  hostAt = 0; await look(false, true); await listRoots();
}
/// `loudly`: as the plug was pressed, a root that does not answer says why; otherwise the bar says it is not connected.
async function look(quietly = false, loudly = false) {
  const mark = rootMark;
  if (!quietly) { asking = true; showBar(); }
  let result;
  try { result = await askRoot({ op: 'status' }); } catch (error) { if (loudly) notice(error.message, true, error.detail); }
  seen = result?.observed ?? null;
  if (seen && !seen.root) { if (loudly) notice(t('notRoot'), true); result = null; }
  if (mark !== rootMark) return;
  asking = false; rootButtons(); showRoots();
  // A workspace command may be running, such as reading the map's picture; only a root command, which changes the mark, makes this old.
  if (result) { observe(result.observed); await back(); refresh(); }
  listRoots();
}
$('root-again').onclick = () => { hostAt = 0; look(false, true); };
/// The root answers again: what it has is said plainly, whatever the last command came to; that is not repeated.
async function back() {
  retryIn = 0;
  if (busy) return;
  if (hasSession() && !loadedSession()) { listedFor = observedRoot.session; await execute({ op: 'list' }, true); }
  await takeUp();
  const other = otherRoot;
  otherRoot = false;
  if (!(missing || other) || !observedRoot) return;
  const lost = missing === 'command';
  missing = '';
  const now = !hasSession() ? t('noGameYet') + '.' : t(stopped() ? 'oneStopped' : going() ? 'oneRunning' : played() ? 'onePaused' : 'oneReady', { name: onRootName() }) + '.';
  notice(t(other ? 'otherRoot' : 'again') + ' ' + now + (lost ? ' ' + t('notRepeated') : ''), other);
}
/// The bar's tools, by a click or a letter. One that cannot be used now says why.
const acts = {
  'tool-connect': async () => {
    if (usb && !observedRoot && !await usb.choose()) { notice(noRootText(), true); return; }
    await look(false, true);
  }, 'tool-ready': runSteps, 'tool-new': runSteps,
  'tool-play': () => (going() ? pauseSession() : startSession()),
  'tool-provision': provisionSession,
};
for (const [id, act] of Object.entries(acts)) $(id).onclick = e => {
  e.preventDefault();
  if (busy) return;
  if ($(id).getAttribute('aria-disabled') === 'true') notice($(id).getAttribute('aria-label') + '.'); else act();
};
// A side goes there; the letter, which clicks the switch itself, to the other.
$('switch').onclick = e => { if (!e.target.closest('a')) location.hash = preparing() ? 'map' : 'prepare'; };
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
    // Perhaps another browser linked the session meanwhile.
    if (hasSession() && !loadedSession() && !working && listedFor !== observedRoot.session) {
      listedFor = observedRoot.session;
      await execute({ op: 'list' }, true);
    }
    if (preparing() && !going() && rootGames?.mac !== observedRoot.mac && Date.now() > gamesAt) { await readGames(); if (!observedRoot || mark !== rootMark) return; }
    if (hasSession() && (paramsFor !== sessionKey() || (!$('panel').hidden && Date.now() > paramsAt))) { await readParams(); if (!observedRoot || mark !== rootMark) return; }
    // Without shared values there are no conflicts over them either; then it is asked now and then, as one answer may have got lost.
    if (hasSession() && (sharedFor !== sessionKey() || shared?.values.length || Date.now() > sharedAt)) { await readShared(); if (!observedRoot || mark !== rootMark) return; }
    if (hasSession() && !preparing() && (planFor !== planKey() || Date.now() > planAt)) { await readSchedule(); if (!observedRoot || mark !== rootMark) return; }
    if (hasSession() && $('live-auto').checked && await pollLive()) return;
    if (!observedRoot || mark !== rootMark) return;
    const result = await askRoot({ op: 'status' });
    if (mark === rootMark) { trouble = ''; observe(result.observed); }
  } catch (error) {
    if (mark === rootMark) { observe(null); missing ||= 'read'; notice(error.message, true, error.detail); }
  } finally { refreshing = false; }
}
setInterval(refresh, globalThis.tetSimulator?.refreshMs ?? 5000);
document.addEventListener('visibilitychange', refresh);
function chooseSession() { uploadedSetup = null; failed = null; rootButtons(); }
$('root-draft').onchange = () => { picked = true; chooseSession(); renderMap(); };
$('install-here').onclick = () => $('package-file').click();
$('bar-bell').onclick = () => { side('panel', true); $(warned().length ? 'warnings' : 'conflicts').scrollIntoView({ block: 'nearest' }); $('conflict-list').querySelector('button')?.focus(); };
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
async function createSession() {
  if (!canReplaceSession()) return false;
  if (installed()?.root === 'full' && observedRoot?.capability !== 'full') { notice(t('needsFullRoot'), true); return false; }
  const draft = chosenSession().id, yes = agreed && agreed === gameKey();
  agreed = '';
  if (hasSession() && !yes && !await ask($('tool-ready'), t('replaceQ', { name: onRootName() }), t('replace'), t('itsProgressLost'))) return false;
  kept.set(lostKey, JSON.stringify({ draft, root: observedRoot.mac, before: observedRoot.session }));
  const result = await rootCommand('create', {setup:uploadedSetup.id.slice(-4)});
  if (!result) {
    if (observedRoot) kept.set(lostKey, '');  // Refused: it was not created.
    return false;
  }
  pendingAssociation = result.runtime; showAssociation();
  return saveAssociation(draft);
}
/// What was being created here as its answer was lost, if the root has something new since.
function lostSession() {
  let lost;
  try { lost = JSON.parse(kept.get(lostKey)); } catch { /* none */ }
  return lost && hasSession() && !loadedSession() && lost.root === observedRoot.mac && lost.before !== observedRoot.session ? lost : null;
}
/// Takes up what the root made here though its answer was lost, rather than call it another's: reads only, and the workspace keeps it only
/// if it was made from that very setup.
let taking = false;
async function takeUp() {
  const lost = lostSession();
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
/// The game is asked about by its name; that it plays without the setup's last change, how many devices have no class, and which classes linked
/// by hand have too few or too many devices, too: they may get one later.
async function startSession() {
  const again = played(), old = !played() && loadedSession() && lacksChange(loadedSession());
  const without = again ? 0 : withoutClass(), counts = again ? [] : countWarnings();
  if (await ask($('tool-play'), t(again ? 'resumeQ' : 'startQ', { name: gameName() }), t(again ? 'resume' : 'start'), [old && t('withoutChange'), without && t('startWithout', { n: without }), ...counts].filter(Boolean).join(' '))) await rootCommand('start');
}
/// Into provisioning, or out of it back to the pause, each after a question.
async function provisionSession() {
  const on = !provisioning();
  if (await ask($('tool-provision'), t(on ? 'provisionQ' : 'endProvisionQ', { name: gameName() }), t(on ? 'provision' : 'endProvisioning'))) await rootCommand('provision', { on: on ? '1' : '0' });
}
async function pauseSession() { if (await ask($('tool-play'), t('pauseQ', { name: gameName() }), t('pause'))) await rootCommand('pause'); }

/// Build and run, as the app that holds the page asks it (docs/app.md#build-and-run): the game it built goes on the root, is made ready with
/// the game's first setup as Prepare left it, and starts as a test session. What is on the root goes only once agreed to: a real game always
/// asks, a test session that was played asks unless told not to ask again. Returns whether the test session runs.
const testsKey = 'tet-test-sessions', quietKey = 'tet-discard-tests';
async function run({ artifact, setups = [], names = '' }) {
  await free();
  if (!observedRoot) await look(false, true);
  if (!observedRoot) { location.hash = 'prepare'; notice(t('runConnect'), true); return false; }
  const inspected = await rootCommand('inspect-package', { artifact });
  if (!inspected) return false;
  selectedPackage = { artifact, ...inspected.package }; showPackage();
  if (observedRoot.format !== String(selectedPackage.format)) { notice(t('formatMismatch', { game: selectedPackage.format, root: observedRoot.format || t('noFormat') }), true); return false; }
  let tests = [];
  try { tests = JSON.parse(kept.get(testsKey)) ?? []; } catch { /* none */ }
  if (hasSession()) {
    const test = tests.includes(sessionKey());
    if ((!test || played()) && !(test && kept.get(quietKey)) && !await ask($('tool-ready'), test ? t('discardTestQ') : t('discardRealQ', { name: onRootName() }), t('discard'), t('discardLoses'), t('cancel'),
      test ? t('dontAsk') : '', quiet => kept.set(quietKey, quiet ? '1' : ''))) return false;
    if (going() && !await rootCommand('pause')) return false;
  }
  rootGames = null;
  if (!await rootCommand('install-package', { artifact }) || !await readCatalog()) return false;
  // The root plays the newest revision of a game; of two of one revision, either.
  const playing = rootGames.games.find(game => game.selected && game.name === selectedPackage.name);
  if (playing?.id !== selectedPackage.id) { notice(t('otherBuild', { name: selectedPackage.name, n: selectedPackage.revision }), true); return false; }
  const unnamed = await withoutNames(names), made = await gameSetups(setups);
  if (!made) return false;
  let setup = made.find(Boolean) ?? state.setups.find(s => s.game === selectedPackage.name && !s.info.trim() && !s.assignments.trim() && !s.cards.trim());
  if (!setup) {
    if (!await execute({ op: 'save-setup', revision: state.revision, id: '', name: selectedPackage.name, game: selectedPackage.name, info: '', assignments: '', cards: '' }, true)) return false;
    setup = state.setups.at(-1);
  }
  // A test session of this setup has the name that the setup had when it was made.
  const name = t('testOf', { name: setup.name }), tested = s => s.setup.id === setup.id && s.name === t('testOf', { name: s.setup.name });
  let session = state.sessions.findLast(s => tested(s) && s.name === name && !lacksChange(s) && (s.associations?.length ?? 0) < 16);
  if (!session) {
    if (!await dropTests(tested)) return false;
    if (!await execute({ op: 'create-session', revision: state.revision, name, seed: 1, setup: setup.id }, true)) return false;
    session = state.sessions.at(-1);
  }
  picked = true; $('root-draft').value = session.id; chooseSession();
  agreed = gameKey();
  await runSteps();
  if (!loadedWell()) return false;
  if (!await dropTests(s => tested(s) && s.id !== session.id)) return false;
  kept.set(testsKey, JSON.stringify([...tests.filter(key => key !== sessionKey()), sessionKey()].slice(-20)));
  if (!await rootCommand('start')) return false;
  location.hash = 'map';
  notice(unnamed || t('testStarted'), !!unnamed);
  return true;
}
/// Keeps the names of a game that was just installed (docs/admin.md#names). Returns what to say if they cannot be kept, once all else is
/// done: the game plays without them.
async function withoutNames(names) { return !names || await saveNames(names) ? '' : t('namesNotKept', { error: said }); }
/// Deletes the test sessions that `which` picks, with their runs, but the one on the root: one test session of a setup stays, so that
/// Build and run does not fill the workspace (docs/app.md#build-and-run). Returns whether all of them went.
async function dropTests(which) {
  for (const session of state.sessions.filter(s => which(s) && !isLoaded(s)))
    if (!await execute({ op: 'delete-session', revision: state.revision, id: session.id, runs: '1' }, true)) return false;
  return true;
}
/// Opens a bundle (docs/setups.md#bundles), after a question: its game goes on the root, its setups into the workspace with their map
/// pictures, the places of their devices into the root's notes, and each that was ready is made ready again, the first of them on the
/// root. `anchor` is where the question shows; `askedFirst`, that the app that holds the page asked already. Returns whether all of it went.
async function openBundle(source, anchor = $('tool-ready'), askedFirst = false) {
  let bundle;
  try { bundle = readBundle(source); } catch (error) { notice(['notBundle', 'newerBundle', 'olderBundle', 'bundleGame', 'bundleNames', 'bundleSetup', 'bundleTooLarge'].includes(error.code) ? t(error.code, error.values) : error.message, true); return false; }
  await free();
  // Opened in Prepare, and kept there, also where the page has yet to choose where it opens.
  opening = false; location.hash = 'prepare';
  if (!observedRoot) await look(false, true);
  if (!observedRoot) { notice(t('bundleConnect'), true); return false; }
  const artifact = hexOf(bundle.game), inspected = await rootCommand('inspect-package', { artifact });
  if (!inspected) return false;
  const p = selectedPackage = { artifact, ...inspected.package }; showPackage(); rootButtons();
  const other = bundle.setups.find(s => s.game !== p.name), first = bundle.setups.find(s => s.ready);
  if (other) { notice(t('bundleOtherGame', { name: other.name, game: p.name }), true); return false; }
  if (bundle.names && namesGame(bundle.names) !== p.id) { notice(t('bundleNames'), true); return false; }
  if (observedRoot.format !== String(p.format)) { notice(t('formatMismatch', { game: p.format, root: observedRoot.format || t('noFormat') }), true); return false; }
  if (!askedFirst && !await ask(anchor, first ? t('bundleReadyQ', { name: p.name, n: p.revision, setup: first.prepared?.name || first.name }) : t('installQ', { name: p.name, n: p.revision }),
    t('install'), hasSession() ? t('bundleLoses', { name: onRootName() }) : t('installNote'))) return false;
  if (going() && !await rootCommand('pause')) return false;
  rootGames = null;
  if (!await rootCommand('install-package', { artifact }) || !await readCatalog()) return false;
  const playing = rootGames.games.find(game => game.selected && game.name === p.name);
  if (playing?.id !== p.id) { notice(t('bundleNotPlayed', { name: p.name, n: p.revision }), true); return false; }
  const unnamed = await withoutNames(bundle.names), made = await bundleSetups(bundle.setups);
  if (!made || !await bundleMaps(bundle.setups) || !await bundlePlaces(bundle.setups)) return false;
  const ready = made.filter((_, i) => bundle.setups[i].ready);
  if (!ready.length) { notice(unnamed || t('gameInstalled'), !!unnamed); return true; }
  let onRoot = null;
  for (const setup of ready) {
    let session = state.sessions.findLast(s => s.setup.id === setup.id && !lacksChange(s) && !s.associations?.length);
    if (!session) {
      if (!await execute({ op: 'create-session', revision: state.revision, name: suggestName(setup.id), seed: 1, setup: setup.id }, true)) return false;
      session = state.sessions.at(-1);
    }
    onRoot ??= session;
  }
  picked = true; $('root-draft').value = onRoot.id; chooseSession();
  agreed = gameKey();
  await runSteps();
  if (unnamed && loadedWell()) notice(unnamed, true);
  return loadedWell();
}
/// The revision that a build, as hex, needs for the root to play it, or null if it plays as it is, or there is no root to ask: the app
/// raises the build's revision to it before it runs it (docs/app.md#build-and-run).
async function neededRevision(artifact) {
  if (!observedRoot) await look(false);
  if (!observedRoot) return null;
  const inspected = await rootCommand('inspect-package', { artifact });
  if (!inspected || !await readCatalog()) return null;
  return revisionFor(rootGames.games, inspected.package);
}
/// The pictures of a bundle's maps: each goes to the workspace's map of its name, or to a new map of that name.
async function bundleMaps(setups) {
  const done = new Set();
  for (const map of setups.flatMap(s => s.maps ?? [])) {
    if (!map.picture || done.has(map.name)) continue;
    done.add(map.name);
    const there = (state.maps ?? []).find(m => cut(m.name) === map.name);
    if (!await execute({ op: 'save-map', revision: state.revision, id: there?.id ?? '', name: there?.name ?? map.name, image: hexOf(fromBase64(map.picture)), 'image-type': map.type }, true)) return false;
  }
  return true;
}
/// Where a bundle's devices stand: a setup that says so has them in the root's notes of its number, in place of those there.
async function bundlePlaces(setups) {
  const named = name => hexOf(new TextEncoder().encode(name));
  for (const setup of setups.filter(s => s.places)) {
    const number = setupHex(setup.number), there = await rootCommand('places', { setup: number });
    if (!there) return false;
    const words = [...setup.places.map(p => `${p.device}.${named(p.map)}.${p.x}.${p.y}`),
      ...there.places.filter(p => !setup.places.some(q => q.device === p.id)).map(p => `${p.id}.-`)];
    for (let i = 0; i < words.length; i += 64)
      if (!await rootCommand('place', { setup: number, devices: words.slice(i, i + 64).join('_') })) return false;
  }
  return true;
}
/// What the app that holds the page uses (docs/app.md).
window.tetPage = { run, gameSetups, openBundle, neededRevision };

$('package-file').onchange = async () => {
  const file = $('package-file').files[0];
  selectedPackage = null; $('package').hidden = true;
  rootButtons();
  if (!file) return;
  // A bundle, which holds a game and perhaps setups, opens; a game's package alone is installed (docs/setups.md#bundles).
  if (isBundle(new Uint8Array(await file.slice(0, 64).arrayBuffer()))) {
    if (file.size > bundleLimit) notice(t('bundleTooLarge'), true);
    else await openBundle(await file.text(), $('package-file').parentElement);
    return;
  }
  if (!file.size || file.size > 65536) { notice(t('packageSize'), true); return; }
  let artifact;
  lock(true);
  try { artifact = hexOf(new Uint8Array(await file.arrayBuffer())); }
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
  $('package-detail').textContent = [t('packageIs', p), ...p.classes.map(c => `${c.guest ? t('cardClass', c) : c.name}: ${c.adapters.join(', ') || t('noAdapters')}`)].join('\n');
}
$('package-file').onclick = () => { $('package-file').value = ''; };
$('install-package').onclick = installPackage;
async function installPackage() {
  // A root of another format version would refuse the game: say so before sending it (docs/storage.md#format-version).
  if (selectedPackage && observedRoot && observedRoot.format !== String(selectedPackage.format)) {
    notice(t('formatMismatch', { game: selectedPackage.format, root: observedRoot.format || t('noFormat') }), true); return;
  }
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
  $('runtime-session').textContent = r ? t('sessionIs', { ...r, session: r.id }) : t('noSessionRead');
  rootButtons();
}
async function saveAssociation(draft, instead = '') {
  if (!pendingAssociation) return false;
  const r = pendingAssociation;
  const saved = await execute({op:'record-session', revision:state.revision, id:draft, session:r.id, game:r.game, content:r.content, root:r.root, ...(instead && {instead})});
  if (saved) { kept.set(lostKey, ''); notice(''); }
  else { $('technical').open = $('recover').open = true; notice(t('sessionNotSaved') + ' ' + t('sessionNotSavedDo'), true); }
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
  if (!games.length && !state.setups.length) $('game-catalog').append(make('p', t(!observedRoot ? 'connectForGames' : rootGames ? (inApp ? 'noGamesApp' : 'noGames') : going() ? 'gamesLater' : 'reading'), { className: 'empty' }));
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
$('game-more').onclick = e => menu(e.currentTarget, [['file', t('loadSetup'), () => $('setup-file').click()], ['again', t('listGames'), readCatalog], ['tag', t('namesFile'), () => $('names-file').click()],
  ...(inBrowser && !window.BricksDownloads ? [['save', t('saveAll'), saveAll], ['upload', t('loadAll'), loadAll]] : [])]);
/// The whole workspace as a file, to take it to another browser; what that has is replaced.
async function saveAll() {
  try { download(new TextEncoder().encode(await store.read()), `tet-${new Date().toLocaleDateString('sv')}.tet-all`); notice(t('exported')); } catch (error) { notice(heardText(error.message), true); }
}
function loadAll(anchor) {
  const file = make('input', '', { type: 'file' });
  file.onchange = async () => {
    const text = (await file.files[0].text()).trim();
    if (state.revision && !await ask(anchor, t('loadAllQ'), t('replace'), t('loadAllLoses'))) return;
    try { await store.replace(text); location.reload(); } catch (error) { notice(t('notEverything'), true, error.message); }
  };
  file.click();
}

/// Shows among the map's tools whether the page was kept, so that it works without a network.
async function showKept() {
  const is = !!(await navigator.serviceWorker?.getRegistration())?.active, title = is ? 'worksOffline' : 'notOffline';
  if (!$('kept')) $('zoom').append(make('button', '', { id: 'kept', onclick: e => notice(e.currentTarget.title + '.') }));
  Object.assign($('kept'), { className: is ? 'icon' : 'icon not', innerHTML: icons[is ? 'kept' : 'notKept'], title: t(title) });
  $('kept').dataset.title = title; $('kept').setAttribute('aria-label', t(title));
}
/// Shows everything in the language chosen. What was last said, in another, goes.
$('language').onclick = () => {
  asked?.end(false);
  translate(Object.keys(texts).find(other => other !== language));
  notice(''); showTheme(); showAssociation(); if (uploadedSetup) $('root-upload').textContent = t('storedSetup', { id: uploadedSetup.id }); showPackage(); showCatalog(); render(); view();
  showParams(); showConflicts(); showRoots(); showSchedule();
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
  if (opening) history.replaceState(null, '', '#prepare');
  if (unsaved) location.hash = 'prepare';
  view();
  if (unsaved) setupForm.scrollIntoView();
  look().finally(() => { opening = false; });
  if (usb) {
    addEventListener('click', () => navigator.storage?.persist?.(), { once: true });  // Firefox asks the person.
    showKept();
    navigator.serviceWorker?.register('./sw.js', { updateViaCache: 'none' }).catch(() => {});
    navigator.serviceWorker?.ready.then(showKept);
    usb.watch(() => { retryAt = 0; refresh(); });
    if (usb.lack) notice(noRootText(), true);
  }
  document.body.dataset.ready = '';
} catch (error) { notice(t('cannotOpen', { error: heardText(error.message) }), true); }
