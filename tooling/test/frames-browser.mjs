// The pages that the app shows in frames (docs/app.md): Play and Prepare show theirs after ▶, also when the mode changes while the page
// loads, on real devices too, and in an agent session. A page that does not come is said. BROWSER is chromium or firefox, which gives up
// loading a frame whose address is touched before it has a document (docs/development.md#browser-tests).
import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Workspace, initProject } from "../src/workspace.mjs";
import { serve } from "../src/server.mjs";
import { serial } from "./boards.mjs";
const name = process.env.BROWSER || "chromium";
const { [name]: kind } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
const base = await mkdtemp(join(tmpdir(), "tet-frames-")), root = join(base, "game");
await initProject(root);
const host = await serve(new Workspace(root), { serial: serial({}) });
let agentHost;
const browser = await kind.launch({ headless: true, executablePath: process.env[name.toUpperCase() + "_PATH"] });
const errors = [];
const open = async (url) => {
  const page = await browser.newPage({ viewport: { width: 1440, height: 900 } });
  page.setDefaultTimeout(60000);
  page.on("pageerror", (e) => errors.push(e.message));
  page.on("dialog", (dialog) => dialog.accept());
  await page.goto(url);
  return page;
};
/** The page in frame `id` shows `mode`, and the app's bar says so. */
const shows = async (page, id, mode) => {
  const frame = page.frameLocator(id);
  await frame.locator("body[data-ready]" + (mode === "prepare" ? ".setting" : ":not(.setting)")).waitFor();
  await frame.locator(mode === "prepare" ? "#setup-list" : "#map-field").waitFor();
  await page.locator(`#mode-${mode}[aria-checked=true]`).waitFor();
};
const played = "#played:not([data-old])";
/** ▶, until the frame of its simulation is there, which has loaded nothing yet. */
const run = async (page) => {
  await page.evaluate(() => { const frame = document.querySelector("#played"); if (frame) frame.dataset.old = ""; });
  await page.locator("#play:enabled").click();
  await page.locator(played).waitFor({ state: "attached" });
};

try {
  const page = await open(host.url.replace("/#", "/?open=editor#"));
  await page.locator("#files [role=treeitem]").first().waitFor();
  await run(page);
  await shows(page, played, "play");
  await page.frameLocator(played).locator("#bar.running").waitFor();
  if (process.env.SHOTS) await page.screenshot({ path: `${process.env.SHOTS}/${name}-play.png` });
  await page.locator("#mode-prepare").click();
  await shows(page, played, "prepare");
  await page.locator("#mode-play").click();
  await shows(page, played, "play");

  // A mode chosen while the page loads is the one it shows; the app stays in the Editor if that was chosen last.
  await page.evaluate(() => new MutationObserver((_, observer) => {
    if (!document.querySelector("#played:not([data-old])")) return;
    observer.disconnect();
    document.querySelector("#mode-prepare").click();
  }).observe(document.querySelector("#stage"), { childList: true }));
  await run(page);
  await shows(page, played, "prepare");
  await page.waitForTimeout(1500);
  await shows(page, played, "prepare");
  await page.evaluate(() => new MutationObserver((_, observer) => {
    if (!document.querySelector("#played:not([data-old])")) return;
    observer.disconnect();
    document.querySelector("#mode-prepare").click();
    document.querySelector("#mode-editor").click();
  }).observe(document.querySelector("#stage"), { childList: true }));
  await run(page);
  await page.frameLocator(played).locator("body.setting[data-ready]").waitFor({ state: "attached" });
  await page.waitForTimeout(1500);
  assert.equal(await page.locator("#mode-editor").getAttribute("aria-checked"), "true");
  await page.locator("#mode-play").click();
  await shows(page, played, "play");

  // Real devices, picked from Play: their page has no root here, and opens in Prepare.
  await page.locator("#target").click();
  await page.locator("#target-menu [data-target=real]").click();
  await shows(page, "#real-devices", "prepare");
  await page.locator("#mode-play").click();
  await shows(page, "#real-devices", "play");
  await page.close();

  // Prepare has its panel, however early it is chosen: here, as the page waits for its workspace.
  const late = async (url, choose) => {
    const page = await open("about:blank");
    let asked = 0;
    await page.route("**/api/workspace", async (route) => {
      if (!asked++) {
        await choose(page);
        await page.waitForTimeout(500);
      }
      await route.continue();
    });
    await page.goto(url);
    return page;
  };
  const app = await late(host.url.replace("/#", "/?open=play#"), (page) => page.locator("#mode-prepare").click());
  await app.locator("#target").click();
  await app.locator("#target-menu [data-target=real]").click();
  await shows(app, "#real-devices", "prepare");
  assert.equal(await app.frameLocator("#real-devices").locator("#panel").isVisible(), true, "the app's Prepare has its panel");
  await app.close();
  const admin = await late(host.origin + "/admin/", (page) => page.evaluate(() => { location.hash = "prepare"; }));
  await admin.locator("body.setting[data-ready]").waitFor();
  assert.equal(await admin.locator("#panel").isVisible(), true, "the admin page's Prepare has its panel");
  await admin.close();

  // An agent's session, whose game ran before the page opened.
  agentHost = await serve(new Workspace(root), { session: "agent" });
  const reply = await fetch(agentHost.origin + "/api/tet/agent", { method: "POST",
    headers: { Authorization: "Bearer " + agentHost.token, "Content-Type": "application/json" }, body: JSON.stringify({ method: "run" }) });
  assert.equal(reply.status, 200, await reply.text());
  const watcher = await open(agentHost.url);
  await shows(watcher, played, "play");
  await watcher.locator("#mode-prepare").click();
  await shows(watcher, played, "prepare");
  await run(watcher);
  await shows(watcher, played, "play");
  assert.deepEqual(errors, []);

  // A page that does not come: the app says so, rather than stay empty.
  await watcher.route("**/simulator/index.html*", (route) => route.abort());
  await run(watcher);
  await watcher.locator("#stage-silent", { hasText: "The page is not there yet" }).waitFor();
  if (process.env.SHOTS) await watcher.screenshot({ path: `${process.env.SHOTS}/${name}-silent.png` });
  console.log(`The app in ${name}: Play, Prepare, a mode chosen while a page loads, real devices, an agent session, and a page that does not come passed`);
} finally {
  await browser.close();
  await agentHost?.close();
  await host.close();
  await rm(base, { recursive: true, force: true });
}
