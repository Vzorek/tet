// A game's own setups, and the workspace's setups of the same numbers: what Prepare changed in one is a patch on the game's,
// kept until the game's own changes (docs/app.md#setups-changed-in-prepare). Used by the page (app.js) and by the simulated
// game (studio/simulator/game.js), so both follow the game alike.
//
// And game bundles (docs/setups.md#bundles): one file with a game's package and, if it likes, setups of it, with what the admin page
// prepared in them. Written by Studio, by the admin page and by `tet bundle`; read by the admin page and by `tet deploy`. They are
// here, in a file that every host of the page serves already, and that has no imports, so that Node can use it too.
//
// And the revision that a build needs for the root to play it (docs/app.md#build-and-run), used by the page, by Studio and by
// `tet deploy`.

/// What a setup is made of besides its number, as the workspace keeps it.
export const setupFields = ['name', 'game', 'info', 'assignments', 'cards'];

/// The most setups that a workspace holds (admin/src/core.cpp, docs/admin.md#setups).
export const mostSetups = 16;

/// A setup as `tet build` writes it to `.tet/setups/` (docs/setups.md), in the workspace's fields.
export function fromBuilt(setup) {
  return { number: setup.number, name: setup.name ?? '', game: setup.game ?? '', info: setup.values ?? '', assignments: setup.devices ?? '', cards: setup.cards ?? '' };
}

/// The other way: a setup of the workspace as `tet build` writes it.
export function toBuilt(setup) {
  return { number: setup.number, name: setup.name ?? '', game: setup.game ?? '', values: setup.info ?? '', devices: setup.assignments ?? '', cards: setup.cards ?? '' };
}

/// Whether two setups say the same.
export function same(one, other) {
  return setupFields.every(key => String(one?.[key] ?? '').trim() === String(other?.[key] ?? '').trim());
}

/// A workspace's setup as a bundle holds it (docs/setups.md#bundles): the game's own setup `own`, if it has one, with what Prepare changed
/// in `setup` as `prepared`, a patch on it.
export function toBundled(setup, own) {
  const entry = toBuilt(own ?? setup);
  if (own && !same(setup, own)) { const { name, values, devices, cards } = toBuilt(setup); entry.prepared = { name, values, devices, cards }; }
  return entry;
}

/// The other way: `own`, the game's setup, and `setup`, the workspace's, which is `own` with the patch on it.
export function fromBundled(entry) {
  return { own: fromBuilt(entry), setup: fromBuilt({ ...entry, ...entry.prepared }) };
}

/// What the workspace's setup `kept` becomes when the game's own goes from `was` (null the first time) to `now`: `save`, the fields to save
/// over it, or null to leave it; `reset`, whether that drops a patch made in Prepare. Without `kept`, the game's is saved as it is.
export function follow(kept, was, now) {
  if (!kept) return { save: now, reset: false };
  if (!was || same(was, now) || same(kept, now)) return { save: null, reset: false };
  return { save: now, reset: !same(kept, was) };
}

/// How the workspace's setups `there` follow all of the game's own, from `was` to `now`: `save`, the setups to save, each with the `id`
/// of the one it goes over, or ''; `gone`, the ids of those that the game no longer has, unless Prepare changed them or one of `sessions`
/// was made from them; and `reset`, the names of those whose patch is dropped.
export function followAll({ setups: there, sessions }, was, now) {
  const at = number => there.find(setup => setup.number === number), save = [], reset = [];
  for (const own of now) {
    const kept = at(own.number), next = follow(kept, was.find(one => one.number === own.number), own);
    if (next.save) save.push({ ...next.save, id: kept?.id ?? '' });
    if (next.reset) reset.push(own.name);
  }
  const gone = was.filter(one => !now.some(own => own.number === one.number)).map(one => [one, at(one.number)])
    .filter(([one, kept]) => kept && same(kept, one) && !sessions.some(session => session.setup.id === kept.id)).map(([, kept]) => kept.id);
  return { save, gone, reset };
}

/// What the file says it is, and the version of its container. The package inside has a format version of its own.
export const bundleFormat = 'tet-bundle';
export const bundleVersion = 2;
/// The largest package a root takes (docs/storage.md#package), and the largest map picture a workspace keeps.
const packageLimit = 65536, pictureLimit = 32768;
/// The largest names table, as the workspace keeps one (admin/src/core.cpp).
export const namesLimit = 16384;
/// The largest bundle that opens, in bytes (docs/setups.md#bundles).
export const bundleLimit = 4 << 20;
/// What a file too large to be opened as a bundle says.
export function bundleTooLarge() { return fail('bundleTooLarge', 'This bundle is too large: a bundle is at most 4 MiB. Export it with fewer map pictures.'); }
const text = ['name', 'game', 'values', 'devices', 'cards'];
const pictureTypes = ['image/png', 'image/jpeg', 'image/webp'];

/// An error with the key of the admin page's text for it (`notBundle`, `newerBundle`, `olderBundle`, `bundleGame`, `bundleNames` or `bundleSetup`).
function fail(code, message, values = {}) { return Object.assign(new Error(message), { code, values }); }

/// Bytes as base64, and back.
export function base64(bytes) {
  let out = '';
  for (let i = 0; i < bytes.length; i += 0x8000) out += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(out);
}
export function bytesOf(value) {
  const raw = atob(value);
  return Uint8Array.from(raw, c => c.charCodeAt(0));
}

/// Bytes of a map's name, or a device's place on it, as the root's notes hold them (docs/storage.md#notes).
const nameBytes = name => new TextEncoder().encode(name).length;
const placeMost = 10000;

/// A setup as the bundle holds it: the fields of `tet build`'s setup file; `prepared`, the same fields as the admin page changed
/// them; `ready`, whether it was made ready; `icons`, its map icons; `maps`, the maps it places devices on, each with its picture if
/// it has one; and `places`, where its devices stand on them. Throws on anything else.
function setupOf(setup, at) {
  const where = `Setup ${at + 1} of the bundle`, broken = why => fail('bundleSetup', `${where}: ${why}.`);
  if (!setup || typeof setup !== 'object') throw fail('bundleSetup', `${where} is not a setup.`);
  if (!Number.isInteger(setup.number) || setup.number < 1 || setup.number > 65535) throw fail('bundleSetup', `${where} has no number from 1 to 65535.`);
  for (const key of text) if (setup[key] !== undefined && typeof setup[key] !== 'string') throw broken(`${key} is not text`);
  if (!setup.name || !setup.game) throw fail('bundleSetup', `${where} has no name or no game.`);
  const out = Object.fromEntries([['number', setup.number], ...text.map(key => [key, setup[key] ?? ''])]);
  if (setup.prepared !== undefined) {
    if (!setup.prepared || typeof setup.prepared !== 'object') throw broken('prepared is not a setup');
    out.prepared = {};
    for (const key of ['name', 'values', 'devices', 'cards']) {
      if (typeof (setup.prepared[key] ?? '') !== 'string') throw broken(`prepared ${key} is not text`);
      out.prepared[key] = setup.prepared[key] ?? '';
    }
  }
  if (setup.ready !== undefined) {
    if (typeof setup.ready !== 'boolean') throw broken('ready is neither true nor false');
    if (setup.ready) out.ready = true;
  }
  if (setup.icons !== undefined) {
    if (typeof setup.icons !== 'string') throw broken('icons are not text');
    out.icons = setup.icons;
  }
  if (setup.maps !== undefined) {
    if (!Array.isArray(setup.maps) || setup.maps.length > 8) throw broken('maps are not a list of at most 8');
    out.maps = setup.maps.map(map => {
      if (!map || typeof map.name !== 'string' || !map.name || nameBytes(map.name) > 32) throw broken('a map has no name of 1 to 32 bytes');
      if (map.picture === undefined && map.type === undefined) return { name: map.name };
      let bytes = new Uint8Array();
      try { bytes = bytesOf(String(map.picture ?? '')); } catch { /* broken below */ }
      if (!pictureTypes.includes(map.type) || !bytes.length || bytes.length > pictureLimit) throw broken(`the picture of ${map.name} is no PNG, JPEG or WebP of at most 32 KiB`);
      return { name: map.name, type: map.type, picture: map.picture };
    });
    if (new Set(out.maps.map(map => map.name)).size !== out.maps.length) throw broken('two maps have one name');
  }
  if (setup.places !== undefined) {
    if (!Array.isArray(setup.places)) throw broken('places are not a list');
    const on = new Set((out.maps ?? []).map(map => map.name));
    out.places = setup.places.map(place => {
      const { device, map, x, y } = place ?? {};
      if (typeof device !== 'string' || !/^[0-9a-f]{12}$/.test(device)) throw broken('a place has no device');
      if (!on.has(map)) throw broken(`the device ${device} is placed on a map not among its maps`);
      if (![x, y].every(value => Number.isInteger(value) && value >= 0 && value <= placeMost)) throw broken(`the device ${device} is placed outside its map`);
      return { device, map, x, y };
    });
    if (new Set(out.places.map(place => place.device)).size !== out.places.length) throw broken('a device is placed twice');
  }
  return out;
}

/// A build's names table as the page takes it (docs/compiler.md), of `game`, the package's bytes, and `names`, its lines; '' without any.
export async function namesTable(game, names) {
  if (!names) return '';
  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', game.slice()));
  return `TETNAMES1 ${Array.from(digest, b => b.toString(16).padStart(2, '0')).join('')}\n${names}`;
}
/// The id of the game that a names table says it is of. Throws on what is none: the workspace checks the lines as it saves them.
export function namesGame(names) {
  const game = typeof names === 'string' && new TextEncoder().encode(names).length <= namesLimit && /^TETNAMES1 ([0-9a-f]{16})[0-9a-f]{48}\r?(\n|$)/.exec(names)?.[1];
  if (!game) throw fail('bundleNames', 'The names in this bundle are no names table, or larger than 16 KiB.');
  return game;
}

/// The bundle of `game`, a package's bytes, `setups` (each as `setupOf` takes it) and `names`, the game's names table if there is one, as the
/// text of its file. A table larger than the workspace keeps is left out: the game plays without names.
export function writeBundle({ game, setups = [], names = '' }) {
  if (!(game instanceof Uint8Array) || !game.length || game.length > packageLimit) throw new Error('A game is at most 64 KiB and not empty.');
  const own = setups.map(setupOf);
  if (new Set(own.map(s => s.number)).size !== own.length) throw new Error('Two setups of the bundle have one number.');
  if (new TextEncoder().encode(names).length > namesLimit) names = '';
  if (names) namesGame(names);
  const out = JSON.stringify({ format: bundleFormat, version: bundleVersion, game: base64(game), ...(names && { names }), setups: own }, null, 1) + '\n';
  if (new TextEncoder().encode(out).length > bundleLimit) throw bundleTooLarge();
  return out;
}

/// A build's setups as Studio and `tet bundle` put them in a bundle: the first is made ready where it opens, as Build and run makes it.
export function readyFirst(setups) { return setups.map((setup, i) => (i ? setup : { ...setup, ready: true })); }

/// Whether a file's bytes are a bundle rather than a package: a package begins with its kind, `G`.
export function isBundle(bytes) {
  for (const byte of bytes) if (![9, 10, 13, 32].includes(byte)) return byte === 0x7b;
  return false;
}

/// What a bundle's text holds: `{ version, game, setups, names }`, `game` the package's bytes and `names` '' without a names table. Throws,
/// saying why, on anything
/// that is not a bundle of this version.
export function readBundle(source) {
  if (source.length > bundleLimit || (source.length > bundleLimit / 4 && new TextEncoder().encode(source).length > bundleLimit)) throw bundleTooLarge();
  let made;
  try { made = JSON.parse(source); } catch { made = null; }
  if (made?.format !== bundleFormat || !Number.isInteger(made.version)) throw fail('notBundle', 'This is not a Tet bundle.');
  if (made.version > bundleVersion) throw fail('newerBundle', `This bundle is of version ${made.version}, newer than this Tet's ${bundleVersion}: update Tet.`, { n: made.version });
  if (made.version < bundleVersion) throw fail('olderBundle', `This bundle is of version ${made.version}, older than this Tet's ${bundleVersion}: export it again.`, { n: made.version });
  let game;
  try { game = bytesOf(String(made.game ?? '')); } catch { game = new Uint8Array(); }
  if (!game.length || game.length > packageLimit) throw fail('bundleGame', 'The game of this bundle is missing or larger than 64 KiB.');
  const setups = (Array.isArray(made.setups) ? made.setups : []).map(setupOf);
  if (new Set(setups.map(s => s.number)).size !== setups.length) throw fail('bundleSetup', 'Two setups of the bundle have one number.');
  const names = made.names ?? '';
  if (names !== '') namesGame(names);
  return { version: made.version, game, setups, names };
}

/// The revision that a build `{ id, name, revision }` needs for a root that holds `games` (its catalog) to play it, or null if it plays
/// as it is. The root plays the newest revision of a game, and of two builds of one revision the one of the larger id: a build of a
/// revision that another build of the game on the root has already, or that a newer one exceeds, takes one above the newest there.
export function revisionFor(games, build) {
  const newest = Math.max(0, ...games.filter(game => game.name === build.name && game.id !== build.id).map(game => Number(game.revision)));
  return newest < build.revision ? null : newest + 1;
}

/// The text of a `game.build.json` with `revision` in place of its own, and the rest as it was.
export function withRevision(text, revision) {
  const field = /("revision"\s*:\s*)\d+/;
  return field.test(text) ? text.replace(field, '$1' + revision) : JSON.stringify({ ...JSON.parse(text), revision }, null, 2) + '\n';
}
