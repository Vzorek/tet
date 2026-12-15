import assert from "node:assert/strict";
import { mkdtemp, readFile, rename, writeFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Workspace, initProject } from "../src/workspace.mjs";
import { serve } from "../src/server.mjs";
import { command } from "../../studio/test/menu.mjs";
import { serial } from "./boards.mjs";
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
// Simulated serial ports, none of them a board: the real devices' page looks for a root at the USB, and a test opens no real port.
const host = await serve(new Workspace(root), { serial: serial({}) });
let agentHost;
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
      document.querySelector("#diagnostics").textContent.includes("Ready to simulate or export."),
    {},
    { timeout: 120000 },
  );
  assert.match(
    await readFile(join(root, "game.ts"), "utf8"),
    /edited externally/,
  );
  // An agent's game runs in a session of its own (docs/tet.md#agents-in-the-app): the person's page, on real devices, stays as it was,
  // and a page that opens the agent's session watches the agent's game. The person's build, made while the target was simulated
  // devices, reaches the real root's page as real devices become the target.
  await command(page, "Build", "Real devices");
  const real = page.frameLocator("#real-devices");
  await real.locator("body[data-ready]").waitFor({ state: "attached" });
  const workspace = async () => (await (await fetch(host.origin + "/api/workspace")).json()).state;
  const setups = async () => (await workspace()).setups.map((s) => s.name);
  await waitFor(async () => (await setups()).length === 1);
  assert.deepEqual(await setups(), ["Discovery trail"]);
  agentHost = await serve(new Workspace(root), { session: "agent" });
  const agent = async (method, args = {}) => {
    const reply = await fetch(agentHost.origin + "/api/tet/agent", {
      method: "POST",
      headers: { Authorization: "Bearer " + agentHost.token, "Content-Type": "application/json" },
      body: JSON.stringify({ method, args }),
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
  assert.equal(await page.locator("#played").count(), 0);
  assert.equal(await page.evaluate(() => document.body.dataset.mode), "editor");
  assert.deepEqual(await setups(), ["Discovery trail"]);
  const watcher = await context.newPage();
  watcher.on("pageerror", (e) => errors.push(e.message));
  await watcher.goto(agentHost.url);
  await watcher.waitForFunction(() => document.title === "Tet · agent session");
  const watched = watcher.frameLocator("#played");
  await watched.locator("#simulated-time").waitFor();
  // Time passes in the session, and what the agent does, the page shows.
  await watcher.waitForFunction(() => document.querySelector("#played")?.contentDocument?.querySelector("#simulated-time")?.textContent !== "0:00",
    {}, { timeout: 30000 });
  const blue = ran.devices[2].id;
  await agent("move", { device: 2, x: 40, y: 45 });
  await watcher.waitForFunction((id) => {
    const dot = document.querySelector("#played")?.contentDocument?.querySelector(`#map-field .dot[data-at$="${id}"]`);
    return dot?.style.left === "50%";
  }, blue, { timeout: 30000 });
  // A new simulation of the agent's is the page's too.
  // The frame that shows a simulation is marked, to tell it from the next one.
  const seen = () => watcher.locator("#played").evaluate((frame) => (frame.dataset.seen = "1"));
  const next = (timeout) => watcher.locator("#played:not([data-seen])").waitFor({ state: "attached", timeout });
  await seen();
  await agent("run");
  await next(30000);
  assert.equal(await page.locator("#played").count(), 0);
  // ▶ on the session's page runs the session's game anew, which the agent then sees.
  await seen();
  await watcher.locator("#play").click();
  await next(120000);
  assert.match(await watcher.locator("#played").getAttribute("src"), /&watch$/);
  assert.equal((await agent("state")).time < 30, true);
  await watcher.close();
  // The person's own build gives the page its setups, once the person takes the files that changed on disk.
  page.once("dialog", (dialog) => dialog.accept());
  await command(page, "File", "Reload from disk");
  await page.getByText("Saved to disk.", { exact: true }).waitFor();
  await page.locator("#build").click();
  await waitFor(async () => (await setups())[0] === "Agent trail");
  // Told to act on the person's session, an agent plays in the person's page; while it shows real devices, a run is refused unless
  // the agent may switch it to simulated devices (agentAnswer in studio/src/main.ts).
  const person = async (method, args = {}) => {
    const reply = await fetch(host.origin + "/api/tet/agent", {
      method: "POST",
      headers: { Authorization: "Bearer " + host.token, "Content-Type": "application/json" },
      body: JSON.stringify({ method, args }),
    });
    return { status: reply.status, body: await reply.json() };
  };
  const refused = await person("run");
  assert.equal(refused.status, 409);
  assert.match(refused.body.error, /real devices/);
  assert.equal(await page.evaluate(() => localStorage.getItem("tet-app-target")), "real");
  const switched = await person("run", { switchTarget: true });
  assert.equal(switched.status, 200, switched.body.error);
  assert.deepEqual(switched.body.result.devices.map((d) => d.name), ["Root", "Red player", "Blue player"]);
  assert.equal(await page.evaluate(() => localStorage.getItem("tet-app-target")), "simulated");
  assert.equal(await page.locator("#played").evaluate((frame) => frame.hidden), false);
  assert.equal((await person("state")).body.result.devices.length, 3);
  // A folder that cannot be read: the page says so, and shows no other game in its place, until it can be read again.
  await rename(root, root + "-away");
  page.once("dialog", (dialog) => dialog.accept());
  await page.reload();
  const unreadable = page.locator("#unreadable");
  await unreadable.getByText(`There is no folder ${root}`).waitFor();
  assert.ok(!(await page.locator("body").innerText()).includes("GhostBuster"));
  if (process.env.SHOTS) await page.screenshot({ path: join(process.env.SHOTS, "unreadable.png") });
  await rename(root + "-away", root);
  await unreadable.getByRole("button", { name: "Try again" }).click();
  await page.locator("#play:enabled").waitFor();
  assert.equal(await unreadable.isVisible(), false);
  assert.equal(await page.locator("#project-name").textContent(), "game");
  assert.deepEqual(errors, []);
  console.log(
    "Local Studio: editor persistence, external reload, verified browser build, an agent's own session beside real devices, an agent in the person's page, and a folder that cannot be read passed",
  );
} finally {
  await browser.close();
  await agentHost?.close();
  await host.close();
  await rm(base, { recursive: true, force: true });
}
