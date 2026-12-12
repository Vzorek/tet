// The root picker of the admin page that `tet studio` serves (docs/admin.md#the-root), in Chromium, on simulated boards:
// the boards and This computer are listed, nothing is asked as the page opens, and a board becomes the root only once the
// organizer has picked it and agreed.
import assert from "node:assert/strict";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Workspace, initProject } from "../src/workspace.mjs";
import { serve } from "../src/server.mjs";
import { Board, serial } from "./boards.mjs";
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
const base = await mkdtemp(join(tmpdir(), "tet-admin-browser-"));
const root = join(base, "game");
await initProject(root);
const boards = {
  "/simulated/a": new Board("0a0000000001"),
  "/simulated/b": new Board("0a0000000002", { root: 1, capability: "full" }),
};
const host = await serve(new Workspace(root), { serial: serial(boards) });
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
const errors = [];
try {
  const page = await browser.newPage();
  page.on("pageerror", (e) => errors.push(e.message));
  await page.goto(host.admin + "#prepare");
  await page.locator("body[data-ready]").waitFor();
  const choices = page.locator("#root-list [role=radio]");
  await choices.nth(2).waitFor();
  assert.deepEqual(
    (await choices.allTextContents()).map((text) => text.replace(/\s+/g, " ").trim()),
    [
      "0a0000000001Ordinary device · /simulated/a",
      "0a0000000002Root · can be a full root · /simulated/b",
      "This computerRuns the root itself, with a board at its USB as its gateway",
    ],
  );
  assert.equal(await page.locator("#root-list [aria-checked=true]").count(), 0);
  assert.ok(!boards["/simulated/a"].heard.includes("root 1 now"));

  // Picked, the ordinary board asks what it loses; declined, nothing changes.
  await choices.nth(0).click();
  const asking = page.locator(".ask[role=alertdialog]");
  await asking.waitFor();
  assert.match(await asking.textContent(), /A game it ran as the root before is gone/);
  await asking.getByRole("button", { name: "Cancel" }).click();
  assert.equal((await host.root.devices()).pick, null);

  // Agreed, it is the root, and shows as the pick.
  await choices.nth(0).click();
  await asking.getByRole("button", { name: "Make it the root" }).click();
  await page.locator('#root-list [aria-checked=true]:has-text("0a0000000001")').waitFor({ timeout: 15000 });
  assert.ok(boards["/simulated/a"].heard.includes("root 1 now"));
  assert.deepEqual((await host.root.devices()).pick, { kind: "board", port: "/simulated/a" });

  // This computer asks for its gateway, among the boards that can be one.
  await page.locator('#root-list [role=radio]:has-text("This computer")').click();
  const menu = page.locator(".ask.menu");
  await menu.waitFor();
  assert.match(await menu.textContent(), /Which board is its gateway\?/);
  assert.equal(await menu.locator("button").count(), 1);
  assert.deepEqual(errors, []);
  console.log("Admin page: the root picker passed");
} finally {
  await browser.close();
  await host.close();
  await rm(base, { recursive: true, force: true });
}
