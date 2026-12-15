// npm install playwright, or set PLAYWRIGHT_MODULE to an installed Playwright module.
import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const url = process.env.ADMIN_URL || 'http://127.0.0.1:8787';
// The format version every object carries (docs/storage.md#format-version).
const formatVersion = Number((await readFile(new URL('../../include/bricks/tet/format.hpp', import.meta.url), 'utf8'))
  .match(/format_version = (\d+);/)[1]);
const browser = await chromium.launch({ headless:true, executablePath:process.env.CHROMIUM_PATH });
try {
  for (const mode of ['browser','service']) {
    const context = await browser.newContext();
    const page = await context.newPage();
    const errors = []; page.on('pageerror', e => errors.push(e.message));
    await page.goto(url + '/?mode=' + mode + '#prepare');
    await page.locator('body[data-ready]').waitFor();
    // The rest of what can be done with a row is behind its More.
    const more = async (on, name, item) => { await on.locator('#setup-list').getByRole('button',{name:'More: '+name}).first().click(); await on.locator('.menu').getByRole('button',{name:item,exact:true}).click(); };
    await page.locator('#new-setup').click();
    await page.locator('#setup-form [name=name]').fill('Forest ' + mode);
    await page.locator('#setup-form [name=game]').fill('woodland-v1');
    await page.locator('#device-rows summary').click();
    await page.locator('[name=assignments]').fill('020000000001 team=1\n020000000002 team=0');
    await page.getByRole('button',{name:'Save setup',exact:true}).click();
    await page.locator('#notice',{hasText:/^Saved/}).waitFor();
    // A refused setup names its line; the form keeps it.
    await page.locator('[name=assignments]').fill('020000000001 team=1\n02000000002');
    await page.getByRole('button',{name:'Save setup',exact:true}).click();
    await page.getByText(/Devices, line 2: “02000000002” is not a device/).waitFor();
    await page.locator('[name=assignments]').fill('020000000001 team=1\n020000000002 team=0');
    await page.getByRole('button',{name:'Save setup',exact:true}).click();
    await page.locator('#notice',{hasText:/^Saved/}).waitFor();
    const downloadPromise = page.waitForEvent('download');
    await more(page,'Forest','Export');
    const download = await downloadPromise;
    const exported = await readFile(await download.path());
    // A setup is 'S', the u16 format version, its u16 number, then its u16 length-prefixed name, little endian
    // (docs/storage.md#setup).
    const name = 'Forest ' + mode;
    assert.equal(exported[0], 83); assert.equal(exported.readUInt16LE(1), formatVersion);
    assert.ok(exported.readUInt16LE(3) >= 1); assert.equal(exported.readUInt16LE(5), name.length);
    assert.equal(exported.subarray(7, 7 + name.length).toString(), name);
    await page.reload(); await page.locator('body[data-ready]').waitFor();
    assert.match(await page.locator('#setup-list').innerText(),/Forest/);
    await more(page,'Forest','Under another name');
    await page.locator('#session-form [name=name]').fill('Morning round');
    await page.locator('#session-form [type=submit]').click();
    await page.locator('#notice', {hasText:/^Prepared/}).waitFor();
    assert.match(await page.locator('#setup-list').innerText(),/Morning round/);
    await more(page,'','Edit setup');
    await page.locator('#setup-form [name=name]').fill('Edited setup');
    await page.getByRole('button',{name:'Save setup',exact:true}).click();
    await page.locator('#notice',{hasText:/^Saved/}).waitFor();
    assert.match(await page.locator('#setup-list').innerText(),/Edited setup[^]*Morning round\s+Without the last change/);
    const frozenPromise = page.waitForEvent('download');
    await more(page,'','Export as it was made ready');
    const frozenDownload = await frozenPromise;
    assert.deepEqual(await readFile(await frozenDownload.path()), exported);

    // Edits begun before the setup was saved elsewhere come back, after the reload, as a copy: saving them undoes nothing.
    const late = await context.newPage(); late.on('dialog', d => d.accept());
    await late.goto(url + '/?mode=' + mode + '#prepare');
    await late.locator('body[data-ready]').waitFor();
    await more(late,'','Edit setup');
    await late.locator('#setup-form [name=name]').fill('Late edit');
    await page.locator('#setup-form [name=name]').fill('Elsewhere');
    await page.getByRole('button',{name:'Save setup',exact:true}).click();
    await page.locator('#setup-list .row strong',{hasText:/· Elsewhere$/}).first().waitFor();
    await late.locator('#setup-form [name=name]').fill('Late edit, more');
    await late.getByRole('button',{name:'Save setup',exact:true}).click();
    await late.locator('#notice.error').waitFor();
    await late.reload(); await late.getByText(/unsaved setup is back/).waitFor(); await late.locator('body[data-ready]').waitFor();
    await late.getByRole('button',{name:'Save setup',exact:true}).click();
    await late.locator('#notice',{hasText:/^Saved/}).waitFor();
    // A row shows its setup's number, then its name.
    const names = (await late.locator('#setup-list .row strong').allInnerTexts()).map(text => text.replace(/^\d+ · /, ''));
    assert.ok(names.includes('Elsewhere') && names.includes('Late edit, more (copy)'), names.join());
    await late.close();
    await page.reload(); await page.locator('body[data-ready]').waitFor();

    // A setup file of tet build opens in the form, where its values may change before it is saved.
    const built = { number: 7, name: 'Chain ' + mode, game: 'routing-game', values: 'duty=1', devices: 'name=A source', cards: 'colour=2 truck' };
    await page.locator('#setup-file').setInputFiles({ name: '7.json', mimeType: 'application/json', buffer: Buffer.from(JSON.stringify(built)) });
    // The page reads the file first.
    await page.waitForFunction(() => document.querySelector('#setup-form [name=number]').value === '7');
    assert.equal(await page.locator('[name=cards]').inputValue(), 'colour=2 truck');
    await page.locator('#setup-form [name=info]').fill('duty=2');
    await page.getByRole('button',{name:'Save setup',exact:true}).click();
    await page.locator('#notice',{hasText:/^Saved/}).waitFor();
    assert.match(await page.locator('#setup-list').innerText(),/7 · Chain/);

    if (mode === 'browser') {
      const other = await context.newPage(); await other.goto(url+'/?mode=browser#prepare');
      await other.locator('body[data-ready]').waitFor();
      await page.locator('#new-setup').click();
      await page.locator('#setup-form [name=name]').fill('Second'); await page.locator('#setup-form [name=game]').fill('game');
      await page.getByRole('button',{name:'Save setup',exact:true}).click(); await page.locator('#notice',{hasText:/^Saved/}).waitFor();
      await other.locator('#new-setup').click(); await other.locator('#setup-form [name=name]').fill('Conflicting'); await other.locator('#setup-form [name=game]').fill('game');
      await other.getByRole('button',{name:'Save setup',exact:true}).click();
      // It was about to save on top of an old state: it reads that again, and nothing of either is lost.
      await other.locator('#notice',{hasText:/^Saved/}).waitFor();
      const both = (await other.locator('#setup-list .row strong').allInnerTexts()).map(text => text.replace(/^\d+ · /, ''));
      assert.ok(both.includes('Second') && both.includes('Conflicting'), both.join());
      await other.close();
      // A storage abort must not be reported as a save.
      await page.evaluate(() => { IDBObjectStore.prototype.put = function(){ throw new DOMException('Quota test','QuotaExceededError'); }; });
      await page.locator('#new-setup').click(); await page.locator('#setup-form [name=name]').fill('Not committed'); await page.locator('#setup-form [name=game]').fill('game');
      await page.getByRole('button',{name:'Save setup',exact:true}).click(); await page.locator('#notice.error').waitFor();
      page.on('dialog', d=>d.accept()); await page.reload(); await page.getByText(/Your unsaved setup is back/).waitFor();
      assert.doesNotMatch(await page.locator('#setup-list').innerText(),/Not committed/);
      assert.equal(await page.locator('#setup-form [name=name]').inputValue(),'Not committed');
    }
    assert.deepEqual(errors,[]);
    await context.close(); console.log(mode+': save, reload, session snapshot verified');
  }
} finally { await browser.close(); }
