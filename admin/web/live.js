// Live view of the root's run (docs/live-view.md): the state of every device, named by the game build's names table,
// and a playing-field map, one of the workspace's maps, where the organizer places static devices and the others are
// drawn beside the placed device they last met.
const $ = id => document.getElementById(id);
const refreshMs = 3000;      // Auto-refresh period.
const onlineMs = 30000;      // Heard within this is "online".
const imageBytes = 32768;    // The workspace keeps a background image of at most 32 KiB.

let workspace, labels = null, labelsFor = '', runFor = '', live = null, since = 0, timer = null, polling = false;
// The names table of the session's game build, parsed; null when the workspace has none for it.
let table_ = null, tableFor = '';
// The map shown: its id, chosen by the organizer (docs/live-view.md#which-map-a-run-uses).
let mapId = '';
const mapKey = 'bricks-live-map';
// Per device, per device it met: the number of their newest encounter and whether they are still together.
const meetings = new Map();

export function initLive(context) {
  workspace = context;
  $('live-refresh').onclick = () => poll();
  $('live-auto').onchange = () => { clearInterval(timer); timer = $('live-auto').checked ? setInterval(poll, refreshMs) : null; };
  $('map-image').onchange = uploadImage;
  $('map-image-remove').onclick = () => saveMap(placements(), 'none');
  $('map-choice').onchange = () => { choose($('map-choice').value); renderMap(); };
  $('map-new').onclick = async () => {
    const name = prompt('Name of the new map', 'Playing field');
    if (name) await saveMap([], 'none', '', '', name);
  };
  $('map-delete').onclick = async () => {
    const map = currentMap();
    if (map && confirm('Delete the map ' + map.name + '? Its placements and image go with it.') &&
        await workspace.execute({ op: 'delete-map', revision: workspace.state().revision, id: map.id })) renderMap();
  };
  $('names-file').onchange = uploadNames;
  const field = $('map-field');
  field.ondragover = e => e.preventDefault();
  field.ondrop = e => {
    e.preventDefault();
    const device = e.dataTransfer.getData('text/plain');
    if (/^[0-9a-f]{12}$/.test(device)) place(device, e);
  };
}

/// Called when the workspace changed: the maps, their placements and images come from it.
export function renderMap() {
  if (!workspace) return;
  const maps = workspace.state().maps || [];
  if (!maps.some(m => m.id === mapId)) mapId = remembered(maps);
  const choice = $('map-choice');
  choice.replaceChildren(...maps.map(m => { const o = document.createElement('option'); o.value = m.id; o.textContent = m.name; return o; }));
  choice.value = mapId;
  const map = currentMap();
  $('map-image-remove').disabled = !map?.image;
  $('map-delete').disabled = !map;
  // After the workspace call that rendered releases the page: reading the image is a workspace call too.
  setTimeout(() => showImage(map), 0);
  draw();
}

function currentMap() { return (workspace.state().maps || []).find(m => m.id === mapId) ?? null; }

/// The map to show: the one last chosen for this root's session, else the one last chosen at all, else the first.
function remembered(maps) {
  const stored = key => { try { return localStorage.getItem(key) ?? ''; } catch { return ''; } };
  for (const id of [stored(mapKey + ':' + labelsFor), stored(mapKey)]) if (maps.some(m => m.id === id)) return id;
  return maps[0]?.id ?? '';
}

function choose(id) {
  mapId = id;
  try { localStorage.setItem(mapKey, id); if (labelsFor) localStorage.setItem(mapKey + ':' + labelsFor, id); } catch { /* not kept */ }
}

async function root(fields) {
  const response = await fetch('/api/root', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded', 'X-Bricks-Admin': '1' }, body: new URLSearchParams(fields) });
  const result = await response.json();
  if (!response.ok) throw new Error(result.error || 'Root request failed');
  return result;
}

async function poll() {
  if (polling || workspace.busy()) return;
  polling = true;
  try {
    let result;
    try { result = await root({ op: 'live', since }); }
    catch (error) {
      // A restarted root numbers its encounter log from 1 again.
      if (!/restarted/.test(error.message)) throw error;
      since = 0; meetings.clear(); result = await root({ op: 'live', since });
    }
    const observed = result.observed;
    // Names belong to the session's game; encounters to the run, whose log a new run numbers from 1 again.
    const session = observed.mac + '/' + observed.session, run = session + '/' + observed.run;
    if (session !== labelsFor) {
      labels = (await root({ op: 'labels' })).labels; labelsFor = session;
      const maps = workspace.state().maps || [];
      if (maps.length) mapId = remembered(maps);
    }
    if (labels.game !== tableFor || (!table_ && (workspace.state().names || []).includes(labels.game))) await loadNames(labels.game);
    if (run !== runFor) {
      runFor = run; meetings.clear();
      if (since !== 0) { since = 0; result = await root({ op: 'live', since }); }
    }
    // The root keeps only its newest encounters: some were dropped if the oldest kept is past the next one wanted.
    const missed = since > 0 && result.encounters.oldest > since + 1 ? result.encounters.oldest - since - 1 : 0;
    live = result; track(result.encounters); since = result.encounters.newest;
    const hard = observed.error && observed.error !== 'none' ? ` · Hard error ${observed.error}: the game has stopped` : '';
    const gap = missed ? ` · ${missed} encounters were dropped before this read; the map may place some devices wrongly` : '';
    const unnamed = table_ ? '' : ` · No names table for this build (game ${labels.game}): add its names.txt to name the fields`;
    $('live-status').textContent = `Root ${observed.mac} · Session ${observed.session} · Run ${observed.run} · ${observed.running === '1' ? 'Running' : 'Paused'} · ${labels.name} revision ${labels.revision} · Read ${new Date().toLocaleTimeString()}${hard}${gap}${unnamed}`;
    $('live-status').className = hard ? 'error' : '';
    renderMap(); table(); draw();
  } catch (error) {
    $('live-status').textContent = /no full root's views/.test(error.message)
      ? 'This game has no live view: only a full root running the partial-root runtime keeps views of every device. ' +
        'A partial root keeps none, nor does a full root of a game under remoteReconciliation "always". (' + error.message + ')'
      : error.message;
    $('live-status').className = 'error';
    if (/uncertain|Inspect|inspect/.test(error.message)) { $('live-auto').checked = false; $('live-auto').onchange(); }
  } finally { polling = false; }
}

function placed() { return new Set((currentMap()?.placements || []).map(p => p.device)); }

/// Reads the workspace's names table for `game`, if it has one, and parses it: per class, each value's name and labels
/// by the field code the root describes it with (tet/docs/game-build.md#names-table).
async function loadNames(game) {
  tableFor = game; table_ = null;
  if (!(workspace.state().names || []).includes(game)) return;
  const result = await workspace.execute({ op: 'names', game }, true);
  if (result?.artifact) table_ = parseNames(result.artifact);
}

export function parseNames(text) {
  const classes = new Map();
  const of = index => { if (!classes.has(index)) classes.set(index, { names: new Map(), labels: new Map() }); return classes.get(index); };
  for (const line of text.split('\n').slice(1)) {
    const words = line.replace(/\r$/, '').split(' ');
    if (words[0] === 'value') of(Number(words[1])).names.set(Number(words[2]), words[3]);
    if (words[0] === 'label') {
      const labels = of(Number(words[1])).labels;
      if (!labels.has(Number(words[2]))) labels.set(Number(words[2]), new Map());
      labels.get(Number(words[2])).set(words[3], words.slice(4).join(' '));
    }
  }
  return classes;
}

async function uploadNames() {
  const file = $('names-file').files[0];
  $('names-file').value = '';
  if (!file) return;
  if (file.size > 16384) { workspace.notice('A names table is at most 16 KiB.', true); return; }
  const result = await workspace.execute({ op: 'save-names', revision: workspace.state().revision, names: await file.text() });
  if (result) { workspace.notice('Names table saved.'); tableFor = ''; if (live) { await loadNames(labels.game); table(); } }
}

/// Remembers each encounter both ways: an enter or a visit brings two devices together, a leave parts them.
function track(encounters) {
  for (const e of encounters.entries) {
    for (const [one, other] of [[e.device, e.neighbor], [e.neighbor, e.device]]) {
      if (!meetings.has(one)) meetings.set(one, new Map());
      meetings.get(one).set(other, { number: e.number, together: e.kind !== 'leave' });
    }
  }
}

/// The placed device an unplaced one is with: of those it is still together with, the one met most recently; none if
/// it left them all.
function anchorOf(device, fixed) {
  let best = null;
  for (const [other, meeting] of meetings.get(device) || []) {
    if (fixed.has(other) && meeting.together && (!best || meeting.number > best.number)) best = { other, ...meeting };
  }
  return best?.other ?? null;
}

function className(index) { return labels?.classes[index]?.name ?? 'class ' + index; }

/// Per value index, its name and its labels (value → label), from the build's names table by the code the root
/// described the field or component with; `field N` or `lvar CODE:SLOT` without a table.
function names(device) {
  const described = live.classes[device.class] || { fields: [], components: [] };
  const named = table_?.get(device.class);
  const out = described.fields.map((f, i) => ({ name: named?.names.get(f.code) ?? 'field ' + i, labels: named?.labels.get(f.code) }));
  for (const c of described.components) {
    // A KeyedCounter's slot (LvarKind 3) is a value of its setup key, which the key's labels name.
    const slot = named?.labels.get(c.code)?.get(String(c.slot)) ?? String(c.slot);
    const name = named?.names.get(c.code);
    out.push({ name: name ? (c.kind === 3 ? `${name}[${slot}]` : name) : `lvar ${c.code}${c.slot ? ':' + c.slot : ''}` });
  }
  return out;
}

/// A labelled value by its label; a value past 32 bits can only be a device id field's 6-byte id, shown as the 12 hex
/// digits ids are written in.
function shown(value, labels) {
  if (labels?.has(value)) return `${labels.get(value)} (${value})`;
  return BigInt(value) > 0xffffffffn ? BigInt(value).toString(16).padStart(12, '0') : value;
}

function table() {
  const body = $('live-devices');
  body.replaceChildren();
  for (const device of live.devices) {
    const row = document.createElement('tr');
    // A card is never heard by radio: it reaches the root through its host, so it is never greyed.
    const heard = device.kind === 'root' ? 'root' : device.kind === 'guest' ? 'card, via its host' : device.heard === null ? 'not since boot' : `${Math.round(device.heard / 1000)} s ago`;
    const online = device.kind === 'root' || device.kind === 'guest' || (device.heard !== null && device.heard < onlineMs);
    const fieldNames = names(device);
    const values = device.values.map((value, i) => {
      const should = device.drift[i], { name, labels: named } = fieldNames[i] ?? { name: 'value ' + i };
      return `${name}=${shown(value, named)}${should === undefined ? '' : ' (should ' + shown(should, named) + ')'}`;
    });
    const cells = [device.id, className(device.class), device.kind, heard, String(device.admitted), values.join('  ') || '—'];
    for (const text of cells) { const cell = document.createElement('td'); cell.textContent = text; row.append(cell); }
    row.className = (online ? 'online' : 'offline') + (Object.keys(device.drift).length ? ' drift' : '') + (device.broken ? ' broken' : '');
    if (device.broken) row.lastChild.textContent += '  · no longer replayed';
    if (!placed().has(device.id)) {
      row.draggable = true; row.title = 'Drag onto the playing field to place this device';
      row.ondragstart = e => e.dataTransfer.setData('text/plain', device.id);
    }
    body.append(row);
  }
  $('live-count').textContent = live.devices.length;
}

function placements() { return (currentMap()?.placements || []).map(p => ({ ...p })); }

function rows(list) { return list.map(p => `${p.device} ${p.x} ${p.y}`).join('\n'); }

/// Saves the shown map, or, with `id` empty, creates one (the first placement on a workspace without maps creates
/// "Playing field") and shows it.
async function saveMap(list, image = 'keep', type = '', id = currentMap()?.id ?? '', name = currentMap()?.name ?? 'Playing field') {
  const fields = { op: 'save-map', revision: workspace.state().revision, id, name, placements: rows(list), image };
  if (type) fields['image-type'] = type;
  if (!await workspace.execute(fields)) return;
  if (!id) choose(workspace.state().maps.at(-1).id);
  renderMap();
}

function place(device, event) {
  const box = $('map-field').getBoundingClientRect();
  const x = Math.round(Math.min(1, Math.max(0, (event.clientX - box.left) / box.width)) * 10000);
  const y = Math.round(Math.min(1, Math.max(0, (event.clientY - box.top) / box.height)) * 10000);
  const list = placements().filter(p => p.device !== device);
  list.push({ device, x, y });
  saveMap(list);
}

function marker(id, label, x, y, kind) {
  const item = document.createElement('div');
  item.className = 'marker ' + kind; item.style.left = x + '%'; item.style.top = y + '%';
  item.textContent = label; item.title = id;
  return item;
}

function draw() {
  const field = $('map-field');
  field.querySelectorAll('.marker').forEach(m => m.remove());
  const known = new Map((live?.devices || []).map(d => [d.id, d]));
  const label = id => (known.has(id) ? className(known.get(id).class) + ' ' : '') + id.slice(-4);
  const list = placements();
  for (const p of list) {
    const item = marker(p.device, label(p.device), p.x / 100, p.y / 100, 'static');
    item.draggable = true;
    item.ondragstart = e => e.dataTransfer.setData('text/plain', p.device);
    item.ondblclick = () => { if (confirm('Remove ' + p.device + ' from the field?')) saveMap(list.filter(q => q.device !== p.device)); };
    field.append(item);
  }
  // Unplaced devices sit on a ring around the placed device they are with.
  const fixed = new Set(list.map(p => p.device)), around = new Map(), unlocated = [];
  for (const [device, info] of known) {
    if (fixed.has(device) || info.kind === 'root') continue;
    const anchor = anchorOf(device, fixed);
    if (!anchor) { unlocated.push(device); continue; }
    if (!around.has(anchor)) around.set(anchor, []);
    around.get(anchor).push(device);
  }
  for (const [anchor, devices] of around) {
    const at = list.find(p => p.device === anchor);
    devices.forEach((device, i) => {
      const angle = 2 * Math.PI * i / devices.length - Math.PI / 2;
      field.append(marker(device, label(device), at.x / 100 + 5 * Math.cos(angle), at.y / 100 + 7 * Math.sin(angle), 'mobile'));
    });
  }
  $('map-unlocated').textContent = unlocated.length ? 'Not located yet: ' + unlocated.map(label).join(', ') : '';
}

let imageKey = '';
async function showImage(map) {
  const image = map?.image;
  const key = image ? map.id + ':' + image.type + ':' + image.size + ':' + workspace.state().revision : '';
  if (key === imageKey) return;
  const field = $('map-field');
  if (!image) { imageKey = key; field.style.backgroundImage = ''; field.style.aspectRatio = ''; return; }
  const result = await workspace.execute({ op: 'map-image', id: map.id }, true);
  if (!result?.artifact) return;
  imageKey = key;
  const bytes = Uint8Array.from(result.artifact.match(/../g), h => parseInt(h, 16));
  const url = URL.createObjectURL(new Blob([bytes], { type: image.type }));
  const picture = new Image();
  picture.onload = () => { field.style.aspectRatio = `${picture.naturalWidth} / ${picture.naturalHeight}`; };
  picture.src = url;
  field.style.backgroundImage = `url(${url})`;
}

/// Scales the chosen picture down and re-encodes it as JPEG until it fits the workspace's 32 KiB.
async function uploadImage() {
  const file = $('map-image').files[0];
  $('map-image').value = '';
  if (!file) return;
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
          return saveMap(placements(), hex, 'image/jpeg');
        }
      }
    }
    workspace.notice('The picture does not fit 32 KiB even scaled down.', true);
  } catch (error) { workspace.notice('Cannot read the picture: ' + error.message, true); }
}
