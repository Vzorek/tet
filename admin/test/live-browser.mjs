// The live view in Chromium against a service whose root is tet's live_console_demo (docs/live-view.md#validation):
// the devices' state with field names, placing both chargers by dragging their rows onto the field, a background image,
// a pack drawn beside the charger it met, and the map surviving a reload. Field names come from the game build's names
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
  const page = await (await browser.newContext({ viewport: { width: 1400, height: 1900 } })).newPage();
  const errors = []; page.on('pageerror', e => errors.push(e.message));
  page.on('dialog', dialog => dialog.accept());
  await page.goto(process.env.ADMIN_URL + '/?mode=service');
  await page.getByText('Workspace ready.', { exact: true }).waitFor();
  await page.locator('#show-live').click();
  await page.locator('#live-refresh').click();
  await page.locator('#live-devices tr').nth(4).waitFor();
  // Without the build's names table the values are numbered; with it they are named.
  assert.match(await page.locator('#live-status').innerText(), /No names table for this build/);
  assert.match(await page.locator('#live-devices').innerText(), /field 0=\d+/);
  await page.locator('#names-file').setInputFiles(process.env.NAMES_FILE);
  await page.getByText('Names table saved.', { exact: true }).waitFor();
  await page.locator('#live-refresh').click();
  await page.waitForFunction(() => /charge=\d+/.test(document.getElementById('live-devices').innerText));
  const table = await page.locator('#live-devices').innerText();
  assert.match(table, /020000000001\s+charger\s+member/);
  assert.match(table, /pack[\s\S]*charge=\d+/, table);
  assert.match(table, /base\s+root/);

  // Both chargers onto the field, by dragging their rows: the first placement creates a map.
  const field = page.locator('#map-field');
  for (const [charger, x, y] of [['020000000001', 100, 80], ['020000000002', 100, 400]]) {
    const row = page.locator('#live-devices tr').filter({ has: page.locator('td:first-child', { hasText: charger }) });
    await row.dragTo(field, { targetPosition: { x, y } });
    await page.locator('.marker.static', { hasText: charger.slice(-4) }).waitFor();
  }
  await page.locator('#map-image').setInputFiles({ name: 'field.png', mimeType: 'image/png', buffer: png(64, 48) });
  await page.waitForFunction(() => document.getElementById('map-field').style.backgroundImage.startsWith('url('));

  // The packs walk between the chargers: within a minute and a half one is drawn beside a charger.
  await page.locator('#live-auto').check();
  await page.locator('.marker.mobile').first().waitFor({ timeout: 90000 });
  if (process.env.SCREENSHOT) await page.screenshot({ path: process.env.SCREENSHOT, fullPage: true });

  // A second, empty map: chosen, it shows no placed device; the first is chosen again after a reload.
  page.removeAllListeners('dialog');
  page.once('dialog', dialog => dialog.accept('Park'));
  await page.locator('#map-new').click();
  await page.waitForFunction(() => document.getElementById('map-choice').options.length === 2);
  page.on('dialog', dialog => dialog.accept());
  assert.equal(await page.locator('.marker.static').count(), 0);
  await page.locator('#map-choice').selectOption({ label: 'Playing field' });

  await page.reload();
  await page.getByText('Workspace ready.', { exact: true }).waitFor();
  await page.locator('#show-live').click();
  assert.equal(await page.locator('.marker.static').count(), 2);
  await page.waitForFunction(() => document.getElementById('map-field').style.backgroundImage.startsWith('url('));
  assert.deepEqual(errors, []);
} finally { await browser.close(); }
console.log('Live view: state with names, placing chargers, background image, packs beside chargers, reload passed');
