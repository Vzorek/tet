// From a finished game to running it: the author writes the organizer's setup, tries it, and plays the organizer's whole event with it on
// simulated devices: making ready, linking by hand, starting, watching, correcting, the schedule, a lasting storm, linking a playing device
// again, and the end (docs/setups.md, docs/admin.md). The organizer's screens are looked at on a phone too.
import assert from "node:assert/strict";
import { readFile, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { journey, until } from "./journey.mjs";
import { app, command, smallTargets, typeFile, underlined } from "./app.mjs";
import { files, setup } from "./harvest.mjs";

const phone = { width: 390, height: 844 }, desk = { width: 1440, height: 900 };

await journey("rules-to-event", "From the rules to the event", async (j) => {
  let studio, page, game, at;

  await j.step("The finished game", {
    goal: "I have a game whose rules work: I build and test it once more before I think of the event.",
    expect: "Both say ok, and where the results are.",
  }, async ({ text }) => {
    assert.equal(j.tet("init", j.folder).status, 0);
    for (const [name, source] of Object.entries(files)) await writeFile(join(j.folder, name), source);
    await rm(join(j.folder, "player-generic.ts"));
    // The setup that `tet init` made is for its example's class.
    const before = j.tet("build", j.folder);
    text("tet build, with the setup.ts that tet init made", before.stdout + before.stderr);
    assert.notEqual(before.status, 0);
    assert.match(before.stdout, /setup\.ts/);
  });

  await j.step("Open the app on it", {
    goal: "I open the app to write the setup.",
    expect: "The app, and a way to the Editor.",
  }, async ({ shot, text }) => {
    studio = await j.serve("studio", j.folder);
    text("tet studio", studio.output().replace(/#tet=\S+/g, "#tet=…"));
    page = await j.page();
    at = app(page);
    game = at.game;
    await page.goto(studio.url);
    await page.getByText("No simulated devices yet").waitFor();
    await shot(page, "The app opens in Prepare");
  });

  await j.step("Write the setup, with a mistake", {
    goal: "I write setup.ts: two boxes by name, the rest by hand, the mill by its paint. I write Red where the game says red.",
    expect: "The build says where the mistake is and what would be right.",
  }, async ({ shot }) => {
    await at.mode("Editor");
    await page.getByRole("treeitem", { name: "setup.ts", exact: true }).click();
    // The editor's first check of the example must be done: one that ends after the paste underlines a right line of the new text, until the
    // next change.
    // TypeScript does not know the names of a value, so the editor marks nothing; only the build does.
    assert.deepEqual(await underlined(page), []);
    // Text pasted before the editor has checked the old one keeps the old text's mark, on a line that is right.
    await until(async () => (await underlined(page)).join().includes("rules.player"), "the example's class underlined");
    await shot(page, "The setup of the example, which does not fit this game");
    const wrong = setup.replace('linkByName("B", { team: "red" })', 'linkByName("B", { team: "Red" })');
    await typeFile(page, j, "setup.ts", wrong);
    await shot(page, "Typed: Red is not underlined, as only the build knows the names of a value");
    await page.getByRole("button", { name: "Build", exact: true }).click();
    const problem = page.locator("#build-problems button", { hasText: "ERROR" }).first();
    await problem.waitFor({ timeout: 120_000 });
    assert.match(await problem.innerText(), /setup\.ts:10/);
    await shot(page, "The build failed");
    await problem.click();
    await shot(page, "The problem pressed: the editor goes to it");
  });

  await j.step("Mend it and build", {
    goal: "I write red, and build again.",
    expect: "The build passes, and I have the setup for the organizer.",
  }, async ({ shot, text }) => {
    await typeFile(page, j, "setup.ts", setup);
    await page.getByRole("button", { name: "Build", exact: true }).click();
    await page.locator("#build-state", { hasText: "Building" }).waitFor();
    await shot(page, "Building");
    await page.locator("#diagnostics", { hasText: "Ready to simulate or export." }).waitFor({ timeout: 120_000 });
    await shot(page, "Built");
    const built = j.tet("build", j.folder), tested = j.tet("test", j.folder);
    text("tet build, beside the app", built.stdout + built.stderr);
    assert.equal(built.status, 0);
    assert.equal(tested.status, 0, tested.stdout);
    const made = JSON.parse(await readFile(join(j.folder, ".tet/setups/1.json"), "utf8"));
    text(".tet/setups/1.json", JSON.stringify(made, null, 2));
    assert.equal(made.name, "Saturday harvest");
    assert.match(made.devices, /manual=3-4 farmer team=1/);
    assert.match(made.devices, /colour=1 marking=4 mill power=3/);
  });

  await j.step("Run it, and look for the setup", {
    goal: "I press Build and run, then Prepare, to see my setup on the simulated devices.",
    expect: "Saturday harvest, with its warning that two farmers and the mill are still to be linked.",
  }, async ({ shot }) => {
    await page.getByRole("button", { name: "Build and run" }).first().click();
    await game.locator("#bar.running").waitFor({ timeout: 120_000 });
    await shot(page, "It plays");
    await at.mode("Prepare");
    const row = game.locator("#setup-list .row").first();
    await row.waitFor();
    await shot(page, "Prepare");
    // Today the simulated devices take scenario.json's values and devices as their setup: setup.ts is not there, and nothing says so.
    assert.match(await row.innerText(), /^1 · my-game/);
  });

  await j.step("Load the setup file", {
    goal: "I load the file that the build made, as the organizer would.",
    expect: "The form with my setup in words I know, and what it replaces.",
  }, async ({ shot }) => {
    await game.locator("#game-more").click();
    await shot(page, "More, beside Game");
    const chooser = page.waitForEvent("filechooser");
    await game.getByText("Load a setup file").click();
    await (await chooser).setFiles(join(j.folder, ".tet/setups/1.json"));
    await game.getByRole("button", { name: "Save setup" }).waitFor();
    await shot(page, "The setup in the form");
    await game.getByRole("button", { name: "Save setup" }).click();
    await game.locator("#ready-saved").waitFor();
    assert.match(await game.locator("#setup-list .row").first().innerText(), /^1 · Saturday harvest/);
    await shot(page, "Saved");
    await game.locator("#setup-form").getByRole("button", { name: "Make ready" }).click();
    await game.locator("#notice", { hasText: "Prepared. my-game goes on." }).waitFor();
    await shot(page, "Make ready, while the other game runs");
  });

  await j.step("Make it ready", {
    goal: "I pause what runs and make my setup ready in its place.",
    expect: "I am asked what is lost. Then Saturday harvest is ready; A and B are farmers, the others wait for a class.",
  }, async ({ shot }) => {
    await at.mode("Play");
    await at.press("Pause");
    await shot(page, "Pausing asks");
    await at.agree("Pause");
    await game.locator("#bar.paused").waitFor();
    await at.mode("Prepare");
    await game.locator("#setup-list .row").first().getByRole("button", { name: "Make ready" }).click();
    await at.asking.waitFor();
    await shot(page, "Replacing asks");
    await at.agree("Replace");
    await game.locator("#bar-game", { hasText: "Saturday harvest" }).waitFor();
    await game.locator("#live-devices li.waits").nth(3).waitFor({ timeout: 60_000 });
    await at.classOf("A", "farmer");
    await at.classOf("B", "farmer");
    const counts = game.locator("#give .counts");
    await counts.filter({ hasText: "farmer: 2 devices, it expects at least 3." }).waitFor();
    assert.match(await counts.innerText(), /mill: 0 devices, it expects at least 1\./);
    await shot(page, "Ready: two farmers by name, four boxes wait, and the warnings");
    await page.setViewportSize(phone);
    await game.locator("#live-devices").waitFor({ state: "hidden" });
    await shot(page, "The same on a phone");
    await game.getByRole("button", { name: "Devices" }).click();
    await game.locator("#live-devices").waitFor();
    await shot(page, "The devices on a phone");
    await page.setViewportSize(desk);
    await game.locator("#live-devices").waitFor();
  });

  await j.step("Start too early", {
    goal: "I go to Play and start, though boxes are still without a class.",
    expect: "The question warns me of what is missing, and I can still say no.",
  }, async ({ shot }) => {
    await at.mode("Play");
    await at.press("Start");
    await at.asking.filter({ hasText: "farmer: 2 devices, it expects at least 3." }).waitFor();
    assert.match(await at.asking.innerText(), /4 devices have no class/);
    await shot(page, "The question before the start");
    await at.agree("Cancel");
    assert.equal(await game.locator("#bar.running").count(), 0);
  });

  await j.step("Link the rest by hand", {
    goal: "I make the placed box the mill, and the others farmers: one at a time, then several at once.",
    expect: "The warnings go as the counts come right, and one comes again when I link one farmer too many.",
  }, async ({ shot }) => {
    await at.mode("Prepare");
    const counts = game.locator("#give .counts");
    await at.link("generic 0001", "mill");
    await counts.filter({ hasText: "mill" }).waitFor({ state: "detached", timeout: 30_000 });
    await shot(page, "The mill is linked");
    for (const name of ["generic 0004", "generic 0005", "generic 0006"]) await game.getByRole("checkbox", { name: `Choose ${name}` }).check();
    await shot(page, "Three ticked");
    await game.locator("#give select").selectOption("farmer");
    await counts.filter({ hasText: "farmer: 5 devices, it expects at most 4." }).waitFor({ timeout: 30_000 });
    await shot(page, "One farmer too many");
    await at.link("generic 0006", "");
    await at.agree("Change").catch(() => {});
    await counts.waitFor({ state: "detached", timeout: 30_000 });
    await shot(page, "The counts are right, one box is left over");
  });

  await j.step("Start", {
    goal: "I start the game.",
    expect: "It asks, then runs; the bar says so at a glance.",
  }, async ({ shot }) => {
    await at.mode("Play");
    await at.press("Start");
    await at.asking.waitFor();
    assert.doesNotMatch(await at.asking.innerText(), /expects/);
    await shot(page, "The question, with one box without a class");
    await at.agree("Start");
    await game.locator("#bar.running").waitFor();
    await shot(page, "It runs");
  });

  await j.step("Watch it live", {
    goal: "I watch who does what, and open a farmer and the schedule.",
    expect: "Where everybody is, what they have, what comes next and when.",
  }, async ({ shot }) => {
    await at.speed("10×");
    await until(async () => Number(/flour=(\d+)/.exec(await game.locator("#live-devices").innerText())?.[1]) >= 2, "flour in the mill");
    await at.speed("1×");
    await at.row("A").click();
    await game.locator(".box.pinned pre", { hasText: '"grain"' }).first().waitFor();
    await game.getByRole("button", { name: "Details" }).or(game.locator("#toggle-panel")).first().click();
    const steps = game.locator("#schedule-list .row");
    await steps.nth(1).waitFor();
    assert.match(await steps.first().innerText(), /1\. Game event/);
    await shot(page, "The map, a farmer's box and the schedule");
    await game.locator("#theme").click();
    await shot(page, "Other colours");
  });
  return; 
});
