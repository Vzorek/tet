// The live view's page logic (docs/live-view.md#where-a-device-is-drawn) in Node, against scripted `live` replies and
// a minimal DOM: a device still docked at one placed device is drawn beside it after leaving another; a new run in the
// same session reads its encounter log from the start; values are named and labelled by the build's names table, or
// `field N` without one; the map shown is one of the workspace's maps; a hard error, a gap in the log, a card and a
// game without views each show as the doc says.
// Usage: node admin/test/live-page.mjs
import assert from 'node:assert/strict';

class Element {
  constructor(tag = 'div') { this.tag = tag; this.children = []; this.textContent = ''; this.className = ''; this.style = {}; this.title = ''; }
  append(...items) { for (const item of items) { item.parent = this; this.children.push(item); } }
  replaceChildren(...items) { this.children = []; this.append(...items); }
  remove() { this.parent.children = this.parent.children.filter(c => c !== this); }
  get lastChild() { return this.children.at(-1); }
  querySelectorAll(selector) { return this.children.filter(c => selector === '.marker' && c.className.split(' ').includes('marker')); }
  getBoundingClientRect() { return { left: 0, top: 0, width: 100, height: 100 }; }
}
const elements = new Map();
globalThis.document = {
  getElementById: id => { if (!elements.has(id)) elements.set(id, new Element()); return elements.get(id); },
  createElement: tag => new Element(tag),
};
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
const device = (id, cls, kind = 'member', heard = 1000) => ({ id, class: cls, kind, admitted: 1, heard, broken: false, values: [], drift: {} });
const devices = [device(A, 0), device(B, 0), { ...device(pat, 1), values: ['7', '1'], drift: { 0: '5' } }, device(card, 2, 'guest', null)];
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
initLive({
  state: () => workspace,
  busy: () => false,
  execute: async fields => (fields.op === 'names' ? { artifact: names } : null),
  notice: () => {},
});
const poll = async () => { await $('live-refresh').onclick(); };
const near = () => $('map-field').children.filter(c => c.className === 'marker mobile').map(c => ({ id: c.title, left: c.style.left }));

// Pat enters A, then B, then leaves B while still docked at A: it is drawn beside A, not "not located yet".
replies = [live('0000000000000007', [meet(1, A, 'enter'), meet(2, B, 'enter'), meet(3, B, 'leave')])];
await poll();
assert.equal($('live-status').className, '', $('live-status').textContent);
assert.deepEqual(near().filter(m => m.id === pat).map(m => m.left), ['25%']);
assert.doesNotMatch($('map-unlocated').textContent, /0003/);

// Without a names table the values are numbered, and the page says what is missing.
assert.match($('live-devices').children[2].children[5].textContent, /field 0=7 \(should 5\)  field 1=1/);
assert.match($('live-status').textContent, /No names table for this build \(game 00000000000000aa\)/);
assert.deepEqual($('map-choice').children.map(o => o.textContent), ['Forest', 'Park']);
assert.equal($('map-choice').value, 'map-1');

// A card is never heard by radio and is not greyed.
const cardRow = $('live-devices').children[3];
assert.match(cardRow.className, /online/);
assert.match(cardRow.children[3].textContent, /via its host/);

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
assert.match($('live-devices').children[2].children[5].textContent, /charge=7 \(should 5\)  team=Blue team \(1\)/);
assert.doesNotMatch($('live-status').textContent, /No names table/);

// Another map chosen: Pat's charger B is not on it, so Pat is not located there.
$('map-choice').value = 'map-2'; $('map-choice').onchange();
assert.deepEqual(near(), []);
assert.match($('map-unlocated').textContent, /0003/);
$('map-choice').value = 'map-1'; $('map-choice').onchange();

// A hard error shows in the status line.
replies = [live('0000000000000008', [meet(1, B, 'enter')], { error: 'StorageFull' })];
await poll();
assert.match($('live-status').textContent, /Hard error StorageFull/);
assert.equal($('live-status').className, 'error');

// The page fell behind more than the root keeps: it says so.
replies = [live('0000000000000008', [meet(70, A, 'enter')], { newest: 70, oldest: 7 })];
await poll();
assert.match($('live-status').textContent, /5 encounters were dropped/);

// A game whose root keeps no views explains why, a full root under "always" included.
replies = [() => ({ status: 409, body: { error: "device: no full root's views are loaded (none without a run, under a partial root, or under remoteReconciliation always)" } })];
await poll();
assert.match($('live-status').textContent, /no live view.*remoteReconciliation "always"/);
console.log('Live page: anchors, runs, names tables, maps, hard error, gaps, cards and views refused passed');
