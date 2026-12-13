// Bundles on simulated devices (docs/app.md#bundles): Prepare exports the simulation's game with its setups, the package read back from
// the simulated root and the places of the scenario's fixed devices from its notes. Opened while no simulation runs, a bundle is kept
// for the project and opens once a game runs, and exported again it says the same. STUDIO_URL is Studio.
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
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
  const exported = await exportAll("GhostBuster");
  const [own] = exported.setups;
  assert.equal(exported.setups.length, 1);
  assert.ok(own.ready && own.places.length > 0 && own.maps.some(map => map.name === "Playing field"), JSON.stringify(own));

  // With another setup, ready too, it is opened anew, before any game runs: the app keeps it until one does.
  const copy = { ...own, number: 12, name: "Ghost copy", places: own.places.slice(0, 1) };
  await page.reload();
  await editor();
  assert.equal(await page.locator("#played").count(), 0);
  await page.locator("#open-bundle-file").setInputFiles({ name: "ghostbuster.tet-bundle", mimeType: "application/json",
    buffer: Buffer.from(writeBundle({ game: exported.game, setups: [own, copy] })) });
  await page.getByText("The bundle opens on the simulated devices once a game runs on them").first().waitFor();
  const kept = () => page.evaluate(() => Object.keys(localStorage).filter(key => key.startsWith("tet-simulated-bundle-")));
  assert.equal((await kept()).length, 1);
  await page.locator("#play").click();
  await game.locator("#notice", { hasText: /^Ready: / }).waitFor({ timeout: 120000 });
  assert.equal(await page.locator("#mode-prepare").getAttribute("aria-checked"), "true");
  await game.locator("#setup-list .row", { hasText: "12 · Ghost copy" }).waitFor();
  assert.deepEqual(await kept(), []);
  const again = await exportAll("Ghost copy");
  assert.deepEqual([Buffer.from(again.game), again.setups.find(setup => setup.number === 12)], [Buffer.from(exported.game), copy]);
  assert.deepEqual(errors, []);
  console.log("Bundles on simulated devices passed");
} finally {
  await browser.close();
}
