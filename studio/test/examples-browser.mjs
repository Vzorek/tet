// The Snake example, from Studio's examples to what the admin page takes: its button opens ts/games/snake, Build game
// builds it, and Export package downloads snake.tet, the bytes of `tet build ts/games/snake`, and its setup.
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { studioModules, tetBuild } from "./game-builds.mjs";
const { chromium } = await import(
  process.env.PLAYWRIGHT_MODULE || "playwright"
);
const modules = await studioModules();
const cli = await tetBuild(
  modules,
  fileURLToPath(new URL("../../ts/games/snake/", import.meta.url)),
);
await modules.close();
const browser = await chromium.launch({
  headless: true,
  executablePath: process.env.CHROMIUM_PATH,
});
const page = await browser.newPage({ acceptDownloads: true });
const errors = [];
page.on("pageerror", (e) => errors.push(e.message));
try {
  await page.goto(process.env.STUDIO_URL || "http://127.0.0.1:5187");
  await page.locator("#files [role=treeitem]").first().waitFor();
  const buttons = page.locator("#examples button");
  assert.deepEqual(
    await buttons.evaluateAll((all) => all.map((b) => b.getAttribute("aria-label"))),
    ["GhostBuster", "Snake", "Discovery trail"],
  );
  await page.getByRole("button", { name: "Snake", exact: true }).click();
  await page.waitForFunction(
    () => document.querySelector("#project-name").textContent === "Snake",
  );
  await page
    .locator("#files")
    .getByRole("treeitem", { name: "setup.ts", exact: true })
    .waitFor();
  await page.locator("#build").click();
  await page.waitForFunction(
    () => !document.querySelector("#export-package").disabled,
    {},
    { timeout: 180000 },
  );
  const downloads = [];
  page.on("download", (d) => downloads.push(d));
  await page.locator("#export-package").click();
  for (let tries = 0; downloads.length < 2 && tries < 100; tries++)
    await page.waitForTimeout(100);
  const files = Object.fromEntries(
    await Promise.all(
      downloads.map(async (d) => [d.suggestedFilename(), await readFile(await d.path())]),
    ),
  );
  assert.deepEqual(Object.keys(files).sort(), ["snake-setup-1.json", "snake.tet"]);
  assert.deepEqual(files["snake.tet"], Buffer.from(cli.packageBytes));
  const { file: _, ...setup } = cli.setups[0];
  assert.deepEqual(JSON.parse(files["snake-setup-1.json"].toString()), setup);
  assert.deepEqual(errors, []);
  console.log(
    "Examples: Snake opens from its button, and exports the package of tet build and its setup",
  );
} catch (e) {
  console.error(await page.locator("#diagnostics").innerText().catch(() => ""));
  throw e;
} finally {
  await browser.close();
}
