// A game bundle written and read (docs/setups.md#bundles): `writeBundle` and `readBundle` in admin/web/setups.js, which Studio, the
// admin page and `tet` share.
// Usage: node admin/test/bundle.mjs
import assert from 'node:assert/strict';
import { base64, bundleLimit, bundleVersion, isBundle, namesGame, namesLimit, namesTable, readBundle, readyFirst, writeBundle } from '../web/setups.js';

const game = Uint8Array.from({ length: 40000 }, (_, i) => (i * 7) & 255);
game[0] = 0x47; // A package begins with its kind, `G`.
const setup = { number: 3, name: 'Woods', game: 'flag-race', values: 'rounds=3', devices: 'name=A player', cards: '' };
const picture = base64(Uint8Array.from({ length: 30000 }, (_, i) => i & 255));

// The game alone, as Studio's Export bundle can write it.
const alone = readBundle(writeBundle({ game }));
assert.deepEqual([alone.version, alone.game, alone.setups], [bundleVersion, game, []]);
assert.equal(bundleVersion, 2);

// With the game's names table, if there is one: of its package, and only a table. A bundle without says nothing of it.
const names = await namesTable(game, 'class 0 player\nvalue 0 1 score\n');
assert.match(names, /^TETNAMES1 [0-9a-f]{64}\nclass 0 player\n/);
assert.equal(readBundle(writeBundle({ game, names })).names, names);
assert.equal(alone.names, '');
assert.ok(!('names' in JSON.parse(writeBundle({ game }))));
assert.equal(namesGame(names), names.slice(10, 26));
assert.equal(await namesTable(game, ''), '');
// One larger than the workspace keeps is left out.
assert.equal(readBundle(writeBundle({ game, names: await namesTable(game, 'x'.repeat(namesLimit)) })).names, '');
for (const wrong of ['value 0 1 score', 7, names + 'x'.repeat(namesLimit)])
  assert.throws(() => readBundle(JSON.stringify({ ...JSON.parse(writeBundle({ game })), names: wrong })), { code: 'bundleNames' });

// A build's setups, as Studio and `tet bundle` write them: the first is made ready where it opens.
assert.deepEqual(readyFirst([setup, { ...setup, number: 4 }]), [{ ...setup, ready: true }, { ...setup, number: 4 }]);

// Every setup as Prepare left it: its patch, whether it was ready, its map icons, its maps with their pictures, and its places.
const prepared = {
  ...setup, number: 4, prepared: { name: 'Woods', values: 'rounds=5', devices: 'name=A player', cards: '' }, ready: true,
  icons: '020000000001 star #d32f2f',
  maps: [{ name: 'Playing field', type: 'image/jpeg', picture }, { name: 'Cellar' }],
  places: [{ device: '020000000001', map: 'Playing field', x: 2500, y: 10000 }, { device: '020000000002', map: 'Cellar', x: 0, y: 1 }],
};
const text = writeBundle({ game, setups: [setup, prepared] });
assert.equal(JSON.parse(text).format, 'tet-bundle');
assert.ok(isBundle(new TextEncoder().encode(text)) && !isBundle(game));
assert.deepEqual(readBundle(text).setups, [setup, prepared]);
// The picture is in it once, in base64.
assert.equal(text.split(picture).length, 2);
assert.ok(text.length < game.length * 4 / 3 + picture.length + 2000, text.length);

// A setup without what it need not have gets it empty; one not ready says nothing of it.
const sparse = JSON.parse(text);
sparse.setups = [{ number: 1, name: 'Bare', game: 'flag-race', ready: false }];
assert.deepEqual(readBundle(JSON.stringify(sparse)).setups, [{ number: 1, name: 'Bare', game: 'flag-race', values: '', devices: '', cards: '' }]);

// What is no bundle of this version, or a broken one, says why, with the key of the page's text.
const refused = (source, code) => assert.throws(() => readBundle(source), error => error.code === code);
const withSetup = changed => JSON.stringify({ ...JSON.parse(text), setups: [{ ...prepared, ...changed }] });
refused('{"rounds":3}', 'notBundle');
refused(String.fromCharCode(...game.subarray(0, 100)), 'notBundle');
refused(JSON.stringify({ ...JSON.parse(text), version: bundleVersion + 1 }), 'newerBundle');
refused(JSON.stringify({ ...JSON.parse(text), version: 1 }), 'olderBundle');
refused(JSON.stringify({ ...JSON.parse(text), game: '' }), 'bundleGame');
refused(JSON.stringify({ ...JSON.parse(text), game: btoa('x'.repeat(65537)) }), 'bundleGame');
refused(JSON.stringify({ ...JSON.parse(text), setups: [setup, setup] }), 'bundleSetup');
refused(withSetup({ number: 0 }), 'bundleSetup');
refused(withSetup({ icons: 3 }), 'bundleSetup');
refused(withSetup({ ready: 'yes' }), 'bundleSetup');
refused(withSetup({ maps: [{ name: 'Playing field', type: 'image/svg+xml', picture }] }), 'bundleSetup');
refused(withSetup({ maps: [{ name: 'Playing field', type: 'image/jpeg', picture: base64(new Uint8Array(32769)) }] }), 'bundleSetup');
refused(withSetup({ maps: [{ name: 'x'.repeat(33) }] }), 'bundleSetup');
refused(withSetup({ maps: [{ name: 'Cellar' }, { name: 'Cellar' }] }), 'bundleSetup');
refused(withSetup({ places: [{ device: '020000000001', map: 'Attic', x: 0, y: 0 }] }), 'bundleSetup');
refused(withSetup({ places: [{ device: '020000000001', map: 'Cellar', x: 10001, y: 0 }] }), 'bundleSetup');
refused(withSetup({ places: [{ device: 'A player', map: 'Cellar', x: 0, y: 0 }] }), 'bundleSetup');
refused(withSetup({ places: [prepared.places[0], prepared.places[0]] }), 'bundleSetup');
assert.throws(() => writeBundle({ game: new Uint8Array() }));

// A setup places its devices on at most 8 maps, as the root's notes keep them.
const maps = n => Array.from({ length: n }, (_, i) => ({ name: 'Map ' + i }));
assert.equal(readBundle(withSetup({ maps: maps(8), places: [] })).setups[0].maps.length, 8);
refused(withSetup({ maps: maps(9), places: [] }), 'bundleSetup');

// A bundle is at most 4 MiB, written or read; a larger one says so, also where its setups are all right.
assert.equal(bundleLimit, 4 << 20);
const full = Array.from({ length: 16 }, (_, i) => ({ ...setup, number: i + 1, maps: Array.from({ length: 8 }, (_, m) => ({ name: 'Map ' + m, type: 'image/jpeg', picture })) }));
assert.throws(() => writeBundle({ game, setups: full }), error => error.code === 'bundleTooLarge' && /at most 4 MiB/.test(error.message));
refused(JSON.stringify({ ...JSON.parse(text), setups: full }), 'bundleTooLarge');
assert.equal(readBundle(writeBundle({ game, setups: full.slice(0, 8) })).setups.length, 8);
console.log('Bundles written and read: passed');
