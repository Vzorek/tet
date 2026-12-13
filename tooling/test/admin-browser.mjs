// The root of the admin page that `tet studio` serves (docs/admin.md#the-root), in Chromium, on simulated boards: the
// device at the USB with its switch, nothing asked as the page opens, its role changed only once the organizer has
// agreed, and the next device plugged in in its place.
import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Workspace, initProject } from "../src/workspace.mjs";
import { serve } from "../src/server.mjs";
import { Board, serial } from "./boards.mjs";
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
/// Waits until `done` holds, for up to `ms`.
async function until(done, ms = 10000) {
  for (const end = Date.now() + ms; !done(); await new Promise((resolve) => setTimeout(resolve, 100)))
    if (Date.now() > end) assert.fail("Not in time");
}
const base = await mkdtemp(join(tmpdir(), "tet-admin-browser-"));
const root = join(base, "game");
await initProject(root);
const boards = { "/simulated/a": new Board("0a0000000001") };
const host = await serve(new Workspace(root), { serial: serial(boards) });
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
const errors = [];
try {
  const page = await browser.newPage();
  page.on("pageerror", (e) => errors.push(e.message));
  await page.goto(host.admin + "#prepare");
  await page.locator("body[data-ready]").waitFor();
  const device = page.locator("#root-device");
  await device.locator("strong", { hasText: "0a0000000001" }).waitFor();
  assert.match(await device.textContent(), /Ordinary device · \/simulated\/a/);
  const uses = page.locator("#root-use [role=radio]");
  assert.deepEqual(
    (await uses.allTextContents()).map((text) => text.trim()),
    ["Use as root", "Use as gateway: this computer is the root"],
  );
  assert.equal(await page.locator("#root-use [aria-checked=true]").count(), 0);
  assert.equal(boards["/simulated/a"].heard.filter((line) => line !== "status").length, 0);

  // As the root, the ordinary device asks what it loses; declined, nothing changes.
  const asking = page.locator(".ask[role=alertdialog]");
  await uses.nth(0).click();
  await asking.waitFor();
  assert.match(await asking.textContent(), /A game it ran as the root before is gone/);
  await asking.getByRole("button", { name: "Cancel" }).click();
  assert.equal((await host.root.device()).use, null);

  // Agreed, it is the root, and the switch says so.
  await uses.nth(0).click();
  await asking.getByRole("button", { name: "Make it the root" }).click();
  await page.locator('#root-use [aria-checked=true]:has-text("Use as root")').waitFor({ timeout: 15000 });
  assert.ok(boards["/simulated/a"].heard.includes("root 1 now"));

  // As the gateway: what it loses is asked, and this computer is then the root.
  boards["/simulated/a"].root = 0;
  await uses.nth(1).click();
  await asking.waitFor();
  assert.match(await asking.textContent(), /becomes the radio of the root on this computer/);
  await asking.getByRole("button", { name: "Make it the gateway" }).click();
  await page.locator('#root-use [aria-checked=true]:has-text("Use as gateway")').waitFor({ timeout: 15000 });
  assert.ok(boards["/simulated/a"].heard.includes("gateway 1"));

  // Unplugged, and another plugged in: the panel shows that one.
  boards["/simulated/a"].port?.close();
  delete boards["/simulated/a"];
  boards["/simulated/b"] = new Board("0a0000000002", { root: 1, capability: "full" });
  await page.locator("#root-again").click();
  await device.locator("strong", { hasText: "0a0000000002" }).waitFor({ timeout: 15000 });

  // With a game made ready on it, unplugged: no other root is taken, and the panel shows the one it waits for.
  const second = boards["/simulated/b"];
  second.session = "00000007";
  await page.locator("#root-again").click();
  await until(() => host.root.pick?.ready);
  second.port?.close();
  delete boards["/simulated/b"];
  boards["/simulated/c"] = new Board("0a0000000003", { root: 1 });
  await page.locator("#root-again").click();
  await device.locator("small", { hasText: "unplugged · /simulated/b" }).waitFor({ timeout: 15000 });
  assert.match(await device.locator("strong").textContent(), /0a0000000002/);
  assert.match(await page.locator("#root-why").textContent(), /plug the same one in again/);
  assert.deepEqual(boards["/simulated/c"].heard.filter((line) => line !== "status"), []);

  // In Play, the same board plugged in at another port is the root again, without a click.
  await page.evaluate(() => (location.hash = "#map"));
  boards["/simulated/d"] = second;
  await until(() => host.root.pick?.port === "/simulated/d", 20000);
  assert.equal(host.root.root !== null, true);
  assert.deepEqual(errors, []);
  console.log("Admin page: the root at the USB, its switch, the next device, and the root waited for passed");
} finally {
  await browser.close();
  await host.close();
  await rm(base, { recursive: true, force: true });
}
