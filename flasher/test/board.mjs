// Flashes a leased board through the page: the browser's serial port is the board's, over bridge.py. Bench images only.
//   benchd lease soc=esp32c3 --ttl 15m -- node flasher/test/board.mjs <site made with scripts/firmware.py site --bench> keep|erase [screenshots]
//   DEVICE=<device type>, by default semaphore
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';
import { serve } from './serve.mjs';
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const [folder, how, shots] = process.argv.slice(2), path = process.env.LAB_DUT_CONSOLE;
const server = await serve(folder), bridge = spawn('python3', [fileURLToPath(new URL('bridge.py', import.meta.url)), path], { stdio: ['pipe', 'pipe', 'inherit'] });
const waiting = new Map();
let last = 0, page;
const send = what => new Promise((resolve, reject) => { waiting.set(++last, { resolve, reject }); bridge.stdin.write(JSON.stringify({ ...what, id: last }) + '\n'); });
createInterface({ input: bridge.stdout }).on('line', line => {
  const it = JSON.parse(line);
  if (it.id) { it.error ? waiting.get(it.id).reject(new Error(it.error)) : waiting.get(it.id).resolve(); waiting.delete(it.id); }
  else page.evaluate(it => window.fromBoard(it), it).catch(() => {});
});
const browser = await chromium.launch({ executablePath: process.env.CHROMIUM_PATH });
try {
  page = await browser.newPage({ viewport: { width: 900, height: 900 } });
  page.on('pageerror', error => console.log('page error', error.message));
  await page.exposeFunction('toBoard', send);
  await page.addInitScript(([usbVendorId, usbProductId]) => {
    const text = data => btoa(Array.from(new Uint8Array(data.buffer, data.byteOffset, data.byteLength), c => String.fromCharCode(c)).join(''));
    let out = null;
    const port = Object.assign(new EventTarget(), {
      connected: true, readable: null, writable: null, getInfo: () => ({ usbVendorId, usbProductId }),
      async open({ baudRate }) {
        await toBoard({ open: baudRate });
        this.readable = new ReadableStream({ start(c) { out = c; } });
        this.writable = new WritableStream({ write: data => toBoard({ write: text(data) }) });
      },
      async close() { if (this.readable?.locked || this.writable?.locked) throw new Error('locked'); out = null; this.readable = this.writable = null; await toBoard({ close: 1 }); },
      setSignals: signals => toBoard({ signals }),
    });
    window.fromBoard = ({ data, lost }) => { if (data) out?.enqueue(Uint8Array.from(atob(data), c => c.charCodeAt(0))); else { out?.error(new DOMException('The device has been lost.', 'NetworkError')); out = null; } };
    Object.defineProperty(navigator, 'serial', { value: Object.assign(new EventTarget(), { getPorts: async () => [port], requestPort: async () => port }) });
  }, process.env.USB ? process.env.USB.split(':').map(x => parseInt(x, 16)) : [0x303a, 0x1001]);
  await page.goto(`${server.url}?index=${encodeURIComponent(server.index)}&device=${process.env.DEVICE ?? 'semaphore'}`); await page.locator('body[data-ready]').waitFor();
  assert.match(await page.locator('#power').innerText(), /bench/, 'only bench images on the bench');
  if (process.env.SPEED) { await page.locator('#log summary').click(); await page.locator('#speed').selectOption(process.env.SPEED); }
  if (how === 'erase') { await page.locator('#wipe').click(); await page.locator('#yes').click(); }
  const began = Date.now();
  await page.locator('#go').click();
  let shown = '', asked = 0;
  for (;;) {
    const now = await page.evaluate(() => [document.querySelector('#work').className, document.querySelector('#title').textContent]);
    const said = now[1].replace(/\d+ %/, '%');
    if (said !== shown) { shown = said; console.log(((Date.now() - began) / 1000).toFixed(1), ...now); }
    if (now[0] === 'ask') { ++asked; console.log('asked:', await page.locator('#words').textContent()); await page.locator('#yes').click(); }
    if (['done', 'bad', 'odd'].includes(now[0])) break;
    await page.waitForTimeout(200);
  }
  if (shots) await page.screenshot({ path: `${shots}/board-${how}.png` });
  console.log((await page.locator('#lines').evaluate(it => it.textContent)).split('\n').filter(l => !/^Writing at/.test(l)).slice(-60).join('\n'));
  console.log('took', ((Date.now() - began) / 1000).toFixed(1), 's, asked', asked);
  assert.equal(await page.locator('#work').getAttribute('class'), 'done');
  // The console.
  if (!process.env.SPEED) await page.locator('#log summary').click();
  await page.locator('#console').click();
  await page.locator('#typing').waitFor();
  await page.locator('#clear').click();
  await page.waitForTimeout(500);
  await page.locator('#command').fill('status'); await page.locator('#command').press('Enter');
  await page.locator('#lines', { hasText: 'TET STATUS ' }).waitFor({ timeout: 10000 });
  console.log(/TET STATUS.*/.exec(await page.locator('#lines').evaluate(it => it.textContent))[0].slice(0, 160));
  await page.locator('#reset').click();
  await page.locator('#lines', { hasText: 'TET READY ' }).waitFor({ timeout: 15000 });
  await page.locator('#console').click();
  console.log('Flashed and its console used');
} finally { await browser.close(); bridge.kill(); server.close(); }
