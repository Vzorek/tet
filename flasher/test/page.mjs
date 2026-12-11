// The flasher's page in Chromium, with a fake of esptool-js and of a device: what is written, erased and asked, and what is said of each trouble.
//   node flasher/test/page.mjs <folder made by make.py> [screenshots]
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { serve } from './serve.mjs';
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const [folder, shots] = process.argv.slice(2);
const server = await serve(folder), browser = await chromium.launch({ executablePath: process.env.CHROMIUM_PATH });
const built = JSON.parse(await readFile(folder + '/firmware/versions.json', 'utf8'))[0];
const tables = {};
for (const it of built.devices) tables[it.chip] = [...await readFile(`${folder}/${it.files[1].path}`)];
const { texts } = await import('../texts.js');
assert.deepEqual(Object.keys(texts.cs), Object.keys(texts.en));
const all = [await readFile(folder + '/app.js', 'utf8'), await readFile(folder + '/flash.js', 'utf8'), await readFile(folder + '/index.html', 'utf8'), 'noConnect field bench fieldTitle benchTitle'].join('\n');
for (const key of Object.keys(texts.en)) assert.ok(built.devices.some(d => d.device === key) || new RegExp(`\\b${key}\\b`).test(all), 'unused text: ' + key);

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
const open = async (query = '', where = context) => { const page = await where.newPage(); page.on('pageerror', e => errors.push(e.message)); await page.goto(server.url + query); await page.locator('body[data-ready]').waitFor(); return page; };
let made = 10;
const c3 = extra => ({ chip: 'ESP32-C3', mac: '02:00:00:00:00:' + made++, flash: '4MB', table: tables['ESP32-C3'], ...extra });
const shot = async (page, name) => { if (shots) await page.screenshot({ path: `${shots}/${name}.png` }); };
const look = (page, name) => page.locator(`#work.${name}`).waitFor();
const flash = async (page, board, after) => { await page.evaluate(b => { window.did = []; plug(b); window.before = speeds.length; }, board); await page.locator('#go').click(); await page.waitForFunction(() => speeds.length > window.before); if (after) await look(page, after); return page.evaluate(() => window.did); };
const says = (page, name, part = 0) => page.locator(part ? '#words' : '#title', { hasText: texts.en[name][part].replace(/\{.*/, '') }).waitFor();
const normal = ['0', '8000', '10000'];
try {
  let page = await open('?lang=en');
  await shot(page, 'idle');
  assert.match(await page.locator('#power').innerText(), /for games/);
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
  // A new one, without any table, is erased without asking, as nothing that it holds can be found.
  assert.deepEqual(await flash(page, c3({ table: null }), 'done'), ['erase', ...normal]);

  // Another table, its own or somebody else's, is never written over without asking.
  const moved = [...tables['ESP32-C3']]; moved[3 * 32 + 5] ^= 1;
  for (const [table, question] of [[moved, 'askLayout'], [tables['ESP32-C3'].slice(0, 96), 'askOther']]) {
    await flash(page, c3({ table }), 'ask'); await says(page, question);
    if (question === 'askLayout') await shot(page, 'ask');
    await page.locator('#no').click(); await says(page, 'stopped');
    assert.deepEqual(await page.evaluate(() => did), []);
    await flash(page, c3({ table }), 'ask'); await page.locator('#yes').click(); await look(page, 'done');
    assert.deepEqual(await page.evaluate(() => did), ['erase', ...normal]);
  }

  // Every chip has its firmware, and what does not fit is refused.
  assert.deepEqual(await flash(page, c3({ chip: 'ESP32', table: tables.ESP32 }), 'done'), ['1000', '8000', '10000']);
  assert.deepEqual(await flash(page, c3({ chip: 'ESP32-S3', flash: '16MB', table: tables['ESP32-S3'], features: ['Embedded PSRAM 8MB'] }), 'done'), normal);
  for (const [board, trouble] of [[c3({ chip: 'ESP32-S3', flash: '16MB' }), 'noPsram'], [c3({ chip: 'ESP32-S3', flash: '8MB' }), 'smallFlash'], [c3({ chip: 'ESP32-S2' }), 'wrongChip'],
    [c3({ flash: undefined }), 'noFlash'], [c3({ silent: true }), 'noConnect'], [c3({ taken: true }), 'taken']]) {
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
  await page.route('**/app.bin', route => route.abort());
  await page.locator('#wipe').click(); await look(page, 'ask'); await page.locator('#yes').click();
  assert.deepEqual(await flash(page, c3(), 'bad'), []); await says(page, 'download');
  await page.unroute('**/app.bin');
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
  await shot(page, 'cs-dark');
  await page.close();

  // Presets.
  page = await open('?speed=115200&erase=1&lang=en');
  await look(page, 'ask'); await page.locator('#yes').click();
  assert.deepEqual(await flash(page, c3(), 'done'), ['erase', ...normal]);
  assert.deepEqual(await page.evaluate(() => speeds), [115200]);
  await page.close();

  // Where there is no way to a device, it says so.
  const without = await browser.newContext({ serviceWorkers: 'block' });
  await without.addInitScript(() => Object.defineProperty(navigator, 'serial', { value: undefined }));
  page = await open('?lang=en', without); await says(page, 'noSerial');
  assert.equal(await page.locator('#go').isDisabled(), true);
  await without.close();

  // Without a network, with all the firmware.
  const offline = await browser.newContext({ viewport: { width: 1280, height: 800 } });
  page = await open('?lang=en', offline);
  await page.locator('#kept[title="Works offline"]').waitFor();
  await shot(page, 'desktop');
  await offline.setOffline(true); await page.reload(); await page.locator('body[data-ready]').waitFor();
  await page.locator('#go:not([disabled])').waitFor();
  assert.equal(await page.evaluate(async path => (await (await fetch(path)).arrayBuffer()).byteLength, './' + built.devices[0].files[2].path), built.devices[0].files[2].size);
  assert.deepEqual(errors, []);
  console.log('Flasher page: keeping, erasing, asking, refusing, troubles, the console, presets and no network passed');
} finally { await browser.close(); server.close(); }
