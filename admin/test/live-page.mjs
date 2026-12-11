// The live view's page logic (docs/live-view.md#where-a-device-is-drawn) in Node, against scripted `live` replies and
// a minimal DOM: a device still docked at one placed device is drawn beside it after leaving another; a new run in the
// same session reads its encounter log from the start; values are named and labelled by the build's names table, or
// `field N` without one; the map shown is one of the workspace's maps; a hard error, a gap in the log, a card and a
// game without views each show as the doc says.
// Usage: node admin/test/live-page.mjs
import assert from 'node:assert/strict';

class Element {
  constructor(tag = 'div') { this.tag = tag; this.children = []; this.textContent = ''; this.className = ''; this.style = { setProperty() {} }; this.title = ''; }
  dataset = {};
  value = '';
  setAttribute() {}
  addEventListener() {}
  closest() { return null; }
  querySelector() { return null; }
  querySelectorAll() { return []; }
  matches() { return false; }
  focus() {}
  scrollIntoView() {}
  classList = { add() {}, remove() {}, toggle() {}, contains: () => false };
  get firstElementChild() { return this.children[0] ?? new Element(); }
  get parentElement() { return this.parent; }
  append(...items) { for (const item of items) { if (item.parent) item.remove(); item.parent = this; this.children.push(item); } }
  prepend(item) { item.parent = this; this.children.unshift(item); }
  replaceChildren(...items) { this.children = []; this.append(...items); }
  remove() { this.parent.children = this.parent.children.filter(c => c !== this); }
  get lastChild() { return this.children.at(-1); }
  getBoundingClientRect() { return { left: 0, top: 0, width: 100, height: 100 }; }
}
const elements = new Map();
globalThis.document = {
  activeElement: null,
  getElementById: id => { if (!elements.has(id)) elements.set(id, new Element()); return elements.get(id); },
  querySelector: () => null, querySelectorAll: () => [], body: new Element(),
  createElement: tag => new Element(tag),
};
globalThis.ResizeObserver = class { observe() {} };
globalThis.setInterval = () => 0;
const $ = id => document.getElementById(id);

const A = '020000000001', B = '020000000002', pat = '020000000003', card = '0a0b0c0d0e0f';
let replies = [], asked = [];
globalThis.fetch = async (_url, request) => {
  const fields = Object.fromEntries(new URLSearchParams(request.body));
  asked.push(fields);
  const reply = fields.op === 'labels'
    ? { status: 200, body: { labels: { game: '00000000000000aa', name: 'charging', revision: 1, classes: [{ name: 'charger' }, { name: 'pack' }, { name: 'card' }] } } }
    : replies.shift()(Number(fields.since));
  return { ok: reply.status === 200, json: async () => reply.body };
};

const observed = (run, error = 'none') => ({ mac: '020000000000', session: '00000000000000aa', run, running: '1', error });
const device = (id, cls, kind = 'member', heard = 1000) => ({ id, class: cls, kind, admitted: 1, heard, broken: false, values: [] });
const devices = [device(A, 0), device(B, 0), { ...device(pat, 1), values: ['7', '1'] }, device(card, 2, 'guest', null)];
const classes = { 1: { fields: [{ code: 131073 }, { code: 131074 }], components: [] } };
const live = (run, entries, { newest = entries.at(-1)?.number ?? 0, oldest = entries[0]?.number ?? 0, error } = {}) => since => ({
  status: 200,
  body: { observed: observed(run, error), devices, classes, encounters: { newest, oldest, since, entries: entries.filter(e => e.number > since) } },
});
const meet = (number, neighbor, kind) => ({ number, device: pat, neighbor, kind, made: 0 });

const { initLive } = await import('../web/live.js');
// Two maps; the page shows the first. The workspace has the names table of game aa.
const names = 'TETNAMES1 00000000000000aa' + 'b'.repeat(48) + '\nclass 1 pack\nvalue 1 131073 charge\nvalue 1 131074 team\n' +
  'label 1 131074 1 Blue team\n';
const workspace = {
  revision: 1, names: [],
  maps: [{ id: 'map-1', name: 'Forest', placements: [{ device: A, x: 2500, y: 5000 }, { device: B, x: 7500, y: 5000 }], image: null },
    { id: 'map-2', name: 'Park', placements: [], image: null }],
};
let seen = null, planned = [];
initLive({
  state: () => workspace,
  busy: () => false,
  mark: () => 0, observed: () => seen?.observed ?? null, planned: () => planned, preparing: () => false, showMap: () => {},
  observe: (observed, _mark, _game, devices) => { seen = { observed, devices }; },
  execute: async () => null, read: async fields => (fields.op === 'names' ? { artifact: names } : null),
  notice: () => {},
});
const poll = async () => { await $('live-refresh').onclick(); };
// A device's list row: its button holds the name and a line of state and values.
const rows = () => $('live-devices').children.filter(row => row.className !== 'group' && row.className !== 'empty');
const rowOf = id => rows().find(row => row.children[0].children[0].dataset.at === 'pick ' + id);
const group = name => $('live-devices').children.find(row => row.children[0]?.dataset.at === 'group ' + name)?.children[0];
const lineOf = id => rowOf(id).children[0].children[0].children[2].textContent;
const at = (dots, word) => dots.filter(c => c.className.split(' ').includes(word)).map(c => ({ id: c.dataset.at.slice(4), left: c.style.left?.match(/[\d.]+%/)?.[0] }));
const near = () => at($('map-field').children, 'mobile');
const waiting = () => $('map-unlocated').children.map(c => c.dataset.at.slice(4));
const open = id => rowOf(id).children[0].children[0].onclick();
const box = name => $('boxes').children.find(b => b.children[0].children[0].textContent === name);

// Pat enters A, then B, then leaves B while still docked at A: it is drawn beside A, not "not located yet".
replies = [live('0000000000000007', [meet(1, A, 'enter'), meet(2, B, 'enter'), meet(3, B, 'leave')])];
await poll();
assert.equal($('live-status').className, 'hint', $('live-status').textContent);
assert.deepEqual(near().filter(m => m.id === pat).map(m => m.left), ['25%']);
assert.ok(!waiting().includes(pat));

// Without a names table the values are numbered, and the page says what is missing.
assert.match($('live-devices').children[2].children[5].textContent, /field 0=7  field 1=1/);
assert.match($('live-status').textContent, /No names table for this build \(game 00000000000000aa\)/);
assert.deepEqual($('map-choice').children.map(o => o.textContent), ['Forest', 'Park']);
assert.equal($('map-choice').value, 'map-1');

// A card is never heard by radio and is not greyed.
const cardRow = rowOf(card);
assert.match(cardRow.className, /online/);

// A new run in the same session: its log starts again at 1. The page drops what it knew and reads from 0.
asked = [];
replies = [live('0000000000000008', [meet(1, B, 'enter')]), live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.deepEqual(asked.filter(f => f.op === 'live').map(f => f.since), ['3', '0']);
assert.deepEqual(near().filter(m => m.id === pat).map(m => m.left), ['75%']);

// With the build's names table, values are named and a labelled value shows its label.
workspace.names = ['00000000000000aa'];
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.match($('live-devices').children[2].children[5].textContent, /charge=7  team=Blue team \(1\)/);
assert.doesNotMatch($('live-status').textContent, /No names table/);

// Another map chosen: Pat's charger B is not on it, so Pat is not located there.
$('map-choice').value = 'map-2'; $('map-choice').onchange();
assert.deepEqual(near(), []);
assert.ok(waiting().includes(pat));
$('map-choice').value = 'map-1'; $('map-choice').onchange();

// A device whose records no longer replay is named for the bar, first in the table, and Find narrows the table.
devices[1].broken = true;
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.equal(seen.devices, 'charger 0002');
assert.equal(rows()[0], rowOf(B));
$('live-find').value = 'pack'; $('live-find').oninput();
assert.equal(rows().length, 1);
$('live-find').value = ''; $('live-find').oninput();
devices[1].broken = false;

// An unclear answer from the root: the page no longer claims to know it.
replies = [() => ({ status: 503, body: { error: 'serial timeout', uncertain: true } })];
await poll();
assert.equal(seen.observed, null);

// Choosing a device in the list keeps a box of its state open, as JSON, which the next read updates; several may be open.
open(pat); open(A);
const state = () => JSON.parse(box('pack 0003').children[2].children[0].textContent);
const details = () => JSON.parse(box('pack 0003').children[2].children[2].children[1].textContent);
assert.deepEqual([state(), details().shouldBe, details().address], [{ charge: 7, team: 'Blue team (1)' }, { charge: 5 }, pat]);
assert.equal(box('charger 0001').children[0].children[2].hidden, false);
devices[2].values = ['9', '1'];
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.equal(state().charge, 9);
assert.equal($('boxes').children.length, 2);

// A device the setup gives values but that has not joined is neither on the map nor counted: it is in a folded group. One that has joined is
// listed once.
planned = [{ id: '0200000000aa', name: '', class: 'pack', values: 'team=1' }, { id: A, name: '', class: 'charger', values: '' }];
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.equal(group(':absent').textContent, 'Not here yet · 1');
assert.ok(!rowOf('0200000000aa') && !waiting().includes('0200000000aa'));
assert.equal($('live-count').textContent, 4);
group(':absent').onclick();
assert.equal(lineOf('0200000000aa'), 'team=1');
assert.equal(rows().filter(row => row === rowOf(A)).length, 1);
planned = [];

// Devices join, move and go silent while the page watches. Who comes later is marked as new; one that met a device that is by a pinned
// one is drawn there too, also after it left; one not heard from sinks in the list and nothing calls it an error.
const late = '0200000000b1', silent = '020000000004';
devices.push(device(silent, 1, 'member', 125000), device(late, 1));
replies = [live('0000000000000008', [meet(1, B, 'enter'), { number: 2, device: late, neighbor: pat, kind: 'enter', made: 0 }])];
await poll();
const isNew = id => rowOf(id).children[0].children[0].children[1].children.length === 1;
assert.deepEqual([isNew(late), isNew(pat)], [true, false]);
assert.deepEqual(near().filter(m => m.id === late).map(m => m.left), ['75%']);
assert.deepEqual([$('live-status').textContent.replace(/^Read .*/, ''), $('live-count').textContent], ['', '5/6']);
assert.equal(rowOf(silent).children[0].children[0].children[1].children[0].textContent, '2 min');
const packs = rows().filter(row => / 0\d{3}| 00b1/.test(row.children[0].children[0].children[1].textContent) && row.children[0].children[0].children[1].textContent.startsWith('pack'));
assert.equal(packs.at(-1), rowOf(silent));
replies = [live('0000000000000008', [meet(3, B, 'leave'), { number: 4, device: late, neighbor: pat, kind: 'leave', made: 0 }, meet(5, A, 'enter')])];
await poll();
assert.deepEqual(near().map(m => [m.id, m.left]).sort(), [[pat, '25%'], [late, '75%']].sort());
devices.splice(-2);

// A device's last place is kept. Met while by A, the late one stays there when the one it met by A leaves, goes to B and meets it again,
// and when both fall silent; one seen by no pinned device has no place.
const lost = '0200000000b2';
devices.push(device(late, 1), device(lost, 1));
const both = (number, device, neighbor, kind) => ({ number, device, neighbor, kind, made: 0 });
replies = [live('0000000000000009', []), live('0000000000000009', [])];
await poll();
replies = [live('0000000000000009', [both(1, pat, A, 'enter'), both(2, late, pat, 'enter'), both(3, pat, A, 'leave'), both(4, late, pat, 'leave')])];
await poll();
replies = [live('0000000000000009', [both(5, pat, B, 'enter'), both(6, pat, late, 'leave'), both(7, lost, '0200000000b9', 'enter')])];
await poll();
devices.at(-2).heard = 130000;
replies = [live('0000000000000009', [], { newest: 7, oldest: 1 })];
await poll();
assert.deepEqual(near().map(m => [m.id, m.left]).sort(), [[pat, '75%'], [late, '25%']].sort());
assert.deepEqual(waiting().filter(id => id !== card), [lost]);
open(late);
assert.match(box('pack 00b1').children[2].children[1].children[0].textContent, /^Heard 2 min ago · Last seen at charger 0001, \d+ s ago$/);
// What is old shows fainter: a dot by how old its place is, a row by when the device was heard, its name always readable. Not an error.
const seen_ = id => [$('map-field').children.find(c => c.dataset.at === 'dot ' + id)?.style.opacity, ...rowOf(id).children[0].children[0].children.slice(0, 2).map(c => c.style.opacity)];
const ages = [];
for (const heard of [50000, 70000, 130000, 310000, 610000]) {
  devices.at(-2).heard = heard; replies = [live('0000000000000009', [], { newest: 7, oldest: 1 })];
  await poll();
  ages.push(seen_(late)[1]);
}
assert.deepEqual(ages, [1, 0.75, 0.5, 0.3, 0.15]);
assert.deepEqual(seen_(late), [1, 0.15, 0.7]); // Its place is from just now, when one by A met it.
devices.at(-2).broken = true; replies = [live('0000000000000009', [], { newest: 7, oldest: 1 })];
await poll();
assert.deepEqual(seen_(late), [undefined, 1, 1]);
devices.at(-2).broken = false;
// Dots keep their slots when others come and go.
const slot = id => $('map-field').children.find(c => c.dataset.at === 'dot ' + id).style.left;
replies = [live('0000000000000009', [both(8, lost, A, 'enter')])];
await poll();
const before = slot(late);
devices.splice(devices.findIndex(d => d.id === lost), 1);
devices.push(device('020000000009', 1));
replies = [live('0000000000000009', [both(9, '020000000009', A, 'enter')])];
await poll();
assert.equal(slot(late), before);
// A nickname, cut to 24 letters, is shown in place of the name and found by; it is cleared when left empty.
const name = typed => { globalThis.prompt = () => typed; $('boxes').children.find(b => JSON.parse(b.children[2].children[2].children[1].textContent).address === late).children[0].children[1].onclick(); };
name('  Bára <b>\n' + 'x'.repeat(40));
const given = 'Bára <b> ' + 'x'.repeat(15);
assert.equal(rowOf(late).children[0].children[0].children[1].textContent, given);
assert.equal($('map-field').children.find(c => c.dataset.at === 'dot ' + late).children[0].textContent, 'Bára <b…');
$('live-find').value = 'bára'; $('live-find').oninput();
assert.deepEqual(rows().map(r => r.children[0].children[0].dataset.at), ['pick ' + late]);
$('live-find').value = ''; $('live-find').oninput();
assert.ok(box(given));
name('');
assert.ok(box('pack 00b1'));
devices.splice(-2);

$('live-find').value = 'Anna'; $('live-find').oninput();
assert.equal($('live-devices').children[0].textContent, 'Nobody matches “Anna”.');
$('live-find').value = ''; $('live-find').oninput();

// A hard error shows in the status line.
replies = [live('0000000000000009', [], { newest: 9, oldest: 1, error: 'StorageFull' })];
await poll();
assert.match($('live-status').textContent, /Stopped: StorageFull/);
assert.equal($('live-status').className, 'error');

// The page fell behind more than the root keeps: it says so.
replies = [live('0000000000000009', [meet(70, A, 'enter')], { newest: 70, oldest: 15 })];
await poll();
assert.match($('live-status').textContent, /5 meetings missed/);

// A game whose root keeps no views explains why, a full root under "always" included.
replies = [() => ({ status: 409, body: { error: "device: no full root's views are loaded (none without a run, under a partial root, or under remoteReconciliation always)" } })];
await poll();
assert.match($('live-status').textContent, /cannot be watched/);
assert.match($('live-detail').textContent, /remoteReconciliation "always"/);

console.log('Live page: anchors, runs, names tables, maps, hard error, gaps, cards and views refused passed');
