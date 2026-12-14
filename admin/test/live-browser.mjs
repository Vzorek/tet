// The live view in Chromium against a service whose root is tet's live_console_demo (docs/admin-internals.md):
// the devices' state with field names, placing both chargers by dragging them onto the map, a dot's box of state, a background image,
// a pack drawn beside the charger it met, and the map surviving a reload and
// coming to a browser that never saw it, from the setup on the root. Field names come from the game build's names
// table, uploaded on the page. Needs ADMIN_URL with an empty workspace and NAMES_FILE, the demo's
// bayou_js/full-charging/names.txt.
import assert from 'node:assert/strict';
import zlib from 'node:zlib';
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
// A 64×48 PNG of one colour, which the page re-encodes as JPEG.
function png(width, height) {
  const chunk = (type, data) => {
    const body = Buffer.concat([Buffer.from(type), data]);
    const out = Buffer.alloc(body.length + 8);
    out.writeUInt32BE(data.length, 0); body.copy(out, 4); out.writeUInt32BE(zlib.crc32(body), body.length + 4);
    return out;
  };
  const header = Buffer.alloc(13);
  header.writeUInt32BE(width, 0); header.writeUInt32BE(height, 4); header[8] = 8; header[9] = 2;
  const rows = Buffer.alloc((width * 3 + 1) * height, 0);
  for (let y = 0; y < height; ++y) for (let x = 0; x < width; ++x) rows.set([120, 170, 90], y * (width * 3 + 1) + 1 + x * 3);
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', header), chunk('IDAT', zlib.deflateSync(rows)), chunk('IEND', Buffer.alloc(0))]);
}
try {
  const page = await (await browser.newContext({ viewport: { width: 1400, height: 900 } })).newPage();
  const errors = []; page.on('pageerror', e => errors.push(e.message));
  page.on('dialog', dialog => dialog.accept());
  await page.goto(process.env.ADMIN_URL + '/?mode=service');
  await page.locator('body[data-ready]').waitFor();
  await page.locator('#live-devices li').nth(4).waitFor();
  // Without the build's names table the list leaves the values out; with it they are named.
  assert.match(await page.locator('#live-status').innerText(), /Values have no names/);
  assert.doesNotMatch(await page.locator('#live-devices').innerText(), /field 0=/);
  await page.locator('#switch a:not([aria-current])').click();
  await page.locator('#names-file').setInputFiles(process.env.NAMES_FILE);
  await page.getByText('Names file saved.', { exact: true }).waitFor();
  await page.locator('#switch a:not([aria-current])').click();
  await page.waitForFunction(() => /station=\w+/.test(document.getElementById('live-devices').innerText));
  assert.match(await page.locator('#live-devices').innerText(), /generic 0003[\s\S]*station=\w+/);

  // The game's map only shows: pulling at a dot pans it.
  const field = page.locator('#map-field'), board = await page.locator('#board').boundingBox();
  const prepare = async on => { await on.locator('#switch a:not([aria-current])').click(); await on.locator('#bar.setting').waitFor(); };
  const back = async on => { await on.locator('#switch a:not([aria-current])').click(); await on.locator('#bar.setting').waitFor({ state: 'detached' }); };
  // A device is found by the end of its id, whichever way it is named.
  // Both chargers are placed while setting up, one dragged from the list and one by the keyboard: the first placement creates a map.
  await prepare(page);
  const row = name => page.locator('#live-devices .pick', { hasText: name }), still = name => page.locator(`#map-field .dot.static[aria-label*="${name}"]`);
  await row('0001').dragTo(page.locator('#board'), { targetPosition: { x: 200, y: 250 } });
  await still('0001').waitFor();
  // The next can be placed while the first is on its way to the root.
  await row('0002').focus(); await page.keyboard.press('Enter'); await page.keyboard.press('ArrowLeft'); await page.keyboard.press('Enter');
  await still('0002').waitFor();
  await row('0002').getByText('On the map').waitFor();
  await page.locator('#map-image').setInputFiles({ name: 'field.png', mimeType: 'image/png', buffer: png(64, 48) });
  await page.waitForFunction(() => document.getElementById('map-field').style.backgroundImage.startsWith('url('));
  // A dot is dragged elsewhere on the map, and back to the list.
  // The map draws its dots anew as the root answers, so the dot is found where it is as the mouse goes to it.
  const drag = async (name, x, y) => {
    await still(name).hover(); await page.mouse.down();
    await page.mouse.move(x, y, { steps: 8 }); await page.mouse.up();
  };
  await drag('0002', board.x + 400, board.y + 300);
  await page.waitForFunction(([x, y]) => { const r = document.querySelector('.dot.static[aria-label*="0002"]')?.getBoundingClientRect(); return r && Math.abs(r.x + 22 - x) < 3 && Math.abs(r.y + 22 - y) < 3; }, [board.x + 400, board.y + 300]);
  await drag('0002', 120, 400);
  await still('0002').waitFor({ state: 'detached' });
  await row('0002').getByText('On the map').waitFor({ state: 'detached' });
  await row('0002').dragTo(page.locator('#board'), { targetPosition: { x: 400, y: 300 } });
  await still('0002').waitFor();
  await back(page);
  const pulled = page.locator('.dot.static[aria-label*="0001"]'), was = await pulled.boundingBox(), style = await pulled.getAttribute('style');
  await page.mouse.move(was.x + 22, was.y + 22); await page.mouse.down();
  await page.mouse.move(was.x + 62, was.y + 52, { steps: 6 }); await page.mouse.up();
  const now = await pulled.boundingBox();
  assert.ok(Math.abs(now.x - was.x - 40) < 2 && Math.abs(now.y - was.y - 30) < 2, JSON.stringify([was, now]));
  assert.equal(await pulled.getAttribute('style'), style); // Where it stands is the same.
  assert.equal(await page.locator('.box.pinned').count(), 0); // A drag is not a click.
  await page.locator('#zoom-home').click();

  // Hovering a dot shows its state as JSON, leaving hides it; a click keeps it, up to date, until closed.
  const dot = page.locator('.dot.static[aria-label*="0001"]');
  await page.waitForFunction(() => !document.querySelector('.dot:disabled'));
  await dot.hover(); await page.locator('.box').waitFor();
  await page.mouse.move(board.x + 5, board.y + 5); await page.locator('.box').waitFor({ state: 'detached' });
  await dot.click();
  await page.locator('.box.pinned').waitFor();
  const json = async () => JSON.parse(await page.locator('.box pre').last().textContent());
  assert.equal((await json()).address, '020000000001');
  // A dot that walks under its own kept box: the box goes out of its way, once the mouse is off it.
  await page.mouse.move(board.x + 5, board.y + 5);
  const covered = () => { const [a, b] = ['.box.pinned', '.dot.static[aria-label*="0001"]'].map(q => document.querySelector(q).getBoundingClientRect()); return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top; };
  assert.ok(await page.evaluate(() => {
    const dot = document.querySelector('.dot.static[aria-label*="0001"]'), to = document.querySelector('.box.pinned').getBoundingClientRect(), from = dot.getBoundingClientRect();
    dot.style.translate = `${to.x + to.width / 2 - from.x}px ${to.y + 20 - from.y}px`;
    const now = dot.getBoundingClientRect();
    return now.left > to.left && now.right < to.right;
  }));
  const place = await page.locator('.box.pinned').getAttribute('style');
  await page.waitForFunction(style => document.querySelector('.box.pinned').getAttribute('style') !== style, place);
  assert.ok(!await page.evaluate(covered));
  await page.locator('.box').getByRole('button', { name: 'Close' }).click();
  await page.mouse.move(board.x + 5, board.y + 5);
  assert.equal(await page.locator('.box').count(), 0);

  // The packs walk between the chargers: within a minute and a half one is drawn beside a charger.
  await page.locator('.dot.mobile').first().waitFor({ timeout: 90000 });
  if (process.env.SCREENSHOT) await page.screenshot({ path: process.env.SCREENSHOT });

  // A second, empty map: chosen, it shows no placed device; the first is chosen again after a reload.
  page.removeAllListeners('dialog');
  page.once('dialog', dialog => dialog.accept('Park'));
  await prepare(page);
  await page.locator('#map-new').click();
  await page.waitForFunction(() => document.getElementById('map-choice').options.length === 2);
  page.on('dialog', dialog => dialog.accept());
  assert.equal(await page.locator('.dot.static').count(), 0);
  await page.locator('#map-choice').selectOption({ label: 'Playing field' });
  await back(page);

  await page.reload();
  await page.locator('body[data-ready]').waitFor();
  assert.equal(await page.locator('.dot.static').count(), 2);
  // It connects by itself although it is also reading the picture.
  await page.locator('#bar.running').waitFor({ timeout: 10000 });
  await page.waitForFunction(() => document.getElementById('map-field').style.backgroundImage.startsWith('url('));
  // Two pages each place a device. The second does so on an old state, which neither gets it stuck nor undoes the first's.
  const other = await page.context().newPage();
  other.on('dialog', dialog => dialog.accept());
  await other.goto(page.url()); await other.locator('#bar.running').waitFor();
  const put = async (on, name, x) => { await on.locator('#live-devices .pick', { hasText: name }).dragTo(on.locator('#board'), { targetPosition: { x, y: 250 } }); await on.locator(`.dot.static[aria-label*="${name}"]`).waitFor(); };
  await prepare(page); await prepare(other);
  await put(page, '0003', 150); await put(other, '0004', 200);
  await other.locator('.dot.static[aria-label*="0003"]').waitFor();
  await other.close();
  // A browser that never saw the game gets the places and the map's name from the root; and a nickname given while setting up, which the
  // one given in a browser while the game runs goes before. A device that plays can still be given another class (docs/admin.md).
  assert.ok(await page.locator('#live-devices li', { hasText: '0001' }).locator('select').isEnabled());
  assert.equal(await page.locator('#live-devices li', { hasText: '0001' }).locator('select').inputValue(), 'charger');
  await page.locator('#live-devices li', { hasText: '0001' }).getByRole('button', { name: 'Nickname' }).click();
  await page.locator('.renaming input').fill('Bára'); await page.keyboard.press('Enter');
  await row('Bára').waitFor();
  const fresh = await (await browser.newContext({ viewport: { width: 1400, height: 900 } })).newPage();
  fresh.on('pageerror', e => errors.push(e.message));
  await fresh.route('**/api/workspace', route => route.fulfill({ contentType: 'application/json', body: JSON.stringify({ status: 200, state: { revision: 0, setups: [], sessions: [], maps: [], names: [] } }) }));
  await fresh.goto(process.env.ADMIN_URL + '/?mode=service');
  await fresh.locator('.dot.static[aria-label^="Bára"]').waitFor();
  assert.equal(await fresh.locator('.dot.static').count(), 4);
  assert.equal(await fresh.locator('#map-choice option:checked').textContent(), 'Playing field');
  await fresh.locator('#live-devices .pick', { hasText: 'Bára' }).click();
  await fresh.locator('.box').getByRole('button', { name: 'Nickname' }).click();
  await fresh.locator('.renaming input').fill('Cíl'); await fresh.keyboard.press('Enter');
  await fresh.locator('#live-devices .pick', { hasText: 'Cíl' }).waitFor();
  await row('Bára').waitFor();
  // A sidebar's edge is dragged; its width stays after a reload, and a double click puts it back.
  const wide = async id => Math.round((await fresh.locator(id).boundingBox()).width), pull = async (grip, by) => {
    const at = await fresh.locator(grip).boundingBox();
    await fresh.mouse.move(at.x + 4, at.y + 100); await fresh.mouse.down(); await fresh.mouse.move(at.x + 4 + by, at.y + 100, { steps: 4 }); await fresh.mouse.up();
  };
  await pull('#grip-devices', 80); assert.equal(await wide('#devices'), 380);
  if (!await fresh.locator('#panel').isVisible()) await fresh.locator('#toggle-panel').click();
  await pull('#grip-panel', -60); assert.equal(await wide('#panel'), 410);
  await fresh.locator('#grip-panel').focus(); await fresh.keyboard.press('ArrowRight'); assert.equal(await wide('#panel'), 390);
  await fresh.reload(); await fresh.locator('.dot.static[aria-label^="B"]').first().waitFor();
  assert.deepEqual([await wide('#devices'), await wide('#panel')], [380, 390]);
  await pull('#grip-devices', 2000); assert.equal(await wide('#devices'), Math.round(await fresh.evaluate(() => innerWidth) * 0.45));
  for (const [grip, id, usual] of [['#grip-devices', '#devices', 300], ['#grip-panel', '#panel', 350]]) { await fresh.locator(grip).dblclick(); assert.equal(await wide(id), usual); }
  await fresh.waitForTimeout(300); // The map follows the sidebars.
  // Scrolling moves the map along both axes; Ctrl zooms it about the mouse.
  const view = () => fresh.evaluate(() => { const { e, f, a } = new DOMMatrix(document.getElementById('map-field').style.transform); return [e, f, a]; });
  const middle = await fresh.locator('#board').boundingBox(), from = await view();
  await fresh.mouse.move(middle.x + middle.width / 2, middle.y + middle.height / 2);
  await fresh.mouse.wheel(120, 120);
  await fresh.waitForFunction(was => new DOMMatrix(document.getElementById('map-field').style.transform).e !== was, from[0]);
  const scrolled = await view();
  const step = scrolled.map((value, i) => Math.round(value - from[i]));
  assert.ok(step[0] < 0 && step[0] === step[1] && step[2] === 0, step);
  await fresh.keyboard.down('Shift'); await fresh.mouse.wheel(0, -120); await fresh.keyboard.up('Shift');
  await fresh.waitForFunction(was => Math.round(new DOMMatrix(document.getElementById('map-field').style.transform).e) === Math.round(was), from[0]);
  await fresh.keyboard.down('Control'); await fresh.mouse.wheel(0, -100); await fresh.keyboard.up('Control');
  await fresh.waitForFunction(was => new DOMMatrix(document.getElementById('map-field').style.transform).a > was * 1.2, from[2]);
  assert.deepEqual(errors, []);
} finally { await browser.close(); }
console.log('Live view: state with names, placing chargers, background image, packs beside chargers, reload passed');
