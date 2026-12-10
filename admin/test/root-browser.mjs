import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const packageBytes = Buffer.from((await readFile(new URL('../../tet/test/fixtures/package-golden.hex', import.meta.url), 'utf8')).trim(), 'hex');
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const browser = await chromium.launch({headless:true, executablePath:process.env.CHROMIUM_PATH});
try {
  for (const mode of ['browser','service']) {
    const context = await browser.newContext();
    const page = await context.newPage();
    const errors = []; page.on('pageerror', e => errors.push(e.message));
    page.on('dialog', dialog => dialog.accept());
    await page.goto(process.env.ADMIN_URL + '/?mode=' + mode);
    await page.getByText('Workspace ready.', {exact:true}).waitFor();
    await page.locator('#setup-form [name=name]').fill('Root test');
    await page.locator('#setup-form [name=game]').fill('test');
    await page.locator('[name=assignments]').fill('020000000001 team=1');
    await page.getByRole('button', {name:'Save setup',exact:true}).click();
    await page.getByText('Saved.', {exact:true}).waitFor();
    await page.locator('#show-sessions').click();
    await page.locator('#session-form [name=name]').fill('Frozen round');
    await page.getByRole('button', {name:'Create draft',exact:true}).click();
    await page.getByText('Saved.', {exact:true}).waitFor();
    await page.locator('#show-root').click();
    assert.equal(await page.locator('#create-root').isDisabled(), true);
    await page.locator('#refresh-root').click();
    await page.getByText('Root status refreshed.', {exact:true}).waitFor();
    // A 'G' kind byte with no name: packages carry no format version, so a malformed one is refused as malformed.
    await page.locator('#package-file').setInputFiles({name:'invalid.tet', mimeType:'application/octet-stream', buffer:Buffer.from([71,3])});
    await page.getByText(/truncated Tet data/).waitFor();
    assert.equal(await page.locator('#install-package').isDisabled(), true);
    await page.locator('#package-file').setInputFiles({name:'golden.tet', mimeType:'application/octet-stream', buffer:packageBytes});
    await page.getByText('Package inspected. Nothing sent to root.', {exact:true}).waitFor();
    assert.match(await page.locator('#package-detail').innerText(), /golden · Revision 7/);
    await page.locator('#install-package').click();
    await page.getByText(/verified stored package/).waitFor();
    await page.locator('#refresh-catalog').click();
    await page.locator('#game-catalog').getByText('golden', {exact:true}).waitFor();
    await page.locator('#use-package-name').click();
    assert.equal(await page.locator('#setup-form [name=game]').inputValue(), 'golden');
    await page.locator('#show-root').click();
    await page.locator('#upload-root').click();
    await page.getByText('Root acknowledged upload. Observed state updated.', {exact:true}).waitFor();
    await page.locator('#create-root').click();
    await page.getByText('Runtime session association saved. Live status still comes from the root.', {exact:true}).waitFor();
    assert.match(await page.locator('#root-status').innerText(), /Paused/);
    await page.locator('#start-root').click();
    await page.getByText('Root acknowledged start. Observed state updated.', {exact:true}).waitFor();
    assert.match(await page.locator('#root-status').innerText(), /Running/);
    assert.equal(await page.locator('#install-package').isDisabled(), true);
    await page.locator('#pause-root').click();
    await page.getByText('Root acknowledged pause. Observed state updated.', {exact:true}).waitFor();
    if (mode === 'service') {
      let failAssociation = true;
      await page.route('**/api/workspace', async route => {
        if (failAssociation && new URLSearchParams(route.request().postData()).get('op') === 'record-session') {
          failAssociation = false;
          await route.fulfill({status:503, contentType:'application/json', body:JSON.stringify({status:503,error:'Injected association commit failure'})});
        } else await route.continue();
      });
    } else {
      await page.evaluate(() => {
        const original = IDBObjectStore.prototype.put;
        IDBObjectStore.prototype.put = function(...args) {
          IDBObjectStore.prototype.put = original;
          this.transaction.abort();
          throw new DOMException('Injected association commit failure', 'QuotaExceededError');
        };
      });
    }
    await page.locator('#create-root').click();
    await page.getByText(/Runtime session exists, but its association was not saved/).waitFor();
    await page.reload(); await page.getByText('Workspace ready.', {exact:true}).waitFor();
    await page.locator('#show-root').click();
    await page.locator('#read-session').click();
    await page.getByText('Root acknowledged session. Observed state updated.', {exact:true}).waitFor();
    await page.locator('#save-association').click();
    await page.getByText('Runtime session association saved. Live status still comes from the root.', {exact:true}).waitFor();
    await page.reload();
    await page.getByText('Workspace ready.', {exact:true}).waitFor();
    await page.locator('#show-root').click();
    await page.locator('#show-sessions').click();
    assert.equal((await page.locator('#session-list').innerText()).match(/Recorded runtime session/g).length, 2);
    await page.locator('#show-root').click();
    assert.equal(await page.locator('#start-root').isDisabled(), true);
    assert.equal(await page.locator('#create-root').isDisabled(), true);
    assert.equal(await page.locator('#install-package').isDisabled(), true);
    assert.deepEqual(errors, []);
    await context.close();
  }
} finally { await browser.close(); }
console.log('Root controls passed in browser/Wasm and native workspace modes');
