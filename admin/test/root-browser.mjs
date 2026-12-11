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
    await page.goto(process.env.ADMIN_URL + '/?mode=' + mode + '#prepare');
    await page.locator('body[data-ready]').waitFor();
    // It opens on the map, with nothing over it.
    assert.equal(await page.locator('#setup-form').isVisible(), false);
    await page.locator('#new-setup').click();
    await page.locator('#setup-form [name=name]').fill('Root test');
    await page.locator('#setup-form [name=game]').fill('test');
    await page.getByRole('button', {name:'Save setup',exact:true}).click();
    await page.locator('#notice', {hasText:/^Saved/}).waitFor();
    await page.locator('#named > summary').click();
    await page.locator('#session-form [name=name]').fill('Frozen round');
    const off = async id => assert.equal(await page.locator(id).getAttribute('aria-disabled'), 'true', id);
    const agree = () => page.locator('.ask button').first().click();
    await page.locator('#tool-connect.on').waitFor(); // Connected by itself, as the page opened.
    // Making it ready takes the setup, goes to the map and puts it on the root, as far as that goes: the root does not have the game.
    await page.locator('#session-form button').click();
    if (mode === 'service') await agree(); // The root holds the first mode's run.
    await page.getByText(/does not have the game “test”/).first().waitFor();
    await page.locator('#switch').click();
    await page.locator('#tool-ready.bad[title*="does not have the game “test”"]').waitFor();

    await page.locator('#switch').click();
    // A 'G' kind byte with no name: packages carry no format version, so a malformed one is refused as malformed.
    await page.locator('#package-file').setInputFiles({name:'invalid.tet', mimeType:'application/octet-stream', buffer:Buffer.from([71,3])});
    await page.getByText(/truncated Tet data/).waitFor();
    assert.equal(await page.locator('#install-package').isDisabled(), true);
    await page.locator('#package-file').setInputFiles({name:'golden.tet', mimeType:'application/octet-stream', buffer:packageBytes});
    await page.locator('#package').waitFor();
    assert.match(await page.locator('#package-name').innerText(), /golden, revision 7/);
    await page.locator('#install-package').click(); await agree();
    await page.getByText('Game installed.').waitFor();
    // A game on the root is made ready by one click, with a setup of its own that holds no values.
    await page.locator('#game-catalog').getByRole('button', {name:/golden/}).click();
    // In the second mode the root holds the first one's run.
    if (mode === 'service') await page.locator('.ask', {hasText:'All its progress is lost.'}).getByRole('button', {name:'Replace'}).click();
    await page.getByText(/^Ready: golden/).waitFor();
    assert.match(await page.locator('#setup-list').innerText(), /golden, revision 7/);
    await page.locator('#session-form [name=name]').fill('Golden round');
    await page.locator('#session-form [name=setup]').selectOption({label:'golden'});
    await page.locator('#session-form button').click(); await agree();
    await page.locator('#bar-game', {hasText:'Golden round is ready'}).waitFor();
    await page.getByText(/^Ready: golden/).waitFor();
    await page.locator('#switch.next').click();
    await page.locator('#bar.paused #bar-run', {hasText:'Ready'}).waitFor();
    assert.equal(await page.locator('#root-draft option:checked').innerText(), 'Golden round');
    // It asks in a popover: Escape leaves the game as it is, Enter agrees.
    await page.locator('#tool-play').click();
    await page.locator('.ask', {hasText:'Start Golden round?'}).waitFor();
    await page.keyboard.press('Escape');
    await page.locator('.ask').waitFor({state:'detached'});
    await page.locator('#tool-play').press('p'); await page.keyboard.press('Enter');
    await page.locator('#bar.running').waitFor();
    // Setting up the next game leaves the running one alone, up to pressing Make ready.
    await page.locator('#switch').click();
    await page.locator('#bar.setting', {hasText:/Golden round is running/}).waitFor();
    await page.locator('#setup-list').getByRole('button', {name:'Make ready',exact:true}).first().click();
    await page.locator('#notice', {hasText:/Prepared\. Golden round goes on/}).waitFor();
    for (const id of ['#tool-ready', '#tool-play', '#tool-new']) await off(id);
    await page.locator('#switch').click();
    await page.locator('#bar.running', {hasText:'Running'}).waitFor();
    assert.equal(await page.locator('#install-package').isDisabled(), true);
    await off('#tool-ready'); await off('#tool-new');
    await page.locator('#tool-play').click(); await agree();
    await page.locator('#bar.paused #bar-run', {hasText:'Paused'}).waitFor();
    // Cancelling makes, chooses and sends nothing. What was prepared and not played can be deleted.
    const sends = []; page.on('request', r => /api.root/.test(r.url()) && !/op=(status|live|labels|catalog|devices)/.test(r.postData()) && sends.push(r.postData()));
    const prepared = () => page.locator('#root-draft option').allInnerTexts(), were = await prepared(), was = await page.locator('#root-draft').inputValue();
    await page.locator('#switch').click();
    await page.locator('#session-form [name=name]').fill('Cancelled round');
    for (const press of [page.locator('#session-form button'), page.locator('#session-list').getByRole('button', {name:'Make ready',exact:true}).last()]) {
      await press.click();
      await page.locator('.ask', {hasText:'All its progress is lost.'}).getByRole('button', {name:'Cancel'}).click();
      assert.deepEqual(await prepared(), were); assert.equal(await page.locator('#root-draft').inputValue(), was);
    }
    assert.deepEqual(sends, []);
    await page.locator('#session-list').getByRole('button', {name:'Delete'}).first().click(); await agree();
    await page.locator('#notice', {hasText:/^Saved/}).waitFor();
    assert.equal((await prepared()).length, were.length - 1);
    assert.equal(await page.locator('#root-draft').inputValue(), was);
    await page.locator('#switch').click();
    // The root changes behind the page: the guard refuses, nothing is started, and connecting again goes on.
    await page.route('**/api/root', async route => {
      const body = new URLSearchParams(route.request().postData());
      if (body.get('op') !== 'start') return route.continue();
      body.set('seq', '999');
      await route.continue({postData: body.toString()});
    });
    await page.locator('#tool-play').click(); await agree();
    await page.getByText(/The root changed since the page last read it, so nothing was sent/).waitFor();
    await page.unrouteAll({behavior:'ignoreErrors'});
    await page.locator('#bar.paused').waitFor(); // It looked again by itself.
    assert.match(await page.locator('#bar-run').innerText(), /Paused/i);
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
    await page.locator('#tool-new').click(); await agree();
    await page.getByText('The run is on the root but could not be saved here.', {exact:false}).first().waitFor();
    await page.reload(); await page.locator('body[data-ready]').waitFor();
    await page.goto(page.url().replace('#prepare', '#map'));
    await page.locator('#toggle-panel').click();
    await page.locator('#recover summary').click();
    await page.locator('#read-session').click();
    await page.getByText('Run read.', {exact:true}).waitFor();
    await page.locator('#save-association').click();
    await page.getByText('Linked.', {exact:true}).waitFor();
    await page.reload();
    await page.locator('body[data-ready]').waitFor();
    assert.equal((await page.locator('#session-list').textContent()).match(/Run \w+ of session/g).length, 3);
    // The reloaded page has read the root again by itself: the new run, not started yet, so there is no rematch of it.
    await page.locator('#bar.paused #bar-run', {hasText:'Ready'}).waitFor();
    await off('#tool-new');
    // The answer to creating a run is lost. The page comes back by itself, sends nothing again, and says what the root has: that very run.
    await page.locator('#tool-play').click(); await agree();
    await page.locator('#bar.running').waitFor();
    await page.locator('#tool-play').click(); await agree();
    await page.locator('#bar.paused').waitFor();
    let creates = 0, down = true;
    await page.route('**/api/root', async route => {
      if (!/op=create/.test(route.request().postData())) return down && creates ? route.abort() : route.continue();
      ++creates; await route.fetch(); await route.abort();
    });
    await page.locator('#tool-new').click(); await agree();
    await page.locator('#bar-run', {hasText:'Not connected'}).waitFor();
    await page.locator('#switch').click();
    await page.locator('#bar-game', {hasText:'Not connected'}).waitFor();
    down = false;
    await page.locator('#notice', {hasText:/^Connected again\. Golden round is ready/}).waitFor({timeout:40000});
    await page.locator('#switch').click();
    await page.locator('#bar.paused #bar-run', {hasText:'Ready'}).waitFor();
    assert.equal(creates, 1); await off('#tool-ready');
    assert.equal((await page.locator('#session-list').textContent()).match(/Run \w+ of session/g).length, 4);
    await page.unrouteAll({behavior:'ignoreErrors'});
    // Without an answer it knows nothing, and offers nothing that changes the root.
    await page.route('**/api/root', route => route.abort());
    await page.reload();
    await page.locator('body[data-ready]').waitFor();
    await off('#tool-play'); await off('#tool-new');
    assert.equal(await page.locator('#install-package').isDisabled(), true);
    assert.deepEqual(errors, []);
    await context.close();
  }
} finally { await browser.close(); }
console.log('Root controls passed in browser/Wasm and native workspace modes');
