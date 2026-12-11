// The bell and the shared values in Chromium against a service whose root is tet's `live_console_demo … raid-boss`
// (docs/organizer-menu.md#to-decide), so what the page asks and reads is what tet's own code takes and says. Needs
// ADMIN_URL with an empty workspace and NAMES_FILE, the demo's bayou_js/raid-boss/names.txt.
import assert from 'node:assert/strict';
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
try {
  const page = await (await browser.newContext({ viewport: { width: 1400, height: 900 } })).newPage();
  const errors = []; page.on('pageerror', e => errors.push(e.message));
  // What is kept is sent after half a minute, here less.
  await page.addInitScript(() => { const later = setTimeout; window.setTimeout = (act, ms, ...rest) => later(act, ms === 30000 ? 1500 : ms, ...rest); });
  await page.goto(process.env.ADMIN_URL + '/?mode=service');
  await page.locator('body[data-ready]').waitFor();
  await page.locator('#live-devices li').nth(4).waitFor();
  await page.locator('#switch a:not([aria-current])').click();
  await page.locator('#names-file').setInputFiles(process.env.NAMES_FILE);
  await page.getByText('Names file saved.', { exact: true }).waitFor();
  await page.locator('#switch a:not([aria-current])').click();

  // Listed: the revival of a boss that lived is serious, the nursing of one that was not badly hurt is small, and the
  // mending has settled itself, for which the bell does not ring.
  const bell = page.locator('#bar-bell'), open = page.locator('#conflict-list .conflict'), hp = page.locator('[id="param-shared 0"]');
  await page.locator('#bar-bell.high', { hasText: '2' }).waitFor();
  await page.waitForTimeout(500);
  await bell.click();
  await open.nth(1).filter({ hasText: 'hp:' }).waitFor();
  const told = await open.evaluateAll(rows => rows.map(row => row.querySelector('strong').textContent + ': ' + row.querySelector('small').textContent));
  assert.match(told[0], /· revive: .* ago · hp: needed at most 0 then, is 1000 now · Fix: hp 1000 → 100$/);
  assert.match(told[1], /· nurse: .* ago · hp: needed at most 500 then, is 1000 now · Fix: changes nothing now$/);
  await page.locator('#conflict-fixed summary', { hasText: '1' }).waitFor();
  assert.equal(await hp.inputValue(), '1000');

  const becomes = value => page.waitForFunction(value => document.getElementById('param-shared 0')?.value === value, value);
  const undo = page.locator('#notice-undo');
  // Fixed: the boss is as strong as it was without the revival.
  await open.first().getByRole('button', { name: 'Put the game’s fix' }).click();
  await page.locator('#bar-bell.low', { hasText: '1' }).waitFor(); await becomes('100');
  assert.equal(await hp.inputValue(), '100');
  // Kept: gone from the list, and nothing changes.
  await page.locator('#conflict-list').getByRole('button', { name: 'Leave it as it is' }).first().click();
  await bell.waitFor({ state: 'hidden' });
  await page.locator('#board').hover();
  await page.waitForFunction(() => !document.querySelector('#conflict-list .conflict'), null, { timeout: 20000 });
  assert.equal(await hp.inputValue(), '100');

  // A shared value set, and by how much it changed taken back (`share add`).
  await hp.fill('300'); await hp.press('Enter');
  await page.locator('#notice', { hasText: 'hp: 100 → 300.' }).waitFor();
  await undo.click();
  await page.locator('#notice', { hasText: 'hp: 300 → 100.' }).waitFor();
  assert.equal(await hp.inputValue(), '100');
  // The root refuses what is too high.
  await hp.fill('5000'); await hp.press('Enter');
  await page.locator('#notice', { hasText: 'past their limits' }).waitFor();

  // A reload reads from the root what was decided.
  await page.reload(); await page.locator('body[data-ready]').waitFor();
  await becomes('100');
  assert.ok(!await bell.isVisible());
  await page.locator('#conflict-fixed summary', { hasText: '2' }).waitFor();
  // The fix taken back: off the list. The value stays, as it was set since.
  await page.locator('#conflict-fixed summary').click();
  await page.locator('#conflict-fixed .conflict', { hasText: 'revive' }).getByRole('button', { name: 'Take the fix back' }).click();
  await page.locator('#board').hover();
  await page.locator('#conflict-fixed summary', { hasText: '1' }).waitFor();
  assert.equal(await hp.inputValue(), '100');
  assert.deepEqual(errors, []);
} finally { await browser.close(); }
console.log('Conflicts on tet’s own root: listed, fixed, kept, taken back, values set and added passed');
