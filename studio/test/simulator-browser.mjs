// The example plays with one click from the Editor, in the admin's own page: its dots walk, time can be sped up, stopped and
// stepped, a player can be taken over, and the god view and the root view switch (docs/app.md). STUDIO_URL is Studio; SHOTS, if
// set, a folder for screenshots.
import assert from "node:assert/strict";
import { command } from "./menu.mjs";
import { readFile } from "node:fs/promises";
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
const page = await browser.newPage({ viewport: { width: 1440, height: 900 }, colorScheme: "light" });
const errors = [];
page.on("pageerror", error => errors.push(error.message));
page.on("dialog", dialog => dialog.accept());
const shot = name => process.env.SHOTS ? page.screenshot({ path: `${process.env.SHOTS}/${name}.png` }) : null;

try {
  // With no simulated devices yet, the app opens in Prepare, which says how to make them.
  await page.goto(process.env.STUDIO_URL || "http://127.0.0.1:5187");
  await page.locator("#stage-empty").waitFor();
  assert.equal(await page.locator("#mode-prepare").getAttribute("aria-checked"), "true");
  assert.equal(await page.locator("#main").isVisible(), false);
  await page.locator("#mode-editor").click();
  await page.locator("#files [role=treeitem]").first().waitFor();
  await shot("1-studio");
  await page.locator("#play").click();
  const game = page.frameLocator("#played:not([data-old])"), dot = name => game.locator(`#map-field .dot[aria-label^="${name}"]`);
  await dot("Ann").waitFor({ timeout: 90000 });
  await game.locator("#bar.running").waitFor();
  assert.equal(await page.locator("#mode-play").getAttribute("aria-checked"), "true");
  assert.equal(await page.locator("#main").isVisible(), false);
  await page.waitForTimeout(3000);
  await shot("2-running");
  // The page draws its dots anew every second, so one is measured in a single step.
  const at = name => page.evaluate(name => {
    const box = document.querySelector("#played").contentDocument.querySelector(`#map-field .dot[aria-label^="${name}"]`).getBoundingClientRect();
    return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
  }, name);
  const until = async (holds, what) => {
    for (const end = Date.now() + 40000; !holds(await at("Ann")); await page.waitForTimeout(200))
      assert.ok(Date.now() < end, what);
  };
  const before = await at("Ann");
  await until(now => Math.hypot(now.x - before.x, now.y - before.y) > 5, "players walk");

  for (let i = 0; i < 3; ++i) await game.locator("#tool-speed").click();
  assert.equal(await game.locator("#tool-speed").innerText(), "10×");
  await page.waitForFunction(() => document.querySelector("#played").contentDocument.querySelector("#simulated-time").textContent >= "1:20", {}, { timeout: 30000 });
  await shot("3-later");

  // In the root view, the players are not on the map: the root knows of no place for them. The god view shows them again.
  assert.equal(await game.locator("#tool-view").getAttribute("aria-pressed"), "true");
  await game.locator("#tool-view").click();
  await game.locator("#tool-view[aria-pressed=false]").waitFor();
  await page.waitForFunction(() => [...document.querySelector("#played").contentDocument.querySelectorAll('#map-field .dot[aria-label^="Ann"]')]
    .every(dot => !dot.checkVisibility()), {}, { timeout: 10000 });
  await shot("3-root-view");
  await game.locator("#tool-view").click();
  await dot("Ann").waitFor();
  assert.equal(await game.locator("#live-count").innerText().then(text => text.includes("/")), false, "nobody is out of reach");

  // Somebody taken over stands still, walks as they are pulled, and goes on when given back.
  await game.locator("#tool-speed").click({ clickCount: 2, delay: 50 });
  // Another player's dot may lie over hers as they walk; the click is hers all the same.
  await dot("Ann").dispatchEvent("click");
  const box = game.locator(".box.pinned", { hasText: "Ann" });
  // The god view shows a player's own state; only the root renders a screen.
  await box.locator("pre", { hasText: '"charge"' }).first().waitFor();
  assert.equal(await box.locator(".rendered").isVisible(), false);
  // Her semaphore's render is its 12 LEDs, drawn as dots, not as text.
  await box.locator(".leds").waitFor();
  assert.equal(await box.locator(".leds span").count(), 12);
  await box.getByRole("button", { name: "Take this player over" }).click();
  await game.locator(".dot.taken").waitFor();
  await page.waitForTimeout(500);
  // Until taken over she may have walked under her own box.
  const title = await box.locator("header strong").boundingBox();
  const { x, y } = await at("Ann"), target = { x: x + (x < 870 ? 60 : -60), y: y + (y < 470 ? 80 : -80) };
  await page.mouse.move(title.x + 4, title.y + 4); await page.mouse.down(); await page.mouse.move(x < 870 ? 1180 : 330, 80, { steps: 4 }); await page.mouse.up();
  await page.mouse.move(x, y); await page.mouse.down(); await page.mouse.move(target.x, target.y, { steps: 8 }); await page.mouse.up();
  await until(now => Math.abs(now.x - target.x) < 12 && Math.abs(now.y - target.y) < 12, "a pull moves them");
  const pulled = await at("Ann");
  // Either button fires the beam (SW1 and SW2 each have a hold); SW1's is pressed.
  assert.equal(await box.locator(".hold").count(), 2);
  assert.equal(await box.locator(".hold").first().isDisabled(), false);
  const hold = await box.locator(".hold").first().boundingBox();
  await page.mouse.move(hold.x + 10, hold.y + 10); await page.mouse.down();
  await box.locator("pre", { hasText: /"beam": 1|"charge": 0/ }).first().waitFor({ timeout: 8000 });
  await shot("4-taken-over");
  await page.mouse.up();
  await box.getByRole("button", { name: "Let the player play again" }).click();
  await until(now => Math.hypot(now.x - pulled.x, now.y - pulled.y) > 5, "given back, they go on");

  // Pausing asks first, as on real devices.
  await game.locator("#tool-play").click();
  await game.locator(".ask[role=alertdialog]", { hasText: "Pause GhostBuster?" }).getByRole("button", { name: "Pause" }).click();
  await game.locator("#bar.paused").waitFor();
  const stood = await game.locator("#simulated-time").innerText();
  await page.waitForTimeout(1500);
  assert.equal(await game.locator("#simulated-time").innerText(), stood, "paused, time stands");
  await shot("5-paused");
  await game.locator("#tool-step").click();
  await page.waitForTimeout(1500);
  assert.notEqual(await game.locator("#simulated-time").innerText(), stood, "a step is a second");
  await game.locator("#theme").click(); await game.locator("#theme").click(); await game.locator("#language").click();
  await game.locator("#tool-play").click();
  await game.locator(".ask[role=alertdialog]").getByRole("button").first().click();
  await page.waitForTimeout(1500);
  await shot("6-dark-czech");
  // The app's own bar and menus follow the page's language, and go back with it.
  await page.locator("#mode-play span", { hasText: /^Hra$/ }).waitFor();
  await game.locator("#language").click();
  await page.locator("#mode-play span", { hasText: /^Play$/ }).waitFor();
  // The organizer changes a number while it runs: a lower goal turns the artefacts green sooner. The game keeps no win:
  // the organizer judges it by eye.
  if (!await game.locator("#params").isVisible()) await game.locator("#toggle-panel").click();
  const goal = game.locator("[id='param-artefact.goal']");
  await goal.fill("50"); await goal.press("Enter");
  await page.waitForFunction(() => document.querySelector("#played").contentDocument.querySelector("#notice").textContent.includes("50"), {}, { timeout: 20000 });
  await shot("8-values");
  for (let i = 0; i < 4; ++i) await game.locator("#tool-speed").click();
  await page.waitForFunction(() => document.querySelector("#played").contentDocument.querySelector("#simulated-time").textContent >= "5:00", {}, { timeout: 150000 });
  await page.waitForTimeout(1500);
  await shot("9-later");
  await game.locator("#tool-new").click();
  await page.waitForFunction(() => document.querySelector("#played").contentDocument?.querySelector("#simulated-time")?.textContent === "0:02", {}, { timeout: 30000 });
  // Back to the Editor; the simulated game stays where it is until the next one replaces it.
  const back = async () => {
    await page.locator("#mode-editor").click(); await page.locator("#files").waitFor();
    assert.equal(await page.locator("#stage").isVisible(), false);
    await page.evaluate(() => { const frame = document.querySelector("#played"); if (frame) frame.dataset.old = ""; });
  };
  await back();
  await page.waitForTimeout(500);
  await shot("7-back-in-studio");

  // Mistakes are said in words, with their line, and are gone when mended.
  const exported = async () => {
    const download = page.waitForEvent("download");
    await command(page, "File", "Export project file");
    return JSON.parse(await readFile(await (await download).path(), "utf8"));
  };
  const project = await exported();
  const play = async (name, change, again) => {
    const its = structuredClone(project);
    its.name = name;
    for (const [file, from, to] of change) {
      assert.ok(its.files[file].includes(from), from);
      its.files[file] = its.files[file].replace(from, to);
    }
    await page.locator("#import-project").setInputFiles({ name: "x.json", mimeType: "application/json", buffer: Buffer.from(JSON.stringify(its)) });
    await page.waitForFunction(name => document.querySelector("#project-name").textContent === name && !document.querySelector("#play").disabled, name);
    await page.locator("#play").click();
  };
  const line = (file, text) => project.files[file].split("\n").findIndex(line => line.includes(text)) + 1;
  await play("Misspelt", [["players.ts", "player.state.charge", "player.state.chrage"], ["players.ts", 'hold("sw1")', 'hold("trigger")'],
    ["scenario.json", '"className": "ghost"', '"className": "gost"'], ["scenario.json", '"chargeRate"', '"chrgeRate"'], ["scenario.json", '"Ben"', '"Ann"']]);
  const problems = page.locator("#build-problems button");
  await page.waitForFunction(() => document.querySelectorAll("#build-problems button").length === 5, {}, { timeout: 90000 });
  const said = (await problems.allInnerTexts()).join("\n");
  await shot("10-mistakes");

  for (const [file, text, words] of [["players.ts", "player.state.charge", "Did you mean 'charge'?"], ["players.ts", 'hold("sw1")', '"trigger"'],
    ["scenario.json", '"ghost"', 'no class "gost"; it has'], ["scenario.json", '"chargeRate"', 'no value "chrgeRate"'], ["scenario.json", '"Ben"', 'Two devices are called "Ann"']])
    assert.ok(said.split("ERROR · ").some(one => one.includes(`${file}:${line(file, text)}:`) && one.includes(words)), said);

  await play("Throws", [["players.ts", "const next =", "(undefined as any).x; const next ="]]);
  const notice = game.locator("#notice");
  await game.locator("#bar.running").waitFor({ timeout: 90000 });
  assert.equal(await page.locator("#build-problems button").count(), 0);
  await page.waitForFunction(() => document.querySelector("#played").contentDocument.querySelector("#notice").textContent.includes("players.ts"), {}, { timeout: 60000 });
  assert.match(await notice.innerText(), new RegExp(`players\\.ts, line ${line("players.ts", "const next =")}: Cannot read`));
  await back();
  await play("Endless", [["players.ts", "const next =", "while (Date.now()); const next ="]]);
  await game.locator("#bar.running").waitFor({ timeout: 90000 });
  await page.waitForFunction(() => document.querySelector("#played").contentDocument.querySelector("#notice").textContent.includes("without an end"), {}, { timeout: 60000 });
  await shot("11-endless");
  await back();
  assert.deepEqual(errors, []);
  console.log("The simulated game works in the browser");
} finally {
  await browser.close();
}
