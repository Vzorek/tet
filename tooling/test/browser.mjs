import assert from "node:assert/strict";
import { mkdtemp, readFile, writeFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Workspace, initProject } from "../src/workspace.mjs";
import { serve } from "../src/server.mjs";
import { command } from "../../studio/test/menu.mjs";
const { chromium } = await import(
  process.env.PLAYWRIGHT_MODULE || "playwright"
);
const base = await mkdtemp(join(tmpdir(), "tet-browser-"));
const root = join(base, "game");
await initProject(root);
const host = await serve(new Workspace(root));
const browser = await chromium.launch({
  headless: true,
  executablePath: process.env.CHROMIUM_PATH,
});
const context = await browser.newContext({
  viewport: { width: 1440, height: 1000 },
});
await context.grantPermissions(["clipboard-read", "clipboard-write"]);
const page = await context.newPage();
const errors = [];
page.on("pageerror", (e) => errors.push(e.message));
try {
  await page.goto(host.url.replace("/#", "/?open=editor#"));
  await page
    .locator("#files")
    .getByRole("treeitem", { name: "game.ts", exact: true })
    .waitFor();
  assert.equal(await page.title(), "Tet · local workspace");
  // One folder, no library: File has no Open project….
  assert.equal(await page.locator("#open-project").evaluate((e) => e.parentElement.hidden), true);
  const original = await readFile(join(root, "game.ts"), "utf8");
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("ControlOrMeta+A");
  const saving = page.waitForResponse(
    (r) =>
      r.url().endsWith("/api/tet/project") &&
      r.request().method() === "POST" &&
      (r.request().postData() ?? "").includes("browser saved to disk"),
  );
  await page.evaluate(
    (text) => navigator.clipboard.writeText(text),
    original + "\n// browser saved to disk\n",
  );
  await page.keyboard.press("ControlOrMeta+V");
  assert.equal((await saving).status(), 200);
  await page.getByText("Saved to disk.", { exact: true }).waitFor();
  assert.match(
    await readFile(join(root, "game.ts"), "utf8"),
    /browser saved to disk/,
  );
  await writeFile(join(root, "game.ts"), original + "\n// edited externally\n");
  await page
    .getByText("Files changed on disk. File → Reload from disk shows them.", {
      exact: true,
    })
    .waitFor();
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("ControlOrMeta+A");
  const conflict = page.waitForResponse(
    (r) =>
      r.url().endsWith("/api/tet/project") && r.request().method() === "POST",
  );
  await page.evaluate(
    (text) => navigator.clipboard.writeText(text),
    original + "\n// stale browser edit\n",
  );
  await page.keyboard.press("ControlOrMeta+V");
  assert.equal((await conflict).status(), 409);
  assert.match(
    await readFile(join(root, "game.ts"), "utf8"),
    /edited externally/,
  );
  page.once("dialog", (dialog) => dialog.accept());
  await command(page, "File", "Reload from disk");
  await page.getByText("Saved to disk.", { exact: true }).waitFor();
  await page.locator("#build").click();
  await page.waitForFunction(
    () =>
      document.querySelector("#diagnostics").textContent.includes("Package:"),
    {},
    { timeout: 120000 },
  );
  assert.match(
    await readFile(join(root, "game.ts"), "utf8"),
    /edited externally/,
  );
  assert.deepEqual(errors, []);
  console.log(
    "Local Studio: editor persistence, external reload and verified browser build passed",
  );
} finally {
  await browser.close();
  await host.close();
  await rm(base, { recursive: true, force: true });
}
