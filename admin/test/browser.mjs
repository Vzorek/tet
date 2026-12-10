// npm install playwright, or set PLAYWRIGHT_MODULE to an installed Playwright module.
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const url = process.env.ADMIN_URL || 'http://127.0.0.1:8787';
const browser = await chromium.launch({ headless:true, executablePath:process.env.CHROMIUM_PATH });
try {
  for (const mode of ['browser','service']) {
    const context = await browser.newContext();
    const page = await context.newPage();
    const errors = []; page.on('pageerror', e => errors.push(e.message));
    await page.goto(url + '/?mode=' + mode);
    await page.getByText('Workspace ready.', {exact:true}).waitFor();
    await page.locator('#setup-form [name=name]').fill('Forest ' + mode);
    await page.locator('#setup-form [name=game]').fill('woodland-v1');
    await page.locator('[name=assignments]').fill('020000000001 team=1\n020000000002 team=0');
    await page.getByRole('button',{name:'Save setup',exact:true}).click();
    await page.getByText('Saved.',{exact:true}).waitFor();
    const downloadPromise = page.waitForEvent('download');
    await page.getByRole('button',{name:'Export setup',exact:true}).click();
    const download = await downloadPromise;
    const exported = await readFile(await download.path());
    // A setup is 'S' then its u16 little-endian length-prefixed name; objects carry no format version byte.
    const name = 'Forest ' + mode;
    assert.equal(exported[0], 83); assert.equal(exported.readUInt16LE(1), name.length);
    assert.equal(exported.subarray(3, 3 + name.length).toString(), name);
    await page.reload(); await page.getByText('Workspace ready.',{exact:true}).waitFor();
    assert.match(await page.locator('#setup-list').innerText(),/Forest/);
    await page.locator('#show-sessions').click();
    await page.locator('#session-form [name=name]').fill('Morning round');
    await page.getByRole('button',{name:'Create draft',exact:true}).click();
    await page.getByText('Saved.',{exact:true}).waitFor();
    assert.match(await page.locator('#session-list').innerText(),/Morning round/);
    await page.locator('#show-setups').click();
    await page.locator('#setup-list .row').first().click();
    await page.locator('#setup-form [name=name]').fill('Edited setup');
    await page.getByRole('button',{name:'Save setup',exact:true}).click();
    await page.getByText('Saved.',{exact:true}).waitFor();
    await page.locator('#show-sessions').click();
    assert.match(await page.locator('#session-list').innerText(),/Forest/);
    const frozenPromise = page.waitForEvent('download');
    await page.getByRole('button',{name:'Export frozen setup',exact:true}).click();
    const frozenDownload = await frozenPromise;
    assert.deepEqual(await readFile(await frozenDownload.path()), exported);

    if (mode === 'browser') {
      const other = await context.newPage(); await other.goto(url+'/?mode=browser');
      await other.getByText('Workspace ready.',{exact:true}).waitFor();
      await page.locator('#show-setups').click(); await page.locator('#new-setup').click();
      await page.locator('#setup-form [name=name]').fill('Second'); await page.locator('#setup-form [name=game]').fill('game');
      await page.getByRole('button',{name:'Save setup',exact:true}).click(); await page.getByText('Saved.',{exact:true}).waitFor();
      await other.locator('#setup-form [name=name]').fill('Conflicting'); await other.locator('#setup-form [name=game]').fill('game');
      await other.getByRole('button',{name:'Save setup',exact:true}).click();
      await other.locator('#notice.error').waitFor(); assert.match(await other.locator('#notice').innerText(),/Workspace changed/);
      assert.equal(await other.locator('#setup-form [name=name]').inputValue(),'Conflicting');
      await other.close();
      // A storage abort must not be reported as a save.
      await page.evaluate(() => { IDBObjectStore.prototype.put = function(){ throw new DOMException('Quota test','QuotaExceededError'); }; });
      await page.locator('#new-setup').click(); await page.locator('#setup-form [name=name]').fill('Not committed'); await page.locator('#setup-form [name=game]').fill('game');
      await page.getByRole('button',{name:'Save setup',exact:true}).click(); await page.locator('#notice.error').waitFor();
      page.on('dialog', d=>d.accept()); await page.reload(); await page.getByText('Workspace ready.',{exact:true}).waitFor();
      assert.doesNotMatch(await page.locator('#setup-list').innerText(),/Not committed/);
    }
    await page.screenshot({path:'/tmp/admin-'+mode+'.png',fullPage:true});
    assert.deepEqual(errors,[]);
    await context.close(); console.log(mode+': save, reload, session snapshot verified');
  }
} finally { await browser.close(); }
