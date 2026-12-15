import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
const packageBytes = Buffer.from((await readFile(new URL('../../test/fixtures/package-golden.hex', import.meta.url), 'utf8')).trim(), 'hex');
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || 'playwright');
const browser = await chromium.launch({headless:true, executablePath:process.env.CHROMIUM_PATH});
try {
  for (const mode of ['browser','service']) {
    const context = await browser.newContext();
    const page = await context.newPage();
    const errors = []; page.on('pageerror', e => errors.push(e.message));
    page.on('dialog', dialog => dialog.accept());
    await page.goto(process.env.ADMIN_URL + (mode === 'browser' ? '/?mode=browser' : '/') + '#prepare');
    await page.locator('body[data-ready]').waitFor();
    const more = async (name, item) => { await page.locator('#setup-list').getByRole('button', {name:new RegExp('^More: .*' + name)}).first().click(); await page.locator('.menu').getByRole('button', {name:item,exact:true}).click(); };
    const runs = () => page.locator('#setup-list small').evaluateAll(all => all.reduce((sum, item) => sum + Number(/(\d+) sessions?$/.exec(item.textContent)?.[1] ?? 0), 0));
    // It opens on the map, with nothing over it.
    assert.equal(await page.locator('#setup-form').isVisible(), false);
    await page.locator('#new-setup').click();
    await page.locator('#setup-form [name=name]').fill('Root test');
    await page.locator('#setup-form [name=game]').fill('test');
    await page.getByRole('button', {name:'Save setup',exact:true}).click();
    await page.locator('#notice', {hasText:/^Saved/}).waitFor();
    await more('Root test', 'Under another name');
    await page.locator('#session-form [name=name]').fill('Frozen round');
    const off = async id => assert.equal(await page.locator(id).getAttribute('aria-disabled'), 'true', id);
    const agree = () => page.locator('.ask button').first().click();
    await page.locator('#tool-connect.on').waitFor(); // Connected by itself, as the page opened.
    // Making it ready takes the setup, goes to the map and puts it on the root, as far as that goes: the root does not have the game.
    await page.locator('#session-form [type=submit]').click();
    if (mode === 'service') await agree(); // The root holds the first mode's run.
    await page.getByText(/does not have the game “test”/).first().waitFor();
    await page.locator('#switch a:not([aria-current])').click();
    await page.locator('#tool-ready.bad[title*="does not have the game “test”"]').waitFor();

    await page.locator('#switch a:not([aria-current])').click();
    // A 'G' kind byte and one byte, too short even for its format version: refused as malformed.
    await page.locator('#package-file').setInputFiles({name:'invalid.tet', mimeType:'application/octet-stream', buffer:Buffer.from([71,3])});
    await page.getByText(/truncated Tet data/).waitFor();
    assert.equal(await page.locator('#install-package').isDisabled(), true);
    await page.locator('#package-file').setInputFiles({name:'golden.tet', mimeType:'application/octet-stream', buffer:packageBytes});
    await page.locator('#package').waitFor();
    assert.match(await page.locator('#package-name').innerText(), /golden, revision 7/);
    assert.match(await page.locator('#package-detail').textContent(), /Tet format \d+/);
    await page.locator('#install-package').click(); await agree();
    await page.getByText('Game installed.').waitFor();
    // A game on the root is made ready by one click, with a setup of its own that holds no values.
    await page.locator('#game-catalog').getByRole('button', {name:/golden/}).click();
    // In the second mode the root holds the first one's run.
    if (mode === 'service') await page.locator('.ask', {hasText:'All its progress is lost.'}).getByRole('button', {name:'Replace'}).click();
    await page.getByText(/^Ready: golden/).waitFor();
    assert.match(await page.locator('#setup-list').innerText(), /golden, revision 7/);
    await more('golden', 'Under another name');
    await page.locator('#session-form [name=name]').fill('Golden round');
    await page.locator('#session-form [type=submit]').click(); await agree();
    await page.locator('#bar-game', {hasText:'Golden round is ready'}).waitFor();
    await page.getByText(/^Ready: golden/).waitFor();
    await page.locator('#switch .next').click();
    await page.locator('#bar.paused #bar-run', {hasText:'Ready'}).waitFor();
    assert.equal(await page.locator('#root-draft option:checked').innerText(), 'Golden round');
    // A value changed before the start leaves it ready, also for a browser that knows nothing of that change.
    if (!await page.locator('#panel').isVisible()) await page.locator('#toggle-panel').click();
    // Not while the page is busy, when no field takes a key.
    for (let i = 0; i < 20 && !await page.locator('#notice', {hasText:'hit: 100 → 100.'}).count(); ++i) { const first = page.locator('#param-list form', {hasText:'1 to 1000'}).locator('input'); await first.fill('100'); await first.press('Enter'); await page.waitForTimeout(1000); }
    await page.locator('#notice', {hasText:'hit: 100 → 100.'}).waitFor();
    await page.evaluate(() => { for (const key of ['bricks-unplayed', 'bricks-devices']) localStorage.removeItem(key); });
    await page.reload(); await page.locator('body[data-ready]').waitFor();
    await page.locator('#bar.paused #bar-run', {hasText:'Ready'}).waitFor();
    await off('#tool-new');
    // Provisioning, from the pause and back to it, each after a question; no start meanwhile.
    await page.locator('#tool-provision').click();
    await page.locator('.ask', {hasText:'Prepare cards and devices of Golden round?'}).waitFor(); await agree();
    await page.locator('#bar.provisioning #bar-run', {hasText:'Provisioning'}).waitFor(); await off('#tool-play');
    await page.locator('#tool-provision').click();
    await page.locator('.ask', {hasText:'End provisioning of Golden round?'}).waitFor(); await agree();
    await page.locator('#bar.paused #bar-run', {hasText:'Ready'}).waitFor();
    await page.locator('#toggle-panel').click();
    // It asks in a popover: Escape leaves the game as it is, Enter agrees.
    await page.locator('#tool-play').click();
    await page.locator('.ask', {hasText:'Start Golden round?'}).waitFor();
    await page.keyboard.press('Escape');
    await page.locator('.ask').waitFor({state:'detached'});
    await page.locator('#tool-play').press('p'); await page.keyboard.press('Enter');
    await page.locator('#bar.running').waitFor();
    // The game's values are in the panel, also while it runs: one is set at once, and back by Undo.
    await page.locator('#toggle-panel').click();
    // The game's schedule, in Play (docs/admin.md#schedule): its steps with when and their state, and the game's time left in the bar.
    const steps = page.locator('#schedule-list .row');
    await page.locator('#schedule-list .row.step.prepared.next', {hasText:'1. Pause'}).waitFor();
    assert.deepEqual(await steps.locator('strong').allInnerTexts(), ['1. Pause', '2. Start', '3. Pause']);
    assert.match(await steps.nth(0).locator('small').innerText(), /^10:00 of play · in (9:5\d|10:00) · \d\d:\d\d/);
    assert.equal(await steps.nth(1).locator('small').innerText(), '1:00 after the step before');
    assert.match(await page.locator('#bar-left').innerText(), /^(9:5\d|10:00)$/);
    // The next step now, after a question: the game pauses at once.
    await page.locator('#schedule-next').click();
    await page.locator('.ask', {hasText:'Do the next step of Golden round now: 1. Pause?'}).waitFor(); await agree();
    await page.locator('#bar.paused').waitFor();
    await page.locator('#schedule-list .row.step.done', {hasText:'1. Pause'}).waitFor();
    await page.locator('#bar-left').waitFor({state:'hidden'});
    // A start in a minute, from the picker, after a question: scheduled, and the game stays paused till then.
    await page.locator('#schedule-later').click();
    await page.locator('#later-minutes').fill('1');
    await page.locator('#later-start').click();
    await page.locator('.ask', {hasText:'Start Golden round in 1 minute?'}).waitFor(); await agree();
    await page.locator('#notice', {hasText:'Starts in 1 minute.'}).waitFor();
    const hand = page.locator('#schedule-list .row.hand', {hasText:'Start'});
    await hand.waitFor();
    assert.match(await hand.locator('small').innerText(), /^Scheduled by hand · in (0:5\d|1:00) · \d\d:\d\d/);
    assert.equal(await page.locator('#bar.paused').count(), 1);
    // With a start scheduled, the bar counts game time to step 3's pause, which stands still while paused; step 3 counts
    // down by the session's clock, so it is ahead of the bar by the minute the game stays paused before the start.
    const seconds = text => text.split(':').reduce((a, b) => a * 60 + Number(b), 0);
    const leftThen = await page.locator('#bar-left').innerText();
    await page.waitForTimeout(2500);
    assert.equal(await page.locator('#bar-left').innerText(), leftThen);
    const step3 = seconds((await steps.nth(2).locator('small').innerText()).match(/in ([\d:]+)/)[1]);
    assert.ok(Math.abs(step3 - seconds(leftThen) - 60) <= 4, `step 3 in ${step3} s, the bar ${leftThen}`);
    if (process.env.SCREENSHOT && mode === 'service') await page.screenshot({path:process.env.SCREENSHOT});
    // A step skipped, and the start called off, each after a question.
    await steps.nth(1).getByRole('button', {name:'Skip this step'}).click();
    await page.locator('.ask', {hasText:'Skip 2. Start? It counts as done, without being done.'}).waitFor(); await agree();
    await page.locator('#schedule-list .row.step.skipped', {hasText:'2. Start'}).waitFor();
    await hand.getByRole('button', {name:'Call this off'}).click();
    await page.locator('.ask', {hasText:/^Call off the start at/}).waitFor(); await agree();
    await page.locator('#notice', {hasText:'Called off.'}).waitFor();
    await hand.waitFor({state:'detached'});
    await page.locator('#tool-play').click(); await agree();
    await page.locator('#bar.running').waitFor();
    const hit = page.locator('#param-list form', {hasText:'1 to 1000'}).locator('input');
    const setTo = async (key, value) => { assert.match(await page.locator('#param-list form', {hasText:'team'}).innerText(), /rest/); await hit.fill(value); await hit.press(key); };
    await setTo('Enter', '250');
    await page.locator('#notice', {hasText:'hit: 100 → 250.'}).waitFor();
    assert.equal(await hit.inputValue(), '250');
    await page.locator('#notice-undo').click();
    await page.locator('#notice', {hasText:'hit: 250 → 100.'}).waitFor();
    assert.equal(await hit.inputValue(), '100');
    await setTo('Enter', '2000'); // Past its limit: it stays here.
    await page.waitForTimeout(300);
    assert.equal(await hit.evaluate(item => item.validity.rangeOverflow), true);
    await page.locator('#bar.running').waitFor();
    // So are the values that devices share: Undo adds what it took, as play goes on.
    const hp = page.locator('#param-list form', {hasText:'value 0'}).locator('input');
    for (const [act, said] of [[async () => { await hp.fill('40'); await hp.press('Enter'); }, '0 → 40.'], [() => page.locator('#notice-undo').click(), '40 → 0.']]) { await act(); await page.locator('#notice', {hasText:'value 0: ' + said}).waitFor(); }
    // Not once somebody else has set one.
    await hp.fill('30'); await hp.press('Enter'); await page.locator('#notice', {hasText:'value 0: 0 → 30.'}).waitFor(); await page.locator('#notice-undo').waitFor();
    await page.evaluate(async () => {
      const ask = async fields => (await fetch('/api/root', { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded', 'X-Bricks-Admin': '1' }, body: new URLSearchParams(fields) })).json();
      const { observed, shared } = await ask({ op: 'shared' }), { mac, session, running } = observed;
      await ask({ op: 'share', mac, session, running, change: 'set', value: '0', amount: '0', after: shared.change });
    });
    await page.locator('#notice-undo').waitFor({state:'hidden'});
    // A number being typed stays, with the keyboard, as other values come and go.
    let hold = true;
    await page.route('**/api/root', async route => { while (hold && /op=shared/.test(route.request().postData())) await page.waitForTimeout(100); await route.continue().catch(() => {}); });
    await page.reload(); await page.locator('body[data-ready]').waitFor();
    if (!await page.locator('#panel').isVisible()) await page.locator('#toggle-panel').click();
    await hit.click(); await hit.fill('321'); hold = false; await hp.waitFor();
    assert.deepEqual([await hit.inputValue(), await hit.evaluate(item => item === document.activeElement)], ['321', true]);
    await page.unrouteAll({behavior:'ignoreErrors'}); await hit.press('Escape'); assert.equal(await hit.inputValue(), '100');
    // The bell counts what there is to decide, not what settles itself; each takes its answer, and what is fixed can be taken back.
    if (mode === 'browser') {
      const bell = page.locator('#bar-bell.high', {hasText:'2'}), listed = page.locator('#conflict-list .conflict');
      await bell.waitFor(); await page.locator('#toggle-panel').click(); await bell.click();
      const small = await listed.locator('small').allInnerTexts(), what = /^\d+ s ago · value 0: needed at least 1 then, is 0 now( · |$)/;
      assert.equal(small[0], ''); for (const text of small.slice(1)) assert.match(text, what);
      assert.deepEqual(await listed.evaluateAll(rows => rows.map(row => row.innerText.match(/^(Fix|Keep)$/gm)?.length ?? 0)), [2, 2, 1, 2, 2]); // All alike; serious, twice in a moment; small, without a fix; two that settle themselves, of one moment.
      assert.match(small[1], /Fix: the game’s own remedy for “event 3”/);
      // What is kept waits for half a minute, here less, before it is sent; until then it can be undone in its place, where nothing moves.
      const sent = []; page.on('request', r => /op=conflict/.test(r.postData() ?? '') && sent.push(new URLSearchParams(r.postData()).get('answer')));
      const places = () => listed.evaluateAll(rows => rows.map(row => row.getBoundingClientRect().top)), stood = await places();
      await listed.nth(2).getByRole('button', {name:'Leave it as it is'}).click();
      await page.locator('#bar-bell.high', {hasText:'1'}).waitFor();
      await page.waitForTimeout(900); await listed.nth(2).getByRole('button', {name:'Undo'}).click();
      await bell.waitFor(); assert.deepEqual(sent, []);
      await listed.nth(1).getByRole('button', {name:'Put the game’s fix'}).dblclick();
      await page.locator('#bar-bell.low', {hasText:'1'}).waitFor();
      await page.waitForTimeout(1000); assert.deepEqual([sent, (await places()).map(Math.round)], [['apply'], stood.map(Math.round)]);
      await page.evaluate(() => { const later = setTimeout; window.setTimeout = (act, ms, ...rest) => later(act, ms === 30000 ? 1500 : ms, ...rest); });
      await listed.nth(2).getByRole('button', {name:'Leave it as it is'}).click();
      await page.locator('#bar-bell').waitFor({state:'hidden'}); assert.deepEqual(sent, ['apply']);
      for (let i = 0; sent.length < 2 && i < 50; ++i) await page.waitForTimeout(200);
      assert.deepEqual(sent, ['apply', 'dismiss']);
      // Elsewhere the mouse lets them settle: what is fixed is folded, and can be taken back.
      await page.locator('#board').hover(); await page.locator('#conflict-fixed summary', {hasText:'2'}).click();
      await page.locator('#conflict-fixed').getByRole('button', {name:'Take the fix back'}).last().click();
      for (let i = 0; sent.length < 3 && i < 50; ++i) await page.waitForTimeout(200);
      await page.locator('#board').hover(); await page.locator('#conflict-fixed summary', {hasText:'1'}).waitFor();
      // What the root warns of rings it too, until the root says so no more.
      let warning = 'the timeline is full: 2 timeline events refused; the game goes on; invariant "hp" does not hold';
      await page.route('**/api/root', async route => {
        const response = await route.fetch(), body = await response.json();
        if (body.observed) body.observed.warning = warning;
        await route.fulfill({response, json:body}).catch(() => {});
      });
      await page.locator('#bar-bell.high', {hasText:'2'}).click();
      assert.deepEqual(await page.locator('#warning-list .row').allInnerTexts(), ['Too many messages to everyone\nNot sent: 2. The rest of the game works.',
        'Something in the game is not as it should be\nhp. The game goes on. Its designer knows what it means.']);
      warning = '';
      await page.locator('#bar-bell').waitFor({state:'hidden'}); assert.equal(await page.locator('#warnings').isVisible(), false);
      await page.unrouteAll({behavior:'ignoreErrors'});
    }
    await page.locator('#toggle-panel').click();
    // Setting up the next game leaves the running one alone, up to pressing Make ready.
    await page.locator('#switch a:not([aria-current])').click();
    await page.locator('#bar.setting', {hasText:/Golden round is running/}).waitFor();
    await page.locator('#setup-list').getByRole('button', {name:'Make ready',exact:true}).first().click();
    await page.locator('#notice', {hasText:/Prepared\. Golden round goes on/}).waitFor();
    for (const id of ['#tool-ready', '#tool-new']) await off(id);
    // Pausing works from here too, and asks; starting does not.
    await page.locator('#tool-play').click(); await agree();
    await page.locator('#bar-game', {hasText:'Golden round is paused'}).waitFor(); await off('#tool-play');
    await page.locator('#switch a:not([aria-current])').click(); await page.locator('#tool-play').click(); await agree(); await page.locator('#bar.running').waitFor();
    await page.locator('#switch a:not([aria-current])').click(); await page.locator('#bar.setting').waitFor();
    await page.locator('#switch a:not([aria-current])').click();
    await page.locator('#bar.running', {hasText:'Running'}).waitFor();
    assert.equal(await page.locator('#install-package').isDisabled(), true);
    await off('#tool-ready'); await off('#tool-new');
    await page.locator('#tool-play').click(); await agree();
    await page.locator('#bar.paused #bar-run', {hasText:'Paused'}).waitFor();
    // Cancelling makes, chooses and sends nothing. What was prepared and not played can be deleted.
    const sends = []; page.on('request', r => /api.root/.test(r.url()) && !/op=(status|live|labels|catalog|devices|params|shared)/.test(r.postData()) && sends.push(r.postData()));
    const prepared = () => page.locator('#root-draft option').allInnerTexts(), were = await prepared(), was = await page.locator('#root-draft').inputValue();
    await page.locator('#switch a:not([aria-current])').click();
    await more('Root test', 'Under another name');
    await page.locator('#session-form [name=name]').fill('Cancelled round');
    for (const press of [() => page.locator('#session-form [type=submit]').click(), () => more('Root test', 'Make ready again')]) {
      await press();
      await page.locator('.ask', {hasText:'All its progress is lost.'}).getByRole('button', {name:'Cancel'}).click();
      assert.deepEqual(await prepared(), were); assert.equal(await page.locator('#root-draft').inputValue(), was);
    }
    assert.deepEqual(sends, []);
    await more('Root test', 'Delete'); await agree();
    await page.locator('#notice', {hasText:/^Saved/}).waitFor();
    assert.equal((await prepared()).length, were.length - 1);
    assert.equal(await page.locator('#root-draft').inputValue(), was);
    await page.locator('#switch a:not([aria-current])').click();
    // The root changes behind the page: the guard refuses each try of Start, nothing is started, and connecting again goes on.
    let starts = 0;
    await page.route('**/api/root', async route => {
      const body = new URLSearchParams(route.request().postData());
      if (body.get('op') !== 'start') return route.continue();
      ++starts;
      body.set('session', '00000999');
      await route.continue({postData: body.toString()});
    });
    await page.locator('#tool-play').click(); await agree();
    await page.getByText(/The root changed since the page last read it, so nothing was sent/).waitFor();
    // Start is sent again while the session is the same (docs/admin-internals.md), 10 more times at most.
    await page.waitForFunction(() => !document.querySelector('#bar-run')?.closest('#bar')?.classList.contains('running'));
    for (const end = Date.now() + 30000; starts < 11; await page.waitForTimeout(200)) assert.ok(Date.now() < end, `${starts} tries of Start`);
    await page.waitForTimeout(1000);
    assert.equal(starts, 11);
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
    await page.getByText('The session is on the root but could not be saved here.', {exact:false}).first().waitFor();
    await page.reload(); await page.locator('body[data-ready]').waitFor();
    await page.goto(page.url().replace('#prepare', '#map'));
    await page.locator('#toggle-panel').click();
    await page.locator('#technical > summary').click(); await page.locator('#recover summary').click();
    await page.locator('#read-session').click();
    await page.getByText('Session read.', {exact:true}).waitFor();
    await page.locator('#save-association').click();
    await page.getByText('Linked.', {exact:true}).waitFor();
    await page.reload();
    await page.locator('body[data-ready]').waitFor();
    assert.equal(await runs(), 3);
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
    await page.locator('#switch a:not([aria-current])').click();
    await page.locator('#bar-game', {hasText:'Not connected'}).waitFor();
    down = false;
    await page.locator('#notice', {hasText:/^Connected again\. Golden round is ready/}).waitFor({timeout:40000});
    await page.locator('#switch a:not([aria-current])').click();
    await page.locator('#bar.paused #bar-run', {hasText:'Ready'}).waitFor();
    assert.equal(creates, 1); await off('#tool-ready');
    assert.equal(await runs(), 4);
    await page.unrouteAll({behavior:'ignoreErrors'});
    if (mode === 'service') {
      // Build and run, as the app asks it (docs/app.md#build-and-run). The page in the app has no switch of its own, and opens in Prepare
      // while nothing on the root has begun.
      const app = await context.newPage(); app.on('pageerror', e => errors.push(e.message));
      await app.goto(process.env.ADMIN_URL + '/?app'); await app.locator('body[data-ready]').waitFor();
      assert.equal(new URL(app.url()).hash, '#prepare');
      assert.equal(await app.locator('#switch').isVisible(), false);
      const built = values => ({ artifact: packageBytes.toString('hex'), setups: [{ number: 7, name: 'Golden test', game: 'golden', values, devices: '', cards: '' }] });
      const run = (values = '') => app.evaluate(built => tetPage.run(built), built(values));
      const asking = app.locator('.ask[role=alertdialog]'), tick = asking.locator('input[type=checkbox]');
      // A real game goes only once agreed, each time; cancelled, nothing changes.
      let ran = run();
      await asking.filter({hasText:'Throw away Golden round?'}).waitFor();
      assert.equal(await tick.count(), 0);
      await asking.getByRole('button', {name:'Cancel'}).click();
      assert.equal(await ran, false);
      ran = run();
      await asking.getByRole('button', {name:'Throw away'}).click();
      assert.equal(await ran, true);
      // The game's setup is in the workspace, and its test session runs, in Play.
      await app.locator('#bar.running', {hasText:'Golden test · test'}).waitFor();
      assert.equal(new URL(app.url()).hash, '#map');
      // A test session that was played is thrown away after asking, unless told not to ask again.
      ran = run();
      await asking.filter({hasText:'Throw away the test session?'}).waitFor();
      await tick.check();
      await asking.getByRole('button', {name:'Throw away'}).click();
      assert.equal(await ran, true);
      assert.equal(await run(), true);
      assert.equal(await asking.count(), 0);
      // A setup changed in Prepare is a patch on the game's, marked, kept over a build with the same setup, and dropped when the game's changes.
      const changed = () => app.locator('#setup-list .row', {hasText:'7 · Golden test'}).locator('small.changed');
      await app.locator('#tool-play').click(); await app.locator('.ask button').first().click();
      await app.locator('#bar.paused').waitFor();
      const patch = async () => {
        await app.goto(process.env.ADMIN_URL + '/?app#prepare'); await app.locator('body[data-ready]').waitFor();
        await app.locator('#setup-list').getByRole('button', {name:/^More: .*Golden test/}).first().click();
        await app.locator('.menu').getByRole('button', {name:'Edit setup',exact:true}).click();
        await app.locator('#setup-form [name=info]').fill('hit=5');
        await app.getByRole('button', {name:'Save setup',exact:true}).click();
        await changed().waitFor();
      };
      await patch();
      await app.evaluate(built => tetPage.gameSetups(built.setups), built(''));
      await changed().waitFor();
      await app.evaluate(built => tetPage.gameSetups(built.setups), built('hit=9'));
      await app.locator('#notice', {hasText:'The game’s setup Golden test changed, so what was changed here was dropped.'}).waitFor();
      await changed().waitFor({state:'detached'});
      // And the way back by hand.
      await patch();
      await app.locator('#setup-list .row', {hasText:'7 · Golden test'}).getByRole('button', {name:'Back to the game’s setup'}).click();
      await asking.filter({hasText:'Back to the game’s setup Golden test?'}).getByRole('button', {name:'Back',exact:true}).click();
      await changed().waitFor({state:'detached'});
      // A game that has begun opens in Play.
      await app.goto(process.env.ADMIN_URL + '/?app'); await app.locator('body[data-ready]').waitFor();
      await app.waitForURL(/#map$/);
      // A bundle opens from Prepare's file icon (docs/setups.md#bundles): after a question its game is installed, and its setups come in
      // with what Prepare had changed in them, their map icons and the pictures of their maps; the places of their devices go into the
      // root's notes of each, and each setup that was ready is made ready again, the first of them on the root.
      // And its names table into the workspace, if it has one.
      const { namesTable, readBundle, writeBundle } = await import('../web/setups.js');
      const names = await namesTable(packageBytes, 'class 0 player\nvalue 0 1 score\n');
      const picture = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';
      const bundled = [
        { number: 9, name: 'Golden bundle', game: 'golden', values: '', devices: '', cards: '', prepared: { name: 'Golden bundle here', values: '', devices: '', cards: '' },
          ready: true, icons: '020000000001 star #d32f2f', maps: [{ name: 'Playing field', type: 'image/png', picture }],
          places: [{ device: '020000000001', map: 'Playing field', x: 2500, y: 10000 }] },
        { number: 10, name: 'Golden second', game: 'golden', values: '', devices: '', cards: '', ready: true, maps: [{ name: 'Cellar' }],
          places: [{ device: '020000000002', map: 'Cellar', x: 1, y: 2 }] },
        { number: 11, name: 'Golden idle', game: 'golden', values: '', devices: '', cards: '' },
      ];
      const api = (page, path, fields) => page.evaluate(([path, fields]) => fetch(path, { method: 'POST', headers: { 'Content-Type': 'application/x-www-form-urlencoded', 'X-Bricks-Admin': '1' },
        body: new URLSearchParams(fields) }).then(reply => reply.json()), [path, fields]);
      const places = async (page, setup) => (await api(page, '/api/root', { op: 'places', setup })).places;
      const exportAll = async (page, name) => {
        await page.locator('#setup-list').getByRole('button', { name: new RegExp('^More: .*' + name) }).first().click();
        const [file] = await Promise.all([page.waitForEvent('download'), page.locator('.menu').getByRole('button', { name: 'Export bundle: the game and all its setups', exact: true }).click()]);
        return readBundle(await readFile(await file.path(), 'utf8'));
      };
      await app.goto(process.env.ADMIN_URL + '/?app#prepare'); await app.locator('body[data-ready]').waitFor();
      await app.locator('#package-file').setInputFiles({ name: 'golden.tet-bundle', mimeType: 'application/json', buffer: Buffer.from(writeBundle({ game: packageBytes, setups: bundled, names })) });
      await asking.filter({ hasText: 'Install golden, revision 7, and make Golden bundle here ready?' }).getByRole('button', { name: 'Install', exact: true }).click();
      await app.locator('#notice', { hasText: /^Ready: golden/ }).waitFor();
      await app.locator('#setup-list .row', { hasText: '9 · Golden bundle here' }).locator('small.changed').waitFor();
      const { state } = await api(app, '/api/workspace', { op: 'list' }), setupOf = number => state.setups.find(s => s.number === number);
      assert.deepEqual([9, 10, 11].map(number => state.sessions.filter(s => s.setup.id === setupOf(number).id).length), [1, 1, 0]);
      assert.equal(setupOf(9).icons, bundled[0].icons);
      assert.equal((await api(app, '/api/workspace', { op: 'names', game: names.slice(10, 26) })).artifact, names);
      assert.deepEqual(state.maps.map(m => [m.name, m.image?.type]), [['Playing field', 'image/png']]);
      assert.deepEqual([await places(app, '0009'), await places(app, '000a')], [[{ id: '020000000001', map: 'Playing field', x: 2500, y: 10000 }], [{ id: '020000000002', map: 'Cellar', x: 1, y: 2 }]]);
      // Prepare exports the game with all its setups so, the package read back from the root.
      const exported = await exportAll(app, 'Golden bundle here');
      assert.deepEqual(Buffer.from(exported.game), packageBytes);
      assert.equal(exported.names, names);
      assert.deepEqual(exported.setups.filter(s => s.number >= 9), bundled);
      assert.ok(exported.setups.length > 3 && exported.setups.every(s => s.game === 'golden'));
      // Opened in a fresh workspace, a root's notes without those places, it gives back all of it: exported again, it is the same.
      const { observed } = await api(app, '/api/root', { op: 'status' });
      for (const [setup, device] of [['0009', '020000000001'], ['000a', '020000000002']])
        assert.ok((await api(app, '/api/root', { op: 'place', mac: observed.mac, session: observed.session, running: observed.running, setup, devices: device + '.-' })).acknowledged);
      const fresh = await browser.newContext(), other = await fresh.newPage(); other.on('pageerror', e => errors.push(e.message)); other.on('dialog', dialog => dialog.accept());
      await other.goto(process.env.ADMIN_URL + '/?mode=browser&app#prepare'); await other.locator('body[data-ready]').waitFor();
      assert.deepEqual(await places(other, '0009'), []);
      await other.locator('#package-file').setInputFiles({ name: 'golden.tet-bundle', mimeType: 'application/json', buffer: Buffer.from(writeBundle(exported)) });
      await other.locator('.ask[role=alertdialog]', { hasText: /Install golden, revision 7, and make/ }).getByRole('button', { name: 'Install', exact: true }).click();
      await other.locator('#notice', { hasText: /^Ready: golden/ }).waitFor();
      await other.locator('#setup-list .row', { hasText: '9 · Golden bundle here' }).locator('small.changed').waitFor();
      assert.deepEqual(await places(other, '0009'), [{ id: '020000000001', map: 'Playing field', x: 2500, y: 10000 }]);
      const again = await exportAll(other, 'Golden bundle here');
      assert.deepEqual([Buffer.from(again.game), again.setups, again.names], [packageBytes, exported.setups, names]);
      await fresh.close();
      // Names of another game are refused, before anything changes.
      const strange = writeBundle({ game: packageBytes, names: 'TETNAMES1 ' + 'a'.repeat(64) + '\nclass 0 player\n' });
      await app.locator('#package-file').setInputFiles({ name: 'strange.tet-bundle', mimeType: 'application/json', buffer: Buffer.from(strange) });
      await app.locator('#notice', { hasText: 'The names in this bundle are not of its game' }).waitFor();
      // What is no bundle says so, and changes nothing.
      await app.locator('#package-file').setInputFiles({ name: 'other.tet-bundle', mimeType: 'application/json', buffer: Buffer.from('{"format":"other"}') });
      await app.locator('#notice', { hasText: 'This is not a Tet bundle.' }).waitFor();
      await app.close();
      await page.reload(); await page.locator('body[data-ready]').waitFor();
    }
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
