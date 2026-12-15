// The flasher's page in Chromium, with a fake of esptool-js and of a device: what is written, erased and asked, and what is said of each
// trouble; how it reads index.json and what it refuses; the admin page and the app beside it, and the links between them.
//   node flasher/test/page.mjs <site made by scripts/firmware.py> [screenshots]
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { serve } from './serve.mjs';
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const [folder, shots] = process.argv.slice(2);
const server = await serve(folder, { port: process.env.FIRMWARE_PORT }), browser = await chromium.launch({ executablePath: process.env.CHROMIUM_PATH });
const index = JSON.parse(await readFile(folder + '/firmware/index.json', 'utf8'));
assert.equal(index.schema, 1);
const newest = {}, tables = {};
for (const build of index.builds) newest[build.device] ??= build;
for (const [device, build] of Object.entries(newest)) tables[device] = [...await readFile(`${folder}/firmware/${build.parts.find(p => p.offset === 0x8000).path}`)];
const offsets = device => newest[device].parts.map(p => p.offset.toString(16));
const { texts } = await import('../texts.js');
assert.deepEqual(Object.keys(texts.cs), Object.keys(texts.en));
const all = [await readFile(folder + '/app.js', 'utf8'), await readFile(folder + '/flash.js', 'utf8'), await readFile(folder + '/index.html', 'utf8'), 'noConnect field bench fieldTitle benchTitle'].join('\n');
for (const key of Object.keys(texts.en)) assert.ok(new RegExp(`\\b${key}\\b`).test(all), 'unused text: ' + key);

// `board` is the one plugged in; `done` what was done to it.
const fakeTool = `
const b = () => window.board, did = what => window.did.push(what);
export class Transport { constructor(port) { this.port = port; } async disconnect() { if (this.port.readable) await this.port.close(); } }
export class ESPLoader {
  constructor(options) { Object.assign(this, options); window.speeds.push(options.baudrate); }
  async main() {
    await this.transport.port.open({ baudRate: 115200 });
    if (b().silent) throw new Error('Failed to connect with the device');
    this.chip = { CHIP_NAME: b().chip, readMac: async () => b().mac, getChipFeatures: async () => b().features ?? [] };
  }
  async detectFlashSize() { return b().flash; }
  async readFlash(at, size) { const data = new Uint8Array(size).fill(255); if (b().table) data.set(b().table.slice(0, size)); return data; }
  async eraseFlash() { did('erase'); b().table = null; }
  async writeFlash({ fileArray: [{ data, address }], reportProgress, calculateMD5Hash }) {
    did(address.toString(16));
    if (b().breaks && address === 0x10000) { reportProgress(0, 40, 100); throw new Error('The device has been lost.'); }
    if (b().worn) throw new Error('MD5 of file does not match data in flash!');
    for (let i = 0; i <= 10; ++i) { reportProgress(0, i, 10); await new Promise(done => setTimeout(done, 10)); }
    if (!/^[0-9a-f]{32}$/.test(calculateMD5Hash(data))) throw new Error('no hash');
  }
}`;
const context = await browser.newContext({ viewport: { width: 390, height: 844 }, serviceWorkers: 'block' });
await context.route('**/esptool.js', route => route.fulfill({ contentType: 'text/javascript', body: fakeTool }));
await context.addInitScript(() => {
  Object.assign(window, { did: [], speeds: [], opened: 0, board: null });
  let out = null;
  const port = window.port = Object.assign(new EventTarget(), {
    connected: false, readable: null, writable: null, getInfo: () => ({ usbVendorId: 0x1a86, usbProductId: 0x55d3 }),
    async open() { if (board.taken) throw new DOMException('Failed to open serial port.', 'NetworkError'); this.readable = new ReadableStream({ start(c) { out = c; } }); this.writable = new WritableStream({ write(data) { out.enqueue(new TextEncoder().encode('heard ' + new TextDecoder().decode(data))); } }); },
    async close() { if (this.readable.locked || this.writable.locked) throw new Error('locked'); this.readable = this.writable = null; },
    async setSignals({ requestToSend }) { if (!requestToSend && !board.mute) out?.enqueue(new TextEncoder().encode('\x1b[0;32mI (1)\x1b[0m boot\r\nTET READY 02\r\n')); },
  });
  window.plug = it => { window.board = it; port.connected = true; };
  window.unplug = () => { port.connected = false; port.dispatchEvent(new Event('disconnect', { bubbles: true })); serial.dispatchEvent(Object.assign(new Event('disconnect'), {})); };
  const serial = Object.assign(new EventTarget(), { getPorts: async () => (window.allowed ? [port] : []), requestPort: async () => { ++window.opened; if (!window.board || window.refuse) throw new DOMException('none', 'NotFoundError'); window.allowed = true; return port; } });
  Object.defineProperty(navigator, 'serial', { value: serial, configurable: true });
});
const errors = [];
const at = `index=${encodeURIComponent(server.index)}`;
const open = async (query = '', where = context) => { const page = await where.newPage(); page.on('pageerror', e => errors.push(e.message)); await page.goto(`${server.url}?${at}&${query}`); await page.locator('body[data-ready]').waitFor(); return page; };
let made = 10;
const c3 = extra => ({ chip: 'ESP32-C3', mac: '02:00:00:00:00:' + made++, flash: '4MB', table: tables.semaphore, ...extra });
const shot = async (page, name) => { if (shots) await page.screenshot({ path: `${shots}/${name}.png` }); };
const look = (page, name) => page.locator(`#work.${name}`).waitFor();
const pick = (page, device) => page.locator(`#devices [data-device="${device}"]`).click();
const flash = async (page, board, after) => { await page.evaluate(b => { window.did = []; plug(b); window.before = speeds.length; }, board); await page.locator('#go').click(); await page.waitForFunction(() => speeds.length > window.before); if (after) await look(page, after); return page.evaluate(() => window.did); };
const says = (page, name, part = 0) => page.locator(part ? '#words' : '#title', { hasText: texts.en[name][part].replace(/\{.*/, '') }).waitFor();
/// The page with another index.json than the site's.
const withIndex = async (change, query = '', lang = 'en') => {
  const page = await context.newPage(); page.on('pageerror', e => errors.push(e.message));
  await page.route('**/index.json', route => route.fulfill({ contentType: 'application/json', headers: { 'Access-Control-Allow-Origin': '*' }, body: JSON.stringify(change(structuredClone(index))) }));
  await page.goto(`${server.url}?${at}&lang=${lang}&${query}`); await page.locator('body[data-ready]').waitFor();
  return page;
};
const normal = offsets('semaphore');
try {
  let page = await open('lang=en');
  await shot(page, 'idle');
  // Every device type of the index is there, each by a board with its chip, as there are no photos; its name says what it is.
  const kinds = Object.keys(newest).sort();
  assert.deepEqual((await page.locator('#devices .device').evaluateAll(all => all.map(d => d.dataset.device))).sort(), kinds);
  for (const kind of kinds) {
    assert.equal(await page.locator(`[data-device="${kind}"]`).getAttribute('aria-label'), newest[kind].name.en);
    assert.equal(await page.locator(`[data-device="${kind}"] svg.board`).count(), 1);
  }
  // Without ?index= the page reads firmware/index.json beside itself, as the site has it.
  {
    const asked = [], beside = await context.newPage();
    beside.on('pageerror', e => errors.push(e.message));
    beside.on('request', request => { if (request.url().endsWith('index.json')) asked.push(request.url()); });
    await beside.goto(`${server.url}?lang=en`); await beside.locator('body[data-ready]').waitFor();
    assert.deepEqual(asked, [new URL('firmware/index.json', server.url).href]);
    assert.deepEqual((await beside.locator('#devices .device').evaluateAll(all => all.map(d => d.dataset.device))).sort(), kinds);
    await beside.close();
  }
  // The admin page is beside it, at admin/, and the app at app/, each kept by a service worker of its own that knows only its files;
  // the app's isolates it and keeps the admin page in it, which has none of its own and links to the flasher two folders up.
  {
    const list = async name => [...(await readFile(`${folder}/${name}`, 'utf8')).matchAll(/^  '([^']+)': '/gm)].map(m => m[1]);
    const flasherFiles = await list('sw.js'), adminFiles = await list('admin/sw.js'), appFiles = await list('app/sw.js');
    for (const name of ['index.html', 'app.js', 'core.js', 'core.wasm', 'root.js', 'root.wasm', 'usb.js', 'manifest.webmanifest']) assert.ok(adminFiles.includes(name), name);
    for (const name of ['index.html', 'simulator/index.html', 'simulator/setups.js', 'compiler/compiler.js', 'admin/index.html', 'admin/core.wasm', 'admin/setups.js'])
      assert.ok(appFiles.includes(name), name);
    assert.ok(!flasherFiles.some(name => name.startsWith('admin/') || name.startsWith('app/')), flasherFiles.join());
    assert.ok(!adminFiles.some(name => name.startsWith('app/')), adminFiles.join());
    assert.match(await readFile(folder + '/app/sw.js', 'utf8'), /isolated = true/);
    assert.match(await readFile(folder + '/admin/sw.js', 'utf8'), /isolated = false/);
    assert.match(await readFile(folder + '/admin/index.html', 'utf8'), /<html lang="en" data-offline data-flasher="\.\.\/">/);
    assert.match(await readFile(folder + '/app/admin/index.html', 'utf8'), /<html lang="en" data-offline data-flasher="\.\.\/\.\.\/">/);
    assert.match(await readFile(folder + '/app/index.html', 'utf8'), /<html lang="en" data-keep>/);
    await assert.rejects(readFile(folder + '/app/admin/sw.js'));
    const there = await context.newPage();
    there.on('pageerror', e => errors.push(e.message));
    await there.goto(server.url + 'admin/'); await there.locator('body[data-ready]').waitFor();
    assert.equal(await there.locator('#flasher').getAttribute('href'), '../');
    assert.equal(await there.locator('#flasher svg').count(), 1);
    await there.locator('#flasher').click(); // No root: not asked.
    await there.waitForURL(server.url); await there.locator('body[data-ready]').waitFor();
    assert.equal(await there.locator('#app').getAttribute('aria-label'), texts.en.toApp);
    await there.locator('#app').click(); // Nothing to lose: not asked.
    await there.waitForURL(server.url + 'app/'); await there.locator('#modes').waitFor();
    await there.close();
  }
  await pick(page, 'semaphore');
  assert.equal(await page.locator('[data-device="semaphore"]').getAttribute('aria-checked'), 'true');
  assert.equal(await page.locator('#chip').innerText(), 'ESP32-C3');
  assert.match(await page.locator('#power').innerText(), /for games/);
  assert.ok(await page.locator('#untested').isHidden());
  // The licences of what the build holds, beside it.
  const notices = await page.locator('#notices').getAttribute('href');
  assert.ok(notices.endsWith(newest.semaphore.notices), notices);
  assert.match(await (await fetch(notices)).text(), /Third-party software in the Tet firmware of semaphore[^]*ESP-IDF/);
  assert.match(await page.locator('#version-text').innerText(), new RegExp(`${newest.semaphore.branch} · ${newest.semaphore.commit.slice(0, 7)} · .* · ${newest.semaphore.version}`));
  // The browser's list is asked, and nothing happens without an answer.
  await page.locator('#go').click();
  await says(page, 'notChosen');

  // Data is kept where the tables are the same; the same device is not done twice by mistake.
  const first = c3();
  assert.deepEqual(await flash(page, first, 'done'), normal);
  await shot(page, 'done');
  assert.equal(await page.locator('#go').innerText(), texts.en.next);
  assert.equal(await page.evaluate(() => document.activeElement.id), 'go');
  await page.locator('#go').click(); await look(page, 'ask'); await says(page, 'askAgain');
  await page.locator('#no').click(); await says(page, 'stopped');
  // The next one.
  await page.evaluate(() => unplug()); await says(page, 'idle');
  assert.deepEqual(await flash(page, c3(), 'done'), normal);
  assert.equal(await page.locator('#count').innerText(), '2');
  // Leaving for the app loses the list of devices done: asked first.
  await page.locator('#app').click(); await look(page, 'ask'); await says(page, 'askApp');
  assert.equal(await page.evaluate(() => document.activeElement.id), 'yes');
  await page.locator('#no').click(); await look(page, 'done');
  assert.equal(new URL(page.url()).pathname, '/flasher/');
  // A new one, without any table, is erased without asking, as nothing that it holds can be found.
  assert.deepEqual(await flash(page, c3({ table: null }), 'done'), ['erase', ...normal]);

  // Another table, its own or somebody else's, is never written over without asking.
  const moved = [...tables.semaphore]; moved[3 * 32 + 5] ^= 1;
  for (const [table, question] of [[moved, 'askLayout'], [tables.semaphore.slice(0, 96), 'askOther']]) {
    await flash(page, c3({ table }), 'ask'); await says(page, question);
    if (question === 'askLayout') await shot(page, 'ask');
    await page.locator('#no').click(); await says(page, 'stopped');
    assert.deepEqual(await page.evaluate(() => did), []);
    await flash(page, c3({ table }), 'ask'); await page.locator('#yes').click(); await look(page, 'done');
    assert.deepEqual(await page.evaluate(() => did), ['erase', ...normal]);
  }

  // Every device type has its firmware, for its chip only; what does not fit is refused.
  await pick(page, 'rg_box');
  assert.equal(await page.locator('#chip').innerText(), 'ESP32');
  assert.deepEqual(await flash(page, c3({ chip: 'ESP32', table: tables.rg_box }), 'done'), offsets('rg_box'));
  await pick(page, 's3-root');
  assert.deepEqual(await flash(page, c3({ chip: 'ESP32-S3', flash: '16MB', table: tables['s3-root'], features: ['Embedded PSRAM 8MB'] }), 'done'), offsets('s3-root'));
  for (const [board, trouble] of [[c3({ chip: 'ESP32-S3', flash: '16MB' }), 'noPsram'], [c3({ chip: 'ESP32-S3', flash: '8MB' }), 'smallFlash'], [c3(), 'wrongChip'], [c3({ chip: 'ESP32-S2' }), 'wrongChip']]) {
    assert.deepEqual(await flash(page, board, 'bad'), [], trouble);
    await says(page, trouble);
  }
  await page.locator('#words', { hasText: 'It has the chip ESP32-S2; a Root (S3) has ESP32-S3.' }).waitFor();
  await pick(page, 'semaphore');
  for (const [board, trouble] of [[c3({ chip: 'ESP32-S3', flash: '16MB' }), 'wrongChip'], [c3({ flash: undefined }), 'noFlash'], [c3({ silent: true }), 'noConnect'], [c3({ taken: true }), 'taken']]) {
    assert.deepEqual(await flash(page, board, 'bad'), [], trouble);
    await says(page, trouble);
  }
  await page.evaluate(() => { window.board.taken = false; });
  assert.deepEqual(await flash(page, c3({ breaks: true }), 'bad'), normal); await says(page, 'broke');
  await shot(page, 'broke');
  await flash(page, c3({ worn: true }), 'bad'); await says(page, 'notSame');
  // One that does not start says so, though late.
  await flash(page, c3({ mute: true }));
  await look(page, 'odd'); await says(page, 'silent');

  // Firmware that cannot be loaded is known before anything is erased.
  const app = newest.semaphore.parts.find(p => p.offset === 0x10000).path;
  await page.route('**/' + app, route => route.abort());
  await page.evaluate(async () => { for (const key of await caches.keys()) await caches.delete(key); });
  await page.locator('#wipe').click(); await look(page, 'ask'); await page.locator('#yes').click();
  assert.deepEqual(await flash(page, c3(), 'bad'), []); await says(page, 'download');
  await page.unroute('**/' + app);
  assert.deepEqual(await flash(page, c3(), 'done'), ['erase', ...normal]);
  assert.deepEqual(await flash(page, c3({ table: moved }), 'done'), ['erase', ...normal]); // Not asked again.
  await page.locator('#wipe').click();
  assert.equal(await page.locator('#work').getAttribute('class'), 'done');

  // The console.
  await page.locator('#log summary').click();
  await page.locator('#clear').click();
  await page.locator('#console').click();
  await page.locator('#command').fill('status'); await page.locator('#command').press('Enter');
  await page.locator('#lines', { hasText: 'heard status' }).waitFor();
  await page.locator('#reset').click();
  await page.locator('#lines', { hasText: 'I (1) boot' }).waitFor();
  await shot(page, 'console');
  // Flashing takes the port from it.
  assert.deepEqual(await flash(page, c3(), 'done'), normal);
  assert.equal(await page.locator('#typing').isVisible(), false);
  await page.locator('#language').click(); await page.locator('#theme').click(); await page.locator('#theme').click();
  assert.equal(await page.locator('[data-device="semaphore"]').getAttribute('aria-label'), newest.semaphore.name.cs);
  await shot(page, 'cs-dark');
  await page.close();

  // The device type chosen stays, for the next time.
  page = await open('lang=en');
  assert.equal(await page.locator('[data-device="semaphore"]').getAttribute('aria-checked'), 'true');
  await page.close();

  // Builds: of the type chosen, newest first, by branch, commit, date and version; a photo where the type has one.
  const older = { ...newest.semaphore, branch: 'feat/older', commit: 'f'.repeat(40), date: '2026-01-02T03:04:05Z', version: '0.0.9' };
  const png = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==', 'base64');
  await context.route('**/files/photo.png', route => route.fulfill({ contentType: 'image/png', headers: { 'Access-Control-Allow-Origin': '*' }, body: png }));
  page = await withIndex(it => ({ ...it, builds: [older, ...it.builds.map(b => b.device === 's3-root' ? { ...b, photos: ['files/photo.png'] } : b)] }), 'device=semaphore');
  const options = await page.locator('#version option').allInnerTexts();
  assert.equal(options.length, 2);
  assert.match(options[0], new RegExp(`^${newest.semaphore.branch} · ${newest.semaphore.commit.slice(0, 7)}`));
  assert.match(options[1], /^feat\/older · fffffff · .*2026.* · 0\.0\.9$/);
  await page.locator('[data-device="s3-root"] img').waitFor();
  assert.equal(await page.locator('[data-device="s3-root"] svg').count(), 0);
  assert.equal(await page.locator('[data-device="semaphore"] img').count(), 0);
  await page.close();
  page = await withIndex(it => ({ ...it, builds: [older, ...it.builds] }), `device=semaphore&version=fffffff`);
  assert.equal(await page.locator('#version').inputValue(), '1');
  await page.close();
  // The newest release is offered first, before newer builds of a branch. The site's own builds are of a release when a tag is tested.
  const release = { ...older, branch: 'v0.0.9', commit: 'e'.repeat(40) };
  page = await withIndex(it => ({ ...it, builds: [release, ...it.builds.map(b => ({ ...b, branch: 'feat/newer' }))] }), 'device=semaphore');
  assert.equal(await page.locator('#version').inputValue(), '1');
  assert.match(await page.locator('#version option:checked').innerText(), /^v0\.0\.9 · eeeeeee/);
  await page.close();
  // A type whose firmware never ran on a board says so, in both languages.
  page = await withIndex(it => ({ ...it, builds: it.builds.map(b => b.device === 'semaphore' ? { ...b, tested: false } : b) }), 'device=semaphore');
  assert.equal(await page.locator('#untested').innerText(), texts.en.untested);
  await page.close();
  page = await withIndex(it => ({ ...it, builds: it.builds.map(b => b.device === 'semaphore' ? { ...b, tested: false } : b) }), 'device=semaphore', 'cs');
  assert.equal(await page.locator('#untested').innerText(), texts.cs.untested);
  await page.close();

  // What was loaded is written only if it is what was built: its size and SHA-256, as index.json says.
  for (const change of [p => ({ ...p, sha256: p.sha256.replace(/^./, c => (c === '0' ? '1' : '0')) }), p => ({ ...p, size: p.size + 4 })]) {
    page = await withIndex(it => ({ ...it, builds: it.builds.map(b => b.device === 'semaphore' ? { ...b, parts: b.parts.map((p, i) => (i === 2 ? change(p) : p)) } : b) }), 'device=semaphore');
    assert.deepEqual(await flash(page, c3({ table: null }), 'bad'), []); await says(page, 'damaged');
    await page.close();
  }

  // An index of another schema, or of nothing, is not used.
  for (const change of [it => ({ ...it, schema: 2 }), it => ({ ...it, builds: [] })]) {
    page = await withIndex(change);
    await says(page, 'noFirmware');
    assert.equal(await page.locator('#go').isDisabled(), true);
    await page.close();
  }

  // Presets.
  page = await open('speed=115200&erase=1&lang=en&device=semaphore');
  await look(page, 'ask'); await page.locator('#yes').click();
  assert.deepEqual(await flash(page, c3(), 'done'), ['erase', ...normal]);
  assert.deepEqual(await page.evaluate(() => speeds), [115200]);
  await page.close();

  // Where there is no way to a device, it says so.
  const without = await browser.newContext({ serviceWorkers: 'block' });
  await without.addInitScript(() => Object.defineProperty(navigator, 'serial', { value: undefined }));
  page = await open('lang=en', without); await says(page, 'noSerial');
  assert.equal(await page.locator('#go').isDisabled(), true);
  await without.close();

  // Without a network: the page, the index and the newest firmware of every type are kept.
  const offline = await browser.newContext({ viewport: { width: 1280, height: 800 } });
  page = await open('lang=en', offline);
  await page.locator('#kept[title="Works offline"]').waitFor();
  await page.locator('body[data-kept]').waitFor();
  // The admin page's service worker, at admin/, keeps the admin page; the flasher's stays the flasher's.
  {
    const admin = await offline.newPage(); admin.on('pageerror', e => errors.push(e.message));
    await admin.goto(server.url + 'admin/'); await admin.locator('body[data-ready]').waitFor();
    await admin.evaluate(() => navigator.serviceWorker.ready);
    assert.deepEqual((await admin.evaluate(async () => (await navigator.serviceWorker.getRegistrations()).map(r => r.scope))).sort(), [server.url, server.url + 'admin/']);
    await admin.close();
  }
  await shot(page, 'desktop');
  await offline.setOffline(true); await page.reload(); await page.locator('body[data-ready]').waitFor();
  await page.locator('#go:not([disabled])').waitFor();
  assert.equal(await page.locator('#devices .device').count(), kinds.length);
  const part = newest.semaphore.parts[2];
  assert.equal(await page.evaluate(async url => (await (await caches.open('tet-flasher-firmware')).match(url)).arrayBuffer().then(b => b.byteLength), new URL(part.path, server.index).href), part.size);
  assert.deepEqual(errors, []);
  console.log('Flasher page: the index, device types, builds, keeping, erasing, asking, refusing (chip, damage), troubles, the console, presets, no network, and the admin page and the app beside it passed');
} finally { await browser.close(); server.close(); }
