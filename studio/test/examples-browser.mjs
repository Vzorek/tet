// The Snake example, from Studio's examples to what the admin page takes: File → Open example → Snake opens
// ts/games/snake, Build builds it, and File → Export package downloads snake.tet, the bytes of
// `tet build ts/games/snake`, its names and its setup. Then every example plays with ▶ as it comes, its scenario as it is: Flag race's
// gives no team names, which the setup that ▶ makes takes as "1" and "2" (docs/tutorial.md#scenariojson).
import { createHash } from "node:crypto";
import assert from "node:assert/strict";
import { command } from "./menu.mjs";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { studioModules, tetBuild } from "./game-builds.mjs";
const { chromium } = await import(
  process.env.PLAYWRIGHT_MODULE || "playwright"
);
const examples = ["GhostBuster", "Routing game", "Flag race", "Chords", "Card trucks", "Snake", "Discovery trail"];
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
  await page.goto(new URL("?open=editor", process.env.STUDIO_URL || "http://127.0.0.1:5187").href);
  await page.locator("#files [role=treeitem]").first().waitFor();
  assert.deepEqual(
    await page
      .locator("#open-example + ul [data-example]")
      .evaluateAll((all) => all.map((b) => b.querySelector(".studio-menu-label").textContent)),
    ["👻 GhostBuster", "🚚 Routing game", "🚩 Flag race", "🎵 Chords", "🃏 Card trucks", "🐍 Snake", "🧭 Discovery trail"],
  );
  await command(page, "File", "Open example", "Snake");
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
  await command(page, "File", "Export package");
  for (let tries = 0; downloads.length < 3 && tries < 100; tries++)
    await page.waitForTimeout(100);
  const files = Object.fromEntries(
    await Promise.all(
      downloads.map(async (d) => [d.suggestedFilename(), await readFile(await d.path())]),
    ),
  );
  assert.deepEqual(Object.keys(files).sort(), ["snake-names.txt", "snake-setup-1.json", "snake.tet"]);
  assert.deepEqual(files["snake.tet"], Buffer.from(cli.packageBytes));
  // The names of its values, of this very package (docs/admin.md#names).
  const digest = createHash("sha256").update(cli.packageBytes).digest("hex");
  assert.ok(files["snake-names.txt"].toString().startsWith(`TETNAMES1 ${digest}\n`));
  const { file: _, ...setup } = cli.setups[0];
  assert.deepEqual(JSON.parse(files["snake-setup-1.json"].toString()), setup);
  assert.deepEqual(errors, []);
  console.log(
    "Examples: Snake opens from File → Open example, and exports the package of tet build, its names and its setup",
  );
  for (const name of examples) {
    const played = await browser.newPage({ viewport: { width: 1440, height: 900 } });
    const failed = [];
    played.on("pageerror", (e) => failed.push(e.message));
    played.on("dialog", (d) => d.accept());
    try {
      await played.goto(new URL("?open=editor", process.env.STUDIO_URL || "http://127.0.0.1:5187").href);
      await played.locator("#files [role=treeitem]").first().waitFor();
      await command(played, "File", "Open example", name);
      await played.waitForFunction((n) => document.querySelector("#project-name").textContent === n, name);
      await played.locator("#play").click();
      // Made ready, the game runs; one that cannot be made ready fails on the page, as "the setup needs the names …".
      await Promise.race([
        played.frameLocator("#played:not([data-old])").locator("#bar.running").waitFor({ timeout: 180000 }),
        new Promise((_, fail) => played.on("pageerror", (e) => fail(new Error(`${name}: ${e.message}`)))),
      ]);
      await played.waitForTimeout(3000);
      assert.deepEqual(failed, [], `${name} plays`);
    } finally {
      await played.close();
    }
  }
  console.log(`Examples: each of them plays with ▶: ${examples.join(", ")}`);
} catch (e) {
  console.error(await page.locator("#diagnostics").innerText().catch(() => ""));
  throw e;
} finally {
  await browser.close();
}
