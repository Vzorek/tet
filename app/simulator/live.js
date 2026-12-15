// The map screen's devices (docs/admin-internals.md): the state of every device of the root's session, named by the game build's
// names table, in the Devices sidebar, where classes are linked to them; and the playing field, a map of the setup's, where the organizer
// places static devices and the others are drawn beside the placed device they last met.
import { namesLimit } from './setups.js';

const simulated = globalThis.tetSimulator;
const $ = id => document.getElementById(id);
const onlineMs = 60000, newMs = 20000; // Heard within the one is here, joined within the other is new.
const imageBytes = 32768;    // The workspace keeps a background image of at most 32 KiB.

/// The line over the list, as the last read left it.
let status = { text: () => '', bad: false };
let workspace, refusedFor = '', labels = null, labelsFor = '', sessionFor = '', live = null, since = 0, polling = false;
// The names table of the session's game build, parsed; null when the workspace has none for it.
let table_ = null, tableFor = '';
// The map shown: its id, chosen by the organizer (docs/admin-internals.md).
let mapId = '';
const mapKey = 'bricks-live-map';
// The session's encounters the page read, oldest first, each [number, device, neighbor, kind, when it was read (0: from before the page looked)];
// and from them, per device, where it was last (docs/admin-internals.md), given the devices fixed as `placesFor`.
let encounters = [], places = new Map(), placesFor = '';
// Per device of the session, when the page first saw it; 0 if it was there already. Null until the session is read.
let joined = null;

/// What the root says of its devices (docs/admin-internals.md), as last read: those waiting for a class too, and the classes, places and
/// nicknames of all. Kept in the browser, to show what it was while the root is not connected.
let roster = null, rosterTurn = 0, rosterRefused = '';
const rosterKey = 'bricks-devices';
function keepRoster() { try { localStorage.setItem(rosterKey, JSON.stringify(roster)); } catch { /* not kept */ } }
/// When the game began to be made anew with other classes or cards, if it is: until the root has said what it has then, all stays as it was.
let renewed = 0;
export function renewing() { return Date.now() - renewed < 15000; }
/// What was printed on each device and its type, as it last said while this browser listened: that stays its name while it is off.
const labelsKey = 'bricks-labels';
let printed = new Map();
function rememberLabels() {
  let changed = false;
  for (const { id, name, type } of roster.list) {
    const was = printed.get(id) ?? ['', ''], now = [name || was[0], type || was[1]];
    if (now.join() !== was.join()) { printed.delete(id); printed.set(id, now); changed = true; }
  }
  if (changed) try { localStorage.setItem(labelsKey, JSON.stringify([...printed].slice(-500))); } catch { /* not kept */ }
}
const labelOf = id => said(id)?.name || printed.get(id)?.[0] || '';
/// The roster, unless it is of another game than the one on the root.
function known() { const o = workspace.observed(); return roster && (!o || renewing() || (o.session === roster.session && o.mac === roster.mac)) ? roster : null; }
function said(id) { return known()?.list.find(d => d.id === id); }

/// Whether the session on the root was never started, as the root's status says.
function neverStarted() {
  const o = workspace?.observed();
  return !!o?.loaded && !o.started;
}

/// Returns the function that reads the live view once, and tells whether it could.
export function initLive(context) {
  workspace = context;
  $('live-refresh').onclick = () => { refusedFor = ''; return poll(); };
  $('live-find').oninput = () => { still = false; list(); draw(); };
  $('map-image').onchange = uploadImage;
  $('map-image-remove').onclick = () => saveMap('none');
  $('map-choice').onchange = () => { choose($('map-choice').value); renderMap(); };
  $('map-new').onclick = async () => {
    const name = prompt(t('newMapQ'), t('playingField'));
    if (name) await saveMap('none', '', cut(name));
  };
  $('map-delete').onclick = async () => {
    const map = currentMap(), on = [...placed()];
    if (!map || !confirm(t(sharedMap() ? 'deleteSharedQ' : 'deleteMapQ', { name: map.name }))) return;
    if (on.length && workspace.observed() && !await tell('place', on.map(id => id + '.-').join('_'), on, { map: '' })) return;
    if (ownMap(map) && !await workspace.execute({ op: 'delete-map', revision: workspace.state().revision, id: map.id })) return;
    renderMap();
  };
  $('names-file').onchange = uploadNames;
  try { roster = JSON.parse(localStorage.getItem(rosterKey)); printed = new Map(JSON.parse(localStorage.getItem(labelsKey)) ?? []); } catch { /* none */ }
  initLinking(); initBoard(); restoreBoxes();
  setInterval(clearDots, 300);
  return poll;
}

let wasPreparing = false;
/// Called when the workspace changed: the maps, their placements and images come from it.
export function renderMap(quietly = false) {
  if (!workspace) return;
  if (wasPreparing !== workspace.preparing()) { wasPreparing = !wasPreparing; renaming?.end(false); mapId = ''; stopPlacing(); }
  const maps = allMaps();
  if (!maps.some(m => m.id === mapId)) mapId = remembered(maps);
  const choice = $('map-choice');
  choice.replaceChildren(...maps.map(m => { const o = document.createElement('option'); o.value = m.id; o.textContent = m.name; return o; }));
  choice.value = mapId;
  const map = currentMap();
  $('map-image-remove').disabled = !map?.image;
  $('map-delete').disabled = !map;
  $('map-shared').hidden = !sharedMap();
  // After the workspace call that rendered releases the page: reading the image is a workspace call too.
  setTimeout(() => showImage(map), 0);
  list(quietly); draw(quietly);
}

/// The workspace's maps, then those that the setup on the root places devices on and this workspace has no picture of: a map is known by
/// its name. A name in the setup is at most 32 bytes long.
function allMaps() {
  const own = workspace.state().maps || [], names = new Set((known()?.list ?? []).map(d => d.map).filter(name => name && !own.some(m => cut(m.name) === name)));
  return [...own, ...[...names].map(name => ({ id: ':' + name, name, image: null }))];
}
const ownMap = map => !map.id.startsWith(':');
/// A map's name as the root's notes keep it: its spaces one each, at most 32 bytes.
export function cut(text) { let out = [...text.replace(/\s+/g, ' ').trim()]; while (new TextEncoder().encode(out.join('')).length > 32) out.pop(); return out.join('').trim(); }
function currentMap() { return allMaps().find(m => m.id === mapId) ?? null; }
/// The map most of the setup's devices are on.
function setupMap(maps) {
  const on = new Map();
  for (const d of known()?.list ?? []) if (d.map) on.set(d.map, (on.get(d.map) ?? 0) + 1);
  const name = [...on].sort((a, b) => b[1] - a[1])[0]?.[0];
  return maps.find(m => cut(m.name) === name)?.id ?? '';
}

const stored = key => { try { return localStorage.getItem(key) ?? ''; } catch { return ''; } };
const gameMap = () => mapKey + ':' + labelsFor;
/// The map to show: the one chosen for this root's session or the one its setup places devices on, unless another is being set up; else the one last chosen at all, else the first.
function remembered(maps, preparing = workspace.preparing()) {
  for (const id of [...(preparing ? [] : [stored(gameMap()), setupMap(maps)]), stored(mapKey), setupMap(maps)]) if (maps.some(m => m.id === id)) return id;
  return maps[0]?.id ?? '';
}
/// Chooses a map for the game being set up. A running one keeps its own.
function choose(id) {
  mapId = id;
  try { localStorage.setItem(mapKey, id); if (labelsFor && workspace.observed()?.running !== '1') localStorage.setItem(gameMap(), id); } catch { /* not kept */ }
}
/// Whether the map being set up is the one the running game shows.
function sharedMap() { return workspace.preparing() && workspace.observed()?.running === '1' && !!mapId && remembered(allMaps(), false) === mapId; }

/// Why there is no root, and what to do about it.
export function noRootText() {
  const usb = workspace?.usb;
  return t(!usb ? globalThis.BricksDownloads ? 'noRootUsb' : 'noRoot' : usb.lack === 'secure' ? 'notSecure' : usb.lack ? 'noUsb' : 'plugIn');
}
/// One request to the root's service, or to the root itself at this computer's USB. An error's message is for the organizer; its `detail` is what the service said,
/// and `uncertain` that nothing is known of the root any more.
/// A request has two minutes if it may move a whole package or setup, else 20 s: longer than the service takes itself.
export async function askRoot(fields) {
  let response, result;
  const read = ['status', 'live', 'devices', 'params', 'shared', 'schedule', 'labels', 'catalog', 'session', 'inspect-package'].includes(fields.op), quick = ['status', 'live', 'devices', 'params', 'param', 'shared', 'share', 'conflict', 'blink', 'start', 'pause', 'provision', 'correct', 'schedule', 'next', 'skip', 'cancel', 'end'].includes(fields.op);
  const perhaps = read ? '' : ' ' + t('perhaps');
  try {
    response = await (workspace?.usb?.request ?? fetch)('/api/root', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded', 'X-Bricks-Admin': '1' }, body: new URLSearchParams(fields), signal: AbortSignal.timeout(quick ? 20000 : 120000) });
    result = await response.json();
  } catch (error) {
    throw Object.assign(new Error(t(workspace?.usb ? 'noAnswerUsb' : 'noAnswer') + perhaps), { detail: error.message, uncertain: true });
  }
  if (response.ok) return result;
  const detail = result.error || 'Root request failed';
  const refused = /^TET ERROR \w+: (.*)$/.exec(detail)?.[1];
  const usb = globalThis.BricksDownloads;
  const plain = refused && fields.op === 'create' && /\b(older|newer|newest)\b/.test(refused) ? t('olderSetup')
    : refused && !result.uncertain ? t('refused', { why: refused.split('; ').map(heardText).join('; ') })
    : result.uncertain ? t(workspace?.usb?.taken() ? 'portTaken' : usb ? 'unclearUsb' : 'unclear') + perhaps
    : /changed/.test(detail) ? t('rootChanged')
    : /No root console/.test(detail) ? noRootText()
    : /No session loaded/.test(detail) ? t('noGameLoaded')
    : heardText(detail);
  throw Object.assign(new Error(plain), { detail, uncertain: !!result.uncertain });
}

async function poll() {
  if (polling || workspace.busy()) return false;
  polling = true;
  try {
    const seen = await readLive();
    // Who waits for a class matters most while setting up; a running game is asked less often, as asking of a hundred devices takes a while.
    const o = workspace.observed(), changed = neverStarted() && roster?.seq !== o.seq;
    const due = !known() || changed || workspace.preparing() || ++rosterTurn % (known().list.length > 30 ? 6 : 2) === 0;
    return due && workspace.observed() && await readRoster() || seen;
  } finally { polling = false; }
}
async function readRoster() {
  const o = workspace.observed(), mark = workspace.mark(), first = !known();
  if (workspace.busy() || rosterRefused === o.session) return false;
  try {
    const result = await askRoot({ op: 'devices' });
    // Something was sent meanwhile.
    if (mark !== workspace.mark()) return false;
    roster = { ...result.devices, mac: result.observed.mac, session: result.observed.session, seq: result.observed.seq, at: Date.now() };
    rosterRefused = ''; renewed = 0; keepRoster(); rememberLabels(); settleUnsent(); workspace.observe(result.observed, mark, undefined, live ? trouble() : '');
    if (first) {
      // The game keeps the map it began with.
      mapId = remembered(allMaps());
      try { if (mapId && !stored(gameMap())) localStorage.setItem(gameMap(), mapId); } catch { /* not kept */ }
    }
    if (owed) settleOwed();
    renderMap(true);
    return true;
  } catch (error) {
    if (/unknown command/.test(error.detail)) { rosterRefused = o.session; list(); }
    if (error.uncertain) { workspace.observe(null, mark); workspace.notice(error.message, true, error.detail); }
    return false;
  }
}
async function readLive() {
  // A session whose root keeps no views is asked once; the status alone is read after that.
  if (refusedFor && refusedFor === workspace.observed()?.session) return false;
  const mark = workspace.mark();
  try {
    let result;
    try { result = await askRoot({ op: 'live', since }); }
    catch (error) {
      // A restarted root numbers its encounter log from 1 again.
      if (!/restarted/.test(error.detail)) throw error;
      since = 0; encounters = []; places.clear(); joined = null; result = await askRoot({ op: 'live', since });
    }
    const observed = result.observed;
    // Names belong to the session's game; encounters to the session, whose log a new session numbers from 1 again.
    const session = observed.mac + '/' + observed.session;
    if (session !== labelsFor) {
      labels = (await askRoot({ op: 'labels' })).labels; labelsFor = session;
    }
    if (labels.game !== tableFor || (!table_ && (workspace.state().names || []).includes(labels.game))) await loadNames(labels.game);
    if (session !== sessionFor) {
      sessionFor = session; if (!renewing()) joined = null; recallNicknames(session);
      const from = since;
      since = recall(session);
      if (since !== from) { result = await askRoot({ op: 'live', since }); }
    }
    // The root keeps only its newest encounters: some were dropped if the oldest kept is past the next one wanted.
    const missed = since > 0 && result.encounters.oldest > since + 1 ? result.encounters.oldest - since - 1 : 0;
    const last = live?.read; live = result; live.read = new Date(); markStopped(); refusedFor = ''; track(result.encounters, joined && last ? last.getTime() : 0); look(result.devices); since = result.encounters.newest; if (result.encounters.entries.length) remember();
    workspace.observe(observed, mark, labels.name, trouble());
    const hard = observed.error && observed.error !== 'none', auto = $('live-auto').checked;
    status = { bad: hard, text: () => [hard && t('stoppedBy', { error: errorText(observed.error) }), missed && t('missed', { n: missed }), !auto && t('readAt', { time: clock(live.read) }), !table_ && t('unnamed')].filter(Boolean).join(' ') };
    $('live-detail').textContent = t('liveIs', { mac: observed.mac, session: observed.session, name: labels.name, n: labels.revision, game: labels.game, time: clock(live.read) });
    renderMap(true);
    if (!workspace.preparing()) for (const key of closedKeys.splice(0)) if (deviceOf(key)) openBox(key, true);
    return true;
  } catch (error) {
    const none = /no full root's views/.test(error.detail);
    if (none) {
      const o = workspace.observed(), session = o ? o.mac + '/' + o.session : '';
      refusedFor = o?.session ?? ''; live = null;
      // A partial root keeps no views, but its session's devices keep the nicknames given them, a simulated game's names among them.
      if (o && session !== sessionFor) { sessionFor = session; recallNicknames(session); }
    }
    // A partial root is no fault: it says who joined, and the page says calmly that it keeps no more.
    status = { text: () => (none ? t('cannotWatch') : error.message), bad: !none, note: none };
    $('live-detail').textContent = (none ? t('cannotWatchWhy') + ' ' : '') + (error.detail ?? '');
    renderMap();
    if (error.uncertain) { workspace.observe(null, mark); workspace.notice(error.message, true, error.detail); }
    return false;
  }
}

/// Whether the root's live view says nothing of a device: it waits for a class, joins, or is only known from the setup.
const bare = device => !['root', 'member', 'guest'].includes(device.kind);
function heardLately(device, within = onlineMs) { return !['member', 'waiting'].includes(device.kind) || (device.heard !== null && device.heard < within); }
/// Whether a device is there, as far as anyone knows: one with nothing to record is quiet for that long.
function isThere(device) { return heardLately(device, fading[0][0]); }
/// The devices that need a look, shown in the bar; '' when none does.
function trouble() {
  const broken = live.devices.filter(d => d.broken).map(d => shortName(d.id));
  return broken.length > 1 ? t('brokenMany', { n: broken.length }) : broken[0] ?? '';
}
/// What the root warns of (`Node::warning`) in plain words, each a title and a detail. Not what the page shows elsewhere: devices that need a
/// look, and how much there is to decide.
export function warnings(text) {
  const kinds = [
    [/^device [0-9a-f]{12} is no longer |^conflicts: |^$/, () => null],
    [/^the timeline is full: (\d+)/, ([, n]) => [t('warnTimeline'), t('warnTimelineWhy', { n })]],
    [/^the root.s journal holds about (\d+) h .* expected (\d+) h/, ([, hours, expected]) => [t('warnRoom'), t('warnRoomWhy', { hours, expected })]],
    [/^invariant "(.*)" (threw|does not hold)(?:: device (.*))?$/s, ([, name, how, ids]) => [t(how === 'threw' ? 'warnThrew' : 'warnHold'),
      t('warnHoldWhy', { name: [name, ids?.replace(/ and (\d+) more$/, ', + $1').replace(/[0-9a-f]{12}/g, shortName)].filter(Boolean).join(': ') })]],
    [/^invariants not checked: (.*)/s, ([, why]) => [t('warnUnchecked'), t('warnUncheckedWhy', { why })]],
    [/(.*)/s, ([, all]) => [t('rootSays'), all]],
  ];
  return text.split(/; (?=the root.s journal |device [0-9a-f]{12} is |conflicts: |invariant "|invariants not checked: )/).flatMap(one => {
    const [kind, words] = kinds.find(([kind]) => kind.test(one)), said = words(kind.exec(one));
    return said ? [{ title: said[0], detail: said[1] }] : [];
  });
}
/// Opens the box of the first device that needs a look.
export function openTrouble() { const device = live?.devices.find(d => d.broken); workspace.showMap(); if (device) openBox(device.id, true); }
/// Notes when each device of the session was first seen.
function look(devices) {
  const first = !joined;
  joined ??= new Map();
  for (const d of devices) if (!joined.has(d.id)) joined.set(d.id, first ? 0 : Date.now());
}
const isNew = device => Date.now() - (joined?.get(device.id) || 0) < newMs;
/// How long ago something was, in the words of a glance.
export function ago(ms) { const s = Math.round(ms / 1000); return s < 90 ? `${s} s` : s < 5400 ? `${Math.round(s / 60)} min` : `${Math.round(s / 3600)} h`; }
/// Whether the devices last read are those of the session on the root.
function current() { const o = workspace.observed(); return !!live && (!o || renewing() || o.session === live.observed.session); }
/// The session's devices, then those the root knows of besides, then those the setup has values for that have not come.
function devices() {
  // A simulated game's players who carry no device, only cards, are shown as its devices are (docs/admin-internals.md).
  const seen = current() ? [...live.devices.filter(d => d.kind !== 'guest'), ...(simulated?.people?.() ?? [])] : [], named = new Map((known()?.list ?? []).filter(d => d.name).map(d => [d.name, d.id])), have = new Set(current() ? live.devices.map(d => d.id) : []);
  // A row that gives a name is the device that keeps it, once the root has heard one say so.
  const rows = workspace.planned().map(p => ({ ...p, id: p.id || named.get(p.name) || '' }));
  const others = (known()?.list ?? []).filter(d => !have.has(d.id)).map(d => ({ id: d.id, kind: d.state, class: d.class, type: d.type, heard: d.heard, name: '', values: rows.find(row => row.id === d.id)?.values ?? '', broken: false }));
  for (const d of others) have.add(d.id);
  return [...seen, ...others, ...rows.filter(p => !p.id || !have.has(p.id)).map(p => ({ ...p, kind: 'planned', key: p.id || 'name=' + p.name }))];
}
function keyOf(device) { return device.id || device.key; }
/// The organizer's own names for the session's devices, by address, kept in this browser only and for this session only: they win over those of the
/// setup, which are given while setting up.
const nicknamesKey = 'bricks-nicknames', nicknameLength = 24;
let nicknames = new Map();
function recallNicknames(session) {
  let kept;
  try {
    kept = JSON.parse(localStorage.getItem(nicknamesKey));
    if (kept && kept.session !== session) localStorage.removeItem(nicknamesKey);
  } catch { /* none */ }
  nicknames = new Map(kept?.session === session ? kept.names : []);
}
/// Edits a device's nickname where its name stands (`target`): Enter keeps it, Escape does not. How much more fits is beside it.
let renaming = null;
function nickname(device, target) {
  const set = workspace.preparing(), id = device.id, box = element('span', '', { className: 'renaming' }), left = element('small', '');
  const input = element('input', '', { value: (set ? said(id)?.nickname : nicknames.get(id)) ?? '', placeholder: properName(device), title: t(set ? 'nicknameSetupQ' : 'nicknameQ', { name: properName(device) }), spellcheck: false });
  input.setAttribute('aria-label', t('nickname'));
  const room = text => Math.min(nicknameLength - [...text].length, 32 - new TextEncoder().encode(text).length);
  const show = () => { while (room(input.value) < 0) input.value = [...input.value].slice(0, -1).join(''); left.textContent = t('left', { n: room(input.value) }); };
  const end = async keep => {
    if (renaming?.box !== box) return;
    renaming = null; box.replaceWith(target);
    if (keep) await rename(device, set, input.value);
    list(); draw(); heldAt((set ? 'pen ' : 'pick ') + id)?.focus({ preventScroll: true });
  };
  renaming?.end(false); renaming = { box, end };
  input.oninput = show; input.onblur = () => end(true);
  input.onkeydown = e => { if (e.key === 'Enter') { e.preventDefault(); return end(true); } if (e.key === 'Escape') { e.stopPropagation(); return end(false); } };
  box.append(input, left); target.replaceWith(box); show(); input.focus(); input.select?.();
  return input;
}
async function rename(device, set, typed) {
  const id = device.id, name = cut([...typed.replace(/\s+/g, ' ').trim()].slice(0, nicknameLength).join(''));
  if (name === ((set ? said(id)?.nickname : nicknames.get(id)) ?? '')) return;
  if (set && !await tell('nickname', `${id}.${hex(name)}`, [id], { nickname: name })) return;
  if (name && !set) nicknames.set(id, name); else nicknames.delete(id);
  try { localStorage.setItem(nicknamesKey, JSON.stringify({ session: sessionFor, names: [...nicknames] })); } catch { /* not kept */ }
}
/// What a device has on itself to tell it by, as far as the root knows: the `name` it keeps, such as the A printed on a box, and its own colour
/// and marking, as a card has them (docs/devices.md#colour-and-marking), each but its default 0; a row of the setup for such a name has it
/// before the device comes.
function markerOf(device) {
  const own = device.id ? said(device.id)?.marker : null;
  return { name: labelOf(device.id) || (!device.id && device.name) || '', ...(own?.colour && { colour: own.colour }), ...(own?.marking && { marking: own.marking }) };
}
/// A marker in words: its `name`, and a `colour` and `marking`, or else the end of a card's `uid`.
function markerText({ colour, name, marking, uid }) { return [name, colour != null && t('colourIs', { n: colour }), marking != null && t('markingIs', { n: marking })].filter(Boolean).join(', ') || uid?.slice(-4) || ''; }
/// The label it shows as; a card's in words, until it is known what its colours are called.
function badge(marker) { return element('bdi', markerText(marker), { className: 'marker', title: [t('marked', { name: markerText(marker) }), marker.uid].filter(Boolean).join(' · ') }); }
const nickOf = id => nicknames.get(id) || said(id)?.nickname || '';
function nameOf(device) { return nickOf(device.id) || properName(device); }
const typeOf = device => device.type || said(device.id)?.type || printed.get(device.id)?.[1] || '';
/// What is printed on it or its setup row gives, else its type, which stays the same whatever its class, and the end of its id. A card has no type.
function properName(device) {
  return labelOf(device.id) || (bare(device) && device.name) || `${typeOf(device) || className(device.class)} ${device.id.slice(-4)}`;
}
export function shortName(id) { const device = deviceOf(id); return nameOf(device || { id, kind: 'known', class: '' }); }
/// Not numbered ones, which say nothing at a glance: without a names file they are only in the device's box.
function valuesText(device, own = false) { return bare(device) ? device.values : table_ ? valuesOf(device, own) : ''; }
/// In a simulated game, a device whose game stopped by itself needs a look too, which the root does not know (docs/admin-internals.md).
function markStopped() {
  for (const device of live.devices) if (simulated?.stopped?.(device.id)) device.stopped = device.broken = true;
}
/// What is wrong with a device, if anything.
function stateOf(device) {
  if (device.broken) return t('needsLook');
  if (device.kind === 'waiting' && heardLately(device)) return t('waiting');
  if (device.kind === 'linked') return t('joining');
  if (bare(device) && device.kind !== 'waiting') return '';
  if (!heardLately(device)) return device.heard === null ? t('notHeard') : t('heardAgo', { ago: ago(device.heard) });
  return '';
}
function classOf(device) {
  return (device.kind === 'waiting' ? 'waits' : bare(device) ? 'absent' : heardLately(device) ? 'online' : 'offline') +
    (device.broken ? ' broken' : '') + (boxes.get(keyOf(device))?.pinned ? ' chosen' : '');
}
/// Whether a device matches what is typed in Find: its id, name, class or values.
function found(device) {
  const guest = guestOf(device), typed = $('live-find').value.trim().toLowerCase();
  return [device, ...(guest ? [cardOf(guest)] : [])].some(device => `${keyOf(device)} ${nameOf(device)} ${properName(device)} ${markerText(markerOf(device))} ${className(device.class)} ${valuesText(device)}`.toLowerCase().includes(typed));
}

function placed() { return new Set(placements().map(p => p.device)); }

/// Reads the workspace's names table for `game`, if it has one, and parses it: per class, each value's name and labels
/// by the field code the root describes it with, which are params, and its events' names by their code; `shared` has those of the game's shared values
/// (docs/compiler.md).
async function loadNames(game) {
  tableFor = game; table_ = null;
  if (!(workspace.state().names || []).includes(game)) return;
  const result = await workspace.read({ op: 'names', game });
  if (result?.artifact) table_ = parseNames(result.artifact);
}

export function parseNames(text) {
  const classes = Object.assign(new Map(), { shared: new Map() });
  const of = index => { if (!classes.has(index)) classes.set(index, { names: new Map(), labels: new Map(), events: new Map(), params: new Set() }); return classes.get(index); };
  for (const line of text.split('\n').slice(1)) {
    const words = line.replace(/\r$/, '').split(' ');
    if (words[0] === 'value') of(Number(words[1])).names.set(Number(words[2]), words[3]);
    if (words[0] === 'param') of(Number(words[1])).params.add(Number(words[2]));
    if (words[0] === 'event') of(Number(words[1])).events.set(Number(words[2]), words[3]);
    if (words[0] === 'shared') classes.shared.set(Number(words[1]), words[2]);
    if (words[0] === 'label') {
      const labels = of(Number(words[1])).labels;
      if (!labels.has(Number(words[2]))) labels.set(Number(words[2]), new Map());
      labels.get(Number(words[2])).set(words[3], words.slice(4).join(' '));
    }
  }
  return classes;
}

/// A shared value and an event of a class, in words where the names table has them; its words stand apart by `_`.
export function sharedName(slot) { return table_?.shared.get(slot)?.replace(/_/g, ' ') ?? t('sharedN', { n: slot }); }
export function eventName(index, code) { return table_?.get(index)?.events.get(code)?.replace(/_/g, ' ') ?? t('eventN', { n: code }); }

/// Keeps a game's names table in the workspace, in place of the oldest once it has eight, and shows the values by it.
export async function saveNames(names) {
  const result = await workspace.execute({ op: 'save-names', revision: workspace.state().revision, names, ...(labels?.game && { playing: labels.game }) }, true);
  if (result) tableFor = '';
  return result;
}
async function uploadNames() {
  const file = $('names-file').files[0];
  $('names-file').value = '';
  if (!file) return;
  if (file.size > namesLimit) { workspace.notice(t('namesSize'), true); return; }
  if (await saveNames(await file.text())) { workspace.notice(t('namesSaved')); if (live) { await loadNames(labels.game); list(); } }
}

/// Follows the devices through newly read encounters.
function track(read, at) {
  rememberPins(placed());
  for (const e of read.entries) { encounters.push([e.number, e.device, e.neighbor, e.kind, at]); meet(placed(), encounters.at(-1)); }
  encounters.splice(0, encounters.length - 1500);
}
/// What one encounter tells of where its devices are. `by` of a place holds the fixed devices it is still with, and since when; a device
/// that is with none was last seen by its `anchor`.
function meet(fixed, [number, device, neighbor, kind, at]) {
  for (const [one, pin] of [[device, neighbor], [neighbor, device]]) {
    if (fixed.has(one) || !fixed.has(pin)) continue;
    const by = new Map(places.get(one)?.by);
    by.delete(pin);
    if (kind === 'enter') by.set(pin, at);
    const still = [...by].at(-1);
    places.set(one, { anchor: still?.[0] ?? pin, at: still?.[1] ?? at, number, by: [...by] });
  }
  // Two that move are in one place: where the one seen last was, unless the other is still with a pinned one.
  if (fixed.has(device) || fixed.has(neighbor) || kind === 'leave') return;
  for (const [one, other] of [[device, neighbor], [neighbor, device]]) {
    const own = places.get(one), from = places.get(other);
    if (!from || own?.by.length) continue;
    const seen = from.by.length ? { at, number } : from;
    if (!own || seen.number > own.number) places.set(one, { anchor: from.anchor, at: seen.at, number: seen.number, by: [] });
  }
}
/// When other devices are pinned than before, works the places out anew. What only forgotten encounters told is kept.
function rememberPins(fixed) {
  const key = [...fixed].sort().join();
  if (key === placesFor) return;
  const old = places;
  places = new Map(); placesFor = key;
  for (const e of encounters) meet(fixed, e);
  for (const [id, was] of old) if (!places.has(id) && fixed.has(was.anchor)) places.set(id, { ...was, by: was.by.filter(([pin]) => fixed.has(pin)) });
}

/// Keeps who met whom for a reload or another tab, as the root tells only the newest encounters.
const placesKey = 'bricks-places';
function remember() {
  try { localStorage.setItem(placesKey, JSON.stringify({ session: sessionFor, since, encounters, places: [...places], placesFor })); } catch { /* not kept */ }
}
/// What was kept of `session`'s encounters, and nothing of another's. Returns the number of the newest.
function recall(session) {
  let kept;
  try { kept = JSON.parse(localStorage.getItem(placesKey)); } catch { /* none */ }
  if (kept?.session !== session) kept = { since: 0, encounters: [], places: [], placesFor: '' };
  encounters = kept.encounters; places = new Map(kept.places); placesFor = kept.placesFor;
  return kept.since;
}
/// Where a device that moves is, or was last seen; null if the page does not know.
function whereabouts(device, fixed) {
  rememberPins(fixed);
  const there = places.get(device.id);
  if (!there) return null;
  if (!there.by.length || heardLately(device)) return { anchor: there.anchor, at: there.at, together: !!there.by.length };
  // A device switched off never says that it leaves.
  return { anchor: there.anchor, at: device.heard === null ? 0 : live.read.getTime() - device.heard, together: false };
}
/// How plainly what is so many milliseconds old shows, the same everywhere.
const fading = [[300000, 1], [360000, 0.75], [600000, 0.5], [900000, 0.3], [Infinity, 0.15]];  // A silent device still says so every 3 to 4 minutes (docs/radio.md).
function fade(age) { return fading.find(([under]) => age < under || under === Infinity)[1]; }
/// How long ago the root heard a device, as far as the page knows.
function heardAge(device) { return bare(device) ? 0 : device.heard === null && device.kind === 'member' ? Infinity : (device.kind === 'member' ? device.heard : 0) + (Date.now() - live.read); }
/// Where a device is and how that is known, for its box.
function whereText(device) {
  const fixed = placed();
  if (fixed.has(device.id)) return '';
  if (bare(device) || device.kind === 'root') return '';
  const there = whereabouts(device, fixed);
  if (!there) return fixed.size ? t('placeUnknown') : '';
  const since = there.at ? ago(Date.now() - there.at) : '';
  return t(there.together ? since ? 'withSince' : 'withOne' : since ? 'lastSeen' : 'lastSeenOnce', { name: shortName(there.anchor), since });
}

/// The name of a class: by its index, or as a setup's row gives it, if it does.
function className(index) { return typeof index === 'string' ? index || t('device') : labels?.classes[index]?.name ?? t('classN', { n: index }); }

/// Per value index, its name and its labels (value → label), from the build's names table by the code the root
/// described the field or component with; `field N` or `lvar CODE:SLOT` without a table.
function names(device) {
  const described = live.classes[device.class] || { fields: [], components: [] };
  const named = table_?.get(device.class);
  const out = described.fields.map((f, i) => ({ name: named?.names.get(f.code) ?? t('fieldN', { n: i }), labels: named?.labels.get(f.code) }));
  for (const c of described.components) {
    // A slot is an entry of a `keyed` or `indexed` value of the game, which labels name if its names are fixed.
    const entries = named?.labels.get(c.code);
    const slot = entries?.get(String(c.slot)) ?? String(c.slot);
    const name = named?.names.get(c.code);
    out.push({ name: name ? (entries || c.slot ? `${name}[${slot}]` : name) : `lvar ${c.code}${c.slot ? ':' + c.slot : ''}` });
  }
  return out;
}

/// A labelled value by its label; a value past 32 bits can only be a device id field's 6-byte id, shown as the 12 hex
/// digits ids are written in.
function shown(value, labels) {
  if (labels?.has(value)) return labels.get(value);
  return BigInt(value) > 0xffffffffn ? BigInt(value).toString(16).padStart(12, '0') : value;
}

/// Whether a value is a parameter, by the names table: set before the game, or by the organizer, and not by play.
function isParameter(device, i) { return !!table_?.get(device.class)?.params.has(live.classes[device.class]?.fields[i]?.code); }
/// Whether all the devices of a class, where there are several, have the same value, so that it tells nothing of this one.
function isCommon(device, i) {
  const all = live.devices.filter(d => d.class === device.class);
  return all.length > 1 && all.every(d => d.values[i] === device.values[i]);
}

/// What play has made of a device; `own`: only what tells it from the others of its class.
function valuesOf(device, own) {
  const fieldNames = names(device);
  return device.values.map((value, i) => {
    if (isParameter(device, i) || (own && isCommon(device, i))) return '';
    const { name, labels } = fieldNames[i] ?? { name: t('valueN', { n: i }) };
    return `${name}=${shown(value, labels)}`;
  }).filter(Boolean).join('  ');
}

/// The devices hidden on the map.
const hidden = new Set();
const svg = path => `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="${path}"/></svg>`;
/// One set of icons, drawn alike (24 by 24, lines of one width).
export const icons = {
  list: svg('M4 6h16M4 12h16M4 18h16'), laptop: svg('M4 5h16v11H4zM2 19h20'), menu: svg('M5 4h14v16H5zM14 4v16'), close: svg('M6 6l12 12M18 6L6 18'), plus: svg('M12 5v14M5 12h14'), minus: svg('M5 12h14'), home: svg('M4 11l8-7 8 7M6 10v10h12V10'),
  bell: svg('M6 17v-6a6 6 0 0112 0v6l2 2H4zM10 22h4'), help: svg('M9 9a3 3 0 116 0c0 2-3 2.5-3 4.500M12 17.500v.5M12 2a10 10 0 100 20 10 10 0 000-20'), more: svg('M5 12h.1M12 12h.1M19 12h.1'), plug: svg('M9 3v5M15 3v5M6 8h12v3a6 6 0 01-12 0zM12 17v4'), tick: svg('M5 13l4 4L19 7'), ready: svg('M6 21V4h12l-3 4 3 4H6'), restart: svg('M6 5v14M19 5L9 12l10 7z'), upload: svg('M12 16V4M7 9l5-5 5 5M4 20h16'),
  play: svg('M7 4l13 8-13 8z'), provision: svg('M3 6h12v12H3zM6 10h6M6 14h3M14 18l6-6 2 2-6 6h-2z'), pause: svg('M8 5v14M16 5v14'), again: svg('M4 12a8 8 0 108-8H6M10 8L6 4l4-4'), wrench: svg('M14 7a4 4 0 015-5l-2 3 2 2 3-2a4 4 0 01-5 5L8 19a2 2 0 01-3-3z'), pen: svg('M4 20l1-5L16 4l4 4L9 19zM13 7l4 4'),
  flasher: svg('M7 7h10v10H7zM10 3v4M14 3v4M10 17v4M14 17v4M3 10h4M3 14h4M17 10h4M17 14h4M12 9.500v4M10.500 12l1.500 1.500 1.500-1.500'),
  kept: svg('M7 19h10a4 4 0 000-8 6 6 0 00-11.500-1A4.500 4.500 0 007 19zM9 14l2 2 4-4'), notKept: svg('M7 19h10a4 4 0 000-8 6 6 0 00-11.500-1A4.500 4.500 0 007 19zM4 4l16 16'),
  copy: svg('M9 9h11v11H9zM15 9V4H4v11h5'), bundle: svg('M3 7l9-4 9 4v10l-9 4-9-4zM3 7l9 4 9-4M12 11v10'), save: svg('M12 4v12M7 11l5 5 5-5M4 20h16'), file: svg('M6 3h8l5 5v13H6zM14 3v5h5M12 18v-6M9.500 14.500L12 12l2.500 2.500'), tag: svg('M3 12V4h8l9 9-8 8zM7.500 8h.1'), bin: svg('M4 7h16M9 7V4h6v3M6 7l1 13h10l1-13'),
  picture: svg('M3 5h18v14H3zM3 16l5-5 4 4 3-3 6 5M15 9h.1'), noPicture: svg('M3 5h18v14H3zM4 3l16 18'),
  sun: svg('M12 8a4 4 0 100 8 4 4 0 000-8M12 2v2M12 20v2M2 12h2M20 12h2M5 5l1.4 1.4M17.6 17.6L19 19M5 19l1.4-1.4M17.6 6.4L19 5'), moon: svg('M20 14A8 8 0 1110 4a7 7 0 0010 10z'), half: svg('M12 3a9 9 0 100 18 9 9 0 000-18M12 3v18M12 7h7M12 11h9M12 15h8'),
  mark: svg('M12 21s-7-6.500-7-12a7 7 0 0114 0c0 5.500-7 12-7 12zM12 6.500a2.500 2.500 0 100 5 2.500 2.500 0 000-5'),
  next: svg('M5 5l9 7-9 7zM18 5v14'), timer: svg('M12 9v4l3 2M9 2h6M12 5a8 8 0 100 16 8 8 0 000-16'), skip: svg('M4 12h12M12 7l5 5-5 5M20 5v14'),
  hourglass: svg('M6 3h12M6 21h12M7 3c0 6 10 6 10 9s-10 3-10 9M17 3c0 6-10 6-10 9s10 3 10 9'), send: svg('M3 11l18-8-8 18-2-8z'),
  blink: svg('M9 18h6M10 21h4M8 14a6 6 0 118 0c-1 1-1 2-1 4H9c0-2 0-3-1-4z'), eye: svg('M2 12s4-7 10-7 10 7 10 7-4 7-10 7S2 12 2 12zM12 9a3 3 0 100 6 3 3 0 000-6'), shut: svg('M2 12s4-7 10-7 10 7 10 7-4 7-10 7S2 12 2 12zM4 20L20 4'),
};
/// Map icons (docs/admin.md#map-icons): the fixed set, filled shapes of one colour, each with the key of its name; and the team colours offered.
export const mapIcons = {
  flag: ['iconFlag', 'M5 2h2v20H5zM7 3h12l-3 4.500 3 4.500H7z'], star: ['iconStar', 'M12 2l2.900 6.600 7.100.700-5.400 4.700 1.600 7L12 17.300 5.800 21l1.600-7L2 9.300l7.100-.700z'],
  house: ['iconHouse', 'M12 3l9 8h-3v10H6V11H3z'], tree: ['iconTree', 'M12 2l7 10h-3l4 6h-7v4h-2v-4H4l4-6H5z'],
  cross: ['iconCross', 'M9 3h6v6h6v6h-6v6H9v-6H3V9h6z'], circle: ['iconCircle', 'M12 3a9 9 0 100 18 9 9 0 000-18z'],
  triangle: ['iconTriangle', 'M12 3l10 18H2z'], square: ['iconSquare', 'M4 4h16v16H4z'], diamond: ['iconDiamond', 'M12 2l9 10-9 10-9-10z'],
  heart: ['iconHeart', 'M12 21L3.500 12.500a4.800 4.800 0 018.500-6 4.800 4.800 0 018.500 6z'], skull: ['iconSkull', 'M12 2a8 8 0 00-8 8c0 3 1.500 5 3 6v5h10v-5c1.500-1 3-3 3-6a8 8 0 00-8-8zM8.500 9a2 2 0 100 4 2 2 0 000-4zm7 0a2 2 0 100 4 2 2 0 000-4z'],
  shield: ['iconShield', 'M12 2l8 3v6c0 5-3.500 9-8 11-4.500-2-8-6-8-11V5z'], key: ['iconKey', 'M8 4a5 5 0 100 10A5 5 0 008 4zm0 3a2 2 0 110 4 2 2 0 010-4zM13 10h9v3h-2v3h-3v-3h-4z'],
  eye: ['iconEye', 'M1 12s4-7 11-7 11 7 11 7-4 7-11 7S1 12 1 12zm11-3.500a3.500 3.500 0 100 7 3.500 3.500 0 000-7z'], bolt: ['iconBolt', 'M14 2L4 14h7l-2 8 10-12h-7z'],
  crown: ['iconCrown', 'M2 7l5.500 4L12 4l4.500 7L22 7l-2 12H4z'],
};
export const iconColours = [['#d0312d', 'colourRed'], ['#1f5fbf', 'colourBlue'], ['#2e8b3a', 'colourGreen'], ['#e6b800', 'colourYellow'], ['#e67e22', 'colourOrange'], ['#7b3fa0', 'colourPurple'], ['#222222', 'colourBlack'], ['#ffffff', 'colourWhite']];
/// A map icon, in `colour`.
function iconSvg(icon, colour) { return `<svg class="mark" viewBox="0 0 24 24" aria-hidden="true" style="color:${colour}"><path d="${mapIcons[icon][1]}"/></svg>`; }
/// The workspace's map icons as rows of `MAC ICON #RRGGBB`, by device; and back, ordered by MAC.
export function parseIcons(text) {
  return new Map((text || '').split('\n').map(line => line.trim().split(/\s+/)).filter(words => words.length === 3 && Object.hasOwn(mapIcons, words[1])).map(([id, icon, colour]) => [id, { icon, colour }]));
}
export function iconsText(marks) { return [...marks].sort(([a], [b]) => a < b ? -1 : 1).map(([id, { icon, colour }]) => `${id} ${icon} ${colour}`).join('\n'); }
/// The map icons of the setup that the map shows, by device.
let marksText = null, marksMap = new Map();
function marks() { const text = workspace.iconSetup?.()?.icons ?? ''; if (text !== marksText) { marksText = text; marksMap = parseIcons(text); } return marksMap; }
function element(tag, text, props = {}) { return Object.assign(document.createElement(tag), { textContent: text, ...props }); }

/// The groups of the list that are folded, by name.
const folded = new Set([':absent']), foldedHere = new Set();
/// Whether rows keep their places: while the pointer is on the list, or somebody works in it, so that nothing moves away under their hand. It settles when
/// they leave or press a filter. `order` is how the rows stood last.
let still = false, order = { set: null, groups: [] };
function settle() { if (still) { still = false; list(true); } }
/// The Devices sidebar, also where devices are placed: the ones that need a look, then everyone by class, those not heard from lowest.
/// `quietly`: not because of anything the organizer did; a drop-down they have opened is then left alone.
function list(quietly = false) {
  if (renaming) return;
  if (quietly && (Date.now() - picking < 20000 || guestForm?.contains(document.activeElement))) return;
  const body = $('live-devices'), held = document.activeElement?.dataset?.at, o = workspace.observed();
  // What was last read stays, plainly marked, when the root is lost.
  // Who is there: of a full root's live view, its members; of a partial root, which keeps none, those its roster says joined.
  const set = workspace.preparing(), shown = devices(), here = shown.filter(d => d.kind === 'member' || (d.kind === 'joined' && d.id !== o?.mac)), lost = !!live && !o;
  $('live-status').textContent = lost ? t('asItWas', { time: clock(live.read) }) : status.bad || status.note || current() ? (current() && Date.now() - live.read > 15000 ? t('readAt', { time: clock(live.read) }) + ' ' : '') + status.text() : '';
  $('live-status').className = status.bad ? 'error' : status.note && !set ? 'hint note' : 'hint';
  $('live-status').title = status.note && !set ? t('cannotWatchWhy') : '';
  if (set) {
    $('live-status').textContent = !o && known() ? t('lastRead', { time: clock(new Date(roster.at)) }) : !o || !known() ? t(o && rosterRefused === o.session ? 'cannotLink' : 'needsGame') : t('dragHint');
    $('live-status').className = 'hint';
    showLinking(shown);
  }
  const groups = new Map(), low = d => isThere(d) ? 0 : 1;
  const late = d => !set && isNew(d) && heardLately(d), groupOf = d => d.broken ? ':broken' : late(d) ? ':new' : d.kind === 'waiting' ? ':waiting' : ['planned', 'known'].includes(d.kind) ? ':absent' : className(d.class), titles = { ':broken': t('needsLook'), ':waiting': t('waiting'), ':absent': t('notHereYet'), ':new': t('new') };
  const rank = d => d.broken ? 0 : late(d) ? 0.5 : d.kind === 'waiting' ? 1 : ['planned', 'known'].includes(d.kind) ? 4 : d.kind === 'root' ? 3 : 2;
  const left = new Map(shown.filter(found).map(d => [keyOf(d), d]));
  // Where the rows stand still, each keeps its place, whatever its class is now; who is new goes to the end.
  if (still && order.set === set) {
    for (const [name, keys] of order.groups) {
      const members = keys.map(key => left.get(key)).filter(Boolean);
      for (const key of keys) left.delete(key);
      if (members.length) groups.set(name, members);
    }
  }
  const kept = groups.size > 0, coming = [...left.values()].filter(d => !set || !unlinked || classless(d));
  if (kept) { if (coming.length) groups.set(':new', [...(groups.get(':new') ?? []), ...coming]); }
  else for (const d of coming.sort((a, b) => rank(a) - rank(b) || groupOf(a).localeCompare(groupOf(b)) || low(a) - low(b))) {
    if (!groups.has(groupOf(d))) groups.set(groupOf(d), []);
    groups.get(groupOf(d)).push(d);
  }
  if (!kept) order = { set, groups: [...groups].map(([name, members]) => [name, members.map(keyOf)]) };
  const down = $('devices').scrollTop;
  body.replaceChildren();
  // Of the cards in the setup and those the game on the root was made with, the ones that are not in both did not get through, or not yet.
  const cards = set ? workspace.cards() ?? [] : [], sent = set && !renewing() && workspace.sentCards() || cards;
  const inSetup = cards.map(text => [text, sent.includes(text) ? '' : 'notSent']), stillIn = sent.filter(text => !cards.includes(text)).map(text => [text, 'stillIn']);
  $('devices').classList.toggle('renewing', renewing());
  if (cards.length || stillIn.length || (set && guestForm)) {
    body.append(element('li', `${t('guests')} · ${cards.length}`, { className: 'group guests' }), ...(guestForm ? [guestForm] : []), ...[...inSetup, ...stillIn].map(([text, unsent], at) => cardRow(text, at, cards, unsent)));
  }
  for (const [name, members] of groups) {
    const open = !(set ? foldedHere : folded).has(name) || !!$('live-find').value.trim(), item = element('li', '', { className: 'group' });
    const title = element('button', `${titles[name] ?? name} · ${members.length}`, { className: 'plain', onclick: () => { const all = set ? foldedHere : folded; if (!all.delete(name)) all.add(name); list(); } });
    title.dataset.at = 'group ' + name; title.setAttribute('aria-expanded', open); item.append(title);
    body.append(item, ...(open ? members.flatMap(device => { const guest = guestOf(device); return guest ? [listRow(device), guestRow(guest, set)] : [listRow(device)]; }) : []));
  }
  // Wanting to know how to join comes before there is anyone.
  const typed = $('live-find').value.trim(), run = !!o?.loaded;
  if (typed && !groups.size) body.append(element('li', t('nobodyMatches', { typed }), { className: 'empty' }));
  else if (set && !shown.length) { if (known()) body.append(element('li', t('nobodyYetSetting'), { className: 'empty' })); }
  else if (set && shown.length) { /* There are the setup's rows. */ }
  else if (run && !current() && !status.bad && !status.note) body.prepend(element('li', t('reading'), { className: 'empty' }));
  else if (!here.length && o && !status.bad) body.prepend(element('li', t(run ? 'switchOn' : 'nobodyYet'), { className: 'empty', title: t('switchOnTitle') }));
  if (set) { $('live-count').textContent = shown.filter(d => d.kind !== 'root').length; $('live-count').title = ''; }
  else { const heard = here.filter(isThere).length;
  $('live-count').textContent = heard < here.length ? `${heard}/${here.length}` : here.length;
  $('live-count').title = heard < here.length ? t('heardOf', { n: heard, all: here.length }) : t('allHeard'); }
  $('add-guest').title = t(set && cardsLocked() ? cardsLocked() : 'addGuest'); $('add-guest').setAttribute('aria-disabled', !!cardsLocked());
  if (held) heldAt(held)?.focus({ preventScroll: true });
  $('devices').scrollTop = down;
}
/// A device's name in its row, its marker before it like a label; only that where it is the name.
function nameCell(device) {
  const marker = markerText(markerOf(device)), name = nameOf(device), item = element('strong', !marker ? name : name === marker ? '' : ' ' + name, { title: name });
  if (marker) item.prepend(badge(markerOf(device)));
  return item;
}
/// The card on a device's reader, as long as the root says so, under its row; one without a class is no less at home there, as it gets that as the
/// game begins.
const guestMs = 150000, guestEveryMs = 60000;  // Its host says so again every minute, and the root forgets it after this (docs/sessions.md).
function guestOf(device) {
  const guest = said(device.id)?.guest, age = guest ? guest.seen + Date.now() - roster.at : 0;
  return guest && age < guestMs ? { ...guest, age } : null;
}
/// The card as a device: what the session says of it, by its id, or else what its host does.
function cardOf(guest) { return current() && live.devices.find(d => d.id === guest.id) || { ...guest, kind: 'laid', heard: null, name: '', values: '', broken: false }; }
/// What has a box of that key: a device of the list, or a card, which is in no list but under its host.
function deviceOf(key) {
  const guest = () => known()?.list.map(guestOf).find(guest => guest?.id === key);
  return devices().find(d => keyOf(d) === key) ?? (current() && live.devices.find(d => d.id === key)) ?? (guest() && cardOf(guest()));
}
function guestRow(guest, set) {
  const row = element('li', '', { className: 'guest' }), line = element(set ? 'div' : 'button', '', set ? {} : { className: 'plain pick' }), device = cardOf(guest);
  line.append(badge({ ...guest, uid: guest.id }), element('span', set ? guest.class : nickOf(guest.id) || (device.class === '' ? '' : className(device.class))));
  line.style.opacity = device.broken ? 1 : fade(guest.age - 2 * guestEveryMs + fading[0][0]);
  if (!set) {
    line.append(element('small', [device.broken && t('needsLook'), valuesText(device, true)].filter(Boolean).join(' · ')));
    line.dataset.at = 'pick ' + guest.id; line.setAttribute('aria-label', [nameOf(device), markerText({ ...guest, uid: guest.id })].join(', ')); line.onclick = () => { workspace.showMap(); openBox(guest.id, true); };
    peek(line, guest.id); row.classList.toggle('broken', device.broken);
  }
  row.append(line); return row;
}
/// The guests the setup gives a class, each a card row: `uid=…`, or `colour=` and `marking=`, then the class and perhaps values.
function cardRow(text, at, all, unsent) {
  const words = text.trim().split(/\s+/), is = key => words.find(word => word.toLowerCase().startsWith(key + '='))?.slice(key.length + 1);
  const rest = words.filter(word => !/^(uid|colour|marking)=/i.test(word)), row = element('li', '', { className: 'card' }), line = element('div', '', { className: 'set' });
  const name = element('strong', ' ' + (rest[0] ?? '')), what = element('div', '', { className: 'pick' });
  name.prepend(badge({ colour: is('colour'), marking: is('marking'), uid: is('uid') })); what.append(name, element('small', [rest.slice(1).join('  '), unsent && t(unsent)].filter(Boolean).join(' · ')));
  if (unsent) { row.classList.add('unsent'); line.append(again(() => changeCards(workspace.cards()), 'card ' + at, cardsLocked())); }
  const bin = rowIcon('close', t('guestRemove'), () => changeCards(all.filter((_, i) => i !== at)), 'guest ' + at), why = cardsLocked();
  if (why) { bin.disabled = true; bin.dataset.locked = ''; bin.title = t(why); } else { bin.disabled = false; delete bin.dataset.locked; }
  line.prepend(what); if (unsent !== 'stillIn') line.append(bin); row.append(line); return row;
}
/// What sends again what did not get through.
function again(act, at, why = '', what = '') {
  const item = rowIcon('again', t('sendAgain') + (what && ': ' + what), act, 'again ' + at);
  if (why) { item.disabled = true; item.dataset.locked = ''; item.title = t(why); }
  return item;
}
/// What this page could not tell the root of a device, its nickname or place, by those words; and the cards it tried, with those before. It is
/// marked, to be sent again, and given up some time after the root was read without it.
const unsent = new Map(), giveUpMs = 60000;
let cardsTried = null;
function settleUnsent() {
  for (const [key, its] of unsent) {
    const there = said(its.id) ?? {};
    if (Object.entries(its.change).every(([name, value]) => (there[name] ?? '') === value) || Date.now() - (its.read ??= Date.now()) > giveUpMs) unsent.delete(key);
  }
  if (!cardsTried) return;
  const same = (a, b) => a?.join('\n') === b?.join('\n'), { lines, former } = cardsTried, now = workspace.cards();
  if (!same(now, lines) || same(now, workspace.sentCards())) cardsTried = null;
  else if (Date.now() - (cardsTried.read ??= Date.now()) > giveUpMs) { cardsTried = null; workspace.putBackCards(former); }
}
const unsentOf = id => [...unsent].filter(([, its]) => its.id === id);
/// Why guests cannot be added or removed now, if they cannot.
function cardsLocked() { return !workspace.cards() ? 'needsGame' : workspace.observed() && (!known() || roster.started) ? 'guestsLocked' : ''; }
/// Puts other guests in the setup, after a fresh look whether the game has started: it is loaded anew with them.
async function changeCards(lines) {
  if (workspace.observed() && (!await readRoster() || cardsLocked())) { workspace.notice(t('changedMeanwhile'), true); return false; }
  const former = workspace.cards() ?? [];
  if (workspace.observed()) renewed = Date.now();
  const done = await workspace.saveCards(lines, workspace.observed() ? roster.started : undefined);
  renewed = done && renewed ? Date.now() : 0;
  cardsTried = done || former.join() === lines.join() ? null : { lines, former };
  await poll(); list();
  return done;
}
/// The row a guest is added in: its colour and marking, or its UID, and its class of those the game has for guests.
let guestForm = null;
function addGuest() {
  const classes = (labels?.classes ?? []).filter(c => c.guest).map(c => c.name);
  if (guestForm) { guestForm = null; list(); return; }
  if (cardsLocked() || !classes.length) { workspace.notice(t(cardsLocked() || 'noGuests')); return; }
  const form = element('form', '', { className: 'add' }), field = (name, props) => { const item = element('input', '', { name, title: t(name), placeholder: t(name), ...props }); item.setAttribute('aria-label', t(name)); return item; };
  const numberField = (name, max) => {
    const item = field(name, { inputMode: 'numeric', title: t('cardNumber', { name: t(name), max }) });
    item.oninput = () => { item.setCustomValidity?.(/^\d*$/.test(item.value) && Number(item.value) <= max ? '' : t('cardNumber', { name: t(name), max })); item.reportValidity?.(); };
    return item;
  };
  const colour = numberField('colour', 255), marking = numberField('marking', 65535), uid = field('cardId', { pattern: '[0-9A-Fa-f]{12}', maxLength: 12, spellcheck: false });
  const choice = element('select', ''); choice.setAttribute('aria-label', t('guestClass')); choice.append(...classes.map(name => element('option', name, { value: name })));
  choice.value = classes[0];
  // It is told by its UID, or else by what its label says.
  form.oninput = () => { colour.disabled = marking.disabled = !!uid.value; uid.disabled = !!(colour.value || marking.value); };
  form.onsubmit = async e => {
    e.preventDefault();
    const by = uid.value ? [`uid=${uid.value.toLowerCase()}`] : [colour.value && `colour=${colour.value}`, marking.value && `marking=${marking.value}`].filter(Boolean);
    if (!by.length) { colour.focus(); return; }
    const all = workspace.cards() ?? [], row = [...by, choice.value].join(' ');
    guestForm = null;
    await changeCards([...all, row]);
  };
  form.onkeydown = e => { if (e.key === 'Escape') { guestForm = null; list(); } };
  form.append(colour, marking, uid, choice, element('button', '', { type: 'submit', className: 'icon', innerHTML: icons.plus, title: t('addGuest') }));
  guestForm = element('li', ''); guestForm.append(form); list();
  guestForm.scrollIntoView({ block: 'nearest' }); colour.focus();
}
function listRow(device) {
  const set = workspace.preparing(), there = set && placed().has(device.id);
  const key = keyOf(device), row = element('li', '', { className: classOf(device) }), line = element('div', '');
  const pick = element('button', '', { className: 'plain pick', onclick: () => { workspace.showMap(); if (!set) openBox(key, true); else if (device.id) startPlacing(device); } });
  pick.dataset.at = 'pick ' + key; pick.append(element('i', ''), nameCell(device), element('small', set ? [...unsentOf(device.id).map(([, { change }]) => t('notSent') + ': ' + (change.nickname ?? t('itsPlace'))), !nameOf(device).startsWith(typeOf(device)) && typeOf(device), there ? t('onMap') : device.id ? '' : t('notJoined')].filter(Boolean).join(' · ') : bare(device) ? device.kind === 'linked' ? t('joining') : device.values : valuesText(device, true)));
  pick.title = set ? said(device.id)?.type ?? '' : [said(device.id)?.type, stateOf(device), valuesText(device)].filter(Boolean).join(' · ');
  if (!set) peek(pick, key);
  if (!set && !bare(device) && !heardLately(device)) pick.children[1].append(element('time', device.heard === null ? '–' : ago(device.heard)));
  const plain = device.broken ? 1 : fade(heardAge(device)), mark = marks().get(device.id);
  if (mark) { pick.children[0].className = 'iconed'; pick.children[0].innerHTML = iconSvg(mark.icon, mark.colour); pick.children[0].title = t(mapIcons[mark.icon][0]); }
  pick.children[0].style.opacity = plain; pick.children[1].style.opacity = Math.max(plain, 0.7);  // The name stays readable.
  if (isNew(device)) pick.children[1].append(element('em', t('new')));
  if (set) {
    if (device.id) { pick.draggable = true; pick.ondragstart = e => e.dataTransfer.setData('text/plain', device.id); }
    // One row per device, for what is to be set of it (docs/admin-internals.md).
    const its = linkableDevice(device), name = nameOf(device);
    line.className = 'set'; row.append(line);
    if (!its) { line.append(pick, ...unsentOf(device.id).map(([key, one]) => again(one.again, key, '', one.change.nickname ?? t('itsPlace'))), element('span', device.kind === 'planned' && !device.class ? '' : className(device.class))); return row; }
    const tick = element('input', '', { type: 'checkbox', checked: ticked.has(device.id), title: t('tickOne', { name }), onchange: () => { still = true; if (!ticked.delete(device.id)) ticked.add(device.id); list(); } });
    tick.dataset.at = 'tick ' + key; tick.setAttribute('aria-label', t('tickOne', { name }));
    if (locked(its)) { tick.disabled = true; tick.dataset.locked = ''; tick.title = t(locked(its)); }
    line.append(tick, pick, ...unsentOf(device.id).map(([key, one]) => again(one.again, key, '', one.change.nickname ?? t('itsPlace'))), blinker([device.id], t('blinkOne', { name })), rowIcon('pen', t('nicknameSetup'), () => nickname(device, pick), 'pen ' + key), classChoice(its, name));
    return row;
  }
  const eye = element('button', '', { className: 'icon eye', title: t('showOnMap'), innerHTML: hidden.has(key) ? icons.shut : icons.eye, onclick: () => { if (!hidden.delete(key)) hidden.add(key); list(); draw(); } });
  eye.dataset.at = 'eye ' + key; eye.setAttribute('aria-label', t('showOneOnMap', { name: nameOf(device) })); eye.setAttribute('aria-pressed', !hidden.has(key));
  line.append(pick, ...(bare(device) ? [] : [eye])); row.append(line);
  if (linkableDevice(device) && ['waiting', 'linked'].includes(device.kind)) line.append(blinker([device.id], t('blinkOne', { name: nameOf(device) })), classChoice(said(device.id), nameOf(device)));
  return row;
}

/// Linking classes by hand (docs/admin-internals.md): the devices ticked, whether only those without a class show, and when a
/// drop-down was last opened.
const ticked = new Set();
let unlinked = false, picking = 0;
/// What the root says of a device that can be given a class, if it is one.
function linkableDevice(device) { return ['root', 'guest', 'planned'].includes(device.kind) || device.id === known()?.mac ? undefined : said(device.id); }
const classless = device => !!linkableDevice(device) && !said(device.id).class;
/// Each class the setup's manual rows (`manual[=MIN-[MAX]] <class>`, docs/setups.md) expect devices linked by hand to, whose devices, linked or
/// joined, are fewer than MIN (1 without it) or more than MAX, as a warning in words.
export function countWarnings() {
  const list = known()?.list ?? [];
  return (workspace.shownSetup?.()?.assignments ?? '').split('\n').map(line => line.trim().split(/\s+/)).flatMap(([first, name]) => {
    const counts = /^manual(?:=(\d+)-(\d*))?$/.exec(first ?? '');
    if (!counts || !name) return [];
    const min = counts[1] === undefined ? 1 : Number(counts[1]), max = counts[2] ? Number(counts[2]) : Infinity;
    const n = list.filter(d => d.class === name && (d.state === 'joined' || d.state === 'linked')).length;
    return n < min ? [t('tooFew', { class: name, n, min })] : n > max ? [t('tooMany', { class: name, n, max })] : [];
  });
}
/// How many devices were heard that have no class, as the list last read says.
export function withoutClass() { return devices().filter(d => d.kind === 'waiting' && heardLately(d)).length; }
/// Why a device's class cannot change now, if it cannot.
function locked() { return !workspace.observed() ? 'noRootNow' : ''; }
/// Types and names come from the devices themselves: only text, whatever they are.
function offered(its) { const all = known().classes; return Object.hasOwn(all, its.type) ? all[its.type] : []; }
function heldAt(at) { return [...document.querySelectorAll('[data-at]')].find(item => item.dataset.at === at); }
function rowIcon(icon, title, onclick, at) {
  const item = element('button', '', { className: 'icon', title, innerHTML: icons[icon], onclick });
  item.dataset.at = at; item.setAttribute('aria-label', title);
  if (!workspace.observed()) { item.disabled = true; item.dataset.locked = ''; }
  return item;
}
function blinker(ids, title) { return rowIcon('blink', title, () => workspace.command('blink', { devices: ids.slice(0, 64).join('_') }), 'blink ' + ids[0]); }
function choices(select, classes) {
  select.append(...[['', t('noClass')], ...classes.map(name => [name, name])].map(([value, text]) => element('option', text, { value })));
  select.onpointerdown = select.onkeydown = () => { picking = Date.now(); };
  select.onblur = () => { picking = 0; };
}
function classChoice(its, name) {
  const choice = element('select', ''), classes = offered(its), why = locked(its);
  choices(choice, classes.includes(its.class) || !its.class ? classes : [its.class, ...classes]);
  choice.value = its.class; choice.dataset.at = 'class ' + its.id; choice.title = t(why || 'itsClass');
  choice.setAttribute('aria-label', t('classOfOne', { name }));
  if (why) { choice.disabled = true; choice.dataset.locked = ''; }
  choice.onchange = () => linkTo([its.id], choice.value, choice);
  return choice;
}
function initLinking() {
  $('add-guest').onclick = addGuest;
  const area = $('devices');
  area.onpointerenter = e => { if (e.pointerType === 'mouse') still = true; };
  area.onpointerleave = e => { if (e.pointerType === 'mouse') { const key = peeked; peeked = ''; unpeek(key); settle(); } };
  area.onkeydown = () => { still = true; };
  area.onfocusout = e => { if (e.relatedTarget && !area.contains(e.relatedTarget)) settle(); };
  globalThis.addEventListener?.('pointerdown', e => { if (!area.contains(e.target)) settle(); }, true);
  $('only-all').onclick = () => { unlinked = still = false; list(); };
  $('only-none').onclick = () => { unlinked = true; still = false; list(); };
  $('tick-all').onchange = () => { const all = tickable(); if (all.every(d => ticked.has(d.id))) ticked.clear(); else for (const d of all) ticked.add(d.id); list(); };
}
/// The devices shown that can be ticked.
function tickable() { return devices().filter(d => found(d) && linkableDevice(d) && !locked(said(d.id)) && (!unlinked || classless(d))); }
/// The line over the list while setting up: what shows, and what is done to all that are ticked.
function showLinking(shown) {
  const all = tickable(), free = shown.filter(classless).length;
  for (const id of ticked) if (!said(id) || locked(said(id))) ticked.delete(id);
  $('linking').hidden = !shown.some(linkableDevice) && !known(); $('tick-all').checked = !!all.length && all.every(d => ticked.has(d.id)); $('tick-all').indeterminate = !!ticked.size && !$('tick-all').checked;
  $('only-all').setAttribute('aria-pressed', !unlinked); $('only-none').setAttribute('aria-pressed', unlinked); $('only-none').textContent = t('noClass') + (free ? ` · ${free}` : '');
  const ids = [...ticked];
  // Its place is kept while nothing is ticked, so that ticking moves nothing.
  $('give').hidden = false;
  const choice = element('select', '', { id: 'give-class' });
  const classes = [...new Set(ids.flatMap(id => offered(said(id))))];
  choices(choice, classes);
  for (const option of choice.children) {
    const not = option.value ? ids.filter(id => !offered(said(id)).includes(option.value)) : [];
    if (not.length) { option.disabled = true; option.textContent = t('notAll', { class: option.value, types: [...new Set(not.map(id => said(id).type || t('device')))].join(', ') }); }
  }
  if (!ids.length) { choice.disabled = true; choice.dataset.locked = ''; }
  choice.prepend(element('option', ids.length ? t('giveClass', { n: ids.length }) : t('tickSome'), { value: ' ', disabled: true, selected: true }));
  choice.value = ' '; choice.dataset.at = 'give'; choice.setAttribute('aria-label', t('giveClass', { n: ids.length })); choice.onchange = () => linkTo(ids, choice.value, choice);
  const blink = blinker(ids, t('blink'));
  if (!ids.length) { blink.disabled = true; blink.dataset.locked = ''; }
  const mark = rowIcon('mark', workspace.iconSetup?.() ? t('giveIcon', { n: ids.length }) : t('iconsNeedSetup'), () => pickIcon(ids, mark), 'mark');
  if (!ids.length || !workspace.iconSetup?.()) { mark.disabled = true; mark.dataset.locked = ''; }
  const counts = countWarnings();
  $('give').replaceChildren(choice, blink, mark, ...(counts.length ? [element('small', counts.join(' '), { className: 'counts' })] : []));
}
/// Gives the devices `ids` a map icon in a colour, or none, as the organizer picks it by `anchor` and agrees with the tick. It can be undone.
let picker = null;
function pickIcon(ids, anchor) {
  picker?.end();
  const had = marks(), first = had.get(ids.find(id => had.has(id)));
  let icon = first?.icon ?? 'flag', colour = first?.colour ?? iconColours[0][0];
  const box = element('div', '', { className: 'ask icons' }), grid = element('div', '', { className: 'grid' }), colours = element('div', '', { className: 'colours' });
  box.setAttribute('role', 'dialog'); box.setAttribute('aria-label', t('giveIcon', { n: ids.length }));
  const outside = e => { if (!box.contains(e.target) && !anchor.contains(e.target)) end(); };
  function end() { picker = null; box.remove(); removeEventListener('pointerdown', outside, true); }
  picker = { end };
  const button = (html, title, onclick, at) => { const item = element('button', '', { type: 'button', className: 'icon', innerHTML: html, title, onclick }); item.setAttribute('aria-label', title); item.dataset.at = at; return item; };
  const custom = element('input', '', { type: 'color', value: colour, title: t('iconColourOwn'), oninput: () => { colour = custom.value; paint(); } });
  custom.setAttribute('aria-label', t('iconColourOwn')); custom.dataset.at = 'colour own';
  function paint() {
    grid.replaceChildren(...Object.entries(mapIcons).map(([name, [key]]) => { const item = button(iconSvg(name, colour), t(key), () => { icon = name; paint(); }, 'icon ' + name); item.setAttribute('aria-pressed', name === icon); return item; }));
    colours.replaceChildren(...iconColours.map(([one, name]) => { const item = button('', t(name), () => { colour = custom.value = one; paint(); }, 'colour ' + one); item.className = 'swatch'; item.style.background = one; item.setAttribute('aria-pressed', one === colour); return item; }), custom);
  }
  paint();
  const save = async give => {
    const now = new Map(had);
    for (const id of ids) if (give) now.set(id, { icon, colour }); else now.delete(id);
    end(); anchor.focus?.();
    if (await saveIcons(now)) workspace.notice(t(give ? 'iconGiven' : 'iconTaken', { n: ids.length }), false, '', { name: t('undo'), act: () => saveIcons(had) });
  };
  const buttons = element('div', '', { className: 'buttons' });
  buttons.append(button(icons.tick, t('giveIconDo', { n: ids.length }), () => save(true), 'icon give'), button(icons.noPicture, t('iconNone'), () => save(false), 'icon none'), button(icons.close, t('cancel'), () => { end(); anchor.focus?.(); }, 'icon cancel'));
  box.append(element('strong', t('giveIcon', { n: ids.length })), grid, colours, buttons);
  box.onkeydown = e => { if (e.key === 'Escape') { e.stopPropagation(); end(); anchor.focus?.(); } };
  document.body.append(box);
  const at = anchor.getBoundingClientRect();
  box.style.left = Math.max(8, Math.min(innerWidth - box.offsetWidth - 8, at.left)) + 'px';
  box.style.top = (at.bottom + box.offsetHeight + 16 < innerHeight ? at.bottom + 8 : Math.max(8, at.top - box.offsetHeight - 8)) + 'px';
  addEventListener('pointerdown', outside, true);
  grid.querySelector('[aria-pressed=true]')?.focus();
}
/// Keeps `now` as the map icons of the setup that the map shows, and of its sessions.
async function saveIcons(now) {
  const setup = workspace.iconSetup?.();
  if (!setup) return null;
  const result = await workspace.execute({ op: 'save-icons', revision: workspace.state().revision, id: setup.id, icons: iconsText(now) }, true);
  renderMap();
  return result;
}
/// Links a class to devices, or with '' none. `anchor` is what was used to choose it.
function linkTo(ids, name, anchor) { return giveClasses(new Map(ids.map(id => [id, name])), false, anchor); }
/// Gives each device its class of `wanted`. One that has joined starts its new class over, which is asked first. What was done can be
/// undone before the start; those that did not get theirs are named and stay ticked.
let owed = null;
async function giveClasses(wanted, back = false, anchor = $('devices')) {
  picking = 0; still = true;
  const change = [...wanted].filter(([id, name]) => said(id) && said(id).class !== name), former = new Map(change.map(([id]) => [id, said(id).class]));
  if (!change.length) { ticked.clear(); list(); return; }
  const over = change.filter(([id]) => said(id).state === 'joined').length;
  if (over && !await workspace.ask(anchor, t('changeClassQ'), t('changeClass'), t('startsOver', { n: over }))) { list(); return; }
  let whole = true;
  for (const name of new Set(change.map(([, name]) => name))) {
    const ids = change.filter(([, its]) => its === name).map(([id]) => id);
    for (let i = 0; whole && i < ids.length; i += 64) {
      const some = ids.slice(i, i + 64), result = await workspace.link(name ? 'link' : 'unlink', { ...(name && { class: name }), devices: some.join('_') });
      whole = !!result;
      if (result) roster = { ...roster, session: result.observed.session, list: roster.list.map(d => some.includes(d.id) ? { ...d, class: name, state: name ? 'linked' : 'waiting' } : d) };
    }
  }
  // Whether the rest got it is known once the root says so, perhaps only when it is connected again.
  if (!whole) owed = { wanted: new Map(change), former, why: workspace.said() };
  ticked.clear(); list(); draw();
  if (whole) saidGiven(change, former, back);
  await poll();
}
function saidGiven(change, former, back) {
  const names = [...new Set(change.map(([, name]) => name))], [id] = change[0];
  const text = back ? t('putBack', { n: change.length }) : t(change.length > 1 ? 'given' : 'givenOne', { n: change.length, name: shortName(id), class: names[0] || t('noClass') });
  workspace.notice(text, false, '', roster.started ? null : { name: t('undo'), act: () => giveClasses(former, true) });
}
/// Those that were to get a class and did not, now that the root says what everyone has.
function settleOwed() {
  const { wanted, former, why } = owed, change = [...wanted], missed = change.filter(([id, name]) => said(id)?.class !== name).map(([id]) => id), done = change.filter(([id]) => !missed.includes(id));
  owed = null;
  if (!missed.length) { saidGiven(change, former, false); return; }
  for (const id of missed) ticked.add(id);
  const names = missed.slice(0, 5).map(shortName).join(', ') + (missed.length > 5 ? ' +' + (missed.length - 5) : '');
  workspace.notice(t('missedSome', { names }) + ' ' + why, true, '', done.length && !roster.started ? { name: t('undo'), act: () => giveClasses(new Map(done.map(([id]) => [id, former.get(id)])), true) } : null);
}
/// Says something of devices in the setup on the root: their places or nicknames. It shows at once, and no more if it cannot be said.
async function tell(op, words, ids, change) {
  if (!workspace.observed() || !known()) { workspace.notice(t('notOnRoot'), true); draw(); return false; }
  const blank = { state: 'known', class: '', type: '', heard: null, name: '', map: '', x: 0, y: 0, nickname: '' }, before = new Map(roster.list.map(d => [d.id, d]));
  const now = turn => { const have = new Set(roster.list.map(d => d.id)); roster = { ...roster, list: [...roster.list, ...ids.filter(id => !have.has(id)).map(id => ({ ...blank, id }))].map(d => ids.includes(d.id) ? turn(d) : d) }; renderMap(); };
  now(d => ({ ...d, ...change }));
  const key = `${op} ${ids[0]}`;
  unsent.delete(key);
  const done = await workspace.command(op, { devices: words });
  if (!done && ids.length === 1) unsent.set(key, { id: ids[0], change, again: () => tell(op, words, ids, change) });
  now(d => done ? { ...d, ...change } : before.get(d.id) ?? { ...d, ...blank });
  if (done) keepRoster();
  return !!done;
}
const hex = text => [...new TextEncoder().encode(text)].map(b => b.toString(16).padStart(2, '0')).join('') || '-';

/// The game's own state of a device, or the values its setup gives it, by the names the names table has for them.
function stateJson(device, parameters = false) {
  if (bare(device)) return Object.fromEntries(device.values.split('  ').filter(Boolean).map(value => value.split('=')));
  return named(device, device.values.map((value, i) => [i, value]).filter(([i]) => isParameter(device, i) === parameters));
}
/// What else is known of it, for the box's Details.
function detailJson(device) {
  if (bare(device)) return { address: device.id || null, name: device.name || said(device.id)?.name || undefined, type: device.type || undefined };
  return { address: device.id, class: className(device.class), kind: device.kind,
    heardSecondsAgo: device.heard === null ? null : Math.round(device.heard / 1000), records: device.admitted, broken: device.broken };
}
function named(device, values) {
  const fields = names(device), readable = (value, labels) => labels?.has(value) ? `${labels.get(value)} (${value})` : Number.isSafeInteger(Number(value)) && BigInt(value) <= 0xffffffffn ? Number(value) : shown(value);
  return Object.fromEntries(values.map(([i, value]) => [fields[i]?.name ?? t('valueN', { n: i }), readable(value, fields[i]?.labels)]));
}

/// The boxes open over the map: a floating title bar, and whatever `fill` puts under it. Nothing in a box knows of devices, so that
/// a device's own render can fill one later (docs/admin-internals.md). `pinned` ones stay until closed; a box opened by
/// hovering goes when the pointer does. On a phone they stand side by side along the bottom (style.css).
const boxes = new Map();
function openBox(key, pinned) {
  let box = boxes.get(key);
  if (!box) {
    const el = element('section', '', { className: pinned ? 'box pinned' : 'box' }), bar = element('header', ''), title = element('strong', ''), note = element('p', '', { className: 'advice' }), body = element('div', '');
    const shut = element('button', '', { className: 'icon', innerHTML: icons.close, onclick: () => closeBox(key) });
    const pen = element('button', '', { className: 'icon', innerHTML: icons.pen, hidden: true });
    for (const [item, title, label] of [[shut, 'close', 'close'], [pen, 'nicknameTitle', 'nickname']]) { item.dataset.title = title; item.dataset.label = label; item.title = t(title); item.setAttribute('aria-label', t(label)); }
    bar.append(title, pen, shut); el.append(bar, note, body);
    box = { el, title, pen, note, body, shut, pinned, fresh: true };
    boxes.set(key, box); $('boxes').append(el);
    fillBox(key, box); moveBox(box, ...beside(key, el));
    let from = null;
    el.onpointerdown = () => raise(box);
    bar.onpointerdown = e => { if (!e.target.closest('button,input')) { from = { x: e.clientX - box.x, y: e.clientY - box.y }; bar.setPointerCapture(e.pointerId); } };
    bar.onpointermove = e => { if (from) moveBox(box, e.clientX - from.x, e.clientY - from.y); };
    bar.onpointerup = bar.onpointercancel = () => { from = null; };
  }
  if (pinned && (!box.pinned || box.fresh)) { box.fresh = false; box.pinned = true; box.el.classList.add('pinned'); fillBox(key, box); moveBox(box, box.x, box.y); keepBoxes(); list(); draw(); }
  if (pinned) { raise(box); box.el.scrollIntoView({ block: 'nearest', inline: 'nearest' }); }
}
function closeBox(key) {
  renaming?.end(false);
  boxes.get(key)?.el.remove(); boxes.delete(key);
  keepBoxes(); list(); draw();
}
/// The boxes left open come back after a reload.
const boxesKey = 'bricks-boxes';
function keepBoxes() { try { sessionStorage.setItem(boxesKey, JSON.stringify([...boxes].filter(([, box]) => box.pinned).map(([key]) => key))); } catch { /* not kept */ } }
let closedKeys = [];
function restoreBoxes() { try { closedKeys = JSON.parse(sessionStorage.getItem(boxesKey)) ?? []; } catch { /* none */ } }
/// The device whose row the mouse is on: its box shows as long as it stays there, also as the rows are made anew.
let peeked = '';
function unpeek(key) { if (boxes.get(key)?.pinned === false) { boxes.get(key).el.remove(); boxes.delete(key); } }
function peek(item, key) {
  item.onpointerenter = e => { if (e.pointerType === 'mouse' && !workspace.busy()) { if (peeked !== key) unpeek(peeked); peeked = key; openBox(key, false); } };
  item.onpointerleave = () => { if (peeked === key) peeked = ''; unpeek(key); };
}
/// Brings a box in front of the others.
let front = 3;
function raise(box) { box.el.style.zIndex = ++front; }
const dotOf = key => [...document.querySelectorAll('.dot')].find(d => d.dataset.at === 'dot ' + key);
/// Where a new box goes: beside its dot, else wherever it covers the least of the boxes already there and of the dot.
function beside(key, el, gap = 4) {
  const board = $('board').getBoundingClientRect(), dot = dotOf(key)?.getBoundingClientRect();
  const w = el.offsetWidth, h = el.offsetHeight, wide = Math.max(0, board.width - w), high = Math.max(0, board.height - h);
  const spots = dot ? [[dot.right - board.left + gap, dot.top - board.top], [dot.left - board.left - w - gap, dot.top - board.top]] : [];
  for (const y of [0.1, 0.5, 1]) for (const x of [0, 0.25, 0.5, 0.75, 1]) spots.push([x * wide, y * high]);
  const taken = [...boxes.values()].filter(box => box.el !== el && box.x !== undefined).map(box => [box.x, box.y, box.el.offsetWidth, box.el.offsetHeight]);
  if (dot) taken.push([dot.left - board.left, dot.top - board.top, dot.width, dot.height]);
  const shared = ([x, y]) => taken.reduce((sum, [bx, by, bw, bh]) => sum + Math.max(0, Math.min(x + w, bx + bw) - Math.max(x, bx)) * Math.max(0, Math.min(y + h, by + bh) - Math.max(y, by)), 0);
  const inside = spots.map(([x, y]) => [Math.max(0, Math.min(x, wide)), Math.max(0, Math.min(y, high))]);
  return inside.reduce((best, spot) => shared(spot) < shared(best) ? spot : best);
}
/// Moves a box off its own dot, which walks or is panned under it; not while the mouse is on the box.
function clearDots() {
  for (const [key, box] of boxes) {
    const dot = dotOf(key)?.getBoundingClientRect(), own = box.el.getBoundingClientRect();
    if (dot && !box.el.matches(':hover') && dot.left < own.right && dot.right > own.left && dot.top < own.bottom && dot.bottom > own.top) moveBox(box, ...beside(key, box.el, 24));
  }
}
function moveBox(box, x, y) {
  if (workspace.preparing()) return;
  const board = $('board');
  box.x = Math.max(0, Math.min(x, board.clientWidth - box.el.offsetWidth)); box.y = Math.max(0, Math.min(y, board.clientHeight - box.el.offsetHeight));
  box.el.style.left = box.x + 'px'; box.el.style.top = box.y + 'px';
}
function fillBox(key, box) {
  const device = deviceOf(key), o = workspace.observed();
  box.shut.hidden = !box.pinned; box.pen.hidden = !box.pinned || !device || device.kind === 'planned';
  if (!device) { box.note.textContent = t('gone'); return; }
  const set = (el, text) => { if (el.textContent !== text) el.textContent = text; };
  const old = !bare(device) && live && (!o || Date.now() - live.read > 15000) ? t('asOf', { time: clock(live.read) }) + ' ' : '';
  set(box.title, nameOf(device)); box.pen.onclick = () => nickname(device, box.title);
  set(box.note, old + (device.broken && !device.stopped ? t('lostTrack') : ''));
  if (!box.pre) {
    box.pre = element('pre', ''); box.where = element('p', '', { className: 'hint' }); box.place = element('span', ''); box.more = element('details', ''); box.rest = element('pre', ''); box.parameters = element('details', ''); box.fixed = element('pre', '');
    for (const [fold, text, inside] of [[box.parameters, 'parameters', box.fixed], [box.more, 'details', box.rest]]) {
      const summary = element('summary', t(text)); summary.dataset.t = text; fold.append(summary, inside); fold.ontoggle = () => moveBox(box, box.x, box.y);
    }
    box.where.append(box.place); box.body.append(box.pre, box.where, box.parameters, box.more);
  }
  set(box.pre, JSON.stringify(stateJson(device), null, 1)); set(box.rest, JSON.stringify(detailJson(device), null, 1));
  const parameters = bare(device) ? {} : stateJson(device, true);
  set(box.fixed, JSON.stringify(parameters, null, 1)); box.parameters.hidden = !box.pinned || !Object.keys(parameters).length;
  box.more.hidden = !box.pinned;
  set(box.place, [heardLately(device) ? '' : stateOf(device), whereText(device)].filter(Boolean).join(' · '));
  box.where.hidden = !box.place.textContent;
  simulated?.fill(device, box);
  fillValues(device, box);
  if (box.x !== undefined) moveBox(box, box.x, box.y);
}

/// The index of a device's class: the root's live view gives it, the list of devices its name.
function classIndex(device) {
  if (typeof device.class === 'number') return device.class;
  const at = (labels?.classes ?? []).findIndex(c => c.name === device.class);
  return at < 0 ? null : at;
}
/// A class's values the organizer can set, each its field code and name: from the names table, else as the root's live view describes them.
function settable(index) {
  const named = table_?.get(index)?.names;
  if (named?.size) return [...named].map(([code, name]) => ({ code, name: name.replace(/_/g, ' ') }));
  return (live?.classes[index]?.fields ?? []).map((f, i) => ({ code: f.code, name: t('fieldN', { n: i }) }));
}
/// In provisioning, a pinned box of a device or of a card on a reader gets a row for each value of its class; the tick sends those filled in
/// (docs/admin.md).
function fillValues(device, box) {
  const index = classIndex(device), on = workspace.observed()?.provisioning === '1' && box.pinned && index !== null && !['root', 'planned'].includes(device.kind);
  const look = on ? `${index} ${table_ ? 1 : 0}` : '';
  if (box.valuesFor === look) return;
  box.valuesFor = look; box.values?.remove(); box.values = null;
  if (!on) return;
  const fields = settable(index), form = element('form', '', { className: 'values' });
  box.values = form; box.body.prepend(form);
  if (!fields.length) { form.append(element('p', t('noFields'), { className: 'hint' })); return; }
  const inputs = fields.map(f => { const input = element('input', '', { type: 'number', min: 0, step: 1, name: String(f.code) }); form.append(element('label', f.name), input); return input; });
  const send = element('button', '', { className: 'icon', innerHTML: icons.tick, type: 'submit', title: t('setValues') });
  send.setAttribute('aria-label', t('setValues')); form.append(send);
  form.onsubmit = async e => {
    e.preventDefault();
    const values = inputs.filter(i => i.value !== '').map(i => `${i.name}-${Math.max(0, Math.round(Number(i.value)))}`).join('_');
    if (!values) return;
    await workspace.free();
    if (await workspace.command('correct', { device: keyOf(device), values })) { for (const i of inputs) i.value = ''; workspace.notice(t('valuesSet')); }
  };
}

const unsentPlace = id => unsent.get('place ' + id)?.change.map;
/// The devices placed on the map shown: what the setup on the root says, and where this page could not yet tell it, which is marked; or where
/// they really are, in a simulated game seen as by a god (docs/app.md#god-view-and-root-view).
function placements() {
  const real = simulated?.placements();
  if (real) return real;
  const name = currentMap()?.name;
  return name ? (known()?.list ?? []).filter(d => d.map === cut(name)).map(d => ({ device: d.id, x: d.x, y: d.y })).filter(d => !unsentPlace(d.device)).concat([...unsent.values()].filter(its => its.change.map === cut(name)).map(({ id, change }) => ({ device: id, x: change.x, y: change.y }))) : [];
}

/// Saves the shown map's picture, or creates a map of that `name`, and shows it.
async function saveMap(image, type = '', name = '') {
  const map = name ? null : currentMap(), id = map && ownMap(map) ? map.id : '';
  await workspace.free();
  const saved = await workspace.execute(() => {
    if (id && !(workspace.state().maps || []).some(m => m.id === id)) throw new Error(t('mapDeleted'));
    return { op: 'save-map', revision: workspace.state().revision, id, name: name || map?.name || t('playingField'), image, ...(type && { 'image-type': type }) };
  }, false, true);
  if (!saved) { draw(); return; }
  if (!id) choose(workspace.state().maps.at(-1).id);
  renderMap();
  return true;
}

async function place(device, event) {
  const box = $('map-field').getBoundingClientRect();
  const x = Math.round(Math.min(1, Math.max(0, (event.clientX - box.left) / box.width)) * 10000);
  const y = Math.round(Math.min(1, Math.max(0, (event.clientY - box.top) / box.height)) * 10000);
  stopPlacing();
  at.stay = true;
  // The first device placed at all makes a map.
  const name = cut(currentMap()?.name ?? t('playingField'));
  await tell('place', `${device}.${hex(name)}.${x}.${y}`, [device], { map: name, x, y });
}

/// The device the next tap on the map places: the way to place one by touch or without dragging.
let placing = '';
function startPlacing(device) {
  placing = device.id; $('board').classList.add('placing');
  $('placing').hidden = false; $('placing').firstElementChild.textContent = t('clickWhere', { name: nameOf(device) }); $('placing').title = t('placingTitle');
  $('board').focus();
}
function stopPlacing() { placing = ''; $('placing').hidden = true; $('board').classList.remove('placing'); }
async function unplace(device) {
  await tell('place', device + '.-', [device], { map: '', x: 0, y: 0 });
}

/// The map's view: the field, `fieldWidth` wide before zooming, at x, y and zoomed by k. `fitted` until the organizer moves it.
const fieldWidth = 1000, viewKey = 'bricks-view';
const at = { x: 0, y: 0, k: 1, ratio: 4 / 3, fitted: true };
function show() {
  const field = $('map-field'), board = $('board'), { w, h } = room();
  if (w) {
    // The middle of the board stays on the map.
    const clamp = (value, size, length) => Math.min(size / 2, Math.max(size / 2 - length, value));
    at.x = clamp(at.x, w, fieldWidth * at.k); at.y = clamp(at.y, h, fieldWidth / at.ratio * at.k);
    try { if (at.fitted) sessionStorage.removeItem(viewKey); else sessionStorage.setItem(viewKey, JSON.stringify([at.x, at.y, at.k])); } catch { /* not kept */ }
  }
  field.style.height = fieldWidth / at.ratio + 'px';
  field.style.transform = `translate(${at.x}px,${at.y}px) scale(${at.k})`;
  field.style.setProperty('--u', 1 / at.k);
  board.style.backgroundSize = `${40 * at.k}px ${40 * at.k}px`; board.style.backgroundPosition = `${at.x}px ${at.y}px`;
}
/// Where the dots on the field are: fractions of it, and pixels of the screen from there.
const spots = [];
function room() { return { w: $('board').clientWidth, h: $('board').clientHeight }; }
/// The places from which all dots are inside `size`, along one axis, with the field `length` long on the screen.
function reach(size, length, along) {
  const margin = 26, at = spots.map(along).map(([part, px]) => part * length + px);
  return [Math.max(-Infinity, ...at.map(p => margin - p)), Math.min(Infinity, ...at.map(p => size - margin - p))];
}
const across = spot => [spot.x, spot.right], down = spot => [spot.y, spot.below];
function allSeen() {
  const { w, h } = room(), inside = (value, [low, high]) => value >= low - 1 && value <= high + 1;
  return at.shown && inside(at.x, reach(w, fieldWidth * at.k, across)) && inside(at.y, reach(h, fieldWidth / at.ratio * at.k, down));
}
/// Shows the whole map, or more around it where that cuts a dot off.
function home() {
  const { w, h } = room();
  if (!w || !h) return;
  const whole = Math.min(w / fieldWidth, h * at.ratio / fieldWidth);
  // In the middle, moved only as far as shows every dot and no further than shows the whole map.
  const start = (size, length, along) => { const [low, high] = reach(size, length, along), middle = (size - length) / 2; return low > high ? middle : Math.max(0, Math.min(size - length, Math.max(low, Math.min(high, middle)))); };
  const set = () => { at.x = start(w, fieldWidth * at.k, across); at.y = start(h, fieldWidth / at.ratio * at.k, down); };
  at.shown = true; at.k = whole; set();
  while (at.k > whole / 2 && !allSeen()) { at.k *= 0.96; set(); }
  at.fitted = true; at.stay = false; at.least = at.k;
  show(); nameDots();
}
/// Zooms about a point of the board, the middle unless given.
function zoom(by, x = $('board').clientWidth / 2, y = $('board').clientHeight / 2) {
  const { w, h } = room(), whole = Math.min(w / fieldWidth, h * at.ratio / fieldWidth), k = Math.min(8, Math.max(Math.min(whole, at.least ?? whole), at.k * by)), real = k / at.k;
  at.x = x - (x - at.x) * real; at.y = y - (y - at.y) * real; at.k = k; at.fitted = false;
  show(); nameDots();
}
/// How far a scroll moves the map. A notch of a mouse's wheel, which browsers tell as 120 whatever distance they make of it, along one
/// axis or the other, moves it 100 px along either. A touchpad's 120 is 40 px and moves it as far as the fingers.
const notched = (px, told) => told && Math.abs(Math.abs(told) - 3 * Math.abs(px)) > 2 ? -told / 120 * 100 : px;
function initBoard() {
  const board = $('board'), fingers = new Map();
  try { const kept = JSON.parse(sessionStorage.getItem(viewKey)); if (kept) { [at.x, at.y, at.k] = kept; at.fitted = false; show(); } } catch { /* none */ }
  document.addEventListener?.('keydown', e => {
    if (e.key !== 'Escape' || placing || workspace.preparing()) return;
    const top = [...boxes].filter(([, box]) => box.pinned).sort((a, b) => a[1].el.style.zIndex - b[1].el.style.zIndex).at(-1);
    if (top) closeBox(top[0]);
  });
  let moved = false;
  board.addEventListener('pointermove', () => { mouseAt = Date.now(); });
  $('tray').firstElementChild.onclick = () => $('tray').classList.toggle('open');
  $('zoom-in').onclick = () => zoom(1.25); $('zoom-out').onclick = () => zoom(0.8); $('zoom-home').onclick = home;
  $('placing-stop').onclick = stopPlacing;
  new ResizeObserver(() => { if (at.fitted) home(); else nameDots(); for (const box of boxes.values()) moveBox(box, box.x, box.y); }).observe(board);
  // What nothing new is read of goes on fading.
  setInterval(() => { if (live && Date.now() - live.read > 6000) { list(true); draw(true); } else for (const [key, box] of boxes) fillBox(key, box); }, 5000);
  board.addEventListener('wheel', e => {
    const zooms = e.ctrlKey || e.metaKey, unit = e.deltaMode === 1 ? 16 : e.deltaMode === 2 ? room().h : 1;
    if (!zooms && e.target.closest('#bottom,.box')) return;
    e.preventDefault();
    let x = e.deltaX * unit, y = e.deltaY * unit;
    if (zooms) {
      // Fingers pinching a touchpad come as Ctrl and small steps.
      const box = board.getBoundingClientRect();
      zoom(Math.exp(-y / (Math.abs(y) < 50 ? 100 : 500)), e.clientX - box.left, e.clientY - box.top);
      return;
    }
    [x, y] = [notched(x, e.wheelDeltaX), notched(y, e.wheelDeltaY)];
    if (e.shiftKey && !x) [x, y] = [y, 0];
    at.x -= x; at.y -= y; at.fitted = false; show();
  }, { passive: false });
  board.onpointerdown = e => {
    // Devices are not dragged but where they are placed: pulling at one moves the map.
    if (e.button || e.target.closest('#bottom,.box') || e.target.closest(workspace.preparing() ? 'button' : 'button:not(.dot)')) return;
    if (!e.target.closest('.dot')) board.setPointerCapture(e.pointerId); fingers.set(e.pointerId, { x: e.clientX, y: e.clientY, startX: e.clientX, startY: e.clientY });
    if (fingers.size === 1) moved = false;
  };
  board.onpointermove = e => {
    const finger = fingers.get(e.pointerId);
    if (!finger) return;
    if (!moved && fingers.size === 1 && Math.hypot(e.clientX - finger.startX, e.clientY - finger.startY) < 6) return;
    moved = true; board.setPointerCapture(e.pointerId);
    const others = [...fingers.values()].filter(f => f !== finger), box = board.getBoundingClientRect(), near = others[0];
    if (near) {
      const was = Math.hypot(finger.x - near.x, finger.y - near.y), now = Math.hypot(e.clientX - near.x, e.clientY - near.y);
      if (was > 10) zoom(now / was, near.x - box.left, near.y - box.top);
    } else { at.x += e.clientX - finger.x; at.y += e.clientY - finger.y; at.fitted = false; show(); }
    finger.x = e.clientX; finger.y = e.clientY;
  };
  board.onpointerup = board.onpointercancel = e => { fingers.delete(e.pointerId); };
  board.onclick = e => {
    if (moved || e.target.closest('button,#bottom,.box')) return;
    if (placing) place(placing, e);
  };
  // Without a pointer: the arrows move the map under its middle, and Enter places there.
  board.onkeydown = e => {
    if (e.target !== board) return;
    const step = { ArrowLeft: [50, 0], ArrowRight: [-50, 0], ArrowUp: [0, 50], ArrowDown: [0, -50] }[e.key], box = board.getBoundingClientRect();
    if (step) { at.x += step[0]; at.y += step[1]; at.fitted = false; show(); e.preventDefault(); }
    if (e.key === '+' || e.key === '-') zoom(e.key === '+' ? 1.25 : 0.8);
    if (e.key === 'Enter' && placing) place(placing, { clientX: box.left + box.width / 2, clientY: box.top + box.height / 2 });
    if (e.key === 'Delete' && placing) { unplace(placing); stopPlacing(); }
    if (e.key === 'Escape') stopPlacing();
  };
  board.ondragover = e => { if (workspace.preparing()) e.preventDefault(); };
  board.ondrop = e => {
    e.preventDefault();
    const device = e.dataTransfer.getData('text/plain');
    if (workspace.preparing() && /^[0-9a-f]{12}$/.test(device)) place(device, e);
  };
}

/// Per device key, what stands under its dot: its nickname or the name it keeps or its setup gives it, cut short, else the shortest ending of its address, of two
/// characters or more, that no other of them shares.
function dotNames(devices) {
  const out = new Map(), ids = devices.map(d => d.id).filter(Boolean);
  for (const device of devices) {
    const name = nickOf(device.id) || labelOf(device.id) || (bare(device) ? device.name : '');
    let n = 2;
    while (n < 12 && ids.some(id => id !== device.id && id.slice(-n) === device.id.slice(-n))) ++n;
    out.set(keyOf(device), name ? name.length > 8 ? [...name].slice(0, 7).join('') + '…' : name : device.id.slice(-n));
  }
  return out;
}
/// Shows the names under the dots where they fit: each below its dot or else above it, clear of the other names and dots. First come the
/// devices in error and those with an open box, which always show one, then the pinned ones, and last those not heard from.
function nameDots() {
  const dots = [...$('map-field').children].filter(item => item.className.startsWith('dot ')), urgent = d => d.matches('.broken,.chosen'), rank = d => urgent(d) ? 0 : d.matches('.static') ? 1 : d.matches('.offline') ? 3 : 2;
  for (const d of dots) d.classList.remove('above', 'unnamed');
  const box = d => d.lastElementChild.getBoundingClientRect(), spot = d => { const r = d.getBoundingClientRect(); return { left: r.left + 14, right: r.right - 14, top: r.top + 14, bottom: r.bottom - 14, of: d }; };
  const taken = [...dots.map(spot), ...[...$('map-field').children].filter(item => item.className === 'more').map(item => item.getBoundingClientRect())], hits = (d, r) => taken.some(t => t.of !== d && r.left - 3 < t.right && t.left < r.right + 3 && r.top < t.bottom && t.top < r.bottom);
  for (const d of dots.sort((a, b) => rank(a) - rank(b))) {
    if (hits(d, box(d))) { d.classList.add('above'); if (hits(d, box(d))) { d.classList.remove('above'); if (!urgent(d)) { d.classList.add('unnamed'); continue; } } }
    const r = box(d); taken.push({ left: r.left, right: r.right, top: r.top, bottom: r.bottom, of: d });
  }
}

/// A device's dot, on the map or in the tray under it: hover or focus shows its box, a tap keeps it open; while a game is set up, a drag moves it,
/// off the map where it ends on the list.
/// What it shows is `age` milliseconds old.
let dragging = false;
function dot(device, kind, name, age = heardAge(device)) {
  const key = keyOf(device), item = element('button', '', { className: `dot ${kind} ${classOf(device)}${isNew(device) ? ' new' : ''}${found(device) ? '' : ' dim'}` });
  item.dataset.at = 'dot ' + key;
  if (!workspace.preparing() && !/ dim| broken/.test(item.className)) item.style.opacity = fade(age);
  item.setAttribute('aria-label', [nameOf(device), stateOf(device)].filter(Boolean).join(', '));
  const mark = device.id && marks().get(device.id);
  if (mark) { item.classList.add('iconed'); item.insertAdjacentHTML('afterbegin', iconSvg(mark.icon, mark.colour)); }
  item.append(element('span', name));
  const show = () => { if (!dragging && !workspace.busy() && !workspace.preparing()) openBox(key, false); }, hide = () => unpeek(key);
  item.onpointerenter = e => { if (e.pointerType === 'mouse') show(); };
  item.onpointerleave = hide; item.onblur = hide;
  item.onfocus = () => { if (item.matches(':focus-visible')) show(); };
  let from = null, ghost = null, dragged = false;
  item.onclick = () => { if (dragged) dragged = false; else if (workspace.preparing()) startPlacing(device); else openBox(key, true); };
  if (!device.id || !workspace.preparing()) return item;
  item.onpointerdown = e => { if (!e.button) { from = { x: e.clientX, y: e.clientY }; dragged = false; item.setPointerCapture(e.pointerId); } };
  item.onpointermove = e => {
    if (!from) return;
    if (!ghost) {
      if (Math.hypot(e.clientX - from.x, e.clientY - from.y) < 8) return;
      hide(); dragging = dragged = true; ghost = item.cloneNode(true); ghost.classList.add('ghost'); document.body.append(ghost); item.style.visibility = 'hidden';
    }
    ghost.style.left = e.clientX + 'px'; ghost.style.top = e.clientY + 'px';
  };
  item.onpointerup = item.onpointercancel = e => {
    from = null;
    if (!ghost) return;
    ghost.remove(); ghost = null; dragging = false; item.style.visibility = '';
    const box = $('board').getBoundingClientRect();
    const over = e.clientX >= box.left && e.clientX <= box.right && e.clientY >= box.top && e.clientY <= box.bottom;
    if (e.type === 'pointerup' && $('devices').contains(document.elementFromPoint(e.clientX, e.clientY))) { item.remove(); unplace(device.id); }
    else if (e.type === 'pointerup' && over && !$('bottom').contains(document.elementFromPoint(e.clientX, e.clientY))) place(device.id, e);
    else draw();
  };
  return item;
}
/// Puts a dot on the field, at a hundredth of its size, and `right`, `below` pixels of the screen from there.
function put(item, x, y, right = 0, below = 0) {
  item.style.left = `calc(${x}% + ${right.toFixed(1)}px * var(--u))`; item.style.top = `calc(${y}% + ${below.toFixed(1)}px * var(--u))`;
  spots.push({ x: x / 100, y: y / 100, right, below });
  $('map-field').append(item);
}

/// The fixed devices whose whole crowd is shown.
const spread = new Set();
/// Per fixed device, the slot around it of each device there.
let slots = new Map();
/// Where slot `n` is: eight in the first ring, spread out as they fill, sixteen in the next, and so on.
function slotAt(n) {
  let ring = 1;
  while (n >= 8 * ring) n -= 8 * ring++;
  return { angle: 2 * Math.PI * (ring === 1 ? [0, 4, 2, 6, 1, 5, 3, 7][n] / 8 : n / (8 * ring)) - Math.PI / 2, r: 14 + 40 * ring };
}
/// Moves the dots from where they were, so that the eye can follow.
function slide(before) {
  if (simulated || globalThis.matchMedia?.('(prefers-reduced-motion:reduce)').matches) return;
  for (const item of $('map-field').children) {
    const was = before.get(item.dataset.at), now = { left: item.style.left, top: item.style.top };
    if (was && (was.left !== now.left || was.top !== now.top)) item.animate?.([was, now], { duration: 700, easing: 'ease-in-out' });
  }
}

/// Whether the mouse is on a dot, and was moved there lately: nothing may then move under it.
let mouseAt = 0;
function aiming() { return Date.now() - mouseAt < 20000 && globalThis.matchMedia?.('(hover:hover)').matches && document.querySelector('#board .dot:hover,#board .more:hover'); }
/// Draws the dots. `quietly`: not because of anything the organizer did.
function draw(quietly = false) {
  if (dragging) return;
  if (quietly && aiming()) { for (const [key, box] of boxes) fillBox(key, box); return; }
  const field = $('map-field'), held = document.activeElement?.dataset?.at, before = new Map([...field.children].map(item => [item.dataset.at, { left: item.style.left, top: item.style.top }]));
  field.replaceChildren();
  spots.length = 0;
  const list = placements(), on = placed(), all = devices().filter(d => !bare(d) || on.has(d.id));
  const drawn = new Map(all.filter(d => workspace.preparing() || !hidden.has(keyOf(d))).map(d => [keyOf(d), d]));
  const short = dotNames([...drawn.values()]);
  for (const p of list) {
    const device = drawn.get(p.device);
    if (device) put(dot(device, (p.kind ?? 'static') + (unsentPlace(p.device) ? ' unsent' : ''), short.get(p.device)), p.x / 100, p.y / 100);
  }
  // The rest sit in rings around the fixed device they last met; where that makes a crowd, eight of them do until it is asked for.
  const fixed = new Set(list.map(p => p.device)), around = new Map(), waiting = [], kept = new Map();
  for (const [key, device] of drawn) {
    if (workspace.preparing() || fixed.has(key) || device.kind === 'root') continue;
    const there = whereabouts(device, fixed);
    if (!there || !drawn.has(there.anchor)) { waiting.push(device); continue; }
    if (!around.has(there.anchor)) around.set(there.anchor, []);
    around.get(there.anchor).push({ device, there });
  }
  for (const [anchor, met] of around) {
    const place = list.find(p => p.device === anchor), many = met.length > 9, open = !many || spread.has(anchor);
    const needed = ({ device }) => device.broken || boxes.get(keyOf(device))?.pinned || ($('live-find').value.trim() && found(device));
    // Whoever stays keeps its slot, and a newcomer takes the first free one. Only a device that is not shown moves up to one that is.
    const had = slots.get(anchor), mine = new Map(met.map(({ device }) => [device.id, had?.get(device.id)])), taken = new Set(mine.values());
    const free = () => { let n = 0; while (taken.has(n)) ++n; taken.add(n); return n; };
    met.sort((a, b) => a.device.id < b.device.id ? -1 : 1);
    for (const { device } of met) if (mine.get(device.id) === undefined) mine.set(device.id, free());
    if (!open) for (const one of met) if (mine.get(one.device.id) >= 8 && !needed(one)) {
      const n = free();
      if (n < 8) { taken.delete(mine.get(one.device.id)); mine.set(one.device.id, n); } else taken.delete(n);
    }
    kept.set(anchor, mine);
    const shown = open ? met : met.filter(one => mine.get(one.device.id) < 8 || needed(one));
    for (const { device, there } of shown) {
      const { angle, r } = slotAt(mine.get(device.id)), item = dot(device, 'mobile', short.get(keyOf(device)), there.together ? heardAge(device) : Date.now() - there.at);
      put(item, place.x / 100, place.y / 100, r * Math.cos(angle), r * Math.sin(angle));
    }
    if (many) {
      const more = element('button', open ? t('fewer') : '+' + (met.length - shown.length), { className: 'more', onclick: () => { if (!spread.delete(anchor)) spread.add(anchor); draw(); } });
      more.dataset.at = 'more ' + anchor; more.setAttribute('aria-label', t(open ? 'showFewerBy' : 'showAllBy', { n: met.length, name: shortName(anchor) }));
      put(more, place.x / 100, place.y / 100, 28, -21);
    }
  }
  slots = kept;
  slide(before);
  const unseen = devices().filter(d => d.id && hidden.has(d.id)).length;
  const key = t('mapKey') + (unseen ? ' ' + t('hidden', { n: unseen }) : '');
  $('map-key').title = key; $('map-key').setAttribute('aria-label', key); $('map-key').classList.toggle('on', !!unseen);
  $('map-unlocated').replaceChildren(...waiting.filter(found).map(device => dot(device, 'waiting', short.get(keyOf(device)))));
  $('tray').hidden = !waiting.some(found);
  $('tray').firstElementChild.textContent = t('noPlaceYet', { n: waiting.filter(found).length });
  if (at.fitted && !at.stay && !allSeen()) home(); else nameDots();
  for (const key of [...boxes.keys()]) {
    const still = boxes.get(key);
    if (!still.pinned && peeked !== key && !heldAt('dot ' + key)?.matches(':hover,:focus-visible') && held !== 'dot ' + key) { still.el.remove(); boxes.delete(key); } else fillBox(key, still);
  }
  $('no-picture').hidden = !!currentMap()?.image;
  if (held) heldAt(held)?.focus();
}

let imageKey = '';
async function showImage(map) {
  const image = map?.image;
  const key = image ? map.id + ':' + image.type + ':' + image.size + ':' + workspace.state().revision : '';
  if (key === imageKey) return;
  const field = $('map-field');
  if (!image) { imageKey = key; field.style.backgroundImage = ''; at.ratio = 4 / 3; if (at.fitted) home(); else show(); return; }
  const result = await workspace.read({ op: 'map-image', id: map.id });
  if (!result?.artifact) return;
  imageKey = key;
  const bytes = Uint8Array.from(result.artifact.match(/../g), h => parseInt(h, 16));
  const url = URL.createObjectURL(new Blob([bytes], { type: image.type }));
  const picture = new Image();
  picture.onload = () => {
    const ratio = picture.naturalWidth / picture.naturalHeight;
    // Read again after every change of the workspace, it must not move the map then.
    if (ratio === at.ratio) return;
    at.ratio = ratio; if (at.fitted) home(); else show();
  };
  picture.src = url;
  field.style.backgroundImage = `url(${url})`;
}

/// Scales the chosen picture down and re-encodes it as JPEG until it fits the workspace's 32 KiB.
async function uploadImage() {
  const file = $('map-image').files[0];
  $('map-image').value = '';
  if (!file) return;
  workspace.notice(t('addingPicture'));
  await new Promise(done => setTimeout(done, 50));
  try {
    const bitmap = await createImageBitmap(file);
    const canvas = document.createElement('canvas');
    for (let side = 1600; side >= 200; side = Math.round(side * 0.75)) {
      const scale = Math.min(1, side / Math.max(bitmap.width, bitmap.height));
      canvas.width = Math.max(1, Math.round(bitmap.width * scale)); canvas.height = Math.max(1, Math.round(bitmap.height * scale));
      canvas.getContext('2d').drawImage(bitmap, 0, 0, canvas.width, canvas.height);
      for (const quality of [0.8, 0.6, 0.4]) {
        const blob = await new Promise(resolve => canvas.toBlob(resolve, 'image/jpeg', quality));
        if (blob && blob.size <= imageBytes) {
          const hex = Array.from(new Uint8Array(await blob.arrayBuffer()), b => b.toString(16).padStart(2, '0')).join('');
          return saveMap(hex, 'image/jpeg');
        }
      }
    }
    workspace.notice(t('pictureDetailed'), true);
  } catch (error) { workspace.notice(t('pictureUnread', { error: error.message }), true); }
}

/// What the pages say, per language, under the same keys in each: English, and Czech. What is in {braces} is filled in. Where a number
/// decides the form, there is one per form (Intl.PluralRules). The names of games, classes and values are the games' own. The glossary
/// is in docs/admin-internals.md.
export const texts = { en: {
  title: 'Tet · Organizer', loading: 'Loading…', close: 'Close', cancel: 'Cancel', details: 'Details', parameters: 'Parameters', more: 'More', copy: 'Copy', export: 'Export',
  inOther: 'Česky', otherCode: 'CZ', themeAuto: 'Colours: as the device', themeLight: 'Colours: light', themeDark: 'Colours: dark',
  sharedN: 'value {n}', eventN: 'event {n}', sharedValue: 'changes in play', warned: 'The game’s own check objects.',
  conflicts: 'To decide', conflictsN: '{n} to decide', fixedN: 'Fixed · {n}', conflictFix: 'Put the game’s fix in its place', conflictLeave: 'Leave it as it is', conflictBack: 'Take the fix back', fix: 'Fix', keep: 'Keep', fixDoes: 'Fix: the game’s own remedy for “{event}” takes its place', fixTo: 'Fix: {values}', fixNothing: 'Fix: changes nothing now', allOf: 'All like this: {event} · {n}', fixedOf: 'Fixed: {what}.', keptOf: 'Kept: {what}.', willKeep: 'Stays as it is', setSince: 'It has been changed since, so it stays as it is.',
  technical: 'Technical', notSent: 'not sent', stillIn: 'not taken out yet', sendAgain: 'Send it again', itsPlace: 'its place', cardNumber: '{name}: a number, 0 to {max}', atLeast: '{name}: needed at least {bound} then, is {now} now', atMost: '{name}: needed at most {bound} then, is {now} now', fixesItself: 'fixes itself soon', unneeded: 'no longer needed', earlier: '{ago} ago',
  params: 'Game values', paramRange: '{min} to {max}', setValue: 'Set', valueSet: '{name}: {was} → {now}.',
  // The bar.
  devices: 'Devices', game: 'Game', map: 'Map', setUp: 'Set up', gameToPlay: 'Game to play', playsWithout: 'Game to play: plays without the last change to its setup', pauseToChoose: 'Pause the game to choose another',
  settingUp: 'Setting up', connectingNow: 'Connecting…', notConnected: 'Not connected', noGameYet: 'No game yet', stopped: 'Stopped', running: 'Running', paused: 'Paused', isReady: 'Ready',
  oneStopped: '{name} stopped', oneRunning: '{name} is running', onePaused: '{name} is paused', oneReady: '{name} is ready', oneThere: '{name} is on the root', again: 'Connected again.', notRepeated: 'The last command was not repeated.', old: '{n} s old',
  connected: 'Connected. Check again', connecting: 'Connecting', connect: 'Connect to the root', makeReady: 'Make ready', start: 'Start', resume: 'Resume', pause: 'Pause', newSession: 'New session',
  gripTitle: 'Drag to make it wider or narrower. Double-click: back to the usual width.', switchTitle: 'Prepare or play', sidePrepare: 'Prepare', sideGame: 'Play', backToGame: 'Back to the game', doneSettingUp: 'Done setting up', setUpNext: 'Set up the next game', setUpGame: 'Set up a game',
  whyBack: 'go back to the game first', whySetUp: 'set up a game first', whyRunning: 'a game is running', whyReady: 'it is ready', whyNotConnected: 'not connected', whyNoGame: 'make a game ready first', whyStopped: 'it has stopped: make a new session', whyNothing: 'nothing to play again', whyPause: 'pause the game first', whyNotStarted: 'this one has not started yet', whyProvisioning: 'end provisioning first',
  schedule: 'Schedule', noSchedule: 'The game has no schedule of its own.', nextStep: 'Next step now', nextNone: 'no step is prepared', nextQ: 'Do the next step of {name} now: {step}?', nextNow: 'Now', stepDoneNow: 'Done: {step}.',
  later: 'Start or pause later', laterMinutes: 'Minutes from now', startInQ: 'Start {name} in {time}?', pauseInQ: 'Pause {name} in {time}?', startsIn: 'Starts in {time}.', pausesIn: 'Pauses in {time}.', minutes: { one: '{n} minute', other: '{n} minutes' },
  actStart: 'Start', actPause: 'Pause', actProvision: 'Provisioning', actProvisioned: 'End of provisioning', actSend: 'Game event', stepNamed: '{n}. {action}',
  clockGame: '{time} of play', clockAfter: '{time} after the step before', clockSince: '{time} after the first start', byHand: 'Scheduled by hand',
  stateDone: 'Done', statePrepared: 'Prepared: every device does it by its own clock', stateWaiting: 'Waiting: its time is not known yet', stateSkipped: 'Skipped', doneAt: 'done {time}', skippedAt: 'skipped {time}', inTime: 'in {left} · {time}',
  skipStep: 'Skip this step', skipQ: 'Skip {step}? It counts as done, without being done.', skip: 'Skip', skippedNow: 'Skipped: {step}.',
  lastingNamed: 'Lasting event {n}', lastingTitle: 'A lasting game event: every device ends it by its own clock', endsIn: 'ends in {left} of play', endEvent: 'End it now', endEventQ: 'End lasting event {n} now, on every device?', endIt: 'End it', endedNow: 'Ended.', extendEvent: 'A minute longer', extendEventQ: 'Make lasting event {n} last a minute of play longer?', extendIt: 'Longer', extendedNow: 'A minute longer.',
  cancelEntry: 'Call this off', cancelStartQ: 'Call off the start at {time}?', cancelPauseQ: 'Call off the pause at {time}?', cancelIt: 'Call off', keepIt: 'Keep it', calledOff: 'Called off.', leftTitle: 'Game time left until the scheduled pause',
  provision: 'Provisioning', endProvisioning: 'End provisioning', provisioning: 'Provisioning', provisionQ: 'Prepare cards and devices of {name}? No rules run.', endProvisionQ: 'End provisioning of {name}? It stays paused.', setValues: 'Set', valuesSet: 'Sent.', noFields: 'Values have no names: add the names file.',
  warnings: 'Warnings', warningsN: { one: '{n} warning', other: '{n} warnings' }, rootSays: 'The root says', warnTimeline: 'Too many messages to everyone', warnTimelineWhy: 'Not sent: {n}. The rest of the game works.', warnRoom: 'The root may run out of room', warnRoomWhy: 'It has room for about {hours} h, and the game is to take {expected} h. Once it is full, the game stops.',
  warnHold: 'Something in the game is not as it should be', warnHoldWhy: '{name}. The game goes on. Its designer knows what it means.', warnThrew: 'One of the game’s own checks does not work', warnUnchecked: 'The game’s own checks do not run', warnUncheckedWhy: 'It goes on without them. {why}',
  stoppedItself: 'The game has stopped by itself. Make a new session to play on.', needsLook: 'Needs a look', errorIs: 'Error: {error}', noError: 'none', errorStorageFull: 'Storage is full', errorJournal: 'Its record of the game is damaged', errorClock: 'The game ran too long', errorRequests: 'Too many exchanges', errorSetup: 'Its setup does not fit the game', errorPackage: 'The game cannot be loaded', errorMemory: 'Out of memory', errorLogic: 'A fault in the game itself', errorInternal: 'A fault inside the root', brokenMany: { one: '{n} device', other: '{n} devices' },
  // What it asks.
  startQ: 'Start {name}?', resumeQ: 'Resume {name}?', pauseQ: 'Pause {name}?', newSessionQ: 'New session of {name}?', replaceQ: 'Replace {name}?', replace: 'Replace', needsFullRoot: 'This game needs a full root, and this root is a partial one. A full root is an S3 root, or the admin service running the root itself with this board as its radio.', makeRadioLoss: 'It stops playing as an ordinary device, and becomes the radio of the root on this computer.', makeRootQ: 'Make this device the root?', theRoot: 'The root', useAsRoot: 'Use as root', useAsGateway: 'Use as gateway: this computer is the root', useAsGatewayPlay: 'Use as gateway and play: this computer is the root, and the device plays too', makeGatewayQ: 'Make this board the gateway?', makeGateway: 'Make it the gateway', makeGatewayPlayQ: 'Make this board a gateway that plays?', makeGatewayPlay: 'Make it a gateway that plays', makePlayLoss: 'It restarts, becomes the radio of the root on this computer, and plays on as an ordinary device.', isRoot: 'Root', isGateway: 'Gateway', isGatewayPlay: 'Gateway that plays', isOrdinary: 'Ordinary device', fullRoot: 'can be a full root', rootFixed: 'The root changes only before a game is made ready.', rootMissing: 'unplugged', rootAwaited: 'The root is unplugged. A game is made ready on it, so no other device is taken: plug the same one in again.', forgetRoot: 'Stop waiting', forgetRootQ: 'Stop waiting for {mac}?', forgetRootLoss: 'The game made ready on it stays on that board. A new root starts without it.', forgetGatewayLoss: 'The game made ready stays on this computer, and a new gateway takes it up. A board used as the root starts without it.', noDevice: 'No device at the USB answers. Connect one.', lookAgain: 'Look again', makeRoot: 'Make it the root', makeRootLoss: 'It stops playing as an ordinary device. A game it ran as the root before is gone.', notRoot: 'The device at the USB is not the root. Pick the root under Prepare.', installQ: 'Install {name}, revision {n}?', install: 'Install',
  startWithout: { one: '{n} device has no class.', other: '{n} devices have no class.' }, withoutChange: 'Without the last change to its setup.', progressLost: 'All progress so far is lost.', itsProgressLost: 'All its progress is lost.', installNote: 'New sessions will use it.',
  deletePrepared: 'Delete', deletePreparedQ: 'Delete {name}?', delete: 'Delete',
  discardQ: 'Discard unsaved setup edits?', readyUnsavedQ: 'Make the last saved setup ready? Unsaved edits are not included.', exportUnsavedQ: 'Export the last saved setup? Unsaved edits are not included.',
  deleteMapQ: 'Delete the map {name}? Its placements and picture go with it.', deleteSharedQ: 'Delete the map {name}? Its placements and picture go with it. The running game shows it.', newMapQ: 'Name of the new map', nicknameQ: 'Nickname for {name}, only in this browser, for this session. Leave it empty for none.',
  // What it says.
  saved: 'Saved.', exported: 'Exported.', chooseWhere: 'Choose where to save it.', nameFilledIn: 'Game name filled in.', preparedGoesOn: 'Prepared. {name} goes on.', preparedConnect: 'Prepared. Connect the root, then make it ready.', ready: 'Ready.', readyGame: 'Ready: {name}, revision {n}.', sessionRead: 'Session read.', gameInstalled: 'Game installed.', linked: 'Linked.', namesSaved: 'Names file saved.', addingPicture: 'Adding the picture…',
  unsavedBack: 'Your unsaved setup is back. Save it, or press New setup to drop it.', unsavedBackCopy: 'Your unsaved setup is back, as a copy: the setup was changed elsewhere meanwhile. Save it, or press New setup to drop it.',
  stepConnect: 'Connecting to the root', stepGame: 'Looking for the game on the root', stepUpload: 'Sending the setup', stepCreate: 'Creating the session',
  // Linking classes.
  tooFew: { one: '{class}: {n} device, it expects at least {min}.', other: '{class}: {n} devices, it expects at least {min}.' }, tooMany: { one: '{class}: {n} device, it expects at most {max}.', other: '{class}: {n} devices, it expects at most {max}.' }, noClass: 'No class', waiting: 'Waiting for a class', joining: 'Joining…', itsClass: 'Its class in the game', classOfOne: 'Class of {name}', changeClassQ: 'Change class?', changeClass: 'Change', startsOver: { one: '{n} device starts over. What it played is lost.', other: '{n} devices start over. What they played is lost.' }, noRootNow: 'The root is not connected', tickOne: 'Choose {name}', tickAll: 'Choose all', showAll: 'All', tickSome: 'Tick devices to give a class', giveIcon: { one: 'Map icon for {n} device', other: 'Map icon for {n} devices' }, iconsNeedSetup: 'Map icons need a game in preparation', giveIconDo: 'Give them this icon', iconNone: 'No icon, a plain dot', iconColourOwn: 'Another colour', iconGiven: { one: 'Map icon given to {n} device.', other: 'Map icon given to {n} devices.' }, iconTaken: { one: 'Map icon taken from {n} device.', other: 'Map icon taken from {n} devices.' }, colourRed: 'Red', colourBlue: 'Blue', colourGreen: 'Green', colourYellow: 'Yellow', colourOrange: 'Orange', colourPurple: 'Purple', colourBlack: 'Black', colourWhite: 'White', iconFlag: 'Flag', iconStar: 'Star', iconHouse: 'House', iconTree: 'Tree', iconCross: 'Cross', iconCircle: 'Circle', iconTriangle: 'Triangle', iconSquare: 'Square', iconDiamond: 'Diamond', iconHeart: 'Heart', iconSkull: 'Skull', iconShield: 'Shield', iconKey: 'Key', iconEye: 'Eye', iconBolt: 'Bolt', iconCrown: 'Crown', notAll: '{class}: not {types}', giveClass: { one: 'Class for {n} device…', other: 'Class for {n} devices…' }, blink: 'Blink, to see which they are', marked: 'Marked “{name}”', colourIs: 'colour {n}', markingIs: 'marking {n}', colour: 'Colour', marking: 'Marking', cardId: 'or UID', guestClass: 'What it plays', guests: 'Guests', addGuest: 'Add a guest, such as a card. It loads the game anew', guestRemove: 'Remove', guestsLocked: 'Guests can be added only before the start', noGuests: 'This game has no guests.', blinkOne: 'Blink {name}', reloading: 'Loading the game anew on every device…', reloaded: 'Loaded anew: the devices are joining.', undo: 'Undo', givenOne: '{name}: {class}.', given: { one: '{n} device: {class}.', other: '{n} devices: {class}.' }, putBack: { one: '{n} device put back.', other: '{n} devices put back.' }, missedSome: 'Not given to {names}.',
  lastRead: 'Not connected. As it was at {time}.', needsGame: 'Devices show here once a game is ready.', connectForGames: 'Connect the root to see its games.', gamesLater: 'The games on the root show once none is running.', notOnRoot: 'Places and names are kept in the game on the root. Connect it and make a game ready first.', cannotLink: 'This root cannot link classes: its program is too old.', nicknameSetup: 'Nickname', left: '{n} left', nicknameSetupQ: 'Nickname for {name}, in every session of this setup. Leave it empty for none.', olderSetup: 'The root has a newer version of this setup. Copy the setup, save it under another name and make that ready.',
  // What went wrong.
  changedMeanwhile: 'The game changed meanwhile, so nothing was sent.', pauseFirst: 'A game is running. Pause it first.', tooManySessions: 'This game already had 16 sessions. Make the setup ready again.', noSuchGame: 'The root does not have the game “{name}”. Install it from its file.',
  outdated: 'This setup was changed elsewhere since you began. Yours is now a copy: press Save setup to keep it.', otherPage: 'Another page changed this just now. Try again.', failed: 'Operation failed', serviceSilent: 'The organizer’s service does not answer. See that it runs.', stillHere: 'What you typed is still here.', cannotOpen: 'Cannot open workspace: {error}',
  packageSize: 'A game file is at most 64 KiB and not empty.', packageUnread: 'Cannot read the game file: {error}', installPerhaps: 'It is not certain that it was installed. Do not install it again before looking at the games on the root.', sessionNotSaved: 'The session is on the root but could not be saved here.', sessionNotSavedDo: 'Do not make it ready again: reload the page, then link it under Details, Technical.',
  perhaps: 'The last command may or may not have worked, and was not repeated: look before trying again.', noAnswer: 'No answer from the service that talks to the root. See that it runs.', refused: 'The root refused: {why}.', unclear: 'The root did not answer clearly. Check its cable: it connects by itself.', unclearUsb: 'The root did not answer clearly. Check its cable, then press “USB root” in the app.',
  plugIn: 'Plug the root in, then press the plug and choose it.', noUsb: 'This browser cannot reach a root over USB: open the page in another, or a newer one.', notSecure: 'The browser lets a page reach a root over USB only at an https:// address: open it there.',
  noAnswerUsb: 'The root did not answer. Press the plug; if that does not help, open the page again.', portTaken: 'The root is there, but does not open. Another page or program may be using it: close that.', otherRoot: 'This is another root than before!', worksOffline: 'Works offline', notOffline: 'Does not work offline yet',
  toFlasher: 'Flasher: firmware for devices', flasherQ: 'Open the flasher?', flasherLoses: 'This page lets go of the root. The game on it goes on.', openFlasher: 'Open the flasher',
  saveAll: 'Save everything to a file', loadAll: 'Load everything from a file', loadAllQ: 'Replace everything here by what is in the file?', loadAllLoses: 'All setups, games and maps of this browser are lost.', notEverything: 'This file does not hold everything: it is damaged, or of another kind.',
  rootChanged: 'The root changed since the page last read it, so nothing was sent. Look before trying again.', noRoot: 'This service has no root. Plug the root in, stop the service, and start it again naming the root’s port, for example /dev/ttyACM0.', noRootUsb: 'No root is connected. Plug it in, then press “USB root” in the app.', noGameLoaded: 'No game is on the root yet. Press Make ready.',
  namesSize: 'A names file is at most 16 KiB.', pictureDetailed: 'The picture is too detailed to fit.', pictureUnread: 'Cannot read the picture: {error}', mapDeleted: 'Another page deleted this map.',
  lineDevices: 'Devices, line {n}: ', lineCards: 'Cards, line {n}: ', notCard: '“{word}” is not a card: start with uid=, colour= or marking=.', notDevice: '“{word}” is not a device: start with name=, colour=, marking=, manual or a 12-digit address.', needsClass: 'say what the card plays in the game, as in “{word} truck”.', notValue: '“{word}” is not a value: write key=number, after the class if there is one.', already: '“{word}” is already on line {n}.',
  // The devices.
  find: 'Find', findTitle: 'Name, address or value', device: 'device', classN: 'class {n}', fieldN: 'field {n}', valueN: 'value {n}', notHereYet: 'Not here yet', nobodyMatches: 'Nobody matches “{typed}”.', nobodyYet: 'Nobody yet.', nobodyYetSetting: 'Nobody yet. Devices show here once they join.', reading: 'Reading…', switchOn: 'Switch a device on: it joins by itself.', switchOnTitle: 'Within radio reach of the root, or of a device that has joined. One that says “unassigned” has not been told what it plays.',
  heardOf: '{n} of {all} heard from in the last 4 minutes', allHeard: 'All heard from in the last 4 minutes', onMap: '■ On the map', notJoined: 'Not joined yet', new: 'new', dragHint: 'Drag onto the map what stays there.', notHeard: 'Not heard', heardAgo: 'Heard {ago} ago',
  stoppedBy: 'Stopped: {error}.', missed: { one: '{n} meeting missed: places may be wrong.', other: '{n} meetings missed: places may be wrong.' }, unnamed: 'Values have no names: add the names file.', readAt: 'Read {time}.', asItWas: 'As it was at {time}', asOf: 'As of {time}.', cannotWatch: 'Partial root: it says who joined, not how they play.', cannotWatchWhy: 'Only a full root keeps views of every device; a partial root keeps none.',
  nickname: 'Nickname', nicknameTitle: 'Nickname, in this browser and for this session', gone: 'No longer in the game.', lostTrack: 'What it does is not seen until a new session. It plays on.', placeUnknown: 'Place not known', withOne: 'With {name}', withSince: 'With {name}, {since}', lastSeen: 'Last seen at {name}, {since} ago', lastSeenOnce: 'Last seen at {name}, some time ago',
  // The map.
  board: 'Map of the playing field', zoomIn: 'Zoom in (Ctrl + scroll)', zoomOut: 'Zoom out (Ctrl + scroll)', wholeMap: 'Show the whole map', addPicture: 'Add a map picture', trayTitle: 'They have met nothing on the map yet. Click to show all.', noPlaceYet: 'No place yet · {n}', mapKey: 'Square: stays there. Round: by the one it last met, fainter the longer ago.', hidden: { one: '{n} hidden.', other: '{n} hidden.' }, showOnMap: 'Show on the map', showOneOnMap: 'Show on the map: {name}', fewer: 'Fewer', showFewerBy: 'Show fewer by {name}', showAllBy: 'Show all {n} by {name}', clickWhere: 'Click where {name} stands', placingTitle: 'Or move the map with the arrows and press Enter. Delete takes it off.', playingField: 'Playing field',
  // Setting up.
  listGames: 'Read the games on the root again', installFile: 'Install a game from a file, or open a bundle', exportBundle: 'Export bundle: the game and all its setups', bundleNoGame: 'The root does not have {name}: install it there first.', bundleConnect: 'Connect the root, then open the bundle again.', bundleExportConnect: 'Connect the root that plays the game, then export again.', bundleOtherGame: 'The setup {name} of the bundle is not for its game, {game}.', bundleReadyQ: 'Install {name}, revision {n}, and make {setup} ready?', bundleLoses: '{name} on the root is replaced: all its progress is lost.', bundleNotPlayed: 'The root plays another build of {name}: revision {n} of the bundle is not the newest there.', notBundle: 'This is not a Tet bundle.', newerBundle: 'This bundle is of version {n}, newer than this Tet knows: update Tet.', olderBundle: 'This bundle is of version {n}, older than this Tet reads: export it again.', bundleGame: 'The game of this bundle is missing, or larger than 64 KiB.', bundleNames: 'The names in this bundle are not of its game, or are not a names file of at most 16 KiB.', namesNotKept: 'The game is here, but its values are only numbered, as its names could not be kept: {error}', bundleTooLarge: 'This bundle is too large: a bundle is at most 4 MiB. Export it with fewer map pictures.', bundleExported: 'Exported: {name}.', bundleSetup: 'A setup of this bundle is broken.', namesFile: 'Names file of the game (names.txt): shows values by name', installRoot: 'Install on the root', noGames: 'No games on this root yet: install one from its file.', noGamesApp: 'No games on this root yet: ▶ in the bar installs the game and plays it.', revision: 'Revision {n}', nameRevision: '{name}, revision {n}',
  newSetup: 'New setup', loadSetup: 'Load a setup file (setups/1.json from tet build)', notSetupFile: 'This is not a setup file of tet build.', editSetup: 'Edit setup', saveSetup: 'Save setup', saveSetupTitle: 'Nothing is sent to devices', copyOf: '{name} (copy)', setupName: 'Setup name', setupNameAs: 'Saturday woodland game', setupNumber: 'Number', setupNumberTitle: 'Devices know the setup by this number. Empty: the lowest free one', gameName: 'Game name', gameNameAs: 'The game’s name on the root', gameValues: 'Game values', deviceRows: 'Devices with their own values', deviceRow: 'One device per line', cardRows: 'Cards with their own values', cardRow: 'Cards, one row per line',
  howTo: 'How to write them', howValues: 'Game values are optional key=value pairs (whole numbers) that every device and card reads.', howDevice: 'A device is its 12-digit address, or name= and the name it keeps (1 to 12 letters, digits, - or _); then, if it should not play the class it declares itself, the class; then key=value pairs. An address row wins over a name row. Up to 32 devices.', howCard: 'A card is uid= and 12 digits, or colour= and/or marking= from its label; then always what it plays, such as truck; then key=value pairs. The first matching row counts, uid= before the rest. Up to 32 rows.', howCheck: 'The root checks the setup against the game when the session is created.',
  picture: 'Background picture', removePicture: 'Remove the picture', newMap: 'New map', deleteMap: 'Delete this map', mapShared: 'The running game shows this map too.',
  gamesOf: { one: '{n} game', other: '{n} games' }, readyAgain: 'Make ready again', exportReady: 'Export as it was made ready', underName: 'Under another name', setupToPlay: 'Setup to play', nameForIt: 'Name for it', nameForItAs: 'Morning round', readyAsIs: 'Takes the setup as it is now; later edits do not change it', sessionCount: { one: '{n} session', other: '{n} sessions' }, lacksChange: 'Without the last change', lacksChangeTitle: 'Made before the last change to its setup: it plays without it', planning: 'Planning number', planningTitle: 'A note for you (the draft seed). It is not sent to devices.', cards: 'Cards:',
  // The details.
  root: 'Root', session: 'Session', liveView: 'Live view', sentSetup: 'Sent setup', keepRefreshing: 'Keep refreshing', refreshNow: 'Refresh now', linkSession: 'Link a session made elsewhere', linkSessionTitle: 'For a session on the root that was not saved here: choose its game in the bar, read the session, then link it. Do not make it ready again.', readSession: 'Read the session', linkIt: 'Link to the session',
  notPreparedHere: 'A game that was not prepared here', gameOnRoot: 'the game on the root', noSessionRead: 'No session read yet.', nothingSent: 'Nothing sent from this page yet.', storedSetup: 'Stored setup {id}', sessionIs: 'Session {session}\nRoot {root}\nGame {game} · Setup {setup}', rootIs: 'Root {mac}\nSession {session} · Setup {setup}\nSequence {seq}\n{state} · Error: {error}\nRead {time}', idle: 'Paused or idle', rootUnknown: 'Not known. Connect before sending anything.', liveIs: 'Root {mac} · Session {session} · {name} revision {n}, game {game}\nRead {time}',
  object: 'Object {id}', packageIs: 'Object {id} · {size} bytes\nRequires {root} root\nTet format {format}', formatMismatch: 'This game needs Tet format {game}; the root has {root}: reflash the root with the Tet of the game, or rebuild the game with the Tet of the root.', noFormat: 'an older Tet without a format', cardClass: '{name} (card)', noAdapters: 'no device adapters',
  browserData: 'Browser workspace', serviceData: 'Service workspace', inBrowser: 'Stored in this browser. Clearing site data removes this workspace.', inService: 'Stored by the local service on disk.', toService: 'Use service storage →', toBrowser: 'Use browser storage →', dataRevision: 'Workspace revision {n}',
  // The app that holds the page (docs/app.md).
  changedHere: 'changed here', changedHereTitle: 'Changed in Prepare: a patch on the game’s own setup, which stays until the game’s setup changes', resetSetup: 'Back to the game’s setup', resetSetupQ: 'Back to the game’s setup {name}?', reset: 'Back', resetLoses: 'What was changed here is lost.',
  setupReset: 'The game’s setup {name} changed, so what was changed here was dropped.', runConnect: 'Connect the root, then Build and run again.', testOf: '{name} · test', testStarted: 'The test session runs.', otherBuild: 'The root plays another build of {name}, revision {n}: raise the revision in game.build.json, then Build and run again.',
  discardTestQ: 'Throw away the test session?', discardRealQ: 'Throw away {name}?', discard: 'Throw away', discardLoses: 'Its journal is lost: what was played cannot be loaded again.', dontAsk: 'Don’t ask again',
}, cs: {
  title: 'Tet · Organizátor', loading: 'Načítám…', close: 'Zavřít', cancel: 'Zrušit', details: 'Podrobnosti', parameters: 'Parametry', more: 'Více', copy: 'Kopírovat', export: 'Exportovat',
  sharedN: 'hodnota {n}', eventN: 'událost {n}', sharedValue: 'mění se hrou', warned: 'Kontrola hry s tím nesouhlasí.',
  conflicts: 'K rozhodnutí', conflictsN: 'K rozhodnutí: {n}', fixedN: 'Opraveno · {n}', conflictFix: 'Místo toho použít opravu ze hry', conflictLeave: 'Nechat to, jak to je', conflictBack: 'Vzít opravu zpět', fix: 'Opravit', keep: 'Nechat', fixDoes: 'Oprava: místo toho platí, co hra dělá, když „{event}“ neplatí', fixTo: 'Oprava: {values}', fixNothing: 'Oprava: teď nic nezmění', allOf: 'Všechna taková: {event} · {n}', fixedOf: 'Opraveno: {what}.', keptOf: 'Necháno: {what}.', willKeep: 'Zůstane, jak to je', setSince: 'Mezitím se to změnilo, tak to zůstává, jak to je.',
  technical: 'Technické', notSent: 'neodesláno', stillIn: 'ještě není odebraná', sendAgain: 'Poslat znovu', itsPlace: 'místo', cardNumber: '{name}: číslo od 0 do {max}', atLeast: '{name}: bylo potřeba aspoň {bound}, teď je {now}', atMost: '{name}: smělo být nejvýš {bound}, teď je {now}', fixesItself: 'brzy se opraví samo', unneeded: 'už není potřeba', earlier: 'před {ago}',
  params: 'Hodnoty hry', paramRange: '{min} až {max}', setValue: 'Nastavit', valueSet: '{name}: {was} → {now}.',
  inOther: 'English', otherCode: 'EN', themeAuto: 'Barvy: podle zařízení', themeLight: 'Barvy: světlé', themeDark: 'Barvy: tmavé',
  devices: 'Zařízení', game: 'Hra', map: 'Mapa', setUp: 'Příprava', gameToPlay: 'Vybraná hra', playsWithout: 'Vybraná hra: hraje se bez poslední změny přípravy', pauseToChoose: 'Jinou hru vyberete, až tuhle pozastavíte',
  settingUp: 'Příprava', connectingNow: 'Připojuji…', notConnected: 'Nepřipojeno', noGameYet: 'Zatím bez hry', stopped: 'Zastaveno', running: 'Běží', paused: 'Pauza', isReady: 'Připraveno',
  oneStopped: '{name}: zastaveno', oneRunning: '{name}: běží', onePaused: '{name}: pauza', oneReady: '{name}: připraveno', oneThere: '{name}: v ústředně', again: 'Znovu připojeno.', notRepeated: 'Poslední příkaz se znovu neposlal.', old: '{n} s staré',
  connected: 'Připojeno. Ověřit znovu', connecting: 'Připojuji', connect: 'Připojit ústřednu', makeReady: 'Připravit ke hře', start: 'Spustit', resume: 'Pokračovat', pause: 'Pozastavit', newSession: 'Nová relace',
  gripTitle: 'Tažením rozšíříte nebo zúžíte. Dvojklik: zpět na běžnou šířku.', switchTitle: 'Příprava nebo hra', sidePrepare: 'Příprava', sideGame: 'Hra', backToGame: 'Zpátky ke hře', doneSettingUp: 'Hotovo', setUpNext: 'Připravit další hru', setUpGame: 'Připravit hru',
  whyBack: 'nejdřív se vraťte ke hře', whySetUp: 'nejdřív připravte hru', whyRunning: 'nějaká hra běží', whyReady: 'už je připravená', whyNotConnected: 'ústředna není připojená', whyNoGame: 'nejdřív připravte hru', whyStopped: 'hra se zastavila, založte novou relaci', whyNothing: 'není co hrát znovu', whyPause: 'nejdřív hru pozastavte', whyNotStarted: 'tahle relace ještě nezačala', whyProvisioning: 'nejdřív ukončete nastavování',
  schedule: 'Plán', noSchedule: 'Hra nemá vlastní plán.', nextStep: 'Další krok hned', nextNone: 'žádný krok není připravený', nextQ: 'Udělat další krok hry {name} hned: {step}?', nextNow: 'Hned', stepDoneNow: 'Hotovo: {step}.',
  later: 'Spustit nebo pozastavit později', laterMinutes: 'Minut od teď', startInQ: 'Spustit hru {name} za {time}?', pauseInQ: 'Pozastavit hru {name} za {time}?', startsIn: 'Spustí se za {time}.', pausesIn: 'Pozastaví se za {time}.', minutes: { one: '{n} minutu', few: '{n} minuty', other: '{n} minut' },
  actStart: 'Spuštění', actPause: 'Pauza', actProvision: 'Nastavování', actProvisioned: 'Konec nastavování', actSend: 'Událost hry', stepNamed: '{n}. {action}',
  clockGame: '{time} hry', clockAfter: '{time} po předchozím kroku', clockSince: '{time} od prvního spuštění', byHand: 'Naplánováno ručně',
  stateDone: 'Hotovo', statePrepared: 'Připraveno: každé zařízení to udělá podle svých hodin', stateWaiting: 'Čeká: jeho čas ještě není známý', stateSkipped: 'Přeskočeno', doneAt: 'hotovo {time}', skippedAt: 'přeskočeno {time}', inTime: 'za {left} · {time}',
  skipStep: 'Přeskočit tento krok', skipQ: 'Přeskočit krok {step}? Počítá se jako hotový, ale neudělá se.', skip: 'Přeskočit', skippedNow: 'Přeskočeno: {step}.',
  lastingNamed: 'Trvající událost {n}', lastingTitle: 'Trvající událost hry: každé zařízení ji ukončí podle svých hodin', endsIn: 'skončí za {left} hry', endEvent: 'Ukončit hned', endEventQ: 'Ukončit trvající událost {n} hned na všech zařízeních?', endIt: 'Ukončit', endedNow: 'Ukončeno.', extendEvent: 'O minutu déle', extendEventQ: 'Prodloužit trvající událost {n} o minutu hry?', extendIt: 'Prodloužit', extendedNow: 'O minutu déle.',
  cancelEntry: 'Odvolat', cancelStartQ: 'Odvolat spuštění v {time}?', cancelPauseQ: 'Odvolat pauzu v {time}?', cancelIt: 'Odvolat', keepIt: 'Ponechat', calledOff: 'Odvoláno.', leftTitle: 'Zbývající čas hry do naplánované pauzy',
  provision: 'Nastavování', endProvisioning: 'Ukončit nastavování', provisioning: 'Nastavování', provisionQ: 'Nastavit karty a zařízení hry {name}? Pravidla neběží.', endProvisionQ: 'Ukončit nastavování hry {name}? Zůstane pozastavená.', setValues: 'Nastavit', valuesSet: 'Odesláno.', noFields: 'Hodnoty nemají názvy: přidejte soubor s názvy.',
  warnings: 'Varování', warningsN: { one: '{n} varování', few: '{n} varování', other: '{n} varování' }, rootSays: 'Ústředna hlásí', warnTimeline: 'Příliš mnoho zpráv pro všechny', warnTimelineWhy: 'Neodeslaných: {n}. Zbytek hry funguje.', warnRoom: 'Ústředně možná dojde místo', warnRoomWhy: 'Vystačí asi na {hours} h a hra má trvat {expected} h. Až dojde, hra se zastaví.',
  warnHold: 'Něco ve hře není, jak má být', warnHoldWhy: '{name}. Hra běží dál. Co to znamená, ví její autor.', warnThrew: 'Jedna z kontrol, které hra má, nefunguje', warnUnchecked: 'Hra se sama nekontroluje', warnUncheckedWhy: 'Jinak běží dál. {why}',
  stoppedItself: 'Hra se sama zastavila. Dál se dá hrát v nové relaci.', needsLook: 'Potřebuje pomoc', errorIs: 'Chyba: {error}', noError: 'žádná', errorStorageFull: 'Úložiště je plné', errorJournal: 'Záznam hry je poškozený', errorClock: 'Hra trvá moc dlouho', errorRequests: 'Příliš mnoho výměn', errorSetup: 'Příprava nesedí ke hře', errorPackage: 'Hra nejde načíst', errorMemory: 'Došla paměť', errorLogic: 'Chyba ve hře samotné', errorInternal: 'Chyba uvnitř ústředny', brokenMany: { one: '{n} zařízení', few: '{n} zařízení', other: '{n} zařízení' },
  startQ: 'Spustit: {name}?', resumeQ: 'Pokračovat: {name}?', pauseQ: 'Pozastavit: {name}?', newSessionQ: 'Nová relace: {name}?', replaceQ: 'Nahradit: {name}?', needsFullRoot: 'Tato hra potřebuje plnou ústřednu, a tahle je částečná. Plnou ústřednou je ústředna S3, nebo služba správy, na které ústředna běží a tahle deska je jejím rádiem.', makeRadioLoss: 'Přestane hrát jako obyčejné zařízení a stane se rádiem ústředny na tomto počítači.', makeRootQ: 'Udělat z tohoto zařízení ústřednu?', theRoot: 'Ústředna', useAsRoot: 'Použít jako ústřednu', useAsGateway: 'Použít jako bránu: ústřednou je tento počítač', useAsGatewayPlay: 'Použít jako bránu a hrát: ústřednou je tento počítač a zařízení hraje také', makeGatewayQ: 'Udělat z této desky bránu?', makeGateway: 'Udělat bránou', makeGatewayPlayQ: 'Udělat z této desky bránu, která hraje?', makeGatewayPlay: 'Udělat hrající bránou', makePlayLoss: 'Restartuje se, stane se rádiem ústředny na tomto počítači a dál hraje jako obyčejné zařízení.', isRoot: 'Ústředna', isGateway: 'Brána', isGatewayPlay: 'Hrající brána', isOrdinary: 'Obyčejné zařízení', fullRoot: 'může být plnou ústřednou', rootFixed: 'Ústředna se mění jen dokud hra není připravená.', rootMissing: 'odpojená', rootAwaited: 'Ústředna je odpojená. Je na ní připravená hra, takže se nepřevezme žádné jiné zařízení: připojte znovu tutéž.', forgetRoot: 'Přestat čekat', forgetRootQ: 'Přestat čekat na {mac}?', forgetRootLoss: 'Hra na ní připravená zůstane na té desce. Nová ústředna začne bez ní.', forgetGatewayLoss: 'Připravená hra zůstane na tomto počítači a převezme ji nová brána. Deska použitá jako ústředna začne bez ní.', noDevice: 'Na USB neodpovídá žádné zařízení. Připojte nějaké.', lookAgain: 'Podívat se znovu', makeRoot: 'Udělat ústřednou', makeRootLoss: 'Přestane hrát jako obyčejné zařízení. Hra, kterou dřív řídilo jako ústředna, se ztratí.', notRoot: 'Zařízení na USB není ústředna. Vyberte ústřednu v přípravě.', replace: 'Nahradit', installQ: 'Nahrát {name}, verzi {n}?', install: 'Nahrát',
  startWithout: { one: '{n} zařízení nemá druh.', few: '{n} zařízení nemají druh.', other: '{n} zařízení nemá druh.' }, withoutChange: 'Bez poslední změny přípravy.', progressLost: 'Dosavadní průběh se ztratí.', itsProgressLost: 'Její průběh se ztratí.', installNote: 'Použije se od příští relace.',
  deletePrepared: 'Smazat', deletePreparedQ: 'Smazat {name}?', delete: 'Smazat',
  discardQ: 'Zahodit neuložené úpravy?', readyUnsavedQ: 'Připravit naposledy uloženou přípravu? Neuložené úpravy v ní nebudou.', exportUnsavedQ: 'Exportovat naposledy uloženou přípravu? Neuložené úpravy v ní nebudou.',
  deleteMapQ: 'Smazat mapu {name}? Zmizí i rozmístění a obrázek.', deleteSharedQ: 'Smazat mapu {name}? Zmizí i rozmístění a obrázek. Používá ji běžící hra.', newMapQ: 'Název nové mapy', nicknameQ: 'Přezdívka pro {name}, jen v tomto prohlížeči a pro tuto relaci. Prázdná přezdívku zruší.',
  saved: 'Uloženo.', exported: 'Exportováno.', chooseWhere: 'Vyberte, kam soubor uložit.', nameFilledIn: 'Název hry je vyplněný.', preparedGoesOn: 'Uloženo k připraveným hrám. Dál běží {name}.', preparedConnect: 'Uloženo k připraveným hrám. Připojte ústřednu a pak hru připravte.', ready: 'Připraveno.', readyGame: 'Připraveno: {name}, verze {n}.', sessionRead: 'Relace načtena.', gameInstalled: 'Hra nahrána.', linked: 'Propojeno.', namesSaved: 'Soubor s názvy uložen.', addingPicture: 'Přidávám obrázek…',
  unsavedBack: 'Vaše neuložená příprava je zpátky. Uložte ji, nebo ji zahoďte přes Nová příprava.', unsavedBackCopy: 'Vaše neuložená příprava je zpátky jako kopie, protože ji mezitím někdo změnil jinde. Uložte ji, nebo ji zahoďte přes Nová příprava.',
  stepConnect: 'Připojuji ústřednu', stepGame: 'Hledám hru v ústředně', stepUpload: 'Posílám přípravu', stepCreate: 'Zakládám relaci',
  tooFew: { one: '{class}: {n} zařízení, čeká nejméně {min}.', few: '{class}: {n} zařízení, čeká nejméně {min}.', other: '{class}: {n} zařízení, čeká nejméně {min}.' }, tooMany: { one: '{class}: {n} zařízení, čeká nejvýš {max}.', few: '{class}: {n} zařízení, čeká nejvýš {max}.', other: '{class}: {n} zařízení, čeká nejvýš {max}.' }, noClass: 'Bez druhu', waiting: 'Čeká na druh', joining: 'Připojuje se…', itsClass: 'Druh, který ve hře hraje', classOfOne: 'Druh: {name}', changeClassQ: 'Změnit druh?', changeClass: 'Změnit', startsOver: { one: '{n} zařízení začne znovu. Co odehrálo, se ztratí.', few: '{n} zařízení začnou znovu. Co odehrála, se ztratí.', other: '{n} zařízení začne znovu. Co odehrálo, se ztratí.' }, noRootNow: 'Ústředna není připojená', tickOne: 'Vybrat: {name}', tickAll: 'Vybrat všechna', showAll: 'Všechna', tickSome: 'Vyberte, kdo dostane druh', giveIcon: { one: 'Ikona na mapě pro {n} zařízení', few: 'Ikona na mapě pro {n} zařízení', other: 'Ikona na mapě pro {n} zařízení' }, iconsNeedSetup: 'Ikony na mapě potřebují připravovanou hru', giveIconDo: 'Dát jim tuto ikonu', iconNone: 'Bez ikony, obyčejná tečka', iconColourOwn: 'Jiná barva', iconGiven: { one: 'Ikona na mapě dána {n} zařízení.', few: 'Ikona na mapě dána {n} zařízením.', other: 'Ikona na mapě dána {n} zařízením.' }, iconTaken: { one: 'Ikona na mapě odebrána {n} zařízení.', few: 'Ikona na mapě odebrána {n} zařízením.', other: 'Ikona na mapě odebrána {n} zařízením.' }, colourRed: 'Červená', colourBlue: 'Modrá', colourGreen: 'Zelená', colourYellow: 'Žlutá', colourOrange: 'Oranžová', colourPurple: 'Fialová', colourBlack: 'Černá', colourWhite: 'Bílá', iconFlag: 'Vlajka', iconStar: 'Hvězda', iconHouse: 'Dům', iconTree: 'Strom', iconCross: 'Kříž', iconCircle: 'Kruh', iconTriangle: 'Trojúhelník', iconSquare: 'Čtverec', iconDiamond: 'Kosočtverec', iconHeart: 'Srdce', iconSkull: 'Lebka', iconShield: 'Štít', iconKey: 'Klíč', iconEye: 'Oko', iconBolt: 'Blesk', iconCrown: 'Koruna', notAll: '{class}: neumí {types}', giveClass: { one: 'Druh pro {n} zařízení…', few: 'Druh pro {n} zařízení…', other: 'Druh pro {n} zařízení…' }, blink: 'Bliknout, ať je vidět, která to jsou', marked: 'Označení „{name}“', colourIs: 'barva {n}', markingIs: 'značka {n}', colour: 'Barva', marking: 'Značka', cardId: 'nebo UID', guestClass: 'Co hraje', guests: 'Hosté', addGuest: 'Přidat hosta, třeba kartu. Načte to hru znovu', guestRemove: 'Odebrat', guestsLocked: 'Hosty jde přidat jen před spuštěním', noGuests: 'Tahle hra nemá hosty.', blinkOne: 'Bliknout: {name}', reloading: 'Načítám hru znovu do všech zařízení…', reloaded: 'Načteno znovu, zařízení se připojují.', undo: 'Vrátit', givenOne: '{name}: {class}.', given: { one: '{n} zařízení: {class}.', few: '{n} zařízení: {class}.', other: '{n} zařízení: {class}.' }, putBack: { one: '{n} zařízení vráceno.', few: '{n} zařízení vrácena.', other: '{n} zařízení vráceno.' }, missedSome: 'Nedostala: {names}.',
  lastRead: 'Nepřipojeno. Stav v {time}.', needsGame: 'Zařízení se ukážou, až bude hra připravená.', connectForGames: 'Připojte ústřednu, ať je vidět, jaké má hry.', gamesLater: 'Hry v ústředně se ukážou, až žádná nepoběží.', notOnRoot: 'Místa a jména jsou uložená u hry v ústředně. Nejdřív ji připojte a připravte hru.', cannotLink: 'Tahle ústředna neumí přidělovat druhy: má starý program.', nicknameSetup: 'Přezdívka', left: 'ještě {n}', nicknameSetupQ: 'Přezdívka pro {name}, ve všech relacích s touto přípravou. Prázdná přezdívku zruší.', olderSetup: 'V ústředně je novější verze této přípravy. Zkopírujte ji, uložte pod jiným názvem a připravte kopii.',
  changedMeanwhile: 'Hra se mezitím změnila, nic se neposlalo.', pauseFirst: 'Nějaká hra běží. Nejdřív ji pozastavte.', tooManySessions: 'Tahle hra už měla 16 relací. Připravte ji znovu.', noSuchGame: 'V ústředně není hra „{name}“. Nahrajte ji ze souboru.',
  outdated: 'Tuhle přípravu mezitím někdo změnil jinde. Z vaší je teď kopie. Uložte ji, ať o ni nepřijdete.', otherPage: 'Právě to někdo změnil na jiné stránce. Zkuste to znovu.', failed: 'Nepovedlo se to', serviceSilent: 'Program organizátora neodpovídá. Podívejte se, jestli běží.', stillHere: 'Co jste napsali, tu zůstalo.', cannotOpen: 'Data nejdou otevřít: {error}',
  packageSize: 'Soubor s hrou má nejvýš 64 KiB a není prázdný.', packageUnread: 'Soubor s hrou nejde přečíst: {error}', installPerhaps: 'Není jisté, jestli se hra nahrála. Nenahrávejte ji znovu, dokud se nepodíváte na hry v ústředně.', sessionNotSaved: 'Relace je v ústředně, ale nepovedlo se ji tady uložit.', sessionNotSavedDo: 'Nepřipravujte hru znovu: načtěte stránku znovu a relaci propojte v Podrobnostech, Technické.',
  perhaps: 'Poslední příkaz možná prošel a možná ne. Znovu se neposlal: než to zkusíte, podívejte se.', noAnswer: 'Program, který mluví s ústřednou, neodpovídá. Podívejte se, jestli běží.', refused: 'Ústředna to odmítla: {why}.', unclear: 'Ústředna neodpověděla srozumitelně. Zkontrolujte kabel, připojí se sama.', unclearUsb: 'Ústředna neodpověděla srozumitelně. Zkontrolujte kabel, a v aplikaci stiskněte „USB root“.',
  plugIn: 'Zapojte ústřednu, pak stiskněte zástrčku a vyberte ji.', noUsb: 'Tento prohlížeč se k ústředně přes USB nedostane: otevřete stránku v jiném nebo v novějším.', notSecure: 'Prohlížeč pustí stránku k ústředně přes USB jen na adrese https://: otevřete ji tam.',
  noAnswerUsb: 'Ústředna neodpověděla. Stiskněte zástrčku; když to nepomůže, otevřete stránku znovu.', portTaken: 'Ústředna je zapojená, ale nejde otevřít. Možná ji používá jiná stránka nebo program: zavřete je.', otherRoot: 'Tohle je jiná ústředna než předtím!', worksOffline: 'Funguje i bez internetu', notOffline: 'Bez internetu zatím nefunguje',
  toFlasher: 'Flasher: firmware do zařízení', flasherQ: 'Otevřít flasher?', flasherLoses: 'Tato stránka pustí ústřednu. Hra na ní běží dál.', openFlasher: 'Otevřít flasher',
  saveAll: 'Uložit všechno do souboru', loadAll: 'Načíst všechno ze souboru', loadAllQ: 'Nahradit všechno tady tím, co je v souboru?', loadAllLoses: 'Všechny přípravy, hry a mapy v tomto prohlížeči se ztratí.', notEverything: 'V tomto souboru není všechno: je poškozený, nebo jiného druhu.',
  rootChanged: 'V ústředně se mezitím něco změnilo, takže se nic neposlalo. Podívejte se, než to zkusíte znovu.', noRoot: 'Program nemá ústřednu. Zapojte ji, program ukončete a spusťte ho znovu s jejím portem, třeba /dev/ttyACM0.', noRootUsb: 'Ústředna není připojená. Zapojte ji a v aplikaci stiskněte „USB root“.', noGameLoaded: 'V ústředně ještě není hra. Připravte ji.',
  namesSize: 'Soubor s názvy má nejvýš 16 KiB.', pictureDetailed: 'Obrázek je moc podrobný, nevejde se.', pictureUnread: 'Obrázek nejde přečíst: {error}', mapDeleted: 'Tuhle mapu smazal někdo na jiné stránce.',
  lineDevices: 'Zařízení, řádek {n}: ', lineCards: 'Karty, řádek {n}: ', notCard: '„{word}“ není karta: začněte uid=, colour= nebo marking=.', notDevice: '„{word}“ není zařízení: začněte name=, colour=, marking=, manual nebo 12místnou adresou.', needsClass: 'napište, co karta ve hře hraje, třeba „{word} truck“.', notValue: '„{word}“ není hodnota: pište klíč=číslo, až za druhem, pokud tam je.', already: '„{word}“ už je na řádku {n}.',
  find: 'Hledat', findTitle: 'Jméno, adresa nebo hodnota', device: 'zařízení', classN: 'druh {n}', fieldN: 'údaj {n}', valueN: 'hodnota {n}', notHereYet: 'Ještě tu nejsou', nobodyMatches: 'Nikdo neodpovídá „{typed}“.', nobodyYet: 'Zatím nikdo.', nobodyYetSetting: 'Zatím nikdo. Zařízení se tu objeví, až se připojí.', reading: 'Čtu…', switchOn: 'Zapněte zařízení, připojí se samo.', switchOnTitle: 'V dosahu ústředny nebo zařízení, které už je ve hře. Pokud hlásí „unassigned“, neví, co má hrát.',
  heardOf: 'Za poslední 4 minuty se ozvalo {n} z {all}', allHeard: 'Za poslední 4 minuty se ozvala všechna', onMap: '■ Na mapě', notJoined: 'Ještě se nepřipojilo', new: 'nové', dragHint: 'Přetáhněte na mapu to, co stojí na místě.', notHeard: 'Neozvalo se', heardAgo: 'Ozvalo se před {ago}',
  stoppedBy: 'Zastaveno: {error}.', missed: { one: 'Chybí {n} setkání: místa nemusí sedět.', few: 'Chybí {n} setkání: místa nemusí sedět.', other: 'Chybí {n} setkání: místa nemusí sedět.' }, unnamed: 'Hodnoty nemají názvy: přidejte soubor s názvy.', readAt: 'Načteno {time}.', asItWas: 'Stav v {time}', asOf: 'Stav v {time}.', cannotWatch: 'Částečná ústředna: ví, kdo se připojil, ne jak hraje.', cannotWatchWhy: 'Přehled o všech zařízeních má jen plná ústředna; částečná ho nemá.',
  nickname: 'Přezdívka', nicknameTitle: 'Přezdívka, v tomto prohlížeči a pro tuto relaci', gone: 'Už není ve hře.', lostTrack: 'Co dělá, není do nové relace vidět. Hraje dál.', placeUnknown: 'Neví se, kde je', withOne: 'U {name}', withSince: 'U {name}, {since}', lastSeen: 'Naposled u {name}, před {since}', lastSeenOnce: 'Naposled u {name}, už je to nějakou dobu',
  board: 'Mapa hřiště', zoomIn: 'Přiblížit (Ctrl + kolečko)', zoomOut: 'Oddálit (Ctrl + kolečko)', wholeMap: 'Celá mapa', addPicture: 'Přidat obrázek mapy', trayTitle: 'Zatím nepotkala nic, co je na mapě. Kliknutím ukážete všechna.', noPlaceYet: 'Zatím bez místa · {n}', mapKey: 'Čtverec: stojí na místě. Kolečko: u toho, co naposled potkalo, tím bledší, čím je to déle.', hidden: { one: '{n} skryté.', few: '{n} skrytá.', other: '{n} skrytých.' }, showOnMap: 'Ukázat na mapě', showOneOnMap: 'Ukázat na mapě: {name}', fewer: 'Méně', showFewerBy: 'Ukázat méně u {name}', showAllBy: 'Ukázat všech {n} u {name}', clickWhere: 'Klikněte, kde stojí {name}', placingTitle: 'Nebo posuňte mapu šipkami a stiskněte Enter. Delete ho z mapy sundá.', playingField: 'Hřiště',
  listGames: 'Načíst hry v ústředně znovu', installFile: 'Nahrát hru ze souboru, nebo otevřít balíček', exportBundle: 'Exportovat balíček: hru a všechny její přípravy', bundleNoGame: 'Ústředna hru {name} nemá: nahrajte ji tam nejdřív.', bundleConnect: 'Připojte ústřednu a pak balíček otevřete znovu.', bundleExportConnect: 'Připojte ústřednu, která hru hraje, a pak exportujte znovu.', bundleOtherGame: 'Příprava {name} z balíčku není pro jeho hru, {game}.', bundleReadyQ: 'Nahrát {name}, verzi {n}, a připravit {setup}?', bundleLoses: 'Hra {name} na ústředně se nahradí: celý její průběh se ztratí.', bundleNotPlayed: 'Ústředna hraje jiné sestavení hry {name}: verze {n} z balíčku tam není nejnovější.', notBundle: 'Toto není balíček Tetu.', newerBundle: 'Tento balíček má verzi {n}, novější, než tento Tet zná: aktualizujte Tet.', olderBundle: 'Tento balíček má verzi {n}, starší, než tento Tet čte: exportujte ho znovu.', bundleGame: 'Hra v balíčku chybí, nebo má víc než 64 KiB.', bundleNames: 'Názvy v balíčku nepatří k jeho hře, nebo to není soubor s názvy do 16 KiB.', namesNotKept: 'Hra je nahraná, ale hodnoty mají jen čísla, protože se nepodařilo uložit jejich názvy: {error}', bundleTooLarge: 'Balíček je moc velký: má nejvýš 4 MiB. Exportujte ho s menším počtem obrázků map.', bundleExported: 'Exportováno: {name}.', bundleSetup: 'Některá příprava v balíčku je poškozená.', namesFile: 'Soubor s názvy (names.txt): hodnoty se ukážou s názvy', installRoot: 'Nahrát do ústředny', noGames: 'V ústředně zatím nejsou hry: nahrajte nějakou ze souboru.', noGamesApp: 'V ústředně zatím nejsou hry: ▶ nahoře hru nahraje a spustí.', revision: 'Verze {n}', nameRevision: '{name}, verze {n}',
  newSetup: 'Nová příprava', loadSetup: 'Načíst soubor s přípravou (setups/1.json z tet build)', notSetupFile: 'Toto není soubor s přípravou z tet build.', editSetup: 'Upravit přípravu', saveSetup: 'Uložit přípravu', saveSetupTitle: 'Do zařízení se nic neposílá', copyOf: '{name} (kopie)', setupName: 'Název přípravy', setupNameAs: 'Sobotní hra v lese', setupNumber: 'Číslo', setupNumberTitle: 'Zařízení znají přípravu podle tohoto čísla. Prázdné: nejnižší volné', gameName: 'Název hry', gameNameAs: 'Jak se hra jmenuje v ústředně', gameValues: 'Hodnoty hry', deviceRows: 'Zařízení s vlastními hodnotami', deviceRow: 'Jedno zařízení na řádek', cardRows: 'Karty s vlastními hodnotami', cardRow: 'Karty, jeden zápis na řádek',
  howTo: 'Jak se to píše', howValues: 'Hodnoty hry jsou nepovinné dvojice klíč=číslo (celá čísla), které čte každé zařízení a každá karta.', howDevice: 'Zařízení je jeho adresa o 12 znacích, nebo name= a jméno, které si drží (1 až 12 písmen, číslic, - nebo _). Pak druh, pokud nemá hrát ten, který hlásí samo. Pak dvojice klíč=číslo. Řádek s adresou má přednost před řádkem se jménem. Nejvýš 32 zařízení.', howCard: 'Karta je uid= a 12 znaků, nebo colour= a případně marking= ze štítku. Pak vždycky, co hraje, třeba truck. Pak dvojice klíč=číslo. Platí první řádek, který sedí, uid= před ostatními. Nejvýš 32 řádků.', howCheck: 'Jestli příprava sedí ke hře, ověří ústředna při zakládání relace.',
  picture: 'Obrázek pod mapu', removePicture: 'Odebrat obrázek', newMap: 'Nová mapa', deleteMap: 'Smazat tuto mapu', mapShared: 'Tuhle mapu ukazuje i běžící hra.',
  gamesOf: { one: '{n} hra', few: '{n} hry', other: '{n} her' }, readyAgain: 'Připravit znovu', exportReady: 'Exportovat, jak se připravila', underName: 'Pod jiným názvem', setupToPlay: 'Příprava', nameForIt: 'Název', nameForItAs: 'Dopolední hra', readyAsIs: 'Vezme přípravu, jaká je teď; pozdější úpravy se neprojeví', sessionCount: { one: '{n} relace', few: '{n} relace', other: '{n} relací' }, lacksChange: 'Bez poslední změny', lacksChangeTitle: 'Vznikla před poslední změnou přípravy a hraje se bez ní', planning: 'Vaše číslo', planningTitle: 'Poznámka pro vás (seed). Do zařízení se neposílá.', cards: 'Karty:',
  root: 'Ústředna', session: 'Relace', liveView: 'Živý přehled', sentSetup: 'Odeslaná příprava', keepRefreshing: 'Průběžně obnovovat', refreshNow: 'Obnovit teď', linkSession: 'Propojit relaci založenou jinde', linkSessionTitle: 'Pro kolo v ústředně, které se tady neuložilo: nahoře vyberte jeho hru, načtěte kolo a propojte ho. Nepřipravujte ji znovu.', readSession: 'Načíst relaci', linkIt: 'Propojit s hrou',
  notPreparedHere: 'Hra, která nevznikla tady', gameOnRoot: 'hra v ústředně', noSessionRead: 'Zatím se žádné nenačetlo.', nothingSent: 'Z této stránky se zatím nic neposlalo.', storedSetup: 'Uložená příprava {id}', sessionIs: 'Relace {session}\nÚstředna {root}\nHra {game} · Příprava {setup}', rootIs: 'Ústředna {mac}\nRelace {session} · Příprava {setup}\nPořadí {seq}\n{state} · Chyba: {error}\nNačteno {time}', idle: 'Pauza nebo nečinná', rootUnknown: 'Neví se. Než něco pošlete, připojte ji.', liveIs: 'Ústředna {mac} · Relace {session} · {name} verze {n}, hra {game}\nNačteno {time}',
  object: 'Objekt {id}', packageIs: 'Objekt {id} · {size} bajtů\nPotřebuje root {root}\nFormát Tetu {format}', formatMismatch: 'Tahle hra potřebuje formát Tetu {game}; ústředna má {root}: nahrajte do ústředny Tet té hry, nebo hru sestavte s Tetem ústředny.', noFormat: 'starší Tet bez formátu', cardClass: '{name} (karta)', noAdapters: 'bez ovladačů zařízení',
  browserData: 'Data v prohlížeči', serviceData: 'Data v programu', inBrowser: 'Uložená v tomto prohlížeči. Smazáním dat stránek zmizí.', inService: 'Uložená místním programem na disku.', toService: 'Použít data v programu →', toBrowser: 'Použít data v prohlížeči →', dataRevision: 'Verze dat {n}',
  changedHere: 'změněno zde', changedHereTitle: 'Změněno v přípravě: oprava přípravy ze hry, která platí, dokud se příprava ve hře nezmění', resetSetup: 'Zpět na přípravu ze hry', resetSetupQ: 'Zpět na přípravu ze hry {name}?', reset: 'Zpět', resetLoses: 'Co se tu změnilo, se ztratí.',
  setupReset: 'Příprava {name} ve hře se změnila, a tak se zahodilo, co se tu v ní změnilo.', runConnect: 'Připojte ústřednu a pak znovu Sestavit a spustit.', testOf: '{name} · zkouška', testStarted: 'Zkušební relace běží.', otherBuild: 'Ústředna hraje jiné sestavení hry {name}, revize {n}: zvyšte revizi v game.build.json a pak znovu Sestavit a spustit.',
  discardTestQ: 'Zahodit zkušební relaci?', discardRealQ: 'Zahodit {name}?', discard: 'Zahodit', discardLoses: 'Její záznam se ztratí: co se hrálo, už nejde načíst.', dontAsk: 'Už se neptat',
} };
/// What the core and the root say, in English, that an organizer can meet, in another language; the rest shows as it is.
const refusals = { cs: [
  [/^device (\w+): /, 'zařízení $1: '], [/^row (\d+): /, 'řádek $1: '],
  [/unknown class (\S+)$/, 'hra nemá druh $1'], [/class (\S+) requires setup key (\S+)$/, 'druh $1 potřebuje hodnotu $2'], [/class (\S+) does not take setup key (\S+) from its row$/, 'druh $1 nemá hodnotu $2'],
  [/class (\S+) reads setup key (\S+) from the name or colour its row matched, which must be one of its labels$/, 'druh $1 čte hodnotu $2 ze jména nebo barvy na řádku a tuhle nezná'],
  [/setup key (\S+) value (\d+) is outside (\S+)$/, 'hodnota $1=$2 není v rozmezí $3'], [/setup key (\S+) value (\d+) is not one of its labels$/, 'hodnota $1 nemůže být $2'],
  [/the game info needs setup key (\S+)$/, 'v hodnotách hry chybí $1'], [/the game info does not take setup key (\S+)$/, 'v hodnotách hry nemá být $1'],
  [/class (\S+) has no device adapter for (\S+)$/, 'druh $1 neumí hrát na zařízení $2'],
  [/class (\S+) is a guest class.*$/, 'druh $1 hrají karty, ne zařízení'], [/class (\S+) is no guest class$/, 'druh $1 nehrají karty'],
  [/device (\w+) plays already: the game has started$/, 'zařízení $1 už hraje'], [/device (\w+) is not known$/, 'zařízení $1 nezná'], [/class (\S+) cannot be linked$/, 'druh $1 nejde přidělit'], [/^(\S+) is from (\d+) through (\d+)$/, '$1 smí být $2 až $3'], [/^the game has no runtime param (\S+)$/, 'hra nemá hodnotu $1'], [/^the organizer made another change since$/, 'mezitím ji změnil někdo jiný'], [/^the session's timeline or the root's journal is full$/, 'na další změnu už v téhle hře není místo'], [/^no session is loaded$/, 'není v ní žádná hra'],
  [/^object is not in the library$/, 'nemá to uložené'], [/^library is full$/, 'úložiště je plné'], [/^library requires a restart after a storage failure$/, 'selhalo úložiště, restartujte ji'], [/^library changed; refresh catalog$/, 'seznam her se právě změnil, načtěte ho znovu'], [/^unknown command(;.*)?$/, 'tenhle příkaz nezná, má starší program'],
  [/^(unsupported Tet package|truncated Tet data|trailing bytes in Tet package|unknown object kind)$/, 'Tohle není soubor s hrou, nebo je poškozený'],
  [/^Pause the current session before .*$/, 'Nejdřív hru pozastavte'], [/^Invalid artifact size \(maximum 64 KiB\)$/, 'Soubor s hrou je moc velký'],
  [/^Text is empty or exceeds its byte limit$/, 'Text chybí, nebo je moc dlouhý'], [/^Duplicate setup key.*$/, 'Stejný klíč je na jednom řádku dvakrát'], [/^More than 64 setup values.*$/, 'Na jednom řádku je víc než 64 hodnot'],
  [/^A device row names its class.*$/, 'Druh zařízení patří na začátek řádku, jen jednou'], [/^A card row starts with .*$/, 'Řádek karty začíná uid=, colour= nebo marking=, každé jen jednou'], [/^A card colour fits .*$/, 'Barva karty je 0-255 a značka 0-65535'], [/^A card row names a class after its match$/, 'Na řádku karty chybí, co karta hraje'], [/^A card row matches by .*$/, 'Karta se pozná buď podle uid=, nebo podle colour= a marking='],
  [/^Setup values use key=.*$/, 'Hodnoty se píšou klíč=číslo'], [/^Control characters .*$/, 'V textu jsou nepovolené znaky'], [/^Workspace is already open .*$/, 'Data už má otevřená jiný program'],
  [/^A device MAC or name is listed twice$/, 'Jedno zařízení je tu dvakrát'], [/^A card UID is listed twice$/, 'Jedna karta je tu dvakrát'], [/^More than 32 device rows$/, 'Zařízení je víc než 32'], [/^More than 32 card rows$/, 'Řádků s kartami je víc než 32'], [/^Device rows, card rows or game values too large$/, 'Příprava je moc dlouhá'],
  [/^At most 64 placed devices$/, 'Na mapě může být nejvýš 64 zařízení'], [/^Map limit reached$/, 'Víc map už se nevejde'], [/^Setup limit reached$/, 'Víc příprav už se nevejde'], [/^Names table limit reached$/, 'Víc souborů s názvy už se nevejde'], [/^Invalid fields or session limit reached$/, 'Víc připravených her už se nevejde'], [/^Draft runtime history limit reached$/, 'Tahle hra už má nejvíc relací'], [/^Workspace capacity reached.*$/, 'Data jsou plná (128 KiB)'],
  [/^Select an existing map$/, 'Tahle mapa už není'], [/^(Select an existing|Unknown) setup( or session)?$/, 'Tahle příprava už není'], [/^Background image must be .*$/, 'Obrázek musí být PNG, JPEG nebo WebP do 32 KiB'], [/^A names? table .*$/, 'Tohle není soubor s názvy'],
  [/^Select a session without runs on a root$/, 'Tahle hra už se hrála, nebo tu není'], [/^Runtime session does not match.*$/, 'Relace v ústředně nepatří k vybrané hře'], [/^Commit durability uncertain.*$/, 'Není jisté, že se to uložilo; načtěte stránku znovu'], [/^Workspace commit failed$/, 'Nepovedlo se uložit na disk'], [/^Close other admin tabs .*$/, 'Zavřete ostatní karty s touto stránkou'], [/^Browser storage transaction failed$/, 'Prohlížeč to neuložil'],
] };
const languageKey = 'bricks-language';
export let language = stored(languageKey) || ((globalThis.navigator?.languages ?? []).map(l => l.slice(0, 2)).find(l => l === 'cs' || l === 'en') ?? 'en');
if (!texts[language]) language = 'en';
/// What is said under `key` in the language chosen; `values.n` chooses the form.
export function t(key, values = {}) {
  let text = texts[language][key];
  if (typeof text === 'object') text = text[new Intl.PluralRules(language).select(values.n)] ?? text.other;
  return text.replace(/\{(\w+)\}/g, (_, name) => values[name] ?? '');
}
/// What the core or the root said, in the language chosen where that is known.
export function heardText(text) { return (refusals[language] ?? []).reduce((out, [from, to]) => out.replace(from, to), text); }
/// How dates and times are written: as the browser does, if that is in the language chosen.
export function locale() { return navigator.language.startsWith(language) ? navigator.language : language; }
/// A hard error of the root in plain words, if it is one that tet has (include/bricks/tet/hardware.hpp).
const errors = { none: 'noError', StorageFull: 'errorStorageFull', Journal: 'errorJournal', Clock: 'errorClock', Requests: 'errorRequests', Setup: 'errorSetup', Package: 'errorPackage', Memory: 'errorMemory', Logic: 'errorLogic', Internal: 'errorInternal' };
export function errorText(error) { return Object.hasOwn(errors, error) ? t(errors[error]) : error; }
const clock = date => date.toLocaleTimeString(locale());
/// Puts the texts on the page: `data-t` is an element's own, `data-title` what it shows when pointed at, `data-label` its name, `data-as`
/// an example of what to type.
export function translate(chosen = language) {
  if (chosen !== language) { language = chosen; try { localStorage.setItem(languageKey, chosen); } catch { /* not kept */ } }
  document.documentElement.lang = language;
  for (const item of document.querySelectorAll('[data-t],[data-title],[data-label],[data-as]')) {
    const d = item.dataset;
    if (d.t) item.textContent = t(d.t);
    if (d.title) item.title = t(d.title);
    if (d.as) item.placeholder = t(d.as);
    if (d.label || (d.title && item.matches('.icon:not(label),summary[data-icon]'))) item.setAttribute('aria-label', t(d.label || d.title));
  }
}
