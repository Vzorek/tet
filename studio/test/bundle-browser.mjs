// Bundles on simulated devices (docs/app.md#bundles): Prepare exports the simulation's game with its setups, the package read back from
// the simulated root and the places of the scenario's fixed devices from its notes; its setup rows keep each device's class. Opened,
// after a question, a bundle plays its own game on simulated devices made of its setup, and exported again it says the same, also where
// the setup gives the game numbers and lists of names. The game's own setups stand beside the scenario's in Prepare, go with the bundle,
// and can be made ready. A bundle over 4 MiB says so. STUDIO_URL is Studio.
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { command } from "./menu.mjs";
const { readBundle, writeBundle } = await import("../../admin/web/setups.js");
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
const page = await browser.newPage({ viewport: { width: 1440, height: 900 }, acceptDownloads: true });
const errors = [];
page.on("pageerror", error => errors.push(error.message));
page.on("dialog", dialog => dialog.accept());
const game = page.frameLocator("#played:not([data-old])");
const exportAll = async name => {
  await game.locator("#setup-list").getByRole("button", { name: new RegExp("^More: .*" + name) }).first().click();
  const [file] = await Promise.all([page.waitForEvent("download"),
    game.locator(".menu").getByRole("button", { name: "Export bundle: the game and all its setups", exact: true }).click()]);
  return readBundle(await readFile(await file.path(), "utf8"));
};
const editor = async () => {
  await page.locator("#mode-editor").click();
  await page.locator("#files [role=treeitem]").first().waitFor();
};

try {
  await page.goto(process.env.STUDIO_URL || "http://127.0.0.1:5187");
  await editor();
  await page.locator("#play").click();
  await game.locator("#bar.running").waitFor({ timeout: 90000 });
  await page.locator("#mode-prepare").click();
  const exported = await exportAll("Scenario");
  const [own] = exported.setups;
  assert.equal(exported.setups.length, 1);
  assert.ok(own.ready && own.places.length > 0 && own.maps.some(map => map.name === "Playing field"), JSON.stringify(own));
  assert.match(own.devices, /^0200000000[0-9a-f]{2} (charger|artefact) /m, "a row says its device's class");

  // Opened in a fresh page, before any game runs, after a question it plays at once, on the devices of its setup.
  const copy = { ...own, number: 12, name: "Ghost copy", places: own.places.slice(0, 1) };
  await page.reload();
  await editor();
  assert.equal(await page.locator("#played").count(), 0);
  const asked = [];
  page.removeAllListeners("dialog");
  page.on("dialog", dialog => { asked.push(dialog.message()); dialog.accept(); });
  await page.locator("#open-bundle-file").setInputFiles({ name: "ghostbuster.tet-bundle", mimeType: "application/json",
    buffer: Buffer.from(writeBundle({ game: exported.game, setups: [own, copy] })) });
  await game.locator("#bar", { hasText: "Scenario" }).filter({ hasText: " is ready" }).waitFor({ timeout: 120000 });
  assert.match(asked[0] ?? "", /^Play the game of this bundle, ghostbuster, on simulated devices/);
  assert.equal(await page.locator("#mode-prepare").getAttribute("aria-checked"), "true");
  await game.locator("#setup-list .row", { hasText: "12 · Ghost copy" }).waitFor();
  // Each device of its setup plays its class.
  await game.locator("#live-devices .group", { hasText: "charger · 3" }).waitFor();
  const again = await exportAll("Ghost copy");
  assert.deepEqual([Buffer.from(again.game), again.setups.find(setup => setup.number === 12)], [Buffer.from(exported.game), copy]);

  // A setup that gives the game values: the routing game's numbers and its list of routers, Flag race's team names.
  // Each has a setup of its own too.
  for (const [example, name, given, group, its] of [["Routing game", "Routing game", /(^| )round=30( |$).*routers=A,B,C|routers=A,B,C.*round=30/, "factory · 1", "Short chain"],
    ["Flag race", "Flag race", /(^| )teamNames=1,2( |$)/, "player · 3", "Foxes and owls"]]) {
    await page.reload();
    await editor();
    await command(page, "File", "Open example", example);
    await page.waitForFunction(title => document.querySelector("#project-name").textContent === title, name);
    await page.locator("#play").click();
    await game.locator("#bar.running").waitFor({ timeout: 120000 });
    await page.locator("#mode-prepare").click();
    const rows = async () => (await game.locator("#setup-list .row strong").allInnerTexts()).filter(Boolean);
    assert.deepEqual(await rows(), ["2 · Scenario", "1 · " + its]);
    const valued = await exportAll("Scenario");
    assert.deepEqual(valued.setups.map((setup) => [setup.name, !!setup.ready]), [["Scenario", true], [its, false]]);
    assert.match(valued.setups[0].values, given);
    await page.reload();
    await editor();
    await page.locator("#open-bundle-file").setInputFiles({ name: "valued.tet-bundle", mimeType: "application/json",
      buffer: Buffer.from(writeBundle(valued)) });
    await game.locator("#bar", { hasText: " is ready" }).waitFor({ timeout: 120000 });
    await game.locator("#live-devices .group", { hasText: group }).waitFor();
    assert.deepEqual(await rows(), ["2 · Scenario", "1 · " + its]);
    const same = await exportAll("Scenario");
    assert.deepEqual(same.setups[1], valued.setups[1]);
    assert.deepEqual([same.setups[0].values.split(" ").sort(), same.setups[0].devices], [valued.setups[0].values.split(" ").sort(), valued.setups[0].devices]);
    // Its own setup, made ready by hand in place of the scenario's, which was not played.
    await game.locator("#setup-list .row", { hasText: its }).getByRole("button", { name: "Make ready", exact: true }).click();
    await game.locator(".ask[role=alertdialog]").getByRole("button", { name: "Replace", exact: true }).click();
    await game.locator("#bar", { hasText: its }).filter({ hasText: " is ready" }).waitFor({ timeout: 60000 });
  }

  // Larger than a bundle may be: it says so.
  await editor();
  await page.locator("#open-bundle-file").setInputFiles({ name: "big.tet-bundle", mimeType: "application/json", buffer: Buffer.alloc((4 << 20) + 1, 32) });
  await page.locator("#status", { hasText: "This bundle is too large: a bundle is at most 4 MiB." }).waitFor();
  assert.deepEqual(errors, []);
  console.log("Bundles on simulated devices passed");
} finally {
  await browser.close();
}
