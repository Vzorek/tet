// The offline page in a browser, for offline.py: preparing and running a game with the root at a fake USB, over Web Serial and over WebUSB;
// then without a network; a new version that comes during a game; the root unplugged and plugged in again; and all of the workspace as a file.
import assert from 'node:assert/strict';
import { appendFile, readFile, writeFile } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import { openSync } from 'node:fs';
import tty from 'node:tty';
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const { ADMIN_URL: url, STATIC: folder, GAME: game, ROOT_TTY, SHOTS: shots } = process.env;
const fd = openSync(ROOT_TTY, 'r+'), input = new tty.ReadStream(fd), output = new tty.WriteStream(fd);
let heard = Buffer.alloc(0), waiting = null;
input.on('data', bytes => { heard = Buffer.concat([heard, bytes]); waiting?.(); });
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
const bindings = async context => {
  await context.exposeFunction('rootWrite', text => { output.write(text); });
  await context.exposeFunction('rootRead', async () => {
    if (!heard.length) await new Promise(resolve => { waiting = resolve; });
    waiting = null;
    const text = heard.toString('latin1'); heard = Buffer.alloc(0); return text;
  });
};
// The browser's side of it: a port allowed once stays allowed. `usbPlug(false)` pulls it out.
const fake = kind => {
  const bytes = text => Uint8Array.from(text, c => c.charCodeAt(0)), text = data => String.fromCharCode(...new Uint8Array(data.buffer ?? data));
  const state = window.fakeUsb = { calls: [], in: true, asked: 0 };
  const from = new EventTarget(), open = new Set();
  let reading = null;
  const next = () => (reading ??= window.rootRead().finally(() => { reading = null; }));
  const gone = () => new Promise((_, reject) => open.add(() => reject(new Error('gone'))));
  const allowed = () => (state.in && localStorage.fakeAllowed ? [it] : []);
  const choose = async filters => { state.calls.push(['ask', JSON.stringify(filters), navigator.userActivation.isActive]); ++state.asked; if (!state.in) throw new Error('none chosen'); localStorage.fakeAllowed = '1'; return it; };
  window.usbPlug = on => { state.in = on; if (!on) { for (const end of open) end(); open.clear(); } from.dispatchEvent(new Event(on ? 'connect' : 'disconnect')); };
  const check = () => { if (!state.in) throw new Error('gone'); };
  let it;
  if (kind === 'serial') {
    it = {
      getInfo: () => ({ usbVendorId: 0x303a, usbProductId: 0x1001 }),
      async open(options) { check(); state.calls.push(['open', JSON.stringify(options)]);
        this.readable = new ReadableStream({ async pull(out) { out.enqueue(bytes(await Promise.race([next(), gone()]))); } }, { highWaterMark: 0 });
        this.writable = new WritableStream({ async write(data) { check(); await window.rootWrite(text(data)); } }); },
      async close() { state.calls.push(['close']); if (this.readable.locked || this.writable.locked) throw new Error('still locked'); },
      setSignals() { state.calls.push(['setSignals']); },
    };
    Object.assign(from, { getPorts: async () => allowed(), requestPort: options => choose(options?.filters) });
  } else {
    const end = (endpointNumber, direction) => ({ endpointNumber, direction, type: 'bulk', packetSize: 64 });
    it = {
      vendorId: 0x303a, productId: 0x1001,
      configuration: { interfaces: [{ interfaceNumber: 0, alternates: [{ interfaceClass: 2, endpoints: [] }] }, { interfaceNumber: 1, alternates: [{ interfaceClass: 10, endpoints: [end(1, 'out'), end(1, 'in')] }] },
        { interfaceNumber: 2, alternates: [{ interfaceClass: 255, endpoints: [end(2, 'out'), end(3, 'in')] }] }] },
      async open() { check(); state.calls.push(['open']); ++it.opening; it.turn = Promise.resolve(); it.rest = new Uint8Array(); }, async close() { state.calls.push(['close']); }, async reset() { state.calls.push(['reset']); },
      async claimInterface(n) { state.calls.push(['claim', n]); }, async controlTransferOut() { state.calls.push(['control']); },
      // Several may wait; each ends with one packet, as one that asks for more would wait on after whole ones.
      transferIn(n, size) {
        if (n !== 1 || size !== 64) throw new Error('not a packet of its console');
        const { opening } = it, mine = it.turn.catch(() => {}).then(async () => {
          check(); if (opening !== it.opening) throw new Error('closed');
          while (!it.rest.length) it.rest = bytes(await Promise.race([next(), gone()]));
          const data = it.rest.slice(0, size); it.rest = it.rest.slice(size); return { status: 'ok', data: new DataView(data.buffer) };
        });
        it.turn = mine; return mine;
      },
      opening: 0, turn: Promise.resolve(), rest: new Uint8Array(),
      async transferOut(n, data) { check(); if (n !== 1) throw new Error('not its console'); await window.rootWrite(text(data)); return { status: 'ok' }; },
    };
    Object.assign(from, { getDevices: async () => allowed(), requestDevice: options => choose(options?.filters) });
  }
  for (const name of ['serial', 'usb']) Object.defineProperty(navigator, name, { value: name === kind ? from : kind === 'usb' ? Object.assign(new EventTarget(), { getPorts: async () => [], requestPort: async () => { throw new Error('no wired ports'); } }) : undefined });
};
const shot = async (page, name) => { if (shots) await page.screenshot({ path: `${shots}/${name}.png` }); };
const loads = page => page.locator('body[data-ready]').waitFor();
const agree = page => page.locator('.ask button').first().click();
const kept = page => page.evaluate(() => navigator.serviceWorker.ready.then(() => true));
// Publishes another version: the same page with a mark in its style. A wrong one's parts do not fit its list.
const publish = async (mark, right = true) => {
  const style = folder + '/style.css', before = createHash('sha256').update(await readFile(style)).digest('hex');
  await appendFile(style, `\n:root{--mark:${mark}}`);
  const after = createHash('sha256').update(await readFile(style)).digest('hex'), list = await readFile(folder + '/sw.js', 'utf8');
  await writeFile(folder + '/sw.js', list.replace(/('style.css': ')\w+/, `$1${right ? after : before}`).replace(/mine \+ '[^']*'/, `mine + '${mark}'`));
};
const mark = page => page.evaluate(() => getComputedStyle(document.documentElement).getPropertyValue('--mark'));
try {
  for (const kind of ['serial', 'usb']) {
    const context = await browser.newContext({ viewport: kind === 'serial' ? { width: 1366, height: 800 } : { width: 390, height: 844 }, acceptDownloads: true,
      // Chrome on Android, which has both.
      ...(kind === 'usb' && { userAgent: 'Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/148.0.0.0 Mobile Safari/537.36' }) });
    await bindings(context);
    await context.addInitScript(fake, kind);
    let page = await context.newPage();
    const errors = [];
    const opened = async () => {
      page.on('pageerror', e => errors.push(e.message)); page.on('dialog', dialog => dialog.accept());
      page.on('request', r => { if (/\/api\//.test(r.url())) errors.push('asked the service: ' + r.url()); });
      await page.goto(url); await loads(page);
    };
    await opened();
    assert.equal(await page.evaluate(() => fakeUsb.asked), 0);
    assert.equal(await page.locator('#switch-mode').isVisible(), false);
    await shot(page, kind + '-first');
    await page.locator('#kept[title="Works offline"]').waitFor();

    // The plug asks which, by a click; one that says nothing is told what to do.
    await page.evaluate(() => { fakeUsb.in = false; });
    await page.locator('#tool-connect').click();
    await page.locator('#notice.error', { hasText: 'Plug the root in' }).waitFor();
    await page.evaluate(() => { fakeUsb.in = true; });
    await page.locator('#tool-connect').click();
    await page.locator('#tool-connect.on').waitFor();
    const asked = (await page.evaluate(() => fakeUsb.calls)).filter(([call]) => call === 'ask');
    assert.ok(asked.every(([, filters, active]) => active && (filters === undefined || filters === '[]')), JSON.stringify(asked));

    // Preparing, where the page opens while no game runs: the game is installed, and made ready with a click.
    assert.equal(new URL(page.url()).hash, '#prepare');
    if (kind === 'serial') {
      await page.locator('#package-file').setInputFiles(game);
      await page.locator('#package').waitFor();
      await page.locator('#install-package').click(); await agree(page);
      await page.getByText('Game installed.').waitFor();
    }
    await page.locator('#game-catalog').getByRole('button', { name: /golden/ }).first().click();
    if (kind === 'usb') await agree(page); // The root holds the first one's game.
    await page.getByText(/^Ready: golden/).waitFor();
    await page.locator('#live-devices', { hasText: 'box-1' }).waitFor({ state: 'attached' });
    await shot(page, kind + '-prepared');
    page.removeAllListeners('dialog'); page.once('dialog', dialog => dialog.accept('Forest'));
    await page.locator('#map-new').click();
    await page.locator('#map-choice option', { hasText: 'Forest' }).waitFor({ state: 'attached' });
    // A map icon in a colour for a ticked device (docs/admin.md#map-icons): kept with the setup in the workspace; offline.py checks that the root never hears of it.
    let marked = '';
    if (kind === 'serial') {
      marked = '020000000010';
      await page.locator(`[data-at="tick ${marked}"]`).check();
      await page.locator('[data-at="mark"]:not([disabled])').click();
      await page.locator('.ask.icons [data-at="icon skull"]').click();
      await page.locator('.ask.icons [data-at="colour #1f5fbf"]').click();
      await shot(page, 'icons-picker');
      await page.locator('.ask.icons [data-at="icon give"]').click();
      await page.locator('#notice', { hasText: 'Map icon given to 1 device.' }).waitFor();
      await page.locator(`#live-devices [data-at="pick ${marked}"] i.iconed svg.mark[style*="#1f5fbf"]`).waitFor({ state: 'attached' });
      const setups = await page.evaluate(async () => (await (await import('./browser-store.js')).openBrowserStore()).execute('op=list'));
      assert.ok(JSON.stringify(setups).includes(`${marked} skull #1f5fbf`), JSON.stringify(setups));
      // Placed, it stands on the map as its icon.
      await page.locator(`[data-at="pick ${marked}"]`).click();
      await page.locator('#board').click();
      await page.locator(`.dot.iconed[data-at="dot ${marked}"] svg.mark`).waitFor({ state: 'attached' });
      await shot(page, 'icons-prepare');
    }

    // Running.
    await page.locator('#switch a:not([aria-current])').click();
    await page.locator('#tool-play').click(); await agree(page);
    await page.locator('#bar.running').waitFor();
    await page.locator('.dot, #live-devices .pick').first().waitFor({ state: 'attached' });
    // Built for a site with the flasher (scripts/firmware.py), the bar links to it, and asks first while the root is connected.
    if (await page.locator('#flasher').count()) {
      assert.equal(await page.locator('#flasher').getAttribute('href'), '../');
      await page.locator('#flasher').click();
      await page.locator('.ask', { hasText: 'Open the flasher?' }).waitFor();
      await page.keyboard.press('Escape');
      assert.equal(await page.locator('.ask').count(), 0);
      assert.equal(page.url().split('#')[0], url);
    }
    if (marked) await page.locator(`.dot.iconed[data-at="dot ${marked}"] svg.mark`).waitFor({ state: 'attached' });
    await shot(page, kind + '-running');
    // A value, and a class for a device that waits.
    if (!await page.locator('#panel').isVisible()) await page.locator('#toggle-panel').click();
    const hit = page.locator('#param-list form', { hasText: '1 to 1000' }).locator('input');
    for (let i = 0; i < 20 && !await page.locator('#notice', { hasText: /^hit: .* → 250/ }).count(); ++i) { await hit.fill('250'); await hit.press('Enter'); await page.waitForTimeout(300); }
    await page.locator('#toggle-panel').click();
    await page.locator('#tool-play').click(); await agree(page);
    await page.locator('#bar.paused').waitFor();
    await page.locator('#tool-play').click(); await agree(page);
    await page.locator('#bar.running').waitFor();

    // Pulled out, it says so; put back, it connects by itself, and nothing is sent again.
    await page.evaluate(() => usbPlug(false));
    await page.locator('#bar-run', { hasText: 'Not connected' }).waitFor();
    await shot(page, kind + '-unplugged');
    await page.waitForTimeout(500);
    await page.evaluate(() => usbPlug(true));
    await page.locator('#bar.running').waitFor({ timeout: 15000 });

    // Without a network, as far as the host goes: the root is at the USB all the same.
    await kept(page);
    await context.setOffline(true);
    await page.reload(); await loads(page);
    await page.locator('#bar.running').waitFor();
    assert.equal(await page.evaluate(() => fakeUsb.asked), 0);
    await page.close(); page = await context.newPage(); await opened();
    await page.locator('#bar.running').waitFor();
    await page.waitForURL(/#map$/); // A running game opens where it is played.
    if (marked) await page.locator(`.dot.iconed[data-at="dot ${marked}"]`).waitFor({ state: 'attached' });
    await context.setOffline(false);

    // A version that arrives during the game waits, also over a reload, until the page is closed; one that is not whole is never taken.
    // The first may only join the look that the page itself takes as it opens.
    const update = (tries = 10) => page.evaluate(async tries => {
      const it = await navigator.serviceWorker.getRegistration();
      while (!it.waiting && tries--) { await it.update().catch(() => {}); for (let i = 0; i < 100 && it.installing; ++i) await new Promise(done => setTimeout(done, 50)); }
      return !!it.waiting;
    }, tries);
    const reopened = async () => { await page.close(); page = await context.newPage(); await opened(); await page.locator('#bar.running').waitFor(); return mark(page); };
    const old = await mark(page), one = kind + 'one', two = kind + 'two', three = kind + 'three';
    await publish(one);
    assert.equal(await update(), true);
    await page.reload(); await loads(page); await page.locator('#bar.running').waitFor();
    assert.equal(await mark(page), old);
    assert.equal(await reopened(), one);
    await publish(two, false);
    assert.equal(await update(3), false);
    assert.equal(await reopened(), one);
    await publish(three);
    assert.equal(await update(), true);
    assert.equal(await reopened(), three);
    assert.equal((await page.evaluate(() => caches.keys())).length, 1);

    // Pausing still works; and everything goes into a file, and out of it in another browser.
    await page.locator('#tool-play').click(); await agree(page);
    await page.locator('#bar.paused').waitFor();
    await page.locator('#switch a:not([aria-current])').click();
    await page.locator('#game-more').click();
    await shot(page, kind + '-more');
    const saving = page.waitForEvent('download');
    await page.locator('.menu').getByRole('button', { name: 'Save everything to a file' }).click();
    const file = await (await saving).path();
    const calls = (await page.evaluate(() => fakeUsb.calls)).map(([call]) => call);
    assert.ok(!calls.some(call => ['reset', 'setSignals', 'control'].includes(call)), calls.join());
    const stranger = await browser.newContext(); await bindings(stranger);
    // One that can do neither says so.
    await stranger.addInitScript(() => { for (const name of ['serial', 'usb']) Object.defineProperty(navigator, name, { value: undefined }); });
    const other = await stranger.newPage();
    await other.goto(url + '#prepare'); await loads(other);
    await other.locator('#notice.error', { hasText: 'This browser cannot reach a root over USB' }).waitFor();
    // What is there is only replaced after asking, also where there is no setup.
    other.on('dialog', dialog => dialog.accept('Swamp'));
    await other.locator('#map-new').click();
    await other.locator('#map-choice option', { hasText: 'Swamp' }).waitFor({ state: 'attached' });
    for (const [name, buffer] of [['bad.txt', Buffer.from('nothing')], ['all.txt', await readFile(file)]]) {
      const choosing = other.waitForEvent('filechooser');
      await other.locator('#game-more').click(); await other.locator('.menu').getByRole('button', { name: 'Load everything from a file' }).click();
      await (await choosing).setFiles({ name, mimeType: 'text/plain', buffer });
      await agree(other);
      if (name === 'bad.txt') await other.getByText('This file does not hold everything').waitFor();
    }
    await other.locator('#setup-list', { hasText: 'golden' }).waitFor();
    await other.locator('#map-choice option', { hasText: 'Forest' }).waitFor({ state: 'attached' });
    assert.equal(await other.locator('#map-choice option', { hasText: 'Swamp' }).count(), 0);
    await stranger.close();
    // What is beside the page goes on as it was.
    const beside = await context.newPage();
    await beside.goto(new URL('..', url).href);
    assert.equal(await beside.evaluate(() => document.body.textContent + !!navigator.serviceWorker.controller), 'Studiofalse');
    await beside.close();
    assert.deepEqual(errors, []);
    await context.close();
    console.log(`Offline page over ${kind === 'usb' ? 'WebUSB' : 'Web Serial'}: preparing, running, unplugging, no network, new versions and the whole workspace passed`);
  }
  // Files that do not come: it says that it does not work offline, and goes on as they do come.
  const context = await browser.newContext(); await bindings(context); await context.addInitScript(fake, 'serial');
  await context.addInitScript(() => { localStorage.fakeAllowed = '1'; });
  await context.route('**/sw.js', route => route.abort());
  let come = false;
  await context.route('**/root.wasm', route => (come ? route.continue() : route.abort()));
  const page = await context.newPage();
  await page.goto(url); await loads(page);
  await page.locator('#tool-connect').click();
  await page.locator('#notice.error', { hasText: 'The root did not answer' }).waitFor();
  await page.locator('#kept.not[title="Does not work offline yet"]').waitFor();
  await shot(page, 'not-kept');
  come = true;
  await page.locator('#tool-connect').click();
  await page.locator('#tool-connect.on').waitFor();
  console.log('Offline page whose files did not come at first: passed');
} finally { await browser.close(); input.destroy(); output.destroy(); }
