import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { join } from "node:path";
import { until } from "./journey.mjs";

/** What an author does in the app's Editor and in Play, by what they see there. `page` is the app's window. */
export function author(page, folder) {
  const files = page.locator("#files"), problems = page.locator("#build-problems");
  /** The simulated game's page, in the app's Play and Prepare. */
  const game = page.frameLocator("#played");

  const me = {
    files, problems, game,
    status: page.locator("#diagnostics"),
    file: (name) => files.getByRole("treeitem", { name, exact: true }),
    mode: (name) => page.getByRole("radio", { name, exact: true }).click(),
    async open(name) {
      await me.file(name).dblclick();
      await page.locator("#file-name").getByText(name, { exact: true }).waitFor();
    },
    onDisk: (name) => readFile(join(folder, name), "utf8"),
    /** Replaces the open file with `text`, as with select all and paste, and waits until it is on disk. */
    async replace(name, text) {
      await me.open(name);
      await page.locator("#editor .view-lines").first().click();
      await page.keyboard.press("ControlOrMeta+A");
      await page.evaluate((text) => navigator.clipboard.writeText(text), text);
      await page.keyboard.press("ControlOrMeta+V");
      await until(async () => (await me.onDisk(name).catch(() => "")) === text, `${name} saved`);
    },
    /** Changes the one place of a file that says `from`. */
    async change(name, from, to) {
      const before = await me.onDisk(name);
      assert.equal(before.split(from).length, 2, `one "${from}" in ${name}`);
      await me.replace(name, before.replace(from, () => to));
    },
    async newFile(name, text) {
      await files.getByRole("button", { name: "New File...", exact: true }).click();
      await files.getByRole("textbox").fill(name);
      await files.getByRole("textbox").press("Enter");
      await me.file(name).waitFor();
      await me.replace(name, text);
    },
    /** Waits until the build that was started ends: "Built" or "Build failed". */
    async ended() {
      const bar = page.locator("#build-state");
      return until(async () => /Built|Build failed/.exec(await bar.innerText().catch(() => ""))?.[0], "the build's end", 120_000);
    },
    async build() {
      await page.getByRole("button", { name: "Build", exact: true }).click();
      await page.locator("#build-state").getByText("Building…").waitFor();
      return me.ended();
    },
    /** Presses ▶ and waits for the game that this makes, not the one before it. */
    async play() {
      await page.locator("#played").evaluateAll((frames) => frames.forEach((frame) => (frame.dataset.before = "")));
      await page.getByRole("button", { name: "Build and run", exact: true }).first().click();
      await page.locator("#played:not([data-before])").waitFor({ timeout: 120_000 });
      await game.locator("#bar.running").waitFor({ timeout: 60_000 });
    },
    dot: (name) => game.locator(`#map-field .dot[aria-label^="${name}"]`),
    /** Where a device's dot is in the window. The map draws its dots anew each second: one may be gone as it is measured. */
    async at(name) {
      const { x, y, width, height } = await until(() => me.dot(name).boundingBox({ timeout: 2000 }).catch(() => null), `${name}'s dot`);
      return { x: x + width / 2, y: y + height / 2 };
    },
    box: (name) => game.locator(".box.pinned").filter({ has: page.locator("header strong").getByText(name, { exact: true }) }),
    /** Presses a device's dot. Others' dots may walk over it, and it is drawn anew each second. */
    async press(name) { await me.dot(name).dispatchEvent("click"); await me.box(name).waitFor(); },
    /** Where a device's dot is in the window, measured in one go, as the page draws its dots anew each second. */
    at: (name) => page.evaluate((name) => {
      const frame = document.querySelector("#played"), outer = frame.getBoundingClientRect();
      const dot = frame.contentDocument.querySelector(`#map-field .dot[aria-label^="${name}"]`).getBoundingClientRect();
      return { x: outer.x + dot.x + dot.width / 2, y: outer.y + dot.y + dot.height / 2 };
    }, name),
    /** The seconds that the simulation's clock shows. */
    async time() {
      const [minutes, seconds] = (await game.locator("#simulated-time").innerText()).split(":").map(Number);
      return minutes * 60 + seconds;
    },
    reaches: (seconds) => until(async () => (await me.time()) >= seconds, `${seconds} s of the game`, 120_000),
    async speed(text) {
      const button = game.locator("#tool-speed");
      for (let i = 0; i < 5 && (await button.innerText()) !== text; ++i) await button.click();
      assert.equal(await button.innerText(), text);
    },
    /** What a device's open box shows of its state. */
    state: async (name) => JSON.parse(await me.box(name).locator("pre").first().innerText()),
  };
  return me;
}
