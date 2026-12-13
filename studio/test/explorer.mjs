import { openStarter } from "./starter.mjs";
import { command } from "./menu.mjs";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
const { chromium } = await import(
  process.env.PLAYWRIGHT_MODULE || "playwright"
);
const browser = await chromium.launch({
  headless: true,
  executablePath: process.env.CHROMIUM_PATH,
});
const context = await browser.newContext({
  viewport: { width: 1440, height: 1000 },
});
await context.grantPermissions(["clipboard-read", "clipboard-write"]);
const page = await context.newPage(),
  errors = [];
page.on("pageerror", (e) => {
  errors.push(e.message);
  console.error(e.stack);
});
const explorer = page.locator("#files");
const item = (name) => explorer.getByRole("treeitem", { name, exact: true });
async function snapshot() {
  const d = page.waitForEvent("download");
  await command(page, "File", "Export project file");
  return JSON.parse(await readFile(await (await d).path(), "utf8"));
}
async function nameEntry(name) {
  await explorer.getByRole("textbox").fill(name);
  await explorer.getByRole("textbox").press("Enter");
}
async function edit(text) {
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("ControlOrMeta+A");
  await page.evaluate((text) => navigator.clipboard.writeText(text), text);
  await page.keyboard.press("ControlOrMeta+V");
}
async function saved() {
  await page.waitForTimeout(800);
  await page.getByText("Saved on this browser.", { exact: true }).waitFor();
}
try {
  await page.goto(new URL("?open=editor", process.env.STUDIO_URL || "http://127.0.0.1:5187").href);
  await openStarter(page);
  await item("game.ts").waitFor();
  await explorer
    .getByRole("button", { name: "New Folder...", exact: true })
    .click();
  await nameEntry("lib");
  await item("lib").click();
  await explorer
    .getByRole("button", { name: "New File...", exact: true })
    .click();
  await nameEntry("helper.ts");
  await item("helper.ts").waitFor();
  await edit("export const answer = 42;\n");
  await item("game.ts").dblclick();
  await item("helper.ts").dblclick();
  assert.ok((await page.locator("#editor").getByRole("tab").count()) >= 2);
  assert.equal(
    (await snapshot()).files["lib/helper.ts"],
    "export const answer = 42;\n",
  );
  await item("helper.ts").click();
  await page.keyboard.press("F2");
  await nameEntry("renamed.ts");
  await item("renamed.ts").waitFor();
  let project = await snapshot();
  assert.equal(
    await page.locator("#file-name").innerText(),
    project.active,
    "Source heading follows native rename",
  );
  assert.equal(project.files["lib/renamed.ts"], "export const answer = 42;\n");
  assert.equal(project.files["lib/helper.ts"], undefined);
  await item("lib").click();
  await page.keyboard.press("F2");
  await nameEntry("helpers");
  await item("helpers").waitFor();
  await saved();
  await page.reload();
  await item("helpers").waitFor();
  project = await snapshot();
  assert.equal(
    project.files["helpers/renamed.ts"],
    "export const answer = 42;\n",
  );
  await item("helpers").click();
  await page.keyboard.press("ArrowRight");
  await item("renamed.ts").click();
  await page.keyboard.press("Delete");
  await page.getByRole("button", { name: "Delete", exact: true }).click();
  await item("renamed.ts").waitFor({ state: "hidden" });
  project = await snapshot();
  assert.equal(project.files["helpers/renamed.ts"], undefined);
  assert.ok(project.directories.includes("helpers"));
  await saved();
  await page.reload();
  await item("helpers").waitFor();
  assert.ok((await snapshot()).directories.includes("helpers"));
  // Project replacement must clear old open buffers and folders, not resurrect them on autosave.
  await command(page, "File", "Open example", "GhostBuster");
  await item("helpers").waitFor({ state: "hidden" });
  await saved();
  project = await snapshot();
  assert.deepEqual(project.directories, []);
  assert.ok(!Object.keys(project.files).some((p) => p.startsWith("helpers/")));
  assert.deepEqual(errors, []);
  console.log(
    "Explorer: native folder/file creation, editor tabs, content-preserving file/folder rename, deletion, empty-folder persistence and project replacement passed",
  );
} catch (e) {
  console.error(await page.locator("body").innerText());
  await page.screenshot({ path: "/tmp/studio-explorer-failure.png" });
  throw e;
} finally {
  await browser.close();
}
