// The editor resolves a folder project's relative imports as the build does: File → Open example → Snake opens
// ts/games/snake, whose game.ts imports `./snake.js`, a file nobody opened. Only an import of a file that is not there
// is underlined.
import assert from "node:assert/strict";
import { command } from "./menu.mjs";
const { chromium } = await import(process.env.PLAYWRIGHT_MODULE || "playwright");
const browser = await chromium.launch({ headless: true, executablePath: process.env.CHROMIUM_PATH });
const page = await browser.newPage({ viewport: { width: 1440, height: 1000 } });
const errors = [];
page.on("pageerror", (e) => errors.push(e.message));
const squiggles = () => page.locator("#editor .monaco-editor .squiggly-error").count();
try {
  await page.goto(new URL("?open=editor", process.env.STUDIO_URL || "http://127.0.0.1:5187").href);
  await page.locator("#files [role=treeitem]").first().waitFor();
  await command(page, "File", "Open example", "Snake");
  await page.waitForFunction(() => document.querySelector("#project-name").textContent === "Snake");
  const editor = page.locator("#editor .monaco-editor .view-lines");
  await editor.filter({ hasText: 'from "./snake.js"' }).waitFor();
  // An import of a file that is not there, at the top, where the editor shows the file's own imports too (it draws
  // only the lines in view): once TypeScript underlines it, it has checked the file.
  await editor.click();
  await page.keyboard.press("Control+Home");
  await page.keyboard.type('import { gone } from "./missing.js";');
  await page.keyboard.press("Enter");
  for (let tries = 0; (await squiggles()) === 0 && tries < 600; tries++) await page.waitForTimeout(100);
  await page.waitForTimeout(1000);
  assert.equal(await squiggles(), 1, "only ./missing.js is underlined, not ./snake.js or ./authoring.js");
  await page.keyboard.press("Control+Home");
  await page.keyboard.press("Shift+ArrowDown");
  await page.keyboard.press("Backspace");
  for (let tries = 0; (await squiggles()) > 0 && tries < 100; tries++) await page.waitForTimeout(100);
  assert.equal(await squiggles(), 0, "nothing is underlined once it is gone");
  assert.deepEqual(errors, []);
  console.log("Editor: a folder project's relative imports resolve; only a missing file's import is underlined");
} finally {
  await browser.close();
}
