// Studio's menu bar: the keyboard opens and walks it, Escape and a click outside close it, its shortcuts
// work over the editor, and below 720 pixels it folds into ☰.
import assert from "node:assert/strict";
import { command } from "./menu.mjs";
const { chromium } = await import(
  process.env.PLAYWRIGHT_MODULE || "playwright"
);
const browser = await chromium.launch({
  headless: true,
  executablePath: process.env.CHROMIUM_PATH,
});
const page = await browser.newPage({ viewport: { width: 1280, height: 800 } });
const errors = [];
page.on("pageerror", (e) => errors.push(e.message));
const focused = () =>
  page.evaluate(() =>
    document.activeElement?.closest("#menu")
      ? document.activeElement.querySelector(".studio-menu-label")?.textContent ??
        document.activeElement.textContent
      : "outside",
  );
const expanded = (id) => page.locator(id).getAttribute("aria-expanded");
try {
  await page.goto(new URL("?open=editor", process.env.STUDIO_URL || "http://127.0.0.1:5187").href);
  await page.locator("#files [role=treeitem]").first().waitFor({ timeout: 60000 });
  assert.deepEqual(
    await page.locator("#studio-menubar > li > button").allTextContents(),
    ["File", "Edit", "Build", "View", "Help"],
  );

  // Alt+F opens File on its first item; arrows walk it, and on to Edit; Escape gives the editor back.
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("Alt+f");
  assert.equal(await expanded("#menu-file"), "true");
  assert.equal(await focused(), "New project…");
  await page.keyboard.press("ArrowDown");
  assert.equal(await focused(), "Open project…");
  await page.keyboard.press("End");
  assert.equal(await focused(), "Close editor");
  await page.keyboard.press("ArrowRight");
  assert.equal(await expanded("#menu-edit"), "true");
  assert.equal(await expanded("#menu-file"), "false");
  assert.equal(await focused(), "Undo");
  await page.keyboard.press("Escape");
  assert.equal(await expanded("#menu-edit"), "false");
  assert.equal(await focused(), "Edit");
  await page.keyboard.press("Escape");
  assert.equal(await focused(), "outside");
  assert.ok(
    await page.evaluate(() => !!document.activeElement.closest("#editor")),
    "Escape gives the keyboard back to the editor",
  );

  // Into a submenu with the right arrow, and out with the left.
  await page.keyboard.press("F10");
  assert.equal(await focused(), "File");
  await page.keyboard.press("Enter");
  // Open recent is off with one project; the arrows pass over it.
  assert.equal(await page.locator("#open-recent").isDisabled(), true);
  for (let i = 0; i < 3; i++) await page.keyboard.press("ArrowDown");
  assert.equal(await focused(), "Open example");
  await page.keyboard.press("ArrowRight");
  assert.equal(await focused(), "👻 GhostBuster");
  await page.keyboard.press("ArrowLeft");
  assert.equal(await focused(), "Open example");
  assert.equal(await expanded("#open-example"), "false");

  // A click outside closes it.
  await page.mouse.click(700, 500);
  assert.equal(await expanded("#menu-file"), "false");

  // Pointing at another menu while one is open opens that one.
  await page.locator("#menu-build").click();
  await page.locator("#menu-view").hover();
  assert.equal(await expanded("#menu-view"), "true");
  assert.equal(await expanded("#menu-build"), "false");
  await page.keyboard.press("Escape");
  await page.keyboard.press("Escape");

  // View shows and hides panels.
  await command(page, "View", "Explorer");
  assert.equal(await page.locator("aside").isVisible(), false);
  await command(page, "View", "Explorer");
  assert.equal(await page.locator("aside").isVisible(), true);
  await command(page, "View", "Scenario editor");
  assert.equal(await page.locator("#scenario-panel").getAttribute("open"), "");
  await page.locator("#menu-view").click();
  assert.equal(
    await page.locator("#view-scenario-panel").getAttribute("aria-checked"),
    "true",
  );
  await page.keyboard.press("Escape");

  // Edit's commands are the editor's: Find opens its find widget.
  await command(page, "Edit", "Find");
  await page.locator("#editor .find-widget.visible").waitFor();
  await page.keyboard.press("Escape");

  // Ctrl+B builds, over the editor, which would otherwise hide its side bar.
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("ControlOrMeta+b");
  await page.waitForFunction(() => document.querySelector("#build").disabled);
  assert.equal(await page.locator("#files").isVisible(), true);
  await page.waitForFunction(() => !document.querySelector("#build").disabled, {}, { timeout: 180000 });

  // Narrow: one ☰ button, its menus one below the other.
  await page.setViewportSize({ width: 480, height: 800 });
  assert.equal(await page.locator("#menu-file").isVisible(), false);
  await page.locator("#menu .studio-menu-toggle").click();
  assert.equal(await page.locator("#menu-file").isVisible(), true);
  await page.keyboard.press("ArrowDown");
  assert.equal(await focused(), "Edit");
  await page.keyboard.press("Escape");
  assert.equal(await page.locator("#menu-file").isVisible(), false);
  await command(page, "File", "Open example", "Snake");
  await page.waitForFunction(
    () => document.querySelector("#project-name").textContent === "Snake",
  );
  assert.deepEqual(errors, []);
  console.log(
    "Menu: keyboard, Escape, click outside, hover, View panels, Edit find, Ctrl+B, narrow ☰ passed",
  );
} catch (e) {
  await page.screenshot({ path: (process.env.TMPDIR || ".") + "/studio-menu-failure.png" });
  throw e;
} finally {
  await browser.close();
}
