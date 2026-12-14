// The live view's page logic (docs/admin-internals.md) in Node, against scripted `live` replies and
// a minimal DOM: a device still docked at one placed device is drawn beside it after leaving another; a new run in the
// same session reads its encounter log from the start; values are named and labelled by the build's names table, or
// `field N` without one; the map shown is one of the workspace's maps; a hard error, a gap in the log, a card and a
// game without views each show as the doc says, and a partial root's joined devices count as there.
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
  contains() { return false; }
  replaceWith(item) { this.parent.children[this.parent.children.indexOf(this)] = item; item.parent = this.parent; }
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
  if (fields.op === 'devices') return { ok: true, json: async () => ({ observed: seen.observed, devices: roster }) };
  const reply = fields.op === 'labels'
    ? { status: 200, body: { labels: { game: '00000000000000aa', name: 'charging', revision: 1, classes: [{ name: 'charger' }, { name: 'pack' }, { name: 'card', guest: true }] } } }
    : replies.shift()(Number(fields.since));
  return { ok: reply.status === 200, json: async () => reply.body };
};

const observed = (session, error = 'none') => ({ mac: '020000000000', session: session.slice(-8), setup: '0001', game: '00000000000000aa', running: '1', error });
const device = (id, cls, kind = 'member', heard = 1000) => ({ id, class: cls, kind, admitted: 1, heard, broken: false, values: [] });
const devices = [device(A, 0), device(B, 0), { ...device(pat, 1), values: ['7', '1'] }, device(card, 2, 'guest', null)];
const classes = { 1: { fields: [{ code: 131073 }, { code: 131074 }], components: [] } };
const live = (run, entries, { newest = entries.at(-1)?.number ?? 0, oldest = entries[0]?.number ?? 0, error } = {}) => since => ({
  status: 200,
  body: { observed: observed(run, error), devices, classes, encounters: { newest, oldest, since, entries: entries.filter(e => e.number > since) } },
});
const meet = (number, neighbor, kind) => ({ number, device: pat, neighbor, kind, made: 0 });

// What the root says of the devices: both chargers are placed on the map Forest, and one device waits for a class.
const waits = '0200000000c1';
const told = (id, state, more = {}) => ({ id, state, class: '', type: 'badge', heard: 500, name: '', map: '', x: 0, y: 0, nickname: '', ...more });
let seen = null, preparing = false;
const roster = { setup: 'aa', started: false, classes: { badge: ['pack', 'charger'], lamp: ['charger'] }, list: [
  told(A, 'joined', { class: 'charger', map: 'Forest', x: 2500, y: 5000 }), told(B, 'joined', { class: 'charger', map: 'Forest', x: 7500, y: 5000 }), told(pat, 'joined', { class: 'pack' }),
  told(waits, 'waiting') ] };
const { countWarnings, eventName, initLive, parseNames, sharedName, warnings, withoutClass } = await import('../web/live.js');
// Two maps; the page shows the first. The workspace has the names table of game aa.
const names = 'TETNAMES1 00000000000000aa' + 'b'.repeat(48) + '\nclass 1 pack\nvalue 1 131073 charge\nvalue 1 131074 team\nvalue 1 131075 reach\nparam 1 131075 setup\n' +
  'label 1 131074 1 Blue team\nshared 0 boss_hp\nevent 1 2 drink_a_potion\n';
const workspace = {
  revision: 1, names: [],
  maps: [{ id: 'map-1', name: 'Forest', image: null },
    { id: 'map-2', name: 'Park', image: null }],
};
let planned = [], commands = [], cards = undefined, sentCards = undefined, shown = null;
let mute = false, notices = [];
const command = async (op, fields) => {
  if (mute) { seen.observed = null; return null; }
  commands.push([op, ...Object.values(fields)]); return { observed: seen.observed }; };
const questions = [];
initLive({
  cards: () => cards, saveCards: async (lines, started) => { commands.push(['cards', lines, started]); cards = lines; return !mute; },
  sentCards: () => sentCards, putBackCards: async lines => { commands.push(['put back', lines]); cards = lines; },
  state: () => workspace,
  busy: () => false,
  mark: () => 0, observed: () => seen?.observed ?? null, planned: () => planned, command, link: command, ask: async (anchor, question, act, loss) => { questions.push(loss); return true; }, preparing: () => preparing, showMap: () => {},
  observe: (observed, _mark, _game, devices) => { seen = { observed, devices }; }, shownSetup: () => shown,
  execute: async () => null, read: async fields => (fields.op === 'names' ? { artifact: names } : null),
  notice: (...all) => notices.push(all), said: () => 'Why.', free: async () => {},
});
const settled = () => new Promise(done => setTimeout(done, 20));
const poll = async () => { await $('live-refresh').onclick(); };
// A device's list row: its button holds the name and a line of state and values.
const rows = () => $('live-devices').children.filter(row => !/^(group|empty|guest|card)\b/.test(row.className));
const rowOf = id => rows().find(row => row.children[0].children.some(c => c.dataset.at === 'pick ' + id));
const group = name => $('live-devices').children.find(row => row.children[0]?.dataset.at === 'group ' + name)?.children[0];
const lineOf = id => rowOf(id).children[0].children[0].children[2].textContent;
const at = (dots, word) => dots.filter(c => c.className.split(' ').includes(word)).map(c => ({ id: c.dataset.at.slice(4), left: c.style.left?.match(/[\d.]+%/)?.[0] }));
const near = () => at($('map-field').children, 'mobile');
const waiting = () => $('map-unlocated').children.map(c => c.dataset.at.slice(4));
const open = id => rowOf(id).children[0].children[0].onclick();
const box = name => $('boxes').children.find(b => b.children[0].children[0].textContent === name);

Object.assign(roster.list[0], { name: 'A' }); Object.assign(roster.list[2], { name: 'Q7', nickname: 'Pat', guest: { id: '0a0b0c0d0e0f', class: 'card', colour: 2, marking: 17, seen: 100 } }); roster.list[0].guest = { id: '0a0b0c0d0e10', class: '', colour: null, marking: null, seen: 100 }; Object.assign(roster.list[3], { name: '<b>' });
// Pat enters A, then B, then leaves B while still docked at A: it is drawn beside A, not "not located yet".
replies = [live('0000000000000007', [meet(1, A, 'enter'), meet(2, B, 'enter'), meet(3, B, 'leave')])];
await poll();
assert.equal($('live-status').className, 'hint', $('live-status').textContent);
assert.deepEqual(near().filter(m => m.id === pat).map(m => m.left), ['25%']);
assert.ok(!waiting().includes(pat));

// Without a names table the values are numbered, and the page says what is missing.
// In the list they would say nothing.
assert.equal(lineOf(pat), '');
assert.match($('live-status').textContent, /Values have no names/);
assert.deepEqual($('map-choice').children.map(o => o.textContent), ['Forest', 'Park']);
assert.equal($('map-choice').value, 'map-1');

// What is printed on a device shows in its row whatever it is called, once, and is found by; one without has no label.
const label = id => { const strong = rowOf(id).children[0].children.find(c => c.dataset.at?.startsWith('pick ')).children[1]; return [strong.children[0]?.textContent, strong.textContent.trim()]; };
assert.deepEqual([pat, A, B, waits].map(label), [['Q7', 'Pat'], ['A', ''], [undefined, 'badge 0002'], ['<b>', '']]);
preparing = true; $('map-choice').onchange();
assert.deepEqual([pat, A, B, waits].map(label), [['Q7', 'Pat'], ['A', ''], [undefined, 'badge 0002'], ['<b>', '']]);
$('live-find').value = 'q7'; $('live-find').oninput();
assert.deepEqual(rows(), [rowOf(pat)]);
$('live-find').value = ''; $('live-find').oninput();
// The card on a reader stands under its device, in words of what is on it, until the root no longer says so; one without a class is as good.
const under = id => { const all = $('live-devices').children, next = all[all.indexOf(rowOf(id)) + 1]; return next?.className === 'guest' ? next.children[0].children.filter(c => c.tag !== 'small').map(c => [c.children[0]?.textContent, c.textContent].filter(part => part !== undefined).join('|')) : null; };
assert.deepEqual([pat, A, B].map(under), [['colour 2, marking 17', 'card'], ['0e10', ''], null]);
preparing = false; $('map-choice').onchange();
assert.deepEqual([pat, A, B].map(under), [['colour 2, marking 17', 'card'], ['0e10', ''], null]);
// Its host says so again every minute; the root forgets it after 150 s.
const there = roster.list[2].guest; delete roster.list[0].guest;
const seenFor = async ms => { there.seen = ms; for (let i = 0; i < 7; ++i) await poll(); return under(pat); };
assert.deepEqual(await seenFor(80000), ['colour 2, marking 17', 'card']);
assert.ok(!$('live-devices').children.find(r => r.className === 'guest').children[0].style.opacity.toString().startsWith('0'));
assert.deepEqual(await seenFor(140000), ['colour 2, marking 17', 'card']);
assert.equal(await seenFor(150001), null);
for (const d of roster.list) delete d.guest;
replies = [live('0000000000000007', [meet(3, B, 'leave')])]; preparing = true;
await poll();
assert.equal(under(pat), null);
// The guests that the setup gives a class: one is added to the rows there are, and taken off, before the start only.
await $('add-guest').onclick();
assert.deepEqual(commands, []);
cards = ['colour=1 marking=3 card']; $('map-choice').onchange();
const cardRows = () => $('live-devices').children.filter(row => row.className === 'card').map(row => row.children[0]);
assert.equal(cardRows()[0].children[0].children[0].children[0].textContent, 'colour 1, marking 3');
const guestForm = () => $('live-devices').children[1]?.children[0];
const submit = async () => { await guestForm().onsubmit({ preventDefault() {} }); await settled(); };
replies = Array(9).fill(live('0000000000000007', [meet(3, B, 'leave')]));
$('add-guest').onclick();
guestForm().children[2].value = '0A0B0C0D0E0F';
await submit();
assert.deepEqual(commands.splice(0), [['cards', ['colour=1 marking=3 card', 'uid=0a0b0c0d0e0f card'], false]]);
roster.started = true;
await cardRows()[0].children[1].onclick(); await settled();
assert.deepEqual(commands.splice(0), []);
await poll();
$('add-guest').onclick();
assert.notEqual(guestForm()?.tag, 'form');
roster.started = false; cards = undefined; replies = [live('0000000000000007', [meet(3, B, 'leave')])];
await poll();
roster.list.forEach(d => { d.name = d.nickname = ''; }); preparing = false; $('map-choice').onchange();

// Who waits for a class comes first, and can be given one that its type can play.
assert.equal(group(':waiting').textContent, 'Waiting for a class · 1');
assert.equal(withoutClass(), 1);
roster.list[3].heard = 90000; assert.equal(withoutClass(), 0); roster.list[3].heard = 500;
// Classes linked by hand warn of too few or too many devices: two chargers, one pack.
shown = { assignments: 'name=A charger\nmanual=3- charger\nmanual=0-0 pack power=1\nmanual pack' };
assert.deepEqual(countWarnings(), ['charger: 2 devices, it expects at least 3.', 'pack: 1 device, it expects at most 0.']);
shown = { assignments: 'manual=1-2 charger\nmanual pack' }; assert.deepEqual(countWarnings(), []); shown = null;
assert.equal(rows()[0], rowOf(waits));
const choiceOf = id => rowOf(id).children[0].children.find(c => c.tag === 'select');
assert.deepEqual(choiceOf(waits).children.map(o => o.value), ['', 'pack', 'charger']);
assert.equal(choiceOf(pat), undefined);

// While setting up, everyone can, until the game has started. Those that are ticked are given what all of them can play, at once.
preparing = true; $('map-choice').onchange();
assert.equal(choiceOf(pat).value, 'pack');
const tick = id => rowOf(id).children[0].children[0].onchange();
roster.list[3].type = 'lamp';
replies = [live('0000000000000007', [meet(3, B, 'leave')])];
await poll();
tick(pat); tick(waits);
const give = () => $('give').children[0];
assert.deepEqual(give().children.map(o => [o.value, !!o.disabled]), [[' ', true], ['', false], ['pack', true], ['charger', false]]);
assert.match(give().children[2].textContent, /lamp/);
replies = [live('0000000000000007', [meet(3, B, 'leave')])];
give().value = 'charger'; give().onchange(); await settled();
assert.deepEqual(commands.splice(0), [['link', 'charger', pat + '_' + waits]]);
// One that has joined starts over in its new class, which is asked first.
assert.deepEqual(questions.splice(0), ['1 device starts over. What it played is lost.']);
// It can be undone: each gets back the class it had.
const undo = notices.at(-1)[3];
assert.match(notices.at(-1)[0], /2 devices: charger/);
Object.assign(roster.list[2], { class: 'charger' }); Object.assign(roster.list[3], { class: 'charger', state: 'linked' });
replies = Array(3).fill(live('0000000000000007', [meet(3, B, 'leave')]));
await poll();
undo.act(); await settled();
assert.deepEqual(commands.splice(0), [['link', 'pack', pat], ['unlink', waits]]);
Object.assign(roster.list[2], { class: 'pack' }); Object.assign(roster.list[3], { class: '', state: 'waiting' });
await poll();
// Where the answer is lost, what came of it is said once the root answers again: those that did not get it are named and stay ticked.
tick(pat); tick(waits); mute = true;
give().value = 'charger'; give().onchange(); await settled();
mute = false; Object.assign(roster.list[2], { class: 'charger' });
replies = Array(2).fill(live('0000000000000007', [meet(3, B, 'leave')]));
await poll();
assert.match(notices.at(-1)[0], /Not given to <b>\. Why/);
assert.match(give().children[0].textContent, /1 device/);
Object.assign(roster.list[2], { class: 'pack' }); tick(waits); await poll(); commands.splice(0);
// Nothing moves under the hand: the rows stay where they are, and get their places as the pointer leaves. Someone new goes to the end.
const placesNow = () => rows().map(r => r.children[0].children.find(c => c.dataset.at?.startsWith('pick ')).dataset.at.slice(5)), stood = placesNow();
assert.equal(stood[0], waits);
Object.assign(roster.list[3], { state: 'joined', class: 'charger' }); roster.list.push(told('0200000000c2', 'waiting'));
replies = [live('0000000000000007', [meet(3, B, 'leave')])];
await poll();
assert.deepEqual(placesNow(), [...stood, '0200000000c2']);
assert.equal(choiceOf(waits).value, 'charger');
$('devices').onpointerleave({ pointerType: 'mouse' });
assert.equal(placesNow()[0], '0200000000c2');
$('devices').onpointerenter({ pointerType: 'mouse' });
Object.assign(roster.list[3], { state: 'waiting', class: '' }); roster.list.pop();
$('only-none').onclick();
replies = [live('0000000000000007', [meet(3, B, 'leave')])];
await poll();
assert.deepEqual(rows().map(r => r.children[0].children[1].dataset.at), ['pick ' + waits]);
$('only-all').onclick();
// A place and a nickname go to the setup; the place shows at once.
const type = async (input, text) => { input.value = text; input.oninput(); await input.onkeydown({ key: 'Enter', preventDefault() {} }); };
const pickOf = id => rowOf(id).children[0].children[1];
pickOf(pat).parent.children[3].onclick();
const typing = $('live-devices').children.flatMap(row => row.children[0]?.children ?? []).find(c => c.className === 'renaming').children;
typing[0].value = 'two '; typing[0].oninput();
assert.deepEqual([typing[0].value, typing[1].textContent], ['two ', '20 left']);
typing[0].value = 'x'.repeat(40); typing[0].oninput();
assert.deepEqual([typing[0].value.length, typing[1].textContent], [24, '0 left']);
await type(typing[0], 'Béďa ' + 'x'.repeat(40));
assert.deepEqual(commands.splice(0), [['nickname', pat + '.' + Buffer.from('Béďa ' + 'x'.repeat(19)).toString('hex')]]);
// What did not reach the root says so, with what sends it again; left alone, it goes some time after the root was read without it.
const retry = row => row.children[0].children.find(c => c.dataset.at?.startsWith('again '));
const failing = async name => {
  mute = true; pickOf(pat).parent.children.find(c => c.dataset.at === 'pen ' + pat).onclick();
  await type($('live-devices').children.flatMap(row => row.children[0]?.children ?? []).find(c => c.className === 'renaming').children[0], name);
  mute = false; commands.splice(0); replies = Array(9).fill(live('0000000000000007', [meet(3, B, 'leave')]));
};
await failing('Cyril'); await poll();
assert.match(pickOf(pat).children[2].textContent, /not sent: Cyril/);
retry(rowOf(pat)).onclick(); await settled();
assert.deepEqual(commands.splice(0), [['nickname', pat + '.' + Buffer.from('Cyril').toString('hex')]]);
roster.list[2].nickname = 'Cyril'; await poll();
assert.ok(!retry(rowOf(pat)));
await failing('Dan'); await poll();
const now = Date.now; Date.now = () => now() + 61000; await poll(); Date.now = now;
assert.ok(!retry(rowOf(pat)));
// So does a card that the game on the root was not made with, or still has.
await poll(); cards = ['uid=0a0b0c0d0e0f card']; sentCards = ['colour=1 marking=3 card']; $('map-choice').onchange();
const marked = $('live-devices').children.filter(row => row.className === 'card');
assert.deepEqual(marked.map(row => row.children[0].children[0].children[1].textContent), ['not sent', 'not taken out yet']);
await retry(marked[1]).onclick(); await settled();
assert.deepEqual(commands.splice(0), [['cards', ['uid=0a0b0c0d0e0f card'], false]]);
cards = sentCards = undefined;
// One that was tried here and nobody sends again is given up.
cards = []; sentCards = []; mute = true; $('add-guest').onclick(); guestForm().children[2].value = '0A0B0C0D0E0F'; await submit();
mute = false; commands.splice(0); Date.now = () => now() + 61000; await poll(); Date.now = now;
assert.deepEqual(commands.splice(0), [['put back', []]]);
cards = sentCards = undefined; await poll();
roster.list[2].nickname = 'Béďa'; roster.started = true;
replies = [live('0000000000000007', [meet(3, B, 'leave')])];
await poll();
// After the start, one that plays keeps its class; one without a class can still be given one.
assert.deepEqual([choiceOf(pat).disabled, choiceOf(waits).disabled, rowOf(pat).children[0].children[0].disabled], [true, undefined, true]);
assert.match(choiceOf(pat).title, /plays already/);
assert.equal(rowOf(pat).children[0].children[1].children[1].children[0].textContent, 'Q7');
roster.list[2].nickname = ''; preparing = false; $('map-choice').onchange();
replies = [live('0000000000000007', [meet(3, B, 'leave')])];
await poll();

// A card shows only under the device it is on: with what the run says of it, and its state a click away.
assert.ok(!rowOf(card) && !group('card') && !waiting().includes(card));
roster.list[1].guest = { id: card, class: 'card', colour: null, marking: 5, seen: 100 };
const cardRow = () => $('live-devices').children.find(row => row.className.startsWith('guest'))?.children[0];
for (let i = 0; i < 7 && !cardRow(); ++i) { replies = [live('0000000000000007', [meet(3, B, 'leave')])]; await poll(); }
cardRow().onpointerenter({ pointerType: 'mouse' });
assert.ok(box('card 0e0f') && !box('card 0e0f').className.includes('pinned'));
cardRow().onpointerleave(); assert.ok(!box('card 0e0f'));
cardRow().onclick(); assert.ok(box('card 0e0f').className.includes('pinned'));
const dots = [...$('map-field').children, ...$('map-unlocated').children].map(c => c.dataset.at);
assert.ok(!dots.includes('dot ' + card));
delete roster.list[1].guest; box('card 0e0f').children[0].children[2].onclick();

// A new session: its log starts again at 1. The page drops what it knew and reads from 0.
asked = [];
replies = [live('0000000000000008', [meet(1, B, 'enter')]), live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.deepEqual(asked.filter(f => f.op === 'live').map(f => f.since), ['3', '0']);
assert.deepEqual(near().filter(m => m.id === pat).map(m => m.left), ['75%']);

// With the build's names table, values are named and a labelled value shows its label.
workspace.names = ['00000000000000aa'];
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.match(lineOf(pat), /charge=7  team=Blue team/);
assert.doesNotMatch($('live-status').textContent, /have no names/);

assert.deepEqual([sharedName(0), sharedName(1), eventName(1, 2), eventName(0, 2)], ['boss hp', 'value 1', 'drink a potion', 'event 2']);
// Another map chosen: Pat's charger B is not on it, so Pat is not located there.
$('map-choice').value = 'map-2'; $('map-choice').onchange();
assert.deepEqual(near(), []);
assert.ok(waiting().includes(pat));
$('map-choice').value = 'map-1'; $('map-choice').onchange();

// A device whose records no longer replay is named for the bar, first in the table, and Find narrows the table.
devices[1].broken = true;
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.equal(seen.devices, 'badge 0002');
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
const state = () => JSON.parse(box('Q7').children[2].children[0].textContent);
const details = () => JSON.parse(box('Q7').children[2].children[3].children[1].textContent);
assert.deepEqual([state(), details().address], [{ charge: 7, team: 'Blue team (1)' }, pat]);
assert.equal(box('A').children[0].children[2].hidden, false);
devices[2].values = ['9', '1'];
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.equal(state().charge, 9);
assert.equal($('boxes').children.length, 2);

// A parameter of the game is in no line, hover or state, only in a closed fold of the box; what all of a class share is not in the line.
const other = '0200000000b7', kept = classes[1].fields;
classes[1].fields = [{ code: 131075 }, ...kept];
Object.assign(devices[2], { values: ['40', '9', '1'] });
devices.push({ ...device(other, 1), values: ['40', '3', '1'] });
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.deepEqual([lineOf(pat), lineOf(other)], ['charge=9', 'charge=3']);
assert.match(rowOf(pat).children[0].children[0].title, /charge=9 .*team=Blue team$/);
assert.deepEqual(state(), { charge: 9, team: 'Blue team (1)' });
const fold = box('Q7').children[2].children[2];
assert.deepEqual([fold.hidden, !!fold.open, fold.children[0].textContent, JSON.parse(fold.children[1].textContent)], [false, false, 'Parameters', { reach: 40 }]);
assert.deepEqual(parseNames(names.replace(/param.*\n/, '')).get(1).params, new Set()); // An older table has none, so every value shows.
assert.ok(box('A').children[2].children[2].hidden);
devices.pop(); classes[1].fields = kept; Object.assign(devices[2], { values: ['9', '1'] });

// A device the setup gives values but that has not joined is neither on the map nor counted: it is in a folded group. One that has joined is
// listed once.
planned = [{ id: '0200000000aa', name: '', class: 'pack', values: 'team=1' }, { id: A, name: '', class: 'charger', values: '' }];
replies = [live('0000000000000008', [meet(1, B, 'enter')])];
await poll();
assert.equal(group(':absent').textContent, 'Not here yet · 1');
assert.ok(!rowOf('0200000000aa') && !waiting().includes('0200000000aa'));
assert.equal($('live-count').textContent, 3);
group(':absent').onclick();
assert.equal(lineOf('0200000000aa'), 'team=1');
assert.equal(rows().filter(row => row === rowOf(A)).length, 1);
// So does one that its name tells, until the device that keeps that name is heard.
planned = [{ id: '', name: 'box-9', class: 'pack', values: 'team=1' }];
await poll(); assert.equal(group(':absent').textContent, 'Not here yet · 1');
const unnamed = roster.list.find(d => d.id === pat).name;
roster.list.find(d => d.id === pat).name = 'box-9';
for (let i = 0; i < 7; ++i) await poll();
assert.equal(group(':absent'), undefined);
roster.list.find(d => d.id === pat).name = unnamed;
planned = [];

// Devices join, move and go silent while the page watches. Who comes later is marked as new; one that met a device that is by a pinned
// one is drawn there too, also after it left; one not heard from sinks in the list and nothing calls it an error.
const late = '0200000000b1', silent = '020000000004';
devices.push(device(silent, 1, 'member', 300000), device(late, 1));
replies = [live('0000000000000008', [meet(1, B, 'enter'), { number: 2, device: late, neighbor: pat, kind: 'enter', made: 0 }])];
await poll();
const isNew = id => rowOf(id).children[0].children[0].children[1].children.some(c => c.tag === 'em');
assert.deepEqual([isNew(late), isNew(pat)], [true, false]);
assert.deepEqual(near().filter(m => m.id === late).map(m => m.left), ['75%']);
assert.deepEqual([$('live-status').textContent.replace(/^Read .*/, ''), $('live-count').textContent], ['', '4/5']);
assert.equal(rowOf(silent).children[0].children[0].children[1].children[0].textContent, '5 min');
const packs = rows().filter(row => / 0\d{3}| 00b1/.test(row.children[0].children[0].children[1].textContent) && row.children[0].children[0].children[1].textContent.startsWith('pack'));
assert.equal(packs.at(-1), rowOf(silent));
// One that is only quiet, with nothing to record, is there: it counts and keeps its place.
devices.at(-2).heard = 230000; devices[2].heard = 310000; replies = [live('0000000000000008', [], { newest: 2, oldest: 1 })];
await poll();
assert.equal($('live-count').textContent, '4/5');
assert.ok(rows().indexOf(rowOf(silent)) < rows().indexOf(rowOf(pat)));
devices.at(-2).heard = 300000; devices[2].heard = 1000;
assert.equal(group(':new').textContent, 'new · 1'); assert.equal(rows()[0], rowOf(late));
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
assert.match(box('pack 00b1').children[2].children[1].children[0].textContent, /^Heard 2 min ago · Last seen at A, \d+ s ago$/);
// What is old shows fainter: a dot by how old its place is, a row by when the device was heard, its name always readable. Not an error.
const seen_ = id => [$('map-field').children.find(c => c.dataset.at === 'dot ' + id)?.style.opacity, ...rowOf(id).children[0].children[0].children.slice(0, 2).map(c => c.style.opacity)];
const ages = [];
for (const heard of [130000, 230000, 310000, 370000, 610000, 910000]) {
  devices.at(-2).heard = heard; replies = [live('0000000000000009', [], { newest: 7, oldest: 1 })];
  await poll();
  ages.push(seen_(late)[1]);
}
assert.deepEqual(ages, [1, 1, 0.75, 0.5, 0.3, 0.15]);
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
const name = async typed => { const bar = $('boxes').children.find(b => JSON.parse(b.children[2].children[3].children[1].textContent).address === late).children[0]; bar.children[1].onclick(); await type(bar.children[0].children[0], typed); };
await name('Bára <b> ' + 'x'.repeat(40));
const given = 'Bára <b> ' + 'x'.repeat(15);
assert.equal(rowOf(late).children[0].children[0].children[1].textContent, given);
assert.equal($('map-field').children.find(c => c.dataset.at === 'dot ' + late).children[0].textContent, 'Bára <b…');
$('live-find').value = 'bára'; $('live-find').oninput();
assert.deepEqual(rows().map(r => r.children[0].children[0].dataset.at), ['pick ' + late]);
$('live-find').value = ''; $('live-find').oninput();
assert.ok(box(given));
await name('');
assert.ok(box('pack 00b1'));
devices.splice(-2);

$('live-find').value = 'Anna'; $('live-find').oninput();
assert.equal($('live-devices').children[0].textContent, 'Nobody matches “Anna”.');
$('live-find').value = ''; $('live-find').oninput();

// A hard error shows in the status line.
replies = [live('0000000000000009', [], { newest: 9, oldest: 1, error: 'StorageFull' })];
await poll();
assert.match($('live-status').textContent, /Stopped: Storage is full/);
assert.equal($('live-status').className, 'error');

// The page fell behind more than the root keeps: it says so.
replies = [live('0000000000000009', [meet(70, A, 'enter')], { newest: 70, oldest: 15 })];
await poll();
assert.match($('live-status').textContent, /5 meetings missed/);

// A game whose root keeps no views explains why, calmly: a partial root is no fault.
replies = [() => ({ status: 409, body: { error: "device: no full root's views are loaded (none without a session, or under a partial root)" } })];
await poll();
assert.match($('live-status').textContent, /^Partial root: it says who joined/);
assert.equal($('live-status').className, 'hint note');
assert.match($('live-detail').textContent, /a partial root keeps none/);
// Those that the root's roster says joined are counted all the same.
assert.equal(String($('live-count').textContent), String(roster.list.filter(d => d.state === 'joined').length));

// A warning names the devices as the page does.
assert.equal(warnings(`invariant "hp" does not hold: device ${pat}, ${B} and 2 more`)[0].detail, 'hp: Q7, badge 0002, + 2. The game goes on. Its designer knows what it means.');

console.log('Live page: anchors, sessions, names tables, maps, hard error, gaps, cards and views refused passed');
