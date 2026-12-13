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
/// Waits until `done` gives true, for up to a minute.
async function waitFor(done) {
  for (let i = 0; i < 600; ++i) {
    if (await done()) return;
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
  throw new Error("Timed out");
}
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
  // An agent leaves a person who watches real devices alone (docs/tet.md#agents-in-the-app): its build gives the real root's page
  // nothing, and its run plays on simulated devices out of sight, with the target as it was. The person's build, made while the target
  // was simulated devices, reaches the page as real devices become the target.
  await command(page, "Build", "Real devices");
  const real = page.frameLocator("#real-devices");
  await real.locator("body[data-ready]").waitFor({ state: "attached" });
  const workspace = async () => (await (await fetch(host.origin + "/api/workspace")).json()).state;
  const setups = async () => (await workspace()).setups.map((s) => s.name);
  await waitFor(async () => (await setups()).length === 1);
  assert.deepEqual(await setups(), ["Discovery trail"]);
  const agent = async (method) => {
    const reply = await fetch(host.origin + "/api/tet/agent", {
      method: "POST",
      headers: { Authorization: "Bearer " + host.token, "Content-Type": "application/json" },
      body: JSON.stringify({ method, args: {} }),
    });
    const body = await reply.json();
    assert.equal(reply.status, 200, body.error);
    return body.result;
  };
  const setup = join(root, "setup.ts");
  await writeFile(setup, (await readFile(setup, "utf8")).replace("Discovery trail", "Agent trail"));
  assert.equal((await agent("build")).ok, true);
  const ran = await agent("run");
  assert.deepEqual(ran.devices.map((d) => d.name), ["Root", "Red player", "Blue player"]);
  assert.equal(await page.evaluate(() => localStorage.getItem("tet-app-target")), "real");
  assert.equal(await page.locator("#real-devices").evaluate((frame) => frame.hidden), false);
  assert.equal(await page.locator("#played").evaluate((frame) => frame.hidden), true);
  assert.equal(await page.evaluate(() => document.body.dataset.mode), "editor");
  assert.equal((await agent("state")).devices.length, 3);
  assert.deepEqual(await setups(), ["Discovery trail"]);
  // The person's own build gives the page its setups.
  await page.locator("#build").click();
  await waitFor(async () => (await setups())[0] === "Agent trail");
  assert.deepEqual(errors, []);
  console.log(
    "Local Studio: editor persistence, external reload, verified browser build, and an agent beside real devices passed",
  );
} finally {
  await browser.close();
  await host.close();
  await rm(base, { recursive: true, force: true });
}
