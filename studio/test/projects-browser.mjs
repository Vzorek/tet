import assert from "node:assert/strict";
import { command } from "./menu.mjs";
import { readFile } from "node:fs/promises";
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
const context = await browser.newContext({ acceptDownloads: true });
await context.grantPermissions(["clipboard-read", "clipboard-write"]);
const page = await context.newPage();
const base = process.env.STUDIO_URL || "http://127.0.0.1:5187";
const errors = [];
page.on("pageerror", (error) => errors.push(error.message));
page.on("dialog", (dialog) => void dialog.accept());
async function snapshot() {
  const downloaded = page.waitForEvent("download");
  await command(page, "File", "Export project file");
  return JSON.parse(await readFile(await (await downloaded).path(), "utf8"));
}
async function projects() {
  await command(page, "File", "Open project…");
  await page.locator("#projects-dialog").waitFor({ state: "visible" });
}
function row(name) {
  return page.locator(".project-row").filter({ has: page.locator("strong", { hasText: new RegExp(`^${name}( · open)?$`) }) });
}
async function open(name) {
  await projects();
  await row(name).getByRole("button", { name: "Open", exact: true }).click();
  await page.locator("#projects-dialog").waitFor({ state: "hidden" });
  await page.waitForFunction((name) => document.querySelector("#project-name")?.textContent === name, name);
}
try {
  // Seed the actual version-one schema before Studio loads its workbench.
  await page.route("**/__project_seed", (route) => route.fulfill({ contentType: "text/html", body: "<!doctype html>" }));
  await page.goto(`${base}/__project_seed`);
  await page.evaluate(async () => {
    const project = { version: 1, name: "Legacy project", active: "game.ts", directories: ["empty"], files: {
      "game.ts": "// legacy source must survive\nexport const legacy = 1;\n",
      "scenario.json": JSON.stringify({ seed: 1, duration: 3000, range: 35, devices: [{ name: "Root", className: "", x: 0, y: 0 }], actions: [] }),
    } };
    await new Promise((resolve, reject) => {
      const request = indexedDB.open("bricks-game-studio", 1);
      request.onupgradeneeded = () => request.result.createObjectStore("projects");
      request.onerror = () => reject(request.error);
      request.onsuccess = () => {
        const db = request.result, tx = db.transaction("projects", "readwrite");
        tx.objectStore("projects").put(project, "current");
        tx.oncomplete = () => { db.close(); resolve(); };
      };
    });
  });
  await page.goto(`${base}/?open=editor`);
  await page.locator("#files [role=treeitem]").first().waitFor({ timeout: 60000 });
  assert.equal((await snapshot()).name, "Legacy project");
  assert.deepEqual((await snapshot()).directories, ["empty"]);
  await projects();
  await page.locator("#new-project-name").fill("Independent project");
  await page.locator("#new-project-form").getByRole("button").click();
  await page.locator("#projects-dialog").waitFor({ state: "hidden" });
  const second = await snapshot();
  assert.equal(second.name, "Independent project");
  assert.ok(!second.files["game.ts"].includes("legacy source must survive"));
  await projects();
  await row("Independent project").getByRole("button", { name: "Duplicate", exact: true }).click();
  await page.locator("#projects-dialog").waitFor({ state: "hidden" });
  assert.equal((await snapshot()).name, "Independent project copy");
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("ControlOrMeta+A");
  await page.evaluate(() => navigator.clipboard.writeText("// only the duplicate\nexport const duplicate = true;\n"));
  await page.keyboard.press("ControlOrMeta+V");
  await open("Independent project");
  assert.equal((await snapshot()).files["game.ts"], second.files["game.ts"]);
  await open("Legacy project");
  assert.ok((await snapshot()).files["game.ts"].includes("legacy source must survive"));
  await projects();
  await row("Independent project copy").getByRole("button", { name: "Archive", exact: true }).click();
  await row("Independent project copy").waitFor({ state: "detached" });
  await page.locator("#show-archived").check();
  await row("Independent project copy").getByRole("button", { name: "Restore", exact: true }).click();
  await row("Independent project copy").waitFor({ state: "detached" });
  await page.locator("#show-archived").uncheck();
  await row("Independent project copy").getByRole("button", { name: "Open", exact: true }).click();
  await page.locator("#projects-dialog").waitFor({ state: "hidden" });
  assert.ok((await snapshot()).files["game.ts"].includes("only the duplicate"));
  await projects();
  await row("Independent project copy").getByRole("button", { name: "Archive", exact: true }).click();
  await row("Independent project copy").waitFor({ state: "detached" });
  await page.waitForFunction(() => document.querySelector("#project-name")?.textContent !== "Independent project copy");
  await page.locator("#show-archived").check();
  await row("Independent project copy").getByRole("button", { name: "Restore", exact: true }).click();
  await row("Independent project copy").waitFor({ state: "detached" });
  await page.locator("#show-archived").uncheck();
  await row("Independent project copy").getByRole("button", { name: "Open", exact: true }).click();
  await page.locator("#projects-dialog").waitFor({ state: "hidden" });
  assert.ok((await snapshot()).files["game.ts"].includes("only the duplicate"));
  await page.reload();
  await page.locator("#files [role=treeitem]").first().waitFor({ timeout: 60000 });
  assert.equal((await snapshot()).name, "Independent project copy");
  await page.locator("#build").click();
  await page.waitForFunction(() => document.querySelector("#open-project").disabled);
  // While it builds, nothing from the menu opens another project.
  await page.locator("#menu-file").click();
  assert.equal(await page.locator("#open-project").isDisabled(), true);
  await page.keyboard.press("Escape");
  assert.equal(await page.locator("#projects-dialog").isVisible(), false);
  assert.deepEqual(errors, []);
  console.log("Project library browser workflow passed: migration, independent projects, duplicate, archive/restore, reload, build guard.");
} finally { await context.close(); await browser.close(); }
