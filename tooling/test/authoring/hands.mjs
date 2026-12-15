import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { command } from "../../../studio/test/menu.mjs";
import { until } from "./journey.mjs";

/**
 * What an author's hands do in the app, for the journeys: they press what is seen, by its name, and type. Nothing here reaches into the
 * page to act.
 */
export const menu = command;

/** Presses a mode of the switch at the top right: Editor, Prepare or Play. */
export const mode = (page, name) => page.getByRole("radiogroup", { name: "Mode" }).getByRole("radio", { name }).click();

/** The page of a game: of the simulated devices that play now, or of the real ones. */
export const simulated = (page) => page.frameLocator("#played");
export const real = (page) => page.frameLocator("#real-devices");

/** A file in the list on the left. */
export const file = (page, name) => page.locator("#files").getByRole("treeitem", { name, exact: true });

/** The line under the files that says whether they are saved. */
export const saved = (page) => page.locator("#storage-status");
export const says = (page, text) => saved(page).filter({ hasText: text }).waitFor();

/** Opens the Editor and the file `name`. */
export async function open(page, name) {
  await file(page, name).dblclick();
  await page.locator("#file-name").filter({ hasText: name }).waitFor();
}

/** The line of the open file that has `text`. */
export const line = (page, text) => page.locator("#editor .view-line").filter({ hasText: text }).first();

/** Types `text` at the end of the line that has `at`. */
export async function typeAfter(page, at, text) {
  await line(page, at).click();
  await page.keyboard.press("End");
  await page.keyboard.type(text);
  // The list of suggestions, if one opened.
  await page.keyboard.press("Escape");
}

/** Replaces all of the open file, as one pastes. */
export async function paste(page, text) {
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("ControlOrMeta+A");
  await page.evaluate((text) => navigator.clipboard.writeText(text), text);
  await page.keyboard.press("ControlOrMeta+V");
}

/** Copies all of the open file: its text. */
export async function copy(page) {
  await page.locator("#editor .view-lines").first().click();
  await page.keyboard.press("ControlOrMeta+A");
  await page.keyboard.press("ControlOrMeta+C");
  await page.keyboard.press("ArrowLeft");
  return page.evaluate(() => navigator.clipboard.readText());
}

/** Builds with the hammer, and waits for what it says: `built` or `failed`. */
export async function build(page) {
  await page.getByRole("button", { name: "Build", exact: true }).click();
  const state = page.locator("#build-state[data-state=built], #build-state[data-state=failed]");
  await page.locator("#build-state[data-state=building]").waitFor();
  await state.waitFor({ timeout: 120_000 });
  return state.getAttribute("data-state");
}

/** What is wrong, as the Editor lists it under the code. */
export const problems = (page) => page.locator("#build-problems").getByRole("button").allInnerTexts();

/** Presses ▶ and waits until the game plays on simulated devices. */
export async function play(page) {
  const before = page.locator("#played");
  if (await before.count()) await before.evaluate((frame) => (frame.dataset.before = "1"));
  await page.locator("#play").click();
  await page.locator("#played:not([data-before])").waitFor({ timeout: 120_000 });
  await simulated(page).locator("#bar.running").waitFor({ timeout: 60_000 });
}

/** Answers the next question of the browser's own: what it asked, once it has. */
export function answer(page, yes) {
  return new Promise((done) => page.once("dialog", async (dialog) => {
    const asked = dialog.message();
    await (yes ? dialog.accept() : dialog.dismiss());
    done(asked);
  }));
}

/** Chooses from a menu what downloads a file: `{ name, text }`. */
export async function download(page, ...path) {
  const [given] = await Promise.all([page.waitForEvent("download"), menu(page, ...path)]);
  return { name: given.suggestedFilename(), text: await readFile(await given.path(), "utf8") };
}

/** A result of `tet`, which is JSON. */
export const result = ({ stdout }) => JSON.parse(stdout);

export { assert, until };

/**
 * Does `act`, whose save the folder refuses as it changed beside Studio. "Save failed" may stay for a moment only, as the note that the
 * folder changed takes its place, so it is watched for from before.
 */
export async function refusedSave(page, act) {
  const said = page.waitForFunction(() => document.querySelector("#storage-status").textContent ===
    "Save failed: Project changed on disk. Export your edits, then reload before saving.", {}, { polling: "raf", timeout: 30_000 });
  await act();
  await said;
}
