// What an author presses in the app (docs/app.md), for the journeys that go through its modes: by what is seen or said of it.
import { readFile } from "node:fs/promises";
import { join } from "node:path";
import { until } from "./journey.mjs";
export { command } from "../../../studio/test/menu.mjs";

/** Replaces what the Editor shows of `name`, whose file is open, by `source`, as one pastes it, and waits until it is on the disk. */
export async function typeFile(page, j, name, source) {
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("ControlOrMeta+A");
  await page.evaluate((text) => navigator.clipboard.writeText(text), source);
  await page.keyboard.press("ControlOrMeta+V");
  await until(async () => (await readFile(join(j.folder, name), "utf8")) === source, `${name} on the disk`);
}

/** The lines that the Editor underlines as wrong, as it shows them now. */
export const underlined = (page) => page.evaluate(() => {
  const top = (item) => item.getBoundingClientRect().top;
  const marks = [...document.querySelectorAll("#editor .squiggly-error")].map(top);
  return [...document.querySelectorAll("#editor .view-lines .view-line")].filter((line) => marks.some((mark) => Math.abs(mark - top(line)) < 8))
    .map((line) => line.textContent.replaceAll("\u00a0", " "));
});

/** The app on `page`, with the page of Prepare and Play in its frame. */
export function app(page) {
  const game = page.frameLocator("#played"), asking = game.getByRole("alertdialog");
  return {
    game, asking,
    /** Editor, Prepare or Play. */
    mode: (name) => page.getByRole("radio", { name, exact: true }).click(),
    /** A button of the bar over the map, by what it says when pointed at. */
    press: (name) => game.locator("#tools").getByRole("button", { name, exact: true }).click(),
    /** Answers the question that is asked. */
    agree: (name) => asking.getByRole("button", { name, exact: true }).click(),
    /** A device's row in the list, by its name. */
    row: (name) => game.locator("#live-devices .pick", { has: page.locator("strong", { hasText: new RegExp(`^\\s*${name}`) }) }).first(),
    link: (name, className) => game.getByRole("combobox", { name: `Class of ${name}` }).selectOption(className),
    classOf: (name, className) => until(async () =>
      (await game.getByRole("combobox", { name: `Class of ${name}`, exact: true }).inputValue().catch(() => "")) === className, `${name} as ${className}`),
    /** Waits until the device `name` plays its class: until then its dot in the list is hollow. */
    joined: (name) => game.locator("#live-devices li.online", { hasText: name }).waitFor({ timeout: 60_000 }),
    /** Presses the speed until it says `wanted`. */
    async speed(wanted) {
      for (let i = 0; i < 6 && (await game.locator("#tool-speed").innerText()) !== wanted; ++i) await game.locator("#tool-speed").click();
    },
  };
}

/** What can be pressed in the frame and is seen, smaller than `least` px either way: too small for a thumb outdoors. */
export async function smallTargets(game, least = 44) {
  return game.locator("button:visible, select:visible, input:visible, summary:visible, a:visible").evaluateAll((all, least) => all.flatMap((item) => {
    const { width, height, x, y } = item.getBoundingClientRect(), on = document.elementFromPoint(x + width / 2, y + height / 2);
    if (Math.round(Math.min(width, height)) >= least || !on || !(item.contains(on) || on.contains(item))) return [];
    return [`${Math.round(width)}×${Math.round(height)}  ${item.getAttribute("aria-label") || item.title || item.textContent.trim() || item.id}`];
  }), least);
}

/** Presses Build and run and waits until the new simulation runs: each has a frame of its own, so the old one is marked. */
export async function run(page, key = false) {
  await page.evaluate(() => document.querySelector("#played")?.setAttribute("data-seen", ""));
  if (key) await page.keyboard.press("F5");
  else await page.getByRole("button", { name: "Build and run", exact: true }).first().click();
  await page.locator("#played:not([data-seen])").waitFor({ state: "attached", timeout: 120_000 });
  await page.frameLocator("#played").locator("#bar.running").waitFor({ timeout: 120_000 });
}
